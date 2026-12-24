#include "felica_listener_standard_i.h"

#include <nfc/helpers/felica_log.h>

#define TAG "FelicaListenerSecure"

/* DES mutual authentication (Authentication1/2) and DES secure messaging (Read/Write).
 *
 * References: FeliCa Card User's Manual (unofficial edition) §5, §6.10-§6.13, §7.1 and
 * §7.3, Tables 7.1-7.5 and 7.11-7.15 ("unofficial manual"). Where it is silent - list
 * validation in Authentication1, repeated Authentication2, the transaction number - this
 * follows felica-rs emulator/system.rs, which tracks the official U-MAN. JIS X 6319-4
 * leaves the security layer out on purpose; it only shapes the mode transitions. */

// ---------------------------------------------------------------------------
// Frame layout constants
// ---------------------------------------------------------------------------

#define FELICA_STD_DES_BLOCK_SIZE    (8U)
#define FELICA_STD_MAC_SIZE          (8U)
#define FELICA_STD_IDM_SIZE          (sizeof(FelicaIDm))
/* LEN and command/response code in front of every frame body. */
#define FELICA_STD_FRAME_HEADER_SIZE (2U)

/* Secure payload header: TN(2, LE) || TID(6). TID is the second half of R1, in the
 * Authentication2 response and in every secure frame (unofficial manual Table 7.5,
 * §7.1.3, §7.3.2). */
#define FELICA_STD_TN_SIZE            (2U)
#define FELICA_STD_TID_SIZE           (6U)
#define FELICA_STD_TID_OFFSET_IN_R1   (8U - FELICA_STD_TID_SIZE)
#define FELICA_STD_SECURE_HEADER_SIZE (FELICA_STD_TN_SIZE + FELICA_STD_TID_SIZE)

/* Node code of the System itself (unofficial manual §7.3.1). */
#define FELICA_STD_SYSTEM_NODE_CODE (0xFFFFU)

/* Longest encrypted body a frame can carry: LEN is one byte, so at most 253 bytes follow
 * LEN and the code, and a DES-CBC body is a whole number of blocks. */
#define FELICA_STD_SECURE_BODY_MAX                                              \
    (((UINT8_MAX - FELICA_STD_FRAME_HEADER_SIZE) / FELICA_STD_DES_BLOCK_SIZE) * \
     FELICA_STD_DES_BLOCK_SIZE)

/* Length of `len` plaintext bytes once padded by a sender that always pads (PKCS#5
 * adds a whole block to aligned data): the worst case for both directions. */
#define FELICA_STD_PADDED_MAX(len) \
    ((((len) / FELICA_STD_DES_BLOCK_SIZE) + 1U) * FELICA_STD_DES_BLOCK_SIZE)

/* Frame length of a secure frame whose plaintext (TN || TID || payload) is `len` bytes. */
#define FELICA_STD_SECURE_FRAME_MAX(len) \
    (FELICA_STD_FRAME_HEADER_SIZE + FELICA_STD_PADDED_MAX(len) + FELICA_STD_MAC_SIZE)

/* Largest Block counts a single secure frame can carry; a count above them gets FF/A2,
 * which unofficial manual Table 6.35 ties to the product's range.
 *   Read response  = 2 + pad(8 + SF1 SF2 n (3) + 16N) + MAC(8) <= 255:
 *                    N = 14 -> 2 + 240 + 8 = 250; N = 15 -> 2 + 256 + 8 = 266.
 *   Write request  = 2 + pad(8 + n (1) + 3N + 16N) + MAC(8) <= 255, 3-byte elements:
 *                    N = 12 -> 2 + 240 + 8 = 250; N = 13 -> 2 + 256 + 8 = 266
 *                    (2-byte elements: 2 + 248 + 8 = 258 at N = 13, still too long).
 * Both are the frame limit rather than some lower product cap: the real card's cap is
 * unknown, and a cap below it would only turn a reader's legitimate command into A2. */
#define FELICA_STANDARD_SECURE_READ_BLOCK_MAX  (14U)
#define FELICA_STANDARD_SECURE_WRITE_BLOCK_MAX (12U)

#define FELICA_STD_SECURE_READ_RESPONSE_PAYLOAD_MAX \
    (3U + FELICA_STANDARD_SECURE_READ_BLOCK_MAX * FELICA_DATA_BLOCK_SIZE)
#define FELICA_STD_SECURE_WRITE_RESPONSE_PAYLOAD_SIZE (2U)

_Static_assert(
    FELICA_STD_SECURE_FRAME_MAX(
        FELICA_STD_SECURE_HEADER_SIZE + FELICA_STD_SECURE_READ_RESPONSE_PAYLOAD_MAX) <= UINT8_MAX,
    "Secure Read response must fit the LEN byte");
_Static_assert(
    FELICA_STD_SECURE_FRAME_MAX(
        FELICA_STD_SECURE_HEADER_SIZE + FELICA_STD_SECURE_READ_RESPONSE_PAYLOAD_MAX +
        FELICA_DATA_BLOCK_SIZE) > UINT8_MAX,
    "One more Secure Read block must not fit, or the limit is set too low");
_Static_assert(
    FELICA_STD_SECURE_FRAME_MAX(
        FELICA_STD_SECURE_HEADER_SIZE + 1U +
        FELICA_STANDARD_SECURE_WRITE_BLOCK_MAX * (3U + FELICA_DATA_BLOCK_SIZE)) <= UINT8_MAX,
    "Secure Write request must fit the LEN byte");
_Static_assert(
    FELICA_STANDARD_SECURE_WRITE_BLOCK_MAX <= FELICA_STANDARD_WRITE_BLOCK_MAX,
    "felica_std_write_blocks must accept every Secure Write Block count");

