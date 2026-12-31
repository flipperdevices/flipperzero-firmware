#include "legic_prime_poller_i.h"
#include "legic_prime_prng.h"
#include "legic_prime_crc.h"

#include <furi.h>
#include <lib/bit_lib/bit_lib.h>

#define TAG "LegicPrimePoller"

static LegicPrimeError legic_prime_poller_map_nfc_error(NfcError err) {
    switch(err) {
    case NfcErrorNone:
        return LegicPrimeErrorNone;
    case NfcErrorTimeout:
        return LegicPrimeErrorTimeout;
    default:
        return LegicPrimeErrorCommunication;
    }
}

// Failed reads allowed per byte and session (CRC errors or disagreeing
// reads).  Each resumed session starts afresh, so a byte that ran out of
// attempts is not lost for good; the resume limit bounds the total.
#define LEGIC_PRIME_READ_ATTEMPTS          (6U)
// A read session is a single poller step, and nfc_poller_stop() waits for
// the step to end: a session stops after this many exchanges (~1.7 s) and
// the read continues in the next one.
#define LEGIC_PRIME_READ_SESSION_EXCHANGES (640U)

static uint8_t legic_prime_type_code(LegicPrimeType type) {
    return legic_prime_get_protocol_params(type)->type_code;
}

static uint8_t legic_prime_ack_code(LegicPrimeType type) {
    return legic_prime_get_protocol_params(type)->ack_code;
}

static void legic_prime_poller_set_type(LegicPrimePoller* instance, LegicPrimeType type) {
    legic_prime_set_type(instance->data, type);
    instance->cmd_size_bits = legic_prime_get_protocol_params(type)->cmd_size_bits;
}

static bool legic_prime_type_from_code(uint8_t code, LegicPrimeType* type) {
    for(LegicPrimeType t = 0; t < LegicPrimeTypeNum; t++) {
        if(legic_prime_type_code(t) == code) {
            *type = t;
            return true;
        }
    }
    return false;
}

// The next `bits` keystream bits, LSB first.
static uint32_t legic_prime_poller_keystream(uint8_t bits) {
    uint32_t ks = 0;
    for(uint8_t i = 0; i < bits; i++) {
        ks |= (uint32_t)legic_prime_prng_get_bit() << i;
        legic_prime_prng_forward(1);
    }
    return ks;
}

void legic_prime_poller_build(
    LegicPrimeExchange* ex,
    uint32_t value,
    uint8_t bits,
    uint8_t pre_steps,
    uint8_t rx_bits) {
    legic_prime_prng_forward(pre_steps);
    ex->tx = (value & ((1UL << bits) - 1)) ^ legic_prime_poller_keystream(bits);
    ex->tx_bits = bits;
    ex->rx_bits = rx_bits;
    ex->ks = 0;
    if(rx_bits) {
        legic_prime_prng_forward(LEGIC_PRIME_REPLY_STEPS);
        ex->ks = legic_prime_poller_keystream(rx_bits);
    }
}

void legic_prime_poller_build_iv(LegicPrimeExchange* ex, uint8_t iv) {
    ex->tx = iv;
    ex->tx_bits = LEGIC_PRIME_IV_BITS;
    ex->rx_bits = LEGIC_PRIME_TYPE_BITS;
    legic_prime_prng_init(iv);
    legic_prime_prng_forward(LEGIC_PRIME_REPLY_STEPS);
    ex->ks = legic_prime_poller_keystream(LEGIC_PRIME_TYPE_BITS);
}

static void legic_prime_poller_queue(
    LegicPrimePoller* instance,
    const LegicPrimeExchange* first,
    const LegicPrimeExchange* second) {
    uint8_t a[sizeof(first->tx)];
    uint8_t b[sizeof(first->tx)];
    bit_lib_num_to_bytes_le(first->tx, sizeof(a), a);
    if(second) bit_lib_num_to_bytes_le(second->tx, sizeof(b), b);
    nfc_legic_poller_set_next(
        instance->nfc, a, first->tx_bits, second ? b : NULL, second ? second->tx_bits : 0);
}

