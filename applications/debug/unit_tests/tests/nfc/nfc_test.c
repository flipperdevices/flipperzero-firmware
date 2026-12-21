#include <furi.h>
#include <furi_hal.h>
#include <storage/storage.h>

#include <nfc/nfc_device.h>
#include <nfc/helpers/nfc_data_generator.h>
#include <nfc/helpers/felica_crc.h>
#include <nfc/nfc_poller.h>
#include <nfc/nfc_listener.h>
#include <nfc/protocols/iso14443_3a/iso14443_3a.h>
#include <nfc/protocols/iso14443_3a/iso14443_3a_poller.h>
#include <nfc/protocols/iso14443_3a/iso14443_3a_poller_sync.h>
#include <nfc/protocols/mf_ultralight/mf_ultralight.h>
#include <nfc/protocols/mf_ultralight/mf_ultralight_poller_sync.h>
#include <nfc/protocols/mf_classic/mf_classic_poller_sync.h>
#include <nfc/protocols/felica/felica.h>
#include <nfc/protocols/felica/felica_listener_defs.h>
#include <nfc/protocols/felica/felica_listener_i.h>
#include <nfc/protocols/felica/felica_poller_sync.h>
#include <nfc/protocols/mf_classic/mf_classic_poller.h>
#include <nfc/protocols/iso15693_3/iso15693_3_poller.h>
#include <nfc/protocols/slix/slix.h>
#include <nfc/protocols/slix/slix_i.h>
#include <nfc/protocols/slix/slix_poller.h>
#include <nfc/protocols/slix/slix_poller_i.h>

#include <nfc/nfc_poller.h>

#include <toolbox/keys_dict.h>
#include <toolbox/hex.h>
#include <nfc/nfc.h>

#include "../test.h" // IWYU pragma: keep

#define TAG "NfcTest"

#define NFC_TEST_NFC_DEV_PATH                  EXT_PATH("unit_tests/nfc/nfc_device_test.nfc")
#define NFC_APP_MF_CLASSIC_DICT_UNIT_TEST_PATH EXT_PATH("unit_tests/mf_dict.nfc")

#define NFC_TEST_FLAG_WORKER_DONE (1)

typedef enum {
    NfcTestMfClassicSendFrameTestStateAuth,
    NfcTestMfClassicSendFrameTestStateReadBlock,

    NfcTestMfClassicSendFrameTestStateFail,
    NfcTestMfClassicSendFrameTestStateSuccess,
} NfcTestMfClassicSendFrameTestState;

typedef struct {
    NfcTestMfClassicSendFrameTestState state;
    BitBuffer* tx_buf;
    BitBuffer* rx_buf;
    FuriThreadId thread_id;
} NfcTestMfClassicSendFrameTest;

typedef enum {
    NfcTestSlixPollerSetPasswordStateGetRandomNumber,
    NfcTestSlixPollerSetPasswordStateSetPassword,
} NfcTestSlixPollerSetPasswordState;

typedef struct {
    FuriThreadId thread_id;
    NfcTestSlixPollerSetPasswordState state;
    SlixRandomNumber random_number;
    SlixPassword password;
    SlixError error;
} NfcTestSlixPollerSetPasswordContext;

typedef struct {
    Storage* storage;
} NfcTest;

static NfcTest* nfc_test = NULL;

static void nfc_test_alloc(void) {
    nfc_test = malloc(sizeof(NfcTest));
    nfc_test->storage = furi_record_open(RECORD_STORAGE);
}

static void nfc_test_free(void) {
    furi_check(nfc_test);

    furi_record_close(RECORD_STORAGE);
    free(nfc_test);
    nfc_test = NULL;
}

static void nfc_test_save_and_load(NfcDevice* nfc_device_ref) {
    NfcDevice* nfc_device_dut = nfc_device_alloc();

    mu_assert(
        nfc_device_save(nfc_device_ref, NFC_TEST_NFC_DEV_PATH), "nfc_device_save() failed\r\n");

    mu_assert(
        nfc_device_load(nfc_device_dut, NFC_TEST_NFC_DEV_PATH), "nfc_device_load() failed\r\n");

    mu_assert(
        nfc_device_is_equal(nfc_device_ref, nfc_device_dut),
        "nfc_device_data_dut != nfc_device_data_ref\r\n");

    mu_assert(
        storage_simply_remove(nfc_test->storage, NFC_TEST_NFC_DEV_PATH),
        "storage_simply_remove() failed\r\n");

    nfc_device_free(nfc_device_dut);
}

static void iso14443_3a_file_test(uint8_t uid_len) {
    NfcDevice* nfc_device = nfc_device_alloc();

    Iso14443_3aData* data = iso14443_3a_alloc();
    data->uid_len = uid_len;
    furi_hal_random_fill_buf(data->uid, uid_len);
    furi_hal_random_fill_buf(data->atqa, sizeof(data->atqa));
    furi_hal_random_fill_buf(&data->sak, 1);

    nfc_device_set_data(nfc_device, NfcProtocolIso14443_3a, data);
    nfc_test_save_and_load(nfc_device);

    iso14443_3a_free(data);
    nfc_device_free(nfc_device);
}

static void nfc_file_test_with_generator(NfcDataGeneratorType type) {
    NfcDevice* nfc_device_ref = nfc_device_alloc();

    nfc_data_generator_fill_data(type, nfc_device_ref);
    nfc_test_save_and_load(nfc_device_ref);

    nfc_device_free(nfc_device_ref);
}

MU_TEST(iso14443_3a_4b_file_test) {
    iso14443_3a_file_test(4);
}

MU_TEST(iso14443_3a_7b_file_test) {
    iso14443_3a_file_test(7);
}

MU_TEST(mf_ultralight_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeMfUltralight);
}

MU_TEST(mf_ultralight_ev1_11_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeMfUltralightEV1_11);
}

MU_TEST(mf_ultralight_ev1_h11_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeMfUltralightEV1_H11);
}

MU_TEST(mf_ultralight_ev1_21_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeMfUltralightEV1_21);
}

MU_TEST(mf_ultralight_ev1_h21_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeMfUltralightEV1_H21);
}

MU_TEST(mf_ultralight_ntag_203_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeNTAG203);
}

MU_TEST(mf_ultralight_ntag_213_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeNTAG213);
}

MU_TEST(mf_ultralight_ntag_215_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeNTAG215);
}

MU_TEST(mf_ultralight_ntag_216_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeNTAG216);
}

MU_TEST(mf_ultralight_ntag_i2c_1k_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeNTAGI2C1k);
}

MU_TEST(mf_ultralight_ntag_i2c_2k_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeNTAGI2C2k);
}

MU_TEST(mf_ultralight_ntag_i2c_plus_1k_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeNTAGI2CPlus1k);
}

MU_TEST(mf_ultralight_ntag_i2c_plus_2k_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeNTAGI2CPlus2k);
}

MU_TEST(mf_classic_mini_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeMfClassicMini);
}

MU_TEST(mf_classic_1k_4b_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeMfClassic1k_4b);
}

MU_TEST(mf_classic_1k_7b_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeMfClassic1k_7b);
}

MU_TEST(mf_classic_4k_4b_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeMfClassic4k_4b);
}

MU_TEST(mf_classic_4k_7b_file_test) {
    nfc_file_test_with_generator(NfcDataGeneratorTypeMfClassic4k_7b);
}

MU_TEST(iso14443_3a_reader) {
    Nfc* poller = nfc_alloc();
    Nfc* listener = nfc_alloc();

    Iso14443_3aData iso14443_3a_listener_data = {
        .uid_len = 7,
        .uid = {0x04, 0x51, 0x5C, 0xFA, 0x6F, 0x73, 0x81},
        .atqa = {0x44, 0x00},
        .sak = 0x00,
    };
    NfcListener* iso3_listener =
        nfc_listener_alloc(listener, NfcProtocolIso14443_3a, &iso14443_3a_listener_data);
    nfc_listener_start(iso3_listener, NULL, NULL);

    Iso14443_3aData iso14443_3a_poller_data = {};
    mu_assert(
        iso14443_3a_poller_sync_read(poller, &iso14443_3a_poller_data) == Iso14443_3aErrorNone,
        "iso14443_3a_poller_sync_read() failed");

    nfc_listener_stop(iso3_listener);
    mu_assert(
        iso14443_3a_is_equal(&iso14443_3a_poller_data, &iso14443_3a_listener_data),
        "Data not matches");

    nfc_listener_free(iso3_listener);
    nfc_free(listener);
    nfc_free(poller);
}

static void mf_ultralight_reader_test(const char* path) {
    FURI_LOG_I(TAG, "Testing file: %s", path);
    Nfc* poller = nfc_alloc();
    Nfc* listener = nfc_alloc();

    NfcDevice* nfc_device = nfc_device_alloc();
    mu_assert(nfc_device_load(nfc_device, path), "nfc_device_load() failed\r\n");

    MfUltralightData* data =
        (MfUltralightData*)nfc_device_get_data(nfc_device, NfcProtocolMfUltralight);

    uint32_t features = mf_ultralight_get_feature_support_set(data->type);
    bool pwd_supported =
        mf_ultralight_support_feature(features, MfUltralightFeatureSupportPasswordAuth);
    uint8_t pwd_num = mf_ultralight_get_pwd_page_num(data->type);
    const uint8_t zero_pwd[4] = {0, 0, 0, 0};

    if(pwd_supported && !memcmp(data->page[pwd_num].data, zero_pwd, sizeof(zero_pwd))) {
        data->pages_read -= 2;
    }

    NfcListener* mfu_listener = nfc_listener_alloc(listener, NfcProtocolMfUltralight, data);

    nfc_listener_start(mfu_listener, NULL, NULL);

    MfUltralightData* mfu_data = mf_ultralight_alloc();
    MfUltralightError error = mf_ultralight_poller_sync_read_card(poller, mfu_data, NULL);
    mu_assert(error == MfUltralightErrorNone, "mf_ultralight_poller_sync_read_card() failed");

    nfc_listener_stop(mfu_listener);
    nfc_listener_free(mfu_listener);

    MfUltralightData* mfu_other_data =
        (MfUltralightData*)nfc_device_get_data(nfc_device, NfcProtocolMfUltralight);
    mu_assert(mf_ultralight_is_equal(mfu_data, mfu_other_data), "Data mismatch");

    mf_ultralight_free(mfu_data);
    nfc_device_free(nfc_device);
    nfc_free(listener);
    nfc_free(poller);
}

MU_TEST(mf_ultralight_11_reader) {
    mf_ultralight_reader_test(EXT_PATH("unit_tests/nfc/Ultralight_11.nfc"));
}

MU_TEST(mf_ultralight_21_reader) {
    mf_ultralight_reader_test(EXT_PATH("unit_tests/nfc/Ultralight_21.nfc"));
}

MU_TEST(mf_ultralight_c_reader) {
    mf_ultralight_reader_test(EXT_PATH("unit_tests/nfc/Ultralight_C.nfc"));
}

MU_TEST(ntag_215_reader) {
    mf_ultralight_reader_test(EXT_PATH("unit_tests/nfc/Ntag215.nfc"));
}

MU_TEST(ntag_216_reader) {
    mf_ultralight_reader_test(EXT_PATH("unit_tests/nfc/Ntag216.nfc"));
}

MU_TEST(ntag_213_locked_reader) {
    FURI_LOG_I(TAG, "Testing Ntag215 locked file");
    Nfc* poller = nfc_alloc();
    Nfc* listener = nfc_alloc();

    NfcDeviceData* nfc_device = nfc_device_alloc();
    mu_assert(
        nfc_device_load(nfc_device, EXT_PATH("unit_tests/nfc/Ntag213_locked.nfc")),
        "nfc_device_load() failed\r\n");

    NfcListener* mfu_listener = nfc_listener_alloc(
        listener,
        NfcProtocolMfUltralight,
        nfc_device_get_data(nfc_device, NfcProtocolMfUltralight));
    nfc_listener_start(mfu_listener, NULL, NULL);

    MfUltralightData* mfu_data = mf_ultralight_alloc();
    MfUltralightError error = mf_ultralight_poller_sync_read_card(poller, mfu_data, NULL);
    mu_assert(error == MfUltralightErrorNone, "mf_ultralight_poller_sync_read_card() failed");

    nfc_listener_stop(mfu_listener);
    nfc_listener_free(mfu_listener);

    MfUltralightConfigPages* config = NULL;
    const MfUltralightData* mfu_ref_data =
        nfc_device_get_data(nfc_device, NfcProtocolMfUltralight);
    mu_assert(
        mf_ultralight_get_config_page(mfu_ref_data, &config),
        "mf_ultralight_get_config_page() failed");
    uint16_t pages_locked = config->auth0;

    mu_assert(mfu_data->pages_read == pages_locked, "Unexpected pages read");

    mf_ultralight_free(mfu_data);
    nfc_device_free(nfc_device);
    nfc_free(listener);
    nfc_free(poller);
}

static void mf_ultralight_write(void) {
    Nfc* poller = nfc_alloc();
    Nfc* listener = nfc_alloc();

    NfcDevice* nfc_device = nfc_device_alloc();
    nfc_data_generator_fill_data(NfcDataGeneratorTypeMfUltralightEV1_21, nfc_device);

    NfcListener* mfu_listener = nfc_listener_alloc(
        listener,
        NfcProtocolMfUltralight,
        nfc_device_get_data(nfc_device, NfcProtocolMfUltralight));
    nfc_listener_start(mfu_listener, NULL, NULL);

    MfUltralightData* mfu_data = mf_ultralight_alloc();

    // Initial read
    MfUltralightError error = mf_ultralight_poller_sync_read_card(poller, mfu_data, NULL);
    mu_assert(error == MfUltralightErrorNone, "mf_ultralight_poller_sync_read_card() failed");

    mu_assert(
        mf_ultralight_is_equal(mfu_data, nfc_device_get_data(nfc_device, NfcProtocolMfUltralight)),
        "Data not matches");

    // Write random data
    for(size_t i = 5; i < 15; i++) {
        MfUltralightPage page = {};
        FURI_LOG_D(TAG, "Writing page %d", i);
        furi_hal_random_fill_buf(page.data, sizeof(MfUltralightPage));
        mfu_data->page[i] = page;
        error = mf_ultralight_poller_sync_write_page(poller, i, &page);
        mu_assert(error == MfUltralightErrorNone, "mf_ultralight_poller_sync_write_page() failed");
    }

    // Verification read
    error = mf_ultralight_poller_sync_read_card(poller, mfu_data, NULL);
    mu_assert(error == MfUltralightErrorNone, "mf_ultralight_poller_sync_read_card() failed");

    nfc_listener_stop(mfu_listener);
    const MfUltralightData* mfu_listener_data =
        nfc_listener_get_data(mfu_listener, NfcProtocolMfUltralight);

    mu_assert(mf_ultralight_is_equal(mfu_data, mfu_listener_data), "Data not matches");

    nfc_listener_free(mfu_listener);
    mf_ultralight_free(mfu_data);
    nfc_device_free(nfc_device);
    nfc_free(listener);
    nfc_free(poller);
}

static void mf_classic_reader(void) {
    Nfc* poller = nfc_alloc();
    Nfc* listener = nfc_alloc();

    NfcDevice* nfc_device = nfc_device_alloc();
    nfc_data_generator_fill_data(NfcDataGeneratorTypeMfClassic4k_7b, nfc_device);
    NfcListener* mfc_listener = nfc_listener_alloc(
        listener, NfcProtocolMfClassic, nfc_device_get_data(nfc_device, NfcProtocolMfClassic));
    nfc_listener_start(mfc_listener, NULL, NULL);

    MfClassicBlock block = {};
    MfClassicKey key = {.data = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff}};

    mf_classic_poller_sync_read_block(poller, 0, &key, MfClassicKeyTypeA, &block);

    nfc_listener_stop(mfc_listener);
    nfc_listener_free(mfc_listener);

    const MfClassicData* mfc_data = nfc_device_get_data(nfc_device, NfcProtocolMfClassic);
    mu_assert(memcmp(&mfc_data->block[0], &block, sizeof(MfClassicBlock)) == 0, "Data mismatch");

    nfc_device_free(nfc_device);
    nfc_free(listener);
    nfc_free(poller);
}

static void mf_classic_write(void) {
    Nfc* poller = nfc_alloc();
    Nfc* listener = nfc_alloc();

    NfcDevice* nfc_device = nfc_device_alloc();
    nfc_data_generator_fill_data(NfcDataGeneratorTypeMfClassic4k_7b, nfc_device);
    NfcListener* mfc_listener = nfc_listener_alloc(
        listener, NfcProtocolMfClassic, nfc_device_get_data(nfc_device, NfcProtocolMfClassic));
    nfc_listener_start(mfc_listener, NULL, NULL);

    MfClassicBlock block_write = {};
    MfClassicBlock block_read = {};
    furi_hal_random_fill_buf(block_write.data, sizeof(MfClassicBlock));
    MfClassicKey key = {.data = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff}};

    mf_classic_poller_sync_write_block(poller, 1, &key, MfClassicKeyTypeA, &block_write);
    mf_classic_poller_sync_read_block(poller, 1, &key, MfClassicKeyTypeA, &block_read);

    nfc_listener_stop(mfc_listener);
    nfc_listener_free(mfc_listener);

    mu_assert(memcmp(&block_read, &block_write, sizeof(MfClassicBlock)) == 0, "Data mismatch");

    nfc_device_free(nfc_device);
    nfc_free(listener);
    nfc_free(poller);
}

static void mf_classic_value_block(void) {
    Nfc* poller = nfc_alloc();
    Nfc* listener = nfc_alloc();

    NfcDevice* nfc_device = nfc_device_alloc();
    nfc_data_generator_fill_data(NfcDataGeneratorTypeMfClassic4k_7b, nfc_device);
    NfcListener* mfc_listener = nfc_listener_alloc(
        listener, NfcProtocolMfClassic, nfc_device_get_data(nfc_device, NfcProtocolMfClassic));
    nfc_listener_start(mfc_listener, NULL, NULL);

    MfClassicKey key = {.data = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff}};

    int32_t value = 228;
    MfClassicBlock block_write = {};
    mf_classic_value_to_block(value, 1, &block_write);

    MfClassicError error = MfClassicErrorNone;
    error = mf_classic_poller_sync_write_block(poller, 1, &key, MfClassicKeyTypeA, &block_write);
    mu_assert(error == MfClassicErrorNone, "Write failed");

    int32_t data = 200;
    int32_t new_value = 0;
    error =
        mf_classic_poller_sync_change_value(poller, 1, &key, MfClassicKeyTypeA, data, &new_value);
    mu_assert(error == MfClassicErrorNone, "Value increment failed");
    mu_assert(new_value == value + data, "Value not match");

    error =
        mf_classic_poller_sync_change_value(poller, 1, &key, MfClassicKeyTypeA, -data, &new_value);
    mu_assert(error == MfClassicErrorNone, "Value decrement failed");
    mu_assert(new_value == value, "Value not match");

    nfc_listener_stop(mfc_listener);
    nfc_listener_free(mfc_listener);
    nfc_device_free(nfc_device);
    nfc_free(listener);
    nfc_free(poller);
}

NfcCommand mf_classic_poller_send_frame_callback(NfcGenericEventEx event, void* context) {
    furi_check(event.poller);
    furi_check(event.parent_event_data);
    furi_check(context);

    NfcCommand command = NfcCommandContinue;
    MfClassicPoller* instance = event.poller;
    NfcTestMfClassicSendFrameTest* frame_test = context;
    Iso14443_3aPollerEvent* iso3_event = event.parent_event_data;

    MfClassicError error = MfClassicErrorNone;
    if(iso3_event->type == Iso14443_3aPollerEventTypeReady) {
        if(frame_test->state == NfcTestMfClassicSendFrameTestStateAuth) {
            MfClassicKey key = {
                .data = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
            };
            error = mf_classic_poller_auth(instance, 0, &key, MfClassicKeyTypeA, NULL, false);
            frame_test->state = (error == MfClassicErrorNone) ?
                                    NfcTestMfClassicSendFrameTestStateReadBlock :
                                    NfcTestMfClassicSendFrameTestStateFail;
        } else if(frame_test->state == NfcTestMfClassicSendFrameTestStateReadBlock) {
            do {
                const uint8_t read_block_cmd[] = {
                    0x30,
                    0x01,
                    0x8b,
                    0xb9,
                };
                bit_buffer_copy_bytes(frame_test->tx_buf, read_block_cmd, sizeof(read_block_cmd));

                error = mf_classic_poller_send_encrypted_frame(
                    instance, frame_test->tx_buf, frame_test->rx_buf, 200000);
                if(error != MfClassicErrorNone) break;
                if(bit_buffer_get_size_bytes(frame_test->rx_buf) != 18) {
                    error = MfClassicErrorProtocol;
                    break;
                }

                const uint8_t* rx_data = bit_buffer_get_data(frame_test->rx_buf);
                const uint8_t rx_data_ref[16] = {0};
                if(memcmp(rx_data, rx_data_ref, sizeof(rx_data_ref)) != 0) {
                    error = MfClassicErrorProtocol;
                    break;
                }
            } while(false);

            frame_test->state = (error == MfClassicErrorNone) ?
                                    NfcTestMfClassicSendFrameTestStateSuccess :
                                    NfcTestMfClassicSendFrameTestStateFail;
        } else if(frame_test->state == NfcTestMfClassicSendFrameTestStateSuccess) {
            command = NfcCommandStop;
        } else if(frame_test->state == NfcTestMfClassicSendFrameTestStateFail) {
            command = NfcCommandStop;
        }
    } else {
        frame_test->state = NfcTestMfClassicSendFrameTestStateFail;
        command = NfcCommandStop;
    }

    if(command == NfcCommandStop) {
        furi_thread_flags_set(frame_test->thread_id, NFC_TEST_FLAG_WORKER_DONE);
    }

    return command;
}

