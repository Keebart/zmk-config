/* Event-driven display state publisher (direct or dongle central -> display peripherals).
 * Captures live output transport, Bluetooth host profiles, active layer, modifiers,
 * locks, and last key strictly on state transitions — zero periodic polling.
 */
#include "display_sync.h"
#include "display_event.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/kernel.h>
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/layer_state_changed.h>
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
#include <zmk/events/usb_conn_state_changed.h>
#endif
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
#include <zmk/events/hid_indicators_changed.h>
#include <zmk/hid_indicators.h>
#endif
#if IS_ENABLED(CONFIG_ZMK_WPM)
#include <zmk/events/wpm_state_changed.h>
#include <zmk/wpm.h>
#endif
#include <zmk/hid.h>
#include <zmk/keymap.h>

extern void ks_display_layer_name(unsigned layer, char *out, size_t size);
extern void ks_display_computer(uint8_t *, uint8_t *, char [33]);
extern bool ks_display_last_key(char *out, size_t size, uint32_t *count, uint8_t *position);
extern bool is_caps_word_on(void);
extern uint8_t get_oneshot_mods(void);
extern void ks_lighting_wake(void);

#define KS_DS_MOD_CTRL (1u << 0)
#define KS_DS_MOD_SHIFT (1u << 1)
#define KS_DS_MOD_ALT (1u << 2)
#define KS_DS_MOD_GUI (1u << 3)

#define KS_DS_LOCK_NUM (1u << 0)
#define KS_DS_LOCK_CAPS (1u << 1)
#define KS_DS_LOCK_SCROLL (1u << 2)
#define KS_DS_LOCK_CAPS_WORD (1u << 3)

K_MUTEX_DEFINE(display_sync_mutex);
static struct ks_display_sync_state sync_state;
static uint8_t sync_packet[KS_DISPLAY_SYNC_SIZE];
static bool sync_initialized;
static atomic_t sync_requested;

static uint8_t pack_mods(zmk_mod_flags_t raw) {
    uint8_t m = 0;
    if (raw & (MOD_LCTL | MOD_RCTL)) {
        m |= KS_DS_MOD_CTRL;
    }
    if (raw & (MOD_LSFT | MOD_RSFT)) {
        m |= KS_DS_MOD_SHIFT;
    }
    if (raw & (MOD_LALT | MOD_RALT)) {
        m |= KS_DS_MOD_ALT;
    }
    if (raw & (MOD_LGUI | MOD_RGUI)) {
        m |= KS_DS_MOD_GUI;
    }
    return m;
}

static uint8_t read_locks(void) {
    uint8_t l = 0;
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
    zmk_hid_indicators_t ind = zmk_hid_indicators_get_current_profile();
    if (ind & BIT(0)) {
        l |= KS_DS_LOCK_NUM;
    }
    if (ind & BIT(1)) {
        l |= KS_DS_LOCK_CAPS;
    }
    if (ind & BIT(2)) {
        l |= KS_DS_LOCK_SCROLL;
    }
#endif
    if (is_caps_word_on()) {
        l |= KS_DS_LOCK_CAPS_WORD;
    }
    return l;
}

static void copy_ascii_bounded(char *dst, size_t dst_size, const char *src) {
    if (!dst || dst_size == 0) {
        return;
    }
    size_t n = 0;
    if (src) {
        while (src[n] && n + 1 < dst_size) {
            unsigned char c = (unsigned char)src[n];
            dst[n] = (c >= 32u && c <= 126u) ? (char)c : ' ';
            n++;
        }
    }
    dst[n] = '\0';
}

