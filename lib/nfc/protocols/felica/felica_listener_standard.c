#include "felica_listener_standard_i.h"

#include <nfc/helpers/felica_crc.h>
#include <nfc/helpers/felica_log.h>

#define TAG "FelicaListenerStd"

/* Status Flag 2. 01/02: JIS X 6319-4:2026 Table 11. Ax: FeliCa card-specific codes,
 * FeliCa Card User's Manual (unofficial edition) Table 6.35. */
#define FELICA_STD_SF2_PURSE_RANGE     (0x01U)
#define FELICA_STD_SF2_CASHBACK_RANGE  (0x02U)
#define FELICA_STD_SF2_SERVICE_COUNT   (0xA1U)
#define FELICA_STD_SF2_BLOCK_COUNT     (0xA2U)
#define FELICA_STD_SF2_SERVICE_ORDER   (0xA3U)
#define FELICA_STD_SF2_ACCESS_DENIED   (0xA5U)
#define FELICA_STD_SF2_NO_SERVICE      (0xA6U)
#define FELICA_STD_SF2_ACCESS_MODE     (0xA7U)
#define FELICA_STD_SF2_BLOCK_NUMBER    (0xA8U)
#define FELICA_STD_SF2_KEY_CHANGE      (0xAAU)
#define FELICA_STD_SF2_CYCLIC_OVERFLOW (0xAFU)

/* FelicaPublicBlock.block_idx is 8 bits wide, so no Service can hold more Blocks. */
#define FELICA_STD_BLOCKS_PER_SERVICE_MAX (UINT8_MAX + 1U)

// Returns the currently selected System (instance->current_system_idx), or NULL if
// there is none - callers must not assume System 0 is the active one, since Polling
// with a specific System Code can switch this mid-session.
const FelicaSystem* felica_listener_get_current_system(const FelicaListener* instance) {
    uint32_t system_count = simple_array_get_count(instance->data->systems);
    if(instance->current_system_idx >= system_count) return NULL;
    return simple_array_cget(instance->data->systems, instance->current_system_idx);
}

FelicaSystem* felica_listener_get_current_system_mut(FelicaListener* instance) {
    uint32_t system_count = simple_array_get_count(instance->data->systems);
    if(instance->current_system_idx >= system_count) return NULL;
    return simple_array_get(instance->data->systems, instance->current_system_idx);
}

// ---------------------------------------------------------------------------
// Block store
// ---------------------------------------------------------------------------

typedef enum {
    FelicaStdKindNone,
    FelicaStdKindRandom,
    FelicaStdKindCyclic,
    FelicaStdKindPurse,
} FelicaStdKind;

// Access type of a Service Code from its attribute (JIS X 6319-4:2026 Table 9; unofficial
// manual Table 4.3): random 08-0B, cyclic 0C-0F, purse 10-17. 00/01 are area attributes
// (§9.3) and every other value, the system node FFFF included, names no Service.
static FelicaStdKind felica_std_kind(uint16_t code) {
    const uint8_t attr = code & 0x3FU;
    if(attr < 0x08U) return FelicaStdKindNone;
    if(attr < 0x0CU) return FelicaStdKindRandom;
    if(attr < 0x10U) return FelicaStdKindCyclic;
    if(attr < 0x18U) return FelicaStdKindPurse;
    return FelicaStdKindNone;
}

// Overlap Services (JIS X 6319-4:2026 §9.2.3; unofficial manual §4.3.6): codes with the
// same Service Number (bits 15:6) and the same access type share one set of Blocks, each
// code only adding its own access control. Under one number, codes of different access
// types are separate files. A dump may hold the Blocks under any of the sibling codes, or
// under several of them, so every lookup and every write goes through the whole group.
static bool felica_std_same_store(uint16_t code, uint16_t number, FelicaStdKind kind) {
    return ((code >> 6) == number) && (felica_std_kind(code) == kind);
}

static const FelicaPublicBlock*
    felica_std_public_blocks(const FelicaSystem* system, uint32_t* count) {
    *count = simple_array_get_count(system->public_blocks);
    // simple_array_cget_data() insists on allocated storage.
    return (*count > 0) ? simple_array_cget_data(system->public_blocks) : NULL;
}

static FelicaPublicBlock* felica_std_public_blocks_mut(FelicaSystem* system, uint32_t* count) {
    *count = simple_array_get_count(system->public_blocks);
    return (*count > 0) ? simple_array_get_data(system->public_blocks) : NULL;
}

