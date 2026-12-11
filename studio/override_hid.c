/* Studio-only QMK override/typing adapter. ZMK event/HID integration follows its MIT-licensed
 * hid_listener.c; the override and typing engines retain their original QMK GPL headers. */
#include "core.h"
#include "consumer_keys.h"
#include "locales/locale.h"
#include "oneshot.h"
#include "override_bridge.h"
#include "word_bridge.h"
#include <limits.h>
#include <zephyr/kernel.h>
#include <zmk/behavior.h>
#include <zmk/hid.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/keycode_state_changed.h>
#include <dt-bindings/zmk/hid_usage_pages.h>
extern struct k_mutex state_mutex;
extern const struct ks_override *ks_override_entries(void);
extern const uint8_t *ks_locale_record(void);
static uint8_t source_layer, normal_weak, override_weak, suppressed, repeat_weak, word_weak, oneshot_weak;
static struct ks_oneshot_state oneshot_state;
static bool initialized, consumer_dirty, sequence_active;
static uint8_t sequence_mods;
static unsigned bypass;
extern void ks_lighting_wake(void);
extern bool is_caps_word_on(void);
static uint8_t indicator_last_osm;
static bool indicator_last_cw;
void ks_indicator_sync_state(void){
    uint8_t osm=oneshot_state.oneshot_mods|oneshot_state.locked_mods;
    bool cw=is_caps_word_on();
    if(osm!=indicator_last_osm||cw!=indicator_last_cw){
        indicator_last_osm=osm;indicator_last_cw=cw;
        ks_lighting_wake();
    }
}
#if IS_ENABLED(CONFIG_ZMK_DISPLAY) || IS_ENABLED(CONFIG_KEEBART_STUDIO_DONGLE)
#include "display_event.h"
static uint8_t display_last_mods;
static bool display_last_caps_word;
static void display_state_refresh(struct k_work *work){(void)work;raise_ks_display_key_changed((struct ks_display_key_changed){.sequence=0});}
static K_WORK_DEFINE(display_state_work,display_state_refresh);
static void ks_display_sync_state(void){
    ks_indicator_sync_state();
    uint8_t mods=zmk_hid_get_explicit_mods()|oneshot_state.oneshot_mods|oneshot_state.locked_mods;
    bool cw=is_caps_word_on();
    if(mods!=display_last_mods||cw!=display_last_caps_word){
        display_last_mods=mods;display_last_caps_word=cw;
        k_work_submit(&display_state_work);
    }
}
#else
static void ks_display_sync_state(void){ks_indicator_sync_state();}
#endif
extern uint8_t ks_locale_report_mods(uint8_t);
extern uint8_t ks_locale_report_mask(void);
extern void ks_locale_character_clear_mods(void);
static void update_mods(void){
    if(sequence_active){zmk_hid_masked_modifiers_set(255);zmk_hid_implicit_modifiers_press(sequence_mods);return;}
    zmk_hid_masked_modifiers_set(suppressed|ks_locale_report_mask());
    zmk_hid_implicit_modifiers_press(ks_locale_report_mods(((normal_weak|repeat_weak|word_weak|oneshot_weak)&~suppressed)|override_weak));
}
static void send(void){update_mods();zmk_endpoints_send_report(HID_USAGE_KEY);if(consumer_dirty){consumer_dirty=false;zmk_endpoints_send_report(HID_USAGE_CONSUMER);}}
static uint16_t oneshot_hold_term_ms(void){return ksl_hold_term(ks_locale_record());}
static uint16_t oneshot_timeout_ms(void){return ksl_oneshot_timeout(ks_locale_record());}
static uint8_t oneshot_tap_toggle_val(void){return ksl_oneshot_tap_toggle(ks_locale_record());}
static void oneshot_register(void *ctx,uint8_t m){(void)ctx;zmk_hid_register_mods(m);send();}
static void oneshot_unregister(void *ctx,uint8_t m){(void)ctx;zmk_hid_unregister_mods(m);send();}
static void oneshot_changed(void *ctx){(void)ctx;ks_display_sync_state();}
static const struct ks_oneshot_io oneshot_io={.register_mods=oneshot_register,.unregister_mods=oneshot_unregister,.changed=oneshot_changed};
static uint32_t clock_ms(void){return (uint32_t)k_uptime_get();}
static void wait_time(unsigned n){k_msleep(n);}
static uint32_t usage(uint8_t code){return ks_key_usage(code);}
static void press(uint8_t code){
    uint32_t u=usage(code);
    if(!ks_consumer_usage(code)&&!is_mod(HID_USAGE_KEY,code)){
        ks_locale_character_clear_mods();
        oneshot_weak=ks_oneshot_take(&oneshot_state,k_uptime_get(),oneshot_timeout_ms(),&oneshot_io);
    }
    zmk_hid_press(u);if(ks_consumer_usage(code))consumer_dirty=true;
}
static void release(uint8_t code){
    if(!ks_consumer_usage(code)&&!is_mod(HID_USAGE_KEY,code))oneshot_weak=0;
    zmk_hid_release(usage(code));if(ks_consumer_usage(code))consumer_dirty=true;
}
static void weak(uint8_t mods){override_weak=mods;update_mods();}
static void mask(uint8_t mods){suppressed=mods;update_mods();}
static void shortcut(uint8_t m){normal_weak|=m;update_mods();}
extern void ks_locale_override(uint16_t,bool);
static const struct ks_override_io io={.mods=zmk_hid_get_explicit_mods,.press=press,.release=release,.send=send,.weak=weak,.mask=mask,.shortcut=shortcut,.clock=clock_ms,.wait=wait_time,.character=ks_locale_override};
void ks_override_prepare(void){if(!initialized){initialized=true;ks_override_init(ks_override_entries(),&io);}}
static void tick(struct k_work *work);
K_WORK_DELAYABLE_DEFINE(override_work,tick);
void ks_word_schedule(void){
    int64_t due=ks_override_pending()?k_uptime_get()+1:ks_word_deadline();
    int64_t os_due=ks_oneshot_deadline(&oneshot_state,oneshot_hold_term_ms(),oneshot_timeout_ms());
    if(os_due<due)due=os_due;
    if(due!=INT64_MAX)k_work_reschedule(&override_work,K_MSEC(MAX(1,due-k_uptime_get())));
}
static void tick(struct k_work *work){
    (void)work;
    k_mutex_lock(&state_mutex,K_FOREVER);
    ks_oneshot_tick(&oneshot_state,k_uptime_get(),oneshot_hold_term_ms(),oneshot_timeout_ms(),&oneshot_io);
    ks_override_tick();ks_word_tick();ks_word_schedule();
    k_mutex_unlock(&state_mutex);
    ks_display_sync_state();
}
void ks_override_lifecycle_cancel(void){
    oneshot_weak=0;
    ks_oneshot_cancel(&oneshot_state,&oneshot_io);
    ks_word_cancel();
    if(initialized){ks_override_cancel();k_work_cancel_delayable(&override_work);}
    ks_display_sync_state();
}
uint8_t get_oneshot_mods(void){
    k_mutex_lock(&state_mutex,K_FOREVER);
    uint8_t m=ks_oneshot_mods(&oneshot_state,k_uptime_get(),oneshot_timeout_ms(),&oneshot_io);
    k_mutex_unlock(&state_mutex);
    return m;
}
uint8_t get_oneshot_locked_mods(void){
    k_mutex_lock(&state_mutex,K_FOREVER);
    uint8_t m=ks_oneshot_locked_mods(&oneshot_state);
    k_mutex_unlock(&state_mutex);
    return m;
}
uint8_t ks_oneshot_indicator_mods(void){
    return ks_oneshot_mods(&oneshot_state,k_uptime_get(),oneshot_timeout_ms(),&oneshot_io)|ks_oneshot_locked_mods(&oneshot_state);
}
void set_oneshot_mods(uint8_t m){
    k_mutex_lock(&state_mutex,K_FOREVER);
    ks_oneshot_set(&oneshot_state,m,k_uptime_get(),&oneshot_io);
    ks_word_schedule();
    k_mutex_unlock(&state_mutex);
}
void clear_oneshot_mods(void){
    k_mutex_lock(&state_mutex,K_FOREVER);
    ks_oneshot_clear(&oneshot_state,&oneshot_io);
    ks_word_schedule();
    k_mutex_unlock(&state_mutex);
}
void ks_oneshot_handle(unsigned pos,uint16_t code,bool down,int64_t ts){
    k_mutex_lock(&state_mutex,K_FOREVER);
    ks_override_prepare();
    ks_oneshot_event(&oneshot_state,pos,code,down,ts,oneshot_hold_term_ms(),oneshot_timeout_ms(),oneshot_tap_toggle_val(),&oneshot_io);
    ks_word_schedule();
    k_mutex_unlock(&state_mutex);
    ks_display_sync_state();
}
void ks_oneshot_before(uint16_t code,bool down){
    k_mutex_lock(&state_mutex,K_FOREVER);
    ks_override_prepare();
    ks_oneshot_before_key(&oneshot_state,code,down,&oneshot_io);
    ks_word_schedule();
    k_mutex_unlock(&state_mutex);
    ks_display_sync_state();
}
void add_mods(uint8_t m){zmk_hid_register_mods(m);ks_display_sync_state();}
void del_mods(uint8_t m){zmk_hid_unregister_mods(m);ks_display_sync_state();}
void clear_mods(void){zmk_hid_unregister_mods(255);ks_display_sync_state();}
uint8_t get_weak_mods(void){return word_weak;}
void add_weak_mods(uint8_t m){word_weak|=m;update_mods();}
void del_weak_mods(uint8_t m){word_weak&=~m;update_mods();}
void clear_weak_mods(void){word_weak=0;update_mods();}
void unregister_weak_mods(uint8_t m){word_weak&=~m;send();}
void ks_word_begin(void){normal_weak=0;word_weak=0;update_mods();}
void ks_word_action(uint16_t code,bool down){ks_override_prepare();ks_word_process(code,down);ks_word_schedule();ks_display_sync_state();}
// Observe the originating layer of resolved hold/tap, sticky and physical actions.
// Wrapping only this Studio build avoids changing upstream ZMK behavior sources.
extern bool ks_macro_emitting(void);
extern bool ks_locale_native_shift(const char *,uint32_t,unsigned,bool,int64_t);
extern int __real_zmk_behavior_invoke_binding(const struct zmk_behavior_binding *,struct zmk_behavior_binding_event,bool);
int __wrap_zmk_behavior_invoke_binding(const struct zmk_behavior_binding *binding,struct zmk_behavior_binding_event event,bool down){
    k_mutex_lock(&state_mutex,K_FOREVER);
    uint8_t previous=source_layer;source_layer=event.layer<16?event.layer:0;
    // QMK macro bytecode injects reports directly, outside process_key_override.
    bool macro=ks_macro_emitting();
    if(!macro && binding && ks_locale_native_shift(binding->behavior_dev,binding->param1,event.position,down,event.timestamp)){source_layer=previous;k_mutex_unlock(&state_mutex);return 0;}
    if(macro)bypass++;
    int result=__real_zmk_behavior_invoke_binding(binding,event,down);
    if(macro)bypass--;
    source_layer=previous;k_mutex_unlock(&state_mutex);return result;
}
static uint16_t qmk_code(const struct zmk_keycode_state_changed *e){
    uint16_t c;
    if(e->usage_page==HID_USAGE_CONSUMER){
        c=ks_consumer_code(e->keycode);
        if(c==0xffff)return c;
    } else {
        if(e->usage_page!=HID_USAGE_KEY || e->keycode>255)return 0xffff;
        c=e->keycode;
    }
    uint8_t mods=e->implicit_modifiers;
    if(mods && !(mods&0xf0))c|=(uint16_t)mods<<8;
    else if(mods && !(mods&15))c|=0x1000|((uint16_t)mods<<4);
    return c;
}
static int key_event(const zmk_event_t *event){
    const struct zmk_keycode_state_changed *e=as_zmk_keycode_state_changed(event);
    if(!e || e->usage_page==0xff60)return ZMK_EV_EVENT_BUBBLE;
    k_mutex_lock(&state_mutex,K_FOREVER);ks_override_prepare();
    uint16_t code=qmk_code(e);
    extern bool ks_pointer_report(uint16_t,bool);
    if(e->usage_page==HID_USAGE_KEY && ks_pointer_report(code,e->state)){k_mutex_unlock(&state_mutex);ks_display_sync_state();return ZMK_EV_EVENT_BUBBLE;}
    extern void ks_repeat_note(uint16_t,uint8_t);
    if(e->state&&code!=0xffff)ks_repeat_note(code,zmk_hid_get_explicit_mods()|e->implicit_modifiers|get_oneshot_mods());
    bool pass=true;
    if(!bypass && code!=0xffff){
        if(e->state)ks_word_begin();
        pass=ks_override_process(code,source_layer,e->state);
        if(pass)pass=ks_word_process(code,e->state);
        if(pass)pass=ks_auto_shift_process(code,e->state);
        ks_word_schedule();
    }
    if(pass){
        if(e->usage_page==HID_USAGE_CONSUMER)consumer_dirty=true;
        if(e->state){
            if(e->usage_page==HID_USAGE_KEY && !is_mod(e->usage_page,e->keycode))ks_locale_character_clear_mods();
            if(!is_mod(e->usage_page,e->keycode) && zmk_hid_is_pressed(ZMK_HID_USAGE(e->usage_page,e->keycode))){zmk_hid_release(ZMK_HID_USAGE(e->usage_page,e->keycode));send();}
            if(e->usage_page==HID_USAGE_KEY && !is_mod(e->usage_page,e->keycode))
                oneshot_weak=ks_oneshot_take(&oneshot_state,k_uptime_get(),oneshot_timeout_ms(),&oneshot_io);
            zmk_hid_press(ZMK_HID_USAGE(e->usage_page,e->keycode));zmk_hid_register_mods(e->explicit_modifiers);normal_weak=e->implicit_modifiers;
        }else{
            if(e->usage_page==HID_USAGE_KEY && !is_mod(e->usage_page,e->keycode))oneshot_weak=0;
            zmk_hid_release(ZMK_HID_USAGE(e->usage_page,e->keycode));
#if IS_ENABLED(CONFIG_ZMK_HID_SEPARATE_MOD_RELEASE_REPORT)
            send();
#endif
            zmk_hid_unregister_mods(e->explicit_modifiers);normal_weak=0;
        }
        send();
    }
    k_mutex_unlock(&state_mutex);ks_display_sync_state();return ZMK_EV_EVENT_BUBBLE;
}
void ks_override_report(uint16_t code,bool down){
    k_mutex_lock(&state_mutex,K_FOREVER);ks_override_prepare();ks_override_process(code,source_layer,down);ks_word_schedule();k_mutex_unlock(&state_mutex);
    ks_display_sync_state();
}
ZMK_LISTENER(keebart_override_hid,key_event);
ZMK_SUBSCRIPTION(keebart_override_hid,zmk_keycode_state_changed);

