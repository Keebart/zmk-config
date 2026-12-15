// HID reports can originate outside the keyboard state mutex.
#include "locales/timing.h"
static struct kst_buffer timing;
static struct k_spinlock timing_lock;
static void timing_event(unsigned pos,unsigned kind,uint16_t code,int64_t at) {
    if(pos>=KS_KEYS) return;
    k_spinlock_key_t key=k_spin_lock(&timing_lock);
    if(timing.session) kst_add(&timing,pos,kind,code,kind==KST_DISPATCH?k_uptime_get_32():at);
    k_spin_unlock(&timing_lock,key);
}
void ks_timing_report(uint8_t mods,const uint8_t *keys,unsigned len,bool bitmap) {
    k_spinlock_key_t key=k_spin_lock(&timing_lock);
    if(timing.session) kst_report(&timing,k_uptime_get_32(),mods,keys,len,bitmap);
    k_spin_unlock(&timing_lock,key);
}
static void timing_expire(struct k_work *work) {
    k_spinlock_key_t key=k_spin_lock(&timing_lock);
    kst_expire(&timing,k_uptime_get_32(),work!=NULL);
    k_spin_unlock(&timing_lock,key);
}
static K_WORK_DELAYABLE_DEFINE(timing_cleanup,timing_expire);
static uint8_t ks_timing_request(const uint8_t *in,uint8_t *out) {
    bool unlocked=state.unlocked && !state.unlocking && zmk_usb_get_conn_state()==ZMK_USB_CONN_HID;
    k_spinlock_key_t key=k_spin_lock(&timing_lock);
    uint8_t result=kst_request(&timing,in,out,k_uptime_get_32(),unlocked);
    k_spin_unlock(&timing_lock,key);
    if(!result && in[8]) k_work_reschedule(&timing_cleanup,K_MSEC(KST_LEASE_MS+1));
    return result;
}
