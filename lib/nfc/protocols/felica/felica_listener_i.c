#include "felica_listener_i.h"

#include <nfc/helpers/felica_crc.h>
#include <nfc/helpers/felica_log.h>
#include <furi_hal_random.h>

#define FELICA_WCNT_MC2_FF_MAX_VALUE           (0x00FFFFFFU)
#define FELICA_WCNT_MC2_00_MAX_VALUE           (0x00FFFE00U)
#define FELICA_WCNT_MC2_00_WARNING_BEGIN_VALUE (0x00001027U)
#define FELICA_WCNT_MC2_00_WARNING_END_VALUE   (0x00FFFDFFU)

#define FELICA_MC_BYTE_GET(data, byte)      (data->data.fs.mc.data[byte])
#define FELICA_SYSTEM_BLOCK_RO_ACCESS(data) (FELICA_MC_BYTE_GET(data, FELICA_MC_ALL_BYTE) == 0x00)
#define FELICA_SYSTEM_BLOCK_RW_ACCESS(data) (FELICA_MC_BYTE_GET(data, FELICA_MC_ALL_BYTE) == 0xFF)

#define FELICA_LISTENER_BLOCK_LIST_ITEM_SIZE_MIN ((uint8_t)sizeof(FelicaBlockListElement))
#define FELICA_LISTENER_BLOCK_LIST_ITEM_SIZE(item)                    \
    ((item->length == 1) ? FELICA_LISTENER_BLOCK_LIST_ITEM_SIZE_MIN : \
                           (FELICA_LISTENER_BLOCK_LIST_ITEM_SIZE_MIN + 1))

static uint32_t felica_wcnt_get_max_value(const FelicaData* data) {
    if(!FELICA_SYSTEM_BLOCK_RO_ACCESS(data) && !FELICA_SYSTEM_BLOCK_RW_ACCESS(data)) {
        furi_crash("MC[2] reserved values are forbidden");
    }
    return (FELICA_SYSTEM_BLOCK_RW_ACCESS(data)) ? FELICA_WCNT_MC2_FF_MAX_VALUE :
                                                   FELICA_WCNT_MC2_00_MAX_VALUE;
}

static bool felica_wcnt_check_warning_boundary(const FelicaData* data) {
    const uint32_t* wcnt_ptr = (uint32_t*)data->data.fs.wcnt.data;
    return FELICA_SYSTEM_BLOCK_RO_ACCESS(data) &&
           ((*wcnt_ptr > FELICA_WCNT_MC2_00_WARNING_BEGIN_VALUE) &&
            (*wcnt_ptr < FELICA_WCNT_MC2_00_WARNING_END_VALUE));
}

static bool felica_wcnt_check_error_boundary(const FelicaData* data) {
    const uint32_t wcnt_max = felica_wcnt_get_max_value(data);
    const uint32_t* wcnt_ptr = (const uint32_t*)data->data.fs.wcnt.data;
    return *wcnt_ptr != wcnt_max;
}

void felica_wcnt_increment(FelicaData* data) {
    furi_assert(data);

    const uint32_t wcnt_max = felica_wcnt_get_max_value(data);
    uint32_t* wcnt_ptr = (uint32_t*)data->data.fs.wcnt.data;
    if(*wcnt_ptr < wcnt_max) {
        *wcnt_ptr += 1;
    }
}

static void felica_wcnt_post_process(FelicaData* data) {
    uint32_t* wcnt_ptr = (uint32_t*)data->data.fs.wcnt.data;

    if(FELICA_SYSTEM_BLOCK_RO_ACCESS(data) && (*wcnt_ptr > FELICA_WCNT_MC2_00_MAX_VALUE)) {
        *wcnt_ptr = 0;
    }
}

static bool
    felica_listener_block_list_item_validate_block_number(const FelicaBlockListElement* item) {
    bool valid = true;
    if(item->length == 0) {
        uint8_t D2_block_number = *(&item->block_number + 1);
        valid = D2_block_number == 0;
    }
    return valid;
}

static const FelicaBlockListElement* felica_listener_block_list_iterate(
    FelicaListener* instance,
    const FelicaBlockListElement* prev_item,
    const uint8_t item_size) {
    FelicaBlockListElement* next_item = NULL;
    if(instance->request_size_buf >= FELICA_LISTENER_BLOCK_LIST_ITEM_SIZE_MIN) {
        next_item = (FelicaBlockListElement*)((uint8_t*)prev_item + item_size);

        uint8_t next_item_size = FELICA_LISTENER_BLOCK_LIST_ITEM_SIZE(next_item);

        if(instance->request_size_buf < next_item_size) {
            next_item = NULL;
            instance->request_size_buf = 0;
        } else {
            instance->request_size_buf -= next_item_size;
        }
    }

    return next_item;
}

const FelicaBlockListElement* felica_listener_block_list_item_get_first(
    FelicaListener* instance,
    const FelicaListenerRequest* request) {
    furi_assert(instance);
    furi_assert(request);

    instance->request_size_buf = request->base.length - sizeof(FelicaListenerGenericRequest);
    return felica_listener_block_list_iterate(instance, request->list, 0);
}

