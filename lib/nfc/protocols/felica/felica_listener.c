#include "felica_listener_i.h"
#include "felica_listener_standard_i.h"

#include "nfc/protocols/nfc_listener_base.h"
#include <nfc/helpers/felica_crc.h>
#include <nfc/helpers/felica_log.h>
#include <furi_hal_nfc.h>
#include <furi_hal_random.h>
#include <furi_hal_cortex.h>

#define FELICA_LISTENER_RESPONSE_POLLING (0x01U)

#define FELICA_LISTENER_REQUEST_NONE        (0x00U)
#define FELICA_LISTENER_REQUEST_SYSTEM_CODE (0x01U)
#define FELICA_LISTENER_REQUEST_PERFORMANCE (0x02U)

#define FELICA_LISTENER_SYSTEM_CODE_NDEF  (__builtin_bswap16(0x12FCU))
#define FELICA_LISTENER_SYSTEM_CODE_LITES (__builtin_bswap16(0x88B4U))

#define FELICA_LISTENER_PERFORMANCE_VALUE (__builtin_bswap16(0x0083U))

/* Request lengths, LEN byte included (unofficial manual Tables 6.8, 6.14, 6.16, 6.30). */
#define FELICA_LISTENER_IDM_REQUEST_LENGTH_MIN      (10U) // LEN CC IDm(8)
#define FELICA_LISTENER_REQUEST_RESPONSE_LENGTH     (10U) // LEN 04 IDm(8)
#define FELICA_LISTENER_REQUEST_SYSTEM_CODE_LENGTH  (10U) // LEN 0C IDm(8)
#define FELICA_LISTENER_SEARCH_SERVICE_CODE_LENGTH  (12U) // LEN 0A IDm(8) index(2)
#define FELICA_LISTENER_RESET_MODE_LENGTH           (12U) // LEN 3E IDm(8) 0000; reply LEN 3F IDm SF1 SF2
#define FELICA_LISTENER_POLLING_LENGTH              (6U) // LEN 00 SC(2) RC TSN
#define FELICA_LISTENER_AUTHENTICATION2_LENGTH      (18U) // LEN 12 IDm(8) 2B(8)
#define FELICA_LISTENER_REQUEST_SERVICE_NODE_MAX    (32U)
#define FELICA_LISTENER_REQUEST_SERVICE_LIST_OFFSET (11U) // LEN 02 IDm(8) n | NodeCodeList(2n)

#define TAG "FelicaListener"

// Cycle-accurate stamp for measuring how long a command takes to answer. Two register
// reads, so it can stay on the critical path; the reporting happens after transmit.
uint32_t felica_listener_cycles_now(void) {
    return furi_hal_cortex_timer_get(0).start;
}

uint32_t felica_listener_elapsed_us(uint32_t start_cycles) {
    const uint32_t cycles = felica_listener_cycles_now() - start_cycles;
    return cycles / furi_hal_cortex_instructions_per_microsecond();
}

// Hex dumps are only ever consumed at debug level, but formatting one still costs a
// few hundred microseconds. Bail out before touching the buffer when the log level
// would discard the line anyway, and use a nibble table instead of one snprintf per
// byte - a secure Read dump is 64 bytes, which was 64 snprintf calls on the path
// between receiving a command and answering it.
void felica_listener_log_hex(const char* label, const uint8_t* data, size_t len) {
    // Cheap: formats the line and queues it for the writer thread.
    felica_log_buffer(label, data, len);

    if(furi_log_get_level() < FuriLogLevelDebug) return;

    static const char nibble[] = "0123456789ABCDEF";
    const size_t n = len < FELICA_LISTENER_MAX_BUFFER_SIZE ? len : FELICA_LISTENER_MAX_BUFFER_SIZE;
    char hex[FELICA_LISTENER_MAX_BUFFER_SIZE * 2 + 1];
    for(size_t i = 0; i < n; i++) {
        hex[i * 2] = nibble[data[i] >> 4];
        hex[i * 2 + 1] = nibble[data[i] & 0x0F];
    }
    hex[n * 2] = '\0';
    FURI_LOG_D(TAG, "%s (%zu): %s", label, len, hex);
}