static bool refresh_sync_locked(void) {
    struct ks_display_sync_state next = sync_state;

    struct zmk_endpoint_instance ep = zmk_endpoints_selected();
    next.transport = (ep.transport == ZMK_TRANSPORT_USB) ? 0u : 1u;

#if IS_ENABLED(CONFIG_ZMK_BLE)
    int active = zmk_ble_active_profile_index();
    next.active_profile = (active >= 0 && active < 5) ? (uint8_t)active : 0u;
    uint8_t bonded = 0;
    uint8_t connected = 0;
    uint8_t limit = 5u;
    if ((uint8_t)ZMK_BLE_PROFILE_COUNT < limit) {
        limit = (uint8_t)ZMK_BLE_PROFILE_COUNT;
    }
    for (uint8_t i = 0; i < limit; i++) {
        if (!zmk_ble_profile_is_open(i)) {
            bonded |= (uint8_t)(1u << i);
        }
        if (zmk_ble_profile_is_connected(i)) {
            connected |= (uint8_t)(1u << i);
        }
    }
    next.profiles_bonded = bonded;
    next.profiles_connected = connected;
#else
    next.active_profile = 0u;
    next.profiles_bonded = 0u;
    next.profiles_connected = 0u;
#endif

    zmk_keymap_layer_index_t idx = zmk_keymap_highest_layer_active();
    next.layer = (uint8_t)idx;
    char label[129];
    label[0] = '\0';
    ks_display_layer_name((unsigned)idx, label, sizeof(label));
    if (!label[0]) {
        const char *fallback = zmk_keymap_layer_name(zmk_keymap_layer_index_to_id(idx));
        copy_ascii_bounded(next.layer_name, sizeof(next.layer_name), fallback ? fallback : "");
    } else {
        copy_ascii_bounded(next.layer_name, sizeof(next.layer_name), label);
    }

    char key_text[192];
    if (ks_display_last_key(key_text, sizeof(key_text), &next.key_press_count, &next.position)) {
        copy_ascii_bounded(next.last_key, sizeof(next.last_key), key_text);
    }

    ks_display_computer(&next.computer, &next.computer_count, next.computer_name);
    next.mods = pack_mods(zmk_hid_get_explicit_mods() | get_oneshot_mods());
    next.locks = read_locks();
#if IS_ENABLED(CONFIG_ZMK_WPM)
    next.wpm = zmk_wpm_get_state();
#else
    next.wpm = 0u;
#endif

    uint8_t encoded[KS_DISPLAY_SYNC_SIZE];
    ks_display_sync_encode(&next, encoded);
    bool changed = !sync_initialized || memcmp(encoded, sync_packet, KS_DISPLAY_SYNC_SIZE) != 0;
    sync_state = next;
    if (changed) {
        memcpy(sync_packet, encoded, KS_DISPLAY_SYNC_SIZE);
        sync_initialized = true;
    }
    return changed;
}

static void display_sync_work_fn(struct k_work *work) {
    (void)work;
    k_mutex_lock(&display_sync_mutex, K_FOREVER);
    if (!atomic_get(&sync_requested)) {
        k_mutex_unlock(&display_sync_mutex);
        return;
    }
    bool changed = refresh_sync_locked();
    k_mutex_unlock(&display_sync_mutex);
    if (changed) {
        ks_lighting_wake();
    }
}

static K_WORK_DEFINE(display_sync_work, display_sync_work_fn);

static int display_sync_ev_cb(const zmk_event_t *eh) {
    (void)eh;
    k_work_submit(&display_sync_work);
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(keebart_display_sync, display_sync_ev_cb);
ZMK_SUBSCRIPTION(keebart_display_sync, zmk_endpoint_changed);
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
ZMK_SUBSCRIPTION(keebart_display_sync, zmk_usb_conn_state_changed);
#endif
#if IS_ENABLED(CONFIG_ZMK_BLE)
ZMK_SUBSCRIPTION(keebart_display_sync, zmk_ble_active_profile_changed);
#endif
ZMK_SUBSCRIPTION(keebart_display_sync, zmk_layer_state_changed);
ZMK_SUBSCRIPTION(keebart_display_sync, ks_display_key_changed);
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
ZMK_SUBSCRIPTION(keebart_display_sync, zmk_hid_indicators_changed);
#endif
#if IS_ENABLED(CONFIG_ZMK_WPM)
ZMK_SUBSCRIPTION(keebart_display_sync, zmk_wpm_state_changed);
#endif

static void bt_sync_connected(struct bt_conn *conn, uint8_t err) {
    (void)conn;
    (void)err;
    k_work_submit(&display_sync_work);
}

static void bt_sync_disconnected(struct bt_conn *conn, uint8_t reason) {
    (void)conn;
    (void)reason;
    k_work_submit(&display_sync_work);
}

#if defined(CONFIG_BT_SMP)
static void bt_sync_security_changed(struct bt_conn *conn, bt_security_t level,
                                     enum bt_security_err err) {
    (void)conn;
    (void)level;
    (void)err;
    k_work_submit(&display_sync_work);
}
#endif

BT_CONN_CB_DEFINE(keebart_display_sync_bt) = {
    .connected = bt_sync_connected,
    .disconnected = bt_sync_disconnected,
#if defined(CONFIG_BT_SMP)
    .security_changed = bt_sync_security_changed,
#endif
};

bool ks_display_sync_packet(uint8_t out[KS_DISPLAY_SYNC_SIZE]) {
    if (!out) {
        atomic_clear(&sync_requested);
        return false;
    }
    k_mutex_lock(&display_sync_mutex, K_FOREVER);
    if (!atomic_set(&sync_requested, 1) || !sync_initialized) {
        (void)refresh_sync_locked();
    }
    memcpy(out, sync_packet, KS_DISPLAY_SYNC_SIZE);
    k_mutex_unlock(&display_sync_mutex);
    return true;
}