MU_TEST(mf_classic_send_frame_test) {
    Nfc* poller = nfc_alloc();
    Nfc* listener = nfc_alloc();

    NfcDevice* nfc_device = nfc_device_alloc();
    nfc_data_generator_fill_data(NfcDataGeneratorTypeMfClassic4k_7b, nfc_device);
    NfcListener* mfc_listener = nfc_listener_alloc(
        listener, NfcProtocolMfClassic, nfc_device_get_data(nfc_device, NfcProtocolMfClassic));
    nfc_listener_start(mfc_listener, NULL, NULL);

    NfcPoller* mfc_poller = nfc_poller_alloc(poller, NfcProtocolMfClassic);
    NfcTestMfClassicSendFrameTest context = {
        .state = NfcTestMfClassicSendFrameTestStateAuth,
        .thread_id = furi_thread_get_current_id(),
        .tx_buf = bit_buffer_alloc(32),
        .rx_buf = bit_buffer_alloc(32),
    };
    nfc_poller_start_ex(mfc_poller, mf_classic_poller_send_frame_callback, &context);

    uint32_t flag =
        furi_thread_flags_wait(NFC_TEST_FLAG_WORKER_DONE, FuriFlagWaitAny, FuriWaitForever);
    mu_assert(flag == NFC_TEST_FLAG_WORKER_DONE, "Wrong thread flag");
    nfc_poller_stop(mfc_poller);
    nfc_poller_free(mfc_poller);

    mu_assert(
        context.state == NfcTestMfClassicSendFrameTestStateSuccess, "Wrong test state at the end");

    bit_buffer_free(context.tx_buf);
    bit_buffer_free(context.rx_buf);
    nfc_listener_stop(mfc_listener);
    nfc_listener_free(mfc_listener);
    nfc_device_free(nfc_device);
    nfc_free(listener);
    nfc_free(poller);
}

MU_TEST(mf_classic_dict_test) {
    Storage* storage = furi_record_open(RECORD_STORAGE);
    if(storage_common_stat(storage, NFC_APP_MF_CLASSIC_DICT_UNIT_TEST_PATH, NULL) == FSE_OK) {
        mu_assert(
            storage_simply_remove(storage, NFC_APP_MF_CLASSIC_DICT_UNIT_TEST_PATH),
            "Remove test dict failed");
    }

    KeysDict* dict = keys_dict_alloc(
        NFC_APP_MF_CLASSIC_DICT_UNIT_TEST_PATH, KeysDictModeOpenAlways, sizeof(MfClassicKey));
    mu_assert(dict != NULL, "keys_dict_alloc() failed");

    size_t dict_keys_total = keys_dict_get_total_keys(dict);
    mu_assert(dict_keys_total == 0, "keys_dict_keys_total() failed");

    const uint32_t test_key_num = 30;
    MfClassicKey* key_arr_ref = malloc(test_key_num * sizeof(MfClassicKey));
    for(size_t i = 0; i < test_key_num; i++) {
        furi_hal_random_fill_buf(key_arr_ref[i].data, sizeof(MfClassicKey));
        mu_assert(
            keys_dict_add_key(dict, key_arr_ref[i].data, sizeof(MfClassicKey)), "add key failed");

        size_t dict_keys_total = keys_dict_get_total_keys(dict);
        mu_assert(dict_keys_total == (i + 1), "keys_dict_keys_total() failed");
    }

    keys_dict_free(dict);

    dict = keys_dict_alloc(
        NFC_APP_MF_CLASSIC_DICT_UNIT_TEST_PATH, KeysDictModeOpenAlways, sizeof(MfClassicKey));
    mu_assert(dict != NULL, "keys_dict_alloc() failed");

    dict_keys_total = keys_dict_get_total_keys(dict);
    mu_assert(dict_keys_total == test_key_num, "keys_dict_keys_total() failed");

    MfClassicKey key_dut = {};
    size_t key_idx = 0;
    while(keys_dict_get_next_key(dict, key_dut.data, sizeof(MfClassicKey))) {
        mu_assert(
            memcmp(key_arr_ref[key_idx].data, key_dut.data, sizeof(MfClassicKey)) == 0,
            "Loaded key data mismatch");
        key_idx++;
    }

    uint32_t delete_keys_idx[] = {1, 3, 9, 11, 19, 27};

    for(size_t i = 0; i < COUNT_OF(delete_keys_idx); i++) {
        MfClassicKey* key = &key_arr_ref[delete_keys_idx[i]];
        mu_assert(
            keys_dict_is_key_present(dict, key->data, sizeof(MfClassicKey)),
            "keys_dict_is_key_present() failed");
        mu_assert(
            keys_dict_delete_key(dict, key->data, sizeof(MfClassicKey)),
            "keys_dict_delete_key() failed");
    }

    dict_keys_total = keys_dict_get_total_keys(dict);
    mu_assert(
        dict_keys_total == test_key_num - COUNT_OF(delete_keys_idx),
        "keys_dict_keys_total() failed");

    keys_dict_free(dict);
    free(key_arr_ref);

    mu_assert(
        storage_simply_remove(storage, NFC_APP_MF_CLASSIC_DICT_UNIT_TEST_PATH),
        "Remove test dict failed");
}

static FelicaError
    felica_do_request_response(FelicaData* felica_data, const FelicaCardKey* card_key) {
    NfcDeviceData* nfc_device = nfc_device_alloc();

    FelicaError error = FelicaErrorNone;
    if(!nfc_device_load(nfc_device, EXT_PATH("unit_tests/nfc/Felica.nfc"))) {
        error = FelicaErrorNotPresent;
    } else {
        Nfc* poller = nfc_alloc();
        Nfc* listener = nfc_alloc();
        NfcListener* felica_listener = nfc_listener_alloc(
            listener, NfcProtocolFelica, nfc_device_get_data(nfc_device, NfcProtocolFelica));
        nfc_listener_start(felica_listener, NULL, NULL);

        error = felica_poller_sync_read(poller, felica_data, card_key);

        nfc_listener_stop(felica_listener);
        nfc_listener_free(felica_listener);

        nfc_free(listener);
        nfc_free(poller);
    }

    nfc_device_free(nfc_device);
    return error;
}

MU_TEST(felica_read) {
    FelicaData* felica_data = felica_alloc();
    FelicaError error = felica_do_request_response(felica_data, NULL);
    mu_assert(error == FelicaErrorNone, "felica_poller() failed");
    mu_assert(felica_data->data.fs.spad[4].SF1 == 0x01, "block[4].SF1 != 0x01");
    mu_assert(felica_data->data.fs.spad[4].SF2 == 0xB1, "block[4].SF2 != 0xB1");

    felica_free(felica_data);
}

// Minimal check of the FeliCa file format v3: no radio involved, just parsing
MU_TEST(felica_standard_file_test) {
    NfcDevice* nfc_device = nfc_device_alloc();
    mu_assert(
        nfc_device_load(nfc_device, EXT_PATH("unit_tests/nfc/Felica_Standard_with_keys.nfc")),
        "nfc_device_load() failed");

    const FelicaData* data = nfc_device_get_data(nfc_device, NfcProtocolFelica);
    mu_assert(data->workflow_type == FelicaStandard, "workflow_type != FelicaStandard");
    mu_assert(simple_array_get_count(data->systems) == 1, "system count != 1");

    const FelicaSystem* system = simple_array_cget(data->systems, 0);
    mu_assert(system->system_code == 0x0003, "system_code != 0x0003");
    mu_assert(system->key_version == 0x0001, "system key_version != 0x0001");

    mu_assert(simple_array_get_count(system->areas) == 1, "area count != 1");
    const FelicaArea* area = simple_array_cget(system->areas, 0);
    mu_assert(area->code == 0x0000, "area code != 0x0000");
    mu_assert(area->end_code == 0xFFFE, "area end_code != 0xFFFE");
    mu_assert(area->key_version == 0x0002, "area key_version != 0x0002");

    mu_assert(simple_array_get_count(system->services) == 2, "service count != 2");
    const FelicaService* service0 = simple_array_cget(system->services, 0);
    mu_assert(service0->code == 0x0009, "service[0] code != 0x0009");
    mu_assert(service0->key_version == 0x0003, "service[0] key_version != 0x0003");
    const FelicaService* service1 = simple_array_cget(system->services, 1);
    mu_assert(service1->code == 0x000B, "service[1] code != 0x000B");
    mu_assert(service1->key_version == 0x0004, "service[1] key_version != 0x0004");

    nfc_device_free(nfc_device);
}

// Version 2 files carry neither area end codes nor key versions
MU_TEST(felica_standard_v2_file_test) {
    NfcDevice* nfc_device = nfc_device_alloc();
    mu_assert(
        nfc_device_load(nfc_device, EXT_PATH("unit_tests/nfc/Felica_Standard_v2.nfc")),
        "nfc_device_load() failed");

    const FelicaData* data = nfc_device_get_data(nfc_device, NfcProtocolFelica);
    mu_assert(data->workflow_type == FelicaStandard, "workflow_type != FelicaStandard");
    mu_assert(simple_array_get_count(data->systems) == 1, "system count != 1");

    const FelicaSystem* system = simple_array_cget(data->systems, 0);
    mu_assert(system->system_code == 0x0003, "system_code != 0x0003");
    mu_assert(system->key_version == FELICA_KEY_VERSION_UNKNOWN, "system key_version is known");

    mu_assert(simple_array_get_count(system->areas) == 1, "area count != 1");
    const FelicaArea* area = simple_array_cget(system->areas, 0);
    mu_assert(area->code == 0x0000, "area code != 0x0000");
    mu_assert(area->end_code == FELICA_AREA_END_CODE_UNKNOWN, "area end_code is known");
    mu_assert(area->key_version == FELICA_KEY_VERSION_UNKNOWN, "area key_version is known");
    mu_assert(area->first_idx == 0, "area first_idx != 0");
    mu_assert(area->last_idx == 1, "area last_idx != 1");

    mu_assert(simple_array_get_count(system->services) == 2, "service count != 2");
    const FelicaService* service0 = simple_array_cget(system->services, 0);
    mu_assert(service0->code == 0x0009, "service[0] code != 0x0009");
    mu_assert(service0->key_version == FELICA_KEY_VERSION_UNKNOWN, "service[0] key_version known");
    const FelicaService* service1 = simple_array_cget(system->services, 1);
    mu_assert(service1->code == 0x000B, "service[1] code != 0x000B");
    mu_assert(service1->key_version == FELICA_KEY_VERSION_UNKNOWN, "service[1] key_version known");

    mu_assert(simple_array_get_count(system->public_blocks) == 2, "public block count != 2");

    nfc_device_free(nfc_device);
}

// Version 3 files stored the root area key version in the system field, so it is not trusted
MU_TEST(felica_standard_v3_file_test) {
    NfcDevice* nfc_device = nfc_device_alloc();
    mu_assert(
        nfc_device_load(nfc_device, EXT_PATH("unit_tests/nfc/Felica_Standard_v3.nfc")),
        "nfc_device_load() failed");

    const FelicaData* data = nfc_device_get_data(nfc_device, NfcProtocolFelica);
    mu_assert(data->workflow_type == FelicaStandard, "workflow_type != FelicaStandard");
    mu_assert(simple_array_get_count(data->systems) == 1, "system count != 1");

    const FelicaSystem* system = simple_array_cget(data->systems, 0);
    mu_assert(system->system_code == 0x0003, "system_code != 0x0003");
    mu_assert(system->key_version == FELICA_KEY_VERSION_UNKNOWN, "system key_version is known");

    mu_assert(simple_array_get_count(system->areas) == 1, "area count != 1");
    const FelicaArea* area = simple_array_cget(system->areas, 0);
    mu_assert(area->code == 0x0000, "area code != 0x0000");
    mu_assert(area->end_code == 0xFFFE, "area end_code != 0xFFFE");
    mu_assert(area->key_version == 0x0002, "area key_version != 0x0002");

    mu_assert(simple_array_get_count(system->services) == 2, "service count != 2");
    const FelicaService* service0 = simple_array_cget(system->services, 0);
    mu_assert(service0->key_version == 0x0003, "service[0] key_version != 0x0003");
    const FelicaService* service1 = simple_array_cget(system->services, 1);
    mu_assert(service1->key_version == 0x0004, "service[1] key_version != 0x0004");

    nfc_device_free(nfc_device);
}

MU_TEST(felica_standard_read) {
    NfcDeviceData* nfc_device = nfc_device_alloc();
    mu_assert(
        nfc_device_load(nfc_device, EXT_PATH("unit_tests/nfc/Felica_Standard_with_keys.nfc")),
        "nfc_device_load() failed");

    Nfc* poller = nfc_alloc();
    Nfc* listener = nfc_alloc();
    NfcListener* felica_listener = nfc_listener_alloc(
        listener, NfcProtocolFelica, nfc_device_get_data(nfc_device, NfcProtocolFelica));
    nfc_listener_start(felica_listener, NULL, NULL);

    FelicaData* felica_data = felica_alloc();
    FelicaError error = felica_poller_sync_read(poller, felica_data, NULL);

    nfc_listener_stop(felica_listener);
    nfc_listener_free(felica_listener);
    nfc_free(listener);
    nfc_free(poller);
    nfc_device_free(nfc_device);

    mu_assert(error == FelicaErrorNone, "felica_poller_sync_read() failed");
    mu_assert(simple_array_get_count(felica_data->systems) == 1, "system count != 1");

    const FelicaSystem* system = simple_array_cget(felica_data->systems, 0);
    mu_assert(system->key_version == 0x0001, "system key_version != 0x0001");

    mu_assert(simple_array_get_count(system->areas) == 1, "area count != 1");
    const FelicaArea* area = simple_array_cget(system->areas, 0);
    mu_assert(area->code == 0x0000, "area code != 0x0000");
    mu_assert(area->key_version == 0x0002, "area key_version != 0x0002");

    mu_assert(simple_array_get_count(system->services) == 2, "service count != 2");
    const FelicaService* service0 = simple_array_cget(system->services, 0);
    mu_assert(service0->code == 0x0009, "service[0] code != 0x0009");
    mu_assert(service0->key_version == 0x0003, "service[0] key_version != 0x0003");
    const FelicaService* service1 = simple_array_cget(system->services, 1);
    mu_assert(service1->code == 0x000B, "service[1] code != 0x000B");
    mu_assert(service1->key_version == 0x0004, "service[1] key_version != 0x0004");

    mu_assert(simple_array_get_count(system->public_blocks) == 2, "public block count != 2");

    const FelicaPublicBlock* pb0 = simple_array_cget(system->public_blocks, 0);
    mu_assert(pb0->service_code == 0x0009, "block[0] service_code != 0x0009");
    mu_assert(pb0->block_idx == 0, "block[0] block_idx != 0");
    static const uint8_t expected_block0[FELICA_DATA_BLOCK_SIZE] = {
        0x01,
        0x02,
        0x03,
        0x04,
        0x05,
        0x06,
        0x07,
        0x08,
        0x09,
        0x0A,
        0x0B,
        0x0C,
        0x0D,
        0x0E,
        0x0F,
        0x10};
    mu_assert(
        memcmp(pb0->block.data, expected_block0, FELICA_DATA_BLOCK_SIZE) == 0,
        "block[0] data mismatch");

    const FelicaPublicBlock* pb1 = simple_array_cget(system->public_blocks, 1);
    mu_assert(pb1->service_code == 0x000B, "block[1] service_code != 0x000B");
    mu_assert(pb1->block_idx == 0, "block[1] block_idx != 0");
    static const uint8_t expected_block1[FELICA_DATA_BLOCK_SIZE] = {
        0xA1,
        0xA2,
        0xA3,
        0xA4,
        0xA5,
        0xA6,
        0xA7,
        0xA8,
        0xA9,
        0xAA,
        0xAB,
        0xAC,
        0xAD,
        0xAE,
        0xAF,
        0xB0};
    mu_assert(
        memcmp(pb1->block.data, expected_block1, FELICA_DATA_BLOCK_SIZE) == 0,
        "block[1] data mismatch");

    felica_free(felica_data);
}

MU_TEST(felica_standard_hex_block_index_load) {
    NfcDevice* nfc_device = nfc_device_alloc();
    mu_assert(
        nfc_device_load(nfc_device, EXT_PATH("unit_tests/nfc/Felica_Standard_hex_block_index.nfc")),
        "nfc_device_load() failed");

    const FelicaData* felica_data = nfc_device_get_data(nfc_device, NfcProtocolFelica);
    const FelicaSystem* system = simple_array_cget(felica_data->systems, 0);
    mu_assert(simple_array_get_count(system->public_blocks) == 31, "public block count != 31");
    const FelicaPublicBlock* block_0a = simple_array_cget(system->public_blocks, 21);
    mu_assert(block_0a->service_code == 0x090F, "block[0A] service_code != 0x090F");
    mu_assert(block_0a->block_idx == 0x0A, "block[0A] block_idx != 0x0A");
    for(size_t i = 0; i < FELICA_DATA_BLOCK_SIZE; i++) {
        mu_assert(block_0a->block.data[i] == 0x0A, "block[0A] data mismatch");
    }

    const FelicaPublicBlock* block_0e = simple_array_cget(system->public_blocks, 25);
    mu_assert(block_0e->block_idx == 0x0E, "block[0E] block_idx != 0x0E");
    const FelicaPublicBlock* block_13 = simple_array_cget(system->public_blocks, 30);
    mu_assert(block_13->block_idx == 0x13, "block[13] block_idx != 0x13");

    nfc_device_free(nfc_device);
}

MU_TEST(felica_standard_duplicate_block_rejected) {
    NfcDevice* nfc_device = nfc_device_alloc();
    mu_assert(
        !nfc_device_load(
            nfc_device, EXT_PATH("unit_tests/nfc/Felica_Standard_duplicate_block.nfc")),
        "duplicate public block was accepted");
    nfc_device_free(nfc_device);
}

/* FeliCa Standard listener: modes and System selection.
 *
 * The card below has System 0 (0003) and System 1 (FE00). System 1's IDm is the base
 * IDm with 1 in the upper nibble of byte 0 (felica_listener_get_system_idm()).
 * Mode 1/2 are entered with felica_listener_set_mode(), standing in for a successful
 * Authentication1/2. */

#define FELICA_TEST_SYSTEM_CODE_0 (0x0003U)
#define FELICA_TEST_SYSTEM_CODE_1 (0xFE00U)
#define FELICA_TEST_SERVICE_CODE  (0x100BU) // random, read-only, no authentication
#define FELICA_TEST_BUFFER_SIZE   (255U + 2U) // a full frame and its CRC
#define FELICA_TEST_FWT_FC        (200000U)

static const uint8_t felica_test_idm[FELICA_IDM_SIZE] =
    {0x01, 0x01, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC};
static const uint8_t felica_test_idm_system_1[FELICA_IDM_SIZE] =
    {0x11, 0x01, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC};
static const uint8_t felica_test_pmm[FELICA_PMM_SIZE] =
    {0x01, 0x20, 0x22, 0x04, 0x27, 0x67, 0x4D, 0x00};

static FelicaData* felica_test_standard_data_alloc(void) {
    FelicaData* data = felica_alloc();
    felica_reset(data);
    data->workflow_type = FelicaStandard;
    memcpy(data->idm.data, felica_test_idm, FELICA_IDM_SIZE);
    memcpy(data->pmm.data, felica_test_pmm, FELICA_PMM_SIZE);

    simple_array_init(data->systems, 2);
    FelicaSystem* system0 = simple_array_get(data->systems, 0);
    system0->system_code = FELICA_TEST_SYSTEM_CODE_0;
    system0->system_code_idx = 0;
    FelicaSystem* system1 = simple_array_get(data->systems, 1);
    system1->system_code = FELICA_TEST_SYSTEM_CODE_1;
    system1->system_code_idx = 1;

    // System 0: root area, one readable service with one block
    simple_array_init(system0->areas, 1);
    FelicaArea* area = simple_array_get(system0->areas, 0);
    area->code = 0x0000;
    area->end_code = 0xFFFE;
    simple_array_init(system0->services, 1);
    FelicaService* service = simple_array_get(system0->services, 0);
    service->code = FELICA_TEST_SERVICE_CODE;
    service->attr = FELICA_TEST_SERVICE_CODE & 0x3F;
    simple_array_init(system0->public_blocks, 1);
    FelicaPublicBlock* block = simple_array_get(system0->public_blocks, 0);
    block->service_code = FELICA_TEST_SERVICE_CODE;
    block->block_idx = 0;
    memset(block->block.data, 0x5A, FELICA_DATA_BLOCK_SIZE);

    return data;
}

static FelicaListener* felica_test_listener_alloc(Nfc* nfc, FelicaData* data) {
    // Built by hand (as felica_listener_alloc() would) so the test can drive the mode.
    FelicaListener* listener = malloc(sizeof(FelicaListener));
    listener->nfc = nfc;
    listener->data = data;
    listener->tx_buffer = bit_buffer_alloc(FELICA_TEST_BUFFER_SIZE);
    listener->rx_buffer = bit_buffer_alloc(FELICA_TEST_BUFFER_SIZE);
    // A FeliCa Standard card answers every Polling itself: the chip's automatic SENSF_RES
    // is turned off explicitly, as felica_listener_alloc() does.
    listener->mode = FELICA_LISTENER_MODE_0;
    listener->sensf_res_enabled = felica_listener_chip_answers_polling(listener);
    nfc_felica_listener_set_sensf_res_enabled(nfc, listener->sensf_res_enabled);
    return listener;
}

