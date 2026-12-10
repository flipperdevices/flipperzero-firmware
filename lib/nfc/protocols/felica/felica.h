#pragma once

#include <toolbox/bit_buffer.h>
#include <nfc/protocols/nfc_device_base_i.h>
#include <mbedtls/include/mbedtls/des.h>
#include <lib/toolbox/simple_array.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FELICA_IDM_SIZE        (8U)
#define FELICA_PMM_SIZE        (8U)
#define FELICA_DATA_BLOCK_SIZE (16U)

#define FELICA_CMD_POLLING                  (0x00U)
#define FELICA_CMD_READ_WITHOUT_ENCRYPTION  (0x06U)
#define FELICA_CMD_WRITE_WITHOUT_ENCRYPTION (0x08U)

#define FELICA_SERVICE_RW_ACCESS (0x0009U)
#define FELICA_SERVICE_RO_ACCESS (0x000BU)

/** @brief Placeholders for data that files older than format version 3 do not carry.
 * Both match what a card returns for a node it does not know about. */
#define FELICA_KEY_VERSION_UNKNOWN   (0xFFFFU)
#define FELICA_AREA_END_CODE_UNKNOWN (0xFFFFU)

#define FELICA_BLOCKS_TOTAL_COUNT    (28U)
#define FELICA_BLOCK_INDEX_REG       (0x0EU)
#define FELICA_BLOCK_INDEX_RC        (0x80U)
#define FELICA_BLOCK_INDEX_MAC       (0x81U)
#define FELICA_BLOCK_INDEX_ID        (0x82U)
#define FELICA_BLOCK_INDEX_D_ID      (0x83U)
#define FELICA_BLOCK_INDEX_SER_C     (0x84U)
#define FELICA_BLOCK_INDEX_SYS_C     (0x85U)
#define FELICA_BLOCK_INDEX_CKV       (0x86U)
#define FELICA_BLOCK_INDEX_CK        (0x87U)
#define FELICA_BLOCK_INDEX_MC        (0x88U)
#define FELICA_BLOCK_INDEX_WCNT      (0x90U)
#define FELICA_BLOCK_INDEX_MAC_A     (0x91U)
#define FELICA_BLOCK_INDEX_STATE     (0x92U)
#define FELICA_BLOCK_INDEX_CRC_CHECK (0xA0U)

#define FELICA_STANDARD_MAX_BLOCK_COUNT (0xFFU)

#define FELICA_GUARD_TIME_US    (20000U)
#define FELICA_FDT_POLL_FC      (10000U)
#define FELICA_POLL_POLL_MIN_US (1280U)

#define FELICA_FDT_LISTEN_FC (0)

#define FELICA_SYSTEM_CODE_CODE (0xFFFFU)
#define FELICA_TIME_SLOT_1      (0x00U)
#define FELICA_TIME_SLOT_2      (0x01U)
#define FELICA_TIME_SLOT_4      (0x03U)
#define FELICA_TIME_SLOT_8      (0x07U)
#define FELICA_TIME_SLOT_16     (0x0FU)

#define FELICA_CMD_REQUEST_SERVICE          0x02
#define FELICA_CMD_REQUEST_SERVICE_RESP     0x03
#define FELICA_CMD_REQUEST_RESPONSE         0x04
#define FELICA_CMD_REQUEST_RESPONSE_RESP    0x05
#define FELICA_CMD_LIST_SERVICE_CODE        0x0A
#define FELICA_CMD_LIST_SERVICE_CODE_RESP   0x0B
#define FELICA_CMD_REQUEST_SYSTEM_CODE      0x0C
#define FELICA_CMD_REQUEST_SYSTEM_CODE_RESP 0x0D
#define FELICA_CMD_AUTHENTICATION1          0x10
#define FELICA_CMD_AUTHENTICATION1_RESP     0x11
#define FELICA_CMD_AUTHENTICATION2          0x12
#define FELICA_CMD_AUTHENTICATION2_RESP     0x13
#define FELICA_CMD_READ                     0x14
#define FELICA_CMD_READ_RESP                0x15
#define FELICA_CMD_WRITE                    0x16
#define FELICA_CMD_WRITE_RESP               0x17
#define FELICA_CMD_RESET_MODE               0x3E
#define FELICA_CMD_RESET_MODE_RESP          0x3F

