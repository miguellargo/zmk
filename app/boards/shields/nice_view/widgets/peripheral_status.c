/*
 *
 * Copyright (c) 2023 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 *
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/random/random.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#include <zmk/battery.h>
#include <zmk/display.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/split/bluetooth/peripheral.h>
#include <zmk/events/split_peripheral_status_changed.h>
#include <zmk/usb.h>
#include <zmk/ble.h>

#include "peripheral_status.h"

LV_IMG_DECLARE(balloon);
LV_IMG_DECLARE(mountain);

static sys_slist_t widgets = SYS_SLIST_STATIC_INIT(&widgets);

/* Original tiny T-rex runner: count drives both the scrolling terrain and
 * alternating feet. Each completed group of ten presses triggers a jump.
 * Only the display thread draws; the split handler updates atomic state. */
static atomic_t nv_received_count;
static uint8_t nv_dino_buf[CANVAS_BUF_SIZE];

void nv_dino_receive_count(uint32_t count) {
    atomic_val_t old = atomic_set(&nv_received_count, (atomic_val_t)count);
    if ((uint32_t)old != count) {
        extern void nv_dino_note_remote_activity(void);
        nv_dino_note_remote_activity();
    }
}

static void nv_box(lv_obj_t *canvas, int x, int y, int w, int h,
                   lv_draw_rect_dsc_t *rect) {
    int x2 = MIN(CANVAS_SIZE, x + w);
    int y2 = MIN(CANVAS_SIZE, y + h);
    x = MAX(x, 0);
    y = MAX(y, 0);
    if (x2 > x && y2 > y) {
        canvas_draw_rect(canvas, x, y, x2 - x, y2 - y, rect);
    }
}

static void nv_dino_draw(lv_obj_t *canvas, uint32_t count, bool jumping) {
    static const char *const sprite[] = {
        "..........####..",
        ".........######.",
        ".........#.#####",
        ".........#######",
        ".........####...",
        "........######..",
        "#......####.....",
        "##....######....",
        "###..#######....",
        ".#########.##...",
        "..########......",
        "...######.......",
        "....#####.......",
        ".....###........",
    };
    lv_draw_rect_dsc_t ink;
    init_rect_dsc(&ink, LVGL_FOREGROUND);
    lv_canvas_fill_bg(canvas, LVGL_BACKGROUND, LV_OPA_COVER);

    int bx = 7, by = 21 - (jumping ? 12 : 0);
    for (int row = 0; row < (int)ARRAY_SIZE(sprite); ++row) {
        const char *p = sprite[row];
        for (int x = 0; p[x];) {
            if (p[x] != '#') {
                ++x;
                continue;
            }
            int start = x;
            while (p[x] == '#') { ++x; }
            nv_box(canvas, bx + 2 * start, by + 2 * row, 2 * (x - start), 2, &ink);
        }
    }
    /* Alternate the two separate feet, without a free-running animation. */
    int foot_y = by + 28;
    nv_box(canvas, bx + 10, foot_y, 3, (count & 1) ? 3 : 7, &ink);
    nv_box(canvas, bx + ((count & 1) ? 7 : 10), foot_y + ((count & 1) ? 2 : 6), 6, 2, &ink);
    nv_box(canvas, bx + 15, foot_y, 3, (count & 1) ? 7 : 3, &ink);
    nv_box(canvas, bx + ((count & 1) ? 15 : 18), foot_y + ((count & 1) ? 6 : 2), 5, 2, &ink);

    /* Cactus reaches the runner on every tenth step. */
    int cactus = count == 0 ? 62 : 62 - (int)((count + 8u) % 10u) * 6;
    nv_box(canvas, cactus, 40, 3, 17, &ink);
    nv_box(canvas, cactus - 4, 44, 2, 7, &ink);
    nv_box(canvas, cactus - 4, 49, 6, 2, &ink);
    nv_box(canvas, cactus + 5, 43, 2, 8, &ink);
    nv_box(canvas, cactus + 2, 49, 5, 2, &ink);
    nv_box(canvas, 0, 57, 68, 1, &ink);
    for (int i = 0; i < 5; ++i) {
        nv_box(canvas, (i * 15 + 71 - (int)((count * 3u) % 68u)) % 68,
               62 + (i % 2) * 3, 4 + (i % 3), 1, &ink);
    }
    rotate_canvas(canvas);
}

static void nv_dino_tick(lv_timer_t *timer) {
    static uint32_t previous;
    static int64_t jump_until;
    static bool was_jumping;
    uint32_t count = (uint32_t)atomic_get(&nv_received_count);
    int64_t now = k_uptime_get();
    if (count != previous && count / 10u != previous / 10u && count > previous) {
        jump_until = now + 250;
    } else if (count < previous) {
        jump_until = 0;
    }
    bool jumping = now < jump_until;
    if (count != previous || jumping != was_jumping) {
        nv_dino_draw(lv_timer_get_user_data(timer), count, jumping);
        previous = count;
        was_jumping = jumping;
    }
}



