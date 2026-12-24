#include "felica_i.h"
#include <lib/toolbox/hex.h>

#include <furi.h>

#include <nfc/nfc_common.h>

#define FELICA_PROTOCOL_NAME "FeliCa"
#define FELICA_DEVICE_NAME   "FeliCa"

#define FELICA_DATA_FORMAT_VERSION   "Data format version"
#define FELICA_MANUFACTURE_ID        "Manufacture id"
#define FELICA_MANUFACTURE_PARAMETER "Manufacture parameter"

// Version history:
//  1 - everything was saved as FeliCa Lite
//  2 - FeliCa Standard systems/areas/services/public blocks
//  3 - area end codes and system/area/service key versions
//  4 - system key version read from node FFFF instead of area 0000
//  5 - FeliCa Standard: the card's Polling communication performance
//  6 - FeliCa Standard AES: specification version, and per System the encryption
//      identifier, system status and AES key versions and keys of every node
static const uint32_t felica_data_format_version = 6;

#define FELICA_POLLING_COMM_PERFORMANCE  "Polling communication performance"
#define FELICA_POLLING_DATA_ABSENT_TEXT  "None"
#define FELICA_POLLING_DATA_UNKNOWN_TEXT "Unknown"

#define FELICA_SPECIFICATION_VERSION "Specification version"
#define FELICA_LABEL_ENCRYPTION_ID   "Encryption ID: "
#define FELICA_LABEL_SYSTEM_STATUS   "System status: "
#define FELICA_LABEL_AES_KEY_VERSION "AES key version "
#define FELICA_LABEL_AES_KEY         "AES key: "
#define FELICA_LABEL_AES_INDIVIDUAL  "AES individual key: "

/** @brief This is used in felica_prepare_first_block to define which 
 * type of block needs to be prepared.
*/
typedef enum {
    FelicaMACTypeRead,
    FelicaMACTypeWrite,
} FelicaMACType;

const NfcDeviceBase nfc_device_felica = {
    .protocol_name = FELICA_PROTOCOL_NAME,
    .alloc = (NfcDeviceAlloc)felica_alloc,
    .free = (NfcDeviceFree)felica_free,
    .reset = (NfcDeviceReset)felica_reset,
    .copy = (NfcDeviceCopy)felica_copy,
    .verify = (NfcDeviceVerify)felica_verify,
    .load = (NfcDeviceLoad)felica_load,
    .save = (NfcDeviceSave)felica_save,
    .is_equal = (NfcDeviceEqual)felica_is_equal,
    .get_name = (NfcDeviceGetName)felica_get_device_name,
    .get_uid = (NfcDeviceGetUid)felica_get_uid,
    .set_uid = (NfcDeviceSetUid)felica_set_uid,
    .get_base_data = (NfcDeviceGetBaseData)felica_get_base_data,
};

FelicaData* felica_alloc(void) {
    FelicaData* data = malloc(sizeof(FelicaData));
    furi_check(data);

    data->systems = simple_array_alloc(&felica_system_array_cfg);
    furi_check(data->systems);
    return data;
}

void felica_free(FelicaData* data) {
    furi_check(data);

    furi_check(data->systems);
    simple_array_free(data->systems);

    free(data);
}

void felica_reset(FelicaData* data) {
    furi_check(data);

    if(data->systems) {
        simple_array_reset(data->systems);
    }

    data->blocks_read = 0;
    data->blocks_total = 0;
    data->workflow_type = FelicaUnknown;
    memset(&data->idm, 0, sizeof(data->idm));
    memset(&data->pmm, 0, sizeof(data->pmm));
    memset(&data->data, 0, sizeof(data->data));
    memset(&data->comm_performance, 0, sizeof(data->comm_performance));
    memset(&data->spec_version, 0, sizeof(data->spec_version));
}

void felica_copy(FelicaData* data, const FelicaData* other) {
    furi_check(data);
    furi_check(other);

    felica_reset(data);

    data->idm = other->idm;
    data->pmm = other->pmm;
    data->blocks_total = other->blocks_total;
    data->blocks_read = other->blocks_read;
    data->data = other->data;
    data->workflow_type = other->workflow_type;
    data->comm_performance = other->comm_performance;
    data->spec_version = other->spec_version;

    simple_array_copy(data->systems, other->systems);
}

bool felica_verify(FelicaData* data, const FuriString* device_type) {
    UNUSED(data);
    UNUSED(device_type);

    return false;
}

// Reads the `size` bytes behind `label` ("XX XX ... XX") out of a dump line.
// A line without the label leaves `out` zeroed: the field is optional. A label followed
// by anything else is an error, so a truncated key never loads as a different key.
// Labels are matched case sensitively, which keeps "Key: " apart from "AES key: ".
static bool
    felica_load_labeled_bytes_n(const char* line, const char* label, uint8_t* out, size_t size) {
    memset(out, 0, size);
    const char* text = strstr(line, label);
    if(!text) return true;
    text += strlen(label);
    for(size_t i = 0; i < size; i++) {
        if(i != 0) {
            if(*text != ' ') return false;
            text++;
        }
        if((text[0] == '\0') || (text[1] == '\0') ||
           !hex_char_to_uint8(text[0], text[1], &out[i])) {
            return false;
        }
        text += 2;
    }
    return true;
}

static bool felica_load_labeled_bytes(const char* line, const char* label, uint8_t* out) {
    return felica_load_labeled_bytes_n(line, label, out, 8);
}

// "XX XX ..." (at most FELICA_CARD_RECORD_SIZE_MAX bytes, ending at the end of the text or
// at " |"), "None" (the card does not provide it) or "Unknown" (never asked).
static bool felica_card_record_parse(const char* text, FelicaCardRecord* record) {
    memset(record, 0, sizeof(*record));
    if(strncmp(text, FELICA_POLLING_DATA_UNKNOWN_TEXT, strlen(FELICA_POLLING_DATA_UNKNOWN_TEXT)) ==
       0) {
        record->state = FelicaPollingDataUnknown;
        return true;
    }
    if(strncmp(text, FELICA_POLLING_DATA_ABSENT_TEXT, strlen(FELICA_POLLING_DATA_ABSENT_TEXT)) ==
       0) {
        record->state = FelicaPollingDataAbsent;
        return true;
    }
    size_t length = 0;
    while(true) {
        if((length >= FELICA_CARD_RECORD_SIZE_MAX) || (text[0] == '\0') || (text[1] == '\0') ||
           !hex_char_to_uint8(text[0], text[1], &record->data[length])) {
            return false;
        }
        length++;
        text += 2;
        if((text[0] == '\0') || (strncmp(text, " |", 2) == 0)) break;
        if(text[0] != ' ') return false;
        text++;
    }
    record->length = (uint8_t)length;
    record->state = FelicaPollingDataPresent;
    return true;
}

static void felica_card_record_print(const FelicaCardRecord* record, FuriString* str) {
    switch(record->state) {
    case FelicaPollingDataPresent:
        for(size_t i = 0; i < record->length; i++) {
            furi_string_cat_printf(str, i ? " %02X" : "%02X", record->data[i]);
        }
        break;
    case FelicaPollingDataAbsent:
        furi_string_cat(str, FELICA_POLLING_DATA_ABSENT_TEXT);
        break;
    default:
        furi_string_cat(str, FELICA_POLLING_DATA_UNKNOWN_TEXT);
        break;
    }
}

