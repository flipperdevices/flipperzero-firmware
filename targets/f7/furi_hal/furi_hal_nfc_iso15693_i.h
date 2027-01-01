/**
 * @file furi_hal_nfc_iso15693_i.h
 * @brief Prepared ISO15693 listener responses.
 *
 * Encoding a long response (e.g. READ_MULTIPLE_BLOCKS for a whole tag) takes longer than the
 * 320.9 us the standard allows between a request and its response. The protocol layer can
 * therefore register responses to known requests in advance; the HAL then sends them straight
 * from the receive path at the right moment, without involving the protocol layer.
 *
 * This file is an implementation detail and must not be included in public API headers.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register a response to be sent whenever exactly this request is received.
 *
 * Both frames must include their CRC. Does nothing if the listener is not running,
 * the request is too long or already registered. Call from the NFC worker thread only.
 */
void furi_hal_nfc_iso15693_listener_prepare(
    const uint8_t* request,
    size_t request_size,
    const uint8_t* response,
    size_t response_size);

/** @brief Check whether a response to this request is registered. */
bool furi_hal_nfc_iso15693_listener_is_prepared(const uint8_t* request, size_t request_size);

/**
 * @brief Ignore prepared INVENTORY requests, e.g. while the tag is in the Quiet state.
 *
 * Other prepared requests are still answered.
 */
void furi_hal_nfc_iso15693_listener_mute_inventory(bool mute);

/** @brief Forget all prepared responses. Needed whenever the tag contents change. */
void furi_hal_nfc_iso15693_listener_prepare_reset(void);

#ifdef __cplusplus
}
#endif