const FelicaBlockListElement* felica_listener_block_list_item_get_next(
    FelicaListener* instance,
    const FelicaBlockListElement* prev_item) {
    furi_assert(instance);
    furi_assert(prev_item);

    return felica_listener_block_list_iterate(
        instance, prev_item, FELICA_LISTENER_BLOCK_LIST_ITEM_SIZE(prev_item));
}

const FelicaListenerWriteBlockData* felica_listener_get_write_request_data_pointer(
    const FelicaListener* const instance,
    const FelicaListenerGenericRequest* const generic_request) {
    furi_assert(instance);
    furi_assert(generic_request);

    return (const FelicaListenerWriteBlockData*)((uint8_t*)generic_request +
                                                 sizeof(FelicaListenerGenericRequest) +
                                                 instance->block_list_size);
}

static bool felica_listener_check_write_request_data_size(
    const FelicaListener* const instance,
    const FelicaListenerRequest* request,
    const uint8_t fact_item_cnt) {
    uint8_t possible_data_size = fact_item_cnt * FELICA_DATA_BLOCK_SIZE;
    uint8_t fact_data_size =
        request->base.length - sizeof(FelicaListenerGenericRequest) - instance->block_list_size;
    return possible_data_size <= fact_data_size;
}

static bool felica_listener_test_block_list_size_bounds(const FelicaListenerGenericRequest* req) {
    bool valid = false;
    if(req->header.code == FELICA_CMD_READ_WITHOUT_ENCRYPTION) {
        valid =
            (req->header.block_count >= FELICA_LISTENER_READ_BLOCK_COUNT_MIN &&
             req->header.block_count <= FELICA_LISTENER_READ_BLOCK_COUNT_MAX);
    } else if(req->header.code == FELICA_CMD_WRITE_WITHOUT_ENCRYPTION) {
        valid =
            (req->header.block_count >= FELICA_LISTENER_WRITE_BLOCK_COUNT_MIN &&
             req->header.block_count <= FELICA_LISTENER_WRITE_BLOCK_COUNT_MAX);
    }

    return valid;
}

static uint8_t felica_listener_get_block_list_item_count_size(
    FelicaListener* instance,
    FelicaListenerRequest* request) {
    uint8_t list_size = 0;
    uint8_t item_cnt = 0;

    uint8_t max_item_cnt = (request->base.header.code == FELICA_CMD_READ_WITHOUT_ENCRYPTION) ?
                               FELICA_LISTENER_READ_BLOCK_COUNT_MAX :
                               FELICA_LISTENER_WRITE_BLOCK_COUNT_MAX;

    const FelicaBlockListElement* item =
        felica_listener_block_list_item_get_first(instance, request);

    while((item != NULL) && (item_cnt < max_item_cnt)) {
        item_cnt++;

        if(request->base.header.code == FELICA_CMD_WRITE_WITHOUT_ENCRYPTION) {
            if(instance->request_size_buf >= FELICA_DATA_BLOCK_SIZE) {
                instance->request_size_buf -= FELICA_DATA_BLOCK_SIZE;
            } else {
                instance->request_size_buf = 0;
            }
        }

        list_size += FELICA_LISTENER_BLOCK_LIST_ITEM_SIZE(item);
        item = felica_listener_block_list_item_get_next(instance, item);
    }

    instance->block_list_size = list_size;
    return item_cnt;
}

bool felica_listener_check_block_list_size(
    FelicaListener* instance,
    FelicaListenerGenericRequest* req) {
    furi_assert(instance);
    furi_assert(req);

    if(req->header.code == FELICA_CMD_POLLING ||
       req->header.code == FELICA_CMD_REQUEST_SYSTEM_CODE ||
       req->header.code == FELICA_CMD_LIST_SERVICE_CODE ||
       req->header.code == FELICA_CMD_REQUEST_SERVICE ||
       req->header.code == FELICA_CMD_REQUEST_RESPONSE) {
        return true;
    }

    // Standard mode: these commands are not Lite block lists. Their lengths are checked
    // by the dispatcher (fixed-size commands) or by their handlers.
    if(instance->data->workflow_type == FelicaStandard &&
       (req->header.code == FELICA_CMD_READ_WITHOUT_ENCRYPTION ||
        req->header.code == FELICA_CMD_WRITE_WITHOUT_ENCRYPTION ||
        req->header.code == FELICA_CMD_AUTHENTICATION1 ||
        req->header.code == FELICA_CMD_AUTHENTICATION2 || req->header.code == FELICA_CMD_READ ||
        req->header.code == FELICA_CMD_WRITE || req->header.code == FELICA_CMD_RESET_MODE ||
        req->header.code == FELICA_CMD_REQUEST_SERVICE_V2 ||
        req->header.code == FELICA_CMD_GET_SYSTEM_STATUS ||
        req->header.code == FELICA_CMD_REQUEST_SPEC_VERSION ||
        req->header.code == FELICA_CMD_AUTHENTICATION1_V2 ||
        req->header.code == FELICA_CMD_AUTHENTICATION2_V2 ||
        req->header.code == FELICA_CMD_READ_V2 || req->header.code == FELICA_CMD_WRITE_V2)) {
        return true;
    }

    FelicaListenerRequest* request = (FelicaListenerRequest*)req;
    bool valid = true;

    uint8_t item_cnt = felica_listener_get_block_list_item_count_size(instance, request);
    valid = (item_cnt > 0);

    if(felica_listener_test_block_list_size_bounds(req) &&
       (item_cnt < request->base.header.block_count)) {
        valid = false;
    }

    if(valid && request->base.header.code == FELICA_CMD_WRITE_WITHOUT_ENCRYPTION) {
        valid &= felica_listener_check_write_request_data_size(instance, request, item_cnt);
    }

    return valid;
}

