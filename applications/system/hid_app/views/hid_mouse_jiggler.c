#include "hid_mouse_jiggler.h"
#include <gui/elements.h>
#include "../hid.h"

#include "hid_icons.h"

#define TAG "HidMouseJiggler"

struct HidMouseJiggler {
    View* view;
    Hid* hid;
    FuriTimer* timer;
};

typedef struct {
    bool connected;
    bool running;
    int timer_idx;
    uint32_t start_tick;
    uint32_t last_shown_min;
    uint8_t counter;
} HidMouseJigglerModel;

static const uint32_t auto_stop_minutes[8] = {0, 15, 30, 60, 120, 240, 480, 720};

static void format_duration_minutes(FuriString* out, uint32_t minutes) {
    if(minutes == 0) {
        furi_string_set(out, "Off");
    } else if(minutes < 60) {
        furi_string_printf(out, "%lum", (unsigned long)minutes);
    } else if(minutes % 60 == 0) {
        furi_string_printf(out, "%luh", (unsigned long)(minutes / 60));
    } else {
        furi_string_printf(
            out, "%luh%02lum", (unsigned long)(minutes / 60), (unsigned long)(minutes % 60));
    }
}

static uint32_t remaining_auto_stop_minutes(const HidMouseJigglerModel* model) {
    uint32_t total_ms = auto_stop_minutes[model->timer_idx] * 60000U;
    uint32_t elapsed_ms =
        (furi_get_tick() - model->start_tick) * 1000U / furi_kernel_get_tick_frequency();
    uint32_t remaining_ms = (elapsed_ms < total_ms) ? (total_ms - elapsed_ms) : 0;
    return (remaining_ms + 59999U) / 60000U;
}

static void hid_mouse_jiggler_draw_callback(Canvas* canvas, void* context) {
    furi_assert(context);
    HidMouseJigglerModel* model = context;

    // Header
#ifdef HID_TRANSPORT_BLE
    if(model->connected) {
        canvas_draw_icon(canvas, 0, 0, &I_Ble_connected_15x15);
    } else {
        canvas_draw_icon(canvas, 0, 0, &I_Ble_disconnected_15x15);
    }
#endif

    canvas_set_font(canvas, FontPrimary);
    elements_multiline_text_aligned(canvas, 17, 3, AlignLeft, AlignTop, "Mouse Jiggler");
    canvas_set_font(canvas, FontSecondary);

    // Ok
    canvas_draw_icon(canvas, 32, 25, &I_Space_65x18);

    if(model->running) {
        elements_slightly_rounded_box(canvas, 35, 27, 60, 13);
        canvas_set_color(canvas, ColorWhite);
    }

    canvas_draw_icon(canvas, 43, 29, &I_Ok_btn_9x9);

    if(model->running) {
        elements_multiline_text_aligned(canvas, 60, 37, AlignLeft, AlignBottom, "Stop");
    } else {
        elements_multiline_text_aligned(canvas, 60, 37, AlignLeft, AlignBottom, "Start");
    }
    canvas_set_color(canvas, ColorBlack);

    // Auto-stop timer row
    FuriString* timer_str = furi_string_alloc();
    if(model->running && auto_stop_minutes[model->timer_idx] > 0) {
        uint32_t remaining_min = remaining_auto_stop_minutes(model);
        if(remaining_min == 0) {
            furi_string_set(timer_str, "Auto-stop: <1m");
        } else {
            FuriString* dur = furi_string_alloc();
            format_duration_minutes(dur, remaining_min);
            furi_string_printf(timer_str, "Auto-stop: %s", furi_string_get_cstr(dur));
            furi_string_free(dur);
        }
    } else {
        FuriString* dur = furi_string_alloc();
        format_duration_minutes(dur, auto_stop_minutes[model->timer_idx]);
        furi_string_printf(timer_str, "Auto-stop: %s", furi_string_get_cstr(dur));
        furi_string_free(dur);
    }
    elements_multiline_text_aligned(
        canvas, 64, 46, AlignCenter, AlignTop, furi_string_get_cstr(timer_str));
    furi_string_free(timer_str);
    if(!model->running) {
        if(model->timer_idx > 0) canvas_draw_icon(canvas, 18, 46, &I_ButtonLeft_4x7);
        if(model->timer_idx < (int)COUNT_OF(auto_stop_minutes) - 1)
            canvas_draw_icon(canvas, 106, 46, &I_ButtonRight_4x7);
    }

    // Back
    canvas_draw_icon(canvas, 0, 54, &I_Pin_back_arrow_10x8);
    elements_multiline_text_aligned(canvas, 13, 62, AlignLeft, AlignBottom, "Exit");
}