static void felica_test_listener_free(FelicaListener* listener) {
    bit_buffer_free(listener->tx_buffer);
    bit_buffer_free(listener->rx_buffer);
    free(listener);
}

/* Listener on the mock NFC transport, frames sent from the test thread. */
typedef struct {
    Nfc* listener_nfc;
    Nfc* poller_nfc;
    FelicaData* data;
    FelicaListener* listener;
    BitBuffer* tx;
    BitBuffer* rx;
} FelicaTestBench;

static NfcCommand felica_test_listener_callback(NfcEvent event, void* context) {
    NfcGenericEvent generic_event = {
        .protocol = NfcProtocolInvalid,
        .instance = NULL,
        .event_data = &event,
    };
    return nfc_listener_felica.run(generic_event, context);
}

static NfcCommand felica_test_poller_callback(NfcEvent event, void* context) {
    UNUSED(event);
    UNUSED(context);
    // Only needed to open the poller side of the mock transport: frames go out
    // through nfc_poller_trx() from the test thread.
    return NfcCommandStop;
}

static void felica_test_bench_free(FelicaTestBench* bench);

// A failed mu_assert() returns from its test without freeing the bench. Its two mock NFC
// instances would then still be running when the next test starts its own and the run
// would hang, so the leftover is torn down first.
static FelicaTestBench* felica_test_bench_current = NULL;

static FelicaTestBench* felica_test_bench_alloc(void) {
    if(felica_test_bench_current) felica_test_bench_free(felica_test_bench_current);

    FelicaTestBench* bench = malloc(sizeof(FelicaTestBench));
    felica_test_bench_current = bench;
    bench->data = felica_test_standard_data_alloc();
    bench->listener_nfc = nfc_alloc();
    bench->poller_nfc = nfc_alloc();
    bench->tx = bit_buffer_alloc(FELICA_TEST_BUFFER_SIZE);
    bench->rx = bit_buffer_alloc(FELICA_TEST_BUFFER_SIZE);

    nfc_config(bench->listener_nfc, NfcModeListener, NfcTechFelica);
    // As in felica_listener_alloc(): the chip's own SENSF_RES is programmed with SYS_C
    // (0000 for a Standard dump) but, for a Standard dump, never enabled.
    nfc_felica_listener_set_sensf_res_data(
        bench->listener_nfc,
        felica_test_idm,
        FELICA_IDM_SIZE,
        felica_test_pmm,
        FELICA_PMM_SIZE,
        0x0000);
    bench->listener = felica_test_listener_alloc(bench->listener_nfc, bench->data);
    nfc_start(bench->listener_nfc, felica_test_listener_callback, bench->listener);

    nfc_config(bench->poller_nfc, NfcModePoller, NfcTechFelica);
    nfc_start(bench->poller_nfc, felica_test_poller_callback, NULL);

    return bench;
}

static void felica_test_bench_free(FelicaTestBench* bench) {
    if(felica_test_bench_current == bench) felica_test_bench_current = NULL;
    nfc_stop(bench->poller_nfc);
    nfc_stop(bench->listener_nfc);
    felica_test_listener_free(bench->listener);
    nfc_free(bench->poller_nfc);
    nfc_free(bench->listener_nfc);
    bit_buffer_free(bench->tx);
    bit_buffer_free(bench->rx);
    felica_free(bench->data);
    free(bench);
}

// Sends one frame (given without CRC). Returns true if the card answered; the answer,
// CRC removed, is then in bench->rx.
static bool felica_test_exchange(FelicaTestBench* bench, const uint8_t* frame, size_t len) {
    bit_buffer_copy_bytes(bench->tx, frame, len);
    felica_crc_append(bench->tx);
    bit_buffer_reset(bench->rx);
    if(nfc_poller_trx(bench->poller_nfc, bench->tx, bench->rx, FELICA_TEST_FWT_FC) !=
       NfcErrorNone) {
        return false;
    }
    if(!felica_crc_check(bench->rx)) return false;
    felica_crc_trim(bench->rx);
    return true;
}

// Polling FFFF in Mode 0: answered by the listener with System 0's IDm
static bool felica_test_activate(FelicaTestBench* bench) {
    const uint8_t polling[] = {0x06, FELICA_CMD_POLLING, 0xFF, 0xFF, 0x00, 0x00};
    if(!felica_test_exchange(bench, polling, sizeof(polling))) return false;
    const uint8_t* resp = bit_buffer_get_data(bench->rx);
    return bit_buffer_get_size_bytes(bench->rx) == 18 && resp[1] == 0x01 &&
           memcmp(resp + 2, felica_test_idm, FELICA_IDM_SIZE) == 0;
}

// Request Response to `idm`. Returns the reported mode, or -1 without a valid answer.
static int felica_test_request_response(FelicaTestBench* bench, const uint8_t* idm) {
    uint8_t frame[10] = {sizeof(frame), FELICA_CMD_REQUEST_RESPONSE};
    memcpy(frame + 2, idm, FELICA_IDM_SIZE);
    if(!felica_test_exchange(bench, frame, sizeof(frame))) return -1;
    const uint8_t* resp = bit_buffer_get_data(bench->rx);
    if(bit_buffer_get_size_bytes(bench->rx) != 11 || resp[0] != 11 ||
       resp[1] != FELICA_CMD_REQUEST_RESPONSE_RESP ||
       memcmp(resp + 2, idm, FELICA_IDM_SIZE) != 0) {
        return -1;
    }
    return resp[10];
}

MU_TEST(felica_mode2_polling_suppressed_until_field_off) {
    Nfc* nfc = nfc_alloc();
    FelicaData* data = felica_test_standard_data_alloc();
    FelicaListener* listener = felica_test_listener_alloc(nfc, data);
    felica_listener_set_mode(listener, FELICA_LISTENER_MODE_2);
    listener->auth_service_count = 1;

    // FFFF resolves to System 0, the current System: not accepted outside Mode 0
    const uint8_t polling[] = {6, FELICA_CMD_POLLING, 0xFF, 0xFF, 0, 0};
    BitBuffer* rx_buffer = bit_buffer_alloc(16);
    bit_buffer_append_bytes(rx_buffer, polling, sizeof(polling));
    felica_crc_append(rx_buffer);

    NfcEvent nfc_event = {
        .type = NfcEventTypeRxEnd,
        .data.buffer = rx_buffer,
    };
    NfcGenericEvent generic_event = {
        .protocol = NfcProtocolInvalid,
        .event_data = &nfc_event,
    };
    mu_assert(
        nfc_listener_felica.run(generic_event, listener) == NfcCommandReset,
        "Mode 2 Polling returned an unexpected command");
    mu_assert(bit_buffer_get_size(rx_buffer) == 0, "Mode 2 Polling was not consumed");
    mu_assert(listener->mode == FELICA_LISTENER_MODE_2, "Mode changed while suppressing Polling");
    mu_assert(listener->auth_service_count == 1, "Session changed while suppressing Polling");
    mu_assert(!listener->sensf_res_enabled, "Hardware Polling answers enabled in Mode 2");

    listener->current_system_idx = 1;
    nfc_event.type = NfcEventTypeFieldOff;
    nfc_listener_felica.run(generic_event, listener);
    mu_assert(listener->mode == FELICA_LISTENER_MODE_0, "Field Off did not restore Mode 0");
    mu_assert(listener->current_system_idx == 0, "Field Off did not select System 0");
    mu_assert(listener->auth_service_count == 0, "Field Off did not clear authentication state");
    mu_assert(!listener->sensf_res_enabled, "Field Off enabled hardware Polling answers");

    bit_buffer_free(rx_buffer);
    felica_test_listener_free(listener);
    felica_free(data);
    nfc_free(nfc);
}

MU_TEST(felica_request_response_reports_mode) {
    FelicaTestBench* bench = felica_test_bench_alloc();
    FelicaListener* listener = bench->listener;

    mu_assert(felica_test_activate(bench), "Polling FFFF not answered");
    mu_assert(felica_test_request_response(bench, felica_test_idm) == 0, "Mode 0 not reported");

    felica_listener_set_mode(listener, FELICA_LISTENER_MODE_1);
    mu_assert(felica_test_request_response(bench, felica_test_idm) == 1, "Mode 1 not reported");
    mu_assert(listener->mode == FELICA_LISTENER_MODE_1, "Request Response changed Mode 1");

    felica_listener_set_mode(listener, FELICA_LISTENER_MODE_2);
    mu_assert(felica_test_request_response(bench, felica_test_idm) == 2, "Mode 2 not reported");
    mu_assert(listener->mode == FELICA_LISTENER_MODE_2, "Request Response changed Mode 2");

    // Bytes past the end of the layout are ignored, as on a real RC-S104 transit card
    uint8_t longer[11] = {sizeof(longer), FELICA_CMD_REQUEST_RESPONSE};
    memcpy(longer + 2, felica_test_idm, FELICA_IDM_SIZE);
    mu_assert(
        felica_test_exchange(bench, longer, sizeof(longer)),
        "Request Response with a trailing byte was not answered");

    // A frame too short for its IDm gets no response
    longer[0] = sizeof(longer) - 2;
    mu_assert(
        !felica_test_exchange(bench, longer, sizeof(longer) - 2),
        "Truncated Request Response was answered");

    felica_test_bench_free(bench);
}

MU_TEST(felica_read_without_encryption_only_in_mode_0) {
    FelicaTestBench* bench = felica_test_bench_alloc();
    FelicaListener* listener = bench->listener;

    // 06 IDm, 1 service (100B), 1 block (2-byte element, block 0)
    uint8_t read[16] = {sizeof(read), FELICA_CMD_READ_WITHOUT_ENCRYPTION};
    memcpy(read + 2, felica_test_idm, FELICA_IDM_SIZE);
    const uint8_t tail[] = {
        0x01,
        FELICA_TEST_SERVICE_CODE & 0xFF,
        FELICA_TEST_SERVICE_CODE >> 8,
        0x01,
        0x80,
        0x00,
    };
    memcpy(read + 10, tail, sizeof(tail));

    felica_listener_set_mode(listener, FELICA_LISTENER_MODE_1);
    mu_assert(!felica_test_exchange(bench, read, sizeof(read)), "Read answered in Mode 1");
    mu_assert(listener->mode == FELICA_LISTENER_MODE_1, "Rejected Read changed Mode 1");

    felica_listener_set_mode(listener, FELICA_LISTENER_MODE_2);
    mu_assert(!felica_test_exchange(bench, read, sizeof(read)), "Read answered in Mode 2");
    mu_assert(listener->mode == FELICA_LISTENER_MODE_2, "Rejected Read changed Mode 2");

    felica_listener_set_mode(listener, FELICA_LISTENER_MODE_0);
    mu_assert(felica_test_activate(bench), "Polling FFFF not answered");
    mu_assert(felica_test_exchange(bench, read, sizeof(read)), "Read not answered in Mode 0");
    const uint8_t* resp = bit_buffer_get_data(bench->rx);
    mu_assert(
        resp[1] == FELICA_CMD_READ_WITHOUT_ENCRYPTION + 1 &&
            memcmp(resp + 2, felica_test_idm, FELICA_IDM_SIZE) == 0,
        "Unexpected Read response");
    mu_assert(listener->mode == FELICA_LISTENER_MODE_0, "Read left Mode 0");

    felica_test_bench_free(bench);
}

MU_TEST(felica_reset_mode_returns_to_mode_0) {
    FelicaTestBench* bench = felica_test_bench_alloc();
    FelicaListener* listener = bench->listener;

    felica_listener_set_mode(listener, FELICA_LISTENER_MODE_2);
    listener->auth_service_count = 1;
    listener->auth_area_count = 1;
    listener->des_comm_counter = 5;

    uint8_t reset[12] = {sizeof(reset), FELICA_CMD_RESET_MODE};
    memcpy(reset + 2, felica_test_idm, FELICA_IDM_SIZE);

    // Without the two reserved bytes the request is malformed and ignored
    reset[0] = sizeof(reset) - 1;
    mu_assert(!felica_test_exchange(bench, reset, sizeof(reset) - 1), "Short Reset Mode answered");
    mu_assert(listener->mode == FELICA_LISTENER_MODE_2, "Short Reset Mode changed the mode");
    reset[0] = sizeof(reset);

    mu_assert(felica_test_exchange(bench, reset, sizeof(reset)), "Reset Mode not answered");
    const uint8_t* resp = bit_buffer_get_data(bench->rx);
    mu_assert(bit_buffer_get_size_bytes(bench->rx) == 12, "Reset Mode response length");
    mu_assert(resp[0] == 12 && resp[1] == FELICA_CMD_RESET_MODE_RESP, "Reset Mode response code");
    mu_assert(memcmp(resp + 2, felica_test_idm, FELICA_IDM_SIZE) == 0, "Reset Mode response IDm");
    mu_assert(resp[10] == 0x00 && resp[11] == 0x00, "Reset Mode status flags");

    mu_assert(listener->mode == FELICA_LISTENER_MODE_0, "Reset Mode did not enter Mode 0");
    mu_assert(listener->current_system_idx == 0, "Reset Mode changed the System");
    mu_assert(listener->auth_service_count == 0, "Reset Mode kept the session");
    mu_assert(listener->auth_area_count == 0, "Reset Mode kept the Authentication1 list");
    mu_assert(listener->des_comm_counter == 0, "Reset Mode kept the command counter");
    mu_assert(!listener->sensf_res_enabled, "Reset Mode enabled hardware Polling answers");

    felica_test_bench_free(bench);
}

MU_TEST(felica_polling_other_system_switches_to_mode_0) {
    FelicaTestBench* bench = felica_test_bench_alloc();
    FelicaListener* listener = bench->listener;

    felica_listener_set_mode(listener, FELICA_LISTENER_MODE_2);
    listener->auth_service_count = 1;

    // The current System is not answered outside Mode 0
    const uint8_t polling_system_0[] = {0x06, FELICA_CMD_POLLING, 0x00, 0x03, 0x01, 0x00};
    mu_assert(
        !felica_test_exchange(bench, polling_system_0, sizeof(polling_system_0)),
        "Polling for the current System answered in Mode 2");
    mu_assert(listener->mode == FELICA_LISTENER_MODE_2, "Ignored Polling changed the mode");

    // Another System is: switch to it in Mode 0 and answer with its IDm
    const uint8_t polling_system_1[] = {0x06, FELICA_CMD_POLLING, 0xFE, 0x00, 0x01, 0x00};
    mu_assert(
        felica_test_exchange(bench, polling_system_1, sizeof(polling_system_1)),
        "Polling for another System not answered in Mode 2");
    const uint8_t* resp = bit_buffer_get_data(bench->rx);
    mu_assert(bit_buffer_get_size_bytes(bench->rx) == 20 && resp[0] == 20, "Polling length");
    mu_assert(resp[1] == 0x01, "Polling response code");
    mu_assert(memcmp(resp + 2, felica_test_idm_system_1, FELICA_IDM_SIZE) == 0, "System 1 IDm");
    mu_assert(memcmp(resp + 10, felica_test_pmm, FELICA_PMM_SIZE) == 0, "PMm");
    mu_assert(resp[18] == 0xFE && resp[19] == 0x00, "System Code request data");

    mu_assert(listener->current_system_idx == 1, "Polling did not switch to System 1");
    mu_assert(listener->mode == FELICA_LISTENER_MODE_0, "System switch did not enter Mode 0");
    mu_assert(listener->auth_service_count == 0, "System switch kept the session");

    felica_test_bench_free(bench);
}

MU_TEST(felica_command_to_other_system_idm_switches) {
    FelicaTestBench* bench = felica_test_bench_alloc();
    FelicaListener* listener = bench->listener;

    felica_listener_set_mode(listener, FELICA_LISTENER_MODE_1);
    listener->auth_service_count = 1;

    // An IDm no System has is ignored
    uint8_t unknown_idm[FELICA_IDM_SIZE];
    memcpy(unknown_idm, felica_test_idm, FELICA_IDM_SIZE);
    unknown_idm[7] ^= 0xFF;
    mu_assert(felica_test_request_response(bench, unknown_idm) == -1, "Unknown IDm answered");
    mu_assert(listener->mode == FELICA_LISTENER_MODE_1, "Unknown IDm changed the mode");

    // System 1's IDm: switch to System 1 in Mode 0, then process the command there
    mu_assert(
        felica_test_request_response(bench, felica_test_idm_system_1) == 0,
        "Request Response to System 1 did not report Mode 0");
    mu_assert(listener->current_system_idx == 1, "IDm did not switch to System 1");
    mu_assert(listener->mode == FELICA_LISTENER_MODE_0, "System switch did not enter Mode 0");
    mu_assert(listener->auth_service_count == 0, "System switch kept the session");

    felica_test_bench_free(bench);
}

static const uint8_t felica_test_sample_system_key[8] =
    {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};

/* FeliCa Standard listener: Polling.
 *
 * What a card answers to a Polling depends on the card, so the listener takes all of it
 * from the dump and the chip's automatic SENSF_RES stays off. */

// Sends a Polling. Returns the response length (0 without an answer); the response is
// in bench->rx.
static size_t felica_test_polling(
    FelicaTestBench* bench,
    uint8_t system_code_0,
    uint8_t system_code_1,
    uint8_t request_code) {
    const uint8_t polling[] = {
        0x06, FELICA_CMD_POLLING, system_code_0, system_code_1, request_code, 0x00};
    if(!felica_test_exchange(bench, polling, sizeof(polling))) return 0;
    const uint8_t* resp = bit_buffer_get_data(bench->rx);
    const size_t size = bit_buffer_get_size_bytes(bench->rx);
    if((size < 18) || (resp[0] != size) || (resp[1] != 0x01)) return 0;
    if(memcmp(resp + 10, felica_test_pmm, FELICA_PMM_SIZE) != 0) return 0;
    return size;
}

MU_TEST(felica_standard_polling_request_data) {
    FelicaTestBench* bench = felica_test_bench_alloc();
    FelicaListener* listener = bench->listener;
    const uint8_t* resp = bit_buffer_get_data(bench->rx);

    mu_assert(!listener->sensf_res_enabled, "Chip answers Polling for a Standard card");

    // Request Code 00: no Request Data
    mu_assert(felica_test_polling(bench, 0xFF, 0xFF, 0x00) == 18, "FFFF RC 00 length");
    mu_assert(memcmp(resp + 2, felica_test_idm, FELICA_IDM_SIZE) == 0, "FFFF RC 00 IDm");

    // Request Code 01: the System Code of System 0, not the wildcard that was sent
    mu_assert(felica_test_polling(bench, 0xFF, 0xFF, 0x01) == 20, "FFFF RC 01 length");
    mu_assert(memcmp(resp + 2, felica_test_idm, FELICA_IDM_SIZE) == 0, "FFFF RC 01 IDm");
    mu_assert(resp[18] == 0x00 && resp[19] == 0x03, "FFFF RC 01 is not System 0's code");

    // Request Code 02: what was read from the card
    bench->data->comm_performance.state = FelicaPollingDataPresent;
    bench->data->comm_performance.data[0] = 0x00;
    bench->data->comm_performance.data[1] = 0x01;
    mu_assert(felica_test_polling(bench, 0xFF, 0xFF, 0x02) == 20, "RC 02 length");
    mu_assert(resp[18] == 0x00 && resp[19] == 0x01, "RC 02 is not the recorded value");

    // ... nothing, if the card returned nothing
    bench->data->comm_performance.state = FelicaPollingDataAbsent;
    mu_assert(felica_test_polling(bench, 0xFF, 0xFF, 0x02) == 18, "RC 02 answered with data");

    // ... and a default for a dump that never recorded it
    bench->data->comm_performance.state = FelicaPollingDataUnknown;
    mu_assert(felica_test_polling(bench, 0xFF, 0xFF, 0x02) == 20, "RC 02 default length");
    mu_assert(resp[18] == 0x00 && resp[19] == 0x83, "RC 02 default value");

    // An unknown Request Code is handled like 00
    mu_assert(felica_test_polling(bench, 0xFF, 0xFF, 0x03) == 18, "Unknown RC got data");

    felica_test_bench_free(bench);
}