static void
    felica_cat_labeled_bytes(FuriString* str, const char* label, const uint8_t* data, size_t size) {
    furi_string_cat_printf(str, " %s", label);
    for(size_t i = 0; i < size; i++) {
        furi_string_cat_printf(str, i ? " %02X" : "%02X", data[i]);
    }
    furi_string_cat(str, " |");
}

// AES key version and key of a node line. Both are optional: a line without them (data
// format version 5 and older) describes a node with no AES key.
static bool felica_load_aes_node(const char* line, uint16_t* key_version, uint8_t* key) {
    *key_version = FELICA_KEY_VERSION_UNKNOWN;
    const char* text = strstr(line, FELICA_LABEL_AES_KEY_VERSION);
    if(text && (sscanf(text, FELICA_LABEL_AES_KEY_VERSION "%04hX", key_version) != 1)) {
        return false;
    }
    return felica_load_labeled_bytes_n(line, FELICA_LABEL_AES_KEY, key, FELICA_AES_KEY_SIZE);
}

// AES side of a System line: "Encryption ID: XX" (or None/Unknown), the System's AES key
// version and key, the individualisation code and "System status: ...".
static bool felica_load_system_aes(const char* line, FelicaSystem* system) {
    memset(&system->aes, 0, sizeof(system->aes));
    memset(&system->status, 0, sizeof(system->status));

    const char* text = strstr(line, FELICA_LABEL_ENCRYPTION_ID);
    if(text) {
        FelicaCardRecord record;
        if(!felica_card_record_parse(text + strlen(FELICA_LABEL_ENCRYPTION_ID), &record) ||
           ((record.state == FelicaPollingDataPresent) && (record.length != 1))) {
            return false;
        }
        system->aes.state = record.state;
        system->aes.encryption_id = record.data[0];
    }
    if(!felica_load_aes_node(line, &system->aes.key_version, system->aes.key)) return false;
    if(!felica_load_labeled_bytes_n(
           line, FELICA_LABEL_AES_INDIVIDUAL, system->aes.individual_key, FELICA_AES_KEY_SIZE)) {
        return false;
    }
    text = strstr(line, FELICA_LABEL_SYSTEM_STATUS);
    if(text &&
       !felica_card_record_parse(text + strlen(FELICA_LABEL_SYSTEM_STATUS), &system->status)) {
        return false;
    }
    return true;
}

// "XX XX", "None" (the card returns no Request Data) or "Unknown" (never asked).
static bool felica_polling_data_parse(const char* text, FelicaPollingData* polling_data) {
    memset(polling_data, 0, sizeof(*polling_data));
    if(strcmp(text, FELICA_POLLING_DATA_UNKNOWN_TEXT) == 0) {
        polling_data->state = FelicaPollingDataUnknown;
        return true;
    }
    if(strcmp(text, FELICA_POLLING_DATA_ABSENT_TEXT) == 0) {
        polling_data->state = FelicaPollingDataAbsent;
        return true;
    }
    if((strlen(text) != 5) || (text[2] != ' ') ||
       !hex_char_to_uint8(text[0], text[1], &polling_data->data[0]) ||
       !hex_char_to_uint8(text[3], text[4], &polling_data->data[1])) {
        return false;
    }
    polling_data->state = FelicaPollingDataPresent;
    return true;
}

static void felica_polling_data_print(const FelicaPollingData* polling_data, FuriString* str) {
    switch(polling_data->state) {
    case FelicaPollingDataPresent:
        furi_string_printf(str, "%02X %02X", polling_data->data[0], polling_data->data[1]);
        break;
    case FelicaPollingDataAbsent:
        furi_string_set(str, FELICA_POLLING_DATA_ABSENT_TEXT);
        break;
    default:
        furi_string_set(str, FELICA_POLLING_DATA_UNKNOWN_TEXT);
        break;
    }
}

