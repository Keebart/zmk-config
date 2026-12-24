/* One Studio widget owns the Sharp panel. All callbacks, including power transitions,
 * run on zmk_display_work_q(). The LVGL splash and direct output never overlap. */
#pragma once

#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include "mip_boot_bitmaps.h"
#include "mip_canvas.h"
#include "mip_direct.h"

#define KSM_PHYS_W KSM_HEIGHT
#define KSM_PHYS_H KSM_WIDTH
#define KSM_SPLASH_DURATION_MS 2500u

static uint8_t studio_fb[KSM_FB_BYTES];
static bool studio_fb_valid;
static bool studio_prev_dark;
static bool studio_splash_active;
static bool studio_blanked;
static bool studio_retry;
static unsigned studio_bank;
static lv_obj_t *studio_canvas;

/* The canvas is retired before the first direct write. Reuse its storage rather
 * than adding RAM, and keep the last successful image separate from staging. */
static union {
    lv_color_t canvas[KSM_PHYS_W * KSM_PHYS_H];
    struct {
        uint8_t portrait[KSM_FB_BYTES];
        uint8_t lines[2][KSM_LINES][KSM_LINE_BYTES];
    } direct;
} studio_pixels;

extern bool ks_power_display_dark(void);
extern void ks_mip_stop_lvgl(void);
static void studio_render_preset(void);
static void studio_send_frame(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(studio_frame_work, studio_send_frame);

static int studio_write_lines(unsigned first, unsigned count, const uint8_t *data) {
    const struct display_buffer_descriptor desc = {
        .buf_size = count * KSM_LINE_BYTES,
        .width = KSM_PHYS_W,
        .height = count,
        .pitch = KSM_PHYS_W,
    };
    return display_write(DEVICE_DT_GET(DT_CHOSEN(zephyr_display)), 0, first, &desc, data);
}

static bool studio_unchanged(bool dark) {
    return studio_fb_valid && dark == studio_prev_dark &&
           memcmp(studio_pixels.direct.portrait, studio_fb, KSM_FB_BYTES) == 0;
}

static void studio_send_frame(struct k_work *work) {
    (void)work;
    if (studio_blanked || studio_splash_active) {
        return;
    }
    const bool dark = ks_power_display_dark();
    if (studio_unchanged(dark)) {
        return;
    }

    uint8_t (*next)[KSM_LINE_BYTES] = studio_pixels.direct.lines[studio_bank ^ 1u];
    uint8_t (*prev)[KSM_LINE_BYTES] = studio_pixels.direct.lines[studio_bank];
    ksm_to_lines(studio_fb, next, dark, IS_ENABLED(CONFIG_SHARP_MIP_ROTATE_180));

    /* LS0xx accepts consecutive full-width lines. Stop each run at the first
     * clean line, including when both edges of an otherwise static frame move. */
    const bool full = !studio_fb_valid || dark != studio_prev_dark;
    unsigned first = 0;
    for (unsigned line = 0; line <= KSM_LINES; ++line) {
        if (line < KSM_LINES && (full || memcmp(next[line], prev[line], KSM_LINE_BYTES))) {
            continue;
        }
        if (line > first && studio_write_lines(first, line - first, next[first]) != 0) {
            /* Some runs may have reached the panel. Retry the latest complete
             * frame once, even for an event-only preset. Never spin on a fault. */
            studio_fb_valid = false;
            if (!studio_retry) {
                studio_retry = true;
                k_work_schedule_for_queue(zmk_display_work_q(), &studio_frame_work, K_MSEC(100));
            } else {
                studio_retry = false;
            }
            return;
        }
        first = line + 1u;
    }
    studio_bank ^= 1u;
    memcpy(studio_pixels.direct.portrait, studio_fb, KSM_FB_BYTES);
    studio_prev_dark = dark;
    studio_fb_valid = true;
    studio_retry = false;
}

static void studio_mip_flush(void) {
    if (!studio_canvas || studio_blanked) {
        return;
    }
    const bool dark = ks_power_display_dark();
    if (!studio_splash_active) {
        studio_render_preset();
        if (!studio_unchanged(dark)) {
            /* Coalesce bursts without postponing an already pending transfer. */
            k_work_schedule_for_queue(zmk_display_work_q(), &studio_frame_work, K_MSEC(10));
        }
        return;
    }

    if (studio_fb_valid && dark == studio_prev_dark) {
        return;
    }
    memcpy(studio_fb, KSM_BOOT_BITMAP, KSM_FB_BYTES);
    const lv_color_t fg = dark ? lv_color_black() : lv_color_white();
    const lv_color_t bg = dark ? lv_color_white() : lv_color_black();
    for (unsigned py = 0; py < KSM_HEIGHT; ++py) {
        for (unsigned px = 0; px < KSM_WIDTH; ++px) {
#ifdef CONFIG_SHARP_MIP_ROTATE_180
            unsigned x = py, y = KSM_WIDTH - 1u - px;
#else
            unsigned x = KSM_HEIGHT - 1u - py, y = px;
#endif
            studio_pixels.canvas[y * KSM_PHYS_W + x] = ksm_get_px(studio_fb, px, py) ? fg : bg;
        }
    }
    studio_prev_dark = dark;
    studio_fb_valid = true;
    lv_obj_invalidate(studio_canvas);
}

void ks_mip_set_blanked(bool blanked) {
    if (studio_blanked == blanked) {
        return;
    }
    studio_blanked = blanked;
    studio_fb_valid = false;
    studio_retry = false;
    if (blanked) {
        k_work_cancel_delayable(&studio_frame_work);
    } else {
        studio_mip_flush();
    }
}

static void studio_mip_init(lv_obj_t *parent) {
    studio_splash_active = true;
    studio_fb_valid = false;
    studio_blanked = false;
    studio_retry = false;
    studio_canvas = lv_canvas_create(parent);
    lv_obj_align(studio_canvas, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_canvas_set_buffer(studio_canvas, studio_pixels.canvas, KSM_PHYS_W, KSM_PHYS_H,
                         LV_IMG_CF_TRUE_COLOR);
    studio_mip_flush();
}
