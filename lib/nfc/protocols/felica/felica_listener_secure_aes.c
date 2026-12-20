#include "felica_listener_standard_i.h"

#include <nfc/helpers/felica_log.h>
#include <mbedtls/include/mbedtls/aes.h>

#define TAG "FelicaListenerAes"

/* AES mutual authentication (Authentication1 v2/Authentication2 v2) and AES-128 secure
 * messaging (Read v2/Write v2) of FeliCa Standard AES and AES/DES cards.
 *
 * References: FeliCa Card User's Manual (unofficial edition) §6.19-§6.22, §7.2 and
 * §7.3.3, Tables 7.6-7.15 ("unofficial manual"), and felica-rs secure/v2_aes.rs for the
 * byte order of what the manual gives as formulas. Everything the manual leaves open -
 * which Node Code Lists are accepted, the transaction number, what is answered in which
 * mode, the error status flags - was read off a real AES card (IC code 44, Encryption
 * Identifier 41) and is marked "real card" below. Write v2 was not exercised on that
 * card; it follows the DES Write, whose Block access rules it shares. */

// ---------------------------------------------------------------------------
// Frame layout constants
// ---------------------------------------------------------------------------

#define FELICA_AES_BLOCK_SIZE        (16U)
#define FELICA_AES_MAC_SIZE          (8U)
#define FELICA_AES_IDM_SIZE          (sizeof(FelicaIDm))
/* LEN and command/response code in front of every frame body. */
#define FELICA_AES_FRAME_HEADER_SIZE (2U)
#define FELICA_AES_TN_SIZE           (2U)
/* TID = R1[2..7] (unofficial manual §7.2.3). */
#define FELICA_AES_TID_SIZE          (6U)
#define FELICA_AES_TID_OFFSET_IN_R1  (2U)

/* Secure frame: LEN code TN(2, LE) EncPayload EncMAC(8). TN is the only cleartext. */
#define FELICA_AES_SECURE_OVERHEAD \
    (FELICA_AES_FRAME_HEADER_SIZE + FELICA_AES_TN_SIZE + FELICA_AES_MAC_SIZE)
#define FELICA_AES_SECURE_PAYLOAD_MAX (UINT8_MAX - FELICA_AES_SECURE_OVERHEAD)

/* Node code of the System itself. */
#define FELICA_AES_SYSTEM_NODE_CODE (0xFFFFU)

/* Largest Block counts of Read v2 and Write v2; a count above them gets FF/A2.
 *   Read v2 response = 2 + TN(2) + SF1 SF2 n (3) + 16N + MAC(8): N = 14 -> 239 bytes.
 *   Write v2 request = 2 + TN(2) + n (1) + 2N + 16N + MAC(8):    N = 13 -> 247 bytes.
 * A real card (IC code 44) reads 15 Blocks, a 255-byte response. That frame plus its CRC
 * is one byte more than the 256-byte NFC buffers hold, so the limit here is 14. */
#define FELICA_AES_READ_BLOCK_MAX  (14U)
#define FELICA_AES_WRITE_BLOCK_MAX (13U)

#define FELICA_AES_READ_RESPONSE_PAYLOAD_MAX \
    (3U + FELICA_AES_READ_BLOCK_MAX * FELICA_DATA_BLOCK_SIZE)
#define FELICA_AES_WRITE_RESPONSE_PAYLOAD_SIZE (2U)

_Static_assert(
    FELICA_AES_SECURE_OVERHEAD + FELICA_AES_READ_RESPONSE_PAYLOAD_MAX + 2U <=
        FELICA_LISTENER_MAX_BUFFER_SIZE,
    "Read v2 response and its CRC must fit the transmit buffer");
_Static_assert(
    FELICA_AES_WRITE_BLOCK_MAX <= FELICA_STANDARD_WRITE_BLOCK_MAX,
    "felica_std_write_blocks must accept every Write v2 Block count");
_Static_assert(
    sizeof(((FelicaListener*)NULL)->aes_c3c) == FELICA_LISTENER_AES_C3C_SIZE,
    "challenge 3C is four bytes");

// ---------------------------------------------------------------------------
// AES helpers
// ---------------------------------------------------------------------------

/* Compares secret-derived values in time independent of where they first differ. */
static bool felica_aes_ct_equal(const uint8_t* a, const uint8_t* b, size_t len) {
    uint8_t diff = 0;
    for(size_t i = 0; i < len; i++) {
        diff |= a[i] ^ b[i];
    }
    return diff == 0;
}

static uint16_t felica_aes_get_u16le(const uint8_t* data) {
    return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

static void felica_aes_encrypt_block(const uint8_t* key, const uint8_t* in, uint8_t* out) {
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    mbedtls_aes_setkey_enc(&ctx, key, FELICA_AES_KEY_SIZE * 8U);
    mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, in, out);
    mbedtls_aes_free(&ctx);
}