bool felica_load(FelicaData* data, FlipperFormat* ff, uint32_t version) {
    furi_check(data);

    bool parsed = false;
    bool data_valid = true;
    uint32_t data_format_version = 0;
    FuriString* str_key_buffer = furi_string_alloc();
    FuriString* str_data_buffer = furi_string_alloc();

    // Header
    do {
        if(version < NFC_UNIFIED_FORMAT_VERSION) break;

        if(!flipper_format_read_uint32(ff, FELICA_DATA_FORMAT_VERSION, &data_format_version, 1))
            break;

        // V1 saving function always treated everything as Felica Lite
        // So we load the blocks as if everything is Felica Lite

        if(!flipper_format_read_hex(ff, FELICA_MANUFACTURE_ID, data->idm.data, FELICA_IDM_SIZE))
            break;
        if(!flipper_format_read_hex(
               ff, FELICA_MANUFACTURE_PARAMETER, data->pmm.data, FELICA_PMM_SIZE))
            break;

        felica_get_workflow_type(data);
        if(data_format_version == 1) {
            data->workflow_type = FelicaLite;
        }
        parsed = true;
    } while(false);

    if(!parsed) {
        furi_string_free(str_key_buffer);
        furi_string_free(str_data_buffer);
        return false;
    }

    switch(data->workflow_type) {
    case FelicaLite:
        // Blocks data
        do {
            uint32_t blocks_total = 0;
            uint32_t blocks_read = 0;
            if(!flipper_format_read_uint32(ff, "Blocks total", &blocks_total, 1)) break;
            if(!flipper_format_read_uint32(ff, "Blocks read", &blocks_read, 1)) break;
            if((blocks_total > FELICA_BLOCKS_TOTAL_COUNT) || (blocks_read > blocks_total)) {
                parsed = false;
                break;
            }
            data->blocks_total = (uint8_t)blocks_total;
            data->blocks_read = (uint8_t)blocks_read;

            for(uint8_t i = 0; i < data->blocks_total; i++) {
                furi_string_printf(str_data_buffer, "Block %d", i);
                if(!flipper_format_read_hex(
                       ff,
                       furi_string_get_cstr(str_data_buffer),
                       (&data->data.dump[i * sizeof(FelicaBlock)]),
                       sizeof(FelicaBlock))) {
                    break;
                }
            }
        } while(false);
        break;
    case FelicaStandard:
        // Key versions and area end codes appeared in version 3
        const bool has_key_versions = data_format_version >= 3;
        const bool has_system_key_version = data_format_version >= 4;

        // The Polling communication performance appeared in version 5. Older dumps
        // leave it unknown, and the listener then falls back to a default.
        memset(&data->comm_performance, 0, sizeof(data->comm_performance));
        if(data_format_version >= 5) {
            if(!flipper_format_read_string(ff, FELICA_POLLING_COMM_PERFORMANCE, str_data_buffer) ||
               !felica_polling_data_parse(
                   furi_string_get_cstr(str_data_buffer), &data->comm_performance)) {
                FURI_LOG_E("Felica", "Missing or invalid " FELICA_POLLING_COMM_PERFORMANCE);
                data_valid = false;
                break;
            }
        }

        // The answer to Request Specification Version appeared in version 6.
        memset(&data->spec_version, 0, sizeof(data->spec_version));
        if(data_format_version >= 6) {
            if(!flipper_format_read_string(ff, FELICA_SPECIFICATION_VERSION, str_data_buffer) ||
               !felica_card_record_parse(
                   furi_string_get_cstr(str_data_buffer), &data->spec_version)) {
                FURI_LOG_E("Felica", "Missing or invalid " FELICA_SPECIFICATION_VERSION);
                data_valid = false;
                break;
            }
        }

        uint32_t systems_total = 0;
        if(!flipper_format_read_uint32(ff, "System found", &systems_total, 1)) break;
        if(systems_total == 0) break;

        simple_array_init(data->systems, systems_total);

        for(uint8_t sys_idx = 0; sys_idx < systems_total; sys_idx++) {
            FelicaSystem* system = simple_array_get(data->systems, sys_idx);
            uint16_t system_code = 0;

            furi_string_reset(str_key_buffer);
            furi_string_reset(str_data_buffer);
            furi_string_printf(str_key_buffer, "System %02X", sys_idx);
            if(!flipper_format_read_string(
                   ff, furi_string_get_cstr(str_key_buffer), str_data_buffer))
                break;

            system->key_version = FELICA_KEY_VERSION_UNKNOWN;
            if(has_key_versions) {
                uint16_t stored_key_version = FELICA_KEY_VERSION_UNKNOWN;
                if(sscanf(
                       furi_string_get_cstr(str_data_buffer),
                       "%04hX | Key version %04hX |",
                       &system_code,
                       &stored_key_version) != 2) {
                    break;
                }
                if(has_system_key_version) {
                    system->key_version = stored_key_version;
                }
            } else {
                if(sscanf(furi_string_get_cstr(str_data_buffer), "%04hX", &system_code) != 1) {
                    break;
                }
            }

            system->system_code = system_code;
            system->system_code_idx = sys_idx;

            // Try to read system key (optional, default zeros for backward compat)
            if(!felica_load_labeled_bytes(
                   furi_string_get_cstr(str_data_buffer), "System key: ", system->system_key)) {
                FURI_LOG_E(
                    "Felica",
                    "Invalid "
                    "System key: "
                    "value");
                data_valid = false;
                break;
            }

            // Try to read IDi (optional, default zeros for backward compat)
            if(!felica_load_labeled_bytes(
                   furi_string_get_cstr(str_data_buffer), "IDi: ", system->idi)) {
                FURI_LOG_E(
                    "Felica",
                    "Invalid "
                    "IDi: "
                    "value");
                data_valid = false;
                break;
            }

            // Try to read PMi (optional, default zeros for backward compat)
            if(!felica_load_labeled_bytes(
                   furi_string_get_cstr(str_data_buffer), "PMi: ", system->pmi)) {
                FURI_LOG_E(
                    "Felica",
                    "Invalid "
                    "PMi: "
                    "value");
                data_valid = false;
                break;
            }

            // AES side of the System (optional, a System without it has no AES)
            if(!felica_load_system_aes(furi_string_get_cstr(str_data_buffer), system)) {
                FURI_LOG_E("Felica", "Invalid AES data of System %02X", sys_idx);
                data_valid = false;
                break;
            }

            // Areas
            do {
                uint32_t area_count = 0;
                if(!flipper_format_read_uint32(ff, "Area found", &area_count, 1)) break;
                if(area_count == 0) break;

                simple_array_init(system->areas, area_count);

                furi_string_reset(str_key_buffer);
                furi_string_reset(str_data_buffer);
                for(uint16_t i = 0; i < area_count; i++) {
                    furi_string_printf(str_key_buffer, "Area %03X", i);
                    if(!flipper_format_read_string(
                           ff, furi_string_get_cstr(str_key_buffer), str_data_buffer)) {
                        break;
                    }
                    FelicaArea* area = simple_array_get(system->areas, i);
                    if(has_key_versions) {
                        if(sscanf(
                               furi_string_get_cstr(str_data_buffer),
                               "| Code %04hX | End %04hX | Services #%03hX-#%03hX | Key version %04hX |",
                               &area->code,
                               &area->end_code,
                               &area->first_idx,
                               &area->last_idx,
                               &area->key_version) != 5) {
                            break;
                        }
                    } else {
                        // Version 2 knew neither the area end code nor its key version
                        area->end_code = FELICA_AREA_END_CODE_UNKNOWN;
                        area->key_version = FELICA_KEY_VERSION_UNKNOWN;
                        if(sscanf(
                               furi_string_get_cstr(str_data_buffer),
                               "| Code %04hX | Services #%03hX-#%03hX |",
                               &area->code,
                               &area->first_idx,
                               &area->last_idx) != 3) {
                            break;
                        }
                    }

                    // Optional area key (default zeros)
                    if(!felica_load_labeled_bytes(
                           furi_string_get_cstr(str_data_buffer), "Key: ", area->key)) {
                        FURI_LOG_E(
                            "Felica",
                            "Invalid "
                            "Key: "
                            "value");
                        data_valid = false;
                        break;
                    }
                    if(!felica_load_aes_node(
                           furi_string_get_cstr(str_data_buffer),
                           &area->aes_key_version,
                           area->aes_key)) {
                        FURI_LOG_E("Felica", "Invalid AES key of Area %03X", i);
                        data_valid = false;
                        break;
                    }
                }
            } while(false);

            // Services
            do {
                uint32_t service_count = 0;
                if(!flipper_format_read_uint32(ff, "Service found", &service_count, 1)) break;
                if(service_count == 0) break;

                simple_array_init(system->services, service_count);

                furi_string_reset(str_key_buffer);
                furi_string_reset(str_data_buffer);
                for(uint16_t i = 0; i < service_count; i++) {
                    furi_string_printf(str_key_buffer, "Service %03X", i);
                    if(!flipper_format_read_string(
                           ff, furi_string_get_cstr(str_key_buffer), str_data_buffer)) {
                        break;
                    }
                    FelicaService* service = simple_array_get(system->services, i);

                    // all unread in the beginning. reserved for future block load
                    if(sscanf(
                           furi_string_get_cstr(str_data_buffer),
                           "| Code %04hX |",
                           &service->code) != 1) {
                        break;
                    }
                    service->attr = service->code & 0x3F;

                    // The key version trails the human readable attribute text,
                    // so it can not be picked up by the sscanf above
                    service->key_version = FELICA_KEY_VERSION_UNKNOWN;
                    if(has_key_versions) {
                        const char* svc_kv_ptr =
                            strstr(furi_string_get_cstr(str_data_buffer), "Key version ");
                        if(!svc_kv_ptr ||
                           sscanf(svc_kv_ptr, "Key version %04hX", &service->key_version) != 1) {
                            break;
                        }
                    }

                    // Optional service key (default zeros)
                    if(!felica_load_labeled_bytes(
                           furi_string_get_cstr(str_data_buffer), "Key: ", service->key)) {
                        FURI_LOG_E(
                            "Felica",
                            "Invalid "
                            "Key: "
                            "value");
                        data_valid = false;
                        break;
                    }
                    if(!felica_load_aes_node(
                           furi_string_get_cstr(str_data_buffer),
                           &service->aes_key_version,
                           service->aes_key)) {
                        FURI_LOG_E("Felica", "Invalid AES key of Service %03X", i);
                        data_valid = false;
                        break;
                    }
                }
            } while(false);

            // Public blocks
            do {
                furi_string_reset(str_data_buffer);
                furi_string_reset(str_key_buffer);
                uint32_t public_block_count = 0;
                if(!flipper_format_read_uint32(ff, "Public blocks read", &public_block_count, 1))
                    break;
                if(public_block_count == 0) break;

                simple_array_init(system->public_blocks, public_block_count);
                memset(
                    simple_array_get_data(system->public_blocks),
                    0,
                    public_block_count * sizeof(FelicaPublicBlock));
                for(uint16_t i = 0; i < public_block_count; i++) {
                    furi_string_printf(str_key_buffer, "Block %04X", i);
                    if(!flipper_format_read_string(
                           ff, furi_string_get_cstr(str_key_buffer), str_data_buffer)) {
                        FURI_LOG_E("Felica", "Failed to read public block entry %04X", i);
                        break;
                    }

                    char service_code_text[5] = {};
                    char block_idx_text[3] = {};
                    if(sscanf(
                           furi_string_get_cstr(str_data_buffer),
                           "| Service code %4s | Block index %2s |",
                           service_code_text,
                           block_idx_text) != 2) {
                        FURI_LOG_E(
                            "Felica",
                            "Failed to parse public block entry %04X: %s",
                            i,
                            furi_string_get_cstr(str_data_buffer));
                        break;
                    }

                    // sscanf only splits the fields; each hex byte is converted
                    // explicitly. The Block index used to be read with %02hhX, which the
                    // firmware's libc does not convert reliably (indices came back wrong
                    // and old shadow files hold the result, see the duplicate check).
                    uint8_t service_code_hi = 0;
                    uint8_t service_code_lo = 0;
                    uint8_t block_idx = 0;
                    if(!hex_char_to_uint8(
                           service_code_text[0], service_code_text[1], &service_code_hi) ||
                       !hex_char_to_uint8(
                           service_code_text[2], service_code_text[3], &service_code_lo) ||
                       !hex_char_to_uint8(block_idx_text[0], block_idx_text[1], &block_idx)) {
                        FURI_LOG_E(
                            "Felica",
                            "Failed to parse public block entry %04X: %s",
                            i,
                            furi_string_get_cstr(str_data_buffer));
                        break;
                    }

                    FelicaPublicBlock* public_block = simple_array_get(system->public_blocks, i);
                    public_block->service_code = ((uint16_t)service_code_hi << 8) |
                                                 service_code_lo;
                    public_block->block_idx = block_idx;

                    // A service cannot contain the same block number more than once.
                    // Old firmware parsed hexadecimal indices as decimal before writing
                    // a shadow file, producing duplicates such as 00 for 0A through 0F.
                    // Reject that shadow so the NFC app can fall back to the original dump.
                    bool duplicate = false;
                    for(uint16_t j = 0; j < i; j++) {
                        const FelicaPublicBlock* previous =
                            simple_array_cget(system->public_blocks, j);
                        if((previous->service_code == public_block->service_code) &&
                           (previous->block_idx == public_block->block_idx)) {
                            FURI_LOG_E(
                                "Felica",
                                "Duplicate public block: entry=%04X previous=%04X service=%04X block=%02X",
                                i,
                                j,
                                public_block->service_code,
                                public_block->block_idx);
                            duplicate = true;
                            data_valid = false;
                            break;
                        }
                    }
                    if(duplicate) break;

                    size_t needle = furi_string_search_str(str_data_buffer, "Data: ");
                    if(needle == FURI_STRING_FAILURE) {
                        FURI_LOG_E("Felica", "Missing data in public block entry %04X", i);
                        break;
                    }
                    needle += 6; // length of "Data: " = 6
                    furi_string_mid(str_data_buffer, needle, 3 * FELICA_DATA_BLOCK_SIZE);
                    furi_string_replace_all(str_data_buffer, " ", "");
                    if(!hex_chars_to_uint8(
                           furi_string_get_cstr(str_data_buffer), public_block->block.data)) {
                        FURI_LOG_E("Felica", "Invalid data in public block entry %04X", i);
                        break;
                    }

                    furi_string_reset(str_data_buffer);
                    for(size_t j = 0; j < FELICA_DATA_BLOCK_SIZE; j++) {
                        furi_string_cat_printf(
                            str_data_buffer, "%02X ", public_block->block.data[j]);
                    }
                }
            } while(false);
        }
        break;
    default:
        break;
    }

    furi_string_free(str_key_buffer);
    furi_string_free(str_data_buffer);

    return parsed && data_valid;
}

