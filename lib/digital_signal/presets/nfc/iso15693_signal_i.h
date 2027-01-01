/**
 * @file iso15693_signal_i.h
 * @brief Iso15693Signal private API.
 *
 * This file is an implementation detail. It must not be included in
 * any public API-related headers.
 */
#pragma once

#include "iso15693_signal.h"

#include <digital_signal/digital_sequence.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Encode a frame into a DigitalSequence of its own.
 *
 * The sequence can be transmitted any number of times without encoding the frame again.
 * It uses the signal banks of the given instance, which must outlive it.
 *
 * @param[in] instance pointer to the Iso15693Signal instance providing the signal banks.
 * @param[in] pin GPIO pin to transmit on.
 * @param[in] data_rate data rate to encode the frame with.
 * @param[in] tx_data pointer to the frame, including the CRC.
 * @param[in] tx_data_size frame size in bytes.
 * @returns pointer to a new DigitalSequence, to be freed with digital_sequence_free().
 */
DigitalSequence* iso15693_signal_prepare(
    Iso15693Signal* instance,
    const GpioPin* pin,
    Iso15693SignalDataRate data_rate,
    const uint8_t* tx_data,
    size_t tx_data_size);

#ifdef __cplusplus
}
#endif
