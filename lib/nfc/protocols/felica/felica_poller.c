#include "felica_poller_i.h"
#include <mlib/m-array.h>
#include <mlib/m-core.h>

#include <nfc/protocols/nfc_poller_base.h>

#include <furi.h>
#include <furi_hal.h>

#define TAG "FelicaPoller"

ARRAY_DEF(felica_service_array, FelicaService, M_POD_OPLIST); // -V658
ARRAY_DEF(felica_area_array, FelicaArea, M_POD_OPLIST); // -V658
ARRAY_DEF(felica_public_block_array, FelicaPublicBlock, M_POD_OPLIST); // -V658
ARRAY_DEF(felica_system_array, FelicaSystem, M_POD_OPLIST); // -V658

typedef NfcCommand (*FelicaPollerReadHandler)(FelicaPoller* instance);

const FelicaData* felica_poller_get_data(FelicaPoller* instance) {
    furi_assert(instance);
    furi_assert(instance->data);

    return instance->data;
}

static FelicaPoller* felica_poller_alloc(Nfc* nfc) {
    furi_assert(nfc);

    FelicaPoller* instance = malloc(sizeof(FelicaPoller));
    instance->nfc = nfc;
    instance->tx_buffer = bit_buffer_alloc(FELICA_POLLER_MAX_BUFFER_SIZE);
    instance->rx_buffer = bit_buffer_alloc(FELICA_POLLER_MAX_BUFFER_SIZE);

    nfc_config(instance->nfc, NfcModePoller, NfcTechFelica);
    nfc_set_guard_time_us(instance->nfc, FELICA_GUARD_TIME_US);
    nfc_set_fdt_poll_fc(instance->nfc, FELICA_FDT_POLL_FC);
    nfc_set_fdt_poll_poll_us(instance->nfc, FELICA_POLL_POLL_MIN_US);

    mbedtls_des3_init(&instance->auth.des_context);
    instance->data = felica_alloc();

    instance->felica_event.data = &instance->felica_event_data;
    instance->general_event.protocol = NfcProtocolFelica;
    instance->general_event.event_data = &instance->felica_event;
    instance->general_event.instance = instance;

    instance->systems_read = 0;
    instance->systems_total = 0;
    memset(&instance->card_idm, 0, sizeof(instance->card_idm));
    memset(&instance->card_pmm, 0, sizeof(instance->card_pmm));

    return instance;
}

static void felica_poller_free(FelicaPoller* instance) {
    furi_assert(instance);

    furi_assert(instance->tx_buffer);
    furi_assert(instance->rx_buffer);
    furi_assert(instance->data);

    mbedtls_des3_free(&instance->auth.des_context);
    bit_buffer_free(instance->tx_buffer);
    bit_buffer_free(instance->rx_buffer);
    felica_free(instance->data);
    free(instance);
}

static void
    felica_poller_set_callback(FelicaPoller* instance, NfcGenericCallback callback, void* context) {
    furi_assert(instance);
    furi_assert(callback);

    instance->callback = callback;
    instance->context = context;
}

NfcCommand felica_poller_state_handler_idle(FelicaPoller* instance) {
    FURI_LOG_D(TAG, "Idle");
    felica_reset(instance->data);
    instance->state = FelicaPollerStateActivated;

    return NfcCommandContinue;
}

// Asks the card for its communication performance (Polling Request Code 02) so an
// emulation can answer the same Polling the way this card does. Cards differ: the value
// depends on the supported bit rates, and a card that does not know the Request Code
// answers without Request Data. The Polling leaves the card where the activation put it,
// on System 0 in Mode 0.
static void felica_poller_read_comm_performance(FelicaPoller* instance) {
    FelicaPollingData* comm_performance = &instance->data->comm_performance;
    memset(comm_performance, 0, sizeof(*comm_performance));

    const FelicaPollerPollingCommand polling_cmd = {
        .system_code = FELICA_SYSTEM_CODE_CODE,
        .request_code = FELICA_POLLING_REQUEST_CODE_COMM_PERFORMANCE,
        .time_slot = FELICA_TIME_SLOT_1,
    };
    FelicaPollerPollingResponse polling_resp = {};
    const FelicaError error = felica_poller_polling(instance, &polling_cmd, &polling_resp);
    if(error != FelicaErrorNone) {
        // Not answered at all: nothing is known, and the listener uses its default.
        FURI_LOG_W(TAG, "Polling for communication performance failed: %d", error);
        return;
    }

    if(polling_resp.has_request_data) {
        comm_performance->state = FelicaPollingDataPresent;
        memcpy(comm_performance->data, polling_resp.request_data, sizeof(comm_performance->data));
    } else {
        comm_performance->state = FelicaPollingDataAbsent;
    }
    FURI_LOG_D(
        TAG,
        "Communication performance: state %u, %02X %02X",
        comm_performance->state,
        comm_performance->data[0],
        comm_performance->data[1]);
}

