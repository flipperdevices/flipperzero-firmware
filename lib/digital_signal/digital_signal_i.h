/**
 * @file digital_signal_i.h
 * @brief DigitalSignal private definitions.
 *
 * This file is an implementation detail. It must not be included in
 * any public API-related headers.
 */
#include <stdint.h>
#include <stdbool.h>

/* Periods are given in 10 ps units. The timer tick of 15.625 ns is not a whole number of those,
 * so timer ticks and remainders are kept in 5 ps units internally. */
#define DIGITAL_SIGNAL_TICK_SCALE 2 /**< 5 ps units per 10 ps input unit */
#define DIGITAL_SIGNAL_T_TIM      3125 /**< 15.625 ns in 5 ps units */
#define DIGITAL_SIGNAL_T_TIM_DIV2 (DIGITAL_SIGNAL_T_TIM / 2) /**< 15.625 ns / 2 in 5 ps units */

/**
 * @brief DigitalSignal structure type.
 */
struct DigitalSignal {
    bool start_level; /**< The level to begin the signal with. */
    uint32_t size; /**< Current period count contained in the instance. */
    uint32_t max_size; /**< Maximum period count this instance can hold. */
    int32_t remainder; /**< Rounding remainder carried to the next period, in 5 ps units. */
    uint32_t data[]; /**< The array of time periods. */
};