MU_TEST(felica_standard_polling_system_selection) {
    FelicaTestBench* bench = felica_test_bench_alloc();
    FelicaListener* listener = bench->listener;
    const uint8_t* resp = bit_buffer_get_data(bench->rx);

    // Exact codes
    mu_assert(felica_test_polling(bench, 0x00, 0x03, 0x01) == 20, "0003 not answered");
    mu_assert(memcmp(resp + 2, felica_test_idm, FELICA_IDM_SIZE) == 0, "0003 IDm");
    mu_assert(listener->current_system_idx == 0, "0003 did not select System 0");

    mu_assert(felica_test_polling(bench, 0xFE, 0x00, 0x01) == 20, "FE00 not answered");
    mu_assert(memcmp(resp + 2, felica_test_idm_system_1, FELICA_IDM_SIZE) == 0, "FE00 IDm");
    mu_assert(resp[18] == 0xFE && resp[19] == 0x00, "FE00 System Code");
    mu_assert(listener->current_system_idx == 1, "FE00 did not select System 1");

    // FFFF goes to System 0 whichever System is current
    mu_assert(felica_test_polling(bench, 0xFF, 0xFF, 0x01) == 20, "FFFF not answered");
    mu_assert(memcmp(resp + 2, felica_test_idm, FELICA_IDM_SIZE) == 0, "FFFF IDm");
    mu_assert(listener->current_system_idx == 0, "FFFF did not select System 0");

    // Each FF byte is a wildcard of its own; the answer names the real code
    mu_assert(felica_test_polling(bench, 0xFE, 0xFF, 0x01) == 20, "FEFF not answered");
    mu_assert(memcmp(resp + 2, felica_test_idm_system_1, FELICA_IDM_SIZE) == 0, "FEFF IDm");
    mu_assert(resp[18] == 0xFE && resp[19] == 0x00, "FEFF System Code");

    mu_assert(felica_test_polling(bench, 0xFF, 0x03, 0x01) == 20, "FF03 not answered");
    mu_assert(memcmp(resp + 2, felica_test_idm, FELICA_IDM_SIZE) == 0, "FF03 IDm");
    mu_assert(resp[18] == 0x00 && resp[19] == 0x03, "FF03 System Code");

    // No System with that code: silence, nothing changes
    mu_assert(felica_test_polling(bench, 0x12, 0x34, 0x01) == 0, "1234 answered");
    mu_assert(felica_test_polling(bench, 0x00, 0xFF, 0x01) == 20, "00FF not answered");
    mu_assert(felica_test_polling(bench, 0x03, 0xFF, 0x01) == 0, "03FF answered");
    mu_assert(listener->current_system_idx == 0, "Unanswered Polling changed the System");

    // A Polling too short for its fields is ignored
    const uint8_t short_polling[] = {0x05, FELICA_CMD_POLLING, 0xFF, 0xFF, 0x00};
    mu_assert(
        !felica_test_exchange(bench, short_polling, sizeof(short_polling)),
        "Short Polling answered");

    felica_test_bench_free(bench);
}

// The sample dump in data format version 5: one System holding one random, one purse and
// one cyclic store, each with every overlapping Service code of its access type
MU_TEST(felica_standard_sample_file_test) {
    NfcDevice* nfc_device = nfc_device_alloc();
    mu_assert(
        nfc_device_load(nfc_device, EXT_PATH("unit_tests/nfc/Felica_Standard_sample.nfc")),
        "nfc_device_load() failed");

    const FelicaData* data = nfc_device_get_data(nfc_device, NfcProtocolFelica);
    mu_assert(data->workflow_type == FelicaStandard, "workflow_type != FelicaStandard");
    mu_assert(
        data->comm_performance.state == FelicaPollingDataPresent &&
            data->comm_performance.data[0] == 0x00 && data->comm_performance.data[1] == 0x83,
        "communication performance != 00 83");
    mu_assert(simple_array_get_count(data->systems) == 1, "system count != 1");

    const FelicaSystem* system = simple_array_cget(data->systems, 0);
    mu_assert(system->system_code == 0x0003, "system code != 0x0003");
    mu_assert(memcmp(system->system_key, felica_test_sample_system_key, 8) == 0, "system key");

    // Random 08-0B, purse 10-17, cyclic 0C-0F
    mu_assert(simple_array_get_count(system->services) == 16, "service count != 16");
    const FelicaService* service = simple_array_cget(system->services, 0);
    mu_assert(service->code == 0x1008, "service[0] code != 0x1008");
    service = simple_array_cget(system->services, 4);
    mu_assert(service->code == 0x2010, "service[4] code != 0x2010");
    service = simple_array_cget(system->services, 15);
    mu_assert(service->code == 0x204F, "service[15] code != 0x204F");

    mu_assert(simple_array_get_count(system->public_blocks) == 3, "block count != 3");
    const FelicaPublicBlock* purse = simple_array_cget(system->public_blocks, 1);
    mu_assert(purse->service_code == 0x2017 && purse->block_idx == 0, "purse block");
    mu_assert(purse->block.data[0] == 0xE8 && purse->block.data[1] == 0x03, "purse value");

    nfc_test_save_and_load(nfc_device);
    nfc_device_free(nfc_device);
}

// FeliCa Lite(-S) knows Polling and Read/Write Without Encryption only. Checked against a
// real FeliCa Lite-S: the four commands below get no answer, and Polling reports System
// Code 88B4 for Request Code 01, also when a byte of the requested code is a wildcard.
MU_TEST(felica_lite_ignores_standard_commands) {
    FelicaTestBench* bench = felica_test_bench_alloc();
    // A FeliCa Lite(-S) dump has no Systems
    bench->data->workflow_type = FelicaLite;
    simple_array_reset(bench->data->systems);
    const uint8_t* resp = bit_buffer_get_data(bench->rx);

    uint8_t frame[16] = {0};
    memcpy(frame + 2, felica_test_idm, FELICA_IDM_SIZE);

    frame[0] = 10;
    frame[1] = FELICA_CMD_REQUEST_RESPONSE;
    mu_assert(!felica_test_exchange(bench, frame, 10), "Lite answered Request Response");
    // Now a Lite card in Mode 0, the listener has turned the chip's own Polling answer on.
    // The mock, unlike the chip, then keeps every frame it does not answer itself away
    // from the listener, so it is switched back to pass the frames below through.
    mu_assert(bench->listener->sensf_res_enabled, "Lite did not enable the chip's SENSF_RES");
    nfc_felica_listener_set_sensf_res_enabled(bench->listener_nfc, false);
    frame[1] = FELICA_CMD_REQUEST_SYSTEM_CODE;
    mu_assert(!felica_test_exchange(bench, frame, 10), "Lite answered Request System Code");

    frame[0] = 12;
    frame[1] = FELICA_CMD_LIST_SERVICE_CODE;
    mu_assert(!felica_test_exchange(bench, frame, 12), "Lite answered Search Service Code");

    frame[0] = 13;
    frame[1] = FELICA_CMD_REQUEST_SERVICE;
    frame[10] = 0x01;
    frame[11] = 0xFF;
    frame[12] = 0xFF;
    mu_assert(!felica_test_exchange(bench, frame, 13), "Lite answered Request Service");

    mu_assert(felica_test_polling(bench, 0x88, 0xB4, 0x01) == 20, "Lite Polling 88B4");
    mu_assert(resp[18] == 0x88 && resp[19] == 0xB4, "Lite System Code");
    mu_assert(felica_test_polling(bench, 0x88, 0xFF, 0x01) == 20, "Lite Polling 88FF");
    mu_assert(resp[18] == 0x88 && resp[19] == 0xB4, "Lite System Code for 88FF");
    mu_assert(felica_test_polling(bench, 0x88, 0xB4, 0x02) == 20, "Lite Polling RC 02");
    mu_assert(resp[18] == 0x00 && resp[19] == 0x83, "Lite communication performance");
    mu_assert(felica_test_polling(bench, 0x00, 0x03, 0x01) == 0, "Lite answered 0003");

    felica_test_bench_free(bench);
}

// The Polling communication performance survives a save and a load in all its states
MU_TEST(felica_standard_comm_performance_file_test) {
    NfcDevice* nfc_device = nfc_device_alloc();
    mu_assert(
        nfc_device_load(nfc_device, EXT_PATH("unit_tests/nfc/Felica_Standard_with_keys.nfc")),
        "nfc_device_load() failed");
    const FelicaData* loaded = nfc_device_get_data(nfc_device, NfcProtocolFelica);
    mu_assert(
        loaded->comm_performance.state == FelicaPollingDataUnknown,
        "version 4 file has a communication performance");

    FelicaData* data = felica_alloc();
    felica_copy(data, loaded);

    data->comm_performance.state = FelicaPollingDataPresent;
    data->comm_performance.data[0] = 0x00;
    data->comm_performance.data[1] = 0x83;
    nfc_device_set_data(nfc_device, NfcProtocolFelica, data);
    nfc_test_save_and_load(nfc_device);

    data->comm_performance.state = FelicaPollingDataAbsent;
    memset(data->comm_performance.data, 0, sizeof(data->comm_performance.data));
    nfc_device_set_data(nfc_device, NfcProtocolFelica, data);
    nfc_test_save_and_load(nfc_device);

    data->comm_performance.state = FelicaPollingDataUnknown;
    nfc_device_set_data(nfc_device, NfcProtocolFelica, data);
    nfc_test_save_and_load(nfc_device);

    felica_free(data);
    nfc_device_free(nfc_device);
}

/* FeliCa Standard listener: file system, mutual authentication and secure messaging.
 *
 * System 0 of the card below, all under Service Number 0x040 / 0x080 / 0x081 so that the
 * codes of one number overlap on one set of Blocks. The Blocks are filed under the
 * read-only code only, as a dump made without keys would have them.
 *   1008 random, read/write, authentication required (key)
 *   1009 random, read/write            100B random, read only           2 Blocks
 *   2013 purse, cashback/decrement     2015 purse, decrement
 *   2017 purse, read only                                               1 Block
 *   204D cyclic, read/write            204F cyclic, read only           3 Blocks */

#define FELICA_TEST_SVC_RANDOM_AUTH (0x1008U)
#define FELICA_TEST_SVC_RANDOM_RW   (0x1009U)
#define FELICA_TEST_SVC_RANDOM_RO   (0x100BU)
#define FELICA_TEST_SVC_PURSE_CB    (0x2013U)
#define FELICA_TEST_SVC_PURSE_DEC   (0x2015U)
#define FELICA_TEST_SVC_PURSE_RO    (0x2017U)
#define FELICA_TEST_SVC_CYCLIC_RW   (0x204DU)
#define FELICA_TEST_SVC_CYCLIC_RO   (0x204FU)

static const uint8_t felica_test_system_key[8] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
static const uint8_t felica_test_area_key[8] = {0xFE, 0xDC, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x10};
static const uint8_t felica_test_service_key[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
static const uint8_t felica_test_idi[8] = {0x02, 0x46, 0x8A, 0xCE, 0x13, 0x57, 0x9B, 0xDF};
static const uint8_t felica_test_pmi[8] = {0x0F, 0x1E, 0x2D, 0x3C, 0x4B, 0x5A, 0x69, 0x78};

/* Known answers for the keys above, IDm felica_test_idm, Area Code List {0000} and
 * Service Code List {1008, 100B}, computed with OpenSSL's DES:
 *   Kgroup = DES_Karea(Ksystem), Kuser = DES_K1008(Kgroup) (100B adds no key),
 *   L = Kgroup xor IDm, alpha = DES_L(Kuser), beta = DES_alpha(L),
 *   1A = E_alpha(D_L(E_alpha(R1))), 1B = E_L(D_beta(E_L(R1))). */
static const uint8_t felica_test_group_key[8] = {0xED, 0x39, 0xD9, 0x50, 0xFA, 0x74, 0xBC, 0xC4};
static const uint8_t felica_test_user_key[8] = {0x4C, 0x31, 0x5F, 0x55, 0x2F, 0x0A, 0x44, 0x81};
static const uint8_t felica_test_r1[8] = {0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8};
static const uint8_t felica_test_1a[8] = {0xE9, 0x8D, 0xDB, 0x1D, 0x8D, 0x4C, 0x77, 0xAF};
static const uint8_t felica_test_1b[8] = {0x00, 0xC2, 0x66, 0x68, 0xC9, 0x19, 0x9B, 0x26};

static void felica_test_set_service(FelicaService* service, uint16_t code) {
    service->code = code;
    service->attr = code & 0x3F;
    service->key_version = 0x0001;
    memcpy(service->key, felica_test_service_key, sizeof(service->key));
}

static void felica_test_set_block(
    FelicaPublicBlock* block,
    uint16_t service_code,
    uint8_t block_idx,
    uint8_t fill) {
    block->service_code = service_code;
    block->block_idx = block_idx;
    memset(block->block.data, fill, FELICA_DATA_BLOCK_SIZE);
}

static FelicaTestBench* felica_test_file_system_bench_alloc(void) {
    FelicaTestBench* bench = felica_test_bench_alloc();
    FelicaSystem* system = simple_array_get(bench->data->systems, 0);
    system->key_version = 0x0001;
    memcpy(system->system_key, felica_test_system_key, sizeof(system->system_key));
    memcpy(system->idi, felica_test_idi, sizeof(system->idi));
    memcpy(system->pmi, felica_test_pmi, sizeof(system->pmi));

    FelicaArea* area = simple_array_get(system->areas, 0);
    area->key_version = 0x0001;
    memcpy(area->key, felica_test_area_key, sizeof(area->key));

    static const uint16_t codes[] = {
        FELICA_TEST_SVC_RANDOM_AUTH,
        FELICA_TEST_SVC_RANDOM_RW,
        FELICA_TEST_SVC_RANDOM_RO,
        FELICA_TEST_SVC_PURSE_CB,
        FELICA_TEST_SVC_PURSE_DEC,
        FELICA_TEST_SVC_PURSE_RO,
        FELICA_TEST_SVC_CYCLIC_RW,
        FELICA_TEST_SVC_CYCLIC_RO,
    };
    simple_array_init(system->services, COUNT_OF(codes));
    for(size_t i = 0; i < COUNT_OF(codes); i++) {
        felica_test_set_service(simple_array_get(system->services, i), codes[i]);
    }

    simple_array_init(system->public_blocks, 6);
    felica_test_set_block(
        simple_array_get(system->public_blocks, 0), FELICA_TEST_SVC_RANDOM_RO, 0, 0x5A);
    felica_test_set_block(
        simple_array_get(system->public_blocks, 1), FELICA_TEST_SVC_RANDOM_RO, 1, 0xA5);
    // Purse: value 1000, cashback 0, execution ID 0000
    FelicaPublicBlock* purse = simple_array_get(system->public_blocks, 2);
    felica_test_set_block(purse, FELICA_TEST_SVC_PURSE_RO, 0, 0x00);
    purse->block.data[0] = 0xE8;
    purse->block.data[1] = 0x03;
    felica_test_set_block(
        simple_array_get(system->public_blocks, 3), FELICA_TEST_SVC_CYCLIC_RO, 0, 0xC0);
    felica_test_set_block(
        simple_array_get(system->public_blocks, 4), FELICA_TEST_SVC_CYCLIC_RO, 1, 0xC1);
    felica_test_set_block(
        simple_array_get(system->public_blocks, 5), FELICA_TEST_SVC_CYCLIC_RO, 2, 0xC2);

    return bench;
}

#define FELICA_TEST_NO_ANSWER (-1)

// Status flags of a 07/09 response as SF1 << 8 | SF2, or FELICA_TEST_NO_ANSWER.
static int felica_test_status_flags(FelicaTestBench* bench, uint8_t response_code) {
    const uint8_t* resp = bit_buffer_get_data(bench->rx);
    if(bit_buffer_get_size_bytes(bench->rx) < 12 || resp[1] != response_code ||
       memcmp(resp + 2, felica_test_idm, FELICA_IDM_SIZE) != 0) {
        return FELICA_TEST_NO_ANSWER;
    }
    return (resp[10] << 8) | resp[11];
}

// Read Without Encryption of one Block. On 0000 the Block is at bench->rx + 13.
static int felica_test_plain_read(FelicaTestBench* bench, uint16_t service_code, uint8_t block) {
    uint8_t frame[16] = {sizeof(frame), FELICA_CMD_READ_WITHOUT_ENCRYPTION};
    memcpy(frame + 2, felica_test_idm, FELICA_IDM_SIZE);
    frame[10] = 0x01;
    frame[11] = service_code & 0xFF;
    frame[12] = service_code >> 8;
    frame[13] = 0x01;
    frame[14] = 0x80;
    frame[15] = block;
    if(!felica_test_exchange(bench, frame, sizeof(frame))) return FELICA_TEST_NO_ANSWER;
    return felica_test_status_flags(bench, FELICA_CMD_READ_WITHOUT_ENCRYPTION + 1);
}

static bool felica_test_block_is(
    FelicaTestBench* bench,
    uint16_t service_code,
    uint8_t block,
    const uint8_t* expected) {
    if(felica_test_plain_read(bench, service_code, block) != 0x0000) return false;
    if(bit_buffer_get_size_bytes(bench->rx) != 13 + FELICA_DATA_BLOCK_SIZE) return false;
    return memcmp(bit_buffer_get_data(bench->rx) + 13, expected, FELICA_DATA_BLOCK_SIZE) == 0;
}

static bool felica_test_block_filled(
    FelicaTestBench* bench,
    uint16_t service_code,
    uint8_t block,
    uint8_t fill) {
    uint8_t expected[FELICA_DATA_BLOCK_SIZE];
    memset(expected, fill, sizeof(expected));
    return felica_test_block_is(bench, service_code, block, expected);
}

// Write Without Encryption of `count` Blocks to one Service, two-byte elements.
static int felica_test_plain_write(
    FelicaTestBench* bench,
    uint16_t service_code,
    uint8_t access_mode,
    const uint8_t* blocks,
    uint8_t count,
    const uint8_t* data) {
    uint8_t frame[14 + 4 * (2 + FELICA_DATA_BLOCK_SIZE)];
    furi_check(count <= 4);
    size_t size = 0;
    frame[size++] = 0;
    frame[size++] = FELICA_CMD_WRITE_WITHOUT_ENCRYPTION;
    memcpy(frame + size, felica_test_idm, FELICA_IDM_SIZE);
    size += FELICA_IDM_SIZE;
    frame[size++] = 0x01;
    frame[size++] = service_code & 0xFF;
    frame[size++] = service_code >> 8;
    frame[size++] = count;
    for(uint8_t i = 0; i < count; i++) {
        frame[size++] = 0x80 | (access_mode << 4);
        frame[size++] = blocks[i];
    }
    memcpy(frame + size, data, (size_t)count * FELICA_DATA_BLOCK_SIZE);
    size += (size_t)count * FELICA_DATA_BLOCK_SIZE;
    frame[0] = size;
    if(!felica_test_exchange(bench, frame, size)) return FELICA_TEST_NO_ANSWER;
    return felica_test_status_flags(bench, FELICA_CMD_WRITE_WITHOUT_ENCRYPTION + 1);
}

// Overlap: one set of Blocks behind every code of a Service Number and access type
MU_TEST(felica_standard_overlap_write) {
    FelicaTestBench* bench = felica_test_file_system_bench_alloc();
    const uint8_t block_0 = 0;
    uint8_t data[FELICA_DATA_BLOCK_SIZE];
    memset(data, 0x77, sizeof(data));

    mu_assert(felica_test_block_filled(bench, FELICA_TEST_SVC_RANDOM_RW, 0, 0x5A), "Sibling read");

    // Refused through the read-only and the authentication-required code
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_RANDOM_RO, 0, &block_0, 1, data) == 0x01A5,
        "Write to a read-only Service");
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_RANDOM_AUTH, 0, &block_0, 1, data) ==
            0x01A5,
        "Write Without Encryption to a keyed Service");
    mu_assert(
        felica_test_plain_read(bench, FELICA_TEST_SVC_RANDOM_AUTH, 0) == 0x01A5,
        "Read Without Encryption of a keyed Service");
    mu_assert(
        felica_test_block_filled(bench, FELICA_TEST_SVC_RANDOM_RO, 0, 0x5A), "Block changed");

    // Written through the read/write code, visible through the read-only one
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_RANDOM_RW, 0, &block_0, 1, data) == 0x0000,
        "Write to the read/write Service");
    mu_assert(felica_test_block_filled(bench, FELICA_TEST_SVC_RANDOM_RO, 0, 0x77), "Overlap");
    mu_assert(felica_test_block_filled(bench, FELICA_TEST_SVC_RANDOM_RO, 1, 0xA5), "Block 1");

    // A failing element leaves the whole Write undone, and SF1 names the element
    const uint8_t blocks[] = {1, 2};
    uint8_t two[2 * FELICA_DATA_BLOCK_SIZE];
    memset(two, 0x11, sizeof(two));
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_RANDOM_RW, 0, blocks, 2, two) == 0x02A8,
        "Write past the last Block");
    mu_assert(felica_test_block_filled(bench, FELICA_TEST_SVC_RANDOM_RO, 1, 0xA5), "Not atomic");

    // Codes that are no Service of the card
    mu_assert(felica_test_plain_read(bench, 0x1049, 0) == 0x01A6, "Unknown Service");
    mu_assert(felica_test_plain_read(bench, 0x0000, 0) == 0x01A5, "Area code as a Service");
    mu_assert(felica_test_plain_read(bench, 0xFFFF, 0) == 0x01A6, "System node as a Service");
    mu_assert(felica_test_plain_read(bench, 0x1019, 0) == 0x01A6, "Undefined attribute");
    // A code with bit 0 clear needs authentication, whether the card has it or not
    mu_assert(felica_test_plain_read(bench, 0x1208, 0) == 0x01A5, "Unknown keyed Service");
    mu_assert(felica_test_plain_read(bench, 0x1018, 0) == 0x01A5, "Undefined keyed attribute");
    mu_assert(felica_test_plain_read(bench, FELICA_TEST_SVC_RANDOM_RO, 2) == 0x01A8, "Block 2");

    felica_test_bench_free(bench);
}

static void felica_test_purse_block(uint8_t* block, uint32_t amount, uint16_t execution_id) {
    memset(block, 0, FELICA_DATA_BLOCK_SIZE);
    block[0] = amount & 0xFF;
    block[1] = (amount >> 8) & 0xFF;
    block[2] = (amount >> 16) & 0xFF;
    block[3] = (amount >> 24) & 0xFF;
    block[14] = execution_id & 0xFF;
    block[15] = execution_id >> 8;
}