#define FELICA_SERVICE_ATTRIBUTE_UNAUTH_READ    (0b000001)
#define FELICA_SERVICE_ATTRIBUTE_READ_ONLY      (0b000010)
#define FELICA_SERVICE_ATTRIBUTE_RANDOM_ACCESS  (0b001000)
#define FELICA_SERVICE_ATTRIBUTE_CYCLIC         (0b001100)
#define FELICA_SERVICE_ATTRIBUTE_PURSE          (0b010000)
#define FELICA_SERVICE_ATTRIBUTE_PURSE_SUBFIELD (0b000110)
/** @brief Random Service is 0b0010xx and Cyclic Service 0b0011xx, so both set the
  * Random Access bit and only this one tells them apart. */
#define FELICA_SERVICE_ATTRIBUTE_CYCLIC_FLAG    (0b000100)

/** @brief Purse Service sub-attribute, bits 2:1 of the Service Attribute.
  * Reference: FeliCa Card User's Manual Excerpted Edition v2.0, Table 3-6. */
#define FELICA_SERVICE_PURSE_MODE_DIRECT             (0)
#define FELICA_SERVICE_PURSE_MODE_CASHBACK_DECREMENT (1)
#define FELICA_SERVICE_PURSE_MODE_DECREMENT          (2)
#define FELICA_SERVICE_PURSE_MODE_READ_ONLY          (3)

/** @brief Field layout of a Purse Service Block. Purse data and cashback data are
  * little endian. Reference: FeliCa Card User's Manual Excerpted Edition v2.0,
  * Figures 3-15 to 3-17. */
#define FELICA_PURSE_VALUE_OFFSET        (0U)
#define FELICA_PURSE_VALUE_SIZE          (4U)
#define FELICA_PURSE_CASHBACK_OFFSET     (4U)
#define FELICA_PURSE_CASHBACK_SIZE       (4U)
#define FELICA_PURSE_USER_DATA_OFFSET    (8U)
#define FELICA_PURSE_USER_DATA_SIZE      (6U)
#define FELICA_PURSE_EXECUTION_ID_OFFSET (14U)
#define FELICA_PURSE_EXECUTION_ID_SIZE   (2U)

/** @brief Access Mode of a Block List Element, bits 6:4 of its first byte.
  * Reference: FeliCa Card User's Manual Excerpted Edition v2.0, section 4.2. */
#define FELICA_BLOCK_LIST_ACCESS_MODE_NORMAL     (0b000)
#define FELICA_BLOCK_LIST_ACCESS_MODE_CASHBACK   (0b001)
#define FELICA_BLOCK_LIST_ACCESS_MODE_KEY_CHANGE (0b100)

static inline bool felica_service_attr_is_purse(uint8_t attr) {
    return (attr & FELICA_SERVICE_ATTRIBUTE_PURSE) != 0;
}

static inline bool felica_service_attr_is_cyclic(uint8_t attr) {
    return !felica_service_attr_is_purse(attr) &&
           ((attr & FELICA_SERVICE_ATTRIBUTE_CYCLIC_FLAG) != 0);
}

/** @brief Purse sub-attribute of a Purse Service. Meaningless for other Services. */
static inline uint8_t felica_service_attr_purse_mode(uint8_t attr) {
    return (uint8_t)((attr & FELICA_SERVICE_ATTRIBUTE_PURSE_SUBFIELD) >> 1);
}

static inline bool felica_service_attr_is_read_only(uint8_t attr) {
    // On a Purse Service, Read Only Access is the whole two-bit sub-attribute 0b11.
    // Bit 1 on its own also marks Cashback/Decrement Access, which is writable.
    return felica_service_attr_is_purse(attr) ?
               (felica_service_attr_purse_mode(attr) == FELICA_SERVICE_PURSE_MODE_READ_ONLY) :
               ((attr & FELICA_SERVICE_ATTRIBUTE_READ_ONLY) != 0);
}

static inline bool felica_service_attr_needs_auth(uint8_t attr) {
    return (attr & FELICA_SERVICE_ATTRIBUTE_UNAUTH_READ) == 0;
}

/** @brief Whether the Service Attribute grants the Purse Service cashback function. */
static inline bool felica_service_attr_has_cashback(uint8_t attr) {
    return felica_service_attr_is_purse(attr) &&
           (felica_service_attr_purse_mode(attr) == FELICA_SERVICE_PURSE_MODE_CASHBACK_DECREMENT);
}