FelicaIDm felica_listener_get_system_idm(const FelicaListener* instance, uint8_t system_idx) {
    furi_assert(instance);
    furi_assert(system_idx < FELICA_LISTENER_SYSTEM_COUNT_MAX);

    FelicaIDm idm = instance->data->idm;
    // System 0 uses the card's base IDm untouched - only non-zero System indices get
    // their index encoded into the upper nibble. Unconditionally masking byte 0 here
    // would corrupt the base IDm's real upper nibble for cards where it isn't already
    // zero, making the emulated card report an IDm inconsistent with what the reader
    // saw during the initial (hardware-handled) wildcard Polling.
    if(system_idx != 0) {
        idm.data[0] = (uint8_t)((idm.data[0] & 0x0F) | (system_idx << 4));
    }
    return idm;
}

FelicaIDm felica_listener_get_current_idm(const FelicaListener* instance) {
    furi_assert(instance);

    return felica_listener_get_system_idm(instance, instance->current_system_idx);
}

bool felica_listener_check_idm(const FelicaListener* instance, const FelicaIDm* request_idm) {
    furi_assert(instance);
    furi_assert(request_idm);

    const FelicaIDm idm = felica_listener_get_current_idm(instance);
    return memcmp(idm.data, request_idm->data, 8) == 0;
}

bool felica_listener_find_system_by_idm(
    const FelicaListener* instance,
    const FelicaIDm* idm,
    uint8_t* system_idx) {
    furi_assert(instance);
    furi_assert(idm);
    furi_assert(system_idx);

    // Only FeliCa Standard dumps hold several Systems. Lite(-S) keeps answering to the
    // IDm of the current System alone, as it always has.
    if(instance->data->workflow_type != FelicaStandard) {
        if(!felica_listener_check_idm(instance, idm)) return false;
        *system_idx = instance->current_system_idx;
        return true;
    }

    // Each System has its own IDm (unofficial manual §3.4.1). Compare from System 0
    // upward so a base IDm whose upper nibble is already set resolves to System 0.
    // A Standard dump without any System still has the base IDm of System 0.
    uint32_t system_count = simple_array_get_count(instance->data->systems);
    if(system_count == 0) system_count = 1;
    if(system_count > FELICA_LISTENER_SYSTEM_COUNT_MAX) {
        system_count = FELICA_LISTENER_SYSTEM_COUNT_MAX;
    }
    for(uint32_t i = 0; i < system_count; i++) {
        const FelicaIDm system_idm = felica_listener_get_system_idm(instance, (uint8_t)i);
        if(memcmp(system_idm.data, idm->data, sizeof(system_idm.data)) == 0) {
            *system_idx = (uint8_t)i;
            return true;
        }
    }
    return false;
}

void felica_listener_refill_r2(FelicaListener* instance) {
    furi_assert(instance);

    furi_hal_random_fill_buf(instance->r2_next, sizeof(instance->r2_next));
    furi_hal_random_fill_buf(instance->aes_r2_next, sizeof(instance->aes_r2_next));
    furi_hal_random_fill_buf(instance->aes_c3c_next, sizeof(instance->aes_c3c_next));
}

void felica_listener_set_mode(FelicaListener* instance, uint8_t mode) {
    furi_assert(instance);
    furi_assert(mode <= FELICA_LISTENER_MODE_3);

    instance->mode = mode;
    felica_listener_sync_sensf_res(instance);
}

bool felica_listener_chip_answers_polling(const FelicaListener* instance) {
    furi_assert(instance);

    // The ST25R3916 can answer a Polling by itself from 21 fixed bytes: one System Code,
    // IDm, PMm and one pair of Request Data bytes sent for any non-zero Request Code.
    // That covers FeliCa Lite(-S), which has one System and never leaves Mode 0.
    //
    // A FeliCa Standard card does not fit: it holds several Systems with an IDm each,
    // returns different Request Data for Request Codes 01 and 02 (and what it returns
    // differs from card to card), and outside Mode 0 must ignore a Polling for the
    // current System while still switching on one for another System (unofficial manual
    // §5 (8)(9)). So for a Standard dump the chip stays quiet in every mode and
    // felica_listener_process_polling() answers from the dump.
    return (instance->data->workflow_type != FelicaStandard) &&
           (instance->mode == FELICA_LISTENER_MODE_0);
}