// Request Specification Version (3C), answered by the card generations that also know the
// AES commands. An older card stays silent, which costs one response timeout and is
// recorded as Absent, so the per-System AES queries are then skipped altogether. Sent
// right after activation, on System 0 in Mode 0.
static void felica_poller_read_spec_version(FelicaPoller* instance) {
    const FelicaError error = felica_poller_read_card_record(
        instance, FELICA_CMD_REQUEST_SPEC_VERSION, &instance->data->spec_version);
    FURI_LOG_D(
        TAG,
        "Specification version: error %d, state %u, %u bytes",
        error,
        instance->data->spec_version.state,
        instance->data->spec_version.length);
}

// AES side of the System being traversed: Request Service v2 (32) for the System node
// and every Area and Service, then Get System Status (38). A System that does not
// answer Request Service v2 has no AES and keeps the key versions the legacy Request
// Service returned.
//
// On an AES System the DES key version of each node is what Request Service v2 says,
// not what the legacy command returned: a real AES card (IC code 44, Encryption
// Identifier 41) with no DES key at all answers the legacy Request Service with its AES
// key versions.
static void felica_poller_read_system_aes(
    FelicaPoller* instance,
    FelicaSystem* system,
    const uint16_t* codes,
    uint32_t area_count,
    uint32_t total) {
    memset(&system->aes, 0, sizeof(system->aes));
    system->aes.key_version = FELICA_KEY_VERSION_UNKNOWN;
    memset(&system->status, 0, sizeof(system->status));
    for(uint32_t i = 0; i < simple_array_get_count(system->areas); i++) {
        ((FelicaArea*)simple_array_get(system->areas, i))->aes_key_version =
            FELICA_KEY_VERSION_UNKNOWN;
    }
    for(uint32_t i = 0; i < simple_array_get_count(system->services); i++) {
        ((FelicaService*)simple_array_get(system->services, i))->aes_key_version =
            FELICA_KEY_VERSION_UNKNOWN;
    }

    system->aes.state = FelicaPollingDataAbsent;
    system->status.state = FelicaPollingDataAbsent;
    if(instance->data->spec_version.state != FelicaPollingDataPresent) return;

    // The System node first: it tells whether the System knows the command at all.
    const uint16_t system_node = FELICA_SYSTEM_CODE_CODE;
    uint8_t encryption_id = 0;
    uint16_t aes_version = FELICA_KEY_VERSION_UNKNOWN;
    uint16_t des_version = FELICA_KEY_VERSION_UNKNOWN;
    FelicaError error = felica_poller_request_service_v2(
        instance, &system_node, 1, &encryption_id, &aes_version, &des_version);
    if(error != FelicaErrorNone) {
        FURI_LOG_D(TAG, "Request Service v2 not available: %d", error);
        return;
    }
    system->aes.state = FelicaPollingDataPresent;
    system->aes.encryption_id = encryption_id;
    system->aes.key_version = aes_version;
    system->key_version = des_version;

    uint16_t aes_versions[FELICA_REQUEST_SERVICE_MAX_NODES];
    uint16_t des_versions[FELICA_REQUEST_SERVICE_MAX_NODES];
    for(uint32_t offset = 0; offset < total; offset += FELICA_REQUEST_SERVICE_MAX_NODES) {
        const uint32_t remaining = total - offset;
        const uint8_t batch = (remaining > FELICA_REQUEST_SERVICE_MAX_NODES) ?
                                  FELICA_REQUEST_SERVICE_MAX_NODES :
                                  (uint8_t)remaining;
        error = felica_poller_request_service_v2(
            instance, codes + offset, batch, &encryption_id, aes_versions, des_versions);
        if(error != FelicaErrorNone) {
            FURI_LOG_W(TAG, "Request Service v2 failed (offset=%lu, err=%d)", offset, error);
            break;
        }
        for(uint8_t i = 0; i < batch; i++) {
            const uint32_t node = offset + i;
            if(node < area_count) {
                FelicaArea* area = simple_array_get(system->areas, node);
                area->aes_key_version = aes_versions[i];
                area->key_version = des_versions[i];
            } else {
                FelicaService* service = simple_array_get(system->services, node - area_count);
                service->aes_key_version = aes_versions[i];
                service->key_version = des_versions[i];
            }
        }
    }

    felica_poller_read_card_record(instance, FELICA_CMD_GET_SYSTEM_STATUS, &system->status);
    FURI_LOG_I(
        TAG,
        "AES System: encryption ID %02X, key version %04X, status %u bytes",
        system->aes.encryption_id,
        system->aes.key_version,
        system->status.length);
}