static void felica_aes_decrypt_block(const uint8_t* key, const uint8_t* in, uint8_t* out) {
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    mbedtls_aes_setkey_dec(&ctx, key, FELICA_AES_KEY_SIZE * 8U);
    mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_DECRYPT, in, out);
    mbedtls_aes_free(&ctx);
}

/* Doubling in GF(2^128), the subkey step of AES-CMAC (NIST SP 800-38B). */
static void felica_aes_cmac_double(uint8_t* block) {
    const uint8_t carry = block[0] >> 7;
    for(size_t i = 0; i < FELICA_AES_BLOCK_SIZE - 1U; i++) {
        block[i] = (uint8_t)((block[i] << 1) | (block[i + 1] >> 7));
    }
    block[FELICA_AES_BLOCK_SIZE - 1U] =
        (uint8_t)((block[FELICA_AES_BLOCK_SIZE - 1U] << 1) ^ (carry ? 0x87U : 0x00U));
}

/* MAC = AES-CMAC_Kmac(B0 || Payload)[0..7] (unofficial manual §7.3.3). B0 is one whole
 * block, so the message is never empty. */
static void felica_aes_compute_mac(
    const uint8_t* mac_key,
    const uint8_t* b0,
    const uint8_t* payload,
    size_t payload_len,
    uint8_t* mac_out) {
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    mbedtls_aes_setkey_enc(&ctx, mac_key, FELICA_AES_KEY_SIZE * 8U);

    // Subkeys: K1 closes a message ending on a whole block, K2 a padded one.
    uint8_t subkey[FELICA_AES_BLOCK_SIZE] = {0};
    mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, subkey, subkey);
    felica_aes_cmac_double(subkey);

    uint8_t state[FELICA_AES_BLOCK_SIZE];
    uint8_t last[FELICA_AES_BLOCK_SIZE];
    if(payload_len == 0) {
        // B0 is the last block.
        memcpy(last, b0, FELICA_AES_BLOCK_SIZE);
        memset(state, 0, sizeof(state));
    } else {
        mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, b0, state);
        // Every block of the payload but the last one.
        while(payload_len > FELICA_AES_BLOCK_SIZE) {
            for(size_t i = 0; i < FELICA_AES_BLOCK_SIZE; i++) {
                state[i] ^= payload[i];
            }
            mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, state, state);
            payload += FELICA_AES_BLOCK_SIZE;
            payload_len -= FELICA_AES_BLOCK_SIZE;
        }
        memset(last, 0, sizeof(last));
        memcpy(last, payload, payload_len);
        if(payload_len < FELICA_AES_BLOCK_SIZE) {
            last[payload_len] = 0x80;
            felica_aes_cmac_double(subkey);
        }
    }
    for(size_t i = 0; i < FELICA_AES_BLOCK_SIZE; i++) {
        state[i] ^= last[i] ^ subkey[i];
    }
    mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, state, state);
    mbedtls_aes_free(&ctx);

    memcpy(mac_out, state, FELICA_AES_MAC_SIZE);
}

/* IV of a secure frame and block B0 of its MAC (unofficial manual §7.3.3):
 *   IV[0] = 01, IV[1] = frame LEN, IV[2] = code, IV[3..4] = TN, IV[5..10] = TID,
 *   IV[11..13] = C3C[1..3], IV[14..15] = 0
 *   B0[0] = 19, B0[1..13] = IV[1..13], B0[14..15] = payload length, big endian */
static void felica_aes_build_iv_b0(
    const FelicaListener* instance,
    uint8_t frame_len,
    uint8_t code,
    const uint8_t* tn,
    size_t payload_len,
    uint8_t* iv,
    uint8_t* b0) {
    iv[0] = 0x01;
    iv[1] = frame_len;
    iv[2] = code;
    memcpy(iv + 3, tn, FELICA_AES_TN_SIZE);
    memcpy(iv + 5, instance->aes_r1 + FELICA_AES_TID_OFFSET_IN_R1, FELICA_AES_TID_SIZE);
    memcpy(iv + 11, instance->aes_c3c + 1, FELICA_LISTENER_AES_C3C_SIZE - 1U);
    iv[14] = 0x00;
    iv[15] = 0x00;

    b0[0] = 0x19;
    memcpy(b0 + 1, iv + 1, 13);
    b0[14] = (uint8_t)(payload_len >> 8);
    b0[15] = (uint8_t)(payload_len & 0xFF);
}

/* AES-128-OFB over the payload and, with "the later part of the same OFB stream", over
 * the MAC: the keystream is consumed up to the next block boundary in between (unofficial
 * manual §7.3.3). OFB is its own inverse, so this both seals and opens. `iv` is used up. */
static void felica_aes_ofb_crypt(
    const uint8_t* enc_key,
    uint8_t* iv,
    const uint8_t* payload_in,
    uint8_t* payload_out,
    size_t payload_len,
    const uint8_t* mac_in,
    uint8_t* mac_out) {
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    mbedtls_aes_setkey_enc(&ctx, enc_key, FELICA_AES_KEY_SIZE * 8U);
    size_t iv_offset = 0;
    if(payload_len != 0) {
        mbedtls_aes_crypt_ofb(&ctx, payload_len, &iv_offset, iv, payload_in, payload_out);
    }
    // Dropping the offset makes the next call start on a fresh keystream block.
    iv_offset = 0;
    mbedtls_aes_crypt_ofb(&ctx, FELICA_AES_MAC_SIZE, &iv_offset, iv, mac_in, mac_out);
    mbedtls_aes_free(&ctx);
}