void felica_listener_sync_sensf_res(FelicaListener* instance) {
    furi_assert(instance);

    // Most mode changes keep the same setting, so skip the SPI write for those.
    const bool sensf_res_enabled = felica_listener_chip_answers_polling(instance);
    if(instance->sensf_res_enabled != sensf_res_enabled) {
        nfc_felica_listener_set_sensf_res_enabled(instance->nfc, sensf_res_enabled);
        instance->sensf_res_enabled = sensf_res_enabled;
    }
}

void felica_listener_clear_auth_session(FelicaListener* instance) {
    furi_assert(instance);

    instance->des_comm_counter = 0;
    instance->auth_area_count = 0;
    instance->auth_service_count = 0;
    instance->auth_system_idx = 0;
    memset(instance->r1, 0, sizeof(instance->r1));
    memset(instance->r2, 0, sizeof(instance->r2));
    memset(instance->des_user_key, 0, sizeof(instance->des_user_key));
    memset(instance->des_group_key, 0, sizeof(instance->des_group_key));
    instance->auth_scheme = FELICA_LISTENER_AUTH_SCHEME_NONE;
    instance->aes_last_tn = 0;
    memset(instance->aes_r1, 0, sizeof(instance->aes_r1));
    memset(instance->aes_r2, 0, sizeof(instance->aes_r2));
    memset(instance->aes_c3c, 0, sizeof(instance->aes_c3c));
    memset(instance->aes_challenge_2b, 0, sizeof(instance->aes_challenge_2b));
    memset(instance->aes_enc_key, 0, sizeof(instance->aes_enc_key));
    memset(instance->aes_mac_key, 0, sizeof(instance->aes_mac_key));
    // r2_next (and its AES counterparts) is kept: it is the nonce for the next Authentication1, primed in
    // felica_listener_alloc() and refreshed after each Authentication1 response.
    // Drawing a new one here would put the RNG on the RF path (or in Field Off).
}

void felica_listener_reset_mode(FelicaListener* instance) {
    furi_assert(instance);

    felica_listener_clear_auth_session(instance);
    // Deferred: the chip follows at felica_listener_sync_sensf_res(), which the frame
    // loop calls once any response is out.
    instance->mode = FELICA_LISTENER_MODE_0;
}

bool felica_listener_select_system(FelicaListener* instance, uint8_t system_idx) {
    furi_assert(instance);

    if(system_idx == instance->current_system_idx) return false;

    // "現在操作されているシステムが切り替わりMode0にリセットされます" - switching the
    // System resets the card to Mode 0 (unofficial manual §4.1.6). The session belongs
    // to the System it was opened on, so it ends here too.
    instance->current_system_idx = system_idx;
    felica_listener_reset_mode(instance);
    return true;
}

void felica_listener_reset(FelicaListener* instance) {
    furi_assert(instance);

    // FeliCa Lite(-S) authentication state.
    instance->auth.context.auth_status.internal = false;
    instance->auth.context.auth_status.external = false;
    instance->data->data.fs.state.data[0] = 0;
    instance->rc_written = false;
    memset(instance->auth.session_key.data, 0, FELICA_DATA_BLOCK_SIZE);

    // Power loss puts the card in Mode 0 (unofficial manual §5 (2); JIS X 6319-4 §10.2)
    // on System 0.
    // This runs from the Field Off event on the NFC worker thread: nothing in here may
    // draw from the RNG, which spins on a hardware semaphore shared with the radio core.
    instance->current_system_idx = 0;
    felica_listener_reset_mode(instance);
    felica_listener_sync_sensf_res(instance);

    memcpy(instance->data->data.fs.mc.data, instance->mc_shadow.data, FELICA_DATA_BLOCK_SIZE);

    felica_wcnt_post_process(instance->data);
}

static uint8_t felica_listener_get_block_index(uint8_t number) {
    if(number >= FELICA_BLOCK_INDEX_RC && number < FELICA_BLOCK_INDEX_WCNT) {
        return number - 0x80 + FELICA_BLOCK_INDEX_REG + 1;
    } else if(number >= FELICA_BLOCK_INDEX_WCNT && number <= FELICA_BLOCK_INDEX_STATE) {
        return number - 0x90 + 9 + FELICA_BLOCK_INDEX_REG + 1;
    } else if(number == FELICA_BLOCK_INDEX_CRC_CHECK) {
        return number - 0x90 + 9 + FELICA_BLOCK_INDEX_REG + 2;
    }

    return number;
}

static bool felica_block_exists(uint8_t number) {
    return !(
        (number > FELICA_BLOCK_INDEX_REG && number < FELICA_BLOCK_INDEX_RC) ||
        (number > FELICA_BLOCK_INDEX_MC && number < FELICA_BLOCK_INDEX_WCNT) ||
        (number > FELICA_BLOCK_INDEX_STATE && number < FELICA_BLOCK_INDEX_CRC_CHECK) ||
        (number > FELICA_BLOCK_INDEX_CRC_CHECK));
}