FelicaListener* felica_listener_alloc(Nfc* nfc, FelicaData* data) {
    furi_assert(nfc);
    furi_assert(data);

    felica_log_session_start();

    FelicaListener* instance = malloc(sizeof(FelicaListener));
    instance->nfc = nfc;
    instance->data = data;
    instance->tx_buffer = bit_buffer_alloc(FELICA_LISTENER_MAX_BUFFER_SIZE);
    instance->rx_buffer = bit_buffer_alloc(FELICA_LISTENER_MAX_BUFFER_SIZE);

    mbedtls_des3_init(&instance->auth.des_context);
    nfc_set_fdt_listen_fc(instance->nfc, FELICA_FDT_LISTEN_FC);

    memcpy(instance->mc_shadow.data, instance->data->data.fs.mc.data, FELICA_DATA_BLOCK_SIZE);
    instance->data->data.fs.state.data[0] = 0;
    instance->current_system_idx = 0;
    felica_listener_clear_auth_session(instance);
    felica_listener_refill_r2(instance);
    nfc_config(instance->nfc, NfcModeListener, NfcTechFelica);
    // Power-up state is Mode 0 (unofficial manual §5 (2)). Program the automatic
    // SENSF_RES explicitly rather than relying on what nfc_config() left in the chip, so
    // the state felica_listener_set_mode() compares against is the chip's.
    instance->mode = FELICA_LISTENER_MODE_0;
    instance->sensf_res_enabled = false;
    felica_listener_set_mode(instance, FELICA_LISTENER_MODE_0);

    // nfc_listener_alloc() works on a copy of the loaded NFC data. Log the same
    // boundary entries here to catch stale firmware or corruption during that copy.
    if(simple_array_get_count(data->systems) > 0) {
        const FelicaSystem* system = simple_array_cget(data->systems, 0);
        const uint32_t public_block_count = simple_array_get_count(system->public_blocks);
        const uint16_t diagnostic_entries[] = {0x19, 0x1E};
        FURI_LOG_I(TAG, "PBHEX3 listener active: blocks=%lu", public_block_count);
        for(size_t i = 0; i < COUNT_OF(diagnostic_entries); i++) {
            const uint16_t entry = diagnostic_entries[i];
            if(entry >= public_block_count) continue;
            const FelicaPublicBlock* block = simple_array_cget(system->public_blocks, entry);
            FURI_LOG_I(
                TAG,
                "PBHEX3 listener: entry=%04X service=%04X block=%02X",
                entry,
                block->service_code,
                block->block_idx);
        }
    }

    // The PMm is emulated exactly as it was read from the NFC file, including the
    // response-time bytes 2-7.
    // For FeliCa Standard dumps SYS_C (a Lite block) reads 0000, so the chip's automatic
    // SENSF_RES only covers the FFFF wildcard and every real System Code is answered in
    // software by felica_listener_process_polling(). That split is deliberate: handing
    // the chip System 0's own code would let it answer that Polling too, and a frame
    // that also reaches software (as FFFF is seen to) would then be answered twice.
    const uint16_t system_code = *(uint16_t*)data->data.fs.sys_c.data;
    nfc_felica_listener_set_sensf_res_data(
        nfc, data->idm.data, sizeof(data->idm), data->pmm.data, sizeof(data->pmm), system_code);

    return instance;
}

void felica_listener_free(FelicaListener* instance) {
    furi_assert(instance);
    furi_assert(instance->tx_buffer);

    bit_buffer_free(instance->tx_buffer);
    bit_buffer_free(instance->rx_buffer);
    free(instance);

    felica_log_session_stop();
}

void felica_listener_set_callback(
    FelicaListener* listener,
    NfcGenericCallback callback,
    void* context) {
    UNUSED(listener);
    UNUSED(callback);
    UNUSED(context);
}

const FelicaData* felica_listener_get_data(const FelicaListener* instance) {
    furi_assert(instance);
    furi_assert(instance->data);

    return instance->data;
}

static FelicaError felica_listener_command_handler_read(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    const FelicaListenerReadRequest* request = (FelicaListenerReadRequest*)generic_request;
    FURI_LOG_D(TAG, "Read cmd");

    FelicaListenerReadCommandResponse* resp = malloc(
        sizeof(FelicaCommandResponseHeader) + 1 +
        FELICA_LISTENER_READ_BLOCK_COUNT_MAX * FELICA_DATA_BLOCK_SIZE);

    resp->header.response_code = FELICA_LISTENER_RESPONSE_CODE_READ;
    resp->header.idm = request->base.header.idm;
    resp->header.length = sizeof(FelicaCommandResponseHeader);

    if(felica_listener_validate_read_request_and_set_sf(instance, request, &resp->header)) {
        resp->block_count = request->base.header.block_count;
        resp->header.length++;
    } else {
        resp->block_count = 0;
    }

    instance->mac_calc_start = 0;
    memset(instance->requested_blocks, 0, sizeof(instance->requested_blocks));
    const FelicaBlockListElement* item =
        felica_listener_block_list_item_get_first(instance, request);
    for(uint8_t i = 0; i < resp->block_count; i++) {
        instance->requested_blocks[i] = item->block_number;
        FelicaCommanReadBlockHandler handler =
            felica_listener_get_read_block_handler(item->block_number);

        handler(instance, item->block_number, i, resp);

        item = felica_listener_block_list_item_get_next(instance, item);
    }

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, (uint8_t*)resp, resp->header.length);
    free(resp);

    return felica_listener_frame_exchange(instance, instance->tx_buffer);
}

static FelicaError felica_listener_command_handler_write(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    FURI_LOG_D(TAG, "Write cmd");

    const FelicaListenerWriteRequest* request = (FelicaListenerWriteRequest*)generic_request;
    const FelicaListenerWriteBlockData* data_ptr =
        felica_listener_get_write_request_data_pointer(instance, generic_request);

    FelicaListenerWriteCommandResponse* resp = malloc(sizeof(FelicaListenerWriteCommandResponse));

    resp->response_code = FELICA_LISTENER_RESPONSE_CODE_WRITE;
    resp->idm = request->base.header.idm;
    resp->length = sizeof(FelicaListenerWriteCommandResponse);

    if(felica_listener_validate_write_request_and_set_sf(instance, request, data_ptr, resp)) {
        const FelicaBlockListElement* item =
            felica_listener_block_list_item_get_first(instance, request);
        for(uint8_t i = 0; i < request->base.header.block_count; i++) {
            FelicaCommandWriteBlockHandler handler =
                felica_listener_get_write_block_handler(item->block_number);

            handler(instance, item->block_number, &data_ptr->blocks[i]);

            item = felica_listener_block_list_item_get_next(instance, item);
        }
        felica_wcnt_increment(instance->data);
    }

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, (uint8_t*)resp, resp->length);
    free(resp);

    return felica_listener_frame_exchange(instance, instance->tx_buffer);
}

