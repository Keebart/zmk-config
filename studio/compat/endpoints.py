#!/usr/bin/env python3
"""Adapt pinned endpoints transport selection for Studio without altering upstream sources.

When a user explicitly selects Bluetooth output (OUT_BLE / OUT_TOG), keep the
selected endpoint on BLE even while USB is connected and no Bluetooth host is
connected yet, so USB keyboard output is genuinely disabled and display/status
listeners immediately reflect Bluetooth mode. Drop disconnected BLE HID reports
early so HOG queues never stall or replay stale keystrokes on reconnect.
"""
from pathlib import Path
import sys


def once(text: str, old: str, new: str) -> str:
    assert text.count(old) == 1, f"Expected unique match for:\n{old}"
    return text.replace(old, new, 1)


def patch(text: str) -> str:
    v03_select = """static enum zmk_transport get_selected_transport(void) {
    if (is_ble_ready()) {
        if (is_usb_ready()) {
            LOG_DBG("Both endpoint transports are ready. Using %d", preferred_transport);
            return preferred_transport;
        }

        LOG_DBG("Only BLE is ready.");
        return ZMK_TRANSPORT_BLE;
    }

    if (is_usb_ready()) {
        LOG_DBG("Only USB is ready.");
        return ZMK_TRANSPORT_USB;
    }

    LOG_DBG("No endpoint transports are ready.");
    return DEFAULT_TRANSPORT;
}"""

    v03_replacement = """static enum zmk_transport get_selected_transport(void) {
#if IS_ENABLED(CONFIG_ZMK_BLE)
    if (preferred_transport == ZMK_TRANSPORT_BLE) {
        LOG_DBG("BLE transport explicitly selected.");
        return ZMK_TRANSPORT_BLE;
    }
#endif

    if (is_usb_ready()) {
        LOG_DBG("USB transport is ready.");
        return ZMK_TRANSPORT_USB;
    }

    if (is_ble_ready()) {
        LOG_DBG("Only BLE is ready.");
        return ZMK_TRANSPORT_BLE;
    }

    LOG_DBG("No endpoint transports are ready.");
    return DEFAULT_TRANSPORT;
}"""

    main_select = """    case ZMK_TRANSPORT_BLE:
        if (is_ble_ready()) {
            LOG_DBG("BLE is preferred and ready");
            return ZMK_TRANSPORT_BLE;
        }
        if (is_usb_ready()) {
            LOG_DBG("BLE is not ready. Falling back to USB");
            return ZMK_TRANSPORT_USB;
        }
        break;"""

    main_replacement = """    case ZMK_TRANSPORT_BLE:
        LOG_DBG("BLE transport explicitly selected.");
        return ZMK_TRANSPORT_BLE;"""

    if v03_select in text:
        text = once(text, v03_select, v03_replacement)
    elif main_select in text:
        text = once(text, main_select, main_replacement)
    else:
        raise AssertionError("Pinned endpoints get_selected_transport() changed")

    ble_guard = """        if (!zmk_ble_active_profile_is_connected()) {
            return -ENOTCONN;
        }
"""
    for needle in [
        "        struct zmk_hid_keyboard_report *keyboard_report = zmk_hid_get_keyboard_report();",
        "        struct zmk_hid_consumer_report *consumer_report = zmk_hid_get_consumer_report();",
        "        struct zmk_hid_mouse_report *mouse_report = zmk_hid_get_mouse_report();",
    ]:
        text = once(text, needle, ble_guard + needle)

    return text


if __name__ == "__main__":
    Path(sys.argv[2]).write_text(patch(Path(sys.argv[1]).read_text(encoding="utf-8")), encoding="utf-8")
