#include "boot_keyboard.h"

#include <furi.h>
#include <usb_hid.h>

#define BOOT_KEYBOARD_EP       0x81
#define BOOT_KEYBOARD_INTERVAL 10
#define BOOT_KEYBOARD_CONFIG   1

typedef struct {
    uint8_t modifiers;
    uint8_t reserved;
    uint8_t keys[6];
} BootKeyboardReport;

static_assert(sizeof(BootKeyboardReport) == 8, "Invalid boot keyboard report size");

// Use the eight-byte layout from USB HID 1.11, Appendix B.1, in both protocols.
// The host can read the same layout whether it selects Boot or stays in Report mode.
static const uint8_t keyboard_report_descriptor[] = {
    // clang-format off
    0x05, 0x01,       // Generic Desktop
    0x09, 0x06,       // Keyboard
    0xA1, 0x01,       // Application collection
    0x05, 0x07,       // Keyboard/Keypad
    0x19, 0xE0, 0x29, 0xE7,
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08,
    0x81, 0x02,       // Eight modifier bits
    0x75, 0x08, 0x95, 0x01,
    0x81, 0x01,       // Reserved byte
    0x05, 0x08,       // LEDs
    0x19, 0x01, 0x29, 0x05,
    0x75, 0x01, 0x95, 0x05,
    0x91, 0x02,       // Five LED bits
    0x75, 0x03, 0x95, 0x01,
    0x91, 0x01,       // Output padding
    0x05, 0x07,       // Keyboard/Keypad
    0x19, 0x00, 0x29, 0x65,
    0x15, 0x00, 0x25, 0x65,
    0x75, 0x08, 0x95, 0x06,
    0x81, 0x00,       // Six keycode bytes
    0xC0,
    // clang-format on
};

typedef struct {
    struct usb_config_descriptor config;
    struct usb_interface_descriptor interface;
    struct usb_hid_descriptor hid;
    struct usb_endpoint_descriptor endpoint;
} FURI_PACKED BootKeyboardConfig;

// Expose one keyboard interface with one IN endpoint for firmware that needs
// a plain USB keyboard before the operating system starts.
static const BootKeyboardConfig keyboard_config = {
    .config =
        {
            .bLength = sizeof(struct usb_config_descriptor),
            .bDescriptorType = USB_DTYPE_CONFIGURATION,
            .wTotalLength = sizeof(BootKeyboardConfig),
            .bNumInterfaces = 1,
            .bConfigurationValue = BOOT_KEYBOARD_CONFIG,
            .bmAttributes = USB_CFG_ATTR_RESERVED | USB_CFG_ATTR_SELFPOWERED,
            .bMaxPower = USB_CFG_POWER_MA(500),
        },
    .interface =
        {
            .bLength = sizeof(struct usb_interface_descriptor),
            .bDescriptorType = USB_DTYPE_INTERFACE,
            .bNumEndpoints = 1,
            .bInterfaceClass = USB_CLASS_HID,
            .bInterfaceSubClass = USB_HID_SUBCLASS_BOOT,
            .bInterfaceProtocol = USB_HID_PROTO_KEYBOARD,
        },
    .hid =
        {
            .bLength = sizeof(struct usb_hid_descriptor),
            .bDescriptorType = USB_DTYPE_HID,
            .bcdHID = VERSION_BCD(1, 1, 1),
            .bNumDescriptors = 1,
            .bDescriptorType0 = USB_DTYPE_HID_REPORT,
            .wDescriptorLength0 = sizeof(keyboard_report_descriptor),
        },
    .endpoint =
        {
            .bLength = sizeof(struct usb_endpoint_descriptor),
            .bDescriptorType = USB_DTYPE_ENDPOINT,
            .bEndpointAddress = BOOT_KEYBOARD_EP,
            .bmAttributes = USB_EPTYPE_INTERRUPT,
            .wMaxPacketSize = sizeof(BootKeyboardReport),
            .bInterval = BOOT_KEYBOARD_INTERVAL,
        },
};

static struct {
    usbd_device* device;
    BootKeyboardReport report;
    BootKeyboardReport control_report;
    uint8_t protocol;
    uint8_t leds;
    bool awake;
    bool tx_pending;
} keyboard;