bool felica_save(const FelicaData* data, FlipperFormat* ff) {
    furi_check(data);

    bool saved = false;
    FuriString* str_data_buffer = furi_string_alloc();
    FuriString* str_key_buffer = furi_string_alloc();
    do {
        // Header
        if(!flipper_format_write_comment_cstr(ff, FELICA_PROTOCOL_NAME " specific data")) break;
        if(!flipper_format_write_uint32(
               ff, FELICA_DATA_FORMAT_VERSION, &felica_data_format_version, 1))
            break;
        if(!flipper_format_write_hex(ff, FELICA_MANUFACTURE_ID, data->idm.data, FELICA_IDM_SIZE))
            break;
        if(!flipper_format_write_hex(
               ff, FELICA_MANUFACTURE_PARAMETER, data->pmm.data, FELICA_PMM_SIZE))
            break;

        saved = true;

        felica_get_ic_name(data, str_data_buffer);
        furi_string_replace_all(str_data_buffer, "\n", " ");
        if(!flipper_format_write_string(ff, "IC Type", str_data_buffer)) break;
        if(!flipper_format_write_empty_line(ff)) break;
    } while(false);

    switch(data->workflow_type) {
    case FelicaLite:
        if(!flipper_format_write_comment_cstr(ff, "Felica Lite specific data")) break;
        // Blocks count
        do {
            uint32_t blocks_total = data->blocks_total;
            uint32_t blocks_read = data->blocks_read;
            if(!flipper_format_write_uint32(ff, "Blocks total", &blocks_total, 1)) break;
            if(!flipper_format_write_uint32(ff, "Blocks read", &blocks_read, 1)) break;

            // Blocks data
            furi_string_reset(str_data_buffer);
            furi_string_reset(str_key_buffer);
            for(uint8_t i = 0; i < blocks_total; i++) {
                furi_string_printf(str_key_buffer, "Block %d", i);
                if(!flipper_format_write_hex(
                       ff,
                       furi_string_get_cstr(str_key_buffer),
                       (&data->data.dump[i * sizeof(FelicaBlock)]),
                       sizeof(FelicaBlock))) {
                    saved = false;
                    break;
                }
            }
        } while(false);
        break;

    case FelicaStandard:
        if(!flipper_format_write_comment_cstr(ff, "Felica Standard specific data")) break;
        // Request Data of the card's answer to Polling Request Code 02: two bytes,
        // "None" if the card returns none, "Unknown" if it was never asked
        felica_polling_data_print(&data->comm_performance, str_data_buffer);
        if(!flipper_format_write_string(ff, FELICA_POLLING_COMM_PERFORMANCE, str_data_buffer)) {
            saved = false;
            break;
        }
        // Body of the card's answer to Request Specification Version, "None" if the card
        // does not know the command, "Unknown" if it was never asked
        furi_string_reset(str_data_buffer);
        felica_card_record_print(&data->spec_version, str_data_buffer);
        if(!flipper_format_write_string(ff, FELICA_SPECIFICATION_VERSION, str_data_buffer)) {
            saved = false;
            break;
        }
        uint32_t systems_count = simple_array_get_count(data->systems);
        if(!flipper_format_write_uint32(ff, "System found", &systems_count, 1)) break;
        for(uint32_t sys_idx = 0; sys_idx < systems_count; sys_idx++) {
            FelicaSystem* system = simple_array_get(data->systems, sys_idx);

            furi_string_reset(str_data_buffer);
            furi_string_reset(str_key_buffer);
            furi_string_printf(str_key_buffer, "\n\nSystem %02X", (uint8_t)sys_idx);
            furi_string_printf(
                str_data_buffer,
                "%04X | Key version %04X | System key: %02X %02X %02X %02X %02X %02X %02X %02X | IDi: %02X %02X %02X %02X %02X %02X %02X %02X | PMi: %02X %02X %02X %02X %02X %02X %02X %02X |",
                system->system_code,
                system->key_version,
                system->system_key[0],
                system->system_key[1],
                system->system_key[2],
                system->system_key[3],
                system->system_key[4],
                system->system_key[5],
                system->system_key[6],
                system->system_key[7],
                system->idi[0],
                system->idi[1],
                system->idi[2],
                system->idi[3],
                system->idi[4],
                system->idi[5],
                system->idi[6],
                system->idi[7],
                system->pmi[0],
                system->pmi[1],
                system->pmi[2],
                system->pmi[3],
                system->pmi[4],
                system->pmi[5],
                system->pmi[6],
                system->pmi[7]);
            // AES side: encryption identifier of Request Service v2 ("None" for a System
            // without AES), AES System key and its version, individualisation code, and
            // the body of the answer to Get System Status
            furi_string_cat(str_data_buffer, " " FELICA_LABEL_ENCRYPTION_ID);
            const FelicaCardRecord encryption_id = {
                .state = system->aes.state,
                .length = 1,
                .data = {system->aes.encryption_id},
            };
            felica_card_record_print(&encryption_id, str_data_buffer);
            furi_string_cat_printf(
                str_data_buffer,
                " | " FELICA_LABEL_AES_KEY_VERSION "%04X |",
                system->aes.key_version);
            felica_cat_labeled_bytes(
                str_data_buffer, FELICA_LABEL_AES_KEY, system->aes.key, FELICA_AES_KEY_SIZE);
            felica_cat_labeled_bytes(
                str_data_buffer,
                FELICA_LABEL_AES_INDIVIDUAL,
                system->aes.individual_key,
                FELICA_AES_KEY_SIZE);
            furi_string_cat(str_data_buffer, " " FELICA_LABEL_SYSTEM_STATUS);
            felica_card_record_print(&system->status, str_data_buffer);
            furi_string_cat(str_data_buffer, " |");
            if(!flipper_format_write_string(
                   ff, furi_string_get_cstr(str_key_buffer), str_data_buffer))
                break;
            if(!flipper_format_write_empty_line(ff)) break;

            do {
                uint32_t area_count = simple_array_get_count(system->areas);
                uint32_t service_count = simple_array_get_count(system->services);
                // Note: The theoretical max area/service count is 2^10
                // So uint16_t is already enough for practical usage
                // The following key index print will use %03X because 12 bits are enough to cover 0-1023

                // Area count
                if(!flipper_format_write_uint32(ff, "Area found", &area_count, 1)) break;

                // Area data
                furi_string_reset(str_data_buffer);
                furi_string_reset(str_key_buffer);
                for(uint16_t i = 0; i < area_count; i++) {
                    FelicaArea* area = simple_array_get(system->areas, i);
                    furi_string_printf(str_key_buffer, "Area %03X", i);
                    furi_string_printf(
                        str_data_buffer,
                        "| Code %04X | End %04X | Services #%03X-#%03X | Key version %04X | Key: %02X %02X %02X %02X %02X %02X %02X %02X |",
                        area->code,
                        area->end_code,
                        area->first_idx,
                        area->last_idx,
                        area->key_version,
                        area->key[0],
                        area->key[1],
                        area->key[2],
                        area->key[3],
                        area->key[4],
                        area->key[5],
                        area->key[6],
                        area->key[7]);
                    furi_string_cat_printf(
                        str_data_buffer,
                        " " FELICA_LABEL_AES_KEY_VERSION "%04X |",
                        area->aes_key_version);
                    felica_cat_labeled_bytes(
                        str_data_buffer, FELICA_LABEL_AES_KEY, area->aes_key, FELICA_AES_KEY_SIZE);
                    if(!flipper_format_write_string(
                           ff, furi_string_get_cstr(str_key_buffer), str_data_buffer))
                        break;
                }
                if(!flipper_format_write_empty_line(ff)) break;

                // Service count
                if(!flipper_format_write_uint32(ff, "Service found", &service_count, 1)) break;

                // Service data
                furi_string_reset(str_data_buffer);
                furi_string_reset(str_key_buffer);
                for(uint16_t i = 0; i < service_count; i++) {
                    FelicaService* service = simple_array_get(system->services, i);
                    furi_string_printf(str_key_buffer, "Service %03X", i);
                    furi_string_printf(
                        str_data_buffer,
                        "| Code %04X | Attrib. %02X ",
                        service->code,
                        service->attr);
                    felica_service_get_attribute_string(service, str_data_buffer);
                    furi_string_cat_printf(
                        str_data_buffer,
                        " Key version %04X | Key: %02X %02X %02X %02X %02X %02X %02X %02X |",
                        service->key_version,
                        service->key[0],
                        service->key[1],
                        service->key[2],
                        service->key[3],
                        service->key[4],
                        service->key[5],
                        service->key[6],
                        service->key[7]);
                    furi_string_cat_printf(
                        str_data_buffer,
                        " " FELICA_LABEL_AES_KEY_VERSION "%04X |",
                        service->aes_key_version);
                    felica_cat_labeled_bytes(
                        str_data_buffer,
                        FELICA_LABEL_AES_KEY,
                        service->aes_key,
                        FELICA_AES_KEY_SIZE);
                    if(!flipper_format_write_string(
                           ff, furi_string_get_cstr(str_key_buffer), str_data_buffer))
                        break;
                }
                if(!flipper_format_write_empty_line(ff)) break;

                // Directory tree
                furi_string_reset(str_data_buffer);
                furi_string_reset(str_key_buffer);
                furi_string_printf(
                    str_data_buffer,
                    "\n::: ... are public services\n||| ... are private services");
                felica_write_directory_tree(system, str_data_buffer);
                furi_string_replace_all(str_data_buffer, ":", "+");
                // We use a clearer marker in saved text files
                if(!flipper_format_write_string(ff, "Directory Tree", str_data_buffer)) break;
            } while(false);

            // Public blocks
            do {
                uint32_t public_block_count = simple_array_get_count(system->public_blocks);
                if(!flipper_format_write_uint32(ff, "Public blocks read", &public_block_count, 1))
                    break;
                furi_string_reset(str_data_buffer);
                furi_string_reset(str_key_buffer);
                for(uint16_t i = 0; i < public_block_count; i++) {
                    FelicaPublicBlock* public_block = simple_array_get(system->public_blocks, i);
                    furi_string_printf(str_key_buffer, "Block %04X", i);
                    furi_string_printf(
                        str_data_buffer,
                        "| Service code %04X | Block index %02X | Data: ",
                        public_block->service_code,
                        public_block->block_idx);
                    for(uint8_t j = 0; j < FELICA_DATA_BLOCK_SIZE; j++) {
                        furi_string_cat_printf(
                            str_data_buffer, "%02X ", public_block->block.data[j]);
                    }
                    furi_string_cat_printf(str_data_buffer, "|");
                    if(!flipper_format_write_string(
                           ff, furi_string_get_cstr(str_key_buffer), str_data_buffer))
                        break;
                }
            } while(false);
        }
        break;
    default:
        break;
    }

    // Clean up
    furi_string_free(str_data_buffer);
    furi_string_free(str_key_buffer);

    return saved;
}

