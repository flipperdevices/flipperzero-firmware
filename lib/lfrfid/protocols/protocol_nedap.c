// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) Proxmark3 contributors.

#include "protocol_nedap.h"
#include "lfrfid_protocols.h"
#include <bit_lib/bit_lib.h>
#include <furi.h>

#define NEDAP_ENCODED_BIT_SIZE  (NEDAP_FRAME_BYTE_SIZE * 8)
#define NEDAP_PAYLOAD_BYTE_SIZE (5)

#define NEDAP_SHORT_TIME   (256)
#define NEDAP_LONG_TIME    (512)
#define NEDAP_JITTER_TIME  (120)
#define NEDAP_T5577_CONFIG (0x907F0002) // RF/64, inverted biphase, extended mode.

typedef struct {
    uint8_t data[NEDAP_DATA_SIZE];
    uint8_t encoded_data[NEDAP_FRAME_BYTE_SIZE];
    size_t encoded_bit_size;
    size_t encoded_index;
    uint16_t encoded_bit_count;
    bool decoder_last_short;
    bool encoder_last_short;
    bool last_level;
} ProtocolNedap;

typedef struct {
    uint32_t card_number;
    uint16_t customer_code;
    uint8_t subtype;
    bool six_digits;
} ProtocolNedapFields;

static void* protocol_nedap_alloc(void) {
    return calloc(1, sizeof(ProtocolNedap));
}

static void protocol_nedap_free(ProtocolNedap* protocol) {
    free(protocol);
}

static uint8_t* protocol_nedap_get_data(ProtocolNedap* protocol) {
    return protocol->data;
}

static uint16_t
    protocol_nedap_unpack(const uint8_t* data, uint8_t payload[NEDAP_PAYLOAD_BYTE_SIZE]) {
    bit_lib_copy_bits(payload, 0, 24, data, 7);
    payload[3] = (bit_lib_get_bits(data, 35, 4) << 4) | bit_lib_get_bits(data, 43, 4);
    payload[4] = (bit_lib_get_bits(data, 51, 4) << 4) | bit_lib_get_bits(data, 59, 4);
    return (bit_lib_get_bits(data, 31, 4) << 12) | (bit_lib_get_bits(data, 39, 4) << 8) |
           (bit_lib_get_bits(data, 47, 4) << 4) | bit_lib_get_bits(data, 55, 4);
}

static uint16_t
    protocol_nedap_unpack_extended(const uint8_t* data, uint8_t payload[NEDAP_PAYLOAD_BYTE_SIZE]) {
    for(size_t i = 0; i < NEDAP_PAYLOAD_BYTE_SIZE; i++) {
        payload[i] = bit_lib_get_bits(data, 1 + 9 * i, 8);
    }
    return (bit_lib_get_bits(data, 47, 7) << 9) | bit_lib_get_bits_16(data, 55, 9);
}

static bool protocol_nedap_crc_valid(const uint8_t* data, bool extended) {
    uint8_t payload[NEDAP_PAYLOAD_BYTE_SIZE];
    uint16_t checksum = extended ? protocol_nedap_unpack_extended(data, payload) :
                                   protocol_nedap_unpack(data, payload);
    return checksum == bit_lib_crc16(payload, sizeof(payload), 0x1021, 0, false, false, 0);
}

static bool protocol_nedap_get_fields(const uint8_t* data, ProtocolNedapFields* fields) {
    static const uint8_t digit_table[16] = {
        8, 2, 1, 0xFF, 4, 5, 0xFF, 0xFF, 0, 9, 6, 0xFF, 3, 7, 0xFF, 0xFF};
    uint8_t payload[NEDAP_PAYLOAD_BYTE_SIZE];
    protocol_nedap_unpack(data, payload);
    fields->subtype = payload[0] & 0x0F;
    fields->six_digits = (fields->subtype >= 8) && (fields->subtype <= 11);
    fields->customer_code = (payload[1] << 4) | (payload[2] >> 4);
    if(fields->six_digits) {
        fields->customer_code = ((fields->customer_code >> 4) & 0xF0) |
                                (fields->customer_code & 0x0F);
    }

    uint8_t digit_indices[] = {
        digit_table[payload[1] & 0x0F],
        digit_table[payload[2] & 0x0F],
        digit_table[payload[3] >> 4],
        digit_table[payload[3] & 0x0F],
        digit_table[payload[4] >> 4],
        digit_table[payload[4] & 0x0F],
    };
    size_t first_digit = fields->six_digits ? 0 : 1;
    fields->card_number = 0;
    for(size_t i = first_digit; i < COUNT_OF(digit_indices); i++) {
        if(digit_indices[i] == 0xFF) return false;
        uint8_t digit = (i == first_digit) ?
                            (digit_indices[i] + 13 - (fields->customer_code & 7)) % 10 :
                            (digit_indices[i] + 9 - digit_indices[i - 1]) % 10;
        fields->card_number = fields->card_number * 10 + digit;
    }
    return true;
}