/** @brief Type of possible Felica errors */
typedef enum {
    FelicaErrorNone,
    FelicaErrorNotPresent,
    FelicaErrorColResFailed,
    FelicaErrorBufferOverflow,
    FelicaErrorCommunication,
    FelicaErrorFieldOff,
    FelicaErrorWrongCrc,
    FelicaErrorProtocol,
    FelicaErrorTimeout,
    FelicaErrorFeatureUnsupported,
} FelicaError;

typedef enum {
    FelicaUnknown,
    FelicaStandard,
    FelicaLite,
} FelicaWorkflowType;

typedef struct {
    uint8_t data[FELICA_DATA_BLOCK_SIZE];
} FelicaBlockData;

/** @brief Separate type for card key block. Used in authentication process */
typedef struct {
    uint8_t data[FELICA_DATA_BLOCK_SIZE];
} FelicaCardKey;

/** @brief In Felica there two types of auth. Internal is the first one, after
  * which external became possible. Here are two flags representing which one
  * was passed */
typedef struct {
    bool internal : 1;
    bool external : 1;
} FelicaAuthenticationStatus;

/** @brief Struct which controls the process of authentication and can be passed as
  * a parameter to the application level. In order to force user to fill card key block data. */
typedef struct {
    bool skip_auth; /**< By default it is true, so auth is skipped. By setting this to false several auth steps will be performed in order to pass auth*/
    FelicaCardKey
        card_key; /**< User must fill this field with known card key in order to pass auth*/
    FelicaAuthenticationStatus auth_status; /**< Authentication status*/
} FelicaAuthenticationContext;

/**
 * @brief Stucture for holding Felica session key which is calculated from rc and ck.
*/
typedef struct {
    uint8_t data[FELICA_DATA_BLOCK_SIZE];
} FelicaSessionKey;

/**
 * @brief Structure used to hold authentication related fields.
*/
typedef struct {
    mbedtls_des3_context des_context; /**< Context for mbedtls des functions. */
    FelicaSessionKey session_key; /**< Calculated session key. */
    FelicaAuthenticationContext context; /**< Public auth context provided to upper levels. */
} FelicaAuthentication;

/** @brief Felica ID block */
typedef struct {
    uint8_t data[FELICA_IDM_SIZE];
} FelicaIDm;

/** @brief Felica PMm block */
typedef struct {
    uint8_t data[FELICA_PMM_SIZE];
} FelicaPMm;

/** @brief Felica block with status flags indicating last operation with it.
  * See Felica manual for more details on status codes. */
typedef struct {
    uint8_t SF1; /**< Status flag 1, equals to 0 when success*/
    uint8_t SF2; /**< Status flag 2, equals to 0 when success*/
    uint8_t data[FELICA_DATA_BLOCK_SIZE]; /**< Block data */
} FelicaBlock;

/** @brief Felica filesystem structure */
typedef struct {
    FelicaBlock spad[14];
    FelicaBlock reg;
    FelicaBlock rc;
    FelicaBlock mac;
    FelicaBlock id;
    FelicaBlock d_id;
    FelicaBlock ser_c;
    FelicaBlock sys_c;
    FelicaBlock ckv;
    FelicaBlock ck;
    FelicaBlock mc;
    FelicaBlock wcnt;
    FelicaBlock mac_a;
    FelicaBlock state;
    FelicaBlock crc_check;
} FelicaFileSystem;

/** @brief Union which represents filesystem in junction with plain data dump */
typedef union {
    FelicaFileSystem fs;
    uint8_t dump[sizeof(FelicaFileSystem)];
} FelicaFSUnion;

typedef struct {
    uint16_t code;
    uint8_t attr;
    uint16_t key_version;
    uint8_t key[8];
} FelicaService;

typedef struct {
    uint16_t code;
    uint16_t end_code;
    uint16_t first_idx;
    uint16_t last_idx;
    uint16_t key_version;
    uint8_t key[8];
} FelicaArea;

typedef struct {
    FelicaBlock block;
    uint16_t service_code;
    uint8_t block_idx;
} FelicaPublicBlock;

typedef struct {
    uint8_t system_code_idx;
    uint16_t system_code;
    uint16_t key_version;
    uint8_t system_key[8];
    uint8_t idi[8];
    uint8_t pmi[8];
    SimpleArray* services;
    SimpleArray* areas;
    SimpleArray* public_blocks;
} FelicaSystem;

/** @brief Structure used to store Felica data and additional values about reading */
typedef struct {
    FelicaIDm idm;
    FelicaPMm pmm;
    uint8_t blocks_total;
    uint8_t blocks_read;
    FelicaFSUnion data;

    SimpleArray* systems;

    FelicaWorkflowType workflow_type;
} FelicaData;