// Stored purse Block: value B0-3, cashback B4-7 (little endian), execution ID B14-15
static bool felica_test_purse_is(
    FelicaTestBench* bench,
    uint32_t value,
    uint32_t cashback,
    uint16_t execution_id) {
    uint8_t expected[FELICA_DATA_BLOCK_SIZE];
    felica_test_purse_block(expected, value, execution_id);
    expected[4] = cashback & 0xFF;
    expected[5] = (cashback >> 8) & 0xFF;
    expected[6] = (cashback >> 16) & 0xFF;
    expected[7] = (cashback >> 24) & 0xFF;
    return felica_test_block_is(bench, FELICA_TEST_SVC_PURSE_RO, 0, expected);
}

MU_TEST(felica_standard_purse_write) {
    FelicaTestBench* bench = felica_test_file_system_bench_alloc();
    const uint8_t block_0 = 0;
    uint8_t data[FELICA_DATA_BLOCK_SIZE];

    mu_assert(felica_test_purse_is(bench, 1000, 0, 0x0000), "Initial purse");

    // Decrement: the amount leaves the value and becomes the cashback data
    felica_test_purse_block(data, 300, 0x0001);
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_PURSE_DEC, 0, &block_0, 1, data) == 0x0000,
        "Decrement");
    mu_assert(felica_test_purse_is(bench, 700, 300, 0x0001), "Purse after decrement");

    // The same execution ID again: a resend, completed without doing anything
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_PURSE_DEC, 0, &block_0, 1, data) == 0x0000,
        "Resent decrement");
    mu_assert(felica_test_purse_is(bench, 700, 300, 0x0001), "Resent decrement applied twice");

    // More than the value
    felica_test_purse_block(data, 701, 0x0002);
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_PURSE_DEC, 0, &block_0, 1, data) == 0x0101,
        "Decrement below zero");
    mu_assert(
        felica_test_purse_is(bench, 700, 300, 0x0001), "Refused decrement changed the purse");

    // Cashback: only through a code with the cashback function, and within the cashback data
    felica_test_purse_block(data, 300, 0x0003);
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_PURSE_DEC, 1, &block_0, 1, data) == 0x01A7,
        "Cashback through a decrement-only Service");
    felica_test_purse_block(data, 301, 0x0003);
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_PURSE_CB, 1, &block_0, 1, data) == 0x0102,
        "Cashback above the cashback data");
    felica_test_purse_block(data, 300, 0x0003);
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_PURSE_CB, 1, &block_0, 1, data) == 0x0000,
        "Cashback");
    mu_assert(felica_test_purse_is(bench, 1000, 0, 0x0003), "Purse after cashback");

    // Read-only purse
    felica_test_purse_block(data, 1, 0x0004);
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_PURSE_RO, 0, &block_0, 1, data) == 0x01A5,
        "Write to a read-only purse");

    felica_test_bench_free(bench);
}

MU_TEST(felica_standard_cyclic_write) {
    FelicaTestBench* bench = felica_test_file_system_bench_alloc();
    const uint8_t zeros[4] = {0, 0, 0, 0};
    uint8_t data[4 * FELICA_DATA_BLOCK_SIZE];

    // One datum: it becomes Block 0 and the rest moves down, the oldest falling out
    memset(data, 0xD1, FELICA_DATA_BLOCK_SIZE);
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_CYCLIC_RW, 0, zeros, 1, data) == 0x0000,
        "Cyclic write");
    mu_assert(felica_test_block_filled(bench, FELICA_TEST_SVC_CYCLIC_RO, 0, 0xD1), "Block 0");
    mu_assert(felica_test_block_filled(bench, FELICA_TEST_SVC_CYCLIC_RO, 1, 0xC0), "Block 1");
    mu_assert(felica_test_block_filled(bench, FELICA_TEST_SVC_CYCLIC_RO, 2, 0xC1), "Block 2");

    // The same data again is a resend: nothing moves
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_CYCLIC_RW, 0, zeros, 1, data) == 0x0000,
        "Resent cyclic write");
    mu_assert(felica_test_block_filled(bench, FELICA_TEST_SVC_CYCLIC_RO, 1, 0xC0), "Resend moved");

    // Two data in one command: the last one ends in Block 0 (JIS X 6319-4 Annex D.41)
    memset(data, 0xE1, FELICA_DATA_BLOCK_SIZE);
    memset(data + FELICA_DATA_BLOCK_SIZE, 0xE2, FELICA_DATA_BLOCK_SIZE);
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_CYCLIC_RW, 0, zeros, 2, data) == 0x0000,
        "Cyclic write of two");
    mu_assert(felica_test_block_filled(bench, FELICA_TEST_SVC_CYCLIC_RO, 0, 0xE2), "Block 0 of 2");
    mu_assert(felica_test_block_filled(bench, FELICA_TEST_SVC_CYCLIC_RO, 1, 0xE1), "Block 1 of 2");
    mu_assert(felica_test_block_filled(bench, FELICA_TEST_SVC_CYCLIC_RO, 2, 0xD1), "Block 2 of 2");

    // A cyclic Write names Block 0 only, and no more data than the Service has Blocks
    const uint8_t block_1 = 1;
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_CYCLIC_RW, 0, &block_1, 1, data) == 0x01A8,
        "Cyclic write to Block 1");
    memset(data, 0xF0, sizeof(data));
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_CYCLIC_RW, 0, zeros, 4, data) == 0x08AF,
        "Cyclic write of more data than Blocks");
    mu_assert(
        felica_test_plain_write(bench, FELICA_TEST_SVC_CYCLIC_RO, 0, zeros, 1, data) == 0x01A5,
        "Write to a read-only cyclic Service");
    mu_assert(
        felica_test_block_filled(bench, FELICA_TEST_SVC_CYCLIC_RO, 0, 0xE2), "Refused wrote");

    felica_test_bench_free(bench);
}

/* The reader's half of the DES security layer, written from the unofficial manual
 * §7.1.3 and §7.3.2 on top of the single-block DES primitive. */

static void felica_test_ede(
    const uint8_t* key_1,
    const uint8_t* key_2,
    bool encrypt,
    const uint8_t* in,
    uint8_t* out) {
    uint8_t a[8];
    uint8_t b[8];
    if(encrypt) {
        felica_des_ecb_encrypt(key_1, in, a);
        felica_des_ecb_decrypt(key_2, a, b);
        felica_des_ecb_encrypt(key_1, b, out);
    } else {
        felica_des_ecb_decrypt(key_1, in, a);
        felica_des_ecb_encrypt(key_2, a, b);
        felica_des_ecb_decrypt(key_1, b, out);
    }
}

// DES-CBC with a zero IV, in place
static void felica_test_cbc(const uint8_t* key, bool encrypt, uint8_t* data, size_t size) {
    uint8_t previous[8] = {0};
    for(size_t i = 0; i < size; i += 8) {
        uint8_t block[8];
        if(encrypt) {
            for(size_t j = 0; j < 8; j++)
                block[j] = data[i + j] ^ previous[j];
            felica_des_ecb_encrypt(key, block, data + i);
            memcpy(previous, data + i, 8);
        } else {
            felica_des_ecb_decrypt(key, data + i, block);
            for(size_t j = 0; j < 8; j++)
                block[j] ^= previous[j];
            memcpy(previous, data + i, 8);
            memcpy(data + i, block, 8);
        }
    }
}

static void felica_test_mac(
    uint8_t frame_len,
    uint8_t code,
    const uint8_t* data,
    size_t size,
    uint8_t* mac) {
    uint8_t acc[8] = {frame_len, code};
    for(size_t i = 0; i < size; i += 8) {
        uint8_t next[8];
        felica_des_ecb_encrypt(data + i, acc, next);
        memcpy(acc, next, 8);
    }
    memcpy(mac, acc, 8);
}

typedef struct {
    uint8_t l[8]; // Kgroup xor IDm
    uint8_t alpha[8];
    uint8_t beta[8];
    uint8_t r1[8];
    uint8_t r2[8];
    uint16_t tn; // of the next command
} FelicaTestSession;

// Authentication1 with Area Code List {0000} and Service Code List {1008, 100B}.
// Returns true if the card answered with the known 1B.
static bool felica_test_auth1(FelicaTestBench* bench, FelicaTestSession* session) {
    for(size_t i = 0; i < 8; i++)
        session->l[i] = felica_test_group_key[i] ^ felica_test_idm[i];
    felica_des_ecb_encrypt(session->l, felica_test_user_key, session->alpha);
    felica_des_ecb_encrypt(session->alpha, session->l, session->beta);
    memcpy(session->r1, felica_test_r1, 8);
    session->tn = 1;

    uint8_t frame[26] = {sizeof(frame), FELICA_CMD_AUTHENTICATION1};
    memcpy(frame + 2, felica_test_idm, FELICA_IDM_SIZE);
    const uint8_t lists[] = {
        0x01,
        0x00,
        0x00,
        0x02,
        FELICA_TEST_SVC_RANDOM_AUTH & 0xFF,
        FELICA_TEST_SVC_RANDOM_AUTH >> 8,
        FELICA_TEST_SVC_RANDOM_RO & 0xFF,
        FELICA_TEST_SVC_RANDOM_RO >> 8,
    };
    memcpy(frame + 10, lists, sizeof(lists));
    memcpy(frame + 18, felica_test_1a, 8);
    if(!felica_test_exchange(bench, frame, sizeof(frame))) return false;

    const uint8_t* resp = bit_buffer_get_data(bench->rx);
    if(bit_buffer_get_size_bytes(bench->rx) != 26 || resp[0] != 26 ||
       resp[1] != FELICA_CMD_AUTHENTICATION1_RESP ||
       memcmp(resp + 2, felica_test_idm, FELICA_IDM_SIZE) != 0 ||
       memcmp(resp + 10, felica_test_1b, 8) != 0) {
        return false;
    }
    felica_test_ede(session->l, session->beta, false, resp + 18, session->r2);
    return true;
}

// Authentication2. Returns true if the card proved itself: TN 0, TID, IDi, PMi and MAC.
static bool felica_test_auth2(FelicaTestBench* bench, const FelicaTestSession* session) {
    uint8_t frame[18] = {sizeof(frame), FELICA_CMD_AUTHENTICATION2};
    memcpy(frame + 2, felica_test_idm, FELICA_IDM_SIZE);
    felica_test_ede(session->alpha, session->l, true, session->r2, frame + 10);
    if(!felica_test_exchange(bench, frame, sizeof(frame))) return false;

    const uint8_t* resp = bit_buffer_get_data(bench->rx);
    if(bit_buffer_get_size_bytes(bench->rx) != 34 || resp[0] != 34 ||
       resp[1] != FELICA_CMD_AUTHENTICATION2_RESP) {
        return false;
    }
    uint8_t plain[32];
    memcpy(plain, resp + 2, sizeof(plain));
    felica_test_cbc(session->r2, false, plain, sizeof(plain));
    uint8_t mac[8];
    felica_test_mac(34, FELICA_CMD_AUTHENTICATION2_RESP, plain, 24, mac);
    return plain[0] == 0 && plain[1] == 0 && memcmp(plain + 2, session->r1 + 2, 6) == 0 &&
           memcmp(plain + 8, felica_test_idi, 8) == 0 &&
           memcmp(plain + 16, felica_test_pmi, 8) == 0 && memcmp(plain + 24, mac, 8) == 0;
}

// Sends a secure command with the session's next TN and opens the response. Returns the
// response payload length (0 without a valid answer); the payload is in `payload_out`.
static size_t felica_test_secure_exchange(
    FelicaTestBench* bench,
    FelicaTestSession* session,
    uint8_t code,
    const uint8_t* payload,
    size_t payload_size,
    bool corrupt_mac,
    uint8_t* payload_out) {
    uint8_t frame[FELICA_TEST_BUFFER_SIZE] = {0};
    uint8_t* plain = frame + 2;
    plain[0] = session->tn & 0xFF;
    plain[1] = session->tn >> 8;
    memcpy(plain + 2, session->r1 + 2, 6);
    memcpy(plain + 8, payload, payload_size);
    // Zero padding to a whole block, none if it is one already
    const size_t padded = (8 + payload_size + 7) / 8 * 8;
    const size_t frame_size = 2 + padded + 8;
    frame[0] = frame_size;
    frame[1] = code;
    felica_test_mac(frame[0], code, plain, padded, plain + padded);
    if(corrupt_mac) plain[padded] ^= 0x01;
    felica_test_cbc(session->r2, true, plain, padded + 8);
    if(!felica_test_exchange(bench, frame, frame_size)) return 0;

    const uint8_t* resp = bit_buffer_get_data(bench->rx);
    const size_t size = bit_buffer_get_size_bytes(bench->rx);
    if(size < 18 || (size - 2) % 8 != 0 || resp[0] != size || resp[1] != code + 1) return 0;
    uint8_t body[FELICA_TEST_BUFFER_SIZE];
    memcpy(body, resp + 2, size - 2);
    felica_test_cbc(session->r2, false, body, size - 2);
    uint8_t mac[8];
    felica_test_mac(size, code + 1, body, size - 10, mac);
    if(memcmp(mac, body + size - 10, 8) != 0) return 0;
    if(memcmp(body + 2, session->r1 + 2, 6) != 0) return 0;
    // The response carries the command's TN + 1
    if(body[0] != ((session->tn + 1) & 0xFF) || body[1] != ((session->tn + 1) >> 8)) return 0;
    session->tn += 2;
    memcpy(payload_out, body + 8, size - 18);
    return size - 18;
}

// Known answers: Kgroup, Kuser and the Authentication1 cryptograms
MU_TEST(felica_standard_key_derivation) {
    FelicaTestBench* bench = felica_test_file_system_bench_alloc();
    const FelicaSystem* system = simple_array_cget(bench->data->systems, 0);

    const uint16_t areas[] = {0x0000};
    const uint16_t services[] = {FELICA_TEST_SVC_RANDOM_AUTH, FELICA_TEST_SVC_RANDOM_RO};
    uint8_t group_key[8];
    uint8_t user_key[8];
    felica_des_derive_group_service_key(system, areas, COUNT_OF(areas), group_key);
    felica_des_derive_user_service_key(group_key, system, services, COUNT_OF(services), user_key);
    mu_assert(memcmp(group_key, felica_test_group_key, 8) == 0, "Group Service Key");
    mu_assert(memcmp(user_key, felica_test_user_key, 8) == 0, "User Service Key");

    FelicaTestSession session;
    mu_assert(felica_test_auth1(bench, &session), "Authentication1 did not return the known 1B");

    felica_test_bench_free(bench);
}

MU_TEST(felica_standard_mutual_authentication) {
    FelicaTestBench* bench = felica_test_file_system_bench_alloc();
    FelicaTestSession session;
    uint8_t payload[FELICA_TEST_BUFFER_SIZE];

    // Authentication2 and the secure commands need a session
    uint8_t auth2[18] = {sizeof(auth2), FELICA_CMD_AUTHENTICATION2};
    memcpy(auth2 + 2, felica_test_idm, FELICA_IDM_SIZE);
    mu_assert(!felica_test_exchange(bench, auth2, sizeof(auth2)), "Authentication2 in Mode 0");

    mu_assert(felica_test_auth1(bench, &session), "Authentication1");
    mu_assert(felica_test_request_response(bench, felica_test_idm) == 1, "Mode 1 expected");

    // A 2B that is not R2 is ignored and the card stays in Mode 1
    mu_assert(!felica_test_exchange(bench, auth2, sizeof(auth2)), "Wrong 2B accepted");
    mu_assert(felica_test_request_response(bench, felica_test_idm) == 1, "Wrong 2B left Mode 1");

    mu_assert(felica_test_auth2(bench, &session), "Authentication2");
    mu_assert(felica_test_request_response(bench, felica_test_idm) == 2, "Mode 2 expected");

    // Mode 2: no Polling for the current System, no Read Without Encryption
    mu_assert(felica_test_polling(bench, 0xFF, 0xFF, 0x00) == 0, "Polling answered in Mode 2");
    mu_assert(
        felica_test_plain_read(bench, FELICA_TEST_SVC_RANDOM_RO, 0) == FELICA_TEST_NO_ANSWER,
        "Read Without Encryption answered in Mode 2");

    // Secure Read of Block 0 and 1 through the keyed Service (order 0 of the list)
    const uint8_t read[] = {0x02, 0x80, 0x00, 0x80, 0x01};
    size_t size = felica_test_secure_exchange(
        bench, &session, FELICA_CMD_READ, read, sizeof(read), false, payload);
    mu_assert(size >= 3 + 2 * FELICA_DATA_BLOCK_SIZE, "Secure Read not answered");
    mu_assert(payload[0] == 0x00 && payload[1] == 0x00 && payload[2] == 0x02, "Secure Read flags");
    for(size_t i = 0; i < FELICA_DATA_BLOCK_SIZE; i++) {
        mu_assert(payload[3 + i] == 0x5A, "Secure Read Block 0");
        mu_assert(payload[3 + FELICA_DATA_BLOCK_SIZE + i] == 0xA5, "Secure Read Block 1");
    }

    // Secure Write through the keyed Service, read back through the read-only one (order 1)
    uint8_t write[3 + FELICA_DATA_BLOCK_SIZE] = {0x01, 0x80, 0x01};
    memset(write + 3, 0x3C, FELICA_DATA_BLOCK_SIZE);
    size = felica_test_secure_exchange(
        bench, &session, FELICA_CMD_WRITE, write, sizeof(write), false, payload);
    mu_assert(size >= 2, "Secure Write not answered");
    mu_assert(payload[0] == 0x00 && payload[1] == 0x00, "Secure Write flags");

    const uint8_t read_back[] = {0x01, 0x81, 0x01};
    size = felica_test_secure_exchange(
        bench, &session, FELICA_CMD_READ, read_back, sizeof(read_back), false, payload);
    mu_assert(size >= 3 + FELICA_DATA_BLOCK_SIZE, "Secure Read back not answered");
    mu_assert(payload[0] == 0x00 && payload[1] == 0x00, "Secure Read back flags");
    for(size_t i = 0; i < FELICA_DATA_BLOCK_SIZE; i++) {
        mu_assert(payload[3 + i] == 0x3C, "Secure Write did not reach the Block");
    }

    // Writing through the read-only code is refused inside the session too
    write[1] = 0x81;
    size = felica_test_secure_exchange(
        bench, &session, FELICA_CMD_WRITE, write, sizeof(write), false, payload);
    mu_assert(size >= 2, "Refused Secure Write not answered");
    mu_assert(payload[0] == 0x01 && payload[1] == 0xA5, "Secure Write to a read-only Service");

    // An order outside the Authentication1 list
    const uint8_t read_order[] = {0x01, 0x82, 0x00};
    size = felica_test_secure_exchange(
        bench, &session, FELICA_CMD_READ, read_order, sizeof(read_order), false, payload);
    mu_assert(size >= 2, "Secure Read with a wrong order not answered");
    mu_assert(payload[0] == 0x01 && payload[1] == 0xA3, "Secure Read with a wrong order");

    // A forged MAC and a replayed TN are both ignored
    mu_assert(
        felica_test_secure_exchange(
            bench, &session, FELICA_CMD_READ, read, sizeof(read), true, payload) == 0,
        "Forged MAC accepted");
    const uint16_t next_tn = session.tn;
    session.tn = next_tn - 2;
    mu_assert(
        felica_test_secure_exchange(
            bench, &session, FELICA_CMD_READ, read, sizeof(read), false, payload) == 0,
        "Replayed TN accepted");
    session.tn = next_tn;
    mu_assert(
        felica_test_secure_exchange(
            bench, &session, FELICA_CMD_READ, read, sizeof(read), false, payload) != 0,
        "Session lost after ignored frames");

    // Reset Mode ends the session: the secure commands stop, Polling is back
    uint8_t reset[12] = {sizeof(reset), FELICA_CMD_RESET_MODE};
    memcpy(reset + 2, felica_test_idm, FELICA_IDM_SIZE);
    mu_assert(felica_test_exchange(bench, reset, sizeof(reset)), "Reset Mode");
    mu_assert(
        felica_test_secure_exchange(
            bench, &session, FELICA_CMD_READ, read, sizeof(read), false, payload) == 0,
        "Secure Read answered after Reset Mode");
    mu_assert(felica_test_polling(bench, 0xFF, 0xFF, 0x00) == 18, "No Polling after Reset Mode");

    felica_test_bench_free(bench);
}

MU_TEST(felica_read_auth) {
    FelicaData* felica_data = felica_alloc();
    FelicaCardKey card_key;
    memset(card_key.data, 0xFF, FELICA_DATA_BLOCK_SIZE);

    FelicaError error = felica_do_request_response(felica_data, &card_key);
    mu_assert(error == FelicaErrorNone, "felica_poller() failed");
    mu_assert(felica_data->data.fs.spad[4].SF1 == 0x00, "block[4].SF1 != 0x00");
    mu_assert(felica_data->data.fs.spad[4].SF2 == 0x00, "block[4].SF2 != 0x00");

    felica_free(felica_data);
}

MU_TEST(slix_file_with_capabilities_test) {
    NfcDevice* nfc_device_missed_cap = nfc_device_alloc();
    mu_assert(
        nfc_device_load(nfc_device_missed_cap, EXT_PATH("unit_tests/nfc/Slix_cap_missed.nfc")),
        "nfc_device_load() failed\r\n");

    NfcDevice* nfc_device_default_cap = nfc_device_alloc();
    mu_assert(
        nfc_device_load(nfc_device_default_cap, EXT_PATH("unit_tests/nfc/Slix_cap_default.nfc")),
        "nfc_device_load() failed\r\n");

    mu_assert(
        nfc_device_is_equal(nfc_device_missed_cap, nfc_device_default_cap),
        "nfc_device_is_equal() failed\r\n");

    nfc_device_free(nfc_device_default_cap);
    nfc_device_free(nfc_device_missed_cap);
}

