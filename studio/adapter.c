#include "locales/power.h"
#include "usb_session.h"
#include "locales/reset_key.h"
#include "consumer_keys.h"
#define DT_DRV_COMPAT keebart_studio_key
#include "core.h"
#if KS_IS_LEFT_HALF && defined(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/sys_io.h>
#include "usb_dfu.h"
#define KS_USB_DFU 1
static struct ks_dfu dfu;
#endif
#include "oneshot.h"
extern void ks_oneshot_handle(unsigned, uint16_t, bool, int64_t);
extern void ks_oneshot_before(uint16_t, bool);
extern uint8_t get_oneshot_mods(void);
extern void ks_lighting_wake(void);
extern void ks_led_test_set(uint8_t);
extern bool ks_word_active(void);
extern bool key_override_is_enabled(void);
extern uint8_t ks_oneshot_indicator_mods(void);
#include "live_state/live_state.h"
extern void kdg_zmk_handle(const uint8_t[32], uint8_t[32]);
extern bool ks_host_reset(uint32_t);
extern void ks_host_reset_status(const uint8_t[32], uint8_t[32]);
extern void ks_word_action(uint16_t, bool);
extern void ks_word_begin(void);
void ksn_task(void);
bool ksn_reset(void);
void ksn_handle(const uint8_t[32],uint8_t[32],bool);
#include "stock.h"
#include "store.h"
#include "combo.h"
#include "render.h"
#include "runtime.h"
#include <zmk/virtual_key_position.h>
#include <zmk/keymap.h>
#include <zmk/battery.h>
#include <zmk/hid.h>
#include <zmk/events/sensor_event.h>
#include <zmk/events/layer_state_changed.h>
#include <zmk/events/hid_indicators_changed.h>
#include <zmk/events/activity_state_changed.h>
#include <limits.h>
#include <drivers/behavior.h>
#include <dt-bindings/zmk/bt.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/usb/usb_device.h>
#include <zephyr/usb/class/usb_hid.h>
#include <zmk/behavior.h>
#include <zmk/endpoints.h>
#include <zmk/ble.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/usb.h>
extern int keebart_storage_error(void);
static struct ks_state state;
const struct ks_override *ks_override_entries(void){return state.active.overrides;}
const uint8_t *ks_locale_record(void){return state.active.locales;}
extern void ks_override_lifecycle_cancel(void);
static struct ks_store storage;
static struct ks_combo_engine combos;
static struct kd_engine dances;
static void dance_emit(void *, unsigned, uint16_t, enum kd_action);
static void dance_tick(struct k_work *);
K_WORK_DELAYABLE_DEFINE(dance_work,dance_tick);
static struct ks_renderer renderer;
static uint8_t host_locks, base_layer;
static uint16_t locked_layers;
// Queue complete taps, never separate press/release records. A full queue drops
// a whole detent, so encoder bursts cannot strand a pressed key.
#if KS_ENCODERS
struct encoder_tap {
    struct zmk_behavior_binding_event event;
    uint16_t code;
};
K_MSGQ_DEFINE(encoder_taps, sizeof(struct encoder_tap), 64, 4);
#endif
static unsigned pending_encoder_taps;
static bool lighting_enabled = true;
static uint32_t lighting_activity;
static int execute(uint16_t, struct zmk_behavior_binding_event, bool);
static struct km_vm macro_vm;
static void macro_emit(void *, uint16_t, bool);
static void macro_run(struct k_work *);
K_WORK_DELAYABLE_DEFINE(macro_work, macro_run);
static void combo_emit(void *, unsigned, uint16_t, bool, int64_t);
static void combo_timeout(struct k_work *);
static void save_lighting(struct k_work *);
K_WORK_DELAYABLE_DEFINE(lighting_save_work, save_lighting);
K_WORK_DELAYABLE_DEFINE(combo_work, combo_timeout);
// A save may finish between a physical release event and behavior dispatch.
// Resolve releases from the same binding as their press, including transparent
// layers.
static uint16_t pressed_codes[KS_LAYERS][KS_KEYS];
static uint16_t combo_emitted_codes[KS_KEYS];
static uint32_t combo_press_layers[KS_KEYS];
static bool combo_emitted_active[KS_KEYS];
K_MUTEX_DEFINE(state_mutex);
#include "locales/timing_zmk.inc"
static struct kspw_state power_state;
static uint8_t saved_power[KSPW_RECORD_BYTES];
static bool has_saved_power;
static struct ks_reset_key reset_key;
struct studio_request { uint8_t data[32]; bool physical_reset; };
K_MSGQ_DEFINE(requests, sizeof(struct studio_request), 4, 4);
K_SEM_DEFINE(tx_ready, 1, 1);
static const struct device *hid;
static int write_record(const char *name, const void *data, size_t len) {
    return settings_save_one(name, data, len);
}
static int persist(const struct ks_config *config) {
    return ks_store_save(&storage, config, write_record);
}
static void save_lighting(struct k_work *work) {
    k_mutex_lock(&state_mutex, K_FOREVER);
    if (state.staging || state.pressed)
        k_work_reschedule(&lighting_save_work, K_MSEC(1000));
    else if (persist(&state.active))
        k_work_reschedule(&lighting_save_work, K_MSEC(5000));
    k_mutex_unlock(&state_mutex);
}
static int settings_read(const char *name, size_t len, settings_read_cb read, void *arg) {
    if (!strcmp(name, "power")) {
        if (len != sizeof(saved_power) || read(arg, saved_power, len) != len)
            return -EINVAL;
        has_saved_power = true;
        return 0;
    }
    static uint8_t buffer[KS_STORE_CHUNK];
    if (len > sizeof(buffer) || read(arg, buffer, len) != len)
        return -EINVAL;
    return ks_store_receive(&storage, name, buffer, len) ? 0 : -EINVAL;
}
static void locale_load(bool);
static void locale_endpoint(void);
static void locale_cancel(void);
static void pointer_cancel(void);
static void locale_schedule(void);
static int keebart_settings_commit(void) {
    ks_store_load(&storage, &state);
    kspw_init(&power_state, state.active.locales, has_saved_power ? saved_power : NULL, state.active.generation);
    locale_load(false);
    base_layer = state.active.default_layer;
    if (base_layer)
        zmk_keymap_layer_activate(base_layer);
    return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(keebart, "keebart", NULL, settings_read, keebart_settings_commit,
                               NULL);
void ks_power_options(uint8_t out[6]) {
    k_mutex_lock(&state_mutex, K_FOREVER);
    kspw_options(state.active.locales, out);
    k_mutex_unlock(&state_mutex);
}
void ks_power_flush(void) {
    uint8_t record[KSPW_RECORD_BYTES];
    bool write = false;
    k_mutex_lock(&state_mutex, K_FOREVER);
    if (kspw_due(&power_state, k_uptime_get_32(), state.pressed != 0 || state.staging || state.unlocking)) {
        kspw_record(&power_state, state.active.locales, record);
        power_state.dirty = false;
        write = true;
    }
    k_mutex_unlock(&state_mutex);
    if (write && settings_save_one("keebart/power", record, sizeof(record))) {
        k_mutex_lock(&state_mutex, K_FOREVER);
        power_state.dirty = true;
        k_mutex_unlock(&state_mutex);
    }
}
static struct ksls_overlay ks_overlay;
static void ks_live_state_overlay_toggle(bool down) {
    if (!down) {
        return;
    }
    bool usb_ready = zmk_usb_get_conn_state() == ZMK_USB_CONN_HID && !state.unlocking;
    ksls_overlay_press(&ks_overlay, k_uptime_get_32(), usb_ready);
}
static void display_physical_press(unsigned pos);
static int observe(const zmk_event_t *event) {
    const struct zmk_position_state_changed *pos = as_zmk_position_state_changed(event);
    k_mutex_lock(&state_mutex, K_FOREVER);
    if (pos) {
        lighting_activity = k_uptime_get_32();
        if (pos->state) display_physical_press(pos->position);
        ks_position(&state, pos->position, pos->state, pos->timestamp);
        timing_event(pos->position,pos->state?KST_DOWN:KST_UP,0,pos->timestamp);
        if (!pos->state && ks_reset_key_take(&reset_key, k_uptime_get_32(), state.pressed == 0, state.unlocking || state.staging)) {
            struct studio_request request={.physical_reset=true};
            k_msgq_put(&requests, &request, K_NO_WAIT);
        }
        locale_schedule();
        if (pos->state)
            ks_render_press(&renderer, pos->position, pos->timestamp);

#if KS_ENCODERS
    } else if (as_zmk_sensor_event(event)) {
        lighting_activity = k_uptime_get_32();
        const struct zmk_sensor_event *e = as_zmk_sensor_event(event);
        if (e->sensor_index < KS_ENCODERS && e->channel_data_size == 1) {
            const struct zmk_sensor_config *cfg = zmk_sensors_get_config_at_index(e->sensor_index);
            ks_rotate(&state, e->sensor_index, e->channel_data[0].value.val1,
                      e->channel_data[0].value.val2, cfg->triggers_per_rotation);
        }

#endif
    } else if (as_zmk_layer_state_changed(event)) {
        const struct zmk_layer_state_changed *e = as_zmk_layer_state_changed(event);
        if (!e->state && ((locked_layers & BIT(e->layer)) || e->layer == base_layer))
            zmk_keymap_layer_activate(e->layer);
    } else if (as_zmk_hid_indicators_changed(event)) {
        host_locks = as_zmk_hid_indicators_changed(event)->indicators;
    } else if (as_zmk_endpoint_changed(event) || as_zmk_ble_active_profile_changed(event) || (as_zmk_activity_state_changed(event) && as_zmk_activity_state_changed(event)->state == ZMK_ACTIVITY_SLEEP)) {
        locale_endpoint();
        ks_override_lifecycle_cancel();pointer_cancel();
        kd_cancel(&dances,dance_emit,NULL);
        km_cancel(&macro_vm, macro_emit, NULL);
    } else if (as_zmk_usb_conn_state_changed(event)) {
        locale_endpoint();
        ks_override_lifecycle_cancel();pointer_cancel();
        kd_cancel(&dances,dance_emit,NULL);
        km_cancel(&macro_vm, macro_emit, NULL);
        ks_lock(&state);
#ifdef KS_USB_DFU
        ks_dfu_cancel(&dfu);
#endif
        timing_expire(NULL);
        ks_reset_key_cancel(&reset_key);
        k_msgq_purge(&requests);
        if (as_zmk_usb_conn_state_changed(event)->conn_state != ZMK_USB_CONN_HID) {
            ksls_overlay_disarm(&ks_overlay);
            k_sem_give(&tx_ready);
        }
    }
    k_mutex_unlock(&state_mutex);
    ks_lighting_wake();
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(keebart_observe, observe);
ZMK_SUBSCRIPTION(keebart_observe, zmk_position_state_changed);
ZMK_SUBSCRIPTION(keebart_observe, zmk_usb_conn_state_changed);
ZMK_SUBSCRIPTION(keebart_observe, zmk_endpoint_changed);
ZMK_SUBSCRIPTION(keebart_observe, zmk_ble_active_profile_changed);
ZMK_SUBSCRIPTION(keebart_observe, zmk_activity_state_changed);
#if KS_ENCODERS
ZMK_SUBSCRIPTION(keebart_observe, zmk_sensor_event);
#endif
ZMK_SUBSCRIPTION(keebart_observe, zmk_layer_state_changed);
ZMK_SUBSCRIPTION(keebart_observe, zmk_hid_indicators_changed);
static uint32_t key(uint16_t code) { return ks_key_usage(code); }
static uint8_t mods(uint16_t code) {
    uint8_t m = (code >> 8) & 15;
    return code & 0x1000 ? m << 4 : m;
}
static uint32_t mod_key(uint8_t m) {
    if (!m)
        return 0;
    unsigned i = 0;
    while (!(m & (1 << i)))
        i++;
    return key(0xe0 + i) | ((uint32_t)(m & ~(1 << i)) << 24);
}
#define NAME(label) DEVICE_DT_NAME(DT_NODELABEL(label))
static struct zmk_behavior_binding translate(uint16_t c) {
    struct zmk_behavior_binding b = {.behavior_dev = NAME(kp), .param1 = key(c)};
    if (c == 0)
        b.behavior_dev = NAME(none);
    else if (c == 1)
        b.behavior_dev = NAME(trans);
    else if (c < 0x100) {
    } else if (c < 0x2000)
        b.param1 = (c & 255) ? (key(c & 255) | ((uint32_t)mods(c) << 24)) : mod_key(mods(c));
    else if (c < 0x4000) {
        b.behavior_dev = NAME(mt);
        b.param1 = mod_key(mods(c));
        b.param2 = key(c & 255);
    } else if (c < 0x5000) {
        b.behavior_dev = NAME(lt);
        b.param1 = (c >> 8) & 15;
        b.param2 = key(c & 255);
    } else if ((c & 0xfff0) == 0x5200) {
        b.behavior_dev = NAME(to);
        b.param1 = c & 15;
    } else if ((c & 0xfff0) == 0x5220) {
        b.behavior_dev = NAME(mo);
        b.param1 = c & 15;
    } else if ((c & 0xfff0) == 0x5260) {
        b.behavior_dev = NAME(tog);
        b.param1 = c & 15;
    } else if ((c & 0xfff0) == 0x5280) {
        b.behavior_dev = NAME(sl);
        b.param1 = c & 15;
    } else if (c == 0x7c00 || c == 0x7c01) {
        b.behavior_dev = c == 0x7c00 ? NAME(bootloader) : NAME(sys_reset);
        b.param1 = 0;
    } else if (c >= 0x7e00 && c <= 0x7e04) {
        b.behavior_dev = NAME(bt);
        b.param1 = BT_SEL_CMD;
        b.param2 = c - 0x7e00;
    } else if (c >= 0x7e10 && c <= 0x7e13) {
        b.behavior_dev = NAME(bt);
        b.param1 = c - 0x7e10;
    } else if (c >= 0x7e20 && c <= 0x7e22) {
        b.behavior_dev = NAME(rgb_ug);
        b.param1 = c == 0x7e20 ? 0 : c == 0x7e21 ? 3 : 4;
    }
    return b;
}
#include "locales/rgb_action.h"
#include "pointer_port.inc"
#include "locale_port.inc"
#include "repeat_port.inc"
static uint32_t combo_layer_mask(void) {
    uint32_t mask = 0;
    for (unsigned i = 0; i < KS_LAYERS; i++)
        if (zmk_keymap_layer_active(i))
            mask |= BIT(i);
    return mask;
}
static int invoke(struct zmk_behavior_binding *binding, struct zmk_behavior_binding_event event,
                  bool pressed) {
    unsigned l = binding->param1, pos = binding->param2;
    if (l >= KS_LAYERS || pos >= KS_KEYS)
        return -EINVAL;
    k_mutex_lock(&state_mutex, K_FOREVER);
#ifdef KS_USB_DFU
    if (event.source == ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL &&
        ks_dfu_key(&dfu, pos, pressed, k_uptime_get())) {
        k_mutex_unlock(&state_mutex);
        return ZMK_BEHAVIOR_OPAQUE;
    }
#endif
    if (pressed) {
        kd_input(&dances,pos,0,true,event.timestamp,state.active.dances,KD_COUNT,dance_emit,NULL);
        unsigned mapped=locale_runtime.extended.swap?kse_swap_position(state.active.locales,pos):pos;
        uint16_t code = ksl_binding(state.active.locales,locale_runtime.active,ks_binding(&state,l,mapped));
        if(code!=1&&locale_runtime.extended.swap_once){locale_runtime.extended.swap=false;locale_runtime.extended.swap_once=false;}
        if(code!=1)display_key_pressed(code);
        pressed_codes[l][pos] = code;
    }
    uint16_t code = pressed_codes[l][pos];
    if (code != 1) ks_reset_key_event(&reset_key, pos, code, pressed, k_uptime_get_32(), state.unlocking || state.staging);
    if (code == 1) {
        k_mutex_unlock(&state_mutex);
        return ZMK_BEHAVIOR_TRANSPARENT;
    }
    if (pressed && !combos.keys[pos].state) {
        combo_press_layers[pos] = combo_layer_mask();
        combo_emitted_active[pos] = false;
    }
    ks_combo_input(&combos, &state.active, pos, code, pressed, event.timestamp, combo_emit, NULL);
    int64_t due = ks_combo_deadline(&combos, &state.active);
    if (due != INT64_MAX)
        k_work_reschedule(&combo_work, K_MSEC(MAX(1, due - k_uptime_get())));
    k_mutex_unlock(&state_mutex);
    return ZMK_BEHAVIOR_OPAQUE;
}
static void combo_emit(void *arg, unsigned pos, uint16_t code, bool down, int64_t at) {
    uint8_t layer = zmk_keymap_highest_layer_active();
    if (pos < KS_KEYS) {
        if (down) {
            if (combo_layer_mask() != combo_press_layers[pos]) {
                code = locale_lookup(NULL, pos, code);
                layer = locale_layer;
                if (code > 1)
                    display_key_pressed(code);
            }
            combo_emitted_codes[pos] = code;
            combo_emitted_active[pos] = true;
        } else if (combo_emitted_active[pos]) {
            code = combo_emitted_codes[pos];
            combo_emitted_active[pos] = false;
        }
    }
    struct zmk_behavior_binding_event e = {.position = pos,
                                           .timestamp = at,
                                           .layer = layer,
                                           .source = ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL};
    execute(code, e, down);
}
static void combo_timeout(struct k_work *work) {
    k_mutex_lock(&state_mutex, K_FOREVER);
    ks_combo_tick(&combos, &state.active, k_uptime_get(), combo_emit, NULL);
    k_mutex_unlock(&state_mutex);
}
static int pressed(struct zmk_behavior_binding *b, struct zmk_behavior_binding_event e) {
    return invoke(b, e, true);
}
static int released(struct zmk_behavior_binding *b, struct zmk_behavior_binding_event e) {
    return invoke(b, e, false);
}
#if KS_ENCODERS
static int sensor_accept(struct zmk_behavior_binding *b, struct zmk_behavior_binding_event e,
                         const struct zmk_sensor_config *cfg, size_t n,
                         const struct zmk_sensor_channel_data *data) {
    return b->param1 < KS_LAYERS && b->param2 < KS_ENCODERS && n == 1 ? 0 : -EINVAL;
}
static int sensor_process(struct zmk_behavior_binding *b, struct zmk_behavior_binding_event e,
                          enum behavior_sensor_binding_process_mode mode) {
    if (mode != BEHAVIOR_SENSOR_BINDING_PROCESS_MODE_TRIGGER)
        return ZMK_BEHAVIOR_TRANSPARENT;
    k_mutex_lock(&state_mutex, K_FOREVER);
    int steps = state.rotation_steps[b->param2];
    unsigned layer = b->param1;
    uint16_t code =
        state.active.keys[KS_ENCODER_AT + layer * KS_ENCODERS * 2 + b->param2 * 2 + (steps < 0)];
    if (!steps || code == 1) {
        k_mutex_unlock(&state_mutex);
        return ZMK_BEHAVIOR_TRANSPARENT;
    }
    e.source = ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL;
    e.position=KS_KEYS+b->param2;
    e.layer=layer;
    struct encoder_tap tap = {.event = e, .code = code};
    for (int i = 0; i < (steps < 0 ? -steps : steps); i++) {
        if (k_msgq_put(&encoder_taps, &tap, K_NO_WAIT))
            break;
        pending_encoder_taps++;
    }
    k_mutex_unlock(&state_mutex);
    return ZMK_BEHAVIOR_OPAQUE;
}
static void encoder_run(void *a, void *b, void *c) {
    struct encoder_tap tap;
    for (;;) {
        if (k_msgq_get(&encoder_taps, &tap, K_FOREVER) != 0)
            continue;
        k_mutex_lock(&state_mutex, K_FOREVER);
        tap.event.timestamp = k_uptime_get();
        execute(tap.code, tap.event, true);
        uint16_t delay=ks_locale_tap_delay(tap.code);
        k_mutex_unlock(&state_mutex);
        if(delay)k_msleep(delay);
        k_mutex_lock(&state_mutex, K_FOREVER);
        tap.event.timestamp = k_uptime_get();
        execute(tap.code, tap.event, false);
        pending_encoder_taps--;
        k_mutex_unlock(&state_mutex);
    }
}
K_THREAD_DEFINE(keebart_encoder_thread, 4096, encoder_run, NULL, NULL, NULL, 8, 0, 0);

#endif
static const struct behavior_driver_api behavior_api = {
    .binding_pressed = pressed,
    .binding_released = released,
#if KS_ENCODERS
    .sensor_binding_accept_data = sensor_accept,
    .sensor_binding_process = sensor_process,
#endif
};
BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
                        &behavior_api);

static uint8_t tap_count[KS_LAYERS];
static int64_t tap_press[KS_LAYERS], tap_release[KS_LAYERS];
static bool tap_latched[KS_LAYERS], lower_down, raise_down;
int ks_lighting_action(unsigned action, int value) {
    k_mutex_lock(&state_mutex, K_FOREVER);
    uint8_t *l = state.active.lighting;
    switch (action) {
    case 0:
        lighting_enabled = !lighting_enabled;
        break;
    case 1:
        lighting_enabled = value;
        break;
    case 2:
        state.active.mode = 0;
        l[0] = 4 + (l[0] + 41 + value - 4) % 41;
        break;
    case 3:
        l[3] += value;
        break;
    case 4:
        l[4] = CLAMP((int)l[4] + value, 0, 255);
        break;
    case 5:
        l[5] = CLAMP((int)l[5] + value, 0, 30);
        break;
    case 6:
        l[2] = CLAMP((int)l[2] + value, 0, 255);
        break;
    default:
        k_mutex_unlock(&state_mutex);ks_lighting_wake();
        return -EINVAL;
    }
    state.active.generation++;
    state.active.crc = ks_crc(&state.active, offsetof(struct ks_config, crc));
    state.staging = false;
    k_work_reschedule(&lighting_save_work, K_MSEC(1000));
    k_mutex_unlock(&state_mutex);ks_lighting_wake();
    return 0;
}
bool ks_lighting_on(void) { return lighting_enabled; }
static unsigned macro_emitting;
bool ks_macro_emitting(void) { return macro_emitting != 0; }
static void macro_emit(void *ctx, uint16_t code, bool down) {
    struct zmk_behavior_binding_event e = {.position = KS_KEYS + KS_ENCODERS + KS_COMBOS + 512 + code, .timestamp = k_uptime_get(), .layer = 0};
    macro_emitting++;
    execute(code, e, down);
    macro_emitting--;
}
static void macro_run(struct k_work *work) {
    k_mutex_lock(&state_mutex, K_FOREVER);
    bool was_active = macro_vm.active;
    macro_vm.step_ms = kse_macro_delay(state.active.locales);
    km_tick_text(&macro_vm, k_uptime_get(), macro_emit, locale_text, NULL);
    bool active = macro_vm.active;
    if (active) {
        int64_t wait = macro_vm.due - k_uptime_get();
        k_work_reschedule(&macro_work, K_MSEC(wait > 1 ? (wait < 5 ? wait : 5) : 1));
    }
    k_mutex_unlock(&state_mutex);
    if (was_active != active) ks_lighting_wake();
}
static void dance_emit(void *ctx, unsigned position, uint16_t code, enum kd_action action) {
    struct zmk_behavior_binding_event e={.position=KS_KEYS+KS_ENCODERS+KS_COMBOS+256+position,.timestamp=k_uptime_get(),.layer=0,.source=ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL};
    execute(code,e,action!=KD_UP);
    if(action==KD_TAP){uint16_t delay=ksl_tap_delay(state.active.locales,code);if(delay)k_msleep(delay);e.timestamp=k_uptime_get();execute(code,e,false);}
}
static void dance_tick(struct k_work *work) {
    k_mutex_lock(&state_mutex,K_FOREVER);
    kd_tick(&dances,k_uptime_get(),dance_emit,NULL);
    int64_t due=kd_deadline(&dances);
    if(due!=INT64_MAX)k_work_reschedule(&dance_work,K_MSEC(MAX(1,due-k_uptime_get())));
    k_mutex_unlock(&state_mutex);
}
static atomic_t pending_output;
static void output_work_run(struct k_work *work) {
    (void)work;
    atomic_val_t action = atomic_set(&pending_output, 0);
    if (action == 1) zmk_endpoints_select_transport(ZMK_TRANSPORT_USB);
    else if (action == 2) zmk_endpoints_select_transport(ZMK_TRANSPORT_BLE);
    else if (action == 3) zmk_endpoints_toggle_transport();
}
static K_WORK_DEFINE(output_work, output_work_run);
static int execute(uint16_t c, struct zmk_behavior_binding_event e, bool down) {
    c=ksl_binding(state.active.locales,locale_runtime.active,c);
    if(c==KS_RESET_KEY)return 0;
    if(locale_event(c,e,down))return 0;
    if (c == KS_SHOW_BATTERY) {
        if (down) ks_show_battery();
        return 0;
    }
    if(!locale_replaying)ks_oneshot_before(c,down);
    if(ks_oneshot_is_code(c)){ks_oneshot_handle(e.position,c,down,e.timestamp);return 0;}
    if(down&&!locale_replaying)ks_word_begin();
    if(c==0x7c73){if(ks_macro_emitting()||ks_locale_override_process(c,e.layer<16?e.layer:0,down))ks_word_action(c,down);return 0;}
    if(c==0x7780||c==0x7781||c==0x7784||c==0x7786){if(down){atomic_set(&pending_output,c==0x7786?2:c==0x7781?3:1);k_work_submit(&output_work);}return 0;}
    if(repeat_event(c,e,down))return 0;
    if(e.position<KS_KEYS+KS_ENCODERS+KS_COMBOS+256) {
        bool handled=kd_input(&dances,e.position,c,down,e.timestamp,state.active.dances,KD_COUNT,dance_emit,NULL);
        int64_t due=kd_deadline(&dances);
        if(due!=INT64_MAX)k_work_reschedule(&dance_work,K_MSEC(MAX(1,due-k_uptime_get())));
        if(handled)return 0;
    }

    if (c >= 0x7700 && c < 0x7700 + KM_COUNT) {
        if (down && km_start(&macro_vm, state.active.macros, KM_BYTES, c - 0x7700, k_uptime_get(), macro_emit, NULL)) {
            macro_vm.step_ms = kse_macro_delay(state.active.locales);
            ks_lighting_wake();
            k_work_reschedule(&macro_work, K_NO_WAIT);
        }
        return 0;
    }
    if (c == 41 && down && (macro_vm.active || macro_vm.held_count) && e.position < KS_KEYS + KS_ENCODERS + KS_COMBOS) { km_cancel(&macro_vm, macro_emit, NULL); ks_lighting_wake(); return 0; }

    unsigned layer = c & 15;
    if (c >= 0x5000 && c <= 0x51ff) {
        layer = (c >> 5) & 15;
        uint8_t m = c & 15;
        if (c & 16)
            m <<= 4;
        struct zmk_behavior_binding mod = {.behavior_dev = NAME(kp), .param1 = mod_key(m)};
        if (down)
            zmk_keymap_layer_activate(layer);
        else if (!(locked_layers & BIT(layer)))
            zmk_keymap_layer_deactivate(layer);
        locale_direct_kp++; int ret = zmk_behavior_invoke_binding(&mod, e, down); locale_direct_kp--; return ret;
    }
    if ((c & 0xfff0) == 0x5240 || (c & 0xfff0) == 0x52e0) {
        if (!down)
            return 0;
        k_mutex_lock(&state_mutex, K_FOREVER);
        if ((c & 0xfff0) == 0x52e0) {
            state.staged = state.active;
            state.staged.default_layer = layer;
            state.staged.generation++;
            state.staged.crc = ks_crc(&state.staged, offsetof(struct ks_config, crc));
            int err = persist(&state.staged);
            if (err) {
                k_mutex_unlock(&state_mutex);
                return err;
            }
            state.active = state.staged;
            state.staging = false;
        }
        uint8_t previous = base_layer;
        base_layer = layer;
        zmk_keymap_layer_deactivate(previous);
        zmk_keymap_layer_activate(layer);
        k_mutex_unlock(&state_mutex);
        return 0;
    }
    if ((c & 0xfff0) == 0x52c0) {
        if (down) {
            tap_press[layer] = e.timestamp;
            zmk_keymap_layer_activate(layer);
        } else {
            if (e.timestamp - tap_press[layer] < ksl_hold_term(state.active.locales)) {
                tap_count[layer] =
                    e.timestamp - tap_release[layer] < ksl_hold_term(state.active.locales) ? tap_count[layer] + 1 : 1;
                if (tap_count[layer] >= ksl_tapping_toggle(state.active.locales)) {
                    tap_latched[layer] = !tap_latched[layer];
                    tap_count[layer] = 0;
                }
                tap_release[layer] = e.timestamp;
            } else
                tap_count[layer] = 0;
            if (!tap_latched[layer] && !(locked_layers & BIT(layer)))
                zmk_keymap_layer_deactivate(layer);
        }
        return 0;
    }
    if (c == 0x7c7b) {
        if (down) {
            unsigned l = zmk_keymap_highest_layer_active();
            if (l != base_layer) {
                locked_layers ^= BIT(l);
                if (!(locked_layers & BIT(l)))
                    zmk_keymap_layer_deactivate(l);
            }
        }
        return 0;
    }
    if (c == 0x7c77 || c == 0x7c78) {
        if (c == 0x7c77)
            lower_down = down;
        else
            raise_down = down;
        unsigned l = c == 0x7c77 ? 1 : 2;
        if (down)
            zmk_keymap_layer_activate(l);
        else
            zmk_keymap_layer_deactivate(l);
        if (lower_down && raise_down)
            zmk_keymap_layer_activate(3);
        else
            zmk_keymap_layer_deactivate(3);
        return 0;
    }
    if (kspw_key(c)) {
        if (!state.unlocking && !state.staging) {
            if (down && !lighting_enabled && (c == 0x7820 || c == 0x7e20 || c == 0x7842 || c == 0x7840)) {
                lighting_enabled = true;
                c = 0x7840;
            }
            uint32_t crc = ksl_crc(state.active.locales, KSL_CRC_AT);
            kspw_action(&power_state, state.active.locales, c, down, k_uptime_get_32());
            if (crc != ksl_crc(state.active.locales, KSL_CRC_AT)) {
                state.active.generation++;
                state.active.crc = ks_crc(&state.active, offsetof(struct ks_config, crc));
                ks_lighting_wake();
            }
        }
        return 0;
    }
    if ((c >= 0x7820 && c <= 0x782a) || (c >= 0x7e20 && c <= 0x7e22)) {
        if (!down)
            return 0;
        if (c == 0x7820 || c == 0x7e20)
            return ks_lighting_action(0, 0);
        if (c == 0x7e21 || c == 0x7e22)
            return ks_lighting_action(3, c == 0x7e21 ? 8 : -8);
        unsigned action = (c - 0x7821) / 2 + 2;
        int step = action == 5 ? 2 : action == 2 ? 1 : 8;
        return ks_lighting_action(action, (c & 1) ? step : -step);
    }
    if(c>=0x7c5d && c<=0x7c5f){ks_override_report(c,down);return 0;}
    if(c>=0x7f40&&c<=0x7f5f){
        uint16_t color[3];if(!down||state.staging||!ksl_rgb(state.active.locales,c,color))return 0;
        uint8_t rgb[3];ksl_rgb_color(color,rgb);
        for(unsigned i=0;i<KS_KEY_COUNT*3;i+=3)memcpy(state.active.palette+i,rgb,3);
        state.active.mode=1;state.active.lighting[3]=color[0]*255/360;state.active.lighting[4]=color[1]*255/100;state.active.lighting[5]=color[2]*30/100;
        lighting_enabled=true;state.active.generation++;state.active.crc=ks_crc(&state.active,offsetof(struct ks_config,crc));
        k_work_reschedule(&lighting_save_work,K_MSEC(1000));return 0;
    }
    if(c==KSE_OVERLAY_TOGGLE){ks_live_state_overlay_toggle(down);return 0;}
    if(pointer_key(c,down))return 0;
    if(c==0x7840||c==0x7841)return down?ks_lighting_action(1,c==0x7840):0;
    struct zmk_behavior_binding b = translate(c);
    bool direct = b.behavior_dev && !strcmp(b.behavior_dev, NAME(kp));
    if (direct) locale_direct_kp++;
    int ret = zmk_behavior_invoke_binding(&b, e, down);
    if (direct) locale_direct_kp--;
    return ret;
}
// Query the routed HID endpoint, independent of the preferred transport, charging
// state and display hardware. A KVM can temporarily take USB out of service.
static uint32_t output_indicator(void) {
    enum zmk_transport transport = zmk_endpoints_selected().transport;
    if (transport == ZMK_TRANSPORT_USB) return kse_output_indicator(true, zmk_usb_is_hid_ready());
    if (transport == ZMK_TRANSPORT_BLE) return kse_output_indicator(false, zmk_ble_active_profile_is_connected());
    return 0;
}
static bool layer_has_output_indicator(unsigned layer) {
    if (layer >= KS_LAYERS) return false;
    const uint8_t *rules = state.active.palette + KS_KEY_COUNT * 3 + layer * KS_KEYS * 4;
    for (unsigned i = 0; i < KS_KEYS; i++) {
        uint8_t rule = rules[i * 4];
        if (rule == KSE_RULE_USB_OUTPUT || rule == KSE_RULE_BLUETOOTH_OUTPUT) return true;
    }
    return false;
}
bool ks_frame(uint8_t out[KS_KEYS][3]) {
    k_mutex_lock(&state_mutex, K_FOREVER);
    enum zmk_activity_state activity = zmk_activity_get_state();
    bool awake = lighting_enabled && activity != ZMK_ACTIVITY_SLEEP &&
        ksl_lighting_awake(state.active.locales, k_uptime_get_32() - lighting_activity,
                           activity == ZMK_ACTIVITY_ACTIVE);
    int64_t now = k_uptime_get();
    uint32_t extra = ksl_extra_indicators(&locale_runtime, now) |
                     (macro_vm.active ? KSE_INDICATOR_MACRO_PLAYING : 0u) |
                     kse_status_indicators(ks_word_active(), ks_oneshot_indicator_mods());
    unsigned layer = zmk_keymap_highest_layer_active();
    uint32_t locks = (uint32_t)host_locks | extra;
    if (awake && layer_has_output_indicator(layer)) locks |= output_indicator();
    uint8_t factor=(unsigned)kse_brightness(state.active.locales,k_uptime_get_32()-lighting_activity,locale_runtime.extended.dim_soon)*kspw_factor(state.active.locales)/255;
    ks_render_scaled(&renderer, &state.active, layer, locks, awake, now, factor, out);
    bool animation=!state.active.mode || (((unsigned)state.active.animation_layers[0] | (unsigned)state.active.animation_layers[1]<<8)&(1u<<layer));
    bool streaming = awake && state.active.lighting[5] && factor && (animation || kse_options(state.active.locales)[20] || kse_options(state.active.locales)[21] || (extra & (KSE_INDICATOR_MACRO_RECORDING | KSE_INDICATOR_MACRO_PLAYING | KSE_INDICATOR_LEADER_ACTIVE | KSE_INDICATOR_LEADER_SUCCESS | KSE_INDICATOR_LEADER_FAIL)) != 0 || ksl_dynamic_macro_recording(&locale_runtime) || ksl_dynamic_macro_playing(&locale_runtime) || ksl_leader_feedback(&locale_runtime, now, NULL) != 0 || macro_vm.active);
    k_mutex_unlock(&state_mutex);
    return streaming;
}
static const uint8_t descriptor[] = {0x06, 0x60, 0xff, 0x09, 0x61, 0xa1, 0x01, 0x09, 0x62,
                                     0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x20,
                                     0x81, 0x02, 0x09, 0x63, 0x95, 0x20, 0x91, 0x02, 0xc0};
static int set_report(const struct device *dev, struct usb_setup_packet *setup, int32_t *len,
                      uint8_t **data) {
    if (setup->wValue != 0x0200 || *len != 32)
        return -EINVAL;
    struct studio_request request={0};
    memcpy(request.data, *data, 32);
    return k_msgq_put(&requests, &request, K_NO_WAIT);
}
static void out_ready(const struct device *dev) {
    uint8_t data[64];
    uint32_t n = 0;
    if (hid_int_ep_read(dev, data, sizeof(data), &n) == 0 && n == 32) {
        struct studio_request request={0};
        memcpy(request.data, data, 32);
        k_msgq_put(&requests, &request, K_NO_WAIT);
    }
}
static void in_ready(const struct device *dev) { k_sem_give(&tx_ready); }
static const struct hid_ops ops = {
    .set_report = set_report, .int_out_ready = out_ready, .int_in_ready = in_ready};
static int init(void) {
    ks_init(&state, ks_stock);
    ks_store_init(&storage);
    hid = device_get_binding("HID_1");
    if (!hid)
        return -ENODEV;
    usb_hid_register_device(hid, descriptor, sizeof(descriptor), &ops);
    return usb_hid_init(hid);
}
SYS_INIT(init, APPLICATION, 51);
static void live_state_request(const uint8_t *in, uint8_t *out) {
    memset(out, 0, 32);
    memcpy(out, in, 5);
    if (in[0] != 'K' || in[1] != 'S' || in[2] != 3 || in[3] != 24) {
        out[5] = 2;
        return;
    }
    uint8_t op = in[5];
    if (op > KSLS_OP_DISARM) {
        out[5] = 2;
        return;
    }
    for (unsigned i = 6; i < 32; i++) {
        if (in[i]) {
            out[5] = 2;
            return;
        }
    }
    bool usb_ready = zmk_usb_get_conn_state() == ZMK_USB_CONN_HID && !state.unlocking;
    bool overlay_matrix = ksls_overlay_request(&ks_overlay, op, k_uptime_get_32(), usb_ready);
    struct ksls_snapshot snap;
    memset(&snap, 0, sizeof(snap));
    uint16_t mask = 0;
    for (unsigned i = 0; i < KS_LAYERS; i++) {
        if (zmk_keymap_layer_active(i)) {
            mask |= (uint16_t)(1u << i);
        }
    }
    snap.active_layer = (uint8_t)zmk_keymap_highest_layer_active();
    snap.default_layer = base_layer;
    snap.layer_mask = mask;
    snap.modifiers = (uint8_t)(zmk_hid_get_explicit_mods() | get_oneshot_mods());
    if (host_locks & 0x02u) snap.flags |= KSLS_FLAG_CAPS_LOCK;
    if (host_locks & 0x01u) snap.flags |= KSLS_FLAG_NUM_LOCK;
    if (host_locks & 0x04u) snap.flags |= KSLS_FLAG_SCROLL_LOCK;
    if (ks_word_active()) snap.flags |= KSLS_FLAG_CAPS_WORD;
    if (ks_overlay.armed) snap.flags |= KSLS_FLAG_OVERLAY_ARMED;
    if (macro_vm.active || ksl_dynamic_macro_playing(&locale_runtime)) snap.flags |= KSLS_FLAG_MACRO_PLAYING;
    if (ksl_dynamic_macro_recording(&locale_runtime)) snap.flags2 |= KSLS_FLAG2_MACRO_RECORDING;
    if (!key_override_is_enabled()) snap.flags2 |= KSLS_FLAG2_KEY_OVERRIDES_OFF;
    snap.toggle_seq = ks_overlay.toggle_seq;
    snap.computer = (uint8_t)ks_locale_computer();
    bool unlocked = (op == KSLS_OP_ACTIVE) &&
                    ((state.unlocked && !state.unlocking) || overlay_matrix);
    if (unlocked) {
        snap.matrix_len = (uint8_t)((KS_KEYS + 7u) / 8u);
        for (unsigned i = 0; i < snap.matrix_len; i++) {
            snap.matrix[i] = (uint8_t)(state.pressed >> (8u * i));
        }
        snap.leader_active = ksl_leader_live(&locale_runtime, state.active.locales,
                                             &snap.leader_count, &snap.leader_match_mask);
        if (!snap.leader_active) {
            snap.leader_result = ksl_leader_feedback(&locale_runtime, k_uptime_get(), &snap.leader_result_index);
            snap.last_repeat_code = repeat_state.last;
            snap.last_repeat_mods = repeat_state.mods;
        }
    }
    out[5] = 0;
    ksls_pack(out + 6, &snap, unlocked, true);
}
static void led_test_request(const uint8_t *in, uint8_t *out) {
    memset(out, 0, 32);
    memcpy(out, in, 5);
    if (in[0] != 'K' || in[1] != 'S' || in[2] != 3 || in[3] != 23 || in[5] || in[6] > 3) {
        out[5] = 2;
        return;
    }
    for (unsigned i = 7; i < 32; i++)
        if (in[i]) {
            out[5] = 2;
            return;
        }
    if (in[6] && state.unlocking) {
        out[5] = 3;
        return;
    }
    ks_led_test_set(in[6]);
    out[6] = in[6];
}
// The USB worker owns this state. Never wait for USB while holding the key lock.
static bool dispatch_usb(uint8_t input[32]) {
    static struct ksu_session session;
    enum ksu_action action = ksu_receive(&session, input, k_uptime_get_32(), true);
    if (action == KSU_REPLY && k_sem_take(&tx_ready, K_MSEC(500)) == 0 &&
        hid_int_ep_write(hid, input, 32, NULL) != 0) k_sem_give(&tx_ready);
    return action == KSU_DISPATCH;
}
static void run(void *a, void *b, void *c) {
    uint8_t input[32], output[32];
    for (;;) {
        struct studio_request request;
        // USB lifecycle changes purge this queue and wake waiters without a message.
        if (k_msgq_get(&requests, &request, K_FOREVER) != 0)
            continue;
        if (!request.physical_reset) {
            memcpy(input, request.data, sizeof(input));
            if (!dispatch_usb(input)) continue;
        }
        k_mutex_lock(&state_mutex, K_FOREVER);
        if (request.physical_reset) {
            if(state.pressed || state.staging || state.unlocking){k_mutex_unlock(&state_mutex);continue;}
            memset(input, 0, sizeof(input));
            input[0] = 'K';
            input[1] = 'S';
            input[2] = 3;
            input[3] = 10;
            for (unsigned i = 0; i < 4; i++)
                input[6 + i] = state.active.generation >> (8 * i);
            input[10] = 1;
            state.unlocked = true;
            state.unlocking = false;
        }
        state.storage_error=keebart_storage_error();
        uint8_t previous_default = state.active.default_layer;
        bool locale_changed = input[3]==10 || (input[3]==8 && memcmp(state.active.locales,state.staged.locales,KSL_BYTES));
        bool pending_keys = pending_encoder_taps != 0 || macro_vm.active || kd_busy(&dances);
        for (unsigned i = 0; i < KS_KEYS; i++)
            pending_keys |= combos.keys[i].state != 0;
#ifdef KS_USB_DFU
        bool reboot_dfu = false;
        if (input[3] != 25) ks_dfu_cancel(&dfu);
#endif
        if ((input[3] == 10 ||
             (input[3] == 8 && ks_mapping_changed(&state.active, &state.staged))) &&
            pending_keys) {
            memset(output, 0, sizeof(output));
            memcpy(output, input, 5);
            output[5] = 5;
        } else {
            uint8_t peer_battery = 0;
            if (input[3] == 15) peer_battery = ks_peer_release_at(input[6], state.peer_release);
            if(input[3]==10 || (input[3]==8 && ks_mapping_changed(&state.active,&state.staged))){ks_override_lifecycle_cancel();pointer_cancel();}
            if(input[3]==17)locale_request(input,output);
            else if(input[3]==16)ksn_handle(input,output,!state.unlocking && !state.staging);
            else if(input[3]==21)kdg_zmk_handle(input,output);
            else if(input[3]==22)ks_host_reset_status(input,output);
            else if(input[3]==23)led_test_request(input,output);
            else if(input[3]==24)live_state_request(input,output);
#ifdef KS_USB_DFU
            else if (input[3] == 25) {
                // Adafruit single-bank serial DFU derives the application base
                // from the installed SoftDevice. Only support S140 6.1.1.
                bool ready = !state.staging && !state.unlocking && !pending_keys &&
                    zmk_usb_get_conn_state() == ZMK_USB_CONN_HID &&
                    sys_read32(0x3004) == 0x51b1e5db && sys_read32(0x3008) == 0x26000 &&
                    sys_read16(0x300c) == 0xb6;
                reboot_dfu = ks_dfu_request(&dfu, input, output, k_uptime_get(), ready, state.pressed);
            }
#endif
            else ks_handle(&state, input, sizeof(input), output, k_uptime_get(), persist, ks_stock);
            if (input[3] == 15 && !output[5]) {
                // Op 15 tail: cached local and requested peer percentages. Zero
                // is ZMK's initial/disconnected value and old firmware padding.
#if IS_ENABLED(CONFIG_ZMK_BATTERY_REPORTING) && !IS_ENABLED(CONFIG_KEEBART_STUDIO_DONGLE)
                uint8_t local = zmk_battery_state_of_charge();
                output[30] = local <= 100 ? local : 0;
#endif
                output[31] = peer_battery;
            }
            if (!state.unlocked || state.unlocking) timing_expire(NULL);
        }
        if ((input[3] == 8 || input[3] == 10) && !output[5]) {
            kspw_committed(&power_state, state.active.generation);
            if(locale_changed)locale_load(input[3] == 8);
            k_work_cancel_delayable(&lighting_save_work);
            if (previous_default != state.active.default_layer) {
                uint8_t previous = base_layer;
                base_layer = state.active.default_layer;
                zmk_keymap_layer_deactivate(previous);
                zmk_keymap_layer_activate(base_layer);
            }
        }
        if (input[3] == 10 && !output[5]) {
            ks_nkro_action(0x7012,true);
            locked_layers = 0;
            ksls_overlay_disarm(&ks_overlay);
            base_layer = 0;
            lighting_enabled = true;
            memset(tap_latched, 0, sizeof(tap_latched));
            memset(&combos, 0, sizeof(combos));
            memset(combo_emitted_active, 0, sizeof(combo_emitted_active));
            memset(&renderer, 0, sizeof(renderer));
            zmk_keymap_layer_to(0);
        }
        bool clear_pairings = input[3] == 10 && !output[5] && input[10] == 1;
        uint32_t reset_generation = state.active.generation;
        if(request.physical_reset)ks_lock(&state);
        k_mutex_unlock(&state_mutex);
        if((input[3]==8||input[3]==10||(input[3]==17&&input[7]!=10))&&!output[5])ks_lighting_wake();
        // Name persistence and advertising may wait for Bluetooth callbacks.
        // Never hold the key/render lock while doing that work. Only this USB
        // thread handles name transactions; the next request waits until done.
        bool reset_ok = input[3] == 10 && !output[5];
        if (reset_ok) { settings_delete("keebart/power"); zmk_endpoints_select_transport(ZMK_TRANSPORT_USB); settings_delete("endpoints/preferred"); }
        if (input[3] == 10 && !output[5] && !ksn_reset()) output[5] = 6;
        if (reset_ok && clear_pairings && !ks_host_reset(reset_generation)) output[5] = 6;
        ksn_task();
        if (!request.physical_reset && k_sem_take(&tx_ready, K_MSEC(500)) == 0) {
            if (hid_int_ep_write(hid, output, 32, NULL) != 0) {
                k_sem_give(&tx_ready);
            }
#ifdef KS_USB_DFU
            else if (reboot_dfu && k_sem_take(&tx_ready, K_MSEC(500)) == 0) {
                k_sem_give(&tx_ready);
                if (zmk_usb_get_conn_state() == ZMK_USB_CONN_HID) sys_reboot(0x4e);
            }
#endif
        }
    }
}
K_THREAD_DEFINE(keebart_thread, 4096, run, NULL, NULL, NULL, 7, 0, 0);