static FelicaError felica_listener_command_handler_request_response(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    UNUSED(generic_request);

    // Response: length(1) + RC(1) + IDm(8) + mode(1) = 11 bytes
    const size_t resp_size = 11;
    uint8_t resp_buf[resp_size];
    resp_buf[0] = (uint8_t)resp_size;
    resp_buf[1] = FELICA_CMD_REQUEST_RESPONSE_RESP;
    const FelicaIDm current_idm = felica_listener_get_current_idm(instance);
    memcpy(resp_buf + 2, current_idm.data, 8);
    resp_buf[10] = instance->mode;

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, resp_buf, resp_size);
    return felica_listener_frame_exchange(instance, instance->tx_buffer);
}

static FelicaError felica_listener_command_handler_request_service(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    const uint8_t* raw = (const uint8_t*)generic_request;
    uint8_t n = raw[10];
    FURI_LOG_D(TAG, "Request Service cmd, n=%u", n);

    // Clamp: response is 11 + 2n bytes; tx buffer is FELICA_LISTENER_MAX_BUFFER_SIZE bytes (incl. 2-byte CRC)
    const uint8_t n_max = (FELICA_LISTENER_MAX_BUFFER_SIZE - 2 - 11) / 2;
    if(n > n_max) n = n_max;

    const FelicaSystem* system = felica_listener_get_current_system(instance);

    size_t resp_size = 11 + (size_t)n * 2;
    uint8_t* resp_buf = malloc(resp_size);
    resp_buf[0] = (uint8_t)resp_size;
    resp_buf[1] = FELICA_CMD_REQUEST_SERVICE_RESP;
    const FelicaIDm current_idm = felica_listener_get_current_idm(instance);
    memcpy(resp_buf + 2, current_idm.data, 8);
    resp_buf[10] = n;

    for(uint8_t i = 0; i < n; i++) {
        uint16_t req_code = (uint16_t)(raw[11 + i * 2] | ((uint16_t)raw[12 + i * 2] << 8));
        uint16_t kv = 0xFFFF;

        if(req_code == 0xFFFF) {
            kv = system ? system->key_version : 0xFFFF;
        } else if(system) {
            uint32_t area_count = simple_array_get_count(system->areas);
            for(uint32_t j = 0; j < area_count; j++) {
                const FelicaArea* area = simple_array_cget(system->areas, j);
                if(area->code == req_code) {
                    kv = area->key_version;
                    break;
                }
            }
            if(kv == 0xFFFF) {
                uint32_t svc_count = simple_array_get_count(system->services);
                for(uint32_t j = 0; j < svc_count; j++) {
                    const FelicaService* svc = simple_array_cget(system->services, j);
                    if(svc->code == req_code) {
                        kv = svc->key_version;
                        break;
                    }
                }
            }
        }

        resp_buf[11 + i * 2] = (uint8_t)(kv & 0xFF);
        resp_buf[12 + i * 2] = (uint8_t)(kv >> 8);
    }

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, resp_buf, resp_size);
    free(resp_buf);

    return felica_listener_frame_exchange(instance, instance->tx_buffer);
}

static FelicaError felica_listener_command_handler_search_service_code(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    const uint8_t* raw_req = (const uint8_t*)generic_request;
    uint16_t counter = (uint16_t)(raw_req[10] | ((uint16_t)raw_req[11] << 8));
    FURI_LOG_D(TAG, "Search Service Code cmd, counter=%04X", counter);

    const FelicaSystem* system = felica_listener_get_current_system(instance);

    uint32_t area_count = system ? simple_array_get_count(system->areas) : 0;
    uint32_t service_count = system ? simple_array_get_count(system->services) : 0;

    uint32_t pos = 0;
    uint32_t ai = 0;
    uint32_t si = 0;
    bool found = false;
    bool is_area = false;
    uint16_t code_lo = 0xFFFF;
    uint16_t code_hi = 0;

    while(true) {
        bool pick_area = false;
        if(ai < area_count) {
            const FelicaArea* a = simple_array_cget(system->areas, ai);
            pick_area = (si >= a->first_idx);
        }

        if(pick_area) {
            if(pos == counter) {
                const FelicaArea* a = simple_array_cget(system->areas, ai);
                is_area = true;
                code_lo = a->code;
                code_hi = a->end_code;
                found = true;
                break;
            }
            ai++;
            pos++;
        } else if(si < service_count) {
            if(pos == counter) {
                const FelicaService* svc = simple_array_cget(system->services, si);
                is_area = false;
                code_lo = svc->code;
                found = true;
                break;
            }
            si++;
            pos++;
        } else {
            break;
        }
    }

    uint8_t resp_data_size = (found && is_area) ? 4 : 2;
    size_t resp_size = sizeof(FelicaCommandHeaderRaw) + resp_data_size;

    uint8_t* resp_buf = malloc(resp_size);
    FelicaListServiceCommandResponse* resp = (FelicaListServiceCommandResponse*)resp_buf;

    resp->header.length = (uint8_t)resp_size;
    resp->header.command = FELICA_CMD_LIST_SERVICE_CODE_RESP;
    resp->header.idm = felica_listener_get_current_idm(instance);

    if(found && is_area) {
        resp->data[0] = (uint8_t)(code_lo & 0xFF);
        resp->data[1] = (uint8_t)(code_lo >> 8);
        resp->data[2] = (uint8_t)(code_hi & 0xFF);
        resp->data[3] = (uint8_t)(code_hi >> 8);
    } else {
        // Service code or end-of-list (0xFFFF)
        resp->data[0] = (uint8_t)(code_lo & 0xFF);
        resp->data[1] = (uint8_t)(code_lo >> 8);
    }

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, resp_buf, resp_size);
    free(resp_buf);

    return felica_listener_frame_exchange(instance, instance->tx_buffer);
}