/* Seals and sends a secure response. `frame` holds `payload_len` bytes of payload at
 * FELICA_AES_FRAME_HEADER_SIZE + FELICA_AES_TN_SIZE and room for the MAC behind it. */
static FelicaError felica_aes_secure_respond(
    FelicaListener* instance,
    uint8_t* frame,
    size_t frame_size,
    uint8_t response_code,
    uint16_t tn,
    size_t payload_len) {
    const size_t frame_len = FELICA_AES_SECURE_OVERHEAD + payload_len;
    furi_check(frame_len <= frame_size && frame_len <= UINT8_MAX);

    frame[0] = (uint8_t)frame_len;
    frame[1] = response_code;
    frame[2] = (uint8_t)(tn & 0xFF);
    frame[3] = (uint8_t)(tn >> 8);
    uint8_t* payload = frame + FELICA_AES_FRAME_HEADER_SIZE + FELICA_AES_TN_SIZE;
    uint8_t* mac = payload + payload_len;

    uint8_t iv[FELICA_AES_BLOCK_SIZE];
    uint8_t b0[FELICA_AES_BLOCK_SIZE];
    felica_aes_build_iv_b0(instance, frame[0], response_code, frame + 2, payload_len, iv, b0);
    felica_aes_compute_mac(instance->aes_mac_key, b0, payload, payload_len, mac);
    felica_aes_ofb_crypt(instance->aes_enc_key, iv, payload, payload, payload_len, mac, mac);

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, frame, frame_len);
    return felica_listener_frame_exchange(instance, instance->tx_buffer);
}

// ---------------------------------------------------------------------------
// Authentication1 v2 (0x40), unofficial manual Tables 7.6 and 7.8
// Request:  LEN 40 IDm(8) OperationParameter n NodeCodeList(2n, LE) 1A(16)
// Response: LEN 41 IDm(8) 1B(16) 2A(16) 3C(4)
// The response has no status flags, so every rejection is silence that leaves mode and
// session untouched.
// ---------------------------------------------------------------------------

#define FELICA_AES_AUTH1_NODE_MAX (16U)
#define FELICA_AES_AUTH1_RESPONSE_LEN                                                  \
    (FELICA_AES_FRAME_HEADER_SIZE + FELICA_AES_IDM_SIZE + 2U * FELICA_AES_BLOCK_SIZE + \
     FELICA_LISTENER_AES_C3C_SIZE)

_Static_assert(
    FELICA_AES_AUTH1_NODE_MAX <= COUNT_OF(((FelicaListener*)NULL)->auth_service_codes),
    "Authentication1 v2 Node Code List must fit the session storage");

/* Group key (unofficial manual §7.2.3): S0 = 01 01 00 .. 00 80, Sj = AES_KNode,j(Sj-1),
 * Kgroup = Sn, over the Node Code List in request order.
 *
 * Node Code List rules, real card: 1 to 16 entries, each the System (FFFF), an Area or a
 * Service; a Service that needs no authentication holds a key but adds none to the
 * chain, may only follow the key-bearing entries, and cannot stand alone; a node named
 * twice is folded twice; one unknown node and the card stays silent. As with DES, a node
 * whose key version is FFFF has no key. Returns false if the list is refused. */
static bool felica_aes_derive_group_key(
    const FelicaSystem* system,
    const uint8_t* node_list,
    uint8_t node_count,
    uint8_t* group_key) {
    static const uint8_t init[FELICA_AES_BLOCK_SIZE] = {
        0x01,
        0x01,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x00,
        0x80,
    };
    memcpy(group_key, init, FELICA_AES_BLOCK_SIZE);

    bool has_key_bearing = false;
    bool seen_key_free = false;
    for(uint8_t i = 0; i < node_count; i++) {
        const uint16_t code = felica_aes_get_u16le(node_list + 2U * i);
        const uint8_t* key = system->aes.key;
        uint16_t key_version = system->aes.key_version;
        bool key_bearing = true;
        if(code != FELICA_AES_SYSTEM_NODE_CODE) {
            const FelicaArea* area = felica_std_find_area(system, code);
            const FelicaService* service = area ? NULL : felica_std_find_service(system, code);
            if(area) {
                key = area->aes_key;
                key_version = area->aes_key_version;
            } else if(service) {
                key = service->aes_key;
                key_version = service->aes_key_version;
                key_bearing = felica_service_attr_needs_auth(service->attr);
            } else {
                felica_log_error(
                    "Auth1 v2 ignored: Node Code List entry %u (%04X) names no node", i, code);
                return false;
            }
        }
        if(!key_bearing) {
            seen_key_free = true;
            continue;
        }
        if(seen_key_free) {
            felica_log_error(
                "Auth1 v2 ignored: Node Code List entry %u (%04X) needs a key but follows "
                "an authentication-not-required Service",
                i,
                code);
            return false;
        }
        if(key_version == FELICA_KEY_VERSION_UNKNOWN) {
            felica_log_error(
                "Auth1 v2 ignored: Node Code List entry %u (%04X) has AES key version FFFF "
                "(no key)",
                i,
                code);
            return false;
        }
        felica_aes_encrypt_block(key, group_key, group_key);
        has_key_bearing = true;
    }
    if(!has_key_bearing) {
        felica_log_error("Auth1 v2 ignored: Node Code List names no key-bearing node");
    }
    return has_key_bearing;
}