static bool
    felica_get_mc_bit(const FelicaListener* instance, uint8_t byte_index, uint8_t bit_number) {
    uint8_t* mc = instance->data->data.fs.mc.data;

    uint16_t flags = *((uint16_t*)&mc[byte_index]);
    bool bit = (flags & (1 << bit_number)) != 0;
    return bit;
}

static bool felica_block_requires_auth(
    const FelicaListener* instance,
    uint8_t command,
    uint8_t block_number) {
    bool need_auth = false;
    if(block_number <= FELICA_BLOCK_INDEX_REG) {
        uint8_t mc_flag_index = command;
        need_auth = felica_get_mc_bit(instance, mc_flag_index, block_number);
    }
    return need_auth;
}

static bool felica_block_is_readonly(const FelicaListener* instance, uint8_t block_number) {
    bool readonly = false;
    if(block_number <= FELICA_BLOCK_INDEX_REG) {
        readonly = !felica_get_mc_bit(instance, FELICA_MC_SP_REG_ALL_RW_BYTES_0_1, block_number);
    } else if(
        ((block_number == FELICA_BLOCK_INDEX_ID) || (block_number == FELICA_BLOCK_INDEX_SER_C)) ||
        (block_number >= FELICA_BLOCK_INDEX_CKV && block_number <= FELICA_BLOCK_INDEX_CK)) {
        const FelicaData* data = instance->data;
        readonly = FELICA_SYSTEM_BLOCK_RO_ACCESS(data);
    } else if(
        (block_number == FELICA_BLOCK_INDEX_MAC) || (block_number == FELICA_BLOCK_INDEX_WCNT) ||
        (block_number == FELICA_BLOCK_INDEX_D_ID) ||
        (block_number == FELICA_BLOCK_INDEX_CRC_CHECK)) {
        readonly = true;
    }
    return readonly;
}

static bool felica_block_requires_mac(const FelicaListener* instance, uint8_t block_number) {
    bool need_mac = false;
    if(block_number <= FELICA_BLOCK_INDEX_REG) {
        need_mac = felica_get_mc_bit(instance, FELICA_MC_SP_REG_W_MAC_A_BYTES_10_11, block_number);
    } else if(block_number == FELICA_BLOCK_INDEX_CK || block_number == FELICA_BLOCK_INDEX_CKV) {
        need_mac = felica_get_mc_bit(instance, FELICA_MC_CKCKV_W_MAC_A, 0);
    } else if(block_number == FELICA_BLOCK_INDEX_STATE) {
        need_mac = felica_get_mc_bit(instance, FELICA_MC_STATE_W_MAC_A, 0);
    }
    return need_mac;
}

static void felica_handler_read_block(
    FelicaListener* instance,
    const uint8_t block_number,
    const uint8_t resp_data_index,
    FelicaListenerReadCommandResponse* response) {
    uint8_t num = felica_listener_get_block_index(block_number);
    memcpy(
        &response->data[resp_data_index * FELICA_DATA_BLOCK_SIZE],
        &instance->data->data.dump[num * (FELICA_DATA_BLOCK_SIZE + 2) + 2],
        FELICA_DATA_BLOCK_SIZE);
    response->header.length += FELICA_DATA_BLOCK_SIZE;
}

static void felica_handler_read_all_zeros(
    FelicaListener* instance,
    const uint8_t block_number,
    const uint8_t resp_data_index,
    FelicaListenerReadCommandResponse* response) {
    UNUSED(instance);
    UNUSED(block_number);

    memset(&response->data[resp_data_index * FELICA_DATA_BLOCK_SIZE], 0, FELICA_DATA_BLOCK_SIZE);
    response->header.length += FELICA_DATA_BLOCK_SIZE;
}

static void felica_handler_read_mac_a_block(
    FelicaListener* instance,
    const uint8_t block_number,
    const uint8_t resp_data_index,
    FelicaListenerReadCommandResponse* response) {
    if((resp_data_index != response->block_count - 1) || (resp_data_index == 0)) {
        felica_handler_read_all_zeros(instance, block_number, resp_data_index, response);
        instance->mac_calc_start = resp_data_index + 1;
    } else {
        felica_calculate_mac_read(
            &instance->auth.des_context,
            instance->auth.session_key.data,
            instance->data->data.fs.rc.data,
            &instance->requested_blocks[instance->mac_calc_start],
            response->block_count - instance->mac_calc_start,
            &response->data[instance->mac_calc_start * FELICA_DATA_BLOCK_SIZE],
            instance->data->data.fs.mac_a.data);
        felica_handler_read_block(instance, block_number, resp_data_index, response);
    }
}

FelicaCommanReadBlockHandler felica_listener_get_read_block_handler(const uint8_t block_number) {
    FelicaCommanReadBlockHandler handler = felica_handler_read_block;

    if(block_number == FELICA_BLOCK_INDEX_RC || block_number == FELICA_BLOCK_INDEX_CK) {
        handler = felica_handler_read_all_zeros;
    } else if(block_number == FELICA_BLOCK_INDEX_MAC_A) {
        handler = felica_handler_read_mac_a_block;
    }

    return handler;
}