static FelicaError felica_listener_command_handler_request_system_code(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    UNUSED(generic_request);
    FURI_LOG_D(TAG, "Request System Code cmd");

    uint32_t system_count = simple_array_get_count(instance->data->systems);
    size_t resp_size = sizeof(FelicaCommandHeaderRaw) + 1 + system_count * 2;

    uint8_t* resp_buf = malloc(resp_size);
    FelicaListSystemCodeCommandResponse* resp = (FelicaListSystemCodeCommandResponse*)resp_buf;

    resp->header.length = (uint8_t)resp_size;
    resp->header.command = FELICA_CMD_REQUEST_SYSTEM_CODE_RESP;
    resp->header.idm = felica_listener_get_current_idm(instance);
    resp->system_count = (uint8_t)system_count;

    for(uint32_t i = 0; i < system_count; i++) {
        const FelicaSystem* system = simple_array_cget(instance->data->systems, i);
        resp->system_code[i * 2] = (system->system_code >> 8) & 0xFF;
        resp->system_code[i * 2 + 1] = system->system_code & 0xFF;
    }

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, resp_buf, resp_size);
    free(resp_buf);

    return felica_listener_frame_exchange(instance, instance->tx_buffer);
}

// Reset Mode (3E). Unofficial manual §6.18, Tables 6.30/6.31: request 3E IDm(8) 0000,
// response 3F IDm(8) SF1 SF2 with both flags 00 ("正常"). "いずれのモードにおいても
// Reset ModeコマンドによりMode0に遷移します" (§5 (10)): any mode goes to Mode 0.
static FelicaError felica_listener_command_handler_reset_mode(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    const uint8_t* raw = (const uint8_t*)generic_request;

    // Mode 1/2 only exist with a session, so it ends with them. The current System is
    // kept: the dispatcher already selected the one this command's IDm addresses.
    felica_listener_reset_mode(instance);

    uint8_t resp[FELICA_LISTENER_RESET_MODE_LENGTH];
    resp[0] = sizeof(resp);
    resp[1] = FELICA_CMD_RESET_MODE_RESP;
    const FelicaIDm current_idm = felica_listener_get_current_idm(instance);
    memcpy(resp + 2, current_idm.data, sizeof(current_idm.data));
    resp[10] = 0x00; // SF1
    resp[11] = 0x00; // SF2

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, resp, sizeof(resp));
    const FelicaError error = felica_listener_frame_exchange(instance, instance->tx_buffer);

    // Table 6.30 gives the reserved bytes as 0000 and says nothing about other values.
    // Accept them like a card that ignores the field, but leave a trace.
    if(raw[10] != 0x00 || raw[11] != 0x00) {
        felica_log_event("Reset Mode with reserved bytes %02X %02X", raw[10], raw[11]);
    }
    return error;
}

static FelicaError felica_listener_dispatch(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* generic_request) {
    const bool is_standard = instance->data->workflow_type == FelicaStandard;
    const uint8_t cmd_code = generic_request->header.code;
    switch(cmd_code) {
    case FELICA_CMD_REQUEST_RESPONSE:
        return felica_listener_command_handler_request_response(instance, generic_request);
    case FELICA_CMD_REQUEST_SERVICE:
        return felica_listener_command_handler_request_service(instance, generic_request);
    case FELICA_CMD_READ_WITHOUT_ENCRYPTION:
        if(is_standard) {
            return felica_listener_command_handler_standard_read(instance, generic_request);
        }
        return felica_listener_command_handler_read(instance, generic_request);
    case FELICA_CMD_WRITE_WITHOUT_ENCRYPTION:
        if(is_standard) {
            return felica_listener_command_handler_standard_write(instance, generic_request);
        }
        return felica_listener_command_handler_write(instance, generic_request);
    case FELICA_CMD_LIST_SERVICE_CODE:
        return felica_listener_command_handler_search_service_code(instance, generic_request);
    case FELICA_CMD_REQUEST_SYSTEM_CODE:
        return felica_listener_command_handler_request_system_code(instance, generic_request);
    case FELICA_CMD_AUTHENTICATION1:
        if(is_standard) return felica_listener_command_handler_auth1(instance, generic_request);
        break;
    case FELICA_CMD_AUTHENTICATION2:
        if(is_standard) return felica_listener_command_handler_auth2(instance, generic_request);
        break;
    case FELICA_CMD_READ:
        if(is_standard) {
            return felica_listener_command_handler_secure_read(instance, generic_request);
        }
        break;
    case FELICA_CMD_WRITE:
        if(is_standard) {
            return felica_listener_command_handler_secure_write(instance, generic_request);
        }
        break;
    case FELICA_CMD_RESET_MODE:
        if(is_standard) {
            return felica_listener_command_handler_reset_mode(instance, generic_request);
        }
        break;
    default:
        break;
    }
    felica_log_error("Unsupported command %02X", cmd_code);
    return FelicaErrorNotPresent;
}