bool felica_is_equal(const FelicaData* data, const FelicaData* other) {
    furi_check(data);
    furi_check(other);

    return memcmp(data->idm.data, other->idm.data, sizeof(FelicaIDm)) == 0 &&
           memcmp(data->pmm.data, other->pmm.data, sizeof(FelicaPMm)) == 0 &&
           data->blocks_total == other->blocks_total && data->blocks_read == other->blocks_read &&
           memcmp(&data->data, &other->data, sizeof(data->data)) == 0 &&
           data->comm_performance.state == other->comm_performance.state &&
           memcmp(
               data->comm_performance.data,
               other->comm_performance.data,
               sizeof(data->comm_performance.data)) == 0 &&
           memcmp(&data->spec_version, &other->spec_version, sizeof(data->spec_version)) == 0 &&
           simple_array_is_equal(data->systems, other->systems);
}

const char* felica_get_device_name(const FelicaData* data, NfcDeviceNameType name_type) {
    UNUSED(data);
    UNUSED(name_type);

    return FELICA_DEVICE_NAME;
}

const uint8_t* felica_get_uid(const FelicaData* data, size_t* uid_len) {
    furi_check(data);

    // Consider Manufacturer ID as UID
    if(uid_len) {
        *uid_len = FELICA_IDM_SIZE;
    }

    return data->idm.data;
}