NfcCommand felica_poller_state_handler_activate(FelicaPoller* instance) {
    FURI_LOG_D(TAG, "Activate");

    NfcCommand command = NfcCommandContinue;

    FelicaError error = felica_poller_activate(instance, instance->data);
    if(error == FelicaErrorNone) {
        instance->card_idm = instance->data->idm;
        instance->card_pmm = instance->data->pmm;
        furi_hal_random_fill_buf(instance->data->data.fs.rc.data, FELICA_DATA_BLOCK_SIZE);
        felica_get_workflow_type(instance->data);

        instance->felica_event.type = FelicaPollerEventTypeRequestAuthContext;
        instance->felica_event_data.auth_context = &instance->auth.context;

        instance->callback(instance->general_event, instance->context);

        switch(instance->data->workflow_type) {
        case FelicaStandard:
            felica_poller_read_comm_performance(instance);
            felica_poller_read_spec_version(instance);
            instance->state = FelicaPollerStateListSystem;
            break;
        case FelicaLite:
            instance->state = FelicaPollerStateReadLiteBlocks;
            break;
        default:
            // Unimplemented
            instance->state = FelicaPollerStateReadSuccess;
            break;
        }

        bool skip_auth = instance->auth.context.skip_auth;
        if(!skip_auth) {
            instance->state = FelicaPollerStateAuthenticateInternal;
        }
    } else if(error != FelicaErrorTimeout) {
        instance->felica_event.type = FelicaPollerEventTypeError;
        instance->felica_event_data.error = error;
        instance->state = FelicaPollerStateReadFailed;
    }
    return command;
}

NfcCommand felica_poller_state_handler_list_system(FelicaPoller* instance) {
    FURI_LOG_D(TAG, "List System");

    NfcCommand command = NfcCommandContinue;

    FelicaListSystemCodeCommandResponse* response_system_code;
    FelicaError error = felica_poller_list_system_code(instance, &response_system_code);

    if(error == FelicaErrorNone) {
        instance->systems_total = response_system_code->system_count;
        simple_array_init(instance->data->systems, instance->systems_total);
        uint8_t* system_codes = response_system_code->system_code;

        for(uint8_t i = 0; i < instance->systems_total; i++) {
            FelicaSystem* system = simple_array_get(instance->data->systems, i);
            system->system_code = system_codes[i * 2] << 8 | system_codes[i * 2 + 1];
            system->system_code_idx = i;
        }

        instance->state = FelicaPollerStateSelectSystemIndex;
    } else if(error != FelicaErrorTimeout) {
        instance->felica_event.type = FelicaPollerEventTypeError;
        instance->felica_event_data.error = error;
        instance->state = FelicaPollerStateReadFailed;
    }
    return command;
}