/* FeliCa Standard: which command runs in which mode, and where it leaves the card.
 * Unofficial manual §5 and §4.1.6, JIS X 6319-4:2026 §10.2 Fig. 44, felica-rs
 * ModeRequirement / mode_permits; resolved by the implementation contract.
 *
 *   Command                          M0  M1  M2   after success
 *   00    Polling, current System     R   -   -   unchanged
 *   00    Polling, another System     R   R   R   that System, Mode 0
 *   02    Request Service             R   R   R   unchanged
 *   04    Request Response            R   R   R   unchanged, reports 0/1/2
 *   06/08 Read/Write w/o Encryption   R   -   -   Mode 0
 *   0A    Search Service Code         R   R   R   unchanged
 *   0C    Request System Code         R   R   R   unchanged
 *   10    Authentication1             R   R   R   Mode 1, new session
 *   12    Authentication2             -   R   R   Mode 2
 *   14/16 Read/Write (secure)         -   -   R   Mode 2
 *   3E    Reset Mode                  R   R   R   Mode 0, session ended
 *   R: processed. -: no response, and mode, System and session stay as they are.
 *
 * Every command above except Polling and 14/16 carries an IDm. Addressed to another
 * System's IDm, it first switches to that System in Mode 0 with the session ended, and
 * is then judged by the M0 column (a successful Authentication1 still ends in Mode 1).
 * An IDm no System has is ignored. 14/16 act on the current System. Field off: System 0,
 * Mode 0, no session. A rejected Authentication1/2 changes nothing (the handlers'
 * business). Mode 3 is unreachable: issuing commands are not implemented. FeliCa
 * Lite(-S) never leaves Mode 0 and takes none of the Standard-only commands.
 *
 * Every row was checked against a real RC-S104 transit card, as were the order of the
 * checks (unknown code, IDm and System switch, length, mode) and the tolerance of bytes
 * past the end of a command's layout. */

#define FELICA_LISTENER_MODE_BIT(mode) (1U << (mode))
#define FELICA_LISTENER_MODES_ANY                       \
    (FELICA_LISTENER_MODE_BIT(FELICA_LISTENER_MODE_0) | \
     FELICA_LISTENER_MODE_BIT(FELICA_LISTENER_MODE_1) | \
     FELICA_LISTENER_MODE_BIT(FELICA_LISTENER_MODE_2) | \
     FELICA_LISTENER_MODE_BIT(FELICA_LISTENER_MODE_3))
#define FELICA_LISTENER_MODES_UNAUTHENTICATED (FELICA_LISTENER_MODE_BIT(FELICA_LISTENER_MODE_0))
#define FELICA_LISTENER_MODES_AUTH_STARTED              \
    (FELICA_LISTENER_MODE_BIT(FELICA_LISTENER_MODE_1) | \
     FELICA_LISTENER_MODE_BIT(FELICA_LISTENER_MODE_2))
#define FELICA_LISTENER_MODES_AUTHENTICATED (FELICA_LISTENER_MODE_BIT(FELICA_LISTENER_MODE_2))

typedef struct {
    uint8_t code;
    uint8_t modes; /**< FELICA_LISTENER_MODE_BIT() of every mode the command runs in. */
    uint8_t length; /**< Shortest request, LEN byte included; 0 when the layout varies. */
    bool has_idm; /**< IDm right after the command code (selects the System). */
} FelicaListenerStandardCommand;

static const FelicaListenerStandardCommand felica_listener_standard_commands[] = {
    {FELICA_CMD_REQUEST_SERVICE, FELICA_LISTENER_MODES_ANY, 0, true},
    {FELICA_CMD_REQUEST_RESPONSE,
     FELICA_LISTENER_MODES_ANY,
     FELICA_LISTENER_REQUEST_RESPONSE_LENGTH,
     true},
    {FELICA_CMD_READ_WITHOUT_ENCRYPTION, FELICA_LISTENER_MODES_UNAUTHENTICATED, 0, true},
    {FELICA_CMD_WRITE_WITHOUT_ENCRYPTION, FELICA_LISTENER_MODES_UNAUTHENTICATED, 0, true},
    {FELICA_CMD_LIST_SERVICE_CODE,
     FELICA_LISTENER_MODES_ANY,
     FELICA_LISTENER_SEARCH_SERVICE_CODE_LENGTH,
     true},
    {FELICA_CMD_REQUEST_SYSTEM_CODE,
     FELICA_LISTENER_MODES_ANY,
     FELICA_LISTENER_REQUEST_SYSTEM_CODE_LENGTH,
     true},
    {FELICA_CMD_AUTHENTICATION1, FELICA_LISTENER_MODES_ANY, 0, true},
    {FELICA_CMD_AUTHENTICATION2,
     FELICA_LISTENER_MODES_AUTH_STARTED,
     FELICA_LISTENER_AUTHENTICATION2_LENGTH,
     true},
    {FELICA_CMD_READ, FELICA_LISTENER_MODES_AUTHENTICATED, 0, false},
    {FELICA_CMD_WRITE, FELICA_LISTENER_MODES_AUTHENTICATED, 0, false},
    {FELICA_CMD_RESET_MODE, FELICA_LISTENER_MODES_ANY, FELICA_LISTENER_RESET_MODE_LENGTH, true},
};