bool felica_set_uid(FelicaData* data, const uint8_t* uid, size_t uid_len) {
    furi_check(data);

    // Consider Manufacturer ID as UID
    const bool uid_valid = uid_len == FELICA_IDM_SIZE;
    if(uid_valid) {
        memcpy(data->idm.data, uid, uid_len);
    }

    return uid_valid;
}

FelicaData* felica_get_base_data(const FelicaData* data) {
    UNUSED(data);
    furi_crash("No base data");
}

void felica_des_ecb_encrypt(const uint8_t* key8, const uint8_t* in8, uint8_t* out8) {
    mbedtls_des_context ctx;
    mbedtls_des_init(&ctx);
    mbedtls_des_setkey_enc(&ctx, key8);
    mbedtls_des_crypt_ecb(&ctx, in8, out8);
    mbedtls_des_free(&ctx);
}

void felica_des_ecb_decrypt(const uint8_t* key8, const uint8_t* in8, uint8_t* out8) {
    mbedtls_des_context ctx;
    mbedtls_des_init(&ctx);
    mbedtls_des_setkey_dec(&ctx, key8);
    mbedtls_des_crypt_ecb(&ctx, in8, out8);
    mbedtls_des_free(&ctx);
}

void felica_des_derive_group_service_key(
    const FelicaSystem* system,
    const uint16_t* area_codes,
    uint8_t n,
    uint8_t* group_key_out) {
    furi_check(system);
    furi_check(group_key_out);

    uint8_t result[8];
    memcpy(result, system->system_key, 8);

    for(uint8_t i = 0; i < n; i++) {
        // The system node (FFFF) is a key-bearing node in its own right: naming it in the
        // area list folds the system key in again, exactly as the reader does.
        if(area_codes[i] == 0xFFFF) {
            uint8_t tmp[8];
            felica_des_ecb_encrypt(system->system_key, result, tmp);
            memcpy(result, tmp, 8);
            continue;
        }
        uint32_t area_count = simple_array_get_count(system->areas);
        for(uint32_t j = 0; j < area_count; j++) {
            const FelicaArea* area = simple_array_cget(system->areas, j);
            if(area->code == area_codes[i]) {
                uint8_t tmp[8];
                felica_des_ecb_encrypt(area->key, result, tmp);
                memcpy(result, tmp, 8);
                break;
            }
        }
    }
    memcpy(group_key_out, result, 8);
}

void felica_des_derive_user_service_key(
    const uint8_t* group_key,
    const FelicaSystem* system,
    const uint16_t* service_codes,
    uint8_t o,
    uint8_t* user_key_out) {
    furi_check(group_key);
    furi_check(system);
    furi_check(user_key_out);

    uint8_t result[8];
    memcpy(result, group_key, 8);

    // Each entry in the service-code list is a FeliCa node code. It may reference a
    // Service (use its service key), an Area (use its area key), or the System itself
    // via the 0xFFFF wildcard (use the system key). The user service key degenerates
    // by encrypting the running value with each referenced node's key in order.
    for(uint8_t i = 0; i < o; i++) {
        const uint16_t code = service_codes[i];
        const uint8_t* node_key = NULL;

        if(code == 0xFFFF) {
            node_key = system->system_key;
        } else {
            bool is_key_free_service = false;
            uint32_t svc_count = simple_array_get_count(system->services);
            for(uint32_t j = 0; j < svc_count; j++) {
                const FelicaService* svc = simple_array_cget(system->services, j);
                if(svc->code == code) {
                    // An authentication-not-required Service (attribute bit 0 set) may be
                    // named so the session can reach its data, but it adds no layer to the
                    // key chain: Kuser is folded from key-bearing nodes only. Folding its
                    // stored key in as well makes every reader that lists one fail Auth2.
                    if(felica_service_attr_needs_auth((uint8_t)(code & 0x3F))) {
                        node_key = svc->key;
                    } else {
                        is_key_free_service = true;
                    }
                    break;
                }
            }
            if(node_key == NULL && !is_key_free_service) {
                uint32_t area_count = simple_array_get_count(system->areas);
                for(uint32_t j = 0; j < area_count; j++) {
                    const FelicaArea* area = simple_array_cget(system->areas, j);
                    if(area->code == code) {
                        node_key = area->key;
                        break;
                    }
                }
            }
        }

        if(node_key != NULL) {
            uint8_t tmp[8];
            felica_des_ecb_encrypt(node_key, result, tmp);
            memcpy(result, tmp, 8);
        }
    }
    memcpy(user_key_out, result, 8);
}

