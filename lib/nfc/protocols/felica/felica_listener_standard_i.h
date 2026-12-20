#pragma once

/* Internals shared by the FeliCa Standard parts of the listener:
 *   felica_listener.c          - dispatch, Polling, mode gating, plain commands
 *   felica_listener_standard.c - file-system model and Read/Write Without Encryption
 *   felica_listener_secure.c   - DES mutual authentication and secure Read/Write
 *   felica_listener_secure_aes.c - AES mutual authentication (v2) and Read/Write v2
 */

#include "felica_listener_i.h"

/* A full frame and its CRC: LEN counts itself and is one byte, so a frame is at most 255
 * bytes, which a Read v2 of 15 Blocks reaches exactly. */
#define FELICA_LISTENER_FRAME_SIZE_MAX      (UINT8_MAX)
#define FELICA_LISTENER_MAX_BUFFER_SIZE     (FELICA_LISTENER_FRAME_SIZE_MAX + 2)
#define FELICA_LISTENER_RESPONSE_CODE_READ  (0x07)
#define FELICA_LISTENER_RESPONSE_CODE_WRITE (0x09)

#define FELICA_STANDARD_SERVICE_MAX     (16U)
#define FELICA_STANDARD_WRITE_BLOCK_MAX (16U)

typedef struct {
    uint8_t access_mode;
    uint8_t service_index;
    uint16_t block_number;
} FelicaStandardBlockListElement;

/* ---- Block access shared by plain (06/08) and secure (14/16) Read/Write ----
 *
 * Contract used by both felica_listener_standard.c (implements it) and
 * felica_listener_secure.c (calls it). See the per-function notes. */

/** Status Flag 1 value for an error tied to the Block List element at 0-based
 * position `index`: bit (index mod 8). JIS X 6319-4:2026 §10.5.3, Fig. 53. */
uint8_t felica_std_sf1_for_position(size_t index);

/** Status Flag 1 for an error that does not depend on the Block List. */
#define FELICA_STD_SF1_LIST_INDEPENDENT (0xFFU)

typedef enum {
    /** Read/Write Without Encryption (06/08): authentication-not-required services only. */
    FelicaStdAccessPlain,
    /** Secure Read/Write (14/16) inside a DES mutual-authentication session. */
    FelicaStdAccessSecure,
    /** Read v2/Write v2 (44/46) inside an AES mutual-authentication session: as the DES
     * one, except that Write v2 has no key change access mode (unofficial manual §6.22). */
    FelicaStdAccessSecureAes,
} FelicaStdAccess;

/** Validates a whole Read Block List and copies the addressed Block Data.
 *
 * @param system         System to read from (non-NULL).
 * @param service_codes  Service Code List the elements' order field indexes into: the
 *                       command's list for 06, the Authentication1 list for 14.
 * @param service_count  Entries in service_codes.
 * @param block_list     Parsed Block List.
 * @param block_count    Entries in block_list (already range-checked by the caller).
 * @param access         Plain or secure access rules.
 * @param out_data       Receives block_count * 16 bytes in Block List order.
 * @param sf1, sf2       Status flags; 00/00 on success.
 * @return true on success. On failure nothing is copied that the caller may send.
 */
bool felica_std_read_blocks(
    const FelicaSystem* system,
    const uint16_t* service_codes,
    uint8_t service_count,
    const FelicaStandardBlockListElement* block_list,
    uint8_t block_count,
    FelicaStdAccess access,
    uint8_t* out_data,
    uint8_t* sf1,
    uint8_t* sf2);

/** Validates a whole Write Block List and, only if every element passes, applies all of
 * it atomically: a rejected Write leaves every Block (and every overlap copy) untouched.
 *
 * @param block_data  block_count * 16 bytes in Block List order.
 * Other parameters as for felica_std_read_blocks.
 * @return true on success.
 */
bool felica_std_write_blocks(
    FelicaSystem* system,
    const uint16_t* service_codes,
    uint8_t service_count,
    const FelicaStandardBlockListElement* block_list,
    uint8_t block_count,
    const uint8_t* block_data,
    FelicaStdAccess access,
    uint8_t* sf1,
    uint8_t* sf2);

/* ---- Diagnostics (felica_listener.c) ---- */

uint32_t felica_listener_cycles_now(void);

uint32_t felica_listener_elapsed_us(uint32_t start_cycles);

void felica_listener_log_hex(const char* label, const uint8_t* data, size_t len);

/* ---- File system (felica_listener_standard.c) ---- */

const FelicaSystem* felica_listener_get_current_system(const FelicaListener* instance);

FelicaSystem* felica_listener_get_current_system_mut(FelicaListener* instance);

/** Block blk_num of the overlap store behind svc_code (same Service Number and access
 * type, JIS X 6319-4:2026 §9.2.3): the copy filed under svc_code if the dump has one,
 * else a sibling's copy. NULL if no code of the store holds that Block. */
const FelicaPublicBlock*
    felica_std_find_public_block(const FelicaSystem* system, uint16_t svc_code, uint16_t blk_num);

FelicaPublicBlock*
    felica_std_find_public_block_mut(FelicaSystem* system, uint16_t svc_code, uint16_t blk_num);

bool felica_std_parse_block_list(
    const uint8_t* data,
    size_t data_len,
    uint8_t block_count,
    FelicaStandardBlockListElement* elements,
    size_t elements_count,
    size_t* bytes_consumed);

const FelicaService* felica_std_find_service(const FelicaSystem* system, uint16_t svc_code);

const FelicaArea* felica_std_find_area(const FelicaSystem* system, uint16_t code);

/* ---- Command handlers ---- */

FelicaError felica_listener_command_handler_standard_read(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request);

FelicaError felica_listener_command_handler_standard_write(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request);

FelicaError felica_listener_command_handler_auth1(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request);

FelicaError felica_listener_command_handler_auth2(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request);

FelicaError felica_listener_command_handler_secure_read(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request);

FelicaError felica_listener_command_handler_secure_write(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request);

/* AES (felica_listener_secure_aes.c) */

FelicaError felica_listener_command_handler_auth1_v2(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request);

FelicaError felica_listener_command_handler_auth2_v2(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request);

FelicaError felica_listener_command_handler_read_v2(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request);

FelicaError felica_listener_command_handler_write_v2(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request);
