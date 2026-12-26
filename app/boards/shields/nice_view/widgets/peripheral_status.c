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
/* Nice!view v2: fill the whole 136-pixel portrait area below the status row. */
#define NV_DINO_W 68
#define NV_DINO_H 136
#define NV_DINO_GROUND 118
#define NV_DINO_BUF(w, h) LV_CANVAS_BUF_SIZE(w, h, LV_COLOR_FORMAT_GET_BPP(CANVAS_COLOR_FORMAT), LV_DRAW_BUF_STRIDE_ALIGN)
static uint8_t nv_dino_logical_buf[NV_DINO_BUF(NV_DINO_W, NV_DINO_H)];
static uint8_t nv_dino_view_buf[NV_DINO_BUF(NV_DINO_H, NV_DINO_W)];
static lv_obj_t *nv_dino_logical;

void nv_dino_receive_count(uint32_t count) {
    atomic_val_t old = atomic_set(&nv_received_count, (atomic_val_t)count);
    if ((uint32_t)old != count) {
        extern void nv_dino_note_remote_activity(void);
        nv_dino_note_remote_activity();
    }
}

static void nv_box(lv_obj_t *canvas, int x, int y, int w, int h,
                   lv_draw_rect_dsc_t *rect) {
    int x2 = MIN(NV_DINO_W, x + w);
    int y2 = MIN(NV_DINO_H, y + h);
    x = MAX(x, 0);
    y = MAX(y, 0);
    if (x2 > x && y2 > y) {
        canvas_draw_rect(canvas, x, y, x2 - x, y2 - y, rect);
    }
}

/* Integer 3.5x scaling preserves the original proportions. */
static int nv_scale(int px) { return px * 7 / 2; }

static void nv_dino_draw(lv_obj_t *view, uint32_t count, bool jumping) {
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
    lv_obj_t *canvas = nv_dino_logical;
    lv_draw_rect_dsc_t ink;
    init_rect_dsc(&ink, LVGL_FOREGROUND);
    lv_canvas_fill_bg(canvas, LVGL_BACKGROUND, LV_OPA_COVER);

    /* Subtle pixel clouds occupy the open sky, with no white frame or bars. */
    int cloud_a = 3 + (int)((68u - (count % 68u)) % 68u);
    nv_box(canvas, cloud_a, 18, 12, 1, &ink);
    nv_box(canvas, cloud_a + 3, 15, 6, 3, &ink);
    nv_box(canvas, cloud_a + 9, 17, 5, 2, &ink);
    int cloud_b = 49 - (int)((count / 2u) % 48u);
    nv_box(canvas, cloud_b, 35, 13, 1, &ink);
    nv_box(canvas, cloud_b + 4, 32, 7, 3, &ink);

    int bx = 2, by = NV_DINO_GROUND - 64 - (jumping ? 23 : 0);
    for (int row = 0; row < (int)ARRAY_SIZE(sprite); ++row) {
        const char *p = sprite[row];
        for (int x = 0; p[x];) {
            if (p[x] != '#') { ++x; continue; }
            int start = x;
            while (p[x] == '#') { ++x; }
            nv_box(canvas, bx + nv_scale(start), by + nv_scale(row),
                   nv_scale(x) - nv_scale(start), nv_scale(row + 1) - nv_scale(row), &ink);
        }
    }

    int foot_y = by + nv_scale(14);
    nv_box(canvas, bx + 18, foot_y, 5, (count & 1u) ? 6 : 13, &ink);
    nv_box(canvas, bx + ((count & 1u) ? 14 : 18), foot_y + ((count & 1u) ? 5 : 12), 10, 2, &ink);
    nv_box(canvas, bx + 27, foot_y, 5, (count & 1u) ? 13 : 6, &ink);
    nv_box(canvas, bx + ((count & 1u) ? 27 : 32), foot_y + ((count & 1u) ? 12 : 5), 9, 2, &ink);

    int cactus = count == 0 ? 62 : 62 - (int)((count + 8u) % 10u) * 6;
    nv_box(canvas, cactus, NV_DINO_GROUND - 24, 4, 24, &ink);
    nv_box(canvas, cactus - 5, NV_DINO_GROUND - 19, 3, 10, &ink);
    nv_box(canvas, cactus - 5, NV_DINO_GROUND - 11, 8, 3, &ink);
    nv_box(canvas, cactus + 7, NV_DINO_GROUND - 21, 3, 12, &ink);
    nv_box(canvas, cactus + 3, NV_DINO_GROUND - 11, 7, 3, &ink);
    nv_box(canvas, 0, NV_DINO_GROUND, NV_DINO_W, 1, &ink);
    for (int i = 0; i < 5; ++i) {
        int x = (i * 15 + 71 - (int)((count * 3u) % 68u)) % 68;
        nv_box(canvas, x, 125 + (i % 2) * 6, 4 + (i % 3), 1, &ink);
    }

    /* The factory's square canvas uses rotation 270. Use the same rotation
     * with independent source and destination strides for this rectangle. */
    uint8_t *src = lv_canvas_get_draw_buf(canvas)->data;
    uint8_t *dst = lv_canvas_get_draw_buf(view)->data;
    uint32_t src_stride = lv_draw_buf_width_to_stride(NV_DINO_W, CANVAS_COLOR_FORMAT);
    uint32_t dst_stride = lv_draw_buf_width_to_stride(NV_DINO_H, CANVAS_COLOR_FORMAT);
    lv_draw_sw_rotate(src, dst, NV_DINO_W, NV_DINO_H, src_stride, dst_stride,
                       LV_DISPLAY_ROTATION_270, CANVAS_COLOR_FORMAT);
    lv_obj_invalidate(view);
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
    lv_obj_set_style_bg_color(widget->obj, LVGL_BACKGROUND, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(widget->obj, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(widget->obj, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(widget->obj, 0, LV_PART_MAIN);
    lv_obj_clear_flag(widget->obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *top = lv_canvas_create(widget->obj);
    lv_obj_align(top, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_canvas_set_buffer(top, widget->cbuf, CANVAS_SIZE, CANVAS_SIZE, CANVAS_COLOR_FORMAT);

    /* Full-bleed Dino canvas, with the status row unobstructed at the top. */
    nv_dino_logical = lv_canvas_create(widget->obj);
    lv_canvas_set_buffer(nv_dino_logical, nv_dino_logical_buf,
                         NV_DINO_W, NV_DINO_H, CANVAS_COLOR_FORMAT);
    lv_obj_add_flag(nv_dino_logical, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *art = lv_canvas_create(widget->obj);
    lv_canvas_set_buffer(art, nv_dino_view_buf, NV_DINO_H, NV_DINO_W, CANVAS_COLOR_FORMAT);
    lv_obj_align(art, LV_ALIGN_TOP_LEFT, 0, 0);
    nv_dino_draw(art, 0, false);
    lv_timer_create(nv_dino_tick, 35, art);

    sys_slist_append(&widgets, &widget->node);
    widget_battery_status_init();
    widget_peripheral_status_init();

    return 0;
}

lv_obj_t *zmk_widget_status_obj(struct zmk_widget_status *widget) { return widget->obj; }