NfcCommand felica_poller_state_handler_select_system_idx(FelicaPoller* instance) {
    FURI_LOG_D(TAG, "Select System Index %d", instance->systems_read);

    // Each System on a multi-system card can only be addressed after Polling again
    // with that System's own Code, which returns the IDm/PMm valid for it. Not every
    // card tolerates commands sent with a locally-guessed IDm (e.g. Android HCE
    // FeliCa emulation times out), so this must be a real over-the-air exchange.
    const FelicaSystem* system =
        simple_array_cget(instance->data->systems, instance->systems_read);
    const FelicaPollerPollingCommand polling_cmd = {
        .system_code = __builtin_bswap16(system->system_code),
        .request_code = 0,
        .time_slot = FELICA_TIME_SLOT_1,
    };
    FelicaPollerPollingResponse polling_resp = {};

    FelicaError error = felica_poller_polling(instance, &polling_cmd, &polling_resp);
    if(error == FelicaErrorNone) {
        instance->data->idm = polling_resp.idm;
        instance->data->pmm = polling_resp.pmm;
        instance->state = FelicaPollerStateTraverseStandardSystem;
    } else {
        // Couldn't switch into this System - leave it empty and move on rather than
        // failing the whole multi-System read over one unreachable System.
        FURI_LOG_W(TAG, "Polling for System %d failed: %d", instance->systems_read, error);
        FelicaSystem* mut_system =
            simple_array_get(instance->data->systems, instance->systems_read);
        simple_array_reset(mut_system->services);
        simple_array_reset(mut_system->areas);
        instance->state = FelicaPollerStateReadStandardBlocks;
    }

    return NfcCommandContinue;
}

NfcCommand felica_poller_state_handler_auth_internal(FelicaPoller* instance) {
    FURI_LOG_D(TAG, "Auth Internal");

    felica_calculate_session_key(
        &instance->auth.des_context,
        instance->auth.context.card_key.data,
        instance->data->data.fs.rc.data,
        instance->auth.session_key.data);

    switch(instance->data->workflow_type) {
    case FelicaStandard:
        instance->state = FelicaPollerStateTraverseStandardSystem;
        break;
    case FelicaLite:
        instance->state = FelicaPollerStateReadLiteBlocks;
        break;
    default:
        // Unimplemented
        instance->state = FelicaPollerStateReadSuccess;
        break;
    }

    uint8_t blocks[3] = {FELICA_BLOCK_INDEX_RC, 0, 0};
    FelicaPollerWriteCommandResponse* tx_resp;
    do {
        FelicaError error = felica_poller_write_blocks(
            instance, 1, blocks, instance->data->data.fs.rc.data, &tx_resp);
        if((error != FelicaErrorNone) || (tx_resp->SF1 != 0) || (tx_resp->SF2 != 0)) break;

        blocks[0] = FELICA_BLOCK_INDEX_ID;
        blocks[1] = FELICA_BLOCK_INDEX_WCNT;
        blocks[2] = FELICA_BLOCK_INDEX_MAC_A;
        FelicaPollerReadCommandResponse* rx_resp;
        error = felica_poller_read_blocks(
            instance, sizeof(blocks), blocks, FELICA_SERVICE_RO_ACCESS, &rx_resp);
        if(error != FelicaErrorNone || rx_resp->SF1 != 0 || rx_resp->SF2 != 0) break;

        if(felica_check_mac(
               &instance->auth.des_context,
               instance->auth.session_key.data,
               instance->data->data.fs.rc.data,
               blocks,
               rx_resp->block_count,
               rx_resp->data)) {
            instance->auth.context.auth_status.internal = true;
            instance->data->data.fs.wcnt.SF1 = 0;
            instance->data->data.fs.wcnt.SF2 = 0;
            memcpy(
                instance->data->data.fs.wcnt.data,
                rx_resp->data + FELICA_DATA_BLOCK_SIZE,
                FELICA_DATA_BLOCK_SIZE);
            instance->state = FelicaPollerStateAuthenticateExternal;
        }
    } while(false);

    return NfcCommandContinue;
}

