#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// Six bytes per event. Physical and decision timestamps use the original
// device clock, report timestamps use the clock at report dispatch.
enum kst_kind {
    KST_DOWN=1, KST_UP, KST_BIND, KST_RELEASE, KST_FLOW, KST_QUICK,
    KST_CHORDAL, KST_TIMEOUT, KST_PRESS, KST_NESTED, KST_RETRO,
    KST_FORCED, KST_HID_DOWN, KST_HID_UP, KST_DISPATCH, KST_PRIOR_IDLE
};
#define KST_CAPACITY 96
#define KST_LEASE_MS 500
struct kst_buffer {
    uint32_t renewed;
    uint8_t session, head, count, lost, keys[32];
    uint8_t events[KST_CAPACITY][6];
};

static inline void kst_expire(struct kst_buffer *b,uint32_t now,bool unlocked) {
    if(b->session && (!unlocked || now-b->renewed>=KST_LEASE_MS)) memset(b,0,sizeof(*b));
}

static inline void kst_add(struct kst_buffer *b,unsigned pos,unsigned kind,uint16_t code,int64_t at) {
    if(!b->session || pos>255) return;
    if(b->count==KST_CAPACITY) { b->lost=1; return; }
    uint8_t *e=b->events[(b->head+b->count++)%KST_CAPACITY];
    e[0]=(uint8_t)at; e[1]=(uint16_t)at>>8; e[2]=pos; e[3]=kind; e[4]=code; e[5]=code>>8;
}

// Diff only keyboard usages and modifiers, including NKRO. No event is
// generated for an unchanged report or a repeated send.
static inline void kst_report(struct kst_buffer *b,uint32_t at,uint8_t mods,
                              const uint8_t *keys,unsigned len,bool bitmap) {
    if(!b->session) return;
    uint8_t current[32]={0};
    if(bitmap) memcpy(current,keys,len>32?32:len);
    else for(unsigned i=0;i<len;i++) if(keys[i]>=4) current[keys[i]/8]|=1u<<(keys[i]%8);
    current[28]=mods;
    for(unsigned i=0;i<32;i++) {
        unsigned changed=current[i]^b->keys[i];
        if(!changed) continue;
        for(unsigned j=0;j<8;j++) if(changed&(1u<<j))
            kst_add(b,255,(current[i]&(1u<<j))?KST_HID_DOWN:KST_HID_UP,i*8+j,at);
        b->keys[i]=current[i];
    }
}

// Input bytes 8..9 are command and nonzero session. Both transports have
// their own validated headers. Only a fresh start can arm an idle recorder.
static inline uint8_t kst_request(struct kst_buffer *b,const uint8_t *in,uint8_t *out,
                                   uint32_t now,bool unlocked) {
    memset(out+7,0,25);
    kst_expire(b,now,unlocked);
    if(!unlocked || !in[9] || in[8]>2) return 1;
    for(unsigned i=10;i<32;i++) if(in[i]) return 1;
    if(in[8]==1) {
        memset(b,0,sizeof(*b)); b->session=in[9]; b->renewed=now;
        return 0;
    }
    if(b->session!=in[9]) return 1;
    if(!in[8]) { memset(b,0,sizeof(*b)); return 0; }
    b->renewed=now;
    if(b->lost) {
        memset(b->events,0,sizeof(b->events));
        b->lost=b->head=b->count=0;
        out[7]=0x80;
        return 0;
    }
    unsigned n=b->count<4?b->count:4;
    out[7]=n;
    for(unsigned i=0;i<n;i++) {
        memcpy(out+8+i*6,b->events[b->head],6);
        memset(b->events[b->head],0,6);
        b->head=(b->head+1)%KST_CAPACITY;
    }
    b->count-=n;
    return 0;
}

// QMK's physical clock wraps after 65536 ms. Reject ambiguous ages and
// future ticks (QMK can set the low timestamp bit to avoid a zero event).
static inline int64_t kst_event_time(int64_t now,uint16_t stamp) {
    uint16_t age=(uint16_t)((uint16_t)now-stamp);
    return age<0x8000 && age<=now ? now-age : now;
}