static const FelicaListenerStandardCommand* felica_listener_find_standard_command(uint8_t code) {
    for(size_t i = 0; i < COUNT_OF(felica_listener_standard_commands); i++) {
        if(felica_listener_standard_commands[i].code == code) {
            return &felica_listener_standard_commands[i];
        }
    }
    return NULL;
}

// Bytes past the end of a command's layout are ignored, as on a real RC-S104 transit card
// for every command tried; a frame too short for its layout gets no response.
static bool felica_listener_standard_request_length_valid(
    const FelicaListenerStandardCommand* command,
    const uint8_t* raw) {
    const uint8_t length = raw[0];
    if(command->length != 0) return length >= command->length;
    if(command->code == FELICA_CMD_REQUEST_SERVICE) {
        // 02 IDm(8) n NodeCodeList(2n) (unofficial manual Table 6.6), 1 <= n <= 32: the
        // list the handler walks must lie inside the frame.
        if(length < FELICA_LISTENER_REQUEST_SERVICE_LIST_OFFSET) return false;
        const size_t n = raw[FELICA_LISTENER_REQUEST_SERVICE_LIST_OFFSET - 1];
        if((n == 0) || (n > FELICA_LISTENER_REQUEST_SERVICE_NODE_MAX)) return false;
        return FELICA_LISTENER_REQUEST_SERVICE_LIST_OFFSET + n * 2 <= length;
    }
    // Authentication, Read/Write and secure commands validate their own layout.
    return true;
}

static FelicaError felica_listener_process_standard_request(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* request) {
    const uint8_t* raw = (const uint8_t*)request;
    const uint8_t code = request->header.code;

    // Unknown commands may be ignored (JIS X 6319-4 §7). They don't switch Systems
    // either: without knowing the layout there is no IDm to trust.
    const FelicaListenerStandardCommand* command = felica_listener_find_standard_command(code);
    if(!command) {
        felica_log_error("Unsupported command %02X", code);
        return FelicaErrorNotPresent;
    }
    const uint8_t previous_system_idx = instance->current_system_idx;
    const uint8_t previous_mode = instance->mode;
    bool switched = false;
    if(command->has_idm) {
        // A card must not answer a command carrying an IDm that isn't its own (JIS X
        // 6319-4 §7). One addressed to another System's IDm switches to that System in
        // Mode 0 (unofficial manual §4.1.6) and is then processed there. The switch comes
        // before the rest of the frame is checked: a real RC-S104 transit card ends its
        // session even for a truncated command naming another System, while an unknown
        // command code never switches.
        if(raw[0] < FELICA_LISTENER_IDM_REQUEST_LENGTH_MIN) {
            felica_log_error("Command %02X too short for an IDm", code);
            return FelicaErrorProtocol;
        }
        uint8_t system_idx = 0;
        if(!felica_listener_find_system_by_idm(instance, &request->header.idm, &system_idx)) {
            felica_log_error("Wrong IDm");
            return FelicaErrorNotPresent;
        }
        switched = felica_listener_select_system(instance, system_idx);
    }

    FelicaError error = FelicaErrorNone;
    if(!felica_listener_standard_request_length_valid(command, raw)) {
        felica_log_error("Wrong length %u for command %02X", raw[0], code);
        error = FelicaErrorProtocol;
    } else if(command->modes & FELICA_LISTENER_MODE_BIT(instance->mode)) {
        error = felica_listener_dispatch(instance, request);
    } else {
        // Not executable in this mode (§5 (1)): no response, nothing changes.
        felica_log_error("Command %02X not accepted in Mode %u", code, instance->mode);
        error = FelicaErrorProtocol;
    }

    // Logged after the response so the trace stays off the response deadline.
    if(switched) {
        felica_log_event(
            "System %u -> %u by IDm, Mode %u -> 0",
            previous_system_idx,
            instance->current_system_idx,
            previous_mode);
    }
    return error;
}

static FelicaError felica_listener_process_lite_request(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* request) {
    // FeliCa Lite(-S) keeps its upstream behaviour: one IDm, no mode gating, and the
    // Standard-only commands are refused by the dispatcher.
    if(request->length < FELICA_LISTENER_IDM_REQUEST_LENGTH_MIN ||
       !felica_listener_check_idm(instance, &request->header.idm)) {
        felica_log_error("Wrong IDm");
        return FelicaErrorNotPresent;
    }
    return felica_listener_dispatch(instance, request);
}

static void felica_listener_populate_polling_response_header(
    FelicaListener* instance,
    FelicaListenerPollingResponseHeader* resp) {
    resp->idm = felica_listener_get_current_idm(instance);
    resp->pmm = instance->data->pmm;
    resp->response_code = FELICA_LISTENER_RESPONSE_POLLING;
}