static void legic_prime_poller_load_tx(LegicPrimePoller* instance, const LegicPrimeExchange* ex) {
    uint8_t bytes[sizeof(ex->tx)];
    bit_lib_num_to_bytes_le(ex->tx, sizeof(bytes), bytes);
    bit_buffer_copy_bits(instance->tx_buffer, bytes, ex->tx_bits);
}

// The replies exchange() decodes: the type reply and a READ's.
_Static_assert(
    LEGIC_PRIME_TYPE_BITS <= 32U && LEGIC_PRIME_READ_REPLY_BITS <= 32U,
    "replies are decoded into a uint32_t");

// Send ex and decode its reply.  A queued ex that the HAL already sent
// (claim) is only claimed: its reply is on the way.
static LegicPrimeError legic_prime_poller_exchange(
    LegicPrimePoller* instance,
    const LegicPrimeExchange* ex,
    bool claim,
    uint32_t* reply) {
    // reply, ex->ks and the decode below are 32 bits wide.  The HAL allows up
    // to 64 bits for the write ACK window, which write_exchange() decodes itself.
    furi_check(ex->rx_bits <= 32U);
    legic_prime_poller_load_tx(instance, ex);
    nfc_legic_poller_set_rx_bits(instance->nfc, ex->rx_bits);
    if(claim) nfc_legic_poller_claim_next(instance->nfc);

    NfcError nerr = nfc_poller_trx(
        instance->nfc,
        instance->tx_buffer,
        instance->rx_buffer,
        claim ? LEGIC_PRIME_READ_FWT_FC : LEGIC_PRIME_FWT_FC);
    if(nerr != NfcErrorNone) return legic_prime_poller_map_nfc_error(nerr);

    // Bits the tag didn't send read as 0.
    const size_t bits = MIN(bit_buffer_get_size(instance->rx_buffer), (size_t)ex->rx_bits);
    const uint64_t raw =
        bit_lib_bytes_to_num_le(bit_buffer_get_data(instance->rx_buffer), (bits + 7) / 8);
    *reply = (uint32_t)(raw & ((1ULL << bits) - 1)) ^ ex->ks;
    return LegicPrimeErrorNone;
}

LegicPrimeError legic_prime_poller_setup(LegicPrimePoller* instance, uint8_t iv) {
    furi_assert(instance);

    // Hold the carrier briefly to power the tag (Proxmark uses ~5 ms).
    furi_delay_ms(5);
    // Nothing of an earlier session may go out behind the type reply.
    nfc_legic_poller_cancel_next(instance->nfc);

    LegicPrimeExchange iv_ex;
    legic_prime_poller_build_iv(&iv_ex, iv);
    uint32_t reply = 0;
    LegicPrimeError ret = legic_prime_poller_exchange(instance, &iv_ex, false, &reply);
    // No reply to the IV at all: no tag in the field, as ISO14443-3A takes an
    // unanswered REQA.  A session's own handshake (start_session) keeps
    // Timeout: this handshake found a card before it.
    if(ret == LegicPrimeErrorTimeout) return LegicPrimeErrorNotPresent;
    if(ret != LegicPrimeErrorNone) return ret;

    LegicPrimeType type;
    if(!legic_prime_type_from_code(reply & LEGIC_PRIME_TYPE_MASK, &type)) {
        FURI_LOG_D(TAG, "Unknown LEGIC type byte: 0x%02lX", reply & LEGIC_PRIME_TYPE_MASK);
        return LegicPrimeErrorUnknownType;
    }
    legic_prime_poller_set_type(instance, type);
    instance->iv = iv;
    return LegicPrimeErrorNone;
}

// A session's handshake answered with another card type than detection
// found.  The type codes differ by one bit, so detection may have misread
// it: until a session confirmed the UID, the next session uses this type.
// After that the UID reads prove the stored type and this handshake was
// misread.
static void legic_prime_poller_retype(LegicPrimePoller* instance, uint8_t code) {
    LegicPrimeType type;
    if(instance->uid_known || !legic_prime_type_from_code(code, &type)) return;
    legic_prime_poller_set_type(instance, type);
    // Bytes read with the misread type are no use for the new one.
    if(instance->state == LegicPrimePollerStateRead) legic_prime_poller_read_reset(instance);
}