static void felica_reverse_copy_block(const uint8_t* array, uint8_t* reverse_array) {
    furi_assert(array);
    furi_assert(reverse_array);

    for(int i = 0; i < 8; i++) {
        reverse_array[i] = array[7 - i];
    }
}

void felica_calculate_session_key(
    mbedtls_des3_context* ctx,
    const uint8_t* ck,
    const uint8_t* rc,
    uint8_t* out) {
    furi_check(ctx);
    furi_check(ck);
    furi_check(rc);
    furi_check(out);

    uint8_t iv[8];
    memset(iv, 0, 8);

    uint8_t ck_reversed[16];
    felica_reverse_copy_block(ck, ck_reversed);
    felica_reverse_copy_block(ck + 8, ck_reversed + 8);

    uint8_t rc_reversed[16];
    felica_reverse_copy_block(rc, rc_reversed);
    felica_reverse_copy_block(rc + 8, rc_reversed + 8);

    mbedtls_des3_set2key_enc(ctx, ck_reversed);
    mbedtls_des3_crypt_cbc(ctx, MBEDTLS_DES_ENCRYPT, FELICA_DATA_BLOCK_SIZE, iv, rc_reversed, out);
}

static bool felica_calculate_mac(
    mbedtls_des3_context* ctx,
    const uint8_t* session_key,
    const uint8_t* rc,
    const uint8_t* first_block,
    const uint8_t* data,
    const size_t length,
    uint8_t* mac) {
    furi_check((length % 8) == 0);

    uint8_t reverse_data[8];
    uint8_t iv[8];
    uint8_t out[8];
    mbedtls_des3_set2key_enc(ctx, session_key);

    felica_reverse_copy_block(rc, iv);
    felica_reverse_copy_block(first_block, reverse_data);
    uint8_t i = 0;
    bool error = false;
    do {
        if(mbedtls_des3_crypt_cbc(ctx, MBEDTLS_DES_ENCRYPT, 8, iv, reverse_data, out) == 0) {
            memcpy(iv, out, sizeof(iv));
            felica_reverse_copy_block(data + i, reverse_data);
            i += 8;
        } else {
            error = true;
            break;
        }
    } while(i <= length);

    if(!error) {
        felica_reverse_copy_block(out, mac);
    }
    return !error;
}

static void felica_prepare_first_block(
    FelicaMACType operation_type,
    const uint8_t* blocks,
    const uint8_t block_count,
    uint8_t* out) {
    furi_check(blocks);
    furi_check(out);
    if(operation_type == FelicaMACTypeRead) {
        memset(out, 0xFF, 8);
        for(uint8_t i = 0, j = 0; i < block_count; i++, j += 2) {
            out[j] = blocks[i];
            out[j + 1] = 0;
        }
    } else {
        furi_check(block_count == 4);
        memset(out, 0, 8);
        out[0] = blocks[0];
        out[1] = blocks[1];
        out[2] = blocks[2];
        out[4] = blocks[3];
        out[6] = FELICA_BLOCK_INDEX_MAC_A;
    }
}

bool felica_check_mac(
    mbedtls_des3_context* ctx,
    const uint8_t* session_key,
    const uint8_t* rc,
    const uint8_t* blocks,
    const uint8_t block_count,
    uint8_t* data) {
    furi_check(ctx);
    furi_check(session_key);
    furi_check(rc);
    furi_check(blocks);
    furi_check(data);

    uint8_t mac[8];
    felica_calculate_mac_read(ctx, session_key, rc, blocks, block_count, data, mac);

    uint8_t mac_offset = FELICA_DATA_BLOCK_SIZE * (block_count - 1);
    uint8_t* mac_ptr = data + mac_offset;
    return !memcmp(mac, mac_ptr, 8);
}

void felica_calculate_mac_read(
    mbedtls_des3_context* ctx,
    const uint8_t* session_key,
    const uint8_t* rc,
    const uint8_t* blocks,
    const uint8_t block_count,
    const uint8_t* data,
    uint8_t* mac) {
    furi_check(ctx);
    furi_check(session_key);
    furi_check(rc);
    furi_check(blocks);
    furi_check(data);
    furi_check(mac);

    uint8_t first_block[8];
    felica_prepare_first_block(FelicaMACTypeRead, blocks, block_count, first_block);
    uint8_t data_size_without_mac = FELICA_DATA_BLOCK_SIZE * (block_count - 1);
    felica_calculate_mac(ctx, session_key, rc, first_block, data, data_size_without_mac, mac);
}

void felica_calculate_mac_write(
    mbedtls_des3_context* ctx,
    const uint8_t* session_key,
    const uint8_t* rc,
    const uint8_t* wcnt,
    const uint8_t* data,
    uint8_t* mac) {
    furi_check(ctx);
    furi_check(session_key);
    furi_check(rc);
    furi_check(wcnt);
    furi_check(data);
    furi_check(mac);

    const uint8_t WCNT_length = 3;
    uint8_t block_data[WCNT_length + 1];
    uint8_t first_block[8];

    memcpy(block_data, wcnt, WCNT_length);
    block_data[3] = FELICA_BLOCK_INDEX_STATE;
    felica_prepare_first_block(FelicaMACTypeWrite, block_data, WCNT_length + 1, first_block);

    uint8_t session_swapped[FELICA_DATA_BLOCK_SIZE];
    memcpy(session_swapped, session_key + 8, 8);
    memcpy(session_swapped + 8, session_key, 8);
    felica_calculate_mac(ctx, session_swapped, rc, first_block, data, FELICA_DATA_BLOCK_SIZE, mac);
}

void felica_write_directory_tree(const FelicaSystem* system, FuriString* str) {
    furi_check(system);
    furi_check(str);

    furi_string_cat_str(str, "\n");

    uint16_t area_last_stack[8];
    uint8_t depth = 0;

    size_t area_iter = 0;
    const size_t area_count = simple_array_get_count(system->areas);
    const size_t service_count = simple_array_get_count(system->services);

    for(size_t svc_idx = 0; svc_idx < service_count; ++svc_idx) {
        while(area_iter < area_count) {
            const FelicaArea* next_area = simple_array_get(system->areas, area_iter);
            if(next_area->first_idx != svc_idx) break;

            for(uint8_t i = 0; i < depth - 1; ++i)
                furi_string_cat_printf(str, "| ");
            furi_string_cat_printf(str, depth ? "|" : "");
            furi_string_cat_printf(str, "- AREA_%04X/\n", next_area->code >> 6);

            area_last_stack[depth++] = next_area->last_idx;
            area_iter++;
        }

        const FelicaService* service = simple_array_get(system->services, svc_idx);
        bool is_public = (service->attr & FELICA_SERVICE_ATTRIBUTE_UNAUTH_READ) != 0;

        for(uint8_t i = 0; i < depth - 1; ++i)
            furi_string_cat_printf(str, is_public ? ": " : "| ");
        furi_string_cat_printf(str, is_public ? ":" : "|");
        furi_string_cat_printf(str, "- serv_%04X\n", service->code);

        if(depth && svc_idx >= area_last_stack[depth - 1]) depth--;
    }
}