// Both codes in wire order (first byte in the low half). "各バイト0xFFはワイルドカード"
// (unofficial manual Table 6.4): each FF byte of the request matches on its own, so
// FFFF matches every System.
static bool felica_listener_system_code_matches(uint16_t requested, uint16_t code) {
    const bool first = ((requested & 0x00FFU) == 0x00FFU) || (((requested ^ code) & 0x00FFU) == 0);
    const bool second = ((requested & 0xFF00U) == 0xFF00U) ||
                        (((requested ^ code) & 0xFF00U) == 0);
    return first && second;
}

// Finds the System a Polling addresses. *system_idx is the System to select (0 for the
// virtual Lite codes, which have no System entry) and *system_code its wire-order code
// for request code 01. Returns false when no System matches: the card stays silent.
static bool felica_listener_resolve_polling_target(
    const FelicaListener* instance,
    uint16_t requested,
    uint8_t* system_idx,
    uint16_t* system_code) {
    const FelicaData* data = instance->data;
    *system_idx = 0;

    // FeliCa Lite(-S): NDEF and Lite-S answer as virtual Systems.
    if(data->workflow_type != FelicaStandard) {
        if(felica_listener_system_code_matches(requested, FELICA_LISTENER_SYSTEM_CODE_NDEF) &&
           data->data.fs.mc.data[FELICA_MC_SYS_OP] == 1) {
            *system_code = FELICA_LISTENER_SYSTEM_CODE_NDEF;
            return true;
        }
        if(felica_listener_system_code_matches(requested, FELICA_LISTENER_SYSTEM_CODE_LITES)) {
            *system_code = FELICA_LISTENER_SYSTEM_CODE_LITES;
            return true;
        }
    }

    // "まずシステム 0 に対してシステムコードの比較が行われ、順次、システム 1 以降の
    // システムに対して比較が行われます" - System 0 first, then upward, so FFFF always
    // selects System 0 (U-MAN §4.4.2 as quoted by felica-rs polling_target_index).
    uint32_t system_count = simple_array_get_count(data->systems);
    if(system_count > FELICA_LISTENER_SYSTEM_COUNT_MAX) {
        system_count = FELICA_LISTENER_SYSTEM_COUNT_MAX;
    }
    for(uint32_t i = 0; i < system_count; i++) {
        const FelicaSystem* system = simple_array_cget(data->systems, i);
        const uint16_t wire_code = __builtin_bswap16(system->system_code);
        if(felica_listener_system_code_matches(requested, wire_code)) {
            *system_idx = (uint8_t)i;
            *system_code = wire_code;
            return true;
        }
    }
    return false;
}

static FelicaError felica_listener_process_polling(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const request) {
    // JIS X 6319-4 §10.2 fixes REQ at six bytes. A shorter frame would take its request
    // code and time slot from stale buffer bytes and gets no response; trailing bytes are
    // ignored, as on a real RC-S104 transit card.
    if(request->length < FELICA_LISTENER_POLLING_LENGTH) {
        felica_log_error("Polling ignored: LEN %u", request->length);
        return FelicaErrorProtocol;
    }
    const uint16_t requested = request->polling.system_code;

    uint8_t target_idx = 0;
    uint16_t target_code = FELICA_SYSTEM_CODE_CODE;
    if(!felica_listener_resolve_polling_target(instance, requested, &target_idx, &target_code)) {
        // No System with that code: no answer (JIS X 6319-4 §8.3.5, Fig. 13).
        FURI_LOG_D(TAG, "Polling for unknown System %04X ignored", __builtin_bswap16(requested));
        return FelicaErrorNotPresent;
    }

    if(instance->mode != FELICA_LISTENER_MODE_0) {
        if(target_idx == instance->current_system_idx) {
            // "Mode0以外に遷移すると、カードはPollingコマンドを受け付けなくなります"
            // (unofficial manual §5 (8)): no answer; mode and session stay.
            FURI_LOG_D(TAG, "Polling for the current System ignored in Mode %u", instance->mode);
            return FelicaErrorNotPresent;
        }
        // "システム切り替えのために別システムを指定したPollingコマンドは、いずれのモードでも
        // 実行できます" (§5 (9)): switch below, which lands in Mode 0 (§4.1.6), and answer.
    } else if(requested == FELICA_SYSTEM_CODE_CODE) {
        // In Mode 0 the chip answers FFFF by itself with System 0's IDm. Don't answer a
        // second time, but follow the chip to System 0 as the reader now addresses it.
        if(instance->data->workflow_type == FelicaStandard) {
            felica_listener_select_system(instance, target_idx);
        }
        felica_log_error("Hardware Polling command leaking through");
        return FelicaErrorNotPresent;
    }

    // Will always respond at Time Slot 0 for now. The slot timer starts first: it is the
    // reference the response time is measured from.
    nfc_felica_listener_timer_anticol_start(instance->nfc, 0);

    const uint8_t previous_system_idx = instance->current_system_idx;
    const uint8_t previous_mode = instance->mode;
    if(instance->data->workflow_type == FelicaStandard) {
        // A Polling selects the polled System, resetting to Mode 0 when it changes
        // (§4.1.6). The response IDm (and all subsequent commands) must reflect it.
        felica_listener_select_system(instance, target_idx);
    } else {
        instance->current_system_idx = target_idx;
    }

    FelicaListenerPollingResponse resp;
    felica_listener_populate_polling_response_header(instance, &resp.header);
    resp.header.length = sizeof(FelicaListenerPollingResponse);
    if(request->polling.request_code == FELICA_LISTENER_REQUEST_SYSTEM_CODE) {
        resp.optional_request_data = target_code;
    } else if(request->polling.request_code == FELICA_LISTENER_REQUEST_PERFORMANCE) {
        resp.optional_request_data = FELICA_LISTENER_PERFORMANCE_VALUE;
    } else {
        resp.header.length = sizeof(FelicaListenerPollingResponseHeader);
    }

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, (const uint8_t*)&resp, resp.header.length);
    const FelicaError error = felica_listener_frame_exchange(instance, instance->tx_buffer);

    if(previous_system_idx != instance->current_system_idx) {
        felica_log_event(
            "System %u -> %u by Polling, Mode %u -> %u",
            previous_system_idx,
            instance->current_system_idx,
            previous_mode,
            instance->mode);
    }
    return error;
}

