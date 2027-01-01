#include "iso15693_3_listener_i.h"

#include <furi.h>

#include <nfc/nfc.h>
#include <nfc/protocols/nfc_listener_base.h>
#include <nfc/helpers/iso13239_crc.h>

#include <furi_hal_nfc_iso15693_i.h>

#define TAG "Iso15693_3Listener"

/* Many readers read the whole tag with one READ_MULTIPLE_BLOCKS request right after
 * finding it. Encoding that response takes too long, so it is prepared in advance. */
static void iso15693_3_listener_prepare_read_all(Iso15693_3Listener* instance) {
    const Iso15693_3Data* data = instance->data;
    const size_t block_count = data->system_info.block_count;
    const size_t response_size =
        1 + block_count * data->system_info.block_size + ISO13239_CRC_SIZE;
    if(block_count == 0 || response_size > ISO15693_3_LISTENER_BUFFER_SIZE) return;

    BitBuffer* request = bit_buffer_alloc(16);
    bit_buffer_append_byte(
        request, ISO15693_3_REQ_FLAG_DATA_RATE_HI | ISO15693_3_REQ_FLAG_T4_ADDRESSED);
    bit_buffer_append_byte(request, ISO15693_3_CMD_READ_MULTI_BLOCKS);
    iso15693_3_append_uid(data, request);
    bit_buffer_append_byte(request, 0); // First block
    bit_buffer_append_byte(request, block_count - 1); // Block count - 1
    iso13239_crc_append(Iso13239CrcTypeDefault, request);

    BitBuffer* response = bit_buffer_alloc(response_size);
    bit_buffer_append_byte(response, ISO15693_3_RESP_FLAG_NONE);
    for(size_t i = 0; i < block_count; i++) {
        iso15693_3_append_block(data, i, response);
    }
    iso13239_crc_append(Iso13239CrcTypeDefault, response);

    furi_hal_nfc_iso15693_listener_prepare(
        bit_buffer_get_data(request),
        bit_buffer_get_size_bytes(request),
        bit_buffer_get_data(response),
        bit_buffer_get_size_bytes(response));

    bit_buffer_free(response);
    bit_buffer_free(request);
}

/* INVENTORY without a mask, high data rate, one subcarrier */
static void iso15693_3_listener_prepare_inventory(Iso15693_3Listener* instance, uint8_t slots) {
    BitBuffer* request = bit_buffer_alloc(8);
    bit_buffer_append_byte(
        request, ISO15693_3_REQ_FLAG_DATA_RATE_HI | ISO15693_3_REQ_FLAG_INVENTORY_T5 | slots);
    bit_buffer_append_byte(request, ISO15693_3_CMD_INVENTORY);
    bit_buffer_append_byte(request, 0); // Mask length
    iso13239_crc_append(Iso13239CrcTypeDefault, request);

    BitBuffer* response = bit_buffer_alloc(16);
    bit_buffer_append_byte(response, ISO15693_3_RESP_FLAG_NONE);
    bit_buffer_append_byte(response, instance->data->system_info.dsfid);
    iso15693_3_append_uid(instance->data, response);
    iso13239_crc_append(Iso13239CrcTypeDefault, response);

    furi_hal_nfc_iso15693_listener_prepare(
        bit_buffer_get_data(request),
        bit_buffer_get_size_bytes(request),
        bit_buffer_get_data(response),
        bit_buffer_get_size_bytes(response));

    bit_buffer_free(response);
    bit_buffer_free(request);
}

static void iso15693_3_listener_prepare_common(Iso15693_3Listener* instance) {
    iso15693_3_listener_prepare_inventory(instance, ISO15693_3_REQ_FLAG_T5_N_SLOTS_16);
    iso15693_3_listener_prepare_inventory(instance, ISO15693_3_REQ_FLAG_T5_N_SLOTS_1);
    iso15693_3_listener_prepare_read_all(instance);
}

/* Called after each request handled by the protocol layer */
static void iso15693_3_listener_update_prepared(
    Iso15693_3Listener* instance,
    const BitBuffer* rx_buffer,
    Iso15693_3Error error) {
    // Protocol extensions (e.g. SLIX) have their own rules for answering
    if(instance->extension_table != NULL) return;

    furi_hal_nfc_iso15693_listener_mute_inventory(instance->state == Iso15693_3ListenerStateQuiet);

    const size_t size = bit_buffer_get_size_bytes(rx_buffer);
    if(size < 2) return;
    const uint8_t* data = bit_buffer_get_data(rx_buffer);

    switch(data[1]) {
    case ISO15693_3_CMD_INVENTORY:
    case ISO15693_3_CMD_STAY_QUIET:
    case ISO15693_3_CMD_SELECT:
    case ISO15693_3_CMD_RESET_TO_READY:
        break;
    case ISO15693_3_CMD_READ_BLOCK:
    case ISO15693_3_CMD_READ_MULTI_BLOCKS:
    case ISO15693_3_CMD_GET_SYS_INFO:
    case ISO15693_3_CMD_GET_BLOCKS_SECURITY:
        // Readers repeat such requests. Only addressed ones are kept, the response to the others
        // depends on the tag state. The CRC has been trimmed from the buffer, but is still
        // there in memory.
        if(error == Iso15693_3ErrorNone && instance->session_state.addressed &&
           bit_buffer_get_size_bytes(instance->tx_buffer) > 0) {
            furi_hal_nfc_iso15693_listener_prepare(
                data,
                size + ISO13239_CRC_SIZE,
                bit_buffer_get_data(instance->tx_buffer),
                bit_buffer_get_size_bytes(instance->tx_buffer));
        }
        break;
    default:
        // Anything else may have changed the tag contents
        furi_hal_nfc_iso15693_listener_prepare_reset();
        iso15693_3_listener_prepare_common(instance);
        break;
    }
}

