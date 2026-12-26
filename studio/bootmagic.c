#include <zephyr/device.h>
#include <zephyr/init.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/usb/usb_device.h>
#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/usb.h>

#include "bootmagic.h"
#include "hardware.h"
#ifdef CONFIG_KEEBART_RIGHT_DFU
#include "right_dfu.h"
#endif

extern int __real_usb_enable(usb_dc_status_callback status_cb);

#if KS_IS_DONGLE
int __wrap_usb_enable(usb_dc_status_callback status_cb) {
    return __real_usb_enable(status_cb);
}
#else
#define KS_BOOTLOADER_MAGIC 0x57

static struct ks_bootmagic bootmagic = {
#if KS_IS_RIGHT_HALF
    .magic = KS_BOOTMAGIC_RIGHT,
#else
    .magic = KS_BOOTMAGIC_LEFT,
#endif
};

static usb_dc_status_callback next_usb_status_cb;
static bool usb_vbus_seen;
static bool usb_host_seen;

static void bootmagic_usb_flags_locked(bool *vbus, bool *host) {
    enum usb_dc_status_code st = zmk_usb_get_status();
    bool zmk_vbus = (st != USB_DC_DISCONNECTED && st != USB_DC_UNKNOWN);
    bool zmk_host = (st == USB_DC_CONFIGURED || st == USB_DC_RESET || zmk_usb_is_hid_ready());
    *vbus = usb_vbus_seen || zmk_vbus;
    *host = (*vbus) && (usb_host_seen || zmk_host);
}

static void bootmagic_usb_status_cb(enum usb_dc_status_code status, const uint8_t *params) {
    if (next_usb_status_cb) {
        next_usb_status_cb(status, params);
    }
    if (status == USB_DC_SOF) {
        return;
    }
    unsigned int key = irq_lock();
    if (status == USB_DC_DISCONNECTED || status == USB_DC_UNKNOWN) {
        usb_vbus_seen = false;
        usb_host_seen = false;
    } else {
        usb_vbus_seen = true;
        if (status == USB_DC_RESET || status == USB_DC_CONFIGURED) {
            usb_host_seen = true;
        }
    }
#ifdef CONFIG_KEEBART_RIGHT_DFU
    if (status == USB_DC_DISCONNECTED || status == USB_DC_RESET || status == USB_DC_SUSPEND) {
        right_dfu_disconnect();
    }
#endif
    bool trig = ks_bootmagic_usb(&bootmagic, usb_vbus_seen, usb_vbus_seen && usb_host_seen);
    irq_unlock(key);
    if (trig) {
        sys_reboot(KS_BOOTLOADER_MAGIC);
    }
}

int __wrap_usb_enable(usb_dc_status_callback status_cb) {
    next_usb_status_cb = status_cb;
    return __real_usb_enable(bootmagic_usb_status_cb);
}

static int bootmagic_init(void) {
    bool vbus = false;
    bool host = false;
    unsigned int key = irq_lock();
    bootmagic_usb_flags_locked(&vbus, &host);
    bool trig = ks_bootmagic_boot_ready(&bootmagic, k_uptime_get_32(), vbus, host);
    irq_unlock(key);
    if (trig) {
        sys_reboot(KS_BOOTLOADER_MAGIC);
    }
    return 0;
}

static int bootmagic_event(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *pos = as_zmk_position_state_changed(eh);
    if (pos) {
        if (pos->source != ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL) {
            return 0;
        }
        unsigned int key = irq_lock();
#ifdef CONFIG_KEEBART_RIGHT_DFU
        // Consume a captured key through release before the split listener can forward it.
        if (right_dfu_key(pos->position, pos->state)) {
            irq_unlock(key);
            return ZMK_EV_EVENT_HANDLED;
        }
#endif
        bool trig = ks_bootmagic_key(&bootmagic, pos->position, pos->state, k_uptime_get_32());
        irq_unlock(key);
        if (trig) {
            sys_reboot(KS_BOOTLOADER_MAGIC);
        }
        return 0;
    }
    if (as_zmk_usb_conn_state_changed(eh)) {
        bool vbus = false;
        bool host = false;
        unsigned int key = irq_lock();
        bootmagic_usb_flags_locked(&vbus, &host);
        bool trig = ks_bootmagic_usb(&bootmagic, vbus, host);
        irq_unlock(key);
        if (trig) {
            sys_reboot(KS_BOOTLOADER_MAGIC);
        }
    }
    return 0;
}

SYS_INIT(bootmagic_init, APPLICATION, 99);
ZMK_LISTENER(keebart_bootmagic, bootmagic_event);
ZMK_SUBSCRIPTION(keebart_bootmagic, zmk_position_state_changed);
ZMK_SUBSCRIPTION(keebart_bootmagic, zmk_usb_conn_state_changed);
#endif