// READ of byte `addr`; its 12-bit reply (data | CRC-4 << 8) is decoded with ex.
static void legic_prime_poller_build_read(
    LegicPrimePoller* instance,
    LegicPrimeExchange* ex,
    uint16_t addr,
    uint8_t pre_steps) {
    legic_prime_poller_build(
        ex, (addr << 1) | 1u, instance->cmd_size_bits, pre_steps, LEGIC_PRIME_READ_REPLY_BITS);
    ex->addr = addr;
}

static bool legic_prime_poller_read_crc_ok(
    const LegicPrimePoller* instance,
    const LegicPrimeExchange* ex,
    uint32_t reply) {
    return ((reply >> 8) & 0x0F) ==
           legic_prime_crc4((ex->addr << 1) | 1u, instance->cmd_size_bits, reply & 0xFF);
}

typedef enum {
    LegicPrimePollerReadFirst, // the byte's first read: kept
    LegicPrimePollerReadAgreed, // agrees with the kept read: the byte is confirmed
    LegicPrimePollerReadDisagreed, // differs from the kept read and replaces it
    LegicPrimePollerReadSilent, // a silent reply that confirms nothing: not kept
} LegicPrimePollerRead;

// A reply received without a single '1' bit: the tag sent no subcarrier.
// That is a reply that is 0x000 on air (plaintext == keystream), which the
// HAL completes as zero bits, but just as well a reply that never came (a
// card at the edge of the field), and both decode to the keystream.
static bool legic_prime_poller_reply_silent(const LegicPrimeExchange* ex, uint32_t reply) {
    return reply == ex->ks;
}

// A 4-bit CRC passes 1 in 16 misdecoded replies, so a byte is only accepted
// once two CRC-valid reads agree.  Records one such read of a byte that is
// not confirmed yet, in its progress flags and its kept value.  A silent
// read may confirm a byte that a received reply read before, but is never
// kept itself: a session reads a short range at the same keystream positions
// every time, so two lost replies to the same byte would decode to the same
// keystream and confirm a value the tag never sent.
static LegicPrimePollerRead
    legic_prime_poller_record_read(uint8_t* progress, uint8_t* kept, uint8_t value, bool silent) {
    if(!(*progress & LEGIC_PRIME_POLLER_SEEN)) {
        if(silent) return LegicPrimePollerReadSilent;
        *progress |= LEGIC_PRIME_POLLER_SEEN;
        *kept = value;
        return LegicPrimePollerReadFirst;
    }
    if(*kept == value) {
        *progress |= LEGIC_PRIME_POLLER_DONE;
        return LegicPrimePollerReadAgreed;
    }
    if(silent) return LegicPrimePollerReadSilent;
    *kept = value;
    return LegicPrimePollerReadDisagreed;
}

/*
 * Every session reads the UID (bytes 0-3) first and compares it with the
 * first session's, so that a card swapped in during a field reset neither
 * gets the rest of a write nor completes another card's dump.  Each byte
 * needs two agreeing reads: a session always starts at the same keystream
 * position, and a reply that misdecodes there would otherwise fail (or fool)
 * the check every time.
 */
#define LEGIC_PRIME_UID_MAX_READS (16U)

// The UID byte after `after` that is not confirmed yet, `after` itself last.
static bool
    legic_prime_poller_next_uid_byte(const uint8_t* progress, uint16_t after, uint16_t* addr) {
    for(uint16_t i = 1; i <= LEGIC_PRIME_UID_SIZE; i++) {
        const uint16_t a = (after + i) % LEGIC_PRIME_UID_SIZE;
        if(!(progress[a] & LEGIC_PRIME_POLLER_DONE)) {
            *addr = a;
            return true;
        }
    }
    return false;
}

