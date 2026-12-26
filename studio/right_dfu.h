#pragma once
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/usb/class/usb_hid.h>
#include "right_dfu_wire.h"

BUILD_ASSERT(KS_IS_RIGHT_HALF && CONFIG_USB_DEVICE_PID == KS_MODEL_ID);
static uint8_t right_serial[8];
static struct ks_dfu right_hold;
static uint64_t right_pressed;
static bool right_pending, right_confirmed;
static const uint8_t right_descriptor[] = {
    0x06,0x60,0xff,0x09,0x64,0xa1,0x01,0x09,0x65,0x15,0,0x26,0xff,0,0x75,8,
    0x95,32,0x81,2,0x09,0x66,0x95,32,0x91,2,0xc0
};

static void right_dfu_disconnect(void) {
    ks_dfu_cancel(&right_hold);
    right_pending = right_confirmed = false;
}

static bool right_dfu_key(unsigned pos, bool down) {
    if (pos >= KS_KEYS) {
        ks_dfu_cancel(&right_hold);
        return false;
    }
    if (down) right_pressed |= BIT64(pos);
    else right_pressed &= ~BIT64(pos);
    return ks_dfu_key(&right_hold, pos, down, k_uptime_get());
}

static void right_reboot(struct k_work *work) {
    if (right_confirmed && zmk_usb_is_hid_ready()) sys_reboot(0x4e);
}
static K_WORK_DEFINE(right_restart, right_reboot);

static void right_in(const struct device *dev) {
    unsigned int key = irq_lock();
    if (right_pending && right_confirmed) k_work_submit(&right_restart);
    right_pending = false;
    irq_unlock(key);
}

static int right_receive(const struct device *dev, const uint8_t *data, size_t length) {
    // The nRF USB driver can DMA from this buffer after write returns.
    // right_pending protects it until the IN completion callback.
    static uint8_t out[32];
    unsigned int key = irq_lock();
    // Only the audited S140 layout can enter serial-only DFU.
    bool ready = zmk_usb_is_hid_ready() && sys_read32(0x3004) == 0x51b1e5db &&
                 sys_read32(0x3008) == 0x26000 && sys_read16(0x300c) == 0xb6;
    if (length != 32 || right_pending || right_confirmed ||
        !ks_right_reply(&right_hold, data, out, right_serial, ksh_flags(), ready, k_uptime_get(), right_pressed)) {
        ks_dfu_cancel(&right_hold);
        irq_unlock(key);
        return -EINVAL;
    }
    right_pending = true;
    right_confirmed = sys_get_le16(&out[30]) == 2500;
    irq_unlock(key);
    int err = hid_int_ep_write(dev, out, sizeof(out), NULL);
    if (err) {
        key = irq_lock();
        right_dfu_disconnect();
        irq_unlock(key);
    }
    return err;
}

static int right_set(const struct device *dev, struct usb_setup_packet *setup, int32_t *len,
                     uint8_t **data) {
    return setup->wValue == 0x0200 ? right_receive(dev, *data, *len) : -EINVAL;
}
static void right_out(const struct device *dev) {
    uint8_t data[32];
    uint32_t n = 0;
    if (!hid_int_ep_read(dev, data, sizeof(data), &n)) right_receive(dev, data, n);
}
static const struct hid_ops right_ops = {
    .set_report = right_set, .int_out_ready = right_out, .int_in_ready = right_in
};
static int right_init(void) {
    const struct device *dev = device_get_binding("HID_0");
    if (!dev || hwinfo_get_device_id(right_serial, sizeof(right_serial)) != 8) return -ENODEV;
    usb_hid_register_device(dev, right_descriptor, sizeof(right_descriptor), &right_ops);
    return usb_hid_init(dev);
}
SYS_INIT(right_init, APPLICATION, 51);
