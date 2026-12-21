#include "release.h"
#include "diagnostics/diagnostics.h"
extern void kdg_zmk_add(uint32_t,uint32_t,uint32_t);
extern void kdg_zmk_summary(uint8_t out[72]);
extern void kdg_zmk_peer(uint32_t release,const uint8_t in[72]);
#include "runtime.h"
#include "render.h"
#include "frames.h"
#include "display_sync.h"
#include "locales/power_policy.h"
#include "physical/physical.h"
#include <stddef.h>
#include <zephyr/kernel.h>
#if !IS_ENABLED(CONFIG_KEEBART_STUDIO_DONGLE)
#include <zephyr/drivers/led_strip.h>
#include <drivers/ext_power.h>
#include <zmk/battery.h>
#if !IS_ENABLED(CONFIG_KEEBART_STUDIO)
// On the central, render.c already provides the LED chain map.
#include "coordinates.h"
#endif
#endif
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/sys/atomic.h>
#include <string.h>
#include <zmk/activity.h>
#if IS_ENABLED(CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_FETCHING)
#include <zmk/split/central.h>
#endif
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>
#define KS_LED_UUID BT_UUID_128_ENCODE(0xa56f8b22, 0x1605, 0x4f65, 0x9479, 0x6b6565626172)
#define KS_SERVICE_UUID BT_UUID_128_ENCODE(0xa56f8b21, 0x1605, 0x4f65, 0x9479, 0x6b6565626172)
#if !IS_ENABLED(CONFIG_KEEBART_STUDIO_DONGLE)
static const struct device *const strip = DEVICE_DT_GET(DT_CHOSEN(zmk_underglow));
static const struct device *const power = DEVICE_DT_GET(DT_INST(0, zmk_ext_power_generic));
#endif
K_SEM_DEFINE(lighting_wake, 0, 1);
static atomic_t refresh_output;
void ks_lighting_wake(void){k_sem_give(&lighting_wake);}
// Only the deadline crosses threads. Never modify the saved lighting or
// the peer's streamed frame, so either can change while the gauge is visible.
#define KS_BATTERY_MS 3000
static struct k_spinlock battery_lock;
static int64_t battery_until;
static void battery_start(unsigned duration) {
    k_spinlock_key_t key = k_spin_lock(&battery_lock);
    battery_until = duration ? k_uptime_get() + duration : 0;
    k_spin_unlock(&battery_lock, key);
    ks_lighting_wake();
}
static int64_t battery_deadline(void) {
    k_spinlock_key_t key = k_spin_lock(&battery_lock);
    int64_t until = battery_until;
    k_spin_unlock(&battery_lock, key);
    return until;
}
#if !IS_ENABLED(CONFIG_KEEBART_STUDIO_PERIPHERAL)
void ks_show_battery(void) { battery_start(KS_BATTERY_MS); }
#endif
#if !IS_ENABLED(CONFIG_KEEBART_STUDIO_DONGLE)
static void battery_overlay(uint8_t colors[KS_HALF_LEDS][3], uint8_t level) {
    static const uint8_t bars[][3] = {{24,0,0}, {24,6,0}, {22,19,0}, {0,22,0}, {0,22,0}};
    unsigned count = level && level <= 100 ? (level + 19) / 20 : 0;
    memset(colors, 0, KS_HALF_LEDS * 3);
    for (unsigned i = 0; i < KS_HALF_LEDS; i++) {
        // Count outwards from the split, skipping Corne's display positions.
        int pos = ks_led_positions[KS_IS_RIGHT_HALF * KS_HALF_LEDS + i];
        int slot = KS_IS_RIGHT_HALF ? pos - (KS_KEYS == 46 ? 8 : 6) : 5 - pos;
        if (slot < 0 || slot >= 5) continue;
        if (!count && slot == 2) colors[i][2] = 20; // No sample yet.
        if (slot < (int)count) memcpy(colors[i], bars[count - 1], 3);
    }
}
#endif
static int lighting_activity_event(const zmk_event_t *event){
    atomic_set(&refresh_output,1);ks_lighting_wake();return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(keebart_lighting_power_activity,lighting_activity_event);
ZMK_SUBSCRIPTION(keebart_lighting_power_activity,zmk_activity_state_changed);
static bool any_color(const uint8_t *p,unsigned n){while(n--)if(*p++)return true;return false;}

#include "led_test/led_test.h"
K_MUTEX_DEFINE(led_test_mutex);
static struct kslt_state led_test;
static uint8_t test_channel(void) {
    k_mutex_lock(&led_test_mutex,K_FOREVER);
    uint8_t c=kslt_channel(&led_test,k_uptime_get_32());
    k_mutex_unlock(&led_test_mutex);return c;
}
void ks_led_test_set(uint8_t channel) {
    k_mutex_lock(&led_test_mutex,K_FOREVER);
    kslt_set(&led_test,channel,k_uptime_get_32(),true);
    k_mutex_unlock(&led_test_mutex);k_sem_give(&lighting_wake);
}
#if !IS_ENABLED(CONFIG_KEEBART_STUDIO_DONGLE)
static bool show(const uint8_t colors[KS_HALF_LEDS][3]) {
    BUILD_ASSERT(DT_PROP(DT_CHOSEN(zmk_underglow), chain_length) == KS_HALF_LEDS);
    struct led_rgb pixels[KS_HALF_LEDS];
    uint8_t flags=ksh_flags(),test=test_channel();
    for (unsigned i = 0; i < KS_HALF_LEDS; i++) {
        uint8_t source=ksh_led(KS_MODEL_ID,flags,i);
        pixels[i] = source==255 ? (struct led_rgb){0} :
            (struct led_rgb){.r = colors[source][0], .g = colors[source][1], .b = colors[source][2]};
    }
    if(test)for(unsigned i=0;i<KS_HALF_LEDS;i++) {
        uint8_t rgb[3];kslt_rgb(test,30,rgb);
        pixels[i]=(struct led_rgb){.r=rgb[0],.g=rgb[1],.b=rgb[2]};
    }
    bool lit=false;
    for(unsigned i=0;i<KS_HALF_LEDS;i++)lit |= pixels[i].r || pixels[i].g || pixels[i].b;
    if(!lit) {
        // Clear the data line before removing the LED supply. Do not write to
        // an unpowered strip, which can parasitically power it through data.
        if(ext_power_get(power)>0 && led_strip_update_rgb(strip,pixels,KS_HALF_LEDS))return false;
        return ext_power_get(power)==0 || ext_power_disable(power)==0;
    }
    if(ext_power_get(power)<=0) {
        if(ext_power_enable(power))return false;
        k_sleep(K_MSEC(1)); // LED supply settling, only after a dark interval.
    }
    return led_strip_update_rgb(strip,pixels,KS_HALF_LEDS)==0;
}
#endif
#if IS_ENABLED(CONFIG_KEEBART_STUDIO)
#ifndef CONFIG_ZMK_SPLIT_BLE_CENTRAL_PERIPHERALS
#define CONFIG_ZMK_SPLIT_BLE_CENTRAL_PERIPHERALS 1
#endif
#define KS_SPLIT_PEERS CONFIG_ZMK_SPLIT_BLE_CENTRAL_PERIPHERALS
static struct bt_uuid_128 led_uuid = BT_UUID_INIT_128(KS_LED_UUID);
/* This existing ZMK symbol identifies the bonded split peripheral, excluding host BLE links. */
extern int peripheral_slot_index_for_conn(struct bt_conn *);
extern bool keebart_split_ready(struct bt_conn *);
// Only the lighting thread owns/refcounts peers and starts GATT operations.
// Bluetooth callbacks publish bounded results and never allocate TX buffers.
struct ks_peer_link {
    struct bt_conn *conn;
    atomic_ptr_t callback_peer;
    atomic_t candidate_handle, reading_release, discovering, mtu_requested;
    atomic_t handle, version, schema, role;
    int64_t release_retry, release_deadline, discovery_deadline, discovery_retry, mtu_retry, parameter_retry;
    struct bt_gatt_read_params release_read;
    struct bt_gatt_discover_params discovery;
    struct bt_gatt_exchange_params mtu_exchange;
    uint8_t previous_colors[KS_HALF_LEDS][3];
    uint8_t previous_power[12];
    uint8_t previous_test;
    int64_t sent, power_sent, test_sent, battery_sent_until;
    uint16_t sequence;
    bool frame_sent;
    atomic_t display_identity;
    uint8_t previous_display[KS_DISPLAY_SYNC_SIZE];
    bool display_sent;
};
static struct ks_peer_link peers[KS_SPLIT_PEERS];
#if IS_ENABLED(CONFIG_KEEBART_STUDIO_DONGLE)
/* The existing startup summary includes the preset ID in the boot record.
 * Index by physical role, independent of BLE slot allocation order. */
void ks_display_identities(uint8_t out[24]) {
    memset(out,0,24);
    memcpy(out,"KDP1",4);
    for (unsigned i=0;i<KS_SPLIT_PEERS;i++) {
        struct ks_peer_link *l=&peers[i];
        if (!atomic_get(&l->version)) continue;
        unsigned role=atomic_get(&l->role);
        uint32_t identity=atomic_get(&l->display_identity);
        if (role>=1 && role<=2 && identity) kdg_u32(out+4*role,identity);
    }
}
#endif
static uint8_t ks_peer_release_for_role(uint8_t role, uint8_t out[12]) {
    memset(out,0,12);
    for (unsigned s = 0; s < KS_SPLIT_PEERS; s++) {
        struct ks_peer_link *l = &peers[s];
        uint32_t version = (uint32_t)atomic_get(&l->version);
        uint8_t peer_role = (uint8_t)atomic_get(&l->role);
        uint8_t schema = (uint8_t)atomic_get(&l->schema);
        if (!version || peer_role != role) continue;
        keebart_release(out,KS_MODEL_ID,peer_role,8);
        out[11] = schema;
        for(unsigned i=0;i<4;i++)out[4+i]=(uint8_t)(version>>(8*i));
        // The BLE slot can differ from the physical side on a dongle.
        uint8_t battery = 0;
#if IS_ENABLED(CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_FETCHING)
        if (zmk_split_central_get_peripheral_battery_level(s, &battery) || battery > 100)
            battery = 0;
#endif
        if(version!=(uint32_t)atomic_get(&l->version) || peer_role!=(uint8_t)atomic_get(&l->role)) {
            memset(out,0,12);
            continue;
        }
        return battery;
    }
    return 0;
}
uint8_t ks_peer_release_at(uint8_t index, uint8_t out[12]) {
#if IS_ENABLED(CONFIG_KEEBART_STUDIO_DONGLE)
    if (index < 2) return ks_peer_release_for_role(index + 1, out);
#else
    if (index == 0) return ks_peer_release_for_role(2, out);
#endif
    memset(out, 0, 12);
    return 0;
}
void ks_peer_release(uint8_t out[12]) { ks_peer_release_at(0, out); }
static bool peer_role_accepted(const uint8_t *data) {
    if (keebart_release_matches(data, 12, KS_MODEL_ID, 2)) return true;
#if IS_ENABLED(CONFIG_KEEBART_STUDIO_DONGLE)
    if (keebart_release_matches(data, 12, KS_MODEL_ID, 1)) return true;
#endif
    return false;
}
static uint8_t release_received(struct bt_conn *conn,uint8_t err,struct bt_gatt_read_params *params,
                               const void *data,uint16_t length) {
    struct ks_peer_link *l = (struct ks_peer_link *)((uint8_t *)params - offsetof(struct ks_peer_link, release_read));
    if(conn!=atomic_ptr_get(&l->callback_peer)) return BT_GATT_ITER_STOP;
    if(!err && data && length>=12 && peer_role_accepted(data)) {
        const uint8_t *p=data;
        uint32_t version=(uint32_t)p[4]|((uint32_t)p[5]<<8)|((uint32_t)p[6]<<16)|((uint32_t)p[7]<<24);
        uint32_t identity=0;
        if (length==84 && keebart_bt_peer_compatible(version,p[11]) &&
            kdg_get(p+12) && kdg_get(p+24)==KDG_BOOT) {
            identity=(kdg_get(p+32)>>1)+1; /* zero means unavailable */
        }
        atomic_set(&l->display_identity,identity);
        atomic_set(&l->role,p[10]);atomic_set(&l->schema,p[11]);atomic_set(&l->version,version);
        if(length==84 && keebart_bt_peer_compatible(version,p[11]))kdg_zmk_peer(version,p+12);
    }
    atomic_clear(&l->reading_release);
    k_sem_give(&lighting_wake);
    return BT_GATT_ITER_STOP;
}
static void mtu_exchanged(struct bt_conn *conn, uint8_t err,
                          struct bt_gatt_exchange_params *params) {
    struct ks_peer_link *l = (struct ks_peer_link *)((uint8_t *)params - offsetof(struct ks_peer_link, mtu_exchange));
    if (conn == atomic_ptr_get(&l->callback_peer)) {
        if(err)atomic_clear(&l->mtu_requested);
        k_sem_give(&lighting_wake);
    }
}
static uint8_t found(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                     struct bt_gatt_discover_params *params) {
    struct ks_peer_link *l = (struct ks_peer_link *)((uint8_t *)params - offsetof(struct ks_peer_link, discovery));
    if (conn != atomic_ptr_get(&l->callback_peer))
        return BT_GATT_ITER_STOP;
    if (!attr) {
        atomic_clear(&l->discovering);
        return BT_GATT_ITER_STOP;
    }
    const struct bt_gatt_chrc *ch = attr->user_data;
    if (bt_uuid_cmp(ch->uuid, &led_uuid.uuid) == 0) {
        // Do not issue a read from the Bluetooth RX callback: allocating an
        // ATT TX buffer here can wait for this same thread to release buffers.
        atomic_set(&l->candidate_handle, ch->value_handle);
        k_sem_give(&lighting_wake);
        atomic_clear(&l->discovering);
        return BT_GATT_ITER_STOP;
    }
    return BT_GATT_ITER_CONTINUE;
}
static void find_peers(struct bt_conn *conn, void *arg) {
    struct bt_conn **slots = arg;
    struct bt_conn_info info;
    int slot = peripheral_slot_index_for_conn(conn);
    if (slot >= 0 && slot < KS_SPLIT_PEERS && !slots[slot] &&
        !bt_conn_get_info(conn, &info) && info.state == BT_CONN_STATE_CONNECTED &&
        bt_conn_get_security(conn) >= BT_SECURITY_L2 && keebart_split_ready(conn))
        slots[slot] = bt_conn_ref(conn);
}
static bool maintain_link(struct ks_peer_link *l, struct bt_conn *next, bool streaming) {
    bool changed = next != l->conn;
    if (changed) {
        kdg_zmk_add(KDG_SPLIT,next!=NULL,0);
        atomic_ptr_set(&l->callback_peer,NULL);
        atomic_clear(&l->version);atomic_clear(&l->schema);atomic_clear(&l->role);
        atomic_clear(&l->display_identity);
        if (l->conn) {
            if (atomic_get(&l->discovering))
                bt_gatt_cancel(l->conn, &l->discovery);
            bt_gatt_cancel(l->conn, &l->mtu_exchange);
            bt_gatt_cancel(l->conn, &l->release_read);
            bt_conn_unref(l->conn);
        }
        l->conn = next;
        atomic_clear(&l->candidate_handle);atomic_clear(&l->reading_release);
        l->release_retry=l->release_deadline=l->discovery_deadline=l->discovery_retry=l->mtu_retry=0;
        atomic_ptr_set(&l->callback_peer,l->conn);
        atomic_clear(&l->mtu_requested);
        l->parameter_retry = 0;
        atomic_clear(&l->handle);
        atomic_clear(&l->discovering);
        memset(&l->discovery, 0, sizeof(l->discovery));
        l->mtu_exchange.func = mtu_exchanged;
        l->frame_sent = false;
        l->battery_sent_until = 0;
        l->power_sent = 0;
        l->previous_test = 0;
        l->test_sent = 0;
        memset(l->previous_display, 0, sizeof(l->previous_display));
        l->display_sent = false;
    } else if (next)
        bt_conn_unref(next);
    if (!l->conn)
        return changed;
    int64_t now=k_uptime_get();
    if (!atomic_get(&l->mtu_requested) && now>=l->mtu_retry) {
        l->mtu_exchange.func = mtu_exchanged;
        int err = bt_gatt_exchange_mtu(l->conn, &l->mtu_exchange);
        atomic_set(&l->mtu_requested,!err || err==-EALREADY);
        l->mtu_retry=now+1000;
    }
    // Serialize our own startup as well: discovery starts only after the MTU
    // transaction has completed, never alongside native split subscriptions.
    if (bt_gatt_get_mtu(l->conn)<7+KS_HALF_LEDS*3) return changed;
    // Keep the split radio responsive while LEDs are running, then restore
    // ZMK's power-saving latency when lighting is off or the keyboard sleeps.
    struct bt_conn_info info;
    // During active typing, at most three skipped connection events keeps
    // the first layer/indicator update responsive even from a fully dark layer.
    unsigned latency = streaming ? 0 : zmk_activity_get_state()==ZMK_ACTIVITY_ACTIVE ?
        MIN(3,CONFIG_ZMK_SPLIT_BLE_PREF_LATENCY) : CONFIG_ZMK_SPLIT_BLE_PREF_LATENCY;
    if (k_uptime_get() >= l->parameter_retry && !bt_conn_get_info(l->conn, &info) &&
        info.le.latency != latency) {
        bt_conn_le_param_update(l->conn, BT_LE_CONN_PARAM(CONFIG_ZMK_SPLIT_BLE_PREF_INT,
                                                          CONFIG_ZMK_SPLIT_BLE_PREF_INT, latency,
                                                          CONFIG_ZMK_SPLIT_BLE_PREF_TIMEOUT));
        l->parameter_retry = k_uptime_get() + 2000;
    }
    if (atomic_get(&l->discovering) && now>=l->discovery_deadline) {
        bt_gatt_cancel(l->conn,&l->discovery);atomic_clear(&l->discovering);
        l->discovery_retry=now+1000;
    }
    if (!atomic_get(&l->candidate_handle) && now>=l->discovery_retry) {
        if (atomic_cas(&l->discovering, 0, 1)) {
            l->discovery_deadline=now+3000;l->discovery_retry=now+1000;
            l->discovery = (struct bt_gatt_discover_params){.uuid = &led_uuid.uuid,
                                                            .func = found,
                                                            .start_handle = 1,
                                                            .end_handle = 0xffff,
                                                            .type = BT_GATT_DISCOVER_CHARACTERISTIC};
            if (bt_gatt_discover(l->conn, &l->discovery))
                atomic_clear(&l->discovering);
        }
    }
    if (atomic_get(&l->reading_release) && now>=l->release_deadline) {
        bt_gatt_cancel(l->conn,&l->release_read);atomic_clear(&l->reading_release);
        l->release_retry=now+250;
    }
    if (atomic_get(&l->candidate_handle) && !atomic_get(&l->version)
        && !atomic_get(&l->reading_release) && now>=l->release_retry) {
        memset(&l->release_read,0,sizeof(l->release_read));
        l->release_read.func=release_received;l->release_read.handle_count=1;
        l->release_read.single.handle=atomic_get(&l->candidate_handle);
        atomic_set(&l->reading_release,1);l->release_deadline=now+3000;l->release_retry=now+250;
        if (bt_gatt_read(l->conn,&l->release_read))atomic_clear(&l->reading_release);
    }
    if (keebart_bt_peer_compatible((uint32_t)atomic_get(&l->version),(uint8_t)atomic_get(&l->schema)))
        atomic_set(&l->handle,atomic_get(&l->candidate_handle));
    return changed;
}
static bool maintain_peers(bool streaming) {
    struct bt_conn *next[KS_SPLIT_PEERS] = {0};
    bt_conn_foreach(BT_CONN_TYPE_LE, find_peers, next);
    bool changed = false;
    for (unsigned s = 0; s < KS_SPLIT_PEERS; s++)
        changed |= maintain_link(&peers[s], next[s], streaming);
    return changed;
}
extern void ks_power_packet(uint8_t out[12]);
extern bool ks_display_sync_packet(uint8_t out[KS_DISPLAY_SYNC_SIZE]);
// Skip disabled screens and the stock right artwork. Custom renderers can
// consume status on either half, even with a screenless direct central.
static bool wants_display(struct ks_peer_link *l, bool swap_displays) {
    unsigned role = atomic_get(&l->role);
    uint8_t schema = atomic_get(&l->schema);
    if (!l->conn || !atomic_get(&l->handle) ||
        !keebart_bt_peer_compatible(atomic_get(&l->version), schema)) return false;
    unsigned flags = schema >> 4;
    if (role != 1 && role != 2) return false;
    bool left = role == 1;
    if (!(flags & (left ? KSH_LEFT_DISPLAY : KSH_RIGHT_DISPLAY))) return false;
    return left != swap_displays || atomic_get(&l->display_identity) > 1;
}
static bool send_link_display(struct ks_peer_link *l, const uint8_t packet[KS_DISPLAY_SYNC_SIZE], bool swap_displays) {
    if (!wants_display(l, swap_displays) ||
        bt_gatt_get_mtu(l->conn) < 3 + KS_DISPLAY_SYNC_SIZE)
        return false;
    return bt_gatt_write_without_response(l->conn, atomic_get(&l->handle), packet,
                                          KS_DISPLAY_SYNC_SIZE, false) == 0;
}
// Send once per verified connection and press. If the TX queue is busy,
// retry with only the time left, so a late peer never starts a fresh 3 s.
static void send_link_battery(struct ks_peer_link *l, int64_t until) {
    if (!until || until == l->battery_sent_until || !l->conn) return;
    uint16_t handle = atomic_get(&l->handle);
    int64_t ms = until - k_uptime_get();
    if (!handle || ms <= 0) return;
    uint8_t command[5] = {'B', 'L', 1, (uint8_t)ms, (uint8_t)(ms >> 8)};
    if (!bt_gatt_write_without_response(l->conn, handle, command, sizeof(command), false))
        l->battery_sent_until = until;
}
static bool send_link_frame(struct ks_peer_link *l, const uint8_t colors[KS_HALF_LEDS][3], uint16_t sequence) {
    if (!l->conn || !atomic_get(&l->handle) || bt_gatt_get_mtu(l->conn)<7+KS_HALF_LEDS*3)
        return false;
    // Wait for the full-frame MTU. Sending six startup fragments can exhaust
    // the ATT pool while ZMK is still establishing its key subscriptions.
    // One ATT write carries all KS_HALF_LEDS LEDs after MTU negotiation. Respect the
    // negotiated MTU even during connection setup; never overrun the link.
    for (unsigned start = 0; start < KS_HALF_LEDS;) {
        uint8_t packet[KS_FRAME_PACKET_SIZE];
        size_t len = ks_frame_packet(colors, sequence, start, bt_gatt_get_mtu(l->conn), packet);
        if (!len || bt_gatt_write_without_response(l->conn, atomic_get(&l->handle), packet, len, false))
            return false;
        start += packet[3];
    }
    return true;
}
#else
static struct ks_frames frames;
K_MUTEX_DEFINE(frame_mutex);
__attribute__((weak)) bool ks_display_sync_receive(const uint8_t *packet, unsigned len) {
    (void)packet;
    (void)len;
    return true;
}
static void disconnected(struct bt_conn *conn, uint8_t reason) {
    // A restarted central begins a new sequence. Do not reject its first frames
    // as older than the previous connection's counter.
    k_mutex_lock(&frame_mutex, K_FOREVER);
    ks_frames_disconnect(&frames);
    battery_start(0);
    k_mutex_unlock(&frame_mutex);
    ks_led_test_set(0);
}
BT_CONN_CB_DEFINE(keebart_lighting_connection) = {.disconnected = disconnected};
static int peripheral_activity(const zmk_event_t *event) {
    k_sem_give(&lighting_wake);
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(keebart_lighting_activity, peripheral_activity);
ZMK_SUBSCRIPTION(keebart_lighting_activity, zmk_activity_state_changed);
static ssize_t receive(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                       uint16_t len, uint16_t offset, uint8_t flags) {
    if (offset || (flags & BT_GATT_WRITE_FLAG_PREPARE) ||
        bt_conn_get_security(conn) < BT_SECURITY_L2)
        return BT_GATT_ERR(BT_ATT_ERR_WRITE_NOT_PERMITTED);
    k_mutex_lock(&frame_mutex, K_FOREVER);
    const uint8_t *packet=buf;
    if (len == 5 && packet[0] == 'B' && packet[1] == 'L') {
        unsigned duration = packet[3] | (packet[4] << 8);
        bool valid = packet[2] == 1 && duration && duration <= KS_BATTERY_MS;
        if (valid) battery_start(duration);
        k_mutex_unlock(&frame_mutex);
        return valid ? len : BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
    }
    if(len==4 && packet[0]=='L' && packet[1]=='T' && packet[2]==1 && packet[3]<=3) {
        k_mutex_unlock(&frame_mutex);ks_led_test_set(packet[3]);return len;
    }
    if(len==12&&packet[0]=='P'&&packet[1]=='W'){
        extern bool ks_power_receive(const uint8_t *,unsigned);
        k_mutex_unlock(&frame_mutex);return ks_power_receive(packet,len)?len:BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
    }
    if(len==KS_DISPLAY_SYNC_SIZE&&packet[0]=='D'&&packet[1]=='S'){
        k_mutex_unlock(&frame_mutex);
        return ks_display_sync_receive(packet,len)?len:BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
    }
    int result = ks_frame_receive(&frames, buf, len, k_uptime_get());
    k_mutex_unlock(&frame_mutex);
    if (result == 1)
        k_sem_give(&lighting_wake);
    return result < 0 ? BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED) : len;
}
static ssize_t read_release(struct bt_conn *conn,const struct bt_gatt_attr *attr,void *buf,
                            uint16_t length,uint16_t offset) {
    uint8_t record[84];keebart_release(record,KS_MODEL_ID,KS_ROLE,8);kdg_zmk_summary(record+12);
    return bt_gatt_attr_read(conn,attr,buf,length,offset,record,sizeof(record));
}
BT_GATT_SERVICE_DEFINE(keebart_led_service,
                       BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(KS_SERVICE_UUID)),
                       BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(KS_LED_UUID),
                                              BT_GATT_CHRC_WRITE_WITHOUT_RESP | BT_GATT_CHRC_READ,
                                              BT_GATT_PERM_WRITE_ENCRYPT | BT_GATT_PERM_READ_ENCRYPT, read_release, receive, NULL));
