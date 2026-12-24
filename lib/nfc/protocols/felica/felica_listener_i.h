#pragma once

#include "felica_listener.h"

#include <nfc/nfc_i.h>
#include <nfc/protocols/nfc_generic_event.h>

#define FELICA_LISTENER_READ_BLOCK_COUNT_MAX  (4U)
#define FELICA_LISTENER_READ_BLOCK_COUNT_MIN  (1U)
#define FELICA_LISTENER_WRITE_BLOCK_COUNT_MAX (2U)
#define FELICA_LISTENER_WRITE_BLOCK_COUNT_MIN (1U)

/* Card modes. FeliCa Card User's Manual (unofficial) §5; JIS X 6319-4:2026 §10.2, Fig. 44.
 * Mode 0: power-up state. Authentication1 -> Mode 1. Authentication2 -> Mode 2.
 * Mode 3 is only entered by the issuing commands, which this listener does not implement.
 * Request Response reports the value as-is. The FeliCa Lite(-S) workflow stays in Mode 0.
 * The command x mode table is next to the dispatcher in felica_listener.c. */
#define FELICA_LISTENER_MODE_0 (0U)
#define FELICA_LISTENER_MODE_1 (1U)
#define FELICA_LISTENER_MODE_2 (2U)
#define FELICA_LISTENER_MODE_3 (3U)

/* Scheme of the mutual-authentication session the last accepted Authentication1 (DES) or
 * Authentication1 v2 (AES) opened. Mode 1 and Mode 2 belong to that scheme: the commands
 * of the other one are not answered until a new Authentication1 of either kind. */
#define FELICA_LISTENER_AUTH_SCHEME_NONE (0U)
#define FELICA_LISTENER_AUTH_SCHEME_DES  (1U)
#define FELICA_LISTENER_AUTH_SCHEME_AES  (2U)

#define FELICA_LISTENER_AES_C3C_SIZE (4U)

/* The System number sits in the upper nibble of IDm byte 0 (unofficial manual §3.4.1), so
 * a card addresses at most 16 Systems through its IDm. */
#define FELICA_LISTENER_SYSTEM_COUNT_MAX (16U)

#define FELICA_MC_SP_REG_ALL_RW_BYTES_0_1    (0U)
#define FELICA_MC_ALL_BYTE                   (2U)
#define FELICA_MC_SYS_OP                     (3U)
#define FELICA_MC_RF_PRM                     (4U)
#define FELICA_MC_CKCKV_W_MAC_A              (5U)
#define FELICA_MC_SP_REG_R_RESTR_BYTES_6_7   (6U)
#define FELICA_MC_SP_REG_W_RESTR_BYTES_8_9   (8U)
#define FELICA_MC_SP_REG_W_MAC_A_BYTES_10_11 (10U)
#define FELICA_MC_STATE_W_MAC_A              (12U)
#define FELICA_MC_RESERVED_13                (13U)
#define FELICA_MC_RESERVED_14                (14U)
#define FELICA_MC_RESERVED_15                (15U)

typedef enum {
    Felica_ListenerStateIdle,
    Felica_ListenerStateActivated,
} FelicaListenerState;

typedef struct FURI_PACKED {
    uint8_t code;
    uint16_t system_code;
    uint8_t request_code;
    uint8_t time_slot;
} FelicaListenerPollingHeader;

/** Generic Felica request same for both read and write operations. */
typedef struct {
    uint8_t length;
    union {
        FelicaCommandHeader header;
        FelicaListenerPollingHeader polling;
    };
} FelicaListenerGenericRequest;

/** Generic request but with list of requested elements. */
typedef struct {
    FelicaListenerGenericRequest base;
    FelicaBlockListElement list[];
} FelicaListenerRequest;

typedef FelicaListenerRequest FelicaListenerReadRequest;
typedef FelicaListenerRequest FelicaListenerWriteRequest;

/** Struct for write request data.
 *
 * All data are placed right after @ref FelicaListenerRequest data.
 */
typedef struct {
    FelicaBlockData blocks[FELICA_LISTENER_WRITE_BLOCK_COUNT_MAX];
} FelicaListenerWriteBlockData;

/** Write command handler signature.
 *
 * Depending on requested block write behaviour can be different, therefore
 * different handlers are used.
 */
typedef void (*FelicaCommandWriteBlockHandler)(
    FelicaListener* instance,
    const uint8_t block_number,
    const FelicaBlockData* data_block);

/** Read command handler signature.
 *
 * Depending on requested block read behaviour can be different, therefore
 * different handlers are used.
 */
