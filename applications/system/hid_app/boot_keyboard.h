#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <furi_hal_usb.h>

FuriHalUsbInterface* boot_keyboard_get_interface(void);
void boot_keyboard_set_key(uint16_t event, bool pressed);
void boot_keyboard_release_all(void);