static bool boot_keyboard_is_ready(void) {
    return keyboard.device && keyboard.awake &&
           keyboard.device->status.device_cfg == BOOT_KEYBOARD_CONFIG;
}

static void boot_keyboard_send(void) {
    if(!keyboard.tx_pending || !boot_keyboard_is_ready()) return;

    // If a key changes while a report is in flight, retry the latest state when
    // the transfer completes. This also lets a fast key release reach the host.
    keyboard.tx_pending =
        usbd_ep_write(
            keyboard.device, BOOT_KEYBOARD_EP, &keyboard.report, sizeof(keyboard.report)) !=
        sizeof(keyboard.report);
}

static void boot_keyboard_transfer_complete(usbd_device* dev, uint8_t event, uint8_t ep) {
    UNUSED(dev);
    if(event == usbd_evt_eptx && ep == BOOT_KEYBOARD_EP) {
        boot_keyboard_send();
    }
}

static usbd_respond boot_keyboard_configure(usbd_device* dev, uint8_t config) {
    if(config == BOOT_KEYBOARD_CONFIG) {
        if(!usbd_ep_config(
               dev, BOOT_KEYBOARD_EP, USB_EPTYPE_INTERRUPT, sizeof(BootKeyboardReport))) {
            return usbd_fail;
        }
        // Leave the endpoint idle at startup until there is a key report to send.
        usbd_reg_endpoint(dev, BOOT_KEYBOARD_EP, boot_keyboard_transfer_complete);
    } else if(config == 0) {
        usbd_reg_endpoint(dev, BOOT_KEYBOARD_EP, NULL);
        usbd_ep_deconfig(dev, BOOT_KEYBOARD_EP);
    } else {
        return usbd_fail;
    }

    // A new configuration starts with no keys held and uses Report protocol.
    // The host can then select Boot with SET_PROTOCOL.
    keyboard.report = (BootKeyboardReport){0};
    keyboard.protocol = 1;
    keyboard.leds = 0;
    keyboard.tx_pending = false;
    return usbd_ack;
}

static usbd_respond boot_keyboard_reply(usbd_device* dev, const void* data, uint16_t size) {
    dev->status.data_ptr = (void*)data;
    dev->status.data_count = size;
    return usbd_ack;
}

static usbd_respond
    boot_keyboard_control(usbd_device* dev, usbd_ctlreq* request, usbd_rqc_callback* callback) {
    UNUSED(callback);
    if(request->wIndex != 0) return usbd_fail;

    const bool device_to_host = request->bmRequestType & USB_REQ_DEVTOHOST;
    const uint8_t type = request->bmRequestType & ~USB_REQ_DEVTOHOST;
    const uint16_t value = request->wValue;
    const uint16_t length = request->wLength;

    if(type == (USB_REQ_INTERFACE | USB_REQ_STANDARD) && device_to_host &&
       request->bRequest == USB_STD_GET_DESCRIPTOR) {
        switch(value) {
        case USB_DTYPE_HID << 8:
            return boot_keyboard_reply(dev, &keyboard_config.hid, sizeof(keyboard_config.hid));
        case USB_DTYPE_HID_REPORT << 8:
            return boot_keyboard_reply(
                dev, keyboard_report_descriptor, sizeof(keyboard_report_descriptor));
        default:
            return usbd_fail;
        }
    }

    if(type != (USB_REQ_INTERFACE | USB_REQ_CLASS)) return usbd_fail;

    switch(request->bRequest) {
    case USB_HID_SETPROTOCOL:
        if(device_to_host || value > 1 || length != 0) return usbd_fail;
        keyboard.protocol = value;
        return usbd_ack;
    case USB_HID_GETPROTOCOL:
        if(!device_to_host || value != 0 || length != 1) return usbd_fail;
        return boot_keyboard_reply(dev, &keyboard.protocol, sizeof(keyboard.protocol));
    case USB_HID_SETIDLE:
        // A zero idle rate uses on-change reporting. Periodic repeats are unsupported.
        return !device_to_host && value == 0 && length == 0 ? usbd_ack : usbd_fail;
    case USB_HID_GETIDLE: {
        static const uint8_t idle_rate = 0;
        if(!device_to_host || value != 0 || length != 1) return usbd_fail;
        return boot_keyboard_reply(dev, &idle_rate, sizeof(idle_rate));
    }
    case USB_HID_SETREPORT:
        // The host sends keyboard LED state over the control endpoint.
        if(device_to_host || value != (USB_HID_REPORT_OUT << 8) || length != 1) return usbd_fail;
        keyboard.leds = request->data[0];
        return usbd_ack;
    case USB_HID_GETREPORT:
        if(!device_to_host) return usbd_fail;
        if(value == (USB_HID_REPORT_IN << 8)) {
            // Keep the control reply stable while key events update the live report.
            keyboard.control_report = keyboard.report;
            return boot_keyboard_reply(
                dev, &keyboard.control_report, sizeof(keyboard.control_report));
        }
        if(value == (USB_HID_REPORT_OUT << 8)) {
            return boot_keyboard_reply(dev, &keyboard.leds, sizeof(keyboard.leds));
        }
        return usbd_fail;
    default:
        return usbd_fail;
    }
}