typedef void (*FelicaCommanReadBlockHandler)(
    FelicaListener* instance,
    const uint8_t block_number,
    const uint8_t resp_data_index,
    FelicaListenerReadCommandResponse* response);

struct FelicaListener {
    Nfc* nfc;
    FelicaData* data;
    FelicaListenerState state;
    FelicaAuthentication auth;
    FelicaBlockData mc_shadow;

    uint8_t request_size_buf;
    uint8_t block_list_size;
    uint8_t requested_blocks[FELICA_LISTENER_READ_BLOCK_COUNT_MAX];
    uint8_t mac_calc_start;
    bool rc_written;
    // Card mode, FELICA_LISTENER_MODE_*. Change it only through felica_listener_set_mode().
    uint8_t mode;
    // Whether the chip currently answers Polling by itself (ST25R3916 automatic
    // SENSF_RES). Mirrors the last value programmed, so the register is only written
    // when it actually changes. See felica_listener_chip_answers_polling().
    bool sensf_res_enabled;
    // Index of the currently selected System (via Polling with a specific System
    // Code, or a command addressed to that System's IDm). Real multi-system cards
    // derive a distinct IDm per System by encoding this index into the upper nibble
    // of the base IDm's first byte - mirrors the convention used on the poller side
    // when switching Systems. See felica_listener_get_system_idm().
    uint8_t current_system_idx;

    // FeliCa Standard DES mutual authentication state
    uint8_t r1[8];
    uint8_t r2[8];
    // R2 for the next Authentication 1, drawn from the hardware RNG outside the
    // command/response window. See felica_listener_refill_r2().
    uint8_t r2_next[8];
    uint8_t des_user_key[8];
    uint8_t des_group_key[8];
    // Highest secure-command counter accepted so far; the next request must be
    // strictly greater than it.
    uint16_t des_comm_counter;
    uint16_t auth_area_codes[16];
    uint8_t auth_area_count;
    // DES: the Authentication1 Service Code List. AES: the Authentication1 v2 Node Code
    // List. Either way the list the Block List Elements of secure Read/Write index into.
    uint16_t auth_service_codes[16];
    uint8_t auth_service_count;
    uint8_t auth_system_idx;
    // FELICA_LISTENER_AUTH_SCHEME_* of the current session.
    uint8_t auth_scheme;

    // FeliCa Standard AES mutual authentication state (felica_listener_secure_aes.c)
    uint8_t aes_r1[FELICA_AES_KEY_SIZE];
    uint8_t aes_r2[FELICA_AES_KEY_SIZE];
    uint8_t aes_c3c[FELICA_LISTENER_AES_C3C_SIZE];
    // R2 and challenge 3C for the next Authentication1 v2, drawn off the RF path
    // together with r2_next.
    uint8_t aes_r2_next[FELICA_AES_KEY_SIZE];
    uint8_t aes_c3c_next[FELICA_LISTENER_AES_C3C_SIZE];
    // Challenge 2B the reader has to present in Authentication2 v2.
    uint8_t aes_challenge_2b[FELICA_AES_KEY_SIZE];
    // Session keys derived from R2.
    uint8_t aes_enc_key[FELICA_AES_KEY_SIZE];
    uint8_t aes_mac_key[FELICA_AES_KEY_SIZE];
    // Last transaction number the card sent; the next command's must be above it.
    uint16_t aes_last_tn;

    BitBuffer* tx_buffer;
    BitBuffer* rx_buffer;

    NfcGenericEvent generic_event;
    NfcGenericCallback callback;
    void* context;
};

/** Power-loss state after field off: System 0, Mode 0, no authentication session
 * (FeliCa Standard), and the FeliCa Lite(-S) authentication state, session key and
 * MC/WCNT post-processing. Never touches the RNG.
 *
 * @param      instance  pointer to the listener instance to be used.
 */
void felica_listener_reset(FelicaListener* instance);

/** Set the card mode and update automatic Polling response behavior. */
void felica_listener_set_mode(FelicaListener* instance, uint8_t mode);

/** Whether the chip's automatic SENSF_RES should be on in the current state: only for
 * FeliCa Lite(-S) in Mode 0. A FeliCa Standard dump answers every Polling in software,
 * because the answer depends on the card (Systems, Request Data) and on the mode. */
bool felica_listener_chip_answers_polling(const FelicaListener* instance);

/** Programs the chip's automatic SENSF_RES to felica_listener_chip_answers_polling(),
 * writing the register only when the state differs. Mode changes made through
 * felica_listener_reset_mode() rely on this being called later, off the response path. */