static bool protocol_nedap_get_extended_card_number(const uint8_t* data, uint32_t* card_number) {
    uint8_t payload[NEDAP_PAYLOAD_BYTE_SIZE];
    protocol_nedap_unpack_extended(data, payload);
    const uint8_t bcd_data[] = {payload[2], payload[1], payload[0]};
    bool is_bcd;
    *card_number = (uint32_t)bit_lib_bytes_to_num_bcd(bcd_data, sizeof(bcd_data), &is_bcd);
    return is_bcd;
}

static bool protocol_nedap_validate(const uint8_t* data, size_t frame_size) {
    if(frame_size != NEDAP_BLOCK_BYTE_SIZE && frame_size != NEDAP_FRAME_BYTE_SIZE) return false;
    if(bit_lib_get_bits_16(data, 0, 11) != 0x7FC) return false;
    uint32_t parity = bit_lib_get_bits_32(data, 0, 32) ^ bit_lib_get_bits_32(data, 32, 32);
    if(bit_lib_get_bit_count(parity) & 1) return false;
    if(!protocol_nedap_crc_valid(data, false)) return false;

    ProtocolNedapFields fields;
    if(!protocol_nedap_get_fields(data, &fields)) return false;
    if(frame_size == NEDAP_FRAME_BYTE_SIZE) {
        const uint8_t* extended_data = data + NEDAP_BLOCK_BYTE_SIZE;
        for(size_t i = 0; i < NEDAP_PAYLOAD_BYTE_SIZE; i++) {
            if(bit_lib_get_bit(extended_data, 9 * i)) return false;
        }
        if(bit_lib_get_bit(extended_data, 45) || bit_lib_get_bit(extended_data, 46) ||
           bit_lib_get_bit(extended_data, 54)) {
            return false;
        }
        if(!protocol_nedap_crc_valid(extended_data, true)) return false;
        uint32_t card_number;
        if(!protocol_nedap_get_extended_card_number(extended_data, &card_number)) return false;
        if(!fields.six_digits && card_number > 99999) return false;
    }
    return true;
}

static void protocol_nedap_decoder_start(ProtocolNedap* protocol) {
    memset(protocol->encoded_data, 0, sizeof(protocol->encoded_data));
    protocol->encoded_bit_count = 0;
    protocol->decoder_last_short = false;
}

static bool protocol_nedap_decoder_feed(ProtocolNedap* protocol, bool level, uint32_t duration) {
    UNUSED(level);
    bool pushed = false;
    bool bit = false;

    // Two half-bit pulses encode 0; a whole-bit pulse encodes 1.
    if(duration >= NEDAP_SHORT_TIME - NEDAP_JITTER_TIME &&
       duration <= NEDAP_SHORT_TIME + NEDAP_JITTER_TIME) {
        if(protocol->decoder_last_short) {
            pushed = true;
            protocol->decoder_last_short = false;
        } else {
            protocol->decoder_last_short = true;
        }
    } else if(
        duration >= NEDAP_LONG_TIME - NEDAP_JITTER_TIME &&
        duration <= NEDAP_LONG_TIME + NEDAP_JITTER_TIME) {
        if(!protocol->decoder_last_short) {
            pushed = true;
            bit = true;
        } else {
            protocol_nedap_decoder_start(protocol);
        }
    } else {
        protocol_nedap_decoder_start(protocol);
    }

    if(pushed) {
        bit_lib_push_bit(protocol->encoded_data, sizeof(protocol->encoded_data), bit);
        if(protocol->encoded_bit_count < NEDAP_ENCODED_BIT_SIZE) protocol->encoded_bit_count++;
        if(protocol->encoded_bit_count == NEDAP_ENCODED_BIT_SIZE) {
            size_t frame_size = NEDAP_FRAME_BYTE_SIZE;
            if(memcmp(
                   protocol->encoded_data,
                   protocol->encoded_data + NEDAP_BLOCK_BYTE_SIZE,
                   NEDAP_BLOCK_BYTE_SIZE) == 0) {
                frame_size = NEDAP_BLOCK_BYTE_SIZE;
            }
            if(protocol_nedap_validate(protocol->encoded_data, frame_size)) {
                memset(protocol->data, 0, sizeof(protocol->data));
                protocol->data[0] = (uint8_t)frame_size;
                memcpy(protocol->data + NEDAP_DATA_OFFSET, protocol->encoded_data, frame_size);
                return true;
            }
        }
    }
    return false;
}

static bool protocol_nedap_encoder_start(ProtocolNedap* protocol) {
    size_t frame_size = protocol_nedap_get_frame_size(protocol->data);
    if(frame_size == 0) return false;
    protocol->encoded_bit_size = frame_size * 8;
    protocol->encoded_index = 0;
    protocol->encoder_last_short = false;
    protocol->last_level = false;
    return true;
}