static bool felica_validate_read_block_list(
    FelicaListener* instance,
    const FelicaListenerReadRequest* const request,
    FelicaCommandResponseHeader* response) {
    uint8_t mac_a_pos = 0;
    bool mac_a_present = false, mac_present = false;

    const FelicaBlockListElement* item =
        felica_listener_block_list_item_get_first(instance, request);
    for(uint8_t i = 0; i < request->base.header.block_count; i++) {
        if(item->service_code != 0) {
            response->SF1 = (1 << i);
            response->SF2 = FELICA_SF2_ERROR_BLOCK_LIST_SERVICE_ORDER;
            return false;
        } else if(item->access_mode != 0) {
            response->SF1 = (1 << i);
            response->SF2 = FELICA_SF2_ERROR_BLOCK_LIST_ACCESS_MODE;
            return false;
        } else if(
            !felica_listener_block_list_item_validate_block_number(item) ||
            !felica_block_exists(item->block_number) ||
            (felica_block_is_readonly(instance, item->block_number) &&
             request->base.header.service_code != FELICA_SERVICE_RO_ACCESS)) {
            response->SF1 = (1 << i);
            response->SF2 = FELICA_SF2_ERROR_BLOCK_NUMBER;
            return false;
        } else if(item->block_number == FELICA_BLOCK_INDEX_MAC) {
            mac_present = true;
        } else if(item->block_number == FELICA_BLOCK_INDEX_MAC_A) {
            if(!instance->rc_written) {
                response->SF1 = (1 << i);
                response->SF2 = FELICA_SF2_ERROR_RC_MAC_WCNT;
                return false;
            }
            if(!mac_a_present) {
                mac_a_present = true;
                mac_a_pos = i;
            }
        } else if(
            felica_block_requires_auth(instance, request->base.header.code, item->block_number) &&
            !instance->auth.context.auth_status.external) {
            response->SF1 = (1 << i);
            response->SF2 = FELICA_SF2_ERROR_AUTHENTICATION_REQUIRED;
            return false;
        }

        if(mac_a_present && mac_present) {
            response->SF1 = (1 << mac_a_pos);
            response->SF2 = FELICA_SF2_ERROR_MAC_BLOCKS_MIXED;
            return false;
        }

        item = felica_listener_block_list_item_get_next(instance, item);
    }
    return true;
}

bool felica_listener_validate_read_request_and_set_sf(
    FelicaListener* instance,
    const FelicaListenerReadRequest* const request,
    FelicaCommandResponseHeader* resp_header) {
    furi_assert(instance);
    furi_assert(request);
    furi_assert(resp_header);

    bool valid = false;
    do {
        if(request->base.header.service_num != 0x01) {
            resp_header->SF1 = 0xFF;
            resp_header->SF2 = FELICA_SF2_ERROR_SERVICE_COUNT;
            break;
        }
        if((request->base.header.code == FELICA_CMD_READ_WITHOUT_ENCRYPTION) &&
           (request->base.header.block_count < FELICA_LISTENER_READ_BLOCK_COUNT_MIN ||
            request->base.header.block_count > FELICA_LISTENER_READ_BLOCK_COUNT_MAX)) {
            resp_header->SF1 = 0xFF;
            resp_header->SF2 = FELICA_SF2_ERROR_BLOCK_COUNT;
            break;
        }

        if(request->base.header.service_code != FELICA_SERVICE_RO_ACCESS &&
           request->base.header.service_code != FELICA_SERVICE_RW_ACCESS) {
            resp_header->SF1 = 0x01;
            resp_header->SF2 = FELICA_SF2_ERROR_SERVICE_CODE;
            break;
        }

        if(!felica_validate_read_block_list(instance, request, resp_header)) break;

        resp_header->SF1 = FELICA_SF1_SUCCESS;
        resp_header->SF2 = FELICA_SF2_SUCCESS;
        valid = true;
    } while(false);

    return valid;
}