void felica_listener_sync_sensf_res(FelicaListener* instance);

/** Discards the FeliCa Standard mutual-authentication session (R1/R2, keys,
 * Authentication1 lists, command counter). Leaves the mode and r2_next alone, so it is
 * safe on the RF path and never touches the RNG.
 *
 * @param      instance  pointer to the listener instance to be used.
 */
void felica_listener_clear_auth_session(FelicaListener* instance);

/** Mode 0 with the authentication session discarded: what Reset Mode, a System switch
 * and field off share (unofficial manual §4.1.6, §5 (10)).
 *
 * @param      instance  pointer to the listener instance to be used.
 */
void felica_listener_reset_mode(FelicaListener* instance);

/** Makes `system_idx` the current System. Switching to another System resets the card
 * to Mode 0 and ends the authentication session (unofficial manual §4.1.6); selecting
 * the current System changes nothing.
 *
 * @param      instance    pointer to the listener instance to be used.
 * @param      system_idx  index into instance->data->systems.
 *
 * @return     true if the current System changed.
 */
bool felica_listener_select_system(FelicaListener* instance, uint8_t system_idx);

/** Finds the System a command's IDm addresses.
 *
 * FeliCa Standard: the first System, from System 0 upward, whose IDm
 * (felica_listener_get_system_idm()) equals `idm`. Other workflows: only the current
 * System's IDm is recognised, as before.
 *
 * @param      instance    pointer to the listener instance to be used.
 * @param      idm         IDm from the request.
 * @param[out] system_idx  receives the matching System index.
 *
 * @return     false if no System of the card has that IDm (the command is ignored).
 */
bool felica_listener_find_system_by_idm(
    const FelicaListener* instance,
    const FelicaIDm* idm,
    uint8_t* system_idx);

/** Draws the nonces used by the next Authentication 1 (R2) and Authentication 1 v2 (R2
 * and challenge 3C) from the hardware RNG.
 *
 * Must never be called while a command is being answered: the RNG sits behind a
 * hardware semaphore shared with the radio core, so acquiring it can block for an
 * unbounded time and overrun the reader's response timeout.
 *
 * @param      instance  pointer to the listener instance to be used.
 */
void felica_listener_refill_r2(FelicaListener* instance);

/** Performs WCNT increasing in case of write operation.
 *
 * @param      data  pointer to Felica card data.
 */
void felica_wcnt_increment(FelicaData* data);

/** Compares IDm of card loaded for emulation with IDm from request.
 *
 * @param      instance     pointer to the listener instance to be used.
 * @param      request_idm  pointer to IDm block from request structure.
 *
 * @return     True if IDms' are equal, otherwise false.
 */
bool felica_listener_check_idm(const FelicaListener* instance, const FelicaIDm* request_idm);

/** Computes the IDm of System `system_idx`: the card's base IDm for System 0, otherwise
 * the base IDm with the System index in the upper nibble of the first byte (unofficial
 * manual §3.4.1).
 *
 * @param      instance    pointer to the listener instance to be used.
 * @param      system_idx  System index, below FELICA_LISTENER_SYSTEM_COUNT_MAX.
 *
 * @return     IDm of that System.
 */
FelicaIDm felica_listener_get_system_idm(const FelicaListener* instance, uint8_t system_idx);

/** Computes the IDm for the currently selected System (instance->current_system_idx),
 * see felica_listener_get_system_idm().
 *
 * @param      instance  pointer to the listener instance to be used.
 *
 * @return     IDm to use for responses/comparisons in the current System context.
 */
FelicaIDm felica_listener_get_current_idm(const FelicaListener* instance);

/** This is the first request validation function.
 *
 * Its main aim is to check whether the input request is valid in general by
 * counting the amount of data in request. Function iterates through block list
 * elements and data, counts real amount of elements and real amount of
 * coresponding elements data (in case of write operation). If block list
 * element amount is invalid or request data is missing, such request will be
 * ignored.
 *
 * @param      instance  pointer to the listener instance to be used.
 * @param      request   pointer to received request.
 *
 * @return     True if block element list contains valid amount of data,
 *             otherwise false.
 */
bool felica_listener_check_block_list_size(
    FelicaListener* instance,
    FelicaListenerGenericRequest* request);

