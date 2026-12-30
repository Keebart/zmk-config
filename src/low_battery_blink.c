/* SPDX-License-Identifier: MIT
 * Blink the RGB LEDs red when this half's battery is low.
 */
#include <zephyr/init.h>
#include <zephyr/kernel.h>

#include <zmk/activity.h>
#include <zmk/battery.h>
#include <zmk/rgb_underglow.h>
#include <zmk/usb.h>

#define POLL_MS 30000
#define BLINK_MS 400
#define BLINK_STEPS 6 /* 3 x (on, off) */

static struct k_work_delayable blink_work;
static struct zmk_led_hsb saved_color;
static int saved_effect;
static bool saved_on;
static int step;
static int64_t last_warning;

static bool should_warn(void) {
    uint8_t level = zmk_battery_state_of_charge();

    /* 0 usually means "not measured yet" */
    if (level == 0 || level > CONFIG_LOW_BATTERY_BLINK_THRESHOLD) {
        return false;
    }
    if (zmk_activity_get_state() != ZMK_ACTIVITY_ACTIVE) {
        return false;
    }
#if IS_ENABLED(CONFIG_ZMK_USB)
    if (zmk_usb_is_powered()) {
        return false; /* already plugged in */
    }
#endif
    return last_warning == 0 ||
           k_uptime_get() - last_warning >= CONFIG_LOW_BATTERY_BLINK_INTERVAL_MIN * 60000LL;
}

static void blink_handler(struct k_work *work) {
    if (step == 0) {
        if (!should_warn() || zmk_rgb_underglow_get_state(&saved_on) != 0) {
            k_work_reschedule(&blink_work, K_MSEC(POLL_MS));
            return;
        }
        saved_color = zmk_rgb_underglow_calc_brt(0); /* current color */
        saved_effect = zmk_rgb_underglow_calc_effect(0);
        zmk_rgb_underglow_select_effect(0); /* solid */
    }

    if (step < BLINK_STEPS) {
        struct zmk_led_hsb red = {.h = 0, .s = 100, .b = (step % 2) ? 0 : 80};

        zmk_rgb_underglow_set_hsb(red);
        if (step == 0) {
            zmk_rgb_underglow_on();
        }
        step++;
        k_work_reschedule(&blink_work, K_MSEC(BLINK_MS));
        return;
    }

    /* restore what the user had */
    zmk_rgb_underglow_set_hsb(saved_color);
    zmk_rgb_underglow_select_effect(saved_effect);
    if (!saved_on) {
        zmk_rgb_underglow_off();
    }
    step = 0;
    last_warning = k_uptime_get();
    k_work_reschedule(&blink_work, K_MSEC(POLL_MS));
}

static int low_battery_blink_init(void) {
    k_work_init_delayable(&blink_work, blink_handler);
    k_work_reschedule(&blink_work, K_MSEC(POLL_MS));
    return 0;
}

SYS_INIT(low_battery_blink_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