/* B(prefix, IDm): B[0..1] = prefix, B[2..5] = 0, B[6..13] = IDm, B[14..15] = 01 00. */
static void felica_aes_context_block(uint8_t prefix, const FelicaIDm* idm, uint8_t* block) {
    memset(block, 0, FELICA_AES_BLOCK_SIZE);
    block[0] = prefix;
    block[1] = 0x02;
    memcpy(block + 6, idm->data, FELICA_AES_IDM_SIZE);
    block[14] = 0x01;
    block[15] = 0x00;
}

FelicaError felica_listener_command_handler_auth1_v2(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    const uint32_t start_cycles = felica_listener_cycles_now();

    const uint8_t* raw = (const uint8_t*)generic_request;
    const size_t packet_len = raw[0];

    // Table 7.6 layout: 2 + 8 + 1 + 1 + 2n + 16 <= LEN. A shorter frame is not answered
    // and bytes behind 1A are ignored (real card).
    const size_t parameter_offset = FELICA_AES_FRAME_HEADER_SIZE + FELICA_AES_IDM_SIZE;
    const size_t node_list_offset = parameter_offset + 2U;
    if(packet_len < node_list_offset) {
        felica_log_error(
            "Auth1 v2 ignored: %u-byte frame has no Node Code List", (unsigned)packet_len);
        return FelicaErrorProtocol;
    }
    const uint8_t operation_parameter = raw[parameter_offset];
    const uint8_t node_count = raw[parameter_offset + 1U];
    const uint8_t* node_list = raw + node_list_offset;
    const size_t challenge_offset = node_list_offset + 2U * node_count;
    if(packet_len < challenge_offset + FELICA_AES_BLOCK_SIZE) {
        felica_log_error(
            "Auth1 v2 ignored: LEN %u, expected %u for n=%u",
            (unsigned)packet_len,
            (unsigned)(challenge_offset + FELICA_AES_BLOCK_SIZE),
            node_count);
        return FelicaErrorProtocol;
    }
    const uint8_t* challenge_1a = raw + challenge_offset;

    // Real card: n = 0 and n = 17 are not answered, and neither is an Operation Parameter
    // of 01 or 80. Only 00 is known to work, so nothing else is accepted.
    if((node_count == 0) || (node_count > FELICA_AES_AUTH1_NODE_MAX)) {
        felica_log_error(
            "Auth1 v2 ignored: n=%u, must be 1 to %u", node_count, FELICA_AES_AUTH1_NODE_MAX);
        return FelicaErrorProtocol;
    }
    if(operation_parameter != 0x00) {
        felica_log_error("Auth1 v2 ignored: Operation Parameter %02X", operation_parameter);
        return FelicaErrorProtocol;
    }

    // The dispatcher has already switched to the System this IDm names.
    const FelicaIDm current_idm = felica_listener_get_current_idm(instance);
    if(memcmp(raw + FELICA_AES_FRAME_HEADER_SIZE, current_idm.data, FELICA_AES_IDM_SIZE) != 0) {
        felica_log_error("Auth1 v2 ignored: IDm is not the current System's");
        return FelicaErrorProtocol;
    }
    const FelicaSystem* system = felica_listener_get_current_system(instance);
    if(!system || !felica_system_has_aes(system)) {
        felica_log_error("Auth1 v2 ignored: System %u has no AES", instance->current_system_idx);
        return FelicaErrorProtocol;
    }

    // H = Kgroup xor Kind, alpha = AES_H(B(01 02, IDm)), beta = AES_H(B(02 02, IDm)).
    uint8_t h[FELICA_AES_BLOCK_SIZE];
    if(!felica_aes_derive_group_key(system, node_list, node_count, h)) {
        return FelicaErrorProtocol;
    }
    for(size_t i = 0; i < FELICA_AES_BLOCK_SIZE; i++) {
        h[i] ^= system->aes.individual_key[i];
    }
    uint8_t alpha[FELICA_AES_BLOCK_SIZE];
    uint8_t beta[FELICA_AES_BLOCK_SIZE];
    uint8_t block[FELICA_AES_BLOCK_SIZE];
    {
        mbedtls_aes_context ctx;
        mbedtls_aes_init(&ctx);
        mbedtls_aes_setkey_enc(&ctx, h, FELICA_AES_KEY_SIZE * 8U);
        felica_aes_context_block(0x01, &current_idm, block);
        mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, block, alpha);
        felica_aes_context_block(0x02, &current_idm, block);
        mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, block, beta);
        mbedtls_aes_free(&ctx);
    }

    // Accepted: from here on the previous session, of either scheme and in whatever mode,
    // is replaced (real card: Authentication1 v2 in Mode 2 lands in Mode 1 and the old
    // session's frames are no longer answered). The Node Code List is kept because the
    // Block List Elements of Read v2/Write v2 index into it.
    for(uint8_t i = 0; i < node_count; i++) {
        instance->auth_service_codes[i] = felica_aes_get_u16le(node_list + 2U * i);
    }
    instance->auth_service_count = node_count;
    instance->auth_area_count = 0;
    instance->auth_system_idx = instance->current_system_idx;
    instance->auth_scheme = FELICA_LISTENER_AUTH_SCHEME_AES;
    instance->aes_last_tn = 0;

    // 1A = AES_alpha(R1). R2 and 3C were drawn ahead of time: the hardware RNG must not
    // be touched while a command is being answered (see felica_listener_refill_r2()).
    felica_aes_decrypt_block(alpha, challenge_1a, instance->aes_r1);
    memcpy(instance->aes_r2, instance->aes_r2_next, sizeof(instance->aes_r2));
    memcpy(instance->aes_c3c, instance->aes_c3c_next, sizeof(instance->aes_c3c));

    // beta' = beta xor (3C || 00 x 12), 1B = AES_beta'(R1), 2A = AES_beta'(R2).
    for(size_t i = 0; i < FELICA_LISTENER_AES_C3C_SIZE; i++) {
        beta[i] ^= instance->aes_c3c[i];
    }
    uint8_t resp[FELICA_AES_AUTH1_RESPONSE_LEN];
    resp[0] = FELICA_AES_AUTH1_RESPONSE_LEN;
    resp[1] = FELICA_CMD_AUTHENTICATION1_V2_RESP;
    memcpy(resp + FELICA_AES_FRAME_HEADER_SIZE, current_idm.data, FELICA_AES_IDM_SIZE);
    uint8_t* challenge_1b = resp + FELICA_AES_FRAME_HEADER_SIZE + FELICA_AES_IDM_SIZE;
    uint8_t* challenge_2a = challenge_1b + FELICA_AES_BLOCK_SIZE;
    {
        mbedtls_aes_context ctx;
        mbedtls_aes_init(&ctx);
        mbedtls_aes_setkey_enc(&ctx, beta, FELICA_AES_KEY_SIZE * 8U);
        mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, instance->aes_r1, challenge_1b);
        mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, instance->aes_r2, challenge_2a);
        mbedtls_aes_free(&ctx);
    }
    memcpy(challenge_2a + FELICA_AES_BLOCK_SIZE, instance->aes_c3c, FELICA_LISTENER_AES_C3C_SIZE);

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, resp, sizeof(resp));
    const FelicaError error = felica_listener_frame_exchange(instance, instance->tx_buffer);
    const uint32_t elapsed_us = felica_listener_elapsed_us(start_cycles);

    // Everything below runs in the slack after the response is on the wire.
    //
    // What Authentication2 v2 and the secure frames need (unofficial manual §7.2.3):
    //   2B = AES_alpha(R2), Kenc = AES_R2(01 03 00 .. 00 01 00), Kmac = AES_R2(02 03 ..)
    felica_aes_encrypt_block(alpha, instance->aes_r2, instance->aes_challenge_2b);
    memset(block, 0, sizeof(block));
    block[0] = 0x01;
    block[1] = 0x03;
    block[14] = 0x01;
    felica_aes_encrypt_block(instance->aes_r2, block, instance->aes_enc_key);
    block[0] = 0x02;
    felica_aes_encrypt_block(instance->aes_r2, block, instance->aes_mac_key);

    // Authentication1 v2 succeeds in any mode and lands in Mode 1 (real card: Request
    // Response reports 01). The mode change touches the chip over SPI, so it waits too.
    felica_listener_set_mode(instance, FELICA_LISTENER_MODE_1);

    FURI_LOG_D(TAG, "Auth1 v2 answered in %lu us", elapsed_us);
    felica_log_event("Auth1 v2 answered in %lu us", elapsed_us);
    felica_listener_log_hex("Auth1 v2 rx", raw, packet_len);
    felica_listener_log_hex("Auth1 v2 R1 (decrypted)", instance->aes_r1, FELICA_AES_BLOCK_SIZE);
    felica_listener_log_hex("Auth1 v2 R2 (generated)", instance->aes_r2, FELICA_AES_BLOCK_SIZE);
    felica_listener_refill_r2(instance);

    return error;
}