// Block `blk` of the store behind `svc_code`: the copy filed under the code itself if the
// dump has one, else a copy filed under an overlap sibling.
const FelicaPublicBlock*
    felica_std_find_public_block(const FelicaSystem* system, uint16_t svc_code, uint16_t blk_num) {
    const uint16_t number = svc_code >> 6;
    const FelicaStdKind kind = felica_std_kind(svc_code);
    uint32_t count = 0;
    const FelicaPublicBlock* blocks = felica_std_public_blocks(system, &count);
    const FelicaPublicBlock* sibling = NULL;
    for(uint32_t i = 0; i < count; i++) {
        const FelicaPublicBlock* pb = &blocks[i];
        if(pb->block_idx != blk_num) continue;
        if(pb->service_code == svc_code) return pb;
        if(!sibling && (kind != FelicaStdKindNone) &&
           felica_std_same_store(pb->service_code, number, kind)) {
            sibling = pb;
        }
    }
    return sibling;
}

FelicaPublicBlock*
    felica_std_find_public_block_mut(FelicaSystem* system, uint16_t svc_code, uint16_t blk_num) {
    return (FelicaPublicBlock*)felica_std_find_public_block(system, svc_code, blk_num);
}

// Number of Blocks of the store behind `code` (a Service Code, not FelicaStdKindNone):
// the run of Block Numbers present from 0 upwards, counted across all overlap siblings
// since a dump can be partial. Also returns the stored copy of Block `blk` through
// `found` (may be NULL), so a Read resolves its element in the same pass.
static uint16_t felica_std_scan_store(
    const FelicaSystem* system,
    uint16_t code,
    uint16_t blk,
    const FelicaPublicBlock** found) {
    const uint16_t number = code >> 6;
    const FelicaStdKind kind = felica_std_kind(code);
    uint32_t present[FELICA_STD_BLOCKS_PER_SERVICE_MAX / 32U] = {0};
    const FelicaPublicBlock* exact = NULL;
    const FelicaPublicBlock* sibling = NULL;

    uint32_t count = 0;
    const FelicaPublicBlock* blocks = felica_std_public_blocks(system, &count);
    for(uint32_t i = 0; i < count; i++) {
        const FelicaPublicBlock* pb = &blocks[i];
        if(!felica_std_same_store(pb->service_code, number, kind)) continue;
        present[pb->block_idx / 32U] |= 1UL << (pb->block_idx % 32U);
        if(pb->block_idx != blk) continue;
        if(pb->service_code == code) {
            if(!exact) exact = pb;
        } else if(!sibling) {
            sibling = pb;
        }
    }
    if(found) *found = exact ? exact : sibling;

    uint16_t block_count = 0;
    while((block_count < FELICA_STD_BLOCKS_PER_SERVICE_MAX) &&
          (present[block_count / 32U] & (1UL << (block_count % 32U)))) {
        block_count++;
    }
    return block_count;
}

// Writes Block `blk` of the store behind `code` into every copy the dump holds, so all
// overlap siblings read the new data.
static void
    felica_std_store_block(FelicaSystem* system, uint16_t code, uint8_t blk, const uint8_t* data) {
    const uint16_t number = code >> 6;
    const FelicaStdKind kind = felica_std_kind(code);
    uint32_t count = 0;
    FelicaPublicBlock* blocks = felica_std_public_blocks_mut(system, &count);
    for(uint32_t i = 0; i < count; i++) {
        FelicaPublicBlock* pb = &blocks[i];
        if((pb->block_idx == blk) && felica_std_same_store(pb->service_code, number, kind)) {
            memcpy(pb->block.data, data, FELICA_DATA_BLOCK_SIZE);
        }
    }
}

// Parses a Block List. Both the two-byte and the three-byte Block List Element form are
// accepted; the three-byte form carries a little-endian 16-bit Block Number.
// Reference: FeliCa Card User's Manual Excerpted Edition v2.0, section 4.2.
bool felica_std_parse_block_list(
    const uint8_t* data,
    size_t data_len,
    uint8_t block_count,
    FelicaStandardBlockListElement* elements,
    size_t elements_count,
    size_t* bytes_consumed) {
    if((block_count == 0) || (block_count > elements_count)) return false;

    size_t offset = 0;
    for(uint8_t i = 0; i < block_count; i++) {
        if(data_len - offset < 2) return false;

        const bool is_two_byte = (data[offset] & 0x80U) != 0;
        const size_t element_size = is_two_byte ? 2U : 3U;
        if(data_len - offset < element_size) return false;

        elements[i].access_mode = (uint8_t)((data[offset] >> 4) & 0x07U);
        elements[i].service_index = data[offset] & 0x0FU;
        elements[i].block_number = data[offset + 1];
        if(!is_two_byte) {
            elements[i].block_number |= (uint16_t)data[offset + 2] << 8;
        }
        offset += element_size;
    }

    *bytes_consumed = offset;
    return true;
}