// ---------------------------------------------------------------------------
// DES helpers
// ---------------------------------------------------------------------------

/* Compares secret-derived values (MACs, the recovered R2) in time independent of where
 * they first differ, so a forged frame learns nothing from the response latency. */
static bool felica_std_ct_equal(const uint8_t* a, const uint8_t* b, size_t len) {
    uint8_t diff = 0;
    for(size_t i = 0; i < len; i++) {
        diff |= a[i] ^ b[i];
    }
    return diff == 0;
}

/* DES-CBC with IV = 0, in place. The session key is R2 for the Authentication2 response
 * and every secure frame (unofficial manual Table 7.4, §7.3.2). */
static void
    felica_std_des_cbc_zero_iv(const uint8_t* key, bool encrypt, uint8_t* data, size_t len) {
    mbedtls_des_context ctx;
    mbedtls_des_init(&ctx);
    if(encrypt) {
        mbedtls_des_setkey_enc(&ctx, key);
    } else {
        mbedtls_des_setkey_dec(&ctx, key);
    }
    uint8_t iv[FELICA_STD_DES_BLOCK_SIZE] = {0};
    mbedtls_des_crypt_cbc(
        &ctx, encrypt ? MBEDTLS_DES_ENCRYPT : MBEDTLS_DES_DECRYPT, len, iv, data, data);
    mbedtls_des_free(&ctx);
}

typedef struct {
    uint8_t group_idm_xor[8];
    uint8_t pcd_key[8];
    uint8_t picc_key[8];
} FelicaStandardMutualAuthKeys;

// Prepared key schedules for one 2-key EDE direction.
//
// Each felica_des_ecb_* call runs a full DES key schedule, which measures about 1.2x
// the cost of the block operation itself. A single EDE pass uses key1 twice, and
// Authentication 1 runs three EDE passes over only two distinct key pairs - that is
// nine schedules where four suffice, trimming roughly a fifth off the Auth1 crypto
// time. Modest on its own, but it is the only part of that path that was avoidable
// work rather than unavoidable DES.
typedef struct {
    mbedtls_des_context outer; // key1, applied first and last
    mbedtls_des_context inner; // key2, applied in the middle
} FelicaStandardEdeKeys;

static void felica_std_ede_keys_init(
    FelicaStandardEdeKeys* keys,
    const uint8_t* key1,
    const uint8_t* key2,
    bool encrypt) {
    mbedtls_des_init(&keys->outer);
    mbedtls_des_init(&keys->inner);
    if(encrypt) {
        mbedtls_des_setkey_enc(&keys->outer, key1);
        mbedtls_des_setkey_dec(&keys->inner, key2);
    } else {
        mbedtls_des_setkey_dec(&keys->outer, key1);
        mbedtls_des_setkey_enc(&keys->inner, key2);
    }
}

static void felica_std_ede_keys_free(FelicaStandardEdeKeys* keys) {
    mbedtls_des_free(&keys->outer);
    mbedtls_des_free(&keys->inner);
}

/** Runs one 2-key EDE pass with already prepared schedules. */
static void
    felica_std_ede_apply(const FelicaStandardEdeKeys* keys, const uint8_t* input, uint8_t* output) {
    uint8_t tmp1[8];
    uint8_t tmp2[8];
    mbedtls_des_crypt_ecb((mbedtls_des_context*)&keys->outer, input, tmp1);
    mbedtls_des_crypt_ecb((mbedtls_des_context*)&keys->inner, tmp1, tmp2);
    mbedtls_des_crypt_ecb((mbedtls_des_context*)&keys->outer, tmp2, output);
}

/** One-shot 2-key EDE decrypt, for the single pass in Authentication 2. */
static void felica_std_des2_ede_decrypt(
    const uint8_t* key1,
    const uint8_t* key2,
    const uint8_t* input,
    uint8_t* output) {
    FelicaStandardEdeKeys keys;
    felica_std_ede_keys_init(&keys, key1, key2, false);
    felica_std_ede_apply(&keys, input, output);
    felica_std_ede_keys_free(&keys);
}

static void felica_std_derive_mutual_auth_keys(
    const uint8_t* group_key,
    const uint8_t* user_key,
    const FelicaIDm* idm,
    FelicaStandardMutualAuthKeys* keys) {
    // Unofficial manual §7.1.3:
    //   L = Kgroup XOR IDm, alpha = DES_L(Kuser), beta = DES_alpha(L)
    // PCD cryptograms (1A/2B) use 2-key EDE (alpha, L), PICC cryptograms (1B/2A) use
    // 2-key EDE (L, beta).
    for(size_t i = 0; i < sizeof(keys->group_idm_xor); i++) {
        keys->group_idm_xor[i] = group_key[i] ^ idm->data[i];
    }
    felica_des_ecb_encrypt(keys->group_idm_xor, user_key, keys->pcd_key);
    felica_des_ecb_encrypt(keys->pcd_key, keys->group_idm_xor, keys->picc_key);
}

// MAC (unofficial manual §7.3.2): M0 = [LEN, code, 0, 0, 0, 0, 0, 0], Mi = DES_Bi(Mi-1)
// over the 8-byte blocks Bi of the padded plaintext, each used as the key. LEN is the
// length of the whole frame, MAC included.
static void felica_std_compute_mac(
    uint8_t pkt_len,
    uint8_t cmd_code,
    const uint8_t* data,
    size_t data_len,
    uint8_t* mac_out) {
    uint8_t acc[8] = {pkt_len, cmd_code, 0, 0, 0, 0, 0, 0};
    for(size_t i = 0; i + 8 <= data_len; i += 8) {
        uint8_t tmp[8];
        felica_des_ecb_encrypt(data + i, acc, tmp);
        memcpy(acc, tmp, 8);
    }
    memcpy(mac_out, acc, 8);
}