NfcCommand felica_poller_state_handler_auth_external(FelicaPoller* instance) {
    FURI_LOG_D(TAG, "Auth External");
    uint8_t blocks[2];

    instance->data->data.fs.state.data[0] = 1;
    FelicaAuthentication* auth = &instance->auth;
    felica_calculate_mac_write(
        &auth->des_context,
        auth->session_key.data,
        instance->data->data.fs.rc.data,
        instance->data->data.fs.wcnt.data,
        instance->data->data.fs.state.data,
        instance->data->data.fs.mac_a.data);

    memcpy(instance->data->data.fs.mac_a.data + 8, instance->data->data.fs.wcnt.data, 3); //-V1086

    uint8_t tx_data[FELICA_DATA_BLOCK_SIZE * 2];
    memcpy(tx_data, instance->data->data.fs.state.data, FELICA_DATA_BLOCK_SIZE);
    memcpy(
        tx_data + FELICA_DATA_BLOCK_SIZE,
        instance->data->data.fs.mac_a.data,
        FELICA_DATA_BLOCK_SIZE);

    do {
        blocks[0] = FELICA_BLOCK_INDEX_STATE;
        blocks[1] = FELICA_BLOCK_INDEX_MAC_A;
        FelicaPollerWriteCommandResponse* tx_resp;
        FelicaError error = felica_poller_write_blocks(instance, 2, blocks, tx_data, &tx_resp);
        if(error != FelicaErrorNone || tx_resp->SF1 != 0 || tx_resp->SF2 != 0) break;

        FelicaPollerReadCommandResponse* rx_resp;
        error = felica_poller_read_blocks(instance, 1, blocks, FELICA_SERVICE_RO_ACCESS, &rx_resp);
        if(error != FelicaErrorNone || rx_resp->SF1 != 0 || rx_resp->SF2 != 0) break;

        instance->data->data.fs.state.SF1 = 0;
        instance->data->data.fs.state.SF2 = 0;
        memcpy(instance->data->data.fs.state.data, rx_resp->data, FELICA_DATA_BLOCK_SIZE);
        instance->auth.context.auth_status.external = instance->data->data.fs.state.data[0];
    } while(false);

    switch(instance->data->workflow_type) {
    case FelicaStandard:
        instance->state = FelicaPollerStateTraverseStandardSystem;
        break;
    case FelicaLite:
        instance->state = FelicaPollerStateReadLiteBlocks;
        break;
    default:
        // Unimplemented
        instance->state = FelicaPollerStateReadSuccess;
        break;
    }

    return NfcCommandContinue;
}