// On entry *cur is the READ of byte 0, sent behind the handshake's ACK.
// Returns with *cur, a READ of a UID byte, sent but not claimed and nothing
// queued behind it: the caller queues its next frame, then claims *cur.
static LegicPrimeError
    legic_prime_poller_confirm_uid(LegicPrimePoller* instance, LegicPrimeExchange* cur) {
    uint8_t uid[LEGIC_PRIME_UID_SIZE];
    uint8_t progress[LEGIC_PRIME_UID_SIZE] = {0};
    for(size_t reads = 0;; reads++) {
        if(!nfc_legic_poller_next_sent(instance->nfc)) return LegicPrimeErrorTimeout;
        uint16_t addr;
        if(!legic_prime_poller_next_uid_byte(progress, cur->addr, &addr)) break;
        if(reads == LEGIC_PRIME_UID_MAX_READS) return LegicPrimeErrorUidUnconfirmed;

        LegicPrimeExchange next;
        legic_prime_poller_build_read(instance, &next, addr, LEGIC_PRIME_STEPS_AFTER_REPLY);
        legic_prime_poller_queue(instance, &next, NULL);

        uint32_t reply = 0;
        const LegicPrimeError ret = legic_prime_poller_exchange(instance, cur, true, &reply);
        if(ret != LegicPrimeErrorNone) return ret;
        if(legic_prime_poller_read_crc_ok(instance, cur, reply)) {
            legic_prime_poller_record_read(
                &progress[cur->addr],
                &uid[cur->addr],
                reply & 0xFF,
                legic_prime_poller_reply_silent(cur, reply));
        }
        *cur = next;
    }

    if(!instance->uid_known) {
        memcpy(instance->uid, uid, sizeof(uid));
        instance->uid_known = true;
    } else if(memcmp(instance->uid, uid, sizeof(uid)) != 0) {
        return LegicPrimeErrorWrongCard;
    }
    return LegicPrimeErrorNone;
}

// Starts a session from a fresh field: the handshake, with the ACK and the
// first UID READ chained behind the type reply, then the UID check.  Returns
// as legic_prime_poller_confirm_uid() does.
static LegicPrimeError
    legic_prime_poller_start_session(LegicPrimePoller* instance, LegicPrimeExchange* cur) {
    // Hold the carrier briefly to power the tag, as for the detection.
    furi_delay_ms(5);
    // A frame the previous session left queued or unclaimed would go out
    // behind the type reply on that session's keystream.
    nfc_legic_poller_cancel_next(instance->nfc);

    const LegicPrimeType type = instance->data->type;
    LegicPrimeExchange iv_ex, ack;
    legic_prime_poller_build_iv(&iv_ex, instance->iv);
    legic_prime_poller_build(
        &ack, legic_prime_ack_code(type), LEGIC_PRIME_ACK_BITS, LEGIC_PRIME_STEPS_AFTER_REPLY, 0);
    legic_prime_poller_build_read(instance, cur, 0, LEGIC_PRIME_STEPS_AFTER_READER_ACK);
    legic_prime_poller_queue(instance, &ack, cur);

    uint32_t reply = 0;
    LegicPrimeError ret = legic_prime_poller_exchange(instance, &iv_ex, false, &reply);
    if(ret != LegicPrimeErrorNone) return ret;
    if((reply & LEGIC_PRIME_TYPE_MASK) != legic_prime_type_code(type)) {
        // ACK and READ were built for the stored type: end the session.
        legic_prime_poller_retype(instance, reply & LEGIC_PRIME_TYPE_MASK);
        return LegicPrimeErrorUnknownType;
    }
    return legic_prime_poller_confirm_uid(instance, cur);
}