// ---------------------------------------------------------------------------
// Authentication2 v2 (0x42), unofficial manual Tables 7.7, 7.9 and 7.10
// Request:  LEN 42 IDm(8) 2B(16)
// Response: LEN 43 TN(2) E(IDi(8) PMi(8)) E(MAC(8)), no IDm
// ---------------------------------------------------------------------------

#define FELICA_AES_AUTH2_REQUEST_LEN \
    (FELICA_AES_FRAME_HEADER_SIZE + FELICA_AES_IDM_SIZE + FELICA_AES_BLOCK_SIZE)
#define FELICA_AES_AUTH2_PAYLOAD_LEN  (16U)
#define FELICA_AES_AUTH2_RESPONSE_LEN (FELICA_AES_SECURE_OVERHEAD + FELICA_AES_AUTH2_PAYLOAD_LEN)

FelicaError felica_listener_command_handler_auth2_v2(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    const uint8_t* raw = (const uint8_t*)generic_request;
    const size_t packet_len = raw[0];
    if(packet_len < FELICA_AES_AUTH2_REQUEST_LEN) {
        felica_log_error(
            "Auth2 v2 ignored: LEN %u, expected at least %u",
            (unsigned)packet_len,
            (unsigned)FELICA_AES_AUTH2_REQUEST_LEN);
        return FelicaErrorProtocol;
    }

    // Authentication2 v2 runs in Mode 1 of an AES session only. Real card: it is not
    // answered in Mode 0, and not a second time in Mode 2 either - unlike the DES
    // Authentication2 - while the session it leaves alone goes on working.
    if((instance->mode != FELICA_LISTENER_MODE_1) ||
       (instance->auth_scheme != FELICA_LISTENER_AUTH_SCHEME_AES)) {
        felica_log_error(
            "Auth2 v2 ignored in Mode %u of session scheme %u",
            instance->mode,
            instance->auth_scheme);
        return FelicaErrorProtocol;
    }
    if(instance->auth_system_idx != instance->current_system_idx) {
        felica_log_error(
            "Auth2 v2 ignored: Auth1 v2 ran on System %u, current System is %u",
            instance->auth_system_idx,
            instance->current_system_idx);
        return FelicaErrorProtocol;
    }
    const FelicaIDm current_idm = felica_listener_get_current_idm(instance);
    if(memcmp(raw + FELICA_AES_FRAME_HEADER_SIZE, current_idm.data, FELICA_AES_IDM_SIZE) != 0) {
        felica_log_error("Auth2 v2 ignored: IDm is not the current System's");
        return FelicaErrorProtocol;
    }
    const FelicaSystem* system = felica_listener_get_current_system(instance);
    if(!system) return FelicaErrorProtocol;

    // 2B = AES_alpha(R2): the reader proves it derived the same keys. A wrong one is not
    // answered and changes nothing; the right one is still accepted afterwards (real card).
    const uint8_t* challenge_2b = raw + FELICA_AES_FRAME_HEADER_SIZE + FELICA_AES_IDM_SIZE;
    if(!felica_aes_ct_equal(challenge_2b, instance->aes_challenge_2b, FELICA_AES_BLOCK_SIZE)) {
        felica_log_error("Auth2 v2 ignored: 2B is not AES_alpha(R2)");
        felica_listener_log_hex("Auth2 v2 2B (got)", challenge_2b, FELICA_AES_BLOCK_SIZE);
        return FelicaErrorProtocol;
    }

    // The response carries TN 0 and the first command has to be above it (real card).
    uint8_t resp[FELICA_AES_AUTH2_RESPONSE_LEN];
    uint8_t* payload = resp + FELICA_AES_FRAME_HEADER_SIZE + FELICA_AES_TN_SIZE;
    memcpy(payload, system->idi, 8);
    memcpy(payload + 8, system->pmi, 8);
    instance->aes_last_tn = 0;
    const FelicaError error = felica_aes_secure_respond(
        instance,
        resp,
        sizeof(resp),
        FELICA_CMD_AUTHENTICATION2_V2_RESP,
        instance->aes_last_tn,
        FELICA_AES_AUTH2_PAYLOAD_LEN);

    // After the response: Mode 2.
    felica_listener_set_mode(instance, FELICA_LISTENER_MODE_2);
    felica_log_event("Auth2 v2 accepted");
    felica_listener_log_hex("Auth2 v2 rx", raw, packet_len);

    return error;
}