static bool felica_validate_write_block_list(
    FelicaListener* instance,
    const FelicaListenerWriteRequest* const request,
    const FelicaListenerWriteBlockData* const data,
    FelicaListenerWriteCommandResponse* response) {
    const FelicaBlockListElement* items[FELICA_LISTENER_WRITE_BLOCK_COUNT_MAX] = {};
    items[0] = felica_listener_block_list_item_get_first(instance, request);
    items[1] = felica_listener_block_list_item_get_next(instance, items[0]);

    bool write_with_mac = false;
    if(request->base.header.block_count == FELICA_LISTENER_WRITE_BLOCK_COUNT_MAX &&
       items[1]->block_number == FELICA_BLOCK_INDEX_MAC_A) {
        write_with_mac = true;
    } else if(
        request->base.header.block_count < FELICA_LISTENER_WRITE_BLOCK_COUNT_MIN ||
        request->base.header.block_count > FELICA_LISTENER_WRITE_BLOCK_COUNT_MAX) {
        response->SF1 = 0x02;
        response->SF2 = FELICA_SF2_ERROR_RC_MAC_WCNT;
        return false;
    }

    for(uint8_t i = 0; i < request->base.header.block_count; i++) {
        const FelicaBlockListElement* item = items[i];
        if(!felica_listener_block_list_item_validate_block_number(item) ||
           !felica_block_exists(item->block_number) ||
           ((i == 1) && (item->block_number != FELICA_BLOCK_INDEX_MAC_A))) {
            response->SF1 = (1 << i);
            response->SF2 = FELICA_SF2_ERROR_BLOCK_NUMBER;
            return false;
        }

        if(felica_block_is_readonly(instance, item->block_number) ||
           (felica_block_requires_mac(instance, item->block_number) && !write_with_mac) ||
           ((i == 0) && (item->block_number == FELICA_BLOCK_INDEX_MAC_A))) {
            response->SF1 = 0x01;
            response->SF2 = FELICA_SF2_ERROR_BLOCK_NUMBER;
            return false;
        }

        if(item->service_code != 0) {
            response->SF1 = (1 << i);
            response->SF2 = FELICA_SF2_ERROR_BLOCK_LIST_SERVICE_ORDER;
            return false;
        } else if(item->access_mode != 0) {
            response->SF1 = (1 << i);
            response->SF2 = FELICA_SF2_ERROR_BLOCK_LIST_ACCESS_MODE;
            return false;
        } else if((i == 1) && (item->block_number == FELICA_BLOCK_INDEX_MAC_A)) {
            uint8_t calculated_mac[8];
            felica_calculate_mac_write(
                &instance->auth.des_context,
                instance->auth.session_key.data,
                instance->data->data.fs.rc.data,
                data->blocks[1].data + 8,
                data->blocks[0].data,
                calculated_mac);

            if(!instance->rc_written || (memcmp(calculated_mac, data->blocks[1].data, 8) != 0) ||
               !felica_wcnt_check_error_boundary(instance->data)) {
                response->SF1 = 0x02;
                response->SF2 = FELICA_SF2_ERROR_RC_MAC_WCNT;
                return false;
            }
        } else if(
            felica_block_requires_auth(instance, request->base.header.code, item->block_number) &&
            !instance->auth.context.auth_status.external) {
            response->SF1 = 0x01;
            response->SF2 = FELICA_SF2_ERROR_AUTHENTICATION_REQUIRED;
            return false;
        }
    }
    return true;
}

bool felica_listener_validate_write_request_and_set_sf(
    FelicaListener* instance,
    const FelicaListenerWriteRequest* const request,
    const FelicaListenerWriteBlockData* const data,
    FelicaListenerWriteCommandResponse* response) {
    furi_assert(instance);
    furi_assert(request);
    furi_assert(data);
    furi_assert(response);

    bool valid = false;
    do {
        if(request->base.header.service_num != 0x01) {
            response->SF1 = 0xFF;
            response->SF2 = FELICA_SF2_ERROR_SERVICE_COUNT;
            break;
        }

        if((request->base.header.code == FELICA_CMD_WRITE_WITHOUT_ENCRYPTION) &&
           (request->base.header.block_count < 0x01 || request->base.header.block_count > 0x02)) {
            response->SF1 = 0xFF;
            response->SF2 = FELICA_SF2_ERROR_BLOCK_COUNT;
            break;
        }

        if(request->base.header.service_code != FELICA_SERVICE_RW_ACCESS) {
            response->SF1 = 0x01;
            response->SF2 = FELICA_SF2_ERROR_SERVICE_CODE;
            break;
        }

        if(!felica_validate_write_block_list(instance, request, data, response)) break;

        if(felica_wcnt_check_warning_boundary(instance->data)) {
            response->SF1 = 0xFF;
            response->SF2 = FELICA_SF2_WARNING_REWRITE_LIMIT;
        } else {
            response->SF1 = FELICA_SF1_SUCCESS;
            response->SF2 = FELICA_SF2_SUCCESS;
        }
        valid = true;
    } while(false);
    return valid;
}

static void felica_handler_write_block(
    FelicaListener* instance,
    const uint8_t block_number,
    const FelicaBlockData* data_block) {
    uint8_t num = felica_listener_get_block_index(block_number);

    memcpy(
        &instance->data->data.dump[num * (FELICA_DATA_BLOCK_SIZE + 2) + 2],
        data_block->data,
        FELICA_DATA_BLOCK_SIZE);
}

static void felica_handler_write_rc_block(
    FelicaListener* instance,
    const uint8_t block_number,
    const FelicaBlockData* data_block) {
    felica_handler_write_block(instance, block_number, data_block);

    felica_calculate_session_key(
        &instance->auth.des_context,
        instance->data->data.fs.ck.data,
        instance->data->data.fs.rc.data,
        instance->auth.session_key.data);
    instance->rc_written = true;
}