static LevelDuration protocol_nedap_encoder_yield(ProtocolNedap* protocol) {
    bool bit = bit_lib_get_bit(protocol->data + NEDAP_DATA_OFFSET, protocol->encoded_index);
    uint32_t duration = NEDAP_LONG_TIME / 8;
    protocol->last_level = !protocol->last_level;
    if(bit) {
        bit_lib_increment_index(protocol->encoded_index, protocol->encoded_bit_size);
    } else {
        duration = NEDAP_SHORT_TIME / 8;
        if(protocol->encoder_last_short) {
            bit_lib_increment_index(protocol->encoded_index, protocol->encoded_bit_size);
            protocol->encoder_last_short = false;
        } else {
            protocol->encoder_last_short = true;
        }
    }
    return level_duration_make(protocol->last_level, duration);
}

static void protocol_nedap_render_brief_data(ProtocolNedap* protocol, FuriString* result) {
    ProtocolNedapFields fields;
    const uint8_t* frame_data = protocol->data + NEDAP_DATA_OFFSET;
    size_t frame_size = protocol_nedap_get_frame_size(protocol->data);
    bool fields_valid = protocol_nedap_get_fields(frame_data, &fields) &&
                        protocol_nedap_validate(frame_data, frame_size);
    furi_string_printf(
        result,
        "Type: %u\nCustomer: %u (0x%0*X)\nCard number: ",
        fields.subtype,
        fields.customer_code,
        fields.six_digits ? 2 : 3,
        fields.customer_code);
    if(fields_valid) {
        furi_string_cat_printf(
            result, "%0*lu", fields.six_digits ? 6 : 5, (unsigned long)fields.card_number);
    } else {
        furi_string_cat(result, "invalid");
    }
}

static void protocol_nedap_render_data(ProtocolNedap* protocol, FuriString* result) {
    ProtocolNedapFields fields;
    const uint8_t* frame_data = protocol->data + NEDAP_DATA_OFFSET;
    size_t frame_size = protocol_nedap_get_frame_size(protocol->data);
    bool fields_valid = protocol_nedap_get_fields(frame_data, &fields);
    furi_string_reset(result);
    for(size_t offset = 0; offset < frame_size; offset += NEDAP_BLOCK_BYTE_SIZE) {
        const uint8_t* data = frame_data + offset;
        uint32_t card_number = fields.card_number;
        bool card_number_valid =
            offset ? protocol_nedap_get_extended_card_number(data, &card_number) : fields_valid;
        furi_string_cat_printf(
            result,
            "%sID%u: %016llX\nCN:",
            offset ? "\n" : "",
            (unsigned)(offset / NEDAP_BLOCK_BYTE_SIZE + 1),
            (unsigned long long)bit_lib_bytes_to_num_be(data, NEDAP_BLOCK_BYTE_SIZE));
        if(card_number_valid) {
            furi_string_cat_printf(
                result, "%0*lu", fields.six_digits ? 6 : 5, (unsigned long)card_number);
        } else {
            furi_string_cat(result, "invalid");
        }
        furi_string_cat_printf(
            result, " CRC:%s", protocol_nedap_crc_valid(data, offset != 0) ? "OK" : "invalid");
    }
    if(!protocol_nedap_validate(frame_data, frame_size)) {
        furi_string_cat(result, "\nInvalid frame");
    }
}

static bool protocol_nedap_write_data(ProtocolNedap* protocol, void* data) {
    LFRFIDWriteRequest* request = data;
    const uint8_t* frame_data = protocol->data + NEDAP_DATA_OFFSET;
    size_t frame_size = protocol_nedap_get_frame_size(protocol->data);
    if(request->write_type != LFRFIDWriteTypeT5577) return false;
    if(!protocol_nedap_validate(frame_data, frame_size)) return false;
    memset(&request->t5577, 0, sizeof(request->t5577));
    size_t block_count = frame_size / 4;
    request->t5577.block[0] = NEDAP_T5577_CONFIG | (block_count << LFRFID_T5577_MAXBLOCK_SHIFT);
    for(size_t i = 0; i < block_count; i++) {
        request->t5577.block[i + 1] = bit_lib_get_bits_32(frame_data, i * 32, 32);
    }
    request->t5577.blocks_to_write = block_count + 1;
    return true;
}

const ProtocolBase protocol_nedap = {
    .name = "XS",
    .manufacturer = "Nedap",
    .data_size = NEDAP_DATA_SIZE,
    .features = LFRFIDFeatureASK,
    .validate_count = 3,
    .alloc = protocol_nedap_alloc,
    .free = (ProtocolFree)protocol_nedap_free,
    .get_data = (ProtocolGetData)protocol_nedap_get_data,
    .decoder =
        {
            .start = (ProtocolDecoderStart)protocol_nedap_decoder_start,
            .feed = (ProtocolDecoderFeed)protocol_nedap_decoder_feed,
        },
    .encoder =
        {
            .start = (ProtocolEncoderStart)protocol_nedap_encoder_start,
            .yield = (ProtocolEncoderYield)protocol_nedap_encoder_yield,
        },
    .render_data = (ProtocolRenderData)protocol_nedap_render_data,
    .render_brief_data = (ProtocolRenderData)protocol_nedap_render_brief_data,
    .write_data = (ProtocolWriteData)protocol_nedap_write_data,
};
