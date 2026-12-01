#include "../hid.h"
#include "../views.h"

enum HidSubmenuIndex {
    HidSubmenuIndexKeynote,
    HidSubmenuIndexKeynoteVertical,
    HidSubmenuIndexKeyboard,
    HidSubmenuIndexMedia,
    HidSubmenuIndexTikTok,
    HidSubmenuIndexMouse,
    HidSubmenuIndexMouseClicker,
    HidSubmenuIndexMouseJiggler,
    HidSubmenuIndexRemovePairing,
    HidSubmenuIndexUsbSettings,
};

static void hid_scene_start_submenu_callback(void* context, uint32_t index) {
    furi_assert(context);
    Hid* app = context;
    view_dispatcher_send_custom_event(app->view_dispatcher, index);
}

void hid_scene_start_on_enter(void* context) {
    Hid* app = context;
#ifdef HID_TRANSPORT_USB
    hid_usb_apply_profile(app, HidUsbProfileInactive);
#endif
    submenu_add_item(
        app->submenu, "Keynote", HidSubmenuIndexKeynote, hid_scene_start_submenu_callback, app);
    submenu_add_item(
        app->submenu,
        "Keynote Vertical",
        HidSubmenuIndexKeynoteVertical,
        hid_scene_start_submenu_callback,
        app);
    submenu_add_item(
        app->submenu, "Keyboard", HidSubmenuIndexKeyboard, hid_scene_start_submenu_callback, app);
    submenu_add_item(
        app->submenu, "Media", HidSubmenuIndexMedia, hid_scene_start_submenu_callback, app);
    submenu_add_item(
        app->submenu, "Mouse", HidSubmenuIndexMouse, hid_scene_start_submenu_callback, app);
#ifdef HID_TRANSPORT_BLE
    submenu_add_item(
        app->submenu,
        "TikTok Controller",
        HidSubmenuIndexTikTok,
        hid_scene_start_submenu_callback,
        app);
#endif
    submenu_add_item(
        app->submenu,
        "Mouse Clicker",
        HidSubmenuIndexMouseClicker,
        hid_scene_start_submenu_callback,
        app);
    submenu_add_item(
        app->submenu,
        "Mouse Jiggler",
        HidSubmenuIndexMouseJiggler,
        hid_scene_start_submenu_callback,
        app);
#ifdef HID_TRANSPORT_USB
    submenu_add_item(
        app->submenu,
        "USB Settings",
        HidSubmenuIndexUsbSettings,
        hid_scene_start_submenu_callback,
        app);
#endif
#ifdef HID_TRANSPORT_BLE
    submenu_add_item(
        app->submenu,
        "Bluetooth Unpairing",
        HidSubmenuIndexRemovePairing,
        hid_scene_start_submenu_callback,
        app);
#endif

    submenu_set_selected_item(
        app->submenu, scene_manager_get_scene_state(app->scene_manager, HidSceneStart));
    view_dispatcher_switch_to_view(app->view_dispatcher, HidViewSubmenu);
}

bool hid_scene_start_on_event(void* context, SceneManagerEvent event) {
    Hid* app = context;
    bool consumed = false;

    if(event.type == SceneManagerEventTypeCustom) {
#ifdef HID_TRANSPORT_USB
        if(event.event == HidSubmenuIndexUsbSettings) {
            hid_usb_show_settings(app);
            return true;
        }
#endif
        if(event.event == HidSubmenuIndexRemovePairing) {
            scene_manager_next_scene(app->scene_manager, HidSceneUnpair);
        } else {
            HidView view_id;

            switch(event.event) {
            case HidSubmenuIndexKeynote:
                view_id = HidViewKeynote;
                hid_keynote_set_orientation(app->hid_keynote, false);
                break;
            case HidSubmenuIndexKeynoteVertical:
                view_id = HidViewKeynote;
                hid_keynote_set_orientation(app->hid_keynote, true);
                break;
            case HidSubmenuIndexKeyboard:
                view_id = HidViewKeyboard;
                break;
            case HidSubmenuIndexMedia:
                view_id = HidViewMedia;
                break;
            case HidSubmenuIndexTikTok:
                view_id = BtHidViewTikTok;
                break;
            case HidSubmenuIndexMouse:
                view_id = HidViewMouse;
                break;
            case HidSubmenuIndexMouseClicker:
                view_id = HidViewMouseClicker;
                break;
            case HidSubmenuIndexMouseJiggler:
                view_id = HidViewMouseJiggler;
                break;
            default:
                furi_crash();
            }

#ifdef HID_TRANSPORT_USB
            // The other Remote views can send mouse or media reports. Apply the saved
            // keyboard profile only when the user opens the Keyboard view.
            hid_usb_apply_profile(
                app,
                view_id == HidViewKeyboard ? app->usb_keyboard_profile : HidUsbProfileStandard);
#endif
            scene_manager_set_scene_state(app->scene_manager, HidSceneMain, view_id);
            scene_manager_next_scene(app->scene_manager, HidSceneMain);
        }

        scene_manager_set_scene_state(app->scene_manager, HidSceneStart, event.event);
        consumed = true;
    }

    return consumed;
}

void hid_scene_start_on_exit(void* context) {
    Hid* app = context;
    submenu_reset(app->submenu);
}