#endif
static void run(void *a, void *b, void *c) {
    k_sleep(K_MSEC(1500));
#if !IS_ENABLED(CONFIG_KEEBART_STUDIO_DONGLE)
    if (!device_is_ready(strip) || !device_is_ready(power))
        return;
    uint8_t previous[KS_HALF_LEDS][3] = {0};
    bool shown=show(previous);
#endif
#if !IS_ENABLED(CONFIG_KEEBART_STUDIO)
    k_mutex_lock(&frame_mutex, K_FOREVER);
    // A frame may already have arrived during device startup.
    if (!frames.has_display){
        extern uint8_t ks_power_factor(void);
        ks_frames_init_scaled(&frames, ks_power_factor());
    }
    k_mutex_unlock(&frame_mutex);
#endif
    for (;;) {
        int64_t until = battery_deadline();
        if (until && until <= k_uptime_get()) until = 0;
        uint8_t colors[KS_HALF_LEDS][3];
#if IS_ENABLED(CONFIG_KEEBART_STUDIO)
        uint8_t all[KS_KEYS][3], right[KS_HALF_LEDS][3];
        bool dynamic = ks_frame(all);
        uint8_t test=test_channel();
        bool lit=any_color(&all[0][0],sizeof(all));
        bool streaming = (dynamic && lit) || test!=0;
        uint8_t policy[12];ks_power_packet(policy);
        maintain_peers(streaming);
        bool swap_displays = (policy[4 + 3] & KSPW_SWAP_DISPLAYS) != 0;
        bool needed = false;
        for (unsigned s = 0; s < KS_SPLIT_PEERS; s++) {
            if (wants_display(&peers[s], swap_displays)) needed = true;
            else peers[s].display_sent = false;
        }
        uint8_t display_packet[KS_DISPLAY_SYNC_SIZE];
        bool has_display = ks_display_sync_packet(needed ? display_packet : NULL);
        for (unsigned i = 0; i < KS_HALF_LEDS; i++) {
            memcpy(colors[i], all[ks_led_positions[i]], 3);
            memcpy(right[i], all[ks_led_positions[i + KS_HALF_LEDS]], 3);
        }
        for (unsigned s = 0; s < KS_SPLIT_PEERS; s++) {
            struct ks_peer_link *l = &peers[s];
            uint16_t h = (uint16_t)atomic_get(&l->handle);
            uint8_t role = (uint8_t)atomic_get(&l->role);
            if (!l->conn || !h) continue;
            send_link_battery(l, until);
            if (memcmp(policy,l->previous_power,12) || !l->power_sent) {
                if (!bt_gatt_write_without_response(l->conn,h,policy,12,false)) {
                    memcpy(l->previous_power,policy,12);l->power_sent=k_uptime_get();
                }
            }
            if (has_display && wants_display(l, swap_displays) &&
                (!l->display_sent || memcmp(display_packet, l->previous_display, KS_DISPLAY_SYNC_SIZE))) {
                if (send_link_display(l, display_packet, swap_displays)) {
                    memcpy(l->previous_display, display_packet, KS_DISPLAY_SYNC_SIZE);
                    l->display_sent = true;
                }
            }
            if ((test || l->previous_test) && (test!=l->previous_test || k_uptime_get()-l->test_sent>=500)) {
                uint8_t command[4]={'L','T',1,test};
                if (!bt_gatt_write_without_response(l->conn,h,command,4,false)) {
                    l->previous_test=test;l->test_sent=k_uptime_get();
                }
            }
            const uint8_t (*half)[3] = (role == 1) ? colors : right;
            if (role != 1 && role != 2) continue;
            if ((!l->frame_sent || memcmp(l->previous_colors, half, sizeof(l->previous_colors)) ||
                 (any_color(&half[0][0],sizeof(l->previous_colors)) && k_uptime_get() - l->sent >= 500)) &&
                send_link_frame(l, half, ++l->sequence)) {
                // Failed/discovery-pending transmissions retry on the next frame,
                // rather than falsely caching success and waiting 500 ms.
                memcpy(l->previous_colors, half, sizeof(l->previous_colors));
                l->sent = k_uptime_get();
                l->frame_sent = true;
            }
        }
#else
        k_mutex_lock(&frame_mutex, K_FOREVER);
        ks_frames_output(&frames, zmk_activity_get_state() == ZMK_ACTIVITY_ACTIVE,
                         k_uptime_get(), colors);
        k_mutex_unlock(&frame_mutex);
        extern uint8_t ks_power_factor(void);if(!ks_power_factor())memset(colors,0,sizeof(colors));
#endif
#if !IS_ENABLED(CONFIG_KEEBART_STUDIO_DONGLE)
        if (until) battery_overlay(colors, zmk_battery_state_of_charge());
        static uint8_t shown_test,shown_flags;
        bool force=atomic_set(&refresh_output,0)!=0;
        uint8_t current_test=test_channel();
        if (!shown || force || shown_flags!=ksh_flags() || current_test!=shown_test || memcmp(previous, colors, sizeof(colors))) {
            if((shown=show(colors))){
                shown_test=current_test;shown_flags=ksh_flags();
                memcpy(previous, colors, sizeof(colors));
            }
        }
#endif
#if IS_ENABLED(CONFIG_KEEBART_STUDIO)
        int timeout = dynamic || test ? 50 : 250;
#else
        // Render immediately when a complete frame arrives. The timeout only
        // checks the standalone idle state when central frames stop arriving.
        int timeout = current_test ? 50 : 1500;
#endif
        if (until) {
            int64_t remaining = until - k_uptime_get();
            if (remaining <= 0) continue;
            if (remaining < timeout) timeout = remaining;
        }
        k_sem_take(&lighting_wake, K_MSEC(timeout));
    }
}
K_THREAD_DEFINE(keebart_lighting_thread, 4096, run, NULL, NULL, NULL, 8, 0, 0);