NfcCommand felica_poller_state_handler_traverse_standard_system(FelicaPoller* instance) {
    FURI_LOG_D(TAG, "Traverse Standard System");

    FelicaListServiceCommandResponse* response;

    felica_service_array_t service_buffer;
    felica_service_array_init(service_buffer);
    felica_area_array_t area_buffer;
    felica_area_array_init(area_buffer);

    for(uint16_t cursor = 0; cursor < 0xFFFF; cursor++) {
        FelicaError error = felica_poller_list_service_by_cursor(instance, cursor, &response);
        if(error != FelicaErrorNone) {
            FURI_LOG_E(TAG, "Error %d at cursor %04X", error, cursor);
            break;
        }

        uint8_t len = response->header.length;
        const uint8_t* list_service_payload = response->data;
        uint16_t code_begin = (uint16_t)(list_service_payload[0] | (list_service_payload[1] << 8));

        if(len != 0x0C && len != 0x0E) {
            FURI_LOG_E(TAG, "Bad command resp length 0x%02X at cursor 0x%04X", len, cursor);
            break;
        }

        if(code_begin == 0xFFFF) {
            FURI_LOG_D(TAG, "Traverse complete");
            break;
        }

        if(len == 0x0E) {
            uint16_t code_end =
                (uint16_t)(list_service_payload[2] | (list_service_payload[3] << 8));
            FelicaArea* area = felica_area_array_push_raw(area_buffer);
            memset(area, 0, sizeof *area);
            area->code = code_begin;
            area->end_code = code_end;
            area->first_idx = (uint16_t)felica_service_array_size(service_buffer);
            area->last_idx = 0;
        } else {
            FelicaService* service = felica_service_array_push_raw(service_buffer);
            memset(service, 0, sizeof *service);
            service->code = code_begin;
            service->attr = (uint8_t)(code_begin & 0x3F);

            FURI_LOG_D(TAG, "Service %04X", service->code);

            if(felica_area_array_size(area_buffer)) {
                FelicaArea* current_area = felica_area_array_back(area_buffer);
                current_area->last_idx = (uint16_t)(felica_service_array_size(service_buffer) - 1);
            }
        }
    }

    const size_t service_num = felica_service_array_size(service_buffer);
    const size_t area_num = felica_area_array_size(area_buffer);

    FelicaSystem* system = simple_array_get(instance->data->systems, instance->systems_read);
    if(service_num) {
        simple_array_init(system->services, (uint32_t)service_num);
        memcpy(
            simple_array_get(system->services, 0),
            service_buffer->ptr,
            service_num * sizeof(FelicaService));
    } else {
        simple_array_reset(system->services);
    }

    if(area_num) {
        simple_array_init(system->areas, (uint32_t)area_num);
        memcpy(
            simple_array_get(system->areas, 0), area_buffer->ptr, area_num * sizeof(FelicaArea));
    } else {
        simple_array_reset(system->areas);
    }

    FURI_LOG_I(
        TAG,
        "Services found: %lu, Areas found: %lu",
        simple_array_get_count(system->services),
        simple_array_get_count(system->areas));

    // Request key versions for all discovered areas and services.
    // FeliCa spec limits n ≤ 32 per Request Service command; batch if needed.
    // Note: 0xFFFF is not a valid Area/Service code and must never be queried here -
    // some real cards stop responding to the whole exchange when sent an out-of-range
    // code, which previously broke traversal of every system after the first.
    do {
        uint32_t svc_count = simple_array_get_count(system->services);
        uint32_t area_cnt = simple_array_get_count(system->areas);
        uint32_t total = area_cnt + svc_count;
        if(total == 0) break;

        uint16_t* codes = malloc(total * sizeof(uint16_t));
        uint16_t* key_vers = malloc(total * sizeof(uint16_t));

        for(uint32_t i = 0; i < area_cnt; i++)
            codes[i] = ((const FelicaArea*)simple_array_cget(system->areas, i))->code;
        for(uint32_t i = 0; i < svc_count; i++)
            codes[area_cnt + i] =
                ((const FelicaService*)simple_array_cget(system->services, i))->code;

        bool all_ok = true;
        for(uint32_t offset = 0; offset < total; offset += FELICA_REQUEST_SERVICE_MAX_NODES) {
            uint32_t remaining = total - offset;
            uint8_t batch = (remaining > FELICA_REQUEST_SERVICE_MAX_NODES) ?
                                FELICA_REQUEST_SERVICE_MAX_NODES :
                                (uint8_t)remaining;
            FelicaError err =
                felica_poller_request_service(instance, codes + offset, batch, key_vers + offset);
            if(err != FelicaErrorNone) {
                FURI_LOG_W(TAG, "Request service failed (offset=%lu, err=%d)", offset, err);
                for(uint32_t i = offset; i < total; i++)
                    key_vers[i] = 0xFFFF;
                all_ok = false;
                break;
            }
        }

        for(uint32_t i = 0; i < area_cnt; i++) {
            FelicaArea* area = (FelicaArea*)simple_array_get(system->areas, i);
            area->key_version = key_vers[i];
            // Area 0000 represents the System itself; mirror its key version.
            if(area->code == 0x0000) {
                system->key_version = key_vers[i];
            }
        }
        for(uint32_t i = 0; i < svc_count; i++)
            ((FelicaService*)simple_array_get(system->services, i))->key_version =
                key_vers[area_cnt + i];

        FURI_LOG_I(TAG, "System key version: %04X (all_ok=%d)", system->key_version, all_ok);

        felica_poller_read_system_aes(instance, system, codes, area_cnt, total);

        free(codes);
        free(key_vers);
    } while(false);

    felica_service_array_clear(service_buffer);
    felica_area_array_clear(area_buffer);

    instance->state = FelicaPollerStateReadStandardBlocks;
    return NfcCommandContinue;
}