NfcCommand slix_poller_set_password_callback(NfcGenericEventEx event, void* context) {
    furi_check(event.poller);
    furi_check(event.parent_event_data);
    furi_check(context);

    NfcCommand command = NfcCommandContinue;
    Iso15693_3PollerEvent* iso15_event = event.parent_event_data;
    SlixPoller* poller = event.poller;
    NfcTestSlixPollerSetPasswordContext* slix_ctx = context;

    if(iso15_event->type == Iso15693_3PollerEventTypeReady) {
        iso15693_3_copy(
            poller->data->iso15693_3_data, iso15693_3_poller_get_data(poller->iso15693_3_poller));

        if(slix_ctx->state == NfcTestSlixPollerSetPasswordStateGetRandomNumber) {
            slix_ctx->error = slix_poller_get_random_number(poller, &slix_ctx->random_number);
            if(slix_ctx->error != SlixErrorNone) {
                furi_thread_flags_set(slix_ctx->thread_id, NFC_TEST_FLAG_WORKER_DONE);
                command = NfcCommandStop;
            } else {
                slix_ctx->state = NfcTestSlixPollerSetPasswordStateSetPassword;
            }
        } else if(slix_ctx->state == NfcTestSlixPollerSetPasswordStateSetPassword) {
            slix_ctx->error = slix_poller_set_password(
                poller, SlixPasswordTypeRead, slix_ctx->password, slix_ctx->random_number);
            furi_thread_flags_set(slix_ctx->thread_id, NFC_TEST_FLAG_WORKER_DONE);
            command = NfcCommandStop;
        }
    } else {
        slix_ctx->error = slix_process_iso15693_3_error(iso15_event->data->error);
        furi_thread_flags_set(slix_ctx->thread_id, NFC_TEST_FLAG_WORKER_DONE);
        command = NfcCommandStop;
    }

    return command;
}

static void slix_set_password_test(const char* file_path, SlixPassword pass, bool correct_pass) {
    FURI_LOG_I(TAG, "Testing file: %s", file_path);

    Nfc* poller = nfc_alloc();
    Nfc* listener = nfc_alloc();

    NfcDevice* nfc_device = nfc_device_alloc();
    mu_assert(nfc_device_load(nfc_device, file_path), "nfc_device_load() failed\r\n");

    const SlixData* slix_data = nfc_device_get_data(nfc_device, NfcProtocolSlix);
    NfcListener* slix_listener = nfc_listener_alloc(listener, NfcProtocolSlix, slix_data);
    nfc_listener_start(slix_listener, NULL, NULL);

    SlixCapabilities slix_capabilities = slix_data->capabilities;

    NfcPoller* slix_poller = nfc_poller_alloc(poller, NfcProtocolSlix);

    NfcTestSlixPollerSetPasswordContext slix_poller_context = {
        .thread_id = furi_thread_get_current_id(),
        .state = NfcTestSlixPollerSetPasswordStateGetRandomNumber,
        .password = pass,
        .error = SlixErrorNone,
    };

    nfc_poller_start_ex(slix_poller, slix_poller_set_password_callback, &slix_poller_context);

    uint32_t flag =
        furi_thread_flags_wait(NFC_TEST_FLAG_WORKER_DONE, FuriFlagWaitAny, FuriWaitForever);
    mu_assert(flag == NFC_TEST_FLAG_WORKER_DONE, "Wrong thread flag\r\n");

    nfc_poller_stop(slix_poller);
    nfc_poller_free(slix_poller);
    nfc_listener_stop(slix_listener);
    nfc_listener_free(slix_listener);

    mu_assert(
        slix_poller_context.state == NfcTestSlixPollerSetPasswordStateSetPassword,
        "Poller failed before setting password\r\n");

    if((slix_capabilities == SlixCapabilitiesAcceptAllPasswords) || (correct_pass)) {
        mu_assert(slix_poller_context.error == SlixErrorNone, "Failed to set password\r\n");
    } else {
        mu_assert(
            slix_poller_context.error == SlixErrorTimeout,
            "Must have received SlixErrorTimeout\r\n");
    }

    nfc_device_free(nfc_device);
    nfc_free(listener);
    nfc_free(poller);
}

MU_TEST(slix_set_password_default_cap_correct_pass) {
    slix_set_password_test(EXT_PATH("unit_tests/nfc/Slix_cap_default.nfc"), 0x00000000, true);
}

MU_TEST(slix_set_password_default_cap_incorrect_pass) {
    slix_set_password_test(EXT_PATH("unit_tests/nfc/Slix_cap_default.nfc"), 0x12341234, false);
}

MU_TEST(slix_set_password_access_all_passwords_cap) {
    slix_set_password_test(
        EXT_PATH("unit_tests/nfc/Slix_cap_accept_all_pass.nfc"), 0x12341234, false);
}

/* FeliCa Standard AES: Request Service v2, Authentication1/2 v2, Read v2.
 *
 * Felica_Standard_AES.nfc is modelled on a real AES card (IC code 44, Encryption
 * Identifier 41, no DES keys), and every exchange replayed below was recorded from that
 * card. Its session nonces R2 and challenge 3C are planted in the listener, so that the
 * listener has to produce the card's answers byte for byte. */

#define FELICA_TEST_AES_FILE EXT_PATH("unit_tests/nfc/Felica_Standard_AES.nfc")

static size_t felica_test_hex(const char* text, uint8_t* out, size_t out_size) {
    const size_t size = strlen(text) / 2;
    furi_check(size <= out_size);
    for(size_t i = 0; i < size; i++) {
        furi_check(hex_char_to_uint8(text[i * 2], text[i * 2 + 1], &out[i]));
    }
    return size;
}

// Sends `tx_hex` (a frame without CRC). With `rx_hex` the card has to answer exactly
// that; with NULL it has to stay silent.
static bool felica_test_replay(FelicaTestBench* bench, const char* tx_hex, const char* rx_hex) {
    uint8_t tx[FELICA_TEST_BUFFER_SIZE];
    const size_t tx_size = felica_test_hex(tx_hex, tx, sizeof(tx));
    const bool answered = felica_test_exchange(bench, tx, tx_size);
    if(!rx_hex) return !answered;
    if(!answered) return false;
    uint8_t rx[FELICA_TEST_BUFFER_SIZE];
    const size_t rx_size = felica_test_hex(rx_hex, rx, sizeof(rx));
    return bit_buffer_get_size_bytes(bench->rx) == rx_size &&
           memcmp(bit_buffer_get_data(bench->rx), rx, rx_size) == 0;
}

// A bench whose card is the AES dump; `r2_hex` and `c3c_hex` are the nonces the listener
// uses in its next Authentication1 v2.
static FelicaTestBench* felica_test_aes_bench_alloc(const char* r2_hex, const char* c3c_hex) {
    NfcDevice* nfc_device = nfc_device_alloc();
    if(!nfc_device_load(nfc_device, FELICA_TEST_AES_FILE)) {
        nfc_device_free(nfc_device);
        return NULL;
    }
    FelicaTestBench* bench = felica_test_bench_alloc();
    felica_copy(bench->data, nfc_device_get_data(nfc_device, NfcProtocolFelica));
    nfc_device_free(nfc_device);
    felica_test_hex(r2_hex, bench->listener->aes_r2_next, sizeof(bench->listener->aes_r2_next));
    felica_test_hex(c3c_hex, bench->listener->aes_c3c_next, sizeof(bench->listener->aes_c3c_next));
    return bench;
}

MU_TEST(felica_aes_file_test) {
    NfcDevice* nfc_device = nfc_device_alloc();
    mu_assert(nfc_device_load(nfc_device, FELICA_TEST_AES_FILE), "nfc_device_load() failed");
    mu_assert(nfc_device_save(nfc_device, NFC_TEST_NFC_DEV_PATH), "nfc_device_save() failed");
    nfc_device_free(nfc_device);

    // Checked on what comes back from a save, so both directions are covered
    nfc_device = nfc_device_alloc();
    mu_assert(nfc_device_load(nfc_device, NFC_TEST_NFC_DEV_PATH), "reload failed");
    const FelicaData* data = nfc_device_get_data(nfc_device, NfcProtocolFelica);
    mu_assert(data->workflow_type == FelicaStandard, "workflow_type != FelicaStandard");

    static const uint8_t spec_version[] = {
        0x00, 0x00, 0x85, 0x05, 0x00, 0x85, 0x00, 0x00, 0x00, 0x85, 0x00, 0x85, 0x00, 0x85};
    mu_assert(data->spec_version.state == FelicaPollingDataPresent, "no specification version");
    mu_assert(data->spec_version.length == sizeof(spec_version), "specification version length");
    mu_assert(
        memcmp(data->spec_version.data, spec_version, sizeof(spec_version)) == 0,
        "specification version data");

    mu_assert(simple_array_get_count(data->systems) == 1, "system count != 1");
    const FelicaSystem* system = simple_array_cget(data->systems, 0);
    mu_assert(system->system_code == 0x0018, "system_code != 0x0018");
    mu_assert(system->key_version == FELICA_KEY_VERSION_UNKNOWN, "System has a DES key");
    mu_assert(felica_system_has_aes(system), "System has no AES");
    mu_assert(system->aes.encryption_id == 0x41, "encryption ID != 41");
    mu_assert(system->aes.key_version == 0xF012, "System AES key version != F012");
    static const uint8_t status[] = {0x00, 0x02, 0xFF, 0x00};
    mu_assert(system->status.state == FelicaPollingDataPresent, "no system status");
    mu_assert(system->status.length == sizeof(status), "system status length");
    mu_assert(memcmp(system->status.data, status, sizeof(status)) == 0, "system status data");

    mu_assert(simple_array_get_count(system->areas) == 3, "area count != 3");
    const FelicaArea* area = simple_array_cget(system->areas, 1);
    mu_assert(area->code == 0x2000, "area[1] code != 2000");
    mu_assert(area->key_version == FELICA_KEY_VERSION_UNKNOWN, "area[1] has a DES key");
    mu_assert(area->aes_key_version == 0x5432, "area[1] AES key version != 5432");

    mu_assert(simple_array_get_count(system->services) == 29, "service count != 29");
    const FelicaService* service = simple_array_cget(system->services, 4);
    mu_assert(service->code == 0x100C, "service[4] code != 100C");
    mu_assert(service->key_version == FELICA_KEY_VERSION_UNKNOWN, "service[4] has a DES key");
    mu_assert(service->aes_key_version == 0x100D, "service[4] AES key version != 100D");
    for(size_t i = 0; i < FELICA_AES_KEY_SIZE; i++) {
        mu_assert(service->aes_key[i] == ((i & 1) ? 0x0C : 0x10), "service[4] AES key");
    }
    nfc_device_free(nfc_device);

    // A file from before data format version 6 has no AES anywhere
    nfc_device = nfc_device_alloc();
    mu_assert(
        nfc_device_load(nfc_device, EXT_PATH("unit_tests/nfc/Felica_Standard_with_keys.nfc")),
        "nfc_device_load() failed");
    data = nfc_device_get_data(nfc_device, NfcProtocolFelica);
    mu_assert(data->spec_version.state == FelicaPollingDataUnknown, "old file: spec version");
    system = simple_array_cget(data->systems, 0);
    mu_assert(!felica_system_has_aes(system), "old file: System has AES");
    mu_assert(system->aes.key_version == FELICA_KEY_VERSION_UNKNOWN, "old file: AES key version");
    service = simple_array_cget(system->services, 0);
    mu_assert(
        service->aes_key_version == FELICA_KEY_VERSION_UNKNOWN, "old file: service AES version");
    mu_assert(service->key_version == 0x0003, "old file: service DES version");
    nfc_device_free(nfc_device);
}

// The plain commands of the AES generation, as answered by the real card in Mode 0
MU_TEST(felica_aes_plain_commands) {
    FelicaTestBench* bench = felica_test_aes_bench_alloc("00", "00");
    mu_assert(bench, "AES dump not loaded");

    mu_assert(
        felica_test_replay(
            bench,
            "0c3c010107018d1e97000000",
            "1a3d010107018d1e970000000000850500850000008500850085"),
        "Request Specification Version");
    mu_assert(
        felica_test_replay(
            bench,
            "0d3c010107018d1e97000000aa",
            "1a3d010107018d1e970000000000850500850000008500850085"),
        "Request Specification Version with a trailing byte");
    mu_assert(
        felica_test_replay(bench, "0a3c010107018d1e9700", NULL),
        "short Request Specification Version answered");
    mu_assert(
        felica_test_replay(bench, "0c38010107018d1e97000100", "1039010107018d1e970000000002ff00"),
        "Get System Status");
    mu_assert(
        felica_test_replay(bench, "0a38010107018d1e9700", NULL),
        "short Get System Status answered");

    // System node and Area 0000: AES list, then DES list
    mu_assert(
        felica_test_replay(
            bench,
            "0f32010107018d1e9700020000ffff",
            "1633010107018d1e97000000410223f112f0ffffffff"),
        "Request Service v2 for 0000 and FFFF");
    mu_assert(
        felica_test_replay(
            bench,
            "1132010107018d1e9700030c1009100020",
            "1a33010107018d1e9700000041030d1000003254ffffffffffff"),
        "Request Service v2 for 100C, 1009 and 2000");
    mu_assert(
        felica_test_replay(
            bench, "0d32010107018d1e9700013412", "1233010107018d1e970000004101ffffffff"),
        "Request Service v2 for an unknown node");
    mu_assert(
        felica_test_replay(bench, "0b32010107018d1e970000", "0c33010107018d1e9700ffa1"),
        "Request Service v2 with n = 0");
    mu_assert(
        felica_test_replay(bench, "0d32010107018d1e9700020c10", NULL),
        "Request Service v2 with a short list answered");
    mu_assert(
        felica_test_replay(
            bench, "0e32010107018d1e9700010c10aa", "1233010107018d1e9700000041010d10ffff"),
        "Request Service v2 with a trailing byte");

    // Without DES keys the legacy Request Service reports the AES key versions
    mu_assert(
        felica_test_replay(
            bench, "1102010107018d1e9700030c1009100020", "1103010107018d1e9700030d1000003254"),
        "Request Service for 100C, 1009 and 2000");

    // No DES key anywhere: Authentication1 is not answered
    mu_assert(
        felica_test_replay(bench, "1810010107018d1e9700010000010c100000000000000000", NULL),
        "DES Authentication1 answered");
    mu_assert(felica_test_request_response(bench, bench->data->idm.data) == 0, "left Mode 0");

    felica_test_bench_free(bench);
}

// A card without AES does not know the AES commands at all
MU_TEST(felica_aes_commands_unknown_without_aes) {
    FelicaTestBench* bench = felica_test_bench_alloc();
    mu_assert(felica_test_activate(bench), "Polling FFFF not answered");
    mu_assert(
        felica_test_replay(bench, "0c3c0101123456789abc0000", NULL),
        "Request Specification Version answered");
    mu_assert(
        felica_test_replay(bench, "0c380101123456789abc0000", NULL), "Get System Status answered");
    mu_assert(
        felica_test_replay(bench, "0d320101123456789abc010000", NULL),
        "Request Service v2 answered");
    mu_assert(
        felica_test_replay(
            bench, "1e400101123456789abc0001000000112233445566778899aabbccddeeff", NULL),
        "Authentication1 v2 answered");
    // Like any unknown code they do not switch Systems either
    mu_assert(
        felica_test_replay(bench, "0c3c1101123456789abc0000", NULL),
        "Request Specification Version to System 1 answered");
    mu_assert(bench->listener->current_system_idx == 0, "unknown command switched the System");
    felica_test_bench_free(bench);
}

// Authentication1 v2 {100C}, Authentication2 v2 and two Read v2 of the real card
MU_TEST(felica_aes_mutual_authentication) {
    FelicaTestBench* bench =
        felica_test_aes_bench_alloc("10b8d128e782f8c88f2ba07ccafa9ae3", "15d85e26");
    mu_assert(bench, "AES dump not loaded");
    const uint8_t* idm = bench->data->idm.data;

    mu_assert(
        felica_test_replay(
            bench,
            "1e40010107018d1e970000010c107be8ee432a8afa7895a4ebce98de6e99",
            "2e41010107018d1e9700f30513b1dc9fce514add297a2facad9445fada4cfe7bfe24c86d328117cd"
            "303015d85e26"),
        "Authentication1 v2");
    mu_assert(felica_test_request_response(bench, idm) == 1, "Mode 1 after Authentication1 v2");
    mu_assert(
        felica_test_replay(
            bench,
            "1a42010107018d1e9700d4df64ab10f7218863a988469c935e21",
            "1c4300009e14765984545570274c910246f1d62ea011ac0d134ed765"),
        "Authentication2 v2");
    mu_assert(felica_test_request_response(bench, idm) == 2, "Mode 2 after Authentication2 v2");
    mu_assert(
        felica_test_replay(
            bench,
            "0f440100e8acf629a4b2d0347dbf66",
            "1f4502009233e4fb47722fc8b0bee8f145b17502df38eb37a66884a4be6d83"),
        "Read v2 of one Block");
    mu_assert(
        felica_test_replay(
            bench,
            "11440300cff0be2606b5daf44af412d07e",
            "2f4504005bca1021d7e67a63b1000233a995f89b03415d41a63c39fb0807c291ad70630021980de2"
            "170a5004d2cd23"),
        "Read v2 of two Blocks");

    // Reset Mode ends the session: its frames are no longer answered
    mu_assert(
        felica_test_replay(bench, "0c3e010107018d1e97000000", "0c3f010107018d1e97000000"),
        "Reset Mode");
    mu_assert(
        felica_test_replay(bench, "0f440500f29658ec600f3d599f5700", NULL),
        "Read v2 answered after Reset Mode");

    felica_test_bench_free(bench);
}