// ---------------------------------------------------------------------------
// Secure messaging shared by Read v2 (0x44) and Write v2 (0x46)
// Frame: LEN code TN(2, LE) E(payload) E(MAC(8)), no IDm (unofficial manual §7.3.3).
// ---------------------------------------------------------------------------

typedef struct {
    uint16_t tn;
    size_t payload_len;
} FelicaAesSecureCommand;

/* Decrypts a secure command into `payload` (FELICA_AES_SECURE_PAYLOAD_MAX bytes) and
 * checks its MAC and TN. Every failure is silence that leaves the session as it was: the
 * frame is not authentic, or it replays an earlier one.
 *
 * Transaction number, real card: a command is accepted when its TN is above the last TN
 * the card sent - 0 from Authentication2 v2, afterwards the previous response's, which is
 * the command's TN + 1 - with any gap, and when it is not FFFF, which leaves no TN for
 * the response. After a response with TN FFFF the session takes no more commands. A
 * frame that fails its MAC does not use up its TN. */
static bool felica_aes_secure_open(
    const FelicaListener* instance,
    const uint8_t* raw,
    uint8_t* payload,
    FelicaAesSecureCommand* command) {
    const uint8_t packet_len = raw[0];
    const uint8_t code = raw[1];
    if(packet_len < FELICA_AES_SECURE_OVERHEAD) {
        felica_log_error(
            "Secure %02X ignored: LEN %u has no room for TN and MAC", code, packet_len);
        return false;
    }
    const size_t payload_len = packet_len - FELICA_AES_SECURE_OVERHEAD;
    const uint8_t* tn_bytes = raw + FELICA_AES_FRAME_HEADER_SIZE;
    const uint8_t* cipher_payload = tn_bytes + FELICA_AES_TN_SIZE;

    uint8_t iv[FELICA_AES_BLOCK_SIZE];
    uint8_t b0[FELICA_AES_BLOCK_SIZE];
    felica_aes_build_iv_b0(instance, packet_len, code, tn_bytes, payload_len, iv, b0);

    uint8_t mac[FELICA_AES_MAC_SIZE];
    felica_aes_ofb_crypt(
        instance->aes_enc_key,
        iv,
        cipher_payload,
        payload,
        payload_len,
        cipher_payload + payload_len,
        mac);
    uint8_t expected_mac[FELICA_AES_MAC_SIZE];
    felica_aes_compute_mac(instance->aes_mac_key, b0, payload, payload_len, expected_mac);
    if(!felica_aes_ct_equal(mac, expected_mac, FELICA_AES_MAC_SIZE)) {
        felica_log_error("Secure %02X ignored: MAC mismatch", code);
        felica_listener_log_hex("Secure MAC (got)", mac, FELICA_AES_MAC_SIZE);
        felica_listener_log_hex("Secure MAC (expected)", expected_mac, FELICA_AES_MAC_SIZE);
        return false;
    }

    const uint16_t tn = felica_aes_get_u16le(tn_bytes);
    if((tn <= instance->aes_last_tn) || (tn == UINT16_MAX)) {
        felica_log_error(
            "Secure %02X ignored: TN %u, must be above %u and below 65535",
            code,
            tn,
            instance->aes_last_tn);
        return false;
    }

    command->tn = tn;
    command->payload_len = payload_len;
    return true;
}