// ---------------------------------------------------------------------------
// Authentication1 (0x10)
// Request:  LEN 10 IDm(8) a(1) AreaCodeList(2a, LE) s(1) ServiceCodeList(2s, LE) 1A(8)
// Response: LEN 11 IDm(8) 1B(8) 2A(8)
// Unofficial manual Tables 7.1 and 7.3: the IDm is mandatory, and the response has no
// status flags, so every rejection is silence that leaves mode and session untouched.
// ---------------------------------------------------------------------------

#define FELICA_STD_AUTH1_LIST_MAX     (16U)
#define FELICA_STD_AUTH1_RESPONSE_LEN (FELICA_STD_FRAME_HEADER_SIZE + FELICA_STD_IDM_SIZE + 16U)

_Static_assert(
    FELICA_STD_AUTH1_LIST_MAX <= COUNT_OF(((FelicaListener*)NULL)->auth_area_codes) &&
        FELICA_STD_AUTH1_LIST_MAX <= COUNT_OF(((FelicaListener*)NULL)->auth_service_codes),
    "Authentication1 lists must fit the session storage");

static uint16_t felica_std_get_u16le(const uint8_t* data) {
    return (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
}

const FelicaArea* felica_std_find_area(const FelicaSystem* system, uint16_t code) {
    const uint32_t count = simple_array_get_count(system->areas);
    for(uint32_t i = 0; i < count; i++) {
        const FelicaArea* area = simple_array_cget(system->areas, i);
        if(area->code == code) return area;
    }
    return NULL;
}

/* A node whose key version is FFFF has no DES key: Request Service answers FFFF for it, and
 * a real card ignores any Authentication1 that needs it. Dumps keep FFFF for such nodes even
 * where a key value was filled in from elsewhere, so the version, not the key bytes,
 * decides. The System key starts every chain, so it is needed by every Authentication1. */
static bool felica_std_node_has_key(uint16_t key_version) {
    return key_version != FELICA_KEY_VERSION_UNKNOWN;
}

/* Area Code List rule from felica-rs area_list_well_formed: not empty, the first entry a
 * real Area, every later entry an Area or the System node. */
static bool felica_std_auth1_area_list_well_formed(
    const FelicaListener* instance,
    const FelicaSystem* system,
    const uint8_t* list,
    uint8_t count) {
    if(count == 0) {
        felica_log_error("Auth1 ignored: empty Area Code List");
        return false;
    }
    for(uint8_t i = 0; i < count; i++) {
        const uint16_t code = felica_std_get_u16le(list + 2U * i);
        // The System node may only extend a chain that starts at a real Area.
        if((code == FELICA_STD_SYSTEM_NODE_CODE) && (i != 0)) continue;
        const FelicaArea* area = felica_std_find_area(system, code);
        if(!area) {
            felica_log_error(
                "Auth1 ignored: Area Code List entry %u (%04X) is not an Area of System %u",
                i,
                code,
                instance->current_system_idx);
            return false;
        }
        if(!felica_std_node_has_key(area->key_version)) {
            felica_log_error(
                "Auth1 ignored: Area %04X has key version FFFF (no key)", (unsigned)code);
            return false;
        }
    }
    return true;
}

/* Service Code List rule from felica-rs service_list_well_formed and
 * resolve_service_list_node. An entry may name the System node (FFFF), a Service or an
 * Area; the System, Areas and authentication-required Services carry a key into the
 * chain, authentication-not-required Services only open their data to the session. All
 * key-bearing entries come first, and there must be at least one. */
static bool felica_std_auth1_service_list_well_formed(
    const FelicaListener* instance,
    const FelicaSystem* system,
    const uint8_t* list,
    uint8_t count) {
    bool has_key_bearing = false;
    bool seen_key_free = false;
    for(uint8_t i = 0; i < count; i++) {
        const uint16_t code = felica_std_get_u16le(list + 2U * i);
        bool key_bearing = true;
        // The key version of the node this entry folds in; key-free Services fold nothing.
        uint16_t key_version = system->key_version;
        if(code != FELICA_STD_SYSTEM_NODE_CODE) {
            const FelicaService* service = felica_std_find_service(system, code);
            const FelicaArea* area = service ? NULL : felica_std_find_area(system, code);
            if(service) {
                key_bearing = felica_service_attr_needs_auth(service->attr);
                key_version = service->key_version;
            } else if(area) {
                key_version = area->key_version;
            } else {
                felica_log_error(
                    "Auth1 ignored: Service Code List entry %u (%04X) names no node of System %u",
                    i,
                    code,
                    instance->current_system_idx);
                return false;
            }
        }
        if(key_bearing && !felica_std_node_has_key(key_version)) {
            felica_log_error(
                "Auth1 ignored: Service Code List entry %u (%04X) has key version FFFF (no key)",
                i,
                code);
            return false;
        }
        if(!key_bearing) {
            seen_key_free = true;
        } else if(seen_key_free) {
            felica_log_error(
                "Auth1 ignored: Service Code List entry %u (%04X) needs a key but follows "
                "an authentication-not-required Service",
                i,
                code);
            return false;
        } else {
            has_key_bearing = true;
        }
    }
    if(!has_key_bearing) {
        felica_log_error("Auth1 ignored: Service Code List names no key-bearing node");
    }
    return has_key_bearing;
}

FelicaError felica_listener_command_handler_auth1(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    const uint32_t start_cycles = felica_listener_cycles_now();

    const uint8_t* raw = (const uint8_t*)generic_request;
    const size_t packet_len = raw[0];

    // Table 7.1 layout: 2 + 8 + 1 + 2a + 1 + 2s + 8 <= LEN. Trailing bytes are ignored, as
    // on a real RC-S104 transit card.
    const size_t area_count_offset = FELICA_STD_FRAME_HEADER_SIZE + FELICA_STD_IDM_SIZE;
    if(packet_len <= area_count_offset) {
        felica_log_error(
            "Auth1 ignored: %u-byte frame has no Area Code List", (unsigned)packet_len);
        return FelicaErrorProtocol;
    }
    const uint8_t area_count = raw[area_count_offset];
    const uint8_t* area_list = raw + area_count_offset + 1;
    const size_t service_count_offset = area_count_offset + 1 + 2U * area_count;
    if(packet_len <= service_count_offset) {
        felica_log_error(
            "Auth1 ignored: %u-byte frame too short for %u Area Codes",
            (unsigned)packet_len,
            area_count);
        return FelicaErrorProtocol;
    }
    const uint8_t service_count = raw[service_count_offset];
    const uint8_t* service_list = raw + service_count_offset + 1;
    const size_t challenge_offset = service_count_offset + 1 + 2U * service_count;
    if(packet_len < challenge_offset + 8) {
        felica_log_error(
            "Auth1 ignored: LEN %u, expected %u for a=%u s=%u",
            (unsigned)packet_len,
            (unsigned)(challenge_offset + 8),
            area_count,
            service_count);
        return FelicaErrorProtocol;
    }
    const uint8_t* challenge_1a = raw + challenge_offset;

    if((area_count > FELICA_STD_AUTH1_LIST_MAX) || (service_count > FELICA_STD_AUTH1_LIST_MAX)) {
        felica_log_error(
            "Auth1 ignored: a=%u s=%u, at most %u of each are kept per session",
            area_count,
            service_count,
            FELICA_STD_AUTH1_LIST_MAX);
        return FelicaErrorProtocol;
    }

    // The dispatcher has already switched to the System this IDm names, so it has to be
    // the current one.
    const FelicaIDm current_idm = felica_listener_get_current_idm(instance);
    if(memcmp(raw + FELICA_STD_FRAME_HEADER_SIZE, current_idm.data, FELICA_STD_IDM_SIZE) != 0) {
        felica_log_error("Auth1 ignored: IDm is not the current System's");
        return FelicaErrorProtocol;
    }

    const FelicaSystem* system = felica_listener_get_current_system(instance);
    if(!system) {
        felica_log_error("Auth1 ignored: no System %u", instance->current_system_idx);
        return FelicaErrorProtocol;
    }

    if(!felica_std_node_has_key(system->key_version)) {
        felica_log_error(
            "Auth1 ignored: System %u has key version FFFF (no key)",
            instance->current_system_idx);
        return FelicaErrorProtocol;
    }
    if(!felica_std_auth1_area_list_well_formed(instance, system, area_list, area_count) ||
       !felica_std_auth1_service_list_well_formed(instance, system, service_list, service_count)) {
        return FelicaErrorProtocol;
    }

    // Accepted: from here on the previous session, in whatever mode, is replaced. The raw
    // Service Code List is kept because Secure Read/Write index into it (unofficial manual
    // Table 6.35, A3 "given at mutual authentication").
    for(uint8_t i = 0; i < area_count; i++) {
        instance->auth_area_codes[i] = felica_std_get_u16le(area_list + 2U * i);
    }
    instance->auth_area_count = area_count;
    for(uint8_t i = 0; i < service_count; i++) {
        instance->auth_service_codes[i] = felica_std_get_u16le(service_list + 2U * i);
    }
    instance->auth_service_count = service_count;
    instance->auth_system_idx = instance->current_system_idx;
    instance->auth_scheme = FELICA_LISTENER_AUTH_SCHEME_DES;
    instance->des_comm_counter = 0;

    // Unofficial manual §7.1.3: the group key folds the Area Code List, the user key the
    // Service Code List, both in request order.
    felica_des_derive_group_service_key(
        system, instance->auth_area_codes, area_count, instance->des_group_key);
    felica_des_derive_user_service_key(
        instance->des_group_key,
        system,
        instance->auth_service_codes,
        service_count,
        instance->des_user_key);

    FelicaStandardMutualAuthKeys mutual_auth_keys;
    felica_std_derive_mutual_auth_keys(
        instance->des_group_key, instance->des_user_key, &current_idm, &mutual_auth_keys);

    // Decrypt 1A with 2-key EDE (alpha, L) to recover R1.
    FelicaStandardEdeKeys pcd_ede;
    felica_std_ede_keys_init(
        &pcd_ede, mutual_auth_keys.pcd_key, mutual_auth_keys.group_idm_xor, false);
    felica_std_ede_apply(&pcd_ede, challenge_1a, instance->r1);
    felica_std_ede_keys_free(&pcd_ede);

    // 1B and 2A share the PICC-side key pair (L, beta), so its schedules are built once.
    FelicaStandardEdeKeys picc_ede;
    felica_std_ede_keys_init(
        &picc_ede, mutual_auth_keys.group_idm_xor, mutual_auth_keys.picc_key, true);

    uint8_t resp[FELICA_STD_AUTH1_RESPONSE_LEN];
    resp[0] = FELICA_STD_AUTH1_RESPONSE_LEN;
    resp[1] = FELICA_CMD_AUTHENTICATION1_RESP;
    memcpy(resp + FELICA_STD_FRAME_HEADER_SIZE, current_idm.data, FELICA_STD_IDM_SIZE);
    uint8_t* challenge_1b = resp + FELICA_STD_FRAME_HEADER_SIZE + FELICA_STD_IDM_SIZE;
    uint8_t* challenge_2a = challenge_1b + 8;

    // Encrypt R1 with 2-key EDE (L, beta) -> 1B.
    felica_std_ede_apply(&picc_ede, instance->r1, challenge_1b);

    // Take the pre-generated R2 and encrypt it with the same PICC-side keys -> 2A.
    // The hardware RNG is never touched here: furi_hal_random_fill_buf() spins on a
    // semaphore shared with the radio core, which can stall for an unbounded time in
    // the middle of the exchange. R2 is drawn ahead of time and replenished after the
    // response has gone out.
    memcpy(instance->r2, instance->r2_next, sizeof(instance->r2));
    felica_std_ede_apply(&picc_ede, instance->r2, challenge_2a);
    felica_std_ede_keys_free(&picc_ede);

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, resp, sizeof(resp));
    const FelicaError error = felica_listener_frame_exchange(instance, instance->tx_buffer);
    const uint32_t elapsed_us = felica_listener_elapsed_us(start_cycles);

    // Everything below runs in the slack after the response is on the wire, where it
    // no longer counts against the reader's Auth1 timeout. The request buffer is only
    // reset once this handler returns, so raw/challenge_1a are still valid here.
    //
    // Authentication1 succeeds in any mode and lands in Mode 1 (unofficial manual §5 (3),
    // felica-rs Table 4-1). The mode change touches the ST25R3916 over SPI to turn the
    // automatic SENSF_RES off, so it waits until the response is out too.
    felica_listener_set_mode(instance, FELICA_LISTENER_MODE_1);

    FURI_LOG_D(TAG, "Auth1 answered in %lu us", elapsed_us);
    felica_log_event("Auth1 answered in %lu us", elapsed_us);
    felica_listener_log_hex("Auth1 rx", raw, packet_len);
    felica_listener_log_hex("Auth1 1A (raw)", challenge_1a, 8);
    felica_listener_log_hex("Auth1 R1 (decrypted)", instance->r1, 8);
    felica_listener_log_hex("Auth1 R2 (generated)", instance->r2, 8);
    felica_listener_refill_r2(instance);

    return error;
}