// One session of the real card, Node Code List {100C, 1012}: what is answered in which
// mode, the transaction number, the MAC and the status flags of Read v2
MU_TEST(felica_aes_session_rules) {
    FelicaTestBench* bench =
        felica_test_aes_bench_alloc("c99fa094862b6790544e9e1b1393960f", "a8335893");
    mu_assert(bench, "AES dump not loaded");
    const uint8_t* idm = bench->data->idm.data;

    mu_assert(
        felica_test_replay(bench, "1a42010107018d1e97000717b1930ecc03bbd40362ef7cf7c7bd", NULL),
        "Authentication2 v2 answered in Mode 0");
    mu_assert(
        felica_test_replay(
            bench,
            "2040010107018d1e970000020c1012107471c10441df7633bb31d4d6cf53c817",
            "2e41010107018d1e9700b3660f30edecfa6d7de655d2eace461a0acda0137017ba7d85b9a5d1720d"
            "d086a8335893"),
        "Authentication1 v2");

    // Mode 1: no Read v2 yet, and a wrong 2B changes nothing
    mu_assert(
        felica_test_replay(bench, "0f440100cad376a4b55746d9479b77", NULL),
        "Read v2 answered in Mode 1");
    mu_assert(
        felica_test_replay(bench, "1a42010107018d1e97000617b1930ecc03bbd40362ef7cf7c7bd", NULL),
        "Authentication2 v2 with a wrong 2B answered");
    mu_assert(felica_test_request_response(bench, idm) == 1, "wrong 2B left Mode 1");
    mu_assert(
        felica_test_replay(
            bench,
            "1a42010107018d1e97000717b1930ecc03bbd40362ef7cf7c7bd",
            "1c43000037a0d4038cca13e14349db0c7ee3b9db27bf3f71d10653e9"),
        "Authentication2 v2");
    mu_assert(felica_test_request_response(bench, idm) == 2, "Mode 2 after Authentication2 v2");

    // Mode 2: no Read Without Encryption, but the plain AES commands still run
    mu_assert(
        felica_test_replay(bench, "1006010107018d1e9700010910018000", NULL),
        "Read Without Encryption answered in Mode 2");
    mu_assert(
        felica_test_replay(
            bench, "0d32010107018d1e9700010c10", "1233010107018d1e9700000041010d10ffff"),
        "Request Service v2 in Mode 2");
    mu_assert(
        felica_test_replay(
            bench,
            "0c3c010107018d1e97000000",
            "1a3d010107018d1e970000000000850500850000008500850085"),
        "Request Specification Version in Mode 2");
    mu_assert(
        felica_test_replay(bench, "0c38010107018d1e97000000", "1039010107018d1e970000000002ff00"),
        "Get System Status in Mode 2");

    // Transaction number: above the last one the card sent, with any gap
    mu_assert(felica_test_replay(bench, "0f4400004ac2ca2602fc91e88f712e", NULL), "TN 0 answered");
    mu_assert(
        felica_test_replay(
            bench,
            "0f440500f29658ec600f3d599f5700",
            "1f4506009e6d3d79bf4ec8001f471c4bb94a7ca4808b46f1092179b00dae84"),
        "TN 5");
    mu_assert(felica_test_replay(bench, "0f440500f29658ec600f3d599f5700", NULL), "TN 5 replayed");
    mu_assert(
        felica_test_replay(bench, "0f4406004f23115c26ca966d7c1055", NULL),
        "TN 6, the last response's, answered");
    mu_assert(
        felica_test_replay(
            bench,
            "0f4407008c287cbd6763aa9f6fb9ae",
            "1f45080097d26d5b8fc4f4f88dce7c3bfbbc951440990307e4f541a7b3fb9c"),
        "TN 7");
    mu_assert(
        felica_test_replay(
            bench,
            "0f440900ec639376928dfa926d44ac",
            "1f450a00a02c125aa7ef7ea46f59eb01b0726a2acbff309296a800b5066b48"),
        "TN 9");
    mu_assert(
        felica_test_replay(bench, "0f440a00e8a6a74cb8d5b55178e9af", NULL),
        "TN 10, the last response's, answered");

    // A frame with a wrong MAC is ignored and does not use up its TN
    mu_assert(
        felica_test_replay(bench, "0f441400cf9ed80a83deb4335c71a7", NULL), "wrong MAC answered");
    mu_assert(felica_test_request_response(bench, idm) == 2, "wrong MAC left Mode 2");
    mu_assert(
        felica_test_replay(
            bench,
            "0f441400cf9ed80a83deb4335c71a6",
            "1f4515009897fd2eff1ffe82dbd15583b4720a7a4137555a7c1551984b7005"),
        "TN 20 after the wrong MAC");

    // Purse Block of 1012, the second node
    mu_assert(
        felica_test_replay(
            bench,
            "0f441600bae958b0c42b97f6a2a03d",
            "1f4517005ece592534626f38ec6f604eae6b3bbecfec5d109c81b42fb3ce07"),
        "Read v2 of the Purse Block");
    // Status flags: order beyond the Node Code List 01 A3, Block Number 01 A8, n = 0 FF A2
    mu_assert(
        felica_test_replay(bench, "0f44180073f14116d6bea4dddc0abc", "0e451900bc9a31672431face854b"),
        "order beyond the Node Code List");
    mu_assert(
        felica_test_replay(bench, "0f441a004e999158f5a1fd5d321f5a", "0e451b00d96eee2be8853b761375"),
        "Block Number out of range");
    mu_assert(
        felica_test_replay(bench, "0d441c00e59581059817311381", "0e451d00162aa4a453e404cff5e3"),
        "n = 0");
    // A byte behind the Block List is ignored; a Block List that is too short gets no
    // answer and keeps its TN, which the three-byte element then uses
    mu_assert(
        felica_test_replay(
            bench,
            "10441e00577f2fdc97311d02eb67a327",
            "1f451f001e9f62f5d84364e247b8339682ca4a13d64f3531317c6ff36835d6"),
        "byte behind the Block List");
    mu_assert(
        felica_test_replay(bench, "0f442000fc925822073991a3a14b4f", NULL),
        "short Block List answered");
    mu_assert(
        felica_test_replay(
            bench,
            "10442000b2bbeb70ac6d21a70e242cab",
            "1f4521006ec8b7fd93c58eda64ccdf05b975a84fcd6a66374eb0725b15f32c"),
        "three-byte Block List Element");
    mu_assert(
        felica_test_replay(bench, "0f442200f126633bdc7e67ea270c49", "0e4523000b1b5fb2d1eb092641e4"),
        "Access Mode 001 on a Read");

    // The DES Read is not answered in an AES session, nor is a second Authentication2 v2;
    // the session goes on
    mu_assert(
        felica_test_replay(bench, "121400000000000000000000000000000000", NULL),
        "DES Read answered in an AES session");
    mu_assert(
        felica_test_replay(bench, "1a42010107018d1e97000717b1930ecc03bbd40362ef7cf7c7bd", NULL),
        "Authentication2 v2 answered again in Mode 2");
    mu_assert(felica_test_request_response(bench, idm) == 2, "left Mode 2");
    mu_assert(
        felica_test_replay(
            bench,
            "0f4424009e335c2ace548af0c3507d",
            "1f452500b6a32ed1854c1bfc99c8f3751c889675c58b6aa7878be139e37f3b"),
        "TN 36");

    felica_test_bench_free(bench);
}

// Node Code Lists the real card refuses: the card stays silent and in Mode 0
MU_TEST(felica_aes_auth1_node_list) {
    FelicaTestBench* bench = felica_test_aes_bench_alloc("00", "00");
    mu_assert(bench, "AES dump not loaded");
    const uint8_t* idm = bench->data->idm.data;

    static const char* const refused[] = {
        // an authentication-not-required Service alone
        "1e40010107018d1e970000010910000102030405060708090a0b0c0d0e0f",
        // ... or ahead of a key-bearing node
        "2040010107018d1e9700000209100c10000102030405060708090a0b0c0d0e0f",
        "2240010107018d1e970000030c1009100000000102030405060708090a0b0c0d0e0f",
        // unknown node
        "1e40010107018d1e970000013412000102030405060708090a0b0c0d0e0f",
        // n = 0
        "1c40010107018d1e97000000000102030405060708090a0b0c0d0e0f",
        // Operation Parameter 01
        "1e40010107018d1e970001010c10000102030405060708090a0b0c0d0e0f",
        // 1A one byte short
        "1d40010107018d1e970000010c10000102030405060708090a0b0c0d0e",
        // 17 nodes
        "3e40010107018d1e9700001108100a100c100e10101012101410161008110a110c110e11101112111411"
        "16110820000102030405060708090a0b0c0d0e0f",
    };
    for(size_t i = 0; i < COUNT_OF(refused); i++) {
        mu_assert(felica_test_replay(bench, refused[i], NULL), "refused Node Code List answered");
        mu_assert(felica_test_request_response(bench, idm) == 0, "refused list left Mode 0");
    }

    // Accepted by the card: Area and System nodes, a key-free Service behind a keyed one,
    // the same node twice, 16 nodes, bytes behind 1A. (Their answers depend on keys this
    // dump does not have, so only the acceptance is checked.)
    static const char* const accepted[] = {
        "1e40010107018d1e970000010000000102030405060708090a0b0c0d0e0f",
        "1e40010107018d1e97000001ffff000102030405060708090a0b0c0d0e0f",
        "2040010107018d1e970000020c100910000102030405060708090a0b0c0d0e0f",
        "2040010107018d1e970000020c100c10000102030405060708090a0b0c0d0e0f",
        "2240010107018d1e97000003002001200820000102030405060708090a0b0c0d0e0f",
        "2040010107018d1e970000010c10000102030405060708090a0b0c0d0e0faabb",
        "3c40010107018d1e9700001008100a100c100e10101012101410161008110a110c110e11101112111411"
        "1611000102030405060708090a0b0c0d0e0f",
    };
    for(size_t i = 0; i < COUNT_OF(accepted); i++) {
        uint8_t tx[FELICA_TEST_BUFFER_SIZE];
        const size_t tx_size = felica_test_hex(accepted[i], tx, sizeof(tx));
        mu_assert(felica_test_exchange(bench, tx, tx_size), "accepted Node Code List refused");
        mu_assert(bit_buffer_get_size_bytes(bench->rx) == 46, "Authentication1 v2 length");
        mu_assert(felica_test_request_response(bench, idm) == 1, "accepted list left Mode 0");
        mu_assert(
            felica_test_replay(bench, "0c3e010107018d1e97000000", "0c3f010107018d1e97000000"),
            "Reset Mode");
    }

    felica_test_bench_free(bench);
}

// Read v2 and Write v2 as a real AES card (IC code 44) answers them: one whole session,
// Node Code List {1108, 110C, 110A, 110E, 1110, 1112, 1114, 1116}, recorded from the
// card and replayed frame by frame. The frames are sealed with the session keys, so
// every answer only comes out identical if the card's state is, after each write.
//
// The label of a step is the command in short: r = Read v2, w = Write v2, x46 = the raw
// Write v2 payload, an element is <order in the Node Code List>.<Block Number>[.<Access
// Mode>], @XX stands for Block Data filled with that byte. What the session covers:
//   - a Read v2 of 15 Blocks, a response of 255 bytes, and FF A2 for 16;
//   - random Blocks: one, several, the same one twice (the last datum stays), a
//     three-byte Block List Element, 13 Blocks in one command;
//   - A5 for a read-only Service, A8 for a Block Number out of range, A3 for an order
//     beyond the Node Code List, A7 for an Access Mode the Service does not have, FF A2
//     for n = 0 and n = 14, no answer for Block Data that is too short, a byte behind
//     the Block Data ignored;
//   - cyclic Blocks: the rotation, a resent datum changing nothing, A8 for any Block
//     Number but 0, two data in one command;
//   - purse Blocks: decrement, a repeated Execution ID, a decrement beyond the balance,
//     cashback, Direct Access.
typedef struct {
    const char* step;
    const char* tx;
    const char* rx;
} FelicaTestAesStep;

static const FelicaTestAesStep felica_test_aes_write_session[] = {
    {
        "Authentication1 v2",
        "2c40010107018d1e9700000808110c110a110e111011121114111611bd21ee1a4418f7203ac508d3"
        "4d03cc0c",
        "2e41010107018d1e97006a481c28acf72fb3a596ce83bb5e3fccb3b168a07c735c6490b98f5f55bb"
        "baf7eab171a2",
    },
    {
        "Authentication2 v2",
        "1a42010107018d1e97004228682a9dbc7b1fd8184cbf0dd019c2",
        "1c43000045761b82d43dcd2552b47fb27c778889e064d0263fc0fc42",
    },
    {
        "r:0.0,0.1,0.2,0.3,0.4,0.5,0.6,0.7",
        "1d440100918ca7c4faf59a6321de0c3e2039da6f21b97f10606783dc4d",
        "8f450200704cba5162e17f8de1245f829adc31ddc380acbe5a81ee1278ed0b416998e2a0b16cb5c1"
        "e3713f48c80f8ad1f5fae83435f482756737e8abe92c01fa5f7ffbdb6e619cf21bacc28d3f8192cf"
        "53f51e8d0f9d361a12510734760aafceb7376e3921aa5ed326c7c814c2894fe61ae638d4bb5919de"
        "ab0ca53a5aee715f1605f9eeace12cc859cde63f12ccaa",
    },
    {
        "r:1.0,1.1,1.2,1.3",
        "15440300ccd7333c0d1265555039b6a7a8ae9fa62d",
        "4f45040012a0986d11c6e457e1d9d07f4e021183f39d6af94803d3525d582ca8835cbaffc946eecc"
        "c02a3c26d6d6231a60263f7a74da15f3d028892c6a433665d6c89a29c1d61075705d4bc1edf6e2",
    },
    {
        "r:4.0",
        "0f4405009f4d2af4d46ca4b0e5bbff",
        "1f450600954aeb5ab5ed61c0a4ade2cfa454339be1c1464793c2dafb99f510",
    },
    {
        "r:0.0,0.1,0.2,0.3,0.4,0.5,0.6,0.7,1.0...",
        "2b440700912b6981859c725a90ab96c1102077e2d8e9b363a17e8a31dec6603384428dae1e01d8ab"
        "15508a",
        "ff450800fd75ea42efc93429ee4e3e07b5e57a090724964d81d949e72a3b369e0a4e5972fdc8427a"
        "1d1cd63b6a900ce9fa263bbaf38eb0e9677241ef81973baa9c0bc8a7b6213c3f8ad31992e2d126a3"
        "1ef33e51905650bc1a7bfe51d3df25541424d3472a05facf109cdc6d9dae9f23ff34b6752b1b67ac"
        "7bed11eb235b6c968025d9f563c27c0cd925f44eb0b59ec07eee17c57dd696a8216da0b7c1a1943a"
        "9c26f4c9f141becc064c5e0906007f603035a923f7b0ae2693299245f027b7bac3b331ec741fe6cc"
        "d06cbce978906182e3da0fe8f1032d4c9670fd15c6ce925989e87f8f09bd634e5c47784a2f2daf24"
        "c80d9fa411e46ada9d73f0f4dc1079",
    },
    {
        "r:0.0,0.1,0.2,0.3,0.4,0.5,0.6,0.7,1.0...",
        "2d44090037522f1a7d0c19d77f83e3fd6c45070f9cda8af1ee23275808b168942ab75633d47ffb1a"
        "66e95d58ce",
        "0e450a00e6d628c91304918f22a3",
    },
    {
        "w:0.0:@A1",
        "1f460b000a9f20352a1f2c69b0884e2ff4d5f7cd20a8f1ad778f925a75abd9",
        "0e470c00a76431c808d1c2504b69",
    },
    {
        "r:0.0",
        "0f440d0044c9fd57b665b405afa3f5",
        "1f450e00a43f67f1b4b14e89708e41e225cbdbbcc61307fde7492c6e85c07f",
    },
    {
        "w:0.1,0.2:b1b1b1b1b1b1b1b1b1b1b1b1b1b...",
        "31460f00fbc4a4b2a0c35bb4b56102517912c7131edd5c75d269b88a3c701751a5b6c6b6534ebdaf"
        "2dbaf53db5a146b1a0",
        "0e471000203dfae7ac50c5af83fb",
    },
    {
        "r:0.0,0.1,0.2,2.1",
        "15441100eb9b32d75f7a04704ae788703809dfae6a",
        "4f4512004749902fa32437faae1e5cb5b596b5450dd7b4deef171b3558b4dd80e1bbe5fe5a2a3529"
        "24da6fd36c4aec43da296d9a3329b495f6da25b4f5f5dbb88c5282df2631a5cfc34e2d2290a658",
    },
    {
        "w:0.3,0.3:c1c1c1c1c1c1c1c1c1c1c1c1c1c...",
        "314613000a5b87bafdecde8f8239eda03ba730d112879658b038fbc05ee13c47acdb443e32d16e51"
        "192197ee1b547b795b",
        "0e471400b95334da82d9e93fb783",
    },
    {
        "r:0.3",
        "0f441500f4d69fdeb976f57d412e7b",
        "1f45160089be3bb689b78b9d8330140f88131eb5463dc5ce717be948674540",
    },
    {
        "w:0.4.0.x:@D4",
        "20461700e95de3803cc32c8075d2cb6c6123c1e35daeb3d6761c2185b16f5867",
        "0e471800615e9390c18772a10087",
    },
    {
        "r:0.4",
        "0f44190050fdb8049efecf3dbd63b5",
        "1f451a000de03eded210465088704fb9f1cbda8f59c4f615bbab5f6f14dfbc",
    },
    {
        "w:2.0:@EE",
        "1f461b0071da061c04eac035b7a1e9d0dd7b8458fed569a6ed4eebdc5dc5d6",
        "0e471c00fade3d218da3dfde1276",
    },
    {
        "w:3.0:@EE",
        "1f461d00a133015b7d3eee5777bc937059db1de5984d41b2605d074859d341",
        "0e471e004feee213b714976f4274",
    },
    {
        "w:0.8:@EE",
        "1f461f002ff53a452e82ccc45277a57abd87bd37676af9b3167d5d344563bc",
        "0e472000bd7d7e9a329d431a641b",
    },
    {
        "w:8.0:@EE",
        "1f4621006445d99c1738228b949fd395ac388d5b64a34636b5d05d1ca505fc",
        "0e472200877279f5966d3980138c",
    },
    {
        "w:0.5,0.8:@EE",
        "31462300d8ad7590ac89650b1c39ce4f7fef66d7552d2012ad87aff5f816e9967c1d1925e2a1c1f6"
        "6586304022de44bb17",
        "0e4724006c69596c7791d7fccac3",
    },
    {
        "w:0.5,8.0:@EE",
        "314625005d49f5bd8d753d080e9e0cbf5b72e5d991df0020479fd597e56560e20f13c9c7516fdef0"
        "ea23c3f4c66fb312de",
        "0e472600e027a0a67a648272b45e",
    },
    {
        "x46:00",
        "0d4627002463fc935817dc9c63",
        "0e472800ea0dc9d19d89d9d85b1b",
    },
    {
        "w:0.5.1:@EE",
        "1f462900f70b82fd3b98c6db20286dad47075ba528605739e7d219b7ca6d2f",
        "0e472a00765f4d2be10579a355e4",
    },
    {
        "w:0.5.2:@EE",
        "1f462b00effb267bc544f7c1bbce89b5bf2f265c52f5d5181aef93273c84bf",
        "0e472c0066f0f1bb1ba74ef8bf4b",
    },
    {
        "x46:01800500112233445566778899aabbccddee",
        "1e462d00030ceff1e15c1afbfafcf6779cca7ecb3f819a0eeaecdcc7c9a4",
        NULL,
    },
    {
        "r:0.5",
        "0f442e00b5f674ea17365076151ea7",
        "1f452f007a27182fdf255939431c14a21b7aed4fe801d369f630147d46f746",
    },
    {
        "x46:01800500112233445566778899aabbccd...",
        "20463000dc222f0b4aa10735d6b7dcaaf0852f9ddc04e1f48f1422b60856dd5f",
        "0e4731003714a64583fa0411f4b7",
    },
    {
        "r:0.5",
        "0f443200ea485d5c49a309a2464936",
        "1f45330051161582bd27f36e4e7b58c5ef6c6e83c98e43b60cdbef636c6d75",
    },
    {
        "w:0.0,0.1,0.2,0.3,0.4,0.5,0.6,0.7,1.0...",
        "f746340077b95a703d33e9cc90ff048e2f5a1b1283911b09041977cfe6651e869c29a150f99964c2"
        "10034297f2b6c0c7794a85ea78b51e13d72d907706ed9587a946713aa50acc9a6bf6bc48048a7692"
        "8a624371a02ccf7d7b5c1178d3a063eafea27358eb8d7e05241b2b9177853151b1154e29f9ec7bec"
        "dbb7eb5c0b2b0f5a2df201d827db022b1b4b0609cb24e3d5c9286cf3a79f619aabb37c9402b1fe72"
        "4da5ebdf2e7a7a915f75f3f9d51625e0449961fb1d98b8b4f79eba77e0f0f5bf75c58ced2b228b71"
        "ec0911ee74a31a35499e55be9ac8c539c5a55c2e49e7e3c32aef82a7741067b6978acf895ff6891d"
        "091acf7f29aea8",
        "0e47350077175b805dc9fc96b24d",
    },
    {
        "x46:0e8000",
        "0f46360094fb8562a9ffbc2f633f44",
        "0e473700981a74df27f65665e516",
    },
    {
        "w:0.0,0.1,0.2,0.3,0.4,0.5,0.6,0.7,0.0...",
        "f7463800262726f797bd691db44bfb7a327d7f39c1b50720e29217b1a979342d99f02ae7706e7691"
        "d4dfbf8cd02abbc8909d9ccf25cb7e9648739192d5e4f5a2967702a7d0cd1a67f8023c5eea5a8998"
        "4c37dbc0a2f0083a9ff69ce30644dc521bd705eb45b9463669fb7273fb846c1b95f81a36545fb243"
        "1beb9795fe384ea2032c0be8269403527a3acfe2e53cf5dd68c13fa583b47800809f25c0e41a8bcd"
        "a9fdb46eabe27e8cdac88512af1b3e7f3075f685115b5d6462fae63ac962e213bd33cfa299110ada"
        "8e6a16f51779039a9c4b3f7c45f8b2f53f7ff9e0d4cf3ecd6e2b7f20c164221db7868057bd9d4889"
        "402dcfcb26cd1d",
        "0e473900422066ba1ea61dadfd51",
    },
    {
        "r:0.0,0.1,0.2,0.3,0.4,0.5,0.6,0.7",
        "1d443a001a5216a39221da35098223bc75e6d28814592b6b49571c91f4",
        "8f453b00f9f8e250f3431cdcc406e7b410fbe6e110efa9a685e27bc0989ff8647b5c057120c1dc9f"
        "409dd216a3f0e0b22a57629a0e2b3f1ca466eaf14ed4f1535be2b8dea57e8ec725fe0a2dd45c6489"
        "894c0cd05e3c25b0182f26b058e9398f78086c59a02527657927c6fae06ac602fa826ab5ed45f204"
        "776a677ab307eac1cdddaabbde7036a4c3f24a28dcaa94",
    },
    {
        "w:1.0:c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0",
        "1f463c005a0949a11c925bdf1164069caa89faa88482d3a2e4ef358632b464",
        "0e473d00292284f2b7364e6b05ea",
    },
    {
        "r:1.0,1.1,1.2,1.3",
        "15443e00310e478f90e856c97ee71559932f2cb98b",
        "4f453f007e32a68419b77def772423bcf55ac319325c517b828c10a72edd72cbfe29e768d1ae9243"
        "ccd91977d378964e8e3148687b5a83626f38cb1eca57b873f77a6efe429468bef2e1c820d44166",
    },
    {
        "w:1.0:c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0",
        "1f464000db07ad1f20c5c15928b3f979c8850aefaeeb608f80a42720b1f1e6",
        "0e474100b925ce7d8de56ecf64c1",
    },
    {
        "r:1.0,1.1,1.2,1.3",
        "154442004a5661c2343ea60d8b281eca7e42621d62",
        "4f4543001c3618c5402134e5199229f243a16d57048f0c71b2bd1f3b37df5a60d9642e229ae4674c"
        "73cdd75e001c6726d5116f0f822b8391a1c81eabadc4dbf69636f99f0eda1350b8cab65b0fdfcf",
    },
    {
        "w:1.1:@C5",
        "1f464400574ab2118349774c4fda9d83103230e6fc4e4a1e983e98d4ad7664",
        "0e47450042af13531f2858ea54be",
    },
    {
        "w:1.0.1:@C5",
        "1f46460008b29d5211c2495731c55b93fa9ff6c2f7111a8a9b5d4aaf9978b0",
        "0e474700db0f2d08d7f2d71de084",
    },
    {
        "r:1.0,1.1",
        "11444800ab6b6cff7a80a34ca2a7373ec3",
        "2f45490081714aad1745e2132c980eda203e14fdad6c6a25c934be4abfd3cf46882995ba535b0d25"
        "4273891de3e929",
    },
    {
        "w:1.0,1.1:c6c6c6c6c6c6c6c6c6c6c6c6c6c...",
        "31464a0051c45996c7e2d9647cad327afd8ad992cc4cfda748681a245ba49ffc111347d2f719df03"
        "98ba1fc214bff713f0",
        "0e474b009fe5ab81697ef1d2fce1",
    },
    {
        "r:1.0,1.1,1.2,1.3,3.0",
        "17444c0054499a0c6166accee972d71c74031553a54ade",
        "5f454d004fcb226ad2d44632cd38962481b2fc1fa8c618423a338e24cad0a6d0bbebcbbb94614f99"
        "c013482fdfbfe5ed914e512c8b66c730bca2bca4752c9194e503af28824c22ef0efadd984253eebf"
        "1f324bcb94645e691202410797b52c",
    },
    {
        "w:1.0,1.0:c8c8c8c8c8c8c8c8c8c8c8c8c8c...",
        "31464e009463df29ce83c2b05ee8266b83cd0ef9ff7d093e5e54c9ee3c3e22a758cd85e2858e1795"
        "5fac561d4701f67901",
        "0e474f0039814e2a3fd79113a502",
    },
    {
        "r:1.0,1.1,1.2,1.3",
        "1544500050f15346ef1275c58afb261b06e94f6dc8",
        "4f4551004babd2be0711fce13d8803bb9e3da15791359b6f93dda04c540c0359be7f90645c418445"
        "b94d5591b0e61ac1bd959640405c9202cb26c852cfd760d2ee35f76aed8cd4802edad3a31c4198",
    },
    {
        "w:1.1,1.0:cacacacacacacacacacacacacac...",
        "31465200ae445c5f044e00dac81843eda2ac493acc9f401969de32f6acea681244247ea39e0cf17a"
        "1ad58e85f4069da5cb",
        "0e4753001749a5dbe7fcc896f182",
    },
    {
        "r:1.0,1.1,1.2,1.3",
        "154454005df8c8938c666f1779c304f74097182bcb",
        "4f455500b707261179e612cf9b0ce1331d475d66155d0cbe57864d973fd3f6244f2bf9ef0b72842e"
        "389afa9aaed167eadb1712fff15d5809fee983af9ffbcfe3c343337d2a4fa94eed02d3d712c939",
    },
    {
        "w:6.0:0100000000000000000000000000000...",
        "2346560098b6a971fa90c1dde15d5528749a2c98ba42617c191269ad5e2229bf98646b",
        "0e475700b95032ebc2208618aaa0",
    },
    {
        "r:4.0",
        "0f4458003439e454bc843dea9ab847",
        "1f455900295360d02f5c234d646eab09d59c76314004473a1f3945d20f0055",
    },
    {
        "w:6.0:0100000000000000000000000000000...",
        "23465a00ecd77ae426b6258f6cf8889d0f9596594e4e9de914c4ec8929341910b44e9a",
        "0e475b00bc551a152bfe396ab69f",
    },
    {
        "r:4.0",
        "0f445c00bac40c1bdcff8b735d15aa",
        "1f455d00a43bb6d9a18c185d49b7b70ce9885719bbdd537e9b96bfadca8cb3",
    },
    {
        "w:6.0:ffffff7f00000000000000000000000...",
        "23465e00409feacbb86a06b0d3b2a9da8d8ecdeb821660b8d5e00d13eb296a719562e6",
        "0e475f007584d238f8364163a645",
    },
    {
        "r:4.0",
        "0f44600039f71220a4dae6d21505e8",
        "1f456100327aa712c693ef902846930c4c6b475b2a1c2b33f5fb299474fa4f",
    },
    {
        "w:5.0.1:01000000000000000000000000000...",
        "23466200dbf15af299bd1b4ecd92014a6effe44976690d3208855aa7c91cb22b7fa207",
        "0e4763000deaef6dcbf002b9aba5",
    },
    {
        "r:4.0",
        "0f44640010fc2183a9c15e69662b3e",
        "1f456500f28f4ad77af30d47ac0b0e9b400a2109ec8a3c4d2304e4db22d59e",
    },
    {
        "w:5.0.1:01000000000000000000000000000...",
        "23466600bb0a14f2507392cf9c278d08eb8f5de0132f266b9c08dd071bdbd08b78d558",
        "0e476700e612d70b0886144e5af2",
    },
    {
        "r:4.0",
        "0f4468008debd76e92262e7571cdea",
        "1f45690063d816e78ff44e7a2c06f2bbd4a6c00e5df89d34c4101a546524c4",
    },
    {
        "w:5.0:0200000000000000000000000000000...",
        "23466a00c9033007fed5ac6841d00deb5e6bbc8ca0cdc57663726c4c9345a291cfe260",
        "0e476b008352dfde4eca2f5410b9",
    },
    {
        "r:4.0",
        "0f446c00106972422d61501df0aa55",
        "1f456d006ce19f62af27faeb0de9e25cdc18aa75b9de775dc7d49eb10bcf6f",
    },
    {
        "w:6.0.1:01000000000000000000000000000...",
        "23466e00dbfdac4768ce07fa1aa3c3a304dba0b90f00cbf1a7b99aaba4698e569022b4",
        "0e476f0021419117314d95c11a99",
    },
    {
        "w:7.0:0100000000000000000000000000000...",
        "2346700032dcd472faa3ef19a8cb3d5135fb77290afc082be6e4eefbf4cf6e1e4859ce",
        "0e477100f0831ed0bd94f4ce11d0",
    },
    {
        "w:6.1:0100000000000000000000000000000...",
        "23467200d5ddb7df91876185db01abd6ebe8e1c157c4f9aa536e9114db3aa1c8077bb5",
        "0e4773005133a0196b08701f100d",
    },
    {
        "w:4.0:11223344556677889900aabbccdd0102",
        "1f467400446f367d238649d45a9dce3831501fa4de6b0b66e5395d08ae2352",
        "0e477500194f596bc60475d6a033",
    },
    {
        "r:4.0,5.0,6.0,7.0",
        "154476007a6b17380fc944b3cd6af9a8034044767f",
        "4f4577001e6243585b0dba800a475affda949291612aa9be956160f6919695f2fd327870f69ad486"
        "1406ed7994643fa2d8b98aedb2612a584203aa05bd1982c4798f4feb99201a2a3a678129b2e0b6",
    },
    {
        "w:4.0.1:01000000000000000000000000000...",
        "234678003b42ab18caf9149fab1208c00c1c87e42493e9593ac84347fc7d85bde64c7f",
        "0e4779008abd546e8866d9640023",
    },
    {
        "r:4.0",
        "0f447a008ca91fa3f77e8bd6ee9a19",
        "1f457b00f0b7cb9cd184c6d2ee4f98b12c9add8e4d6cbef853b764e6b4dc00",
    },
    {
        "w:0.0,0.1,0.2,0.3,0.4,0.5,0.6,0.7:110...",
        "9f467c00c72641f6232d4f077892b5fd624217668e4225468dfabbc5ccceb5306592f18f9459edd1"
        "0b0de6061d3e159dafa9e10798971d2d0796c98b01117d874f8ce0e6d7d62c28c77d179ad22722bf"
        "37d57853874bdb425f27026c6189f1672d2adf6f257c9622dd6d70ea4dcb41a3f0bf5e482092b8d8"
        "7120db8554e921d17e94c922a64702e87c6b51109eaee41d3cd528bf48fd722e678b7e768da660",
        "0e477d008485de20adac8544b732",
    },
    {
        "w:1.0:110c110c110c110c110c110c110c0000",
        "1f467e00ad69531d1d0d9250e4f0978496b409d252a0d7d2e9942e8672c804",
        "0e477f00a15cae376288ded0f711",
    },
    {
        "w:1.0:110c110c110c110c110c110c110c0001",
        "1f468000c9da2e5739a32649b1645856aafca31345669faf596ea0f330b841",
        "0e478100040845ae23017fa844d3",
    },
    {
        "w:1.0:110c110c110c110c110c110c110c0002",
        "1f4682001b2c256e7c1486fff868a313a71a785e1a1ae4bb59104002cf8be2",
        "0e4783004985b60be29657167bf4",
    },
    {
        "w:1.0:110c110c110c110c110c110c110c0003",
        "1f468400625587cc4014433feb814733ca3bac3f23273549297ee382fa77dc",
        "0e4785004276f50143a0bf8d0a60",
    },
    {
        "w:4.0:10270000000000000000000000000001",
        "1f4686002197ad14e1b5dd0911c953db50e523c0013657b8d34f44d8f102a9",
        "0e478700142100c8eb7383e5d4be",
    },
    {
        "r:0.0,0.1,0.2,0.3,0.4,0.5,0.6,0.7",
        "1d4488000f2a7951c0352088d2c2c6293076308189c3e541678c0ce1c2",
        "8f458900a3839c3ca0f4daf39e3998453e68813700c62d20fd8cc450b465508169ca5fe990cd1e3f"
        "f9968e7493cdddeb1881372414454d02a83b339f84e209bf0fb1ccf882d3c4ec028d0a75341a527f"
        "57aee016c8b8fa3253717d93621470941d5419c5b4d581214d356c053b1231c693eed7bd51d7f1d2"
        "43952b6b241ec76062f3ce9fb68a397202f8f85705bace",
    },
    {
        "r:1.0,1.1,1.2,1.3",
        "15448a00414ef846b687ec2656c9f1bc86686d2ccd",
        "4f458b001e75468ebcf877e63d487cdfebb12e6c59f08ea75286b2646007933e7ec2a34d0280e87b"
        "e9cc5fe2c884551c0f5ae3c7dc57a2b2e0f0a8c530fe27c8f1e0447d9e9d8e36f13ebe6f3e364b",
    },
    {
        "r:4.0",
        "0f448c004ace3964b6493b2259bb25",
        "1f458d001a282656008d91a85f018689eb15f6177c81d5618b37e7cc87cc5f",
    },
};