static void felica_handler_write_reg_block(
    FelicaListener* instance,
    const uint8_t block_number,
    const FelicaBlockData* data_block) {
    UNUSED(block_number);

    typedef struct {
        uint32_t A;
        uint32_t B;
        uint64_t C;
    } FELICA_REG_BLOCK;

    FELICA_REG_BLOCK* Reg = (FELICA_REG_BLOCK*)instance->data->data.fs.reg.data;
    FELICA_REG_BLOCK* RegNew = (FELICA_REG_BLOCK*)data_block->data;

    if(Reg->A >= RegNew->A) {
        Reg->A = RegNew->A;
    }

    if(Reg->B >= RegNew->B) {
        Reg->B = RegNew->B;
    }

    if((Reg->A >= RegNew->A) && (Reg->B >= RegNew->B)) {
        Reg->C = RegNew->C;
    }
}

static void felica_handler_write_mc_block(
    FelicaListener* instance,
    const uint8_t block_number,
    const FelicaBlockData* data_block) {
    UNUSED(block_number);

    bool mc_bits_permission = felica_get_mc_bit(instance, FELICA_MC_SP_REG_ALL_RW_BYTES_0_1, 15);
    const FelicaData* data = instance->data;
    bool mc_system_block_permission = FELICA_SYSTEM_BLOCK_RW_ACCESS(data);
    for(uint8_t i = 0; i < FELICA_DATA_BLOCK_SIZE; i++) {
        if((i <= 1) && mc_bits_permission) {
            instance->mc_shadow.data[i] &= data_block->data[i];
        } else if(
            (i >= FELICA_MC_ALL_BYTE && i <= FELICA_MC_CKCKV_W_MAC_A) &&
            (mc_system_block_permission)) {
            instance->mc_shadow.data[i] = data_block->data[i];
        } else if(
            (i >= FELICA_MC_SP_REG_R_RESTR_BYTES_6_7 && i <= FELICA_MC_STATE_W_MAC_A) &&
            (mc_bits_permission)) {
            instance->mc_shadow.data[i] |= data_block->data[i];
        } else if(i >= FELICA_MC_RESERVED_13) {
            instance->mc_shadow.data[i] = 0;
        }
    }
}

static void felica_handler_write_state_block(
    FelicaListener* instance,
    const uint8_t block_number,
    const FelicaBlockData* data_block) {
    felica_handler_write_block(instance, block_number, data_block);
    // The STATE block records FeliCa Lite-S external authentication. It is not a card
    // mode: a Lite-S card keeps answering Polling (and the chip keeps answering it by
    // itself) after authenticating, so the mode stays as it is.
    bool state = instance->data->data.fs.state.data[0] == 0x01;
    instance->auth.context.auth_status.external = state;
    instance->auth.context.auth_status.internal = state;
}

static void felica_handler_write_id_block(
    FelicaListener* instance,
    const uint8_t block_number,
    const FelicaBlockData* data_block) {
    UNUSED(block_number);
    memcpy(&instance->data->data.fs.id.data[8], &data_block->data[8], 8);
}

FelicaCommandWriteBlockHandler
    felica_listener_get_write_block_handler(const uint8_t block_number) {
    FelicaCommandWriteBlockHandler handler = felica_handler_write_block;
    switch(block_number) {
    case FELICA_BLOCK_INDEX_RC:
        handler = felica_handler_write_rc_block;
        break;
    case FELICA_BLOCK_INDEX_REG:
        handler = felica_handler_write_reg_block;
        break;
    case FELICA_BLOCK_INDEX_MC:
        handler = felica_handler_write_mc_block;
        break;
    case FELICA_BLOCK_INDEX_STATE:
        handler = felica_handler_write_state_block;
        break;
    case FELICA_BLOCK_INDEX_ID:
        handler = felica_handler_write_id_block;
        break;
    default:
        handler = felica_handler_write_block;
        break;
    }
    return handler;
}

static FelicaError felica_listener_process_error(NfcError error) {
    switch(error) {
    case NfcErrorNone:
        return FelicaErrorNone;
    case NfcErrorTimeout:
        return FelicaErrorTimeout;
    default:
        return FelicaErrorNotPresent;
    }
}

FelicaError
    felica_listener_frame_exchange(const FelicaListener* instance, const BitBuffer* tx_buffer) {
    furi_assert(instance);
    furi_assert(tx_buffer);

    const size_t tx_bytes = bit_buffer_get_size_bytes(tx_buffer);
    furi_assert(tx_bytes <= bit_buffer_get_capacity_bytes(instance->tx_buffer) - FELICA_CRC_SIZE);

    felica_crc_append(instance->tx_buffer);

    // Log the frame as it goes on the wire, CRC included, so the trace can be
    // compared byte for byte against a reader-side capture. This only formats the
    // line and hands it to the writer thread, so it stays off the response deadline.
    felica_log_frame(
        FelicaLogDirectionTx,
        bit_buffer_get_data(instance->tx_buffer),
        bit_buffer_get_size_bytes(instance->tx_buffer));

    FelicaError ret = FelicaErrorNone;

    do {
        NfcError error = nfc_listener_tx(instance->nfc, instance->tx_buffer);
        if(error != NfcErrorNone) {
            ret = felica_listener_process_error(error);
            felica_log_error("Tx failed: NfcError %d", error);
            break;
        }
    } while(false);

    return ret;
}