/*
 * Write: like Proxmark3 armsrc/legicrf.c write_byte.  The frame is the
 * address with bit 0 clear, the data byte and a CRC-4 over both.  The tag
 * answers with a single unencrypted '1' bit ~3.6 ms later; the reader listens
 * for 60 bit periods (6 ms) after the usual 330 µs.
 *
 * Bytes go from the last to the first, as Proxmark3 writes them (only then
 * is the DCF writable), and several in one session: the HAL sends the next
 * WRITE 240 µs after the measured end of the tag's ACK.  That frame has to
 * be built before the ACK comes, and its keystream depends on the bit window
 * k of the ACK: the tag steps k + 6 times between one WRITE and the next
 * (Proxmark3's reader steps 3 after its frame, once per window it samples
 * and 2 before the next frame; its legicrfsim.c ACKs in window 33).  The
 * window is predicted from the previous ACK and the HAL drops the frame if
 * the ACK comes in another one; the session then ends and the next one uses
 * the measured window.
 *
 * In legicrfsim.c's model the tag has stepped W / 21 times (rounded down)
 * by the end of an ACK that starts W chips after the WRITE, while the HAL
 * rounds the window to the nearest (W - 70) / 21.  So k + 6 is one step too
 * many for an ACK that starts 7 to 10.5 chips (33-50 µs) before the window
 * start it rounds to, and the HAL gate can't see it, as the window matches:
 * such a tag would get every chained WRITE garbled.  Most fail their CRC-4
 * and the write goes on one byte per session until the session cap ends it
 * (after 40 bytes for a write of up to 256); one in 16 passes it, and the
 * tag writes a stray byte to the garbled address and ACKs.  The sim
 * (W = 758, 5 chips before window 33) is clear of it, and so is the MIM256
 * on the bench, which takes chained WRITEs (nfc_test.c
 * legic_prime_write_chain_steps_test).
 *
 * The window only matters for that chained frame's keystream, which the HAL
 * gate covers.  An ACK in another window than predicted still acknowledges
 * the WRITE: the tag only ACKs a WRITE whose CRC-4 matched, and the window
 * is the time it took to program the byte.  Proxmark3's rx_ack() takes the
 * ACK from any window too.  Rejecting it would write the byte again, which
 * on the DCF (the tag only lets it decrease) could report a failure after
 * the first WRITE succeeded.
 */
#define LEGIC_PRIME_WRITE_ACK_WINDOW_BITS (60U)
#define LEGIC_PRIME_WRITE_FWT_FC          (95000U) // ≈ 7 ms
// A write session is a single poller step too: it stops after this many
// bytes (~1.3 s), with no WRITE queued behind the last one, and the write
// continues in the next session.
#define LEGIC_PRIME_WRITE_SESSION_BYTES   (256U)

// A clean read takes one session per LEGIC_PRIME_READ_SESSION_EXCHANGES / 2
// bytes (two agreeing reads each): 1 for a MIM22 or MIM256, 4 for a MIM1024
// on the Proxmark3 sim.  A clean write takes one per
// LEGIC_PRIME_WRITE_SESSION_BYTES.  The cap is 32 times the clean session
// count (rounded up, at least 1) plus one resume budget for a stall at the
// start.  A read or write that progresses more slowly still completes if it
// averages at least 1/32 of a clean session's progress (10 bytes per
// session for a 320-byte read, 8 for a 256-byte write); a slower one can
// end at the cap, with its last session's error or, if that session had
// none, WrongCrc for a read and Timeout for a write.  The slowest the bench
// logged, 25-31 sessions for a 40 B write at a mistuned gap, is inside it.
// The NFC app's read scene starts over on a failure, so this is a
// backstop, not a tuning knob.
#define LEGIC_PRIME_SESSIONS_FACTOR (32U)
#define LEGIC_PRIME_SESSIONS_EXTRA  (8U)

uint16_t legic_prime_poller_max_sessions(LegicPrimePollerMode mode, uint16_t size) {
    const uint32_t per_session = mode == LegicPrimePollerModeRead ?
                                     LEGIC_PRIME_READ_SESSION_EXCHANGES / 2 :
                                     LEGIC_PRIME_WRITE_SESSION_BYTES;
    const uint32_t clean = MAX((size + per_session - 1) / per_session, 1U);
    return LEGIC_PRIME_SESSIONS_FACTOR * clean + LEGIC_PRIME_SESSIONS_EXTRA;
}

uint32_t legic_prime_poller_write_frame(uint16_t addr, uint8_t value, uint8_t cmd_bits) {
    const uint32_t cmd = (uint32_t)addr << 1;
    const uint8_t crc = legic_prime_crc4(cmd, cmd_bits, value);
    return cmd | ((uint32_t)value << cmd_bits) | ((uint32_t)crc << (cmd_bits + 8));
}