// The Blocks of Area 1100, which the dump lacks: none of them is readable without
// authentication. As the real card held them when the session was recorded.
static void felica_test_aes_add_area_1100_blocks(FelicaTestBench* bench) {
    enum {
        Random1108Blocks = 8,
        Cyclic110CBlocks = 4,
        AddedBlocks = Random1108Blocks + Cyclic110CBlocks + 1,
    };
    FelicaSystem* system = simple_array_get(bench->data->systems, 0);
    const uint32_t count = simple_array_get_count(system->public_blocks);
    FelicaPublicBlock* kept = malloc(count * sizeof(FelicaPublicBlock));
    memcpy(kept, simple_array_get_data(system->public_blocks), count * sizeof(FelicaPublicBlock));
    simple_array_init(system->public_blocks, count + AddedBlocks);
    FelicaPublicBlock* blocks = simple_array_get_data(system->public_blocks);
    memcpy(blocks, kept, count * sizeof(FelicaPublicBlock));
    free(kept);

    FelicaPublicBlock* block = blocks + count;
    for(uint8_t i = 0; i < Random1108Blocks; i++, block++) {
        felica_test_set_block(block, 0x1108, i, 0x00);
        for(size_t j = 0; j < FELICA_DATA_BLOCK_SIZE; j += 2) {
            block->block.data[j] = 0x11;
            block->block.data[j + 1] = 0x08;
        }
    }
    for(uint8_t i = 0; i < Cyclic110CBlocks; i++, block++) {
        felica_test_set_block(block, 0x110C, i, 0x00);
        for(size_t j = 0; j < FELICA_DATA_BLOCK_SIZE - 2; j += 2) {
            block->block.data[j] = 0x11;
            block->block.data[j + 1] = 0x0C;
        }
        // The newest entry, in Block 0, carries the highest number
        block->block.data[FELICA_DATA_BLOCK_SIZE - 1] = Cyclic110CBlocks - 1 - i;
    }
    // Purse of 1110/1112/1114/1116: 10000, Execution ID 0001
    felica_test_set_block(block, 0x1110, 0, 0x00);
    block->block.data[0] = 0x10;
    block->block.data[1] = 0x27;
    block->block.data[15] = 0x01;
}

MU_TEST(felica_aes_read_write_session) {
    FelicaTestBench* bench =
        felica_test_aes_bench_alloc("056bd846260ce01affdda7b8561a3608", "eab171a2");
    mu_assert(bench, "AES dump not loaded");
    felica_test_aes_add_area_1100_blocks(bench);

    const char* failed = NULL;
    for(size_t i = 0; !failed && i < COUNT_OF(felica_test_aes_write_session); i++) {
        const FelicaTestAesStep* step = &felica_test_aes_write_session[i];
        if(!felica_test_replay(bench, step->tx, step->rx)) failed = step->step;
    }
    if(failed) FURI_LOG_E(TAG, "AES session differs from the real card at \"%s\"", failed);

    // The session ends by writing back what it changed
    const FelicaSystem* system = simple_array_cget(bench->data->systems, 0);
    const uint32_t count = simple_array_get_count(system->public_blocks);
    const FelicaPublicBlock* purse = simple_array_cget(system->public_blocks, count - 1);
    const bool restored = (purse->block.data[0] == 0x10) && (purse->block.data[1] == 0x27) &&
                          (purse->block.data[15] == 0x01);

    felica_test_bench_free(bench);
    mu_assert(!failed, "Read v2/Write v2 session differs from the real card");
    mu_assert(restored, "the purse was not written back");
}

// The poller records what makes a card an AES one: specification version, encryption
// identifier, system status and both key versions of every node
MU_TEST(felica_aes_read) {
    NfcDevice* nfc_device = nfc_device_alloc();
    mu_assert(nfc_device_load(nfc_device, FELICA_TEST_AES_FILE), "nfc_device_load() failed");

    Nfc* poller = nfc_alloc();
    Nfc* listener = nfc_alloc();
    NfcListener* felica_listener = nfc_listener_alloc(
        listener, NfcProtocolFelica, nfc_device_get_data(nfc_device, NfcProtocolFelica));
    nfc_listener_start(felica_listener, NULL, NULL);

    FelicaData* felica_data = felica_alloc();
    FelicaError error = felica_poller_sync_read(poller, felica_data, NULL);

    nfc_listener_stop(felica_listener);
    nfc_listener_free(felica_listener);
    nfc_free(listener);
    nfc_free(poller);

    const FelicaData* expected = nfc_device_get_data(nfc_device, NfcProtocolFelica);
    bool same =
        (error == FelicaErrorNone) &&
        (memcmp(&felica_data->spec_version, &expected->spec_version, sizeof(FelicaCardRecord)) ==
         0) &&
        (simple_array_get_count(felica_data->systems) == 1);
    if(same) {
        const FelicaSystem* system = simple_array_cget(felica_data->systems, 0);
        const FelicaSystem* expected_system = simple_array_cget(expected->systems, 0);
        same =
            felica_system_has_aes(system) && (system->aes.encryption_id == 0x41) &&
            (system->aes.key_version == 0xF012) &&
            (system->key_version == FELICA_KEY_VERSION_UNKNOWN) &&
            (memcmp(&system->status, &expected_system->status, sizeof(FelicaCardRecord)) == 0) &&
            (simple_array_get_count(system->areas) == 3) &&
            (simple_array_get_count(system->services) == 29) &&
            // every Block once per authentication-not-required code that reaches it
            (simple_array_get_count(system->public_blocks) == 80);
        for(uint32_t i = 0; same && i < simple_array_get_count(system->areas); i++) {
            const FelicaArea* area = simple_array_cget(system->areas, i);
            const FelicaArea* expected_area = simple_array_cget(expected_system->areas, i);
            same = (area->code == expected_area->code) &&
                   (area->aes_key_version == expected_area->aes_key_version) &&
                   (area->key_version == FELICA_KEY_VERSION_UNKNOWN);
        }
        for(uint32_t i = 0; same && i < simple_array_get_count(system->services); i++) {
            const FelicaService* service = simple_array_cget(system->services, i);
            const FelicaService* expected_service =
                simple_array_cget(expected_system->services, i);
            same = (service->code == expected_service->code) &&
                   (service->aes_key_version == expected_service->aes_key_version) &&
                   (service->key_version == FELICA_KEY_VERSION_UNKNOWN);
        }
    }
    felica_free(felica_data);
    nfc_device_free(nfc_device);
    mu_assert(error == FelicaErrorNone, "felica_poller_sync_read() failed");
    mu_assert(same, "the AES card was not read back as it is");
}

MU_TEST_SUITE(nfc) {
    nfc_test_alloc();

    MU_RUN_TEST(iso14443_3a_reader);
    MU_RUN_TEST(mf_ultralight_11_reader);
    MU_RUN_TEST(mf_ultralight_21_reader);
    MU_RUN_TEST(ntag_215_reader);
    MU_RUN_TEST(ntag_216_reader);
    MU_RUN_TEST(ntag_213_locked_reader);
    MU_RUN_TEST(mf_ultralight_c_reader);

    MU_RUN_TEST(mf_ultralight_write);

    MU_RUN_TEST(iso14443_3a_4b_file_test);
    MU_RUN_TEST(iso14443_3a_7b_file_test);

    MU_RUN_TEST(mf_ultralight_file_test);
    MU_RUN_TEST(mf_ultralight_ev1_11_file_test);
    MU_RUN_TEST(mf_ultralight_ev1_h11_file_test);
    MU_RUN_TEST(mf_ultralight_ev1_21_file_test);
    MU_RUN_TEST(mf_ultralight_ev1_h21_file_test);
    MU_RUN_TEST(mf_ultralight_ntag_203_file_test);
    MU_RUN_TEST(mf_ultralight_ntag_213_file_test);
    MU_RUN_TEST(mf_ultralight_ntag_215_file_test);
    MU_RUN_TEST(mf_ultralight_ntag_216_file_test);
    MU_RUN_TEST(mf_ultralight_ntag_i2c_1k_file_test);
    MU_RUN_TEST(mf_ultralight_ntag_i2c_2k_file_test);
    MU_RUN_TEST(mf_ultralight_ntag_i2c_plus_1k_file_test);
    MU_RUN_TEST(mf_ultralight_ntag_i2c_plus_2k_file_test);

    MU_RUN_TEST(mf_classic_mini_file_test);
    MU_RUN_TEST(mf_classic_1k_4b_file_test);
    MU_RUN_TEST(mf_classic_1k_7b_file_test);
    MU_RUN_TEST(mf_classic_4k_4b_file_test);
    MU_RUN_TEST(mf_classic_4k_7b_file_test);

    MU_RUN_TEST(mf_classic_reader);
    MU_RUN_TEST(mf_classic_write);
    MU_RUN_TEST(mf_classic_value_block);
    MU_RUN_TEST(mf_classic_send_frame_test);
    MU_RUN_TEST(mf_classic_dict_test);
    MU_RUN_TEST(felica_read);
    MU_RUN_TEST(felica_read_auth);
    MU_RUN_TEST(felica_standard_file_test);
    MU_RUN_TEST(felica_standard_v2_file_test);
    MU_RUN_TEST(felica_standard_v3_file_test);
    MU_RUN_TEST(felica_standard_read);
    MU_RUN_TEST(felica_standard_hex_block_index_load);
    MU_RUN_TEST(felica_standard_duplicate_block_rejected);
    MU_RUN_TEST(felica_mode2_polling_suppressed_until_field_off);
    MU_RUN_TEST(felica_request_response_reports_mode);
    MU_RUN_TEST(felica_read_without_encryption_only_in_mode_0);
    MU_RUN_TEST(felica_reset_mode_returns_to_mode_0);
    MU_RUN_TEST(felica_polling_other_system_switches_to_mode_0);
    MU_RUN_TEST(felica_command_to_other_system_idm_switches);
    MU_RUN_TEST(felica_standard_polling_request_data);
    MU_RUN_TEST(felica_standard_polling_system_selection);
    MU_RUN_TEST(felica_standard_sample_file_test);
    MU_RUN_TEST(felica_lite_ignores_standard_commands);
    MU_RUN_TEST(felica_standard_comm_performance_file_test);
    MU_RUN_TEST(felica_standard_overlap_write);
    MU_RUN_TEST(felica_standard_purse_write);
    MU_RUN_TEST(felica_standard_cyclic_write);
    MU_RUN_TEST(felica_standard_key_derivation);
    MU_RUN_TEST(felica_standard_mutual_authentication);
    MU_RUN_TEST(felica_aes_file_test);
    MU_RUN_TEST(felica_aes_plain_commands);
    MU_RUN_TEST(felica_aes_commands_unknown_without_aes);
    MU_RUN_TEST(felica_aes_mutual_authentication);
    MU_RUN_TEST(felica_aes_session_rules);
    MU_RUN_TEST(felica_aes_auth1_node_list);
    MU_RUN_TEST(felica_aes_read_write_session);
    MU_RUN_TEST(felica_aes_read);

    MU_RUN_TEST(slix_file_with_capabilities_test);
    MU_RUN_TEST(slix_set_password_default_cap_correct_pass);
    MU_RUN_TEST(slix_set_password_default_cap_incorrect_pass);
    MU_RUN_TEST(slix_set_password_access_all_passwords_cap);

    nfc_test_free();
}

int run_minunit_test_nfc(void) {
    MU_RUN_SUITE(nfc);
    return MU_EXIT_CODE;
}

TEST_API_DEFINE(run_minunit_test_nfc)
