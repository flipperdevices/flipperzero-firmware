#pragma once
#include <toolbox/protocols/protocol.h>

#define NEDAP_BLOCK_BYTE_SIZE (8)
#define NEDAP_FRAME_BYTE_SIZE (16)
#define NEDAP_DATA_OFFSET     (1)
#define NEDAP_DATA_SIZE       (NEDAP_DATA_OFFSET + NEDAP_FRAME_BYTE_SIZE)

static inline size_t protocol_nedap_get_frame_size(const uint8_t* data) {
    return data[0] == NEDAP_BLOCK_BYTE_SIZE || data[0] == NEDAP_FRAME_BYTE_SIZE ? data[0] : 0;
}

extern const ProtocolBase protocol_nedap;