// ---------------------------------------------------------------------------
// Authentication2 (0x12)
// Request:  LEN 12 IDm(8) 2B(8)
// Response: LEN 13 E_R2(TN(2) TID(6) IDi(8) PMi(8) MAC(8))
// Unofficial manual Tables 7.2, 7.4 and 7.5: the IDm is mandatory in the request, the
// response carries none and is DES-CBC encrypted with R2 from its second byte on.
// ---------------------------------------------------------------------------

#define FELICA_STD_AUTH2_REQUEST_LEN (FELICA_STD_FRAME_HEADER_SIZE + FELICA_STD_IDM_SIZE + 8U)
#define FELICA_STD_AUTH2_PLAIN_LEN   (FELICA_STD_SECURE_HEADER_SIZE + 16U)
#define FELICA_STD_AUTH2_RESPONSE_LEN \
    (FELICA_STD_FRAME_HEADER_SIZE + FELICA_STD_AUTH2_PLAIN_LEN + FELICA_STD_MAC_SIZE)

FelicaError felica_listener_command_handler_auth2(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    const uint8_t* raw = (const uint8_t*)generic_request;
    const size_t packet_len = raw[0];
    if(packet_len < FELICA_STD_AUTH2_REQUEST_LEN) {
        felica_log_error(
            "Auth2 ignored: LEN %u, expected at least %u",
            (unsigned)packet_len,
            (unsigned)FELICA_STD_AUTH2_REQUEST_LEN);
        return FelicaErrorProtocol;
    }

    // Authentication2 runs in Mode 1 (1 -> 2) and again in Mode 2 (2 -> 2), and only
    // after an Authentication1 on this System (unofficial manual §5 (4); felica-rs Table
    // 4-1). The dispatcher gates the mode already; these checks are cheap insurance.
    const uint8_t mode = instance->mode;
    if((mode != FELICA_LISTENER_MODE_1) && (mode != FELICA_LISTENER_MODE_2)) {
        felica_log_error("Auth2 ignored in Mode %u", mode);
        return FelicaErrorProtocol;
    }
    if(instance->auth_scheme != FELICA_LISTENER_AUTH_SCHEME_DES) {
        // The session was opened with Authentication1 v2: it only takes the AES commands.
        felica_log_error("Auth2 ignored: the session is not a DES one");
        return FelicaErrorProtocol;
    }
    if(instance->auth_system_idx != instance->current_system_idx) {
        felica_log_error(
            "Auth2 ignored: Auth1 ran on System %u, current System is %u",
            instance->auth_system_idx,
            instance->current_system_idx);
        return FelicaErrorProtocol;
    }
    const FelicaIDm current_idm = felica_listener_get_current_idm(instance);
    if(memcmp(raw + FELICA_STD_FRAME_HEADER_SIZE, current_idm.data, FELICA_STD_IDM_SIZE) != 0) {
        felica_log_error("Auth2 ignored: IDm is not the current System's");
        return FelicaErrorProtocol;
    }
    const FelicaSystem* system = felica_listener_get_current_system(instance);
    if(!system) return FelicaErrorProtocol;

    // 2B = EDE_(alpha, L)(R2): the reader proves it derived the same keys.
    const uint8_t* challenge_2b = raw + FELICA_STD_FRAME_HEADER_SIZE + FELICA_STD_IDM_SIZE;
    FelicaStandardMutualAuthKeys mutual_auth_keys;
    felica_std_derive_mutual_auth_keys(
        instance->des_group_key, instance->des_user_key, &current_idm, &mutual_auth_keys);
    uint8_t recv_r2[8];
    felica_std_des2_ede_decrypt(
        mutual_auth_keys.pcd_key, mutual_auth_keys.group_idm_xor, challenge_2b, recv_r2);
    if(!felica_std_ct_equal(recv_r2, instance->r2, sizeof(recv_r2))) {
        // Mode and session stay as they were: a wrong 2B is just ignored.
        felica_log_error("Auth2 ignored: 2B does not decrypt to R2");
        felica_listener_log_hex("Auth2 2B (raw)", challenge_2b, 8);
        felica_listener_log_hex("Auth2 R2 (decrypted)", recv_r2, 8);
        felica_listener_log_hex("Auth2 R2 (expected)", instance->r2, 8);
        return FelicaErrorProtocol;
    }

    // Transaction number. The first Authentication2 after Authentication1 starts at 0. A
    // repeat in Mode 2 re-establishes the same session (R1 and R2 are unchanged), so it
    // carries the counter over instead of rewinding it - rewinding would make every
    // secure frame already seen acceptable again (felica-rs handle_authentication2). It
    // reports the last TN the card put on the wire, the previous response's TN + 1, and
    // leaves the acceptance threshold where it was.
    uint16_t tn = 0;
    if(mode == FELICA_LISTENER_MODE_2 && instance->des_comm_counter != 0) {
        tn = (uint16_t)(instance->des_comm_counter + 1U);
    }

    uint8_t resp[FELICA_STD_AUTH2_RESPONSE_LEN];
    resp[0] = FELICA_STD_AUTH2_RESPONSE_LEN;
    resp[1] = FELICA_CMD_AUTHENTICATION2_RESP;
    uint8_t* plain = resp + FELICA_STD_FRAME_HEADER_SIZE;
    plain[0] = (uint8_t)(tn & 0xFF);
    plain[1] = (uint8_t)(tn >> 8);
    memcpy(
        plain + FELICA_STD_TN_SIZE,
        instance->r1 + FELICA_STD_TID_OFFSET_IN_R1,
        FELICA_STD_TID_SIZE);
    memcpy(plain + FELICA_STD_SECURE_HEADER_SIZE, system->idi, 8);
    memcpy(plain + FELICA_STD_SECURE_HEADER_SIZE + 8, system->pmi, 8);
    // The 24-byte plaintext is block aligned, so no padding precedes the MAC (Table 7.5:
    // MAC over the preceding 24 bytes; 34 = 2 + 24 + 8).
    felica_std_compute_mac(
        FELICA_STD_AUTH2_RESPONSE_LEN,
        FELICA_CMD_AUTHENTICATION2_RESP,
        plain,
        FELICA_STD_AUTH2_PLAIN_LEN,
        plain + FELICA_STD_AUTH2_PLAIN_LEN);
    felica_std_des_cbc_zero_iv(
        instance->r2, true, plain, FELICA_STD_AUTH2_PLAIN_LEN + FELICA_STD_MAC_SIZE);

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, resp, sizeof(resp));
    const FelicaError error = felica_listener_frame_exchange(instance, instance->tx_buffer);

    // After the response: Mode 2 (unofficial manual §5 (4)).
    felica_listener_set_mode(instance, FELICA_LISTENER_MODE_2);
    felica_log_event("Auth2 accepted in Mode %u, TN %u", mode, tn);
    felica_listener_log_hex("Auth2 rx", raw, packet_len);

    return error;
}