Iso15693_3Listener* iso15693_3_listener_alloc(Nfc* nfc, Iso15693_3Data* data) {
    furi_assert(nfc);

    Iso15693_3Listener* instance = malloc(sizeof(Iso15693_3Listener));
    instance->nfc = nfc;
    instance->data = data;

    instance->tx_buffer = bit_buffer_alloc(ISO15693_3_LISTENER_BUFFER_SIZE);

    instance->iso15693_3_event.data = &instance->iso15693_3_event_data;
    instance->generic_event.protocol = NfcProtocolIso15693_3;
    instance->generic_event.instance = instance;
    instance->generic_event.event_data = &instance->iso15693_3_event;

    nfc_set_fdt_listen_fc(instance->nfc, ISO15693_3_FDT_LISTEN_FC);
    nfc_config(instance->nfc, NfcModeListener, NfcTechIso15693);
    iso15693_3_listener_prepare_common(instance);

    return instance;
}

void iso15693_3_listener_free(Iso15693_3Listener* instance) {
    furi_assert(instance);

    bit_buffer_free(instance->tx_buffer);

    free(instance);
}

void iso15693_3_listener_set_callback(
    Iso15693_3Listener* instance,
    NfcGenericCallback callback,
    void* context) {
    furi_assert(instance);

    instance->callback = callback;
    instance->context = context;
}

const Iso15693_3Data* iso15693_3_listener_get_data(Iso15693_3Listener* instance) {
    furi_assert(instance);
    furi_assert(instance->data);

    return instance->data;
}

NfcCommand iso15693_3_listener_run(NfcGenericEvent event, void* context) {
    furi_assert(context);
    furi_assert(event.protocol == NfcProtocolInvalid);
    furi_assert(event.event_data);

    Iso15693_3Listener* instance = context;
    NfcEvent* nfc_event = event.event_data;
    NfcCommand command = NfcCommandContinue;

    if(nfc_event->type == NfcEventTypeRxEnd) {
        BitBuffer* rx_buffer = nfc_event->data.buffer;

        bit_buffer_reset(instance->tx_buffer);
        if(iso13239_crc_check(Iso13239CrcTypeDefault, rx_buffer)) {
            iso13239_crc_trim(rx_buffer);

            const Iso15693_3Error error = iso15693_3_listener_process_request(instance, rx_buffer);

            if(error == Iso15693_3ErrorNotSupported) {
                if(instance->callback) {
                    instance->iso15693_3_event.type = Iso15693_3ListenerEventTypeCustomCommand;
                    instance->iso15693_3_event.data->buffer = rx_buffer;
                    command = instance->callback(instance->generic_event, instance->context);
                }

            } else if(error == Iso15693_3ErrorUidMismatch) {
                iso15693_3_listener_process_uid_mismatch(instance, rx_buffer);
            }

            iso15693_3_listener_update_prepared(instance, rx_buffer, error);

        } else if(bit_buffer_get_size(rx_buffer) == 0) {
            // Special case: Single EOF
            const Iso15693_3Error error = iso15693_3_listener_process_single_eof(instance);
            if(error == Iso15693_3ErrorUnexpectedResponse) {
                if(instance->callback) {
                    instance->iso15693_3_event.type = Iso15693_3ListenerEventTypeSingleEof;
                    command = instance->callback(instance->generic_event, instance->context);
                }
            }
        } else {
            FURI_LOG_D(
                TAG, "Wrong CRC, buffer size: %zu", bit_buffer_get_size(nfc_event->data.buffer));
        }
    }

    return command;
}

const NfcListenerBase nfc_listener_iso15693_3 = {
    .alloc = (NfcListenerAlloc)iso15693_3_listener_alloc,
    .free = (NfcListenerFree)iso15693_3_listener_free,
    .set_callback = (NfcListenerSetCallback)iso15693_3_listener_set_callback,
    .get_data = (NfcListenerGetData)iso15693_3_listener_get_data,
    .run = (NfcListenerRun)iso15693_3_listener_run,
};