static bool felica_aes_session_ready(const FelicaListener* instance) {
    // Read v2/Write v2 run in Mode 2 of an AES session only; the dispatcher gates the
    // mode too. Real card: Read v2 in Mode 1 is not answered.
    return (instance->mode == FELICA_LISTENER_MODE_2) &&
           (instance->auth_scheme == FELICA_LISTENER_AUTH_SCHEME_AES);
}

// ---------------------------------------------------------------------------
// Read v2 (0x44), unofficial manual Tables 7.12 and 7.13
// Payload:  n(1) BlockList(2n..3n)
// Response: SF1 SF2 [n(1) BlockData(16n) only when SF1 = 00]
// The order field of each element indexes the Authentication1 v2 Node Code List.
//
// Real card: an order beyond the list is A3 with the element's bit in SF1, an Access
// Mode other than 000 A7, a Block Number out of range A8, n = 0 or above the maximum
// FF/A2; a Block List shorter than n elements is not answered and keeps its TN; bytes
// behind the Block List are ignored; authentication-not-required Services named in the
// Node Code List are readable.
// ---------------------------------------------------------------------------
FelicaError felica_listener_command_handler_read_v2(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    if(!felica_aes_session_ready(instance)) return FelicaErrorProtocol;

    const uint8_t* raw = (const uint8_t*)generic_request;
    uint8_t payload[FELICA_AES_SECURE_PAYLOAD_MAX];
    FelicaAesSecureCommand command;
    if(!felica_aes_secure_open(instance, raw, payload, &command)) return FelicaErrorProtocol;
    if(command.payload_len < 1) {
        felica_log_error("Read v2 ignored: no Block count");
        return FelicaErrorProtocol;
    }

    uint8_t frame[FELICA_AES_SECURE_OVERHEAD + FELICA_AES_READ_RESPONSE_PAYLOAD_MAX];
    uint8_t* response = frame + FELICA_AES_FRAME_HEADER_SIZE + FELICA_AES_TN_SIZE;
    uint8_t sf1 = FELICA_STD_SF1_LIST_INDEPENDENT;
    uint8_t sf2 = 0xA2;
    bool read_ok = false;

    const uint8_t block_count = payload[0];
    if((block_count != 0) && (block_count <= FELICA_AES_READ_BLOCK_MAX)) {
        FelicaStandardBlockListElement block_list[FELICA_AES_READ_BLOCK_MAX];
        size_t block_list_size = 0;
        if(!felica_std_parse_block_list(
               payload + 1,
               command.payload_len - 1,
               block_count,
               block_list,
               COUNT_OF(block_list),
               &block_list_size)) {
            felica_log_error("Read v2 ignored: Block List shorter than %u elements", block_count);
            return FelicaErrorProtocol;
        }
        const FelicaSystem* system = felica_listener_get_current_system(instance);
        if(!system) return FelicaErrorProtocol;

        // Block data lands straight behind SF1 SF2 n in the response frame.
        read_ok = felica_std_read_blocks(
            system,
            instance->auth_service_codes,
            instance->auth_service_count,
            block_list,
            block_count,
            FelicaStdAccessSecureAes,
            response + 3,
            &sf1,
            &sf2);
    }

    response[0] = sf1;
    response[1] = sf2;
    size_t response_len = 2;
    if(read_ok) {
        response[2] = block_count;
        response_len += 1 + (size_t)block_count * FELICA_DATA_BLOCK_SIZE;
    }

    // The frame is authentic and well-formed, so its TN is spent whatever the outcome.
    instance->aes_last_tn = (uint16_t)(command.tn + 1U);
    const FelicaError error = felica_aes_secure_respond(
        instance,
        frame,
        sizeof(frame),
        FELICA_CMD_READ_V2_RESP,
        instance->aes_last_tn,
        response_len);

    felica_listener_log_hex("Read v2 rx (decrypted)", payload, command.payload_len);
    if(!read_ok) {
        felica_log_event("Read v2 answered SF1=%02X SF2=%02X", sf1, sf2);
    }
    return error;
}