struct peripheral_status_state {
    bool connected;
};

static void draw_top(lv_obj_t *widget, lv_color_t cbuf[], const struct status_state *state) {
    lv_obj_t *canvas = lv_obj_get_child(widget, 0);

    lv_draw_label_dsc_t label_dsc;
    init_label_dsc(&label_dsc, LVGL_FOREGROUND, &lv_font_montserrat_16, LV_TEXT_ALIGN_RIGHT);
    lv_draw_rect_dsc_t rect_black_dsc;
    init_rect_dsc(&rect_black_dsc, LVGL_BACKGROUND);

    // Fill background
    canvas_draw_rect(canvas, 0, 0, CANVAS_SIZE, CANVAS_SIZE, &rect_black_dsc);

    // Draw battery
    draw_battery(canvas, state);

    // Draw output status
    canvas_draw_text(canvas, 0, 0, CANVAS_SIZE, &label_dsc,
                     state->connected ? LV_SYMBOL_WIFI : LV_SYMBOL_CLOSE);

    // Rotate canvas
    rotate_canvas(canvas);
}

static void set_battery_status(struct zmk_widget_status *widget,
                               struct battery_status_state state) {
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
    widget->state.charging = state.usb_present;
#endif /* IS_ENABLED(CONFIG_USB_DEVICE_STACK) */

    widget->state.battery = state.level;

    draw_top(widget->obj, widget->cbuf, &widget->state);
}

static void battery_status_update_cb(struct battery_status_state state) {
    struct zmk_widget_status *widget;
    SYS_SLIST_FOR_EACH_CONTAINER(&widgets, widget, node) { set_battery_status(widget, state); }
}

static struct battery_status_state battery_status_get_state(const zmk_event_t *eh) {
    return (struct battery_status_state){
        .level = zmk_battery_state_of_charge(),
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
        .usb_present = zmk_usb_is_powered(),
#endif /* IS_ENABLED(CONFIG_USB_DEVICE_STACK) */
    };
}

ZMK_DISPLAY_WIDGET_LISTENER(widget_battery_status, struct battery_status_state,
                            battery_status_update_cb, battery_status_get_state)

ZMK_SUBSCRIPTION(widget_battery_status, zmk_battery_state_changed);
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
ZMK_SUBSCRIPTION(widget_battery_status, zmk_usb_conn_state_changed);
#endif /* IS_ENABLED(CONFIG_USB_DEVICE_STACK) */

static struct peripheral_status_state get_state(const zmk_event_t *_eh) {
    return (struct peripheral_status_state){.connected = zmk_split_bt_peripheral_is_connected()};
}

static void set_connection_status(struct zmk_widget_status *widget,
                                  struct peripheral_status_state state) {
    widget->state.connected = state.connected;

    draw_top(widget->obj, widget->cbuf, &widget->state);
}

static void output_status_update_cb(struct peripheral_status_state state) {
    struct zmk_widget_status *widget;
    SYS_SLIST_FOR_EACH_CONTAINER(&widgets, widget, node) { set_connection_status(widget, state); }
}

ZMK_DISPLAY_WIDGET_LISTENER(widget_peripheral_status, struct peripheral_status_state,
                            output_status_update_cb, get_state)
ZMK_SUBSCRIPTION(widget_peripheral_status, zmk_split_peripheral_status_changed);

int zmk_widget_status_init(struct zmk_widget_status *widget, lv_obj_t *parent) {
    widget->obj = lv_obj_create(parent);
    lv_obj_set_size(widget->obj, 160, 68);
    lv_obj_t *top = lv_canvas_create(widget->obj);
    lv_obj_align(top, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_canvas_set_buffer(top, widget->cbuf, CANVAS_SIZE, CANVAS_SIZE, CANVAS_COLOR_FORMAT);

    lv_obj_t *art = lv_canvas_create(widget->obj);
    lv_canvas_set_buffer(art, nv_dino_buf, CANVAS_SIZE, CANVAS_SIZE, CANVAS_COLOR_FORMAT);
    lv_obj_align(art, LV_ALIGN_TOP_LEFT, 12, 0);
    nv_dino_draw(art, 0, false);
    lv_timer_create(nv_dino_tick, 35, art);

    sys_slist_append(&widgets, &widget->node);
    widget_battery_status_init();
    widget_peripheral_status_init();

    return 0;
}

lv_obj_t *zmk_widget_status_obj(struct zmk_widget_status *widget) { return widget->obj; }
