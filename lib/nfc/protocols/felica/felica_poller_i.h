#pragma once

#include "felica_poller.h"
#include <toolbox/bit_buffer.h>

#ifdef __cplusplus
extern "C" {
#endif

// A full frame (LEN is one byte, so 255 bytes) and its CRC
#define FELICA_POLLER_MAX_BUFFER_SIZE (255U + 2U)

#define FELICA_POLLER_POLLING_FWT (200000U)

// FeliCa spec section 4.4.3: 1 ≤ n ≤ 32
#define FELICA_REQUEST_SERVICE_MAX_NODES (32U)

#define FELICA_POLLER_CMD_POLLING_REQ_CODE  (0x00U)
#define FELICA_POLLER_CMD_POLLING_RESP_CODE (0x01U)

/** @brief Command classes, in the order of their maximum response time parameters in PMm. */
typedef enum {
    FelicaPollerCommandClassVariable, /**< e.g. Request Service, Search Service Code */
    FelicaPollerCommandClassFixed, /**< e.g. Request Response */
    FelicaPollerCommandClassMutualAuth,
    FelicaPollerCommandClassRead,
    FelicaPollerCommandClassWrite,
    FelicaPollerCommandClassOther,
} FelicaPollerCommandClass;

typedef enum {
    FelicaPollerStateIdle,
    FelicaPollerStateActivated,
    FelicaPollerStateListSystem,
    FelicaPollerStateSelectSystemIndex,
    FelicaPollerStateAuthenticateInternal,
    FelicaPollerStateAuthenticateExternal,
    FelicaPollerStateTraverseStandardSystem,
    FelicaPollerStateReadStandardBlocks,
    FelicaPollerStateReadLiteBlocks,
    FelicaPollerStateReadSuccess,
    FelicaPollerStateReadFailed,

    FelicaPollerStateNum
} FelicaPollerState;

struct FelicaPoller {
    Nfc* nfc;
    FelicaPollerState state;
    FelicaAuthentication auth;

    FelicaData* data;
    BitBuffer* tx_buffer;
    BitBuffer* rx_buffer;

    NfcGenericEvent general_event;
    FelicaPollerEvent felica_event;
    FelicaPollerEventData felica_event_data;
    NfcGenericCallback callback;
    uint8_t block_index;
    uint8_t systems_read;
    uint8_t systems_total;
    // IDm/PMm obtained from the initial (wildcard) activation Polling - this is the
    // card's own identity, distinct from whatever System is currently selected via
    // instance->data->idm while traversing. Restored into instance->data on success/
    // failure so the saved/displayed IDm always reflects the card, not the last
    // System visited.
    FelicaIDm card_idm;
    FelicaPMm card_pmm;
    void* context;
};

typedef struct {
    uint16_t system_code;
    uint8_t request_code;
    uint8_t time_slot;
} FelicaPollerPollingCommand;

typedef struct {
    FelicaIDm idm;
    FelicaPMm pmm;
    /** Whether the card appended Request Data; it does not for Request Code 00 or
     * for a Request Code it does not know. */
    bool has_request_data;
    uint8_t request_data[2];
} FelicaPollerPollingResponse;

typedef union {
    FelicaData* data;
} FelicaPollerContextData;

const FelicaData* felica_poller_get_data(FelicaPoller* instance);

/**
 * @brief Performs felica polling operation as part of the activation process
 * 
 * @param[in, out] instance pointer to the instance to be used in the transaction.
 * @param[in] cmd Pointer to polling command structure
 * @param[out] resp Pointer to the response structure
 * @return FelicaErrorNone on success, an error code on failure
*/
FelicaError felica_poller_polling(
    FelicaPoller* instance,
    const FelicaPollerPollingCommand* cmd,
    FelicaPollerPollingResponse* resp);

/**
 * @brief Performs felica write operation with data provided as parameters
 * 
 * @param[in, out] instance pointer to the instance to be used in the transaction.
 * @param[in] block_count Amount of blocks involved in writing procedure
 * @param[in] block_numbers Array with block indexes according to felica docs
 * @param[in] data Data of blocks provided in block_numbers
 * @param[out] response_ptr Pointer to the response structure
 * @return FelicaErrorNone on success, an error code on failure.
*/
FelicaError felica_poller_write_blocks(
    const FelicaPoller* instance,
    const uint8_t block_count,
    const uint8_t* const block_numbers,
    const uint8_t* data,
    FelicaPollerWriteCommandResponse** const response_ptr);

/**
 * @brief Perform frame exchange procedure.
 *
 * Prepares data for sending by adding crc, after that performs
 * low level calls to send package data to the card
 *
 * @param[in, out] instance pointer to the instance to be used in the transaction.
 * @param[in] tx_buffer pointer to the buffer with data to be transmitted
 * @param[out] rx_buffer pointer to the buffer with received data from card
 * @param[in] fwt timeout window
 * @return FelicaErrorNone on success, an error code on failure.
 */
FelicaError felica_poller_frame_exchange(
    const FelicaPoller* instance,
    const BitBuffer* tx_buffer,
    BitBuffer* rx_buffer,
    uint32_t fwt);

/**
 * @brief Get the timeout for a command, from the maximum response time the card declares in PMm.
 *
 * @param[in] instance pointer to the instance to be used in the transaction.
 * @param[in] command_class class of the command.
 * @param[in] units number of units the command operates on (e.g. nodes or blocks).
 * @return timeout window in carrier cycles, never shorter than FELICA_POLLER_POLLING_FWT.
 */
uint32_t felica_poller_get_fwt(
    const FelicaPoller* instance,
    FelicaPollerCommandClass command_class,
    uint8_t units);

FelicaError felica_poller_list_service_by_cursor(
    FelicaPoller* instance,
    uint16_t cursor,
    FelicaListServiceCommandResponse** response_ptr);

FelicaError felica_poller_list_system_code(
    FelicaPoller* instance,
    FelicaListSystemCodeCommandResponse** response_ptr);

FelicaError felica_poller_request_service(
    FelicaPoller* instance,
    const uint16_t* codes,
    uint8_t code_count,
    uint16_t* key_versions_out);

/**
 * @brief Request Service v2 (32): key versions of up to 32 nodes of an AES System.
 *
 * @param[out] encryption_id     Encryption Identifier of the response.
 * @param[out] aes_versions_out  AES key version per node.
 * @param[out] des_versions_out  DES key version per node; FFFF for every node when the
 *                               card returns a single list.
 * @return FelicaErrorNone if the card answered with Status Flag 1 = 00,
 *         FelicaErrorFeatureUnsupported if it answered with an error status, another
 *         error (usually a timeout) if it does not know the command.
 */
FelicaError felica_poller_request_service_v2(
    FelicaPoller* instance,
    const uint16_t* codes,
    uint8_t code_count,
    uint8_t* encryption_id,
    uint16_t* aes_versions_out,
    uint16_t* des_versions_out);

/**
 * @brief Sends a command of the form "code IDm 00 00" (Request Specification Version 3C,
 * Get System Status 38) and records the body of the answer behind the status flags.
 *
 * The record is left Absent when the card does not answer or reports an error, which
 * is how a card that does not know the command behaves.
 */
FelicaError felica_poller_read_card_record(
    FelicaPoller* instance,
    uint8_t command,
    FelicaCardRecord* record);

#ifdef __cplusplus
}
#endif