NfcCommand felica_poller_state_handler_read_standard_blocks(FelicaPoller* instance) {
    FURI_LOG_D(TAG, "Read Standard Blocks");

    FelicaSystem* system = simple_array_get(instance->data->systems, instance->systems_read);
    const uint32_t service_count = simple_array_get_count(system->services);

    felica_public_block_array_t public_block_buffer;
    felica_public_block_array_init(public_block_buffer);

    bool have_read_anything = false;
    FelicaError error = FelicaErrorNone;

    for(uint32_t i = 0; i < service_count; i++) {
        const FelicaService* service = simple_array_get(system->services, i);

        if((service->attr & FELICA_SERVICE_ATTRIBUTE_UNAUTH_READ) == 0) continue;

        uint8_t block_count = 1;
        uint8_t block_list[1] = {0};
        FelicaPollerReadCommandResponse* response;
        do {
            error = felica_poller_read_blocks(
                instance, block_count, block_list, service->code, &response);

            if(error != FelicaErrorNone) {
                break;
            }

            if(response->SF1 == 0 && response->SF2 == 0) {
                FelicaPublicBlock* public_block =
                    felica_public_block_array_push_raw(public_block_buffer);
                memset(public_block, 0, sizeof *public_block);
                memcpy(public_block->block.data, response->data, FELICA_DATA_BLOCK_SIZE);

                public_block->service_code = service->code;
                public_block->block_idx = block_list[0];

                have_read_anything = true;
                block_list[0]++;
            } else {
                break; // No more blocks to read in this service, ok to continue for loop
            }
        } while(block_list[0] < FELICA_STANDARD_MAX_BLOCK_COUNT);

        if(error != FelicaErrorNone) {
            instance->felica_event.type = FelicaPollerEventTypeError;
            instance->felica_event_data.error = error;
            instance->state = FelicaPollerStateReadFailed;
            break;
        }
    }

    if(error == FelicaErrorNone) {
        instance->systems_read++;
        if(instance->systems_read == instance->systems_total) {
            instance->state = FelicaPollerStateReadSuccess;
        } else {
            instance->state = FelicaPollerStateSelectSystemIndex;
        }
    }

    if(have_read_anything) {
        const size_t n = felica_public_block_array_size(public_block_buffer);
        simple_array_init(system->public_blocks, (uint32_t)n);
        memcpy(
            simple_array_get(system->public_blocks, 0),
            public_block_buffer->ptr,
            n * sizeof(FelicaPublicBlock));
    }

    felica_public_block_array_clear(public_block_buffer);

    return NfcCommandContinue;
}

NfcCommand felica_poller_state_handler_read_lite_blocks(FelicaPoller* instance) {
    FURI_LOG_D(TAG, "Read Lite Blocks");

    uint8_t block_count = 1;
    uint8_t block_list[4] = {0, 0, 0, 0};
    block_list[0] = instance->block_index;

    instance->block_index++;
    if(instance->block_index == FELICA_BLOCK_INDEX_REG + 1) {
        instance->block_index = FELICA_BLOCK_INDEX_RC;
    } else if(instance->block_index == FELICA_BLOCK_INDEX_MC + 1) {
        instance->block_index = FELICA_BLOCK_INDEX_WCNT;
    } else if(instance->block_index == FELICA_BLOCK_INDEX_STATE + 1) {
        instance->block_index = FELICA_BLOCK_INDEX_CRC_CHECK;
    }

    FelicaPollerReadCommandResponse* response;
    FelicaError error = felica_poller_read_blocks(
        instance, block_count, block_list, FELICA_SERVICE_RO_ACCESS, &response);
    if(error == FelicaErrorNone) {
        block_count = (response->SF1 == 0) ? response->block_count : block_count;
        uint8_t* data_ptr =
            instance->data->data.dump + instance->data->blocks_total * sizeof(FelicaBlock);

        *data_ptr++ = response->SF1;
        *data_ptr++ = response->SF2;

        if(response->SF1 == 0) {
            uint8_t* response_data_ptr = response->data;
            instance->data->blocks_read++;
            memcpy(data_ptr, response_data_ptr, FELICA_DATA_BLOCK_SIZE);
        } else {
            memset(data_ptr, 0, FELICA_DATA_BLOCK_SIZE);
        }
        instance->data->blocks_total++;

        if(instance->data->blocks_total == FELICA_BLOCKS_TOTAL_COUNT) {
            instance->state = FelicaPollerStateReadSuccess;
        }
    } else {
        instance->felica_event.type = FelicaPollerEventTypeError;
        instance->felica_event_data.error = error;
        instance->state = FelicaPollerStateReadFailed;
    }

    return NfcCommandContinue;
}