void ks_override_locale_tap(uint8_t key,uint8_t mods){
    clear_oneshot_mods();oneshot_weak=0;
    zmk_hid_masked_modifiers_set(255);zmk_hid_implicit_modifiers_press(mods);
    extern uint16_t ks_locale_tap_delay(uint16_t);
    zmk_hid_press(HID_USAGE_KEY<<16|key);zmk_endpoints_send_report(HID_USAGE_KEY);uint16_t delay=ks_locale_tap_delay(key);if(delay)k_msleep(delay);
    zmk_hid_release(HID_USAGE_KEY<<16|key);zmk_endpoints_send_report(HID_USAGE_KEY);
    update_mods();zmk_endpoints_send_report(HID_USAGE_KEY);
}

uint8_t ks_locale_mods(void){return ((zmk_hid_get_explicit_mods()|normal_weak|repeat_weak|word_weak|get_oneshot_mods())&~suppressed)|override_weak;}
bool ks_locale_override_process(uint16_t code,uint8_t layer,bool down){ks_override_prepare();bool pass=ks_override_process(code,layer,down);ks_word_schedule();ks_display_sync_state();return pass;}

void ks_repeat_weak(uint8_t mods){repeat_weak=mods;send();}

void ks_override_sequence(uint8_t key,uint8_t mods,bool end){
    if(!end){clear_oneshot_mods();oneshot_weak=0;}
    sequence_active=!end;sequence_mods=mods;update_mods();zmk_endpoints_send_report(HID_USAGE_KEY);
    if(!end&&key){zmk_hid_press(HID_USAGE_KEY<<16|key);zmk_endpoints_send_report(HID_USAGE_KEY);k_msleep(5);zmk_hid_release(HID_USAGE_KEY<<16|key);zmk_endpoints_send_report(HID_USAGE_KEY);}
}

void ks_locale_stroke(uint8_t key,bool down){
    if(key){
        if(down){
            if(!is_mod(HID_USAGE_KEY,key))
                oneshot_weak=ks_oneshot_take(&oneshot_state,k_uptime_get(),oneshot_timeout_ms(),&oneshot_io);
            zmk_hid_press(HID_USAGE_KEY<<16|key);
        }else{
            if(!is_mod(HID_USAGE_KEY,key))oneshot_weak=0;
            zmk_hid_release(HID_USAGE_KEY<<16|key);
        }
    }
    send();
}