void felica_get_workflow_type(FelicaData* data) {
    // Reference: Proxmark3 repo
    uint8_t rom_type = data->pmm.data[0];
    uint8_t workflow_type = data->pmm.data[1];
    if(workflow_type <= 0x48) {
        // More liberal check because most of these should be treated as FeliCa Standard, regardless of mobile or not.
        data->workflow_type = FelicaStandard;
    } else {
        switch(workflow_type) {
        case 0xA2:
            data->workflow_type = FelicaStandard;
            break;
        case 0xF0:
        case 0xF1:
        case 0xF2: // 0xF2 => FeliCa Link RC-S967 in Lite-S Mode or Lite-S HT Mode
            data->workflow_type = FelicaLite;
            break;
        case 0xE1: // Felica Link
        case 0xE0: // Felica Plug
            data->workflow_type = FelicaUnknown;
            break;
        case 0xFF:
            if(rom_type == 0xFF) {
                data->workflow_type = FelicaUnknown; // Felica Link
            }
            break;
        default:
            data->workflow_type = FelicaUnknown;
            break;
        }
    }
}

void felica_get_ic_name(const FelicaData* data, FuriString* ic_name) {
    // Reference: Proxmark3 repo
    uint8_t rom_type = data->pmm.data[0];
    uint8_t ic_type = data->pmm.data[1];

    switch(ic_type) {
        // FeliCa Standard Products:
        // odd findings
    case 0x00:
        furi_string_set_str(ic_name, "FeliCa Standard RC-S830");
        break;
    case 0x01:
        furi_string_set_str(ic_name, "FeliCa Standard RC-S915");
        break;
    case 0x02:
        furi_string_set_str(ic_name, "FeliCa Standard RC-S919");
        break;
    case 0x06:
    case 0x07:
        furi_string_set_str(ic_name, "FeliCa Mobile IC,\nChip V1.0");
        break;
    case 0x08:
        furi_string_set_str(ic_name, "FeliCa Standard RC-S952");
        break;
    case 0x09:
        furi_string_set_str(ic_name, "FeliCa Standard RC-S953");
        break;
    case 0x0B:
        furi_string_set_str(ic_name, "FeliCa Standard RC-S9X4,\nJapan Transit IC");
        break;
    case 0x0C:
        furi_string_set_str(ic_name, "FeliCa Standard RC-S954");
        break;
    case 0x0D:
        furi_string_set_str(ic_name, "FeliCa Standard RC-S960");
        break;
    case 0x10:
    case 0x11:
    case 0x12:
    case 0x13:
        furi_string_set_str(ic_name, "FeliCa Mobile IC,\nChip V2.0");
        break;
    case 0x14:
    case 0x15:
        furi_string_set_str(ic_name, "FeliCa Mobile IC,\nChip V3.0");
        break;
    case 0x16:
        furi_string_set_str(ic_name, "FeliCa Mobile IC,\nJapan Transit IC");
        break;
    case 0x17:
        furi_string_set_str(ic_name, "FeliCa Mobile IC,\nChip V4.0");
        break;
    case 0x18:
    case 0x19:
    case 0x1A:
    case 0x1B:
    case 0x1C:
    case 0x1D:
    case 0x1E:
    case 0x1F:
        furi_string_set_str(ic_name, "FeliCa Mobile IC,\nChip V4.1");
        break;
    case 0x20:
        furi_string_set_str(ic_name, "FeliCa Standard RC-S962");
        // RC-S962 has been extensively found in Japan Transit ICs, despite model number not ending in 4
        break;
    case 0x31:
        furi_string_set_str(ic_name, "FeliCa Standard RC-S104,\nJapan Transit IC");
        break;
    case 0x32:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA00/1");
        break;
    case 0x33:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA00/2");
        break;
    case 0x34:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA01/1");
        break;
    case 0x35:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA01/2");
        break;
    case 0x36:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA04/1,\nJapan Transit IC");
        break;
    case 0x3E:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA08/1");
        break;
    case 0x43:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA24/1");
        break;
    case 0x44:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA20/1");
        break;
    case 0x45:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA20/2");
        break;
    case 0x46:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA21/2");
        break;
    case 0x47:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA24/1x1");
        break;
    case 0x48:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA21/2x1");
        break;
    case 0xA2:
        furi_string_set_str(ic_name, "FeliCa Standard RC-SA14");
        break;
    // NFC Dynamic Tag (FeliCa Plug) Products:
    case 0xE0:
        furi_string_set_str(ic_name, "FeliCa Plug RC-S926,\nNFC Dynamic Tag");
        break;
    case 0xE1:
        furi_string_set_str(ic_name, "FeliCa Link RC-S967,\nPlug Mode");
        break;
    case 0xF0:
        furi_string_set_str(ic_name, "FeliCa Lite RC-S965");
        break;
    case 0xF1:
        furi_string_set_str(ic_name, "FeliCa Lite-S RC-S966");
        break;
    case 0xF2:
        furi_string_set_str(ic_name, "FeliCa Link RC-S967,\nLite-S Mode or Lite-S HT Mode");
        break;
    case 0xFF:
        if(rom_type == 0xFF) { // from FeliCa Link User's Manual
            furi_string_set_str(ic_name, "FeliCa Link RC-S967,\nNFC-DEP Mode");
        }
        break;
    default:
        furi_string_printf(
            ic_name,
            "Unknown IC %02X ROM %02X:\nPlease submit an issue on\nGitHub and help us identify.",
            ic_type,
            rom_type);
        break;
    }
}

void felica_service_get_attribute_string(const FelicaService* service, FuriString* str) {
    furi_check(service);
    furi_check(str);

    furi_string_cat_str(
        str, felica_service_attr_needs_auth(service->attr) ? "| Private " : "| Public  ");

    // The sub-attribute bits mean different things on a Purse Service than elsewhere.
    if(felica_service_attr_is_purse(service->attr)) {
        furi_string_cat_str(str, "| Purse  |");
        switch(felica_service_attr_purse_mode(service->attr)) {
        case FELICA_SERVICE_PURSE_MODE_DIRECT:
            furi_string_cat_str(str, " Direct     |");
            break;
        case FELICA_SERVICE_PURSE_MODE_CASHBACK_DECREMENT:
            furi_string_cat_str(str, " Cashback   |");
            break;
        case FELICA_SERVICE_PURSE_MODE_DECREMENT:
            furi_string_cat_str(str, " Decrement  |");
            break;
        default:
            furi_string_cat_str(str, " Read Only  |");
            break;
        }
    } else {
        furi_string_cat_str(
            str, felica_service_attr_is_cyclic(service->attr) ? "| Cyclic |" : "| Random |");
        furi_string_cat_str(
            str,
            felica_service_attr_is_read_only(service->attr) ? " Read Only  |" : " Read/Write |");
    }
}