// Build the WRITE of the byte that comes after `done` written bytes.
static void legic_prime_poller_build_write(
    LegicPrimePoller* instance,
    LegicPrimeExchange* ex,
    uint16_t done,
    uint8_t pre_steps) {
    const uint16_t addr = instance->write_offset + instance->write_size - 1 - done;
    const uint8_t cmd_bits = instance->cmd_size_bits;
    const uint32_t frame = legic_prime_poller_write_frame(
        addr, instance->write_data[addr - instance->write_offset], cmd_bits);
    legic_prime_poller_build(ex, frame, LEGIC_PRIME_WRITE_FRAME_BITS(cmd_bits), pre_steps, 0);
    ex->addr = addr;
}

// Claim ex (already sent) and wait for the tag's ACK; returns its bit window.
static LegicPrimeError legic_prime_poller_write_exchange(
    LegicPrimePoller* instance,
    const LegicPrimeExchange* ex,
    uint8_t next_window,
    uint8_t* ack_window) {
    legic_prime_poller_load_tx(instance, ex);
    nfc_legic_poller_set_rx_bits(instance->nfc, LEGIC_PRIME_WRITE_ACK_WINDOW_BITS);
    nfc_legic_poller_set_rx_ack(instance->nfc, next_window);
    nfc_legic_poller_claim_next(instance->nfc);
    NfcError nerr = nfc_poller_trx(
        instance->nfc, instance->tx_buffer, instance->rx_buffer, LEGIC_PRIME_WRITE_FWT_FC);
    if(nerr == NfcErrorTimeout) return LegicPrimeErrorNoAck;
    if(nerr != NfcErrorNone) return legic_prime_poller_map_nfc_error(nerr);

    const size_t rx_bits = bit_buffer_get_size(instance->rx_buffer);
    for(size_t i = 0; i < rx_bits; i++) {
        if((bit_buffer_get_byte(instance->rx_buffer, i / 8) >> (i % 8)) & 1u) {
            *ack_window = i;
            return LegicPrimeErrorNone;
        }
    }
    return LegicPrimeErrorNoAck;
}

LegicPrimeError legic_prime_poller_write_session(LegicPrimePoller* instance) {
    furi_assert(instance);
    furi_assert(instance->write_pos < instance->write_size);
    furi_check(instance->cmd_size_bits);

    LegicPrimeExchange cur, next;
    LegicPrimeError ret = legic_prime_poller_start_session(instance, &cur);
    if(ret != LegicPrimeErrorNone) return ret;
    // Only now, with the type confirmed by this handshake: one misread type
    // reply, at detection or here, must not fail an in-range write.
    if(!legic_prime_is_writable(
           legic_prime_get_mem_size(instance->data->type),
           instance->write_offset,
           instance->write_size)) {
        return LegicPrimeErrorReadOnly;
    }

    // The first WRITE follows the reply to the last UID READ.
    legic_prime_poller_build_write(
        instance, &next, instance->write_pos, LEGIC_PRIME_STEPS_AFTER_REPLY);
    legic_prime_poller_queue(instance, &next, NULL);
    uint32_t reply = 0;
    ret = legic_prime_poller_exchange(instance, &cur, true, &reply);
    if(ret != LegicPrimeErrorNone) {
        // A queued frame only leaves behind a reply (or the silent window of
        // one that is 0x000 on air), so a Timeout leaves it unsent; the HAL
        // knows either way.
        if(nfc_legic_poller_next_sent(instance->nfc)) instance->write_unacked = true;
        return ret;
    }
    cur = next;
    if(!nfc_legic_poller_next_sent(instance->nfc)) return LegicPrimeErrorTimeout;

    for(uint16_t session_bytes = 1;; session_bytes++) {
        const uint16_t done = instance->write_pos;
        const bool have_next = done + 1 < instance->write_size &&
                               session_bytes < LEGIC_PRIME_WRITE_SESSION_BYTES;
        const uint8_t predicted = instance->write_ack_window;
        if(have_next) {
            legic_prime_poller_build_write(
                instance, &next, done + 1, legic_prime_poller_write_chain_steps(predicted));
            legic_prime_poller_queue(instance, &next, NULL);
        }

        uint8_t window = 0;
        ret = legic_prime_poller_write_exchange(instance, &cur, predicted, &window);
        if(ret != LegicPrimeErrorNone) {
            // cur went out (next_sent() said so before it was claimed) and no
            // ACK was decoded: the byte at write_pos may hold either value.
            instance->write_unacked = true;
            // Whatever the error, the HAL may have sent the chained WRITE as
            // well (on f7: a reception its gate placed in the predicted window
            // that decoded to no '1' bit), and then that byte is in doubt too.
            // The flag can't name a second byte; the session ends here, so
            // log it.
            if(have_next && nfc_legic_poller_next_sent(instance->nfc)) {
                FURI_LOG_W(
                    TAG,
                    "WRITE of byte %u went out behind the missing ACK of byte %u",
                    (unsigned)next.addr,
                    (unsigned)cur.addr);
            }
            return ret;
        }
        // Acknowledged: no doubt about this byte any more.
        instance->write_unacked = false;
        instance->data->data[cur.addr] = instance->write_data[cur.addr - instance->write_offset];
        instance->write_pos = done + 1;
        if(!have_next || !nfc_legic_poller_next_sent(instance->nfc)) {
            // The last byte, the session's last, or the ACK came in another
            // window than predicted (or the frame would have been late): a
            // new session continues, predicting the window of this ACK.
            instance->write_ack_window = window;
            return LegicPrimeErrorNone;
        }
        cur = next;
    }
}