// Handles one received frame. Returns true if a response was transmitted.
static bool felica_listener_process_frame(FelicaListener* instance, const BitBuffer* rx_buffer) {
    if(!felica_crc_check(rx_buffer)) {
        felica_log_error("Wrong CRC");
        return false;
    }

    FelicaListenerGenericRequest* request =
        (FelicaListenerGenericRequest*)bit_buffer_get_data(rx_buffer);

    uint8_t size = bit_buffer_get_size_bytes(rx_buffer) - FELICA_CRC_SIZE;
    if((request->length != size) || (!felica_listener_check_block_list_size(instance, request))) {
        felica_log_error("Wrong request length: header %u, actual %u", request->length, size);
        return false;
    }

    bit_buffer_reset(instance->tx_buffer);
    FelicaError error = FelicaErrorNone;
    if(request->header.code == FELICA_CMD_POLLING) {
        error = felica_listener_process_polling(instance, request);
    } else if(instance->data->workflow_type == FelicaStandard) {
        error = felica_listener_process_standard_request(instance, request);
    } else {
        error = felica_listener_process_lite_request(instance, request);
    }

    // A System switch or Reset Mode drops to Mode 0 before the answer is built but leaves
    // the chip's automatic SENSF_RES alone until now, keeping SPI off the response path.
    felica_listener_sync_sensf_res(instance);

    // Readers keep polling during a session, so ignored Pollings stay out of the trace.
    if(error != FelicaErrorNone && request->header.code != FELICA_CMD_POLLING) {
        felica_log_error("No response to command %02X: error %02X", request->header.code, error);
    }
    // Handlers return FelicaErrorNone only once their response is on the air and an
    // error when they stay silent; the buffer check also covers one that returns early
    // without building anything.
    return error == FelicaErrorNone && bit_buffer_get_size_bytes(instance->tx_buffer) > 0;
}

NfcCommand felica_listener_run(NfcGenericEvent event, void* context) {
    furi_assert(context);
    furi_assert(event.protocol == NfcProtocolInvalid);
    furi_assert(event.event_data);

    FelicaListener* instance = context;
    NfcEvent* nfc_event = event.event_data;
    NfcCommand command = NfcCommandContinue;

    if(nfc_event->type == NfcEventTypeFieldOn) {
        FURI_LOG_D(TAG, "Field On");
        felica_log_event("Field On");
    } else if(nfc_event->type == NfcEventTypeListenerActivated) {
        instance->state = Felica_ListenerStateActivated;
        // Raised after the chip answered a Polling by itself, which it does only in
        // Mode 0 and always with System 0's IDm: the reader now talks to System 0.
        if(instance->data->workflow_type == FelicaStandard &&
           instance->mode == FELICA_LISTENER_MODE_0) {
            felica_listener_select_system(instance, 0);
        }
        FURI_LOG_D(TAG, "Activated");
        felica_log_event("Activated");
    } else if(nfc_event->type == NfcEventTypeFieldOff) {
        instance->state = Felica_ListenerStateIdle;
        FURI_LOG_D(TAG, "Field Off");
        felica_log_event("Field Off");
        felica_listener_reset(instance);
    } else if(nfc_event->type == NfcEventTypeRxEnd) {
        FURI_LOG_D(TAG, "Rx Done");
        felica_log_frame(
            FelicaLogDirectionRx,
            bit_buffer_get_data(nfc_event->data.buffer),
            bit_buffer_get_size_bytes(nfc_event->data.buffer));
        if(!felica_listener_process_frame(instance, nfc_event->data.buffer)) {
            // Nothing was transmitted, so the chip will not re-arm reception by itself
            // after a transmission: re-enable it, or the reader's next command is lost.
            command = NfcCommandReset;
        }
        bit_buffer_reset(nfc_event->data.buffer);
    }
    return command;
}

const NfcListenerBase nfc_listener_felica = {
    .alloc = (NfcListenerAlloc)felica_listener_alloc,
    .free = (NfcListenerFree)felica_listener_free,
    .set_callback = (NfcListenerSetCallback)felica_listener_set_callback,
    .get_data = (NfcListenerGetData)felica_listener_get_data,
    .run = (NfcListenerRun)felica_listener_run,
};