/** Used to take first element from block element list.
 *
 * Each element in block list can be 2 or 3-bytes length and they can be mixed
 * together. Therefore before returning the element, function checks whether
 * there is enough bytes in the request for this element, in order to avoid
 * memory casting behind the request block.
 *
 * @param      instance  pointer to the listener instance to be used.
 * @param      request   pointer to received request.
 *
 * @return     Pointer to the first element of the list or NULL if there is not
 *             enough bytes in the request.
 */
const FelicaBlockListElement* felica_listener_block_list_item_get_first(
    FelicaListener* instance,
    const FelicaListenerRequest* request);

/** Used to take next element from block element list.
 *
 * It uses pointer to the previous element, takes its length and calculates
 * pointer to the next element if there is enough bytes left.
 *
 * @param      instance   pointer to the listener instance to be used.
 * @param      prev_item  pointer to the previous item taken.
 *
 * @return     Pointer to the next element of the list or NULL if there is not
 *             enough bytes in the request.
 */
const FelicaBlockListElement* felica_listener_block_list_item_get_next(
    FelicaListener* instance,
    const FelicaBlockListElement* prev_item);

/** Calculates pointer to data blocks in case of write operation, because block
 * list elements size can vary.
 *
 * For calculation it uses previously calculated block list size and
 * FelicaListenerGenericRequest size.
 *
 * @param      instance         pointer to the listener instance to be used.
 * @param      generic_request  pointer to received request.
 *
 * @return     Pointer to data blocks for write operation.
 */
const FelicaListenerWriteBlockData* felica_listener_get_write_request_data_pointer(
    const FelicaListener* const instance,
    const FelicaListenerGenericRequest* const generic_request);

/** Function validates write request data and sets Felica SF1 and SF2 flags
 * directly to the response.
 *
 * When something is wrong with data in the request (for example non-existing
 * block is requested) this function sets proper SF1 and SF2 flags which will be
 * then send to reader. When every thing is fine SF1 and SF2 are 0. Also this
 * function performs authentiocation checks by MAC_A calculation if request
 * contains MAC_A.
 *
 * @param      instance  pointer to the listener instance to be used.
 * @param      request   pointer to received write request.
 * @param      data      pointer to data which request wants to write.
 * @param      response  pointer to the response to where SF1 and SF2 flags will
 *                       be populated.
 *
 * @return     True if request is fine also SF1 and SF2 will be 0. False if
 *             something is wrong and SF1, SF2 will provide more detailed
 *             information about the error.
 */
bool felica_listener_validate_write_request_and_set_sf(
    FelicaListener* instance,
    const FelicaListenerWriteRequest* const request,
    const FelicaListenerWriteBlockData* const data,
    FelicaListenerWriteCommandResponse* response);

/** Function validates read request data and sets Felica SF1 and SF2 flags
 * directly to the response.
 *
 * When something is wrong with data in the request (for example non-existing
 * block is requested) this function sets proper SF1 and SF2 flags which will be
 * then send to reader. In such case there will be no any data in the request,
 * only flags. In case when request is fine SF1 and SF2 will be 0 and data will
 * be populated to the response after them. Attention! This function doesn't
 * populate any data, it only allows further processing where those data will be
 * populated.
 *
 * @param      instance     pointer to the listener instance to be used.
 * @param      request      pointer to received write request.
 * @param      resp_header  pointer to the response to where SF1 and SF2 and
 *                          data flags will be populated.
 *
 * @return     True if request is fine also SF1 and SF2 will be 0. False if
 *             something is wrong and SF1, SF2 will provide more detailed
 *             information about the error.
 */
bool felica_listener_validate_read_request_and_set_sf(
    FelicaListener* instance,
    const FelicaListenerReadRequest* const request,
    FelicaCommandResponseHeader* resp_header);

/** Function returns appropiate block handler for processing read operation
 * depending on number of block.
 *
 * @param      block_number  number of block.
 *
 * @return     pointer to block handler function.
 */
FelicaCommanReadBlockHandler felica_listener_get_read_block_handler(const uint8_t block_number);

/** Function returns appropiate block handler for processing write operation
 * depending on number of block.
 *
 * @param      block_number  number of block.
 *
 * @return     pointer to block handler function.
 */
FelicaCommandWriteBlockHandler felica_listener_get_write_block_handler(const uint8_t block_number);

/** Sends response data from buffer to reader.
 *
 * @param      instance   pointer to the listener instance to be used.
 * @param      tx_buffer  buffer with response data.
 *
 * @return     error code or FelicaErrorNone.
 */
FelicaError
    felica_listener_frame_exchange(const FelicaListener* instance, const BitBuffer* tx_buffer);