// ---------------------------------------------------------------------------
// Write v2 (0x46), unofficial manual Tables 7.14 and 7.15
// Payload:  n(1) BlockList(2n..3n) BlockData(16n)
// Response: SF1 SF2
// The order field of each element indexes the Authentication1 v2 Node Code List. Key
// change (Access Mode 100) does not exist for Write v2 (unofficial manual §6.22).
// ---------------------------------------------------------------------------
FelicaError felica_listener_command_handler_write_v2(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    if(!felica_aes_session_ready(instance)) return FelicaErrorProtocol;

    const uint8_t* raw = (const uint8_t*)generic_request;
    uint8_t payload[FELICA_AES_SECURE_PAYLOAD_MAX];
    FelicaAesSecureCommand command;
    if(!felica_aes_secure_open(instance, raw, payload, &command)) return FelicaErrorProtocol;
    if(command.payload_len < 1) {
        felica_log_error("Write v2 ignored: no Block count");
        return FelicaErrorProtocol;
    }

    uint8_t sf1 = FELICA_STD_SF1_LIST_INDEPENDENT;
    uint8_t sf2 = 0xA2;

    const uint8_t block_count = payload[0];
    if((block_count != 0) && (block_count <= FELICA_AES_WRITE_BLOCK_MAX)) {
        FelicaStandardBlockListElement block_list[FELICA_AES_WRITE_BLOCK_MAX];
        size_t block_list_size = 0;
        if(!felica_std_parse_block_list(
               payload + 1,
               command.payload_len - 1,
               block_count,
               block_list,
               COUNT_OF(block_list),
               &block_list_size)) {
            felica_log_error("Write v2 ignored: Block List shorter than %u elements", block_count);
            return FelicaErrorProtocol;
        }
        const size_t block_data_offset = 1 + block_list_size;
        const size_t block_data_size = (size_t)block_count * FELICA_DATA_BLOCK_SIZE;
        if(command.payload_len < block_data_offset + block_data_size) {
            felica_log_error(
                "Write v2 ignored: %u payload bytes for %u bytes of content",
                (unsigned)command.payload_len,
                (unsigned)(block_data_offset + block_data_size));
            return FelicaErrorProtocol;
        }
        FelicaSystem* system = felica_listener_get_current_system_mut(instance);
        if(!system) return FelicaErrorProtocol;

        felica_std_write_blocks(
            system,
            instance->auth_service_codes,
            instance->auth_service_count,
            block_list,
            block_count,
            payload + block_data_offset,
            FelicaStdAccessSecureAes,
            &sf1,
            &sf2);
    }

    uint8_t frame[FELICA_AES_SECURE_OVERHEAD + FELICA_AES_WRITE_RESPONSE_PAYLOAD_SIZE];
    uint8_t* response = frame + FELICA_AES_FRAME_HEADER_SIZE + FELICA_AES_TN_SIZE;
    response[0] = sf1;
    response[1] = sf2;

    // The frame is authentic and well-formed, so its TN is spent whatever the outcome.
    instance->aes_last_tn = (uint16_t)(command.tn + 1U);
    const FelicaError error = felica_aes_secure_respond(
        instance,
        frame,
        sizeof(frame),
        FELICA_CMD_WRITE_V2_RESP,
        instance->aes_last_tn,
        FELICA_AES_WRITE_RESPONSE_PAYLOAD_SIZE);

    felica_listener_log_hex("Write v2 rx (decrypted)", payload, command.payload_len);
    if(sf1 != 0x00) {
        felica_log_event("Write v2 answered SF1=%02X SF2=%02X", sf1, sf2);
    }
    return error;
}