static void boot_keyboard_init(usbd_device* dev, FuriHalUsbInterface* interface, void* context) {
    UNUSED(interface);
    UNUSED(context);
    memset(&keyboard, 0, sizeof(keyboard));
    keyboard.device = dev;
    keyboard.protocol = 1;
    usbd_reg_config(dev, boot_keyboard_configure);
    usbd_reg_control(dev, boot_keyboard_control);
    usbd_connect(dev, true);
}

static void boot_keyboard_deinit(usbd_device* dev) {
    // Remove this app's callbacks before handing the USB device back.
    usbd_reg_config(dev, NULL);
    usbd_reg_control(dev, NULL);
    boot_keyboard_configure(dev, 0);
    keyboard.device = NULL;
}

static void boot_keyboard_wakeup(usbd_device* dev) {
    UNUSED(dev);
    keyboard.awake = true;
    boot_keyboard_send();
}

static void boot_keyboard_suspend(usbd_device* dev) {
    UNUSED(dev);
    keyboard.awake = false;
}

FuriHalUsbInterface* boot_keyboard_get_interface(void) {
    // Use the same USB device identity as Remote's standard HID mode.
    static struct usb_device_descriptor device_descriptor = {
        .bLength = sizeof(struct usb_device_descriptor),
        .bDescriptorType = USB_DTYPE_DEVICE,
        .bcdUSB = VERSION_BCD(2, 0, 0),
        .bDeviceClass = USB_CLASS_PER_INTERFACE,
        .bMaxPacketSize0 = 8,
        .idVendor = 0x046D,
        .idProduct = 0xC529,
        .bcdDevice = VERSION_BCD(1, 0, 0),
        .bNumConfigurations = 1,
    };
    static FuriHalUsbInterface interface = {
        .init = boot_keyboard_init,
        .deinit = boot_keyboard_deinit,
        .wakeup = boot_keyboard_wakeup,
        .suspend = boot_keyboard_suspend,
        .dev_descr = &device_descriptor,
        .cfg_descr = (void*)&keyboard_config,
    };

    return &interface;
}

void boot_keyboard_set_key(uint16_t event, bool pressed) {
    const uint8_t key = event;
    const uint8_t modifiers = event >> 8;

    // Prevent USB interrupts from reading a partially updated report.
    FURI_CRITICAL_ENTER();
    if(pressed) {
        keyboard.report.modifiers |= modifiers;
    } else {
        keyboard.report.modifiers &= ~modifiers;
    }

    if(key != 0) {
        uint8_t* slot = memchr(keyboard.report.keys, key, sizeof(keyboard.report.keys));
        if(pressed && !slot) {
            slot = memchr(keyboard.report.keys, 0, sizeof(keyboard.report.keys));
            if(slot) *slot = key;
        } else if(!pressed && slot) {
            *slot = 0;
        }
    }

    keyboard.tx_pending = boot_keyboard_is_ready();
    boot_keyboard_send();
    FURI_CRITICAL_EXIT();
}

void boot_keyboard_release_all(void) {
    FURI_CRITICAL_ENTER();
    keyboard.report = (BootKeyboardReport){0};
    keyboard.tx_pending = boot_keyboard_is_ready();
    boot_keyboard_send();
    FURI_CRITICAL_EXIT();
}
