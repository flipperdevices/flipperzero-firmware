#include "hid.h"
#include "boot_keyboard.h"

#include <dialogs/dialogs.h>

#ifndef HID_TRANSPORT_USB
#error "HID_TRANSPORT_USB must be defined"
#endif

#define USB_KEYBOARD_PROFILE_PATH APP_DATA_PATH("usb_keyboard_profile.txt")

HidUsbProfile hid_usb_load_keyboard_profile(void) {
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* file = storage_file_alloc(storage);
    // Default to the standard profile when there is no saved choice.
    char value = '0';

    if(storage_file_open(file, USB_KEYBOARD_PROFILE_PATH, FSAM_READ, FSOM_OPEN_EXISTING)) {
        if(storage_file_read(file, &value, sizeof(value)) != sizeof(value)) value = '0';
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
    return value == '1' ? HidUsbProfileBootKeyboard : HidUsbProfileStandard;
}

static bool hid_usb_save_keyboard_profile(HidUsbProfile profile) {
    furi_assert(profile == HidUsbProfileStandard || profile == HidUsbProfileBootKeyboard);
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* file = storage_file_alloc(storage);
    const char value = profile == HidUsbProfileBootKeyboard ? '1' : '0';
    // Replace only the profile byte so opening the file never truncates the previous setting.
    bool saved =
        storage_file_open(file, USB_KEYBOARD_PROFILE_PATH, FSAM_WRITE, FSOM_OPEN_ALWAYS) &&
        storage_file_write(file, &value, sizeof(value)) == sizeof(value) &&
        storage_file_sync(file);
    saved = storage_file_close(file) && saved;
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
    return saved;
}

void hid_usb_show_settings(Hid* instance) {
    DialogsApp* dialogs = furi_record_open(RECORD_DIALOGS);
    DialogMessage* message = dialog_message_alloc();
    const char* current = instance->usb_keyboard_profile == HidUsbProfileBootKeyboard ?
                              "Boot (8B / 10ms)" :
                              "Standard";
    dialog_message_set_header(message, "Keyboard profile", 64, 0, AlignCenter, AlignTop);
    dialog_message_set_text(message, current, 64, 29, AlignCenter, AlignCenter);
    dialog_message_set_buttons(message, "Standard", NULL, "Boot");
    DialogMessageButton button = dialog_message_show(dialogs, message);
    dialog_message_free(message);

    if(button == DialogMessageButtonLeft || button == DialogMessageButtonRight) {
        const HidUsbProfile profile =
            button == DialogMessageButtonLeft ? HidUsbProfileStandard : HidUsbProfileBootKeyboard;
        if(profile != instance->usb_keyboard_profile) {
            if(hid_usb_save_keyboard_profile(profile)) {
                instance->usb_keyboard_profile = profile;
            } else {
                dialog_message_show_storage_error(dialogs, "Could not save USB profile");
            }
        }
    }
    furi_record_close(RECORD_DIALOGS);
}

void hid_usb_apply_profile(Hid* instance, HidUsbProfile profile) {
    if(instance->usb_active_profile == profile) return;

    FuriHalUsbInterface* interface;
    switch(profile) {
    case HidUsbProfileInactive:
        // The menu and settings do not need to take over the USB connection.
        interface = instance->usb_previous_interface;
        break;
    case HidUsbProfileStandard:
        interface = &usb_hid;
        break;
    case HidUsbProfileBootKeyboard:
        interface = boot_keyboard_get_interface();
        break;
    default:
        furi_crash();
    }
    furi_check(furi_hal_usb_set_config(interface, NULL));
    instance->usb_active_profile = profile;
}

void hid_hal_keyboard_press(Hid* instance, uint16_t event) {
    furi_assert(instance);
    if(instance->usb_active_profile == HidUsbProfileBootKeyboard) {
        boot_keyboard_set_key(event, true);
    } else {
        furi_hal_hid_kb_press(event);
    }
}

void hid_hal_keyboard_release(Hid* instance, uint16_t event) {
    furi_assert(instance);
    if(instance->usb_active_profile == HidUsbProfileBootKeyboard) {
        boot_keyboard_set_key(event, false);
    } else {
        furi_hal_hid_kb_release(event);
    }
}

void hid_hal_keyboard_release_all(Hid* instance) {
    furi_assert(instance);
    if(instance->usb_active_profile == HidUsbProfileBootKeyboard) {
        boot_keyboard_release_all();
    } else {
        furi_hal_hid_kb_release_all();
    }
}

void hid_hal_consumer_key_press(Hid* instance, uint16_t event) {
    furi_assert(instance);
    furi_hal_hid_consumer_key_press(event);
}

void hid_hal_consumer_key_release(Hid* instance, uint16_t event) {
    furi_assert(instance);
    furi_hal_hid_consumer_key_release(event);
}

void hid_hal_consumer_key_release_all(Hid* instance) {
    furi_assert(instance);
    furi_hal_hid_kb_release_all();
}

void hid_hal_mouse_move(Hid* instance, int8_t dx, int8_t dy) {
    furi_assert(instance);
    furi_hal_hid_mouse_move(dx, dy);
}

void hid_hal_mouse_scroll(Hid* instance, int8_t delta) {
    furi_assert(instance);
    furi_hal_hid_mouse_scroll(delta);
}

void hid_hal_mouse_press(Hid* instance, uint16_t event) {
    furi_assert(instance);
    furi_hal_hid_mouse_press(event);
}

void hid_hal_mouse_release(Hid* instance, uint16_t event) {
    furi_assert(instance);
    furi_hal_hid_mouse_release(event);
}

void hid_hal_mouse_release_all(Hid* instance) {
    furi_assert(instance);
    furi_hal_hid_mouse_release(HID_MOUSE_BTN_LEFT);
    furi_hal_hid_mouse_release(HID_MOUSE_BTN_RIGHT);
}