// ---------------------------------------------------------------------------
// Secure messaging shared by Read (0x14) and Write (0x16)
// Frame: LEN code E_R2(P' || MAC), P = TN(2, LE) || TID(6) || payload, no IDm
// (unofficial manual §7.3.2).
// ---------------------------------------------------------------------------

typedef struct {
    uint16_t tn;
    const uint8_t* payload; // after TN || TID, padding included
    size_t payload_len;
} FelicaStdSecureCommand;

/* Decrypts a secure command into `plain` (FELICA_STD_SECURE_BODY_MAX bytes) and checks
 * MAC, TID and TN. Every failure is silence: the frame is not authentic, or it replays
 * an earlier one. */
static bool felica_std_secure_open(
    const FelicaListener* instance,
    const uint8_t* raw,
    uint8_t* plain,
    FelicaStdSecureCommand* command) {
    const uint8_t pkt_len = raw[0];
    const uint8_t code = raw[1];

    // At least one block of P' and the MAC, both whole DES blocks.
    if((pkt_len <
        FELICA_STD_FRAME_HEADER_SIZE + FELICA_STD_DES_BLOCK_SIZE + FELICA_STD_MAC_SIZE) ||
       ((pkt_len - FELICA_STD_FRAME_HEADER_SIZE) % FELICA_STD_DES_BLOCK_SIZE != 0)) {
        felica_log_error("Secure %02X ignored: LEN %u is not 2 + 8k, k >= 2", code, pkt_len);
        return false;
    }
    const size_t body_len = pkt_len - FELICA_STD_FRAME_HEADER_SIZE;
    furi_assert(body_len <= FELICA_STD_SECURE_BODY_MAX);
    memcpy(plain, raw + FELICA_STD_FRAME_HEADER_SIZE, body_len);
    felica_std_des_cbc_zero_iv(instance->r2, false, plain, body_len);

    const size_t mac_data_len = body_len - FELICA_STD_MAC_SIZE;
    uint8_t expected_mac[FELICA_STD_MAC_SIZE];
    felica_std_compute_mac(pkt_len, code, plain, mac_data_len, expected_mac);
    if(!felica_std_ct_equal(expected_mac, plain + mac_data_len, FELICA_STD_MAC_SIZE)) {
        felica_log_error("Secure %02X ignored: MAC mismatch", code);
        felica_listener_log_hex("Secure MAC (got)", plain + mac_data_len, FELICA_STD_MAC_SIZE);
        felica_listener_log_hex("Secure MAC (expected)", expected_mac, FELICA_STD_MAC_SIZE);
        return false;
    }

    if(memcmp(
           plain + FELICA_STD_TN_SIZE,
           instance->r1 + FELICA_STD_TID_OFFSET_IN_R1,
           FELICA_STD_TID_SIZE) != 0) {
        felica_log_error("Secure %02X ignored: TID is not R1[2..7]", code);
        felica_listener_log_hex(
            "Secure TID (got)", plain + FELICA_STD_TN_SIZE, FELICA_STD_TID_SIZE);
        return false;
    }

    // "TN単調増加" is all the unofficial manual §7.3.2 fixes. Any TN above the last
    // accepted command's is taken, since readers disagree on whether the response TN
    // (command TN + 1) consumes a value; one value is kept back for that response, so
    // the session ends at 0xFFFE and needs a new Authentication1.
    const uint16_t tn = felica_std_get_u16le(plain);
    if((tn <= instance->des_comm_counter) || (tn == UINT16_MAX)) {
        felica_log_error(
            "Secure %02X ignored: TN %u, must be above %u and below 65535",
            code,
            tn,
            instance->des_comm_counter);
        return false;
    }

    command->tn = tn;
    command->payload = plain + FELICA_STD_SECURE_HEADER_SIZE;
    command->payload_len = mac_data_len - FELICA_STD_SECURE_HEADER_SIZE;
    return true;
}