// Not confirmed yet, and attempts left in this session.
static bool legic_prime_poller_is_pending(const LegicPrimePoller* instance, uint16_t addr) {
    const uint8_t progress = instance->progress[addr];
    return !(progress & LEGIC_PRIME_POLLER_DONE) &&
           progress / LEGIC_PRIME_POLLER_ATTEMPT < LEGIC_PRIME_READ_ATTEMPTS;
}

// Next address of the range to read after `after` (in the range), cycling,
// `after` itself last.
static bool
    legic_prime_poller_next_addr(LegicPrimePoller* instance, uint16_t after, uint16_t* addr) {
    const uint16_t start = instance->read_start;
    const uint16_t end = instance->read_end;
    uint16_t a = after;
    for(uint16_t i = start; i < end; i++) {
        if(++a == end) a = start;
        if(legic_prime_poller_is_pending(instance, a)) {
            *addr = a;
            return true;
        }
    }
    return false;
}

void legic_prime_poller_read_reset(LegicPrimePoller* instance) {
    furi_assert(instance);
    furi_assert(instance->progress);

    const uint16_t size = legic_prime_get_mem_size(instance->data->type);
    if(instance->read_size) {
        instance->read_start = MIN(instance->read_offset, size);
        instance->read_end = MIN((uint32_t)instance->read_start + instance->read_size, size);
    } else {
        instance->read_start = 0;
        instance->read_end = size;
    }
    memset(instance->progress, 0, LEGIC_PRIME_MEM_MAX);
    // Outside the range only the UID gets filled in.
    memset(instance->data->data, 0, sizeof(instance->data->data));
    instance->done_count = 0;
    // The first read goes to the start of the range.
    instance->read_cursor = instance->read_end - 1;
    instance->uid_known = false;
}

/*
 * One read session, mirroring Proxmark armsrc/legicrf.c but pipelined: the
 * ACK and the first READ go out chained behind the type reply, and every
 * further READ is queued before the previous reply is decoded, so each frame
 * follows the tag's reply by 260 µs (Proxmark3: 220 µs) as real tags require.
 *
 * Every session starts at the same keystream position, so a session goes on
 * from where the previous one stopped: the read that confirms a byte doesn't
 * repeat the keystream of the read before it.
 */