// A Service Code has to exist verbatim: same number with another attribute is a different
// file (JIS X 6319-4:2026 §9.3). Unlike Block storage, where a dump may hold the Blocks of
// only one of several Overlap Service codes, Search Service Code enumerates every Service
// Code the card carries.
const FelicaService* felica_std_find_service(const FelicaSystem* system, uint16_t svc_code) {
    const uint32_t svc_count = simple_array_get_count(system->services);
    for(uint32_t i = 0; i < svc_count; i++) {
        const FelicaService* svc = simple_array_cget(system->services, i);
        if(svc->code == svc_code) return svc;
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// Purse and cyclic semantics
// ---------------------------------------------------------------------------

static uint32_t felica_std_get_u32le(const uint8_t* data) {
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) |
           ((uint32_t)data[3] << 24);
}

static void felica_std_set_u32le(uint8_t* data, uint32_t value) {
    data[0] = (uint8_t)(value & 0xFF);
    data[1] = (uint8_t)((value >> 8) & 0xFF);
    data[2] = (uint8_t)((value >> 16) & 0xFF);
    data[3] = (uint8_t)((value >> 24) & 0xFF);
}

// Applies one Purse Service Write to `stored` (a staged copy) and returns Status Flag 2.
// JIS X 6319-4:2026 §9.5.4, Figs. 41-43, Annex D.35-D.38. Stored Block: value B0-3 and
// cashback B4-7 (little endian), user data B8-13, execution ID B14-15. A decrement or
// cashback Write carries the amount in B0-3 and its execution ID in B14-15.
static uint8_t felica_std_purse_write(
    uint8_t attr,
    uint8_t access_mode,
    uint8_t* stored,
    const uint8_t* written) {
    // Direct access stores the Block as given; D.32 step 4 writes FF..FF and succeeds.
    if(felica_service_attr_purse_mode(attr) == FELICA_SERVICE_PURSE_MODE_DIRECT) {
        memcpy(stored, written, FELICA_DATA_BLOCK_SIZE);
        return 0x00;
    }

    // §9.5.4.2-9.5.4.4: the execution ID already recorded means the reader resent the
    // same transaction. Nothing changes, but the Write completes normally (D.37).
    if(memcmp(
           stored + FELICA_PURSE_EXECUTION_ID_OFFSET,
           written + FELICA_PURSE_EXECUTION_ID_OFFSET,
           FELICA_PURSE_EXECUTION_ID_SIZE) == 0) {
        return 0x00;
    }

    const uint32_t amount = felica_std_get_u32le(written + FELICA_PURSE_VALUE_OFFSET);
    uint32_t value = felica_std_get_u32le(stored + FELICA_PURSE_VALUE_OFFSET);
    uint32_t cashback;

    if(access_mode == FELICA_BLOCK_LIST_ACCESS_MODE_CASHBACK) {
        // §9.5.4.4: the amount has to lie within the cashback data, and the cashback data
        // is 0 afterwards (D.36).
        cashback = felica_std_get_u32le(stored + FELICA_PURSE_CASHBACK_OFFSET);
        if(amount > cashback) return FELICA_STD_SF2_CASHBACK_RANGE;
        if(amount > UINT32_MAX - value) return FELICA_STD_SF2_PURSE_RANGE;
        value += amount;
        cashback = 0;
    } else {
        // §9.5.4.3: the value may not go negative (D.38), and the decrement is recorded as
        // the cashback data a later cashback may return (D.35).
        if(amount > value) return FELICA_STD_SF2_PURSE_RANGE;
        value -= amount;
        cashback = amount;
    }

    felica_std_set_u32le(stored + FELICA_PURSE_VALUE_OFFSET, value);
    felica_std_set_u32le(stored + FELICA_PURSE_CASHBACK_OFFSET, cashback);
    // The written user data field is unused (Figs. 42/43), so the card keeps its own.
    memcpy(
        stored + FELICA_PURSE_EXECUTION_ID_OFFSET,
        written + FELICA_PURSE_EXECUTION_ID_OFFSET,
        FELICA_PURSE_EXECUTION_ID_SIZE);
    return 0x00;
}

// Writes `m` data (in command order) to the ring of `ring_size` Blocks behind `code`.
// JIS X 6319-4:2026 §9.5.3 b), Fig. 40, Annex D.41/D.43: data i (1..m) is compared with
// stored Block m-i, and if all of them match nothing is written. Otherwise the origin
// moves m times, each time taking the next datum, so the last datum ends at Block 0 and
// data 1 at Block m-1. (felica-rs puts the first datum at Block 0; the JIS vectors win.)
static void felica_std_cyclic_write(
    FelicaSystem* system,
    uint16_t code,
    uint16_t ring_size,
    const uint8_t* const* data,
    uint8_t m) {
    bool repeat = true;
    for(uint8_t i = 0; repeat && (i < m); i++) {
        const FelicaPublicBlock* pb = felica_std_find_public_block(system, code, m - 1U - i);
        repeat = pb && (memcmp(pb->block.data, data[i], FELICA_DATA_BLOCK_SIZE) == 0);
    }
    if(repeat) return;

    // Block k takes old Block k-m. Going down from the top reads every source before it
    // is overwritten.
    uint8_t moved[FELICA_DATA_BLOCK_SIZE];
    for(uint16_t k = ring_size; k-- > m;) {
        const FelicaPublicBlock* src = felica_std_find_public_block(system, code, k - m);
        if(!src) continue;
        memcpy(moved, src->block.data, FELICA_DATA_BLOCK_SIZE);
        felica_std_store_block(system, code, (uint8_t)k, moved);
    }
    for(uint8_t k = 0; k < m; k++) {
        felica_std_store_block(system, code, k, data[m - 1U - k]);
    }
}

// ---------------------------------------------------------------------------
// Shared block access contract (see felica_listener_standard_i.h)
// ---------------------------------------------------------------------------

uint8_t felica_std_sf1_for_position(size_t index) {
    return (uint8_t)(1U << (index % 8U));
}

/** One Block List Element after validation. */
typedef struct {
    uint16_t code;
    uint16_t block_count; /**< Blocks of the overlap store, up to 256. */
    uint8_t attr;
    uint8_t kind; /**< FelicaStdKind */
    uint8_t access_mode;
    uint8_t block;
} FelicaStdElement;

// Validates one Block List Element and returns Status Flag 2 (0 when it passes). The order
// is the one two real cards use; first failure wins: A3 order, A7 access mode, A5 a plain
// command naming a code that needs authentication, A6 not a Service of the card, A5 access
// refused, A8 Block Number. For a Read, `found` receives the Block to return.
static uint8_t felica_std_check_element(
    const FelicaSystem* system,
    const uint16_t* service_codes,
    uint8_t service_count,
    const FelicaStandardBlockListElement* element,
    bool write,
    FelicaStdAccess access,
    FelicaStdElement* out,
    const FelicaPublicBlock** found) {
    // The order field indexes the command's Service Code List (06/08) or the
    // Authentication1 list (14/16), unofficial manual Table 6.35 A3.
    if(element->service_index >= service_count) return FELICA_STD_SF2_SERVICE_ORDER;

    // JIS §10.5.1: 000 = plain/decrement access, 001 = cashback. A Read takes 000 only.
    // 100 is a key change, defined for the DES Write only (unofficial manual Table 6.3)
    // and not implemented here.
    const uint8_t access_mode = element->access_mode;
    if(write) {
        if(access_mode == FELICA_BLOCK_LIST_ACCESS_MODE_KEY_CHANGE) {
            return (access == FelicaStdAccessSecure) ? FELICA_STD_SF2_KEY_CHANGE :
                                                       FELICA_STD_SF2_ACCESS_MODE;
        }
        if((access_mode != FELICA_BLOCK_LIST_ACCESS_MODE_NORMAL) &&
           (access_mode != FELICA_BLOCK_LIST_ACCESS_MODE_CASHBACK)) {
            return FELICA_STD_SF2_ACCESS_MODE;
        }
        // 001 is "cashback access to a purse service" (unofficial manual Table 6.3). Named
        // for a Service code without the cashback function, the access mode itself is
        // wrong: a real RC-S104 transit card answers A7, ahead of A5 for a read-only one.
        const uint16_t named = service_codes[element->service_index];
        if((access_mode == FELICA_BLOCK_LIST_ACCESS_MODE_CASHBACK) &&
           !felica_service_attr_has_cashback((uint8_t)(named & 0x3FU))) {
            return FELICA_STD_SF2_ACCESS_MODE;
        }
    } else if(access_mode != FELICA_BLOCK_LIST_ACCESS_MODE_NORMAL) {
        return FELICA_STD_SF2_ACCESS_MODE;
    }

    // JIS §10.5.1/§10.6: Read and Write Without Encryption only reach Services whose
    // attribute says no authentication is required. The card judges that by the named
    // code alone, before it looks the code up: a real RC-S104 transit card and a real AES
    // card (IC code 44) both answer A5 to any code with bit 0 clear, be it a keyed
    // Service, an Area (0000), an undefined attribute (1018, 1234) or a Service the card
    // does not have (1208).
    const uint16_t code = service_codes[element->service_index];
    if((access == FelicaStdAccessPlain) &&
       felica_service_attr_needs_auth((uint8_t)(code & 0x3FU))) {
        return FELICA_STD_SF2_ACCESS_DENIED;
    }

    // An area code, the system node FFFF or an undefined attribute is no Service, and is
    // answered like a Service the card does not have: both real cards report A6 for FFFF,
    // 0001, 1019 and 103F, and the AES card for an Area or FFFF named through the
    // Authentication1 v2 Node Code List. Neither ever answers A4 here.
    const FelicaStdKind kind = felica_std_kind(code);
    if(kind == FelicaStdKindNone) return FELICA_STD_SF2_NO_SERVICE;

    const FelicaService* service = felica_std_find_service(system, code);
    if(!service) return FELICA_STD_SF2_NO_SERVICE;
    const uint8_t attr = service->attr;

    if(write) {
        // JIS §9.5.2-§9.5.4.5: a read-only Service is never written.
        if(felica_service_attr_is_read_only(attr)) return FELICA_STD_SF2_ACCESS_DENIED;
        // Cashback access needs a Purse Service with the cashback function (U-MAN §4.4.6).
        // The named code was checked above; this catches an overlapping sibling without it.
        if((access_mode == FELICA_BLOCK_LIST_ACCESS_MODE_CASHBACK) &&
           !felica_service_attr_has_cashback(attr)) {
            return FELICA_STD_SF2_ACCESS_DENIED;
        }
    }

    const uint16_t block_count = felica_std_scan_store(system, code, element->block_number, found);
    if(element->block_number >= block_count) return FELICA_STD_SF2_BLOCK_NUMBER;
    if(found && !*found) return FELICA_STD_SF2_BLOCK_NUMBER;

    // JIS §9.5.3: a cyclic Write always names Block 0; the card picks the physical Block.
    // Any other Block Number is an illegal one, even one the Service holds: a real AES
    // card (IC code 44) answers A8 to a Write v2 of Block 1 of a four-Block cyclic Service.
    if(write && (kind == FelicaStdKindCyclic) && (element->block_number != 0)) {
        return FELICA_STD_SF2_BLOCK_NUMBER;
    }

    out->code = code;
    out->block_count = block_count;
    out->attr = attr;
    out->kind = (uint8_t)kind;
    out->access_mode = access_mode;
    out->block = (uint8_t)element->block_number;
    return 0x00;
}

static bool felica_std_same_element_store(const FelicaStdElement* a, const FelicaStdElement* b) {
    return (a->kind == b->kind) && ((a->code >> 6) == (b->code >> 6));
}

bool felica_std_read_blocks(
    const FelicaSystem* system,
    const uint16_t* service_codes,
    uint8_t service_count,
    const FelicaStandardBlockListElement* block_list,
    uint8_t block_count,
    FelicaStdAccess access,
    uint8_t* out_data,
    uint8_t* sf1,
    uint8_t* sf2) {
    *sf1 = 0x00;
    *sf2 = 0x00;
    if(block_count == 0) {
        *sf1 = FELICA_STD_SF1_LIST_INDEPENDENT;
        *sf2 = FELICA_STD_SF2_BLOCK_COUNT;
        return false;
    }

    // JIS §10.5.3: errors are searched from the head of the Block List. The data comes back
    // in Block List order (§10.5.1, Fig. 52), and only the caller decides to send it.
    for(uint8_t i = 0; i < block_count; i++) {
        FelicaStdElement element;
        const FelicaPublicBlock* pb = NULL;
        const uint8_t status = felica_std_check_element(
            system, service_codes, service_count, &block_list[i], false, access, &element, &pb);
        if(status != 0x00) {
            *sf1 = felica_std_sf1_for_position(i);
            *sf2 = status;
            return false;
        }
        memcpy(
            out_data + (size_t)i * FELICA_DATA_BLOCK_SIZE, pb->block.data, FELICA_DATA_BLOCK_SIZE);
    }
    return true;
}

/** New contents of one random or purse Block, held until the whole Write passed. */
typedef struct {
    FelicaStdElement target;
    uint8_t data[FELICA_DATA_BLOCK_SIZE];
} FelicaStdStagedBlock;

// Finds the staged copy of the Block `element` addresses through any overlap sibling, or
// starts one. A new purse copy starts from the stored Block, since purse arithmetic works on
// it; a random one is overwritten whole by its caller.
static FelicaStdStagedBlock* felica_std_stage(
    const FelicaSystem* system,
    FelicaStdStagedBlock* staged,
    uint8_t* staged_count,
    const FelicaStdElement* element) {
    for(uint8_t i = 0; i < *staged_count; i++) {
        if(felica_std_same_element_store(&staged[i].target, element) &&
           (staged[i].target.block == element->block)) {
            return &staged[i];
        }
    }
    FelicaStdStagedBlock* entry = &staged[(*staged_count)++];
    entry->target = *element;
    const FelicaPublicBlock* pb =
        felica_std_find_public_block(system, element->code, element->block);
    // Validation has seen the Block in the dump.
    furi_check(pb);
    memcpy(entry->data, pb->block.data, FELICA_DATA_BLOCK_SIZE);
    return entry;
}

bool felica_std_write_blocks(
    FelicaSystem* system,
    const uint16_t* service_codes,
    uint8_t service_count,
    const FelicaStandardBlockListElement* block_list,
    uint8_t block_count,
    const uint8_t* block_data,
    FelicaStdAccess access,
    uint8_t* sf1,
    uint8_t* sf2) {
    *sf1 = 0x00;
    *sf2 = 0x00;
    // The staging area below is sized for FELICA_STANDARD_WRITE_BLOCK_MAX elements.
    if((block_count == 0) || (block_count > FELICA_STANDARD_WRITE_BLOCK_MAX)) {
        *sf1 = FELICA_STD_SF1_LIST_INDEPENDENT;
        *sf2 = FELICA_STD_SF2_BLOCK_COUNT;
        return false;
    }

    // JIS §10.6: the Blocks of one Write change together or not at all. Every element is
    // checked and every new Block computed before the dump is touched.
    FelicaStdElement elements[FELICA_STANDARD_WRITE_BLOCK_MAX];
    for(uint8_t i = 0; i < block_count; i++) {
        const uint8_t status = felica_std_check_element(
            system, service_codes, service_count, &block_list[i], true, access, &elements[i], NULL);
        if(status != 0x00) {
            *sf1 = felica_std_sf1_for_position(i);
            *sf2 = status;
            return false;
        }
    }

    // Stage in Block List order, so a Block addressed twice (directly or through an overlap
    // sibling) sees the earlier element's result: the last random datum wins, and purse
    // operations apply one after the other.
    FelicaStdStagedBlock staged[FELICA_STANDARD_WRITE_BLOCK_MAX];
    uint8_t staged_count = 0;
    for(uint8_t i = 0; i < block_count; i++) {
        const FelicaStdElement* element = &elements[i];
        const uint8_t* written = block_data + (size_t)i * FELICA_DATA_BLOCK_SIZE;
        uint8_t status = 0x00;

        if(element->kind == FelicaStdKindCyclic) {
            // JIS §9.5.3: one command may not name more Blocks of a cyclic Service than it
            // has (unofficial manual Table 6.35 AF). The error is reported at the element
            // that goes past the ring size.
            uint16_t unit_size = 1;
            for(uint8_t j = 0; j < i; j++) {
                if(felica_std_same_element_store(&elements[j], element)) unit_size++;
            }
            if(unit_size > element->block_count) status = FELICA_STD_SF2_CYCLIC_OVERFLOW;
        } else {
            FelicaStdStagedBlock* entry = felica_std_stage(system, staged, &staged_count, element);
            if(element->kind == FelicaStdKindPurse) {
                status = felica_std_purse_write(
                    element->attr, element->access_mode, entry->data, written);
            } else {
                memcpy(entry->data, written, FELICA_DATA_BLOCK_SIZE);
            }
        }

        if(status != 0x00) {
            *sf1 = felica_std_sf1_for_position(i);
            *sf2 = status;
            return false;
        }
    }

    // Commit. Nothing below can fail.
    for(uint8_t i = 0; i < staged_count; i++) {
        felica_std_store_block(
            system, staged[i].target.code, staged[i].target.block, staged[i].data);
    }

    // JIS §9.5.3 b): all elements naming one cyclic store form one unit, in command order.
    for(uint8_t i = 0; i < block_count; i++) {
        if(elements[i].kind != FelicaStdKindCyclic) continue;
        bool first = true;
        for(uint8_t j = 0; first && (j < i); j++) {
            first = !felica_std_same_element_store(&elements[j], &elements[i]);
        }
        if(!first) continue;

        const uint8_t* unit[FELICA_STANDARD_WRITE_BLOCK_MAX];
        uint8_t m = 0;
        for(uint8_t j = i; j < block_count; j++) {
            if(felica_std_same_element_store(&elements[j], &elements[i])) {
                unit[m++] = block_data + (size_t)j * FELICA_DATA_BLOCK_SIZE;
            }
        }
        felica_std_cyclic_write(system, elements[i].code, elements[i].block_count, unit, m);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Read / Write Without Encryption (06 / 08)
// ---------------------------------------------------------------------------

#define FELICA_STANDARD_SERVICE_COUNT_OFFSET (10U)

// A successful response consists of the command response header, one block-count
// byte, and 16 bytes per block. Leave room for the CRC appended before transmit.
#define FELICA_STANDARD_READ_RESPONSE_HEADER_SIZE \
    (sizeof(FelicaCommandResponseHeader) + sizeof(uint8_t))
#define FELICA_STANDARD_READ_BLOCK_MAX                    \
    ((FELICA_LISTENER_MAX_BUFFER_SIZE - FELICA_CRC_SIZE - \
      FELICA_STANDARD_READ_RESPONSE_HEADER_SIZE) /        \
     FELICA_DATA_BLOCK_SIZE)

/** Parsed head of a 06/08 command, up to and including the Block List. */
typedef struct {
    uint8_t service_count;
    uint16_t service_codes[FELICA_STANDARD_SERVICE_MAX];
    uint8_t block_count;
    size_t block_list_end; /**< Offset of the byte after the Block List. */
} FelicaStdPlainRequest;

typedef enum {
    FelicaStdParseOk,
    FelicaStdParseStatus, /**< Answer with the status flags set by the parser. */
    FelicaStdParseMalformed, /**< Frame too short for what it declares: no response. */
} FelicaStdParseResult;

// 06/08 request: len 06|08 IDm(8) k SFID(2k, LE) m BlockList (JIS §10.5.1 Fig. 49,
// §10.6 Fig. 54). k is 1..16 (unofficial manual Table 6.10, A1) and m 1..block_max (A2);
// both are list-independent errors (SF1 FF).
static FelicaStdParseResult felica_std_parse_plain_request(
    const uint8_t* raw,
    size_t frame_len,
    uint8_t block_max,
    FelicaStdPlainRequest* request,
    FelicaStandardBlockListElement* block_list,
    uint8_t* sf1,
    uint8_t* sf2) {
    if(frame_len <= FELICA_STANDARD_SERVICE_COUNT_OFFSET) return FelicaStdParseMalformed;

    request->service_count = raw[FELICA_STANDARD_SERVICE_COUNT_OFFSET];
    if((request->service_count == 0) || (request->service_count > FELICA_STANDARD_SERVICE_MAX)) {
        *sf1 = FELICA_STD_SF1_LIST_INDEPENDENT;
        *sf2 = FELICA_STD_SF2_SERVICE_COUNT;
        return FelicaStdParseStatus;
    }

    const size_t codes_offset = FELICA_STANDARD_SERVICE_COUNT_OFFSET + 1U;
    const size_t block_count_offset = codes_offset + (size_t)request->service_count * 2U;
    if(frame_len <= block_count_offset) return FelicaStdParseMalformed;

    for(uint8_t i = 0; i < request->service_count; i++) {
        request->service_codes[i] = (uint16_t)(raw[codes_offset + i * 2U] |
                                               ((uint16_t)raw[codes_offset + i * 2U + 1U] << 8));
    }

    request->block_count = raw[block_count_offset];
    if((request->block_count == 0) || (request->block_count > block_max)) {
        *sf1 = FELICA_STD_SF1_LIST_INDEPENDENT;
        *sf2 = FELICA_STD_SF2_BLOCK_COUNT;
        return FelicaStdParseStatus;
    }

    size_t block_list_size = 0;
    if(!felica_std_parse_block_list(
           raw + block_count_offset + 1U,
           frame_len - (block_count_offset + 1U),
           request->block_count,
           block_list,
           block_max,
           &block_list_size)) {
        return FelicaStdParseMalformed;
    }
    request->block_list_end = block_count_offset + 1U + block_list_size;
    return FelicaStdParseOk;
}

static void felica_std_put_response_header(
    const FelicaListener* instance,
    uint8_t* resp,
    uint8_t length,
    uint8_t response_code,
    uint8_t sf1,
    uint8_t sf2) {
    resp[0] = length;
    resp[1] = response_code;
    const FelicaIDm idm = felica_listener_get_current_idm(instance);
    memcpy(resp + 2, idm.data, FELICA_IDM_SIZE);
    resp[10] = sf1;
    resp[11] = sf2;
}

FelicaError felica_listener_command_handler_standard_read(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    const uint8_t* raw = (const uint8_t*)generic_request;
    // felica_listener_run has already checked raw[0] against the received frame length.
    const size_t frame_len = raw[0];

    uint8_t sf1 = 0x00, sf2 = 0x00;
    FelicaStdPlainRequest request;
    FelicaStandardBlockListElement block_list[FELICA_STANDARD_READ_BLOCK_MAX];
    const FelicaStdParseResult parsed = felica_std_parse_plain_request(
        raw, frame_len, FELICA_STANDARD_READ_BLOCK_MAX, &request, block_list, &sf1, &sf2);
    if(parsed == FelicaStdParseMalformed) return FelicaErrorProtocol;

    // Response: len 07 IDm SF1 SF2 [m BlockData(16m)]. On any error the block count and
    // the data are left out (JIS §10.5.1, Fig. 52).
    uint8_t resp
        [FELICA_STANDARD_READ_RESPONSE_HEADER_SIZE +
         FELICA_STANDARD_READ_BLOCK_MAX * FELICA_DATA_BLOCK_SIZE];
    uint8_t* const data = resp + FELICA_STANDARD_READ_RESPONSE_HEADER_SIZE;
    if(parsed == FelicaStdParseOk) {
        const FelicaSystem* system = felica_listener_get_current_system(instance);
        if(!system) {
            sf1 = FELICA_STD_SF1_LIST_INDEPENDENT;
            sf2 = FELICA_STD_SF2_NO_SERVICE;
        } else {
            felica_std_read_blocks(
                system,
                request.service_codes,
                request.service_count,
                block_list,
                request.block_count,
                FelicaStdAccessPlain,
                data,
                &sf1,
                &sf2);
        }
    }

    size_t resp_size = sizeof(FelicaCommandResponseHeader);
    if(sf1 == 0x00) {
        resp[resp_size++] = request.block_count;
        resp_size += (size_t)request.block_count * FELICA_DATA_BLOCK_SIZE;
    }
    felica_std_put_response_header(
        instance, resp, (uint8_t)resp_size, FELICA_LISTENER_RESPONSE_CODE_READ, sf1, sf2);

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, resp, resp_size);
    const FelicaError error = felica_listener_frame_exchange(instance, instance->tx_buffer);

    // Logged after the response so the trace never delays it.
    if(sf1 != 0x00) {
        felica_log_event("Read Without Encryption refused: SF1 %02X SF2 %02X", sf1, sf2);
    }
    return error;
}

FelicaError felica_listener_command_handler_standard_write(
    FelicaListener* instance,
    const FelicaListenerGenericRequest* const generic_request) {
    const uint8_t* raw = (const uint8_t*)generic_request;
    // felica_listener_run has already checked raw[0] against the received frame length.
    const size_t frame_len = raw[0];

    uint8_t sf1 = 0x00, sf2 = 0x00;
    FelicaStdPlainRequest request;
    FelicaStandardBlockListElement block_list[FELICA_STANDARD_WRITE_BLOCK_MAX];
    const FelicaStdParseResult parsed = felica_std_parse_plain_request(
        raw, frame_len, FELICA_STANDARD_WRITE_BLOCK_MAX, &request, block_list, &sf1, &sf2);
    if(parsed == FelicaStdParseMalformed) return FelicaErrorProtocol;

    if(parsed == FelicaStdParseOk) {
        // The Block Data follows the Block List (JIS §10.6, Fig. 54). A frame cannot carry
        // more than 13 Blocks, so a larger block count always ends up here.
        const size_t data_size = (size_t)request.block_count * FELICA_DATA_BLOCK_SIZE;
        if(data_size > frame_len - request.block_list_end) return FelicaErrorProtocol;

        FelicaSystem* system = felica_listener_get_current_system_mut(instance);
        if(!system) {
            sf1 = FELICA_STD_SF1_LIST_INDEPENDENT;
            sf2 = FELICA_STD_SF2_NO_SERVICE;
        } else {
            felica_std_write_blocks(
                system,
                request.service_codes,
                request.service_count,
                block_list,
                request.block_count,
                raw + request.block_list_end,
                FelicaStdAccessPlain,
                &sf1,
                &sf2);
        }
    }

    // Response: len 09 IDm SF1 SF2 (JIS §10.6, Fig. 55).
    uint8_t resp[sizeof(FelicaCommandResponseHeader)];
    felica_std_put_response_header(
        instance, resp, sizeof(resp), FELICA_LISTENER_RESPONSE_CODE_WRITE, sf1, sf2);

    bit_buffer_reset(instance->tx_buffer);
    bit_buffer_append_bytes(instance->tx_buffer, resp, sizeof(resp));
    const FelicaError error = felica_listener_frame_exchange(instance, instance->tx_buffer);

    if(sf1 != 0x00) {
        felica_log_event("Write Without Encryption refused: SF1 %02X SF2 %02X", sf1, sf2);
    }
    return error;
}
