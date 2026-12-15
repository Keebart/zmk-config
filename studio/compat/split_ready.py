"""Studio-only readiness bridge for the pinned ZMK split transport.

Lighting must not start its own ATT requests before native discovery and CCC
acknowledgements finish. Failed split authentication uses bounded retry delays.
"""
import pathlib,sys
source=pathlib.Path(sys.argv[1]).read_text()
def replace(old,new):
 global source
 if source.count(old)!=1: raise SystemExit('Pinned ZMK split source changed: '+old[:70])
 source=source.replace(old,new,1)
replace('struct peripheral_slot {\n', '''struct peripheral_slot {
    atomic_t keebart_ready;
    atomic_t ks_auth_retry_at;
    uint8_t ks_auth_failures;
''')
replace('    struct bt_gatt_discover_params sub_discover_params;\n', '''    struct bt_gatt_discover_params sub_discover_params;
    struct bt_gatt_discover_params sensor_sub_discover_params;
#if IS_ENABLED(CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_FETCHING)
    struct bt_gatt_discover_params battery_sub_discover_params;
#endif
''')
replace('            slot->sensor_subscribe_params.disc_params = &slot->sub_discover_params;',
        '            slot->sensor_subscribe_params.disc_params = &slot->sensor_sub_discover_params;')
replace('            slot->batt_lvl_subscribe_params.disc_params = &slot->sub_discover_params;',
        '            slot->batt_lvl_subscribe_params.disc_params = &slot->battery_sub_discover_params;')
replace('    slot->subscribe_params.value_handle = 0;\n', '''    slot->subscribe_params.value_handle = 0;
#if ZMK_KEYMAP_HAS_SENSORS
    slot->sensor_subscribe_params.value_handle = 0;
#endif
#if IS_ENABLED(CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_FETCHING)
    slot->batt_lvl_subscribe_params.value_handle = 0;
#endif
''')
needle='int release_peripheral_slot(int index) {'
bridge='''// Private Studio readiness, separate from merely connected/encrypted.
// Native discovery can enqueue several CCC operations from Bluetooth RX.
// Keep the lighting client silent until all of those operations acknowledge.
#define KS_SPLIT_DISCOVERED BIT(0)
#define KS_SPLIT_POSITIONS BIT(1)
#define KS_SPLIT_SENSORS BIT(2)
static void keebart_split_subscribed(struct bt_conn *conn, uint8_t err,
                                    struct bt_gatt_subscribe_params *params) {
    struct peripheral_slot *slot = peripheral_slot_for_conn(conn);
    if (!slot) return;
    unsigned bit;
    if (params == &slot->subscribe_params) bit = 1;
#if ZMK_KEYMAP_HAS_SENSORS
    else if (params == &slot->sensor_subscribe_params) bit = 2;
#endif
    else return;
    if (err) atomic_clear_bit(&slot->keebart_ready, bit);
    else atomic_set_bit(&slot->keebart_ready, bit);
}
bool keebart_split_ready(struct bt_conn *conn) {
    struct peripheral_slot *slot = peripheral_slot_for_conn(conn);
    unsigned required = KS_SPLIT_DISCOVERED | KS_SPLIT_POSITIONS;
#if ZMK_KEYMAP_HAS_SENSORS
    required |= KS_SPLIT_SENSORS;
#endif
    return slot && (atomic_get(&slot->keebart_ready) & required) == required;
}

'''
replace(needle,bridge+needle)
replace('    LOG_DBG("Releasing peripheral slot at %d", index);','''    atomic_clear(&slot->keebart_ready);
    LOG_DBG("Releasing peripheral slot at %d", index);''')
replace('''static int split_central_subscribe(struct bt_conn *conn, struct bt_gatt_subscribe_params *params) {
''','''static int split_central_subscribe(struct bt_conn *conn, struct bt_gatt_subscribe_params *params) {
    params->subscribe = keebart_split_subscribed;
''')
replace('    int err = bt_gatt_subscribe(conn, params);', '    int err = bt_gatt_subscribe(conn, params);\n    if (err == -EALREADY && params->ccc_handle &&\n        !atomic_test_bit(params->flags, BT_GATT_SUBSCRIBE_FLAG_WRITE_PENDING))\n        keebart_split_subscribed(conn, 0, params);')
# Zephyr does not deliver a final NULL callback after BT_GATT_ITER_STOP.
# Mark the successful early-stop path, not exhaustion/error with missing handles.
replace('    return subscribed ? BT_GATT_ITER_STOP : BT_GATT_ITER_CONTINUE;',
        '    if (subscribed) atomic_set_bit(&slot->keebart_ready, 0);\n'
        '    return subscribed ? BT_GATT_ITER_STOP : BT_GATT_ITER_CONTINUE;')

# Keep cooldowns across slot release. A dongle can still connect the other half.
needle = 'int reserve_peripheral_slot(const bt_addr_le_t *addr) {'
replace(needle, '''static uint32_t ks_auth_wait(struct peripheral_slot *slot) {
    uint32_t deadline = atomic_get(&slot->ks_auth_retry_at);
    if (!deadline) return 0;
    uint32_t remaining = deadline - k_uptime_get_32();
    if (remaining && remaining <= 8000) return remaining;
    atomic_cas(&slot->ks_auth_retry_at, deadline, 0);
    return 0;
}

''' + needle)
replace('        if (peripherals[i].state == PERIPHERAL_SLOT_STATE_OPEN) {',
        '        if (peripherals[i].state == PERIPHERAL_SLOT_STATE_OPEN && !ks_auth_wait(&peripherals[i])) {')