/* The sender pads P to a block boundary "by any method" (unofficial manual §7.3.2), and
 * the MAC already vouches for those bytes, so only their amount is checked: what is left
 * after the payload has to be a padding of 0 to 8 bytes. */
static bool felica_std_secure_padding_ok(uint8_t code, size_t payload_len, size_t unpadded_len) {
    if((unpadded_len <= payload_len) &&
       (payload_len - unpadded_len <= FELICA_STD_DES_BLOCK_SIZE)) {
        return true;
    }
    felica_log_error(
        "Secure %02X ignored: %u payload bytes for %u bytes of content",
        code,
        (unsigned)payload_len,
        (unsigned)unpadded_len);
    return false;
}

/* Seals and sends a secure response. `frame` holds `payload_len` bytes of response
 * payload at FELICA_STD_FRAME_HEADER_SIZE + FELICA_STD_SECURE_HEADER_SIZE and has room
 * for the padding and the MAC behind it. The response is always PKCS#5 padded. */
static FelicaError felica_std_secure_respond(
    FelicaListener* instance,
    uint8_t* frame,
    size_t frame_size,
    uint8_t response_code,
    uint16_t tn,
    size_t payload_len) {
    uint8_t* plain = frame + FELICA_STD_FRAME_HEADER_SIZE;
    plain[0] = (uint8_t)(tn & 0xFF);
    plain[1] = (uint8_t)(tn >> 8);
    memcpy(
        plain + FELICA_STD_TN_SIZE,
        instance->r1 + FELICA_STD_TID_OFFSET_IN_R1,
        FELICA_STD_TID_SIZE);

    const size_t plain_len = FELICA_STD_SECURE_HEADER_SIZE + payload_len;
    const uint8_t pad =
        (uint8_t)(FELICA_STD_DES_BLOCK_SIZE - plain_len % FELICA_STD_DES_BLOCK_SIZE);
    const size_t padded_len = plain_len + pad;
    const size_t frame_len = FELICA_STD_FRAME_HEADER_SIZE + padded_len + FELICA_STD_MAC_SIZE;
    furi_check(frame_len <= frame_size && frame_len <= UINT8_MAX);
    memset(plain + plain_len, pad, pad);

    frame[0] = (uint8_t)frame_len;
    frame[1] = response_code;
    felica_std_compute_mac(frame[0], response_code, plain, padded_len, plain + padded_len);
    felica_std_des_cbc_zero_iv(instance->r2, true, plain, padded_len + FELICA_STD_MAC_SIZE);

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, frame, frame_len);
    return felica_listener_frame_exchange(instance, instance->tx_buffer);
}