static void hid_mouse_jiggler_timer_callback(void* context) {
    furi_assert(context);
    HidMouseJiggler* hid_mouse_jiggler = context;
    bool redraw = false;

    with_view_model(
        hid_mouse_jiggler->view,
        HidMouseJigglerModel * model,
        {
            if(model->running && auto_stop_minutes[model->timer_idx] > 0) {
                uint32_t duration_ticks =
                    furi_ms_to_ticks(auto_stop_minutes[model->timer_idx] * 60000U);
                if((furi_get_tick() - model->start_tick) >= duration_ticks) {
                    model->running = false;
                    redraw = true;
                } else {
                    uint32_t remaining_min = remaining_auto_stop_minutes(model);
                    if(remaining_min != model->last_shown_min) {
                        model->last_shown_min = remaining_min;
                        redraw = true;
                    }
                }
            }
            if(model->running) {
                model->counter++;
                hid_hal_mouse_move(
                    hid_mouse_jiggler->hid,
                    (model->counter % 2 == 0) ? MOUSE_MOVE_SHORT : -MOUSE_MOVE_SHORT,
                    0);
            }
        },
        redraw);
}

static void hid_mouse_jiggler_enter_callback(void* context) {
    furi_assert(context);
    HidMouseJiggler* hid_mouse_jiggler = context;

    furi_timer_start(hid_mouse_jiggler->timer, 500);
}

static void hid_mouse_jiggler_exit_callback(void* context) {
    furi_assert(context);
    HidMouseJiggler* hid_mouse_jiggler = context;
    furi_timer_stop(hid_mouse_jiggler->timer);
}

static bool hid_mouse_jiggler_input_callback(InputEvent* event, void* context) {
    furi_assert(context);
    HidMouseJiggler* hid_mouse_jiggler = context;

    bool consumed = false;

    if(event->type == InputTypeShort) {
        with_view_model(
            hid_mouse_jiggler->view,
            HidMouseJigglerModel * model,
            {
                switch(event->key) {
                case InputKeyOk:
                    model->running = !model->running;
                    if(model->running) {
                        model->start_tick = furi_get_tick();
                        model->last_shown_min = auto_stop_minutes[model->timer_idx];
                    }
                    consumed = true;
                    break;
                case InputKeyLeft:
                case InputKeyDown:
                    if(!model->running && model->timer_idx > 0) {
                        model->timer_idx--;
                    }
                    consumed = true;
                    break;
                case InputKeyRight:
                case InputKeyUp:
                    if(!model->running && model->timer_idx < (int)COUNT_OF(auto_stop_minutes) - 1) {
                        model->timer_idx++;
                    }
                    consumed = true;
                    break;
                case InputKeyBack:
                    model->running = false;
                    break;
                default:
                    consumed = true;
                    break;
                }
            },
            true);
    }

    return consumed;
}

HidMouseJiggler* hid_mouse_jiggler_alloc(Hid* hid) {
    HidMouseJiggler* hid_mouse_jiggler = malloc(sizeof(HidMouseJiggler));

    hid_mouse_jiggler->view = view_alloc();
    view_set_context(hid_mouse_jiggler->view, hid_mouse_jiggler);
    view_allocate_model(
        hid_mouse_jiggler->view, ViewModelTypeLocking, sizeof(HidMouseJigglerModel));
    view_set_draw_callback(hid_mouse_jiggler->view, hid_mouse_jiggler_draw_callback);
    view_set_input_callback(hid_mouse_jiggler->view, hid_mouse_jiggler_input_callback);
    view_set_enter_callback(hid_mouse_jiggler->view, hid_mouse_jiggler_enter_callback);
    view_set_exit_callback(hid_mouse_jiggler->view, hid_mouse_jiggler_exit_callback);

    hid_mouse_jiggler->hid = hid;

    hid_mouse_jiggler->timer = furi_timer_alloc(
        hid_mouse_jiggler_timer_callback, FuriTimerTypePeriodic, hid_mouse_jiggler);

    return hid_mouse_jiggler;
}

void hid_mouse_jiggler_free(HidMouseJiggler* hid_mouse_jiggler) {
    furi_assert(hid_mouse_jiggler);

    furi_timer_stop(hid_mouse_jiggler->timer);
    furi_timer_free(hid_mouse_jiggler->timer);

    view_free(hid_mouse_jiggler->view);

    free(hid_mouse_jiggler);
}

View* hid_mouse_jiggler_get_view(HidMouseJiggler* hid_mouse_jiggler) {
    furi_assert(hid_mouse_jiggler);
    return hid_mouse_jiggler->view;
}

void hid_mouse_jiggler_set_connected_status(HidMouseJiggler* hid_mouse_jiggler, bool connected) {
    furi_assert(hid_mouse_jiggler);
    with_view_model(
        hid_mouse_jiggler->view,
        HidMouseJigglerModel * model,
        { model->connected = connected; },
        true);
}