replace('    bool has_unconnected = false;', '''    uint32_t retry_ms = 0;
    bool has_unconnected = false;''')
replace('''        if (peripherals[i].conn == NULL) {
            has_unconnected = true;''', '''        if (peripherals[i].conn == NULL) {
            uint32_t wait = ks_auth_wait(&peripherals[i]);
            if (wait) {
                if (!retry_ms || wait < retry_ms) retry_ms = wait;
                continue;
            }
            has_unconnected = true;''')
replace('    if (!has_unconnected) {', '''    if (!has_unconnected && retry_ms) {
        k_work_reschedule(&ks_scan_retry_work, K_MSEC(retry_ms));
        return 0;
    }
    if (!has_unconnected) {''')

# Prevent permanent scan deadlock on transient HCI errors or stop_scanning() failures.
replace(
    'static int stop_scanning(void) {\n'
    '    LOG_DBG("Stopping peripheral scanning");\n'
    '    is_scanning = false;',
    'static void ks_scan_retry_cb(struct k_work *work) {\n'
    '    ARG_UNUSED(work);\n'
    '    start_scanning();\n'
    '}\n'
    '\n'
    'static K_WORK_DELAYABLE_DEFINE(ks_scan_retry_work, ks_scan_retry_cb);\n'
    '\n'
    'static int stop_scanning(void) {\n'
    '    LOG_DBG("Stopping peripheral scanning");\n'
    '    k_work_cancel_delayable(&ks_scan_retry_work);\n'
    '    is_scanning = false;',
)
replace(
    '    // Stop scanning so we can connect to the peripheral device.\n'
    '    int err = stop_scanning();\n'
    '    if (err < 0) {\n'
    '        return false;\n'
    '    }',
    '    // Stop scanning so we can connect to the peripheral device.\n'
    '    int err = stop_scanning();\n'
    '    if (err < 0) {\n'
    '        release_peripheral_slot(slot_idx);\n'
    '        start_scanning();\n'
    '        return false;\n'
    '    }',
)
replace(
    '    // Start scanning otherwise.\n'
    '    is_scanning = true;\n'
    '    int err = bt_le_scan_start(BT_LE_SCAN_PASSIVE, split_central_device_found);\n'
    '    if (err < 0) {\n'
    '        LOG_ERR("Scanning failed to start (err %d)", err);\n'
    '        return err;\n'
    '    }',
    '    // Start scanning otherwise.\n'
    '    k_work_cancel_delayable(&ks_scan_retry_work);\n'
    '    is_scanning = true;\n'
    '    int err = bt_le_scan_start(BT_LE_SCAN_PASSIVE, split_central_device_found);\n'
    '    if (err < 0) {\n'
    '        LOG_ERR("Scanning failed to start (err %d)", err);\n'
    '        if (err != -EALREADY) {\n'
    '            is_scanning = false;\n'
    '            k_work_reschedule(&ks_scan_retry_work, K_MSEC(500));\n'
    '        }\n'
    '        return err;\n'
    '    }',
)

# Disconnect split peripherals when link encryption/pairing fails so a peripheral
# never stays wedged in an unencrypted BT_SECURITY_L1 zombie slot.
replace(
    'static void split_central_security_changed(struct bt_conn *conn, bt_security_t level,\n'
    '                                           enum bt_security_err err) {\n'
    '    struct peripheral_slot *slot = peripheral_slot_for_conn(conn);\n'
    '    if (!slot || !slot->selected_physical_layout_handle) {\n'
    '        return;\n'
    '    }\n'
    '\n'
    '    if (err > 0) {\n'
    '        LOG_DBG("Skipping updating the physical layout for peripheral with security error");\n'
    '        return;\n'
    '    }\n',
    'static void split_central_security_changed(struct bt_conn *conn, bt_security_t level,\n'
    '                                           enum bt_security_err err) {\n'
    '    struct peripheral_slot *slot = peripheral_slot_for_conn(conn);\n'
    '    if (!slot) {\n'
    '        return;\n'
    '    }\n'
    '\n'
    '    if (err > 0) {\n'
    '        LOG_WRN("Peripheral security failed (%d); disconnecting", err);\n'
    '        uint32_t delay = 500u << slot->ks_auth_failures;\n'
    '        if (slot->ks_auth_failures < 4) slot->ks_auth_failures++;\n'
    '        uint32_t deadline = k_uptime_get_32() + delay;\n'
    '        atomic_set(&slot->ks_auth_retry_at, deadline ? deadline : 1);\n'
    '        bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);\n'
    '        return;\n'
    '    }\n'
    '\n'
    '    slot->ks_auth_failures = 0;\n'
    '    atomic_clear(&slot->ks_auth_retry_at);\n'
    '    if (!slot->selected_physical_layout_handle) {\n'
    '        return;\n'
    '    }\n',
)
pathlib.Path(sys.argv[2]).write_text(source)