LegicPrimeError legic_prime_poller_read(LegicPrimePoller* instance) {
    furi_assert(instance);
    furi_assert(instance->progress);
    furi_check(instance->cmd_size_bits);

    uint8_t* progress = instance->progress;
    uint8_t* data = instance->data->data;
    // Failed reads only count within a session.
    for(uint16_t a = instance->read_start; a < instance->read_end; a++) {
        progress[a] &= LEGIC_PRIME_POLLER_DONE | LEGIC_PRIME_POLLER_SEEN;
    }

    LegicPrimeExchange cur, next;
    LegicPrimeError ret = legic_prime_poller_start_session(instance, &cur);
    if(ret == LegicPrimeErrorWrongCard) {
        // What was read so far is another card's: read this one from scratch.
        legic_prime_poller_read_reset(instance);
    }
    if(ret != LegicPrimeErrorNone) return ret;
    // The UID check confirmed bytes 0-3, two agreeing reads each.  They are
    // marked done outside the range too: the first claim below is a UID READ.
    for(uint16_t a = 0; a < LEGIC_PRIME_UID_SIZE; a++) {
        if(progress[a] & LEGIC_PRIME_POLLER_DONE) continue;
        progress[a] = LEGIC_PRIME_POLLER_DONE | LEGIC_PRIME_POLLER_SEEN;
        data[a] = instance->uid[a];
        if(a >= instance->read_start && a < instance->read_end) instance->done_count++;
    }

    const uint16_t size = instance->read_end - instance->read_start;
    const uint16_t done_start = instance->done_count;
    // A byte read earlier came up again with a valid CRC: the session could
    // confirm bytes.
    bool confirmable = false;
    // A byte passed its CRC for the first time.
    bool fresh = false;
    const uint32_t budget_max =
        MIN(size * LEGIC_PRIME_READ_ATTEMPTS + 16U, LEGIC_PRIME_READ_SESSION_EXCHANGES);
    uint32_t reply = 0;
    // The first claim is the last UID READ, a byte that is confirmed already.
    for(uint32_t budget = budget_max; budget; budget--) {
        if(!nfc_legic_poller_next_sent(instance->nfc)) return LegicPrimeErrorTimeout;

        uint16_t next_addr;
        const bool have_next =
            legic_prime_poller_next_addr(instance, instance->read_cursor, &next_addr);
        if(have_next) {
            legic_prime_poller_build_read(
                instance, &next, next_addr, LEGIC_PRIME_STEPS_AFTER_REPLY);
            legic_prime_poller_queue(instance, &next, NULL);
            instance->read_cursor = next_addr;
        }

        ret = legic_prime_poller_exchange(instance, &cur, true, &reply);
        if(ret != LegicPrimeErrorNone) return ret;

        uint8_t* byte_progress = &progress[cur.addr];
        if(!(*byte_progress & LEGIC_PRIME_POLLER_DONE)) {
            if(!legic_prime_poller_read_crc_ok(instance, &cur, reply)) {
                // No logging here: the next frame is already on air.
                *byte_progress += LEGIC_PRIME_POLLER_ATTEMPT;
            } else {
                const LegicPrimePollerRead read = legic_prime_poller_record_read(
                    byte_progress,
                    &data[cur.addr],
                    reply & 0xFF,
                    legic_prime_poller_reply_silent(&cur, reply));
                // A byte read earlier came up again with a valid CRC.
                confirmable |= read == LegicPrimePollerReadAgreed ||
                               read == LegicPrimePollerReadDisagreed;
                if(read == LegicPrimePollerReadFirst) {
                    fresh = true;
                } else if(read == LegicPrimePollerReadAgreed) {
                    instance->done_count++;
                } else {
                    // Disagreed, or a silent read that confirmed nothing.
                    *byte_progress += LEGIC_PRIME_POLLER_ATTEMPT;
                }
            }
        }

        if(instance->done_count == size) return LegicPrimeErrorNone;
        // Every byte left failed LEGIC_PRIME_READ_ATTEMPTS times.
        if(!have_next) return LegicPrimeErrorWrongCrc;
        cur = next;
    }

    // Running out of budget is no failure by itself: a MIM1024's first
    // session reads each byte once, so its progress is new bytes, not
    // confirmed ones.  It is one if nothing was confirmed although bytes came
    // up again with a valid CRC, or if no new byte passed its CRC either.  A
    // re-read that fails its CRC says no more than a new read that fails it.
    return instance->done_count == done_start && (confirmable || !fresh) ?
               LegicPrimeErrorWrongCrc :
               LegicPrimeErrorNone;
}