// ---------------------------------------------------------------------------
// Secure Read (0x14), unofficial manual Tables 7.12 and 7.13
// Payload:  n(1) BlockList(2n..3n)
// Response: SF1 SF2 [n(1) BlockData(16n) only when SF1 = 00]
// The order field of each element indexes the Authentication1 Service Code List.
// ---------------------------------------------------------------------------
FelicaError felica_listener_command_handler_secure_read(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    // Read runs in Mode 2 only (unofficial manual §5 (5)); the dispatcher gates it too.
    // In Mode 2 of an AES session a real AES card stays silent and keeps the session.
    if(instance->mode != FELICA_LISTENER_MODE_2) return FelicaErrorProtocol;
    if(instance->auth_scheme != FELICA_LISTENER_AUTH_SCHEME_DES) return FelicaErrorProtocol;

    const uint8_t* raw = (const uint8_t*)generic_request;
    uint8_t plain[FELICA_STD_SECURE_BODY_MAX];
    FelicaStdSecureCommand command;
    if(!felica_std_secure_open(instance, raw, plain, &command)) return FelicaErrorProtocol;
    if(command.payload_len < 1) {
        felica_log_error("Secure Read ignored: no Block count");
        return FelicaErrorProtocol;
    }

    uint8_t frame[FELICA_STD_SECURE_FRAME_MAX(
        FELICA_STD_SECURE_HEADER_SIZE + FELICA_STD_SECURE_READ_RESPONSE_PAYLOAD_MAX)];
    uint8_t* response = frame + FELICA_STD_FRAME_HEADER_SIZE + FELICA_STD_SECURE_HEADER_SIZE;
    uint8_t sf1 = FELICA_STD_SF1_LIST_INDEPENDENT;
    uint8_t sf2 = 0xA2;
    bool read_ok = false;

    const uint8_t block_count = command.payload[0];
    if((block_count != 0) && (block_count <= FELICA_STANDARD_SECURE_READ_BLOCK_MAX)) {
        FelicaStandardBlockListElement block_list[FELICA_STANDARD_SECURE_READ_BLOCK_MAX];
        size_t block_list_size = 0;
        if(!felica_std_parse_block_list(
               command.payload + 1,
               command.payload_len - 1,
               block_count,
               block_list,
               COUNT_OF(block_list),
               &block_list_size)) {
            felica_log_error(
                "Secure Read ignored: Block List shorter than %u elements", block_count);
            return FelicaErrorProtocol;
        }
        if(!felica_std_secure_padding_ok(
               FELICA_CMD_READ, command.payload_len, 1 + block_list_size)) {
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
            FelicaStdAccessSecure,
            response + 3,
            &sf1,
            &sf2);
    }
    // Block count 0 or above the product maximum: a well-formed frame with an out-of-range
    // count, answered with FF/A2 (unofficial manual Table 6.35).

    response[0] = sf1;
    response[1] = sf2;
    size_t response_len = 2;
    if(read_ok) {
        response[2] = block_count;
        response_len += 1 + (size_t)block_count * FELICA_DATA_BLOCK_SIZE;
    }

    // The frame is authentic and well-formed, so its TN is spent whatever the outcome.
    instance->des_comm_counter = command.tn;
    const FelicaError error = felica_std_secure_respond(
        instance,
        frame,
        sizeof(frame),
        FELICA_CMD_READ_RESP,
        (uint16_t)(command.tn + 1U),
        response_len);

    felica_listener_log_hex(
        "Secure Read rx (decrypted)", plain, FELICA_STD_SECURE_HEADER_SIZE + command.payload_len);
    if(!read_ok) {
        felica_log_event("Secure Read answered SF1=%02X SF2=%02X", sf1, sf2);
    }
    return error;
}

