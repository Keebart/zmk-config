#!/usr/bin/env python3
"""Keep the pinned ZMK display idle when this half has no display installed."""
from pathlib import Path
import sys
source = Path(sys.argv[1]).read_text()
for needle, replacement in [
    ('int zmk_display_init() {', 'extern bool ks_display_present(void);\nint zmk_display_init() {\n    if (!ks_display_present()) return 0;'),
    ('int display_event_handler(const zmk_event_t *eh) {', 'int display_event_handler(const zmk_event_t *eh) {\n    if (!ks_display_present()) return 0;'),
]:
    assert source.count(needle) == 1, 'Pinned ZMK display entry point changed'
    source = source.replace(needle, replacement)
# Include the blank/unblank workers, controlled by the saved runtime policy.
source=source.replace('#if IS_ENABLED(CONFIG_ZMK_DISPLAY_BLANK_ON_IDLE)', '#if 1 /* Studio runtime display policy */')
needle='    case ZMK_ACTIVITY_IDLE:\n'
assert source.count(needle)==1
source=source.replace(needle, needle+'        { extern bool ks_power_display_blank(void); if(!ks_power_display_blank()){start_display_updates();break;} }\n')
# Once the splash ends the Studio widget owns the panel and reuses the
# LVGL canvas memory. Stop periodic wakeups and suppress any already queued tick.
for needle, replacement in [
    ('void display_tick_cb(struct k_work *work) { lv_task_handler(); }', """
#if IS_ENABLED(CONFIG_SHARP_MIP_WIDGET_STATUS)
static bool ks_mip_direct;
extern void ks_mip_set_blanked(bool blanked);
#endif

void display_tick_cb(struct k_work *work) {
#if IS_ENABLED(CONFIG_SHARP_MIP_WIDGET_STATUS)
    if (ks_mip_direct) return;
#endif
    lv_task_handler();
}"""),
    ('K_TIMER_DEFINE(display_timer, display_timer_cb, NULL);', """K_TIMER_DEFINE(display_timer, display_timer_cb, NULL);
#if IS_ENABLED(CONFIG_SHARP_MIP_WIDGET_STATUS)
void ks_mip_stop_lvgl(void) {
    ks_mip_direct = true;
    k_timer_stop(&display_timer);
}
#endif"""),
    ('    display_blanking_off(display);', """    display_blanking_off(display);
#if IS_ENABLED(CONFIG_SHARP_MIP_WIDGET_STATUS)
    ks_mip_set_blanked(false);
    if (ks_mip_direct) return;
#endif"""),
    ('    display_blanking_on(display);', """#if IS_ENABLED(CONFIG_SHARP_MIP_WIDGET_STATUS)
    ks_mip_set_blanked(true);
#endif
    display_blanking_on(display);"""),
]:
    assert source.count(needle) == 1, 'Pinned ZMK display lifecycle changed'
    source = source.replace(needle, replacement)
Path(sys.argv[2]).write_text(source)