typedef struct FURI_PACKED {
    uint8_t code;
    FelicaIDm idm;
    uint8_t service_num;
    uint16_t service_code;
    uint8_t block_count;
} FelicaCommandHeader;

typedef struct {
    uint8_t length;
    uint8_t response_code;
    FelicaIDm idm;
    uint8_t SF1;
    uint8_t SF2;
} FelicaCommandResponseHeader;

#pragma pack(push, 1)
typedef struct {
    uint8_t length;
    uint8_t command;
    FelicaIDm idm;
} FelicaCommandHeaderRaw;
#pragma pack(pop)

typedef struct {
    uint8_t service_code : 4;
    uint8_t access_mode  : 3;
    uint8_t length       : 1;
    uint8_t block_number;
} FelicaBlockListElement;

typedef struct {
    uint8_t length;
    uint8_t response_code;
    FelicaIDm idm;
    uint8_t SF1;
    uint8_t SF2;
    uint8_t block_count;
    uint8_t data[];
} FelicaPollerReadCommandResponse;

typedef struct {
    FelicaCommandResponseHeader header;
    uint8_t block_count;
    uint8_t data[];
} FelicaListenerReadCommandResponse;

typedef struct {
    FelicaCommandHeaderRaw header;
    uint8_t data[];
} FelicaListServiceCommandResponse;

typedef struct {
    FelicaCommandHeaderRaw header;
    uint8_t system_count;
    uint8_t system_code[];
} FelicaListSystemCodeCommandResponse;

typedef FelicaCommandResponseHeader FelicaListenerWriteCommandResponse;

typedef FelicaCommandResponseHeader FelicaPollerWriteCommandResponse;

extern const NfcDeviceBase nfc_device_felica;

FelicaData* felica_alloc(void);

void felica_free(FelicaData* data);

void felica_reset(FelicaData* data);

void felica_copy(FelicaData* data, const FelicaData* other);

bool felica_verify(FelicaData* data, const FuriString* device_type);

bool felica_load(FelicaData* data, FlipperFormat* ff, uint32_t version);

bool felica_save(const FelicaData* data, FlipperFormat* ff);

bool felica_is_equal(const FelicaData* data, const FelicaData* other);

const char* felica_get_device_name(const FelicaData* data, NfcDeviceNameType name_type);

const uint8_t* felica_get_uid(const FelicaData* data, size_t* uid_len);

bool felica_set_uid(FelicaData* data, const uint8_t* uid, size_t uid_len);

FelicaData* felica_get_base_data(const FelicaData* data);

void felica_calculate_session_key(
    mbedtls_des3_context* ctx,
    const uint8_t* ck,
    const uint8_t* rc,
    uint8_t* out);

bool felica_check_mac(
    mbedtls_des3_context* ctx,
    const uint8_t* session_key,
    const uint8_t* rc,
    const uint8_t* blocks,
    const uint8_t block_count,
    uint8_t* data);

void felica_calculate_mac_read(
    mbedtls_des3_context* ctx,
    const uint8_t* session_key,
    const uint8_t* rc,
    const uint8_t* blocks,
    const uint8_t block_count,
    const uint8_t* data,
    uint8_t* mac);

void felica_calculate_mac_write(
    mbedtls_des3_context* ctx,
    const uint8_t* session_key,
    const uint8_t* rc,
    const uint8_t* wcnt,
    const uint8_t* data,
    uint8_t* mac);

void felica_write_directory_tree(const FelicaSystem* system, FuriString* str);

void felica_get_workflow_type(FelicaData* data);

void felica_get_ic_name(const FelicaData* data, FuriString* ic_name);

void felica_service_get_attribute_string(const FelicaService* service, FuriString* str);

void felica_des_ecb_encrypt(const uint8_t* key8, const uint8_t* in8, uint8_t* out8);
void felica_des_ecb_decrypt(const uint8_t* key8, const uint8_t* in8, uint8_t* out8);

void felica_des_derive_group_service_key(
    const FelicaSystem* system,
    const uint16_t* area_codes,
    uint8_t n,
    uint8_t* group_key_out);

void felica_des_derive_user_service_key(
    const uint8_t* group_key,
    const FelicaSystem* system,
    const uint16_t* service_codes,
    uint8_t o,
    uint8_t* user_key_out);

#ifdef __cplusplus
}
#endif