// ---------------------------------------------------------------------------
// Secure Write (0x16), unofficial manual Tables 7.14 and 7.15
// Payload:  n(1) BlockList(2n..3n) BlockData(16n)
// Response: SF1 SF2
// The order field of each element indexes the Authentication1 Service Code List.
// ---------------------------------------------------------------------------
FelicaError felica_listener_command_handler_secure_write(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    // Write runs in Mode 2 only (unofficial manual §5 (5)); the dispatcher gates it too.
    if(instance->mode != FELICA_LISTENER_MODE_2) return FelicaErrorProtocol;
    if(instance->auth_scheme != FELICA_LISTENER_AUTH_SCHEME_DES) return FelicaErrorProtocol;

    const uint8_t* raw = (const uint8_t*)generic_request;
    uint8_t plain[FELICA_STD_SECURE_BODY_MAX];
    FelicaStdSecureCommand command;
    if(!felica_std_secure_open(instance, raw, plain, &command)) return FelicaErrorProtocol;
    if(command.payload_len < 1) {
        felica_log_error("Secure Write ignored: no Block count");
        return FelicaErrorProtocol;
    }

    uint8_t sf1 = FELICA_STD_SF1_LIST_INDEPENDENT;
    uint8_t sf2 = 0xA2;

    const uint8_t block_count = command.payload[0];
    if((block_count != 0) && (block_count <= FELICA_STANDARD_SECURE_WRITE_BLOCK_MAX)) {
        FelicaStandardBlockListElement block_list[FELICA_STANDARD_SECURE_WRITE_BLOCK_MAX];
        size_t block_list_size = 0;
        if(!felica_std_parse_block_list(
               command.payload + 1,
               command.payload_len - 1,
               block_count,
               block_list,
               COUNT_OF(block_list),
               &block_list_size)) {
            felica_log_error(
                "Secure Write ignored: Block List shorter than %u elements", block_count);
            return FelicaErrorProtocol;
        }
        const size_t block_data_offset = 1 + block_list_size;
        const size_t block_data_size = (size_t)block_count * FELICA_DATA_BLOCK_SIZE;
        if(!felica_std_secure_padding_ok(
               FELICA_CMD_WRITE, command.payload_len, block_data_offset + block_data_size)) {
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
            command.payload + block_data_offset,
            FelicaStdAccessSecure,
            &sf1,
            &sf2);
    }
    // Block count 0 or above the product maximum: answered with FF/A2 (Table 6.35).

    uint8_t frame[FELICA_STD_SECURE_FRAME_MAX(
        FELICA_STD_SECURE_HEADER_SIZE + FELICA_STD_SECURE_WRITE_RESPONSE_PAYLOAD_SIZE)];
    uint8_t* response = frame + FELICA_STD_FRAME_HEADER_SIZE + FELICA_STD_SECURE_HEADER_SIZE;
    response[0] = sf1;
    response[1] = sf2;

    // The frame is authentic and well-formed, so its TN is spent whatever the outcome.
    instance->des_comm_counter = command.tn;
    const FelicaError error = felica_std_secure_respond(
        instance,
        frame,
        sizeof(frame),
        FELICA_CMD_WRITE_RESP,
        (uint16_t)(command.tn + 1U),
        FELICA_STD_SECURE_WRITE_RESPONSE_PAYLOAD_SIZE);

    felica_listener_log_hex(
        "Secure Write rx (decrypted)", plain, FELICA_STD_SECURE_HEADER_SIZE + command.payload_len);
    if(sf1 != 0x00) {
        felica_log_event("Secure Write answered SF1=%02X SF2=%02X", sf1, sf2);
    }
    return error;
}