NfcCommand felica_poller_state_handler_read_success(FelicaPoller* instance) {
    FURI_LOG_D(TAG, "Read Success");

    if((!instance->auth.context.auth_status.internal ||
        !instance->auth.context.auth_status.external) &&
       instance->data->workflow_type == FelicaLite) {
        if(instance->data->blocks_read != 0) {
            instance->data->blocks_read--;
        }
        instance->felica_event.type = FelicaPollerEventTypeIncomplete;
    } else {
        memcpy(
            instance->data->data.fs.ck.data,
            instance->auth.context.card_key.data,
            FELICA_DATA_BLOCK_SIZE);
        instance->felica_event.type = FelicaPollerEventTypeReady;
    }

    if(instance->data->workflow_type == FelicaStandard) {
        instance->data->idm = instance->card_idm;
        instance->data->pmm = instance->card_pmm;
    }

    instance->felica_event_data.error = FelicaErrorNone;
    return instance->callback(instance->general_event, instance->context);
}

NfcCommand felica_poller_state_handler_read_failed(FelicaPoller* instance) {
    FURI_LOG_D(TAG, "Read Fail");
    instance->callback(instance->general_event, instance->context);
    if(instance->data->workflow_type == FelicaStandard) {
        instance->data->idm = instance->card_idm;
        instance->data->pmm = instance->card_pmm;
    }

    return NfcCommandStop;
}

static const FelicaPollerReadHandler felica_poller_handler[FelicaPollerStateNum] = {
    [FelicaPollerStateIdle] = felica_poller_state_handler_idle,
    [FelicaPollerStateActivated] = felica_poller_state_handler_activate,
    [FelicaPollerStateListSystem] = felica_poller_state_handler_list_system,
    [FelicaPollerStateSelectSystemIndex] = felica_poller_state_handler_select_system_idx,
    [FelicaPollerStateAuthenticateInternal] = felica_poller_state_handler_auth_internal,
    [FelicaPollerStateAuthenticateExternal] = felica_poller_state_handler_auth_external,
    [FelicaPollerStateTraverseStandardSystem] =
        felica_poller_state_handler_traverse_standard_system,
    [FelicaPollerStateReadStandardBlocks] = felica_poller_state_handler_read_standard_blocks,
    [FelicaPollerStateReadLiteBlocks] = felica_poller_state_handler_read_lite_blocks,
    [FelicaPollerStateReadSuccess] = felica_poller_state_handler_read_success,
    [FelicaPollerStateReadFailed] = felica_poller_state_handler_read_failed,
};

static NfcCommand felica_poller_run(NfcGenericEvent event, void* context) {
    furi_assert(context);
    furi_assert(event.protocol == NfcProtocolInvalid);
    furi_assert(event.event_data);

    FelicaPoller* instance = context;
    NfcEvent* nfc_event = event.event_data;
    NfcCommand command = NfcCommandContinue;

    if(nfc_event->type == NfcEventTypePollerReady) {
        command = felica_poller_handler[instance->state](instance);
    }

    return command;
}

static bool felica_poller_detect(NfcGenericEvent event, void* context) {
    furi_assert(context);
    furi_assert(event.event_data);
    furi_assert(event.instance);
    furi_assert(event.protocol == NfcProtocolInvalid);

    bool protocol_detected = false;
    FelicaPoller* instance = context;
    NfcEvent* nfc_event = event.event_data;
    furi_assert(instance->state == FelicaPollerStateIdle);

    if(nfc_event->type == NfcEventTypePollerReady) {
        FelicaError error = felica_poller_activate(instance, instance->data);
        protocol_detected = (error == FelicaErrorNone);
    }

    return protocol_detected;
}

const NfcPollerBase nfc_poller_felica = {
    .alloc = (NfcPollerAlloc)felica_poller_alloc,
    .free = (NfcPollerFree)felica_poller_free,
    .set_callback = (NfcPollerSetCallback)felica_poller_set_callback,
    .run = (NfcPollerRun)felica_poller_run,
    .detect = (NfcPollerDetect)felica_poller_detect,
    .get_data = (NfcPollerGetData)felica_poller_get_data,
};
