/**
 * @file digital_sequence_i.h
 * @brief DigitalSequence private API.
 *
 * This file is an implementation detail. It must not be included in
 * any public API-related headers.
 */
#pragma once

#include "digital_sequence.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Make the next digital_sequence_transmit() call start at a given moment.
 *
 * The transmission starts delay DWT cycles after the DWT cycle counter had the value mark,
 * or at once if that moment has already passed. Only as much data is buffered in advance
 * as needed to start, so that the start is not delayed by encoding.
 *
 * Applies to one transmission only.
 *
 * @param[in,out] sequence pointer to the instance to be scheduled.
 * @param[in] mark DWT cycle counter value to count from.
 * @param[in] delay delay in DWT cycles.
 */
void digital_sequence_schedule(DigitalSequence* sequence, uint32_t mark, uint32_t delay);

#ifdef __cplusplus
}
#endif
