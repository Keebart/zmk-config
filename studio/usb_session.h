#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// One configuration stream per USB interface. This is arbitration, not
// authorization: decoded commands still go through every normal safety check.
// Nothing is persisted. Ordinary keyboard reports never enter this path.
#define KSU_IDLE_MS 10000u
struct ksu_session {
    uint32_t last;
    uint8_t owner[8];
    bool active;
};
enum ksu_action { KSU_DISPATCH, KSU_REPLY, KSU_DROP };

// Both adapters call this from their serialized USB dispatch loop, never
// from split RPCs. The caller has already checked the full 32-byte length.
static inline enum ksu_action ksu_receive(struct ksu_session *s, uint8_t p[32],
                                          uint32_t now, bool bt) {
    if (s->active && (uint32_t)(now - s->last) >= KSU_IDLE_MS) s->active = false;
    bool control = bt ? !memcmp(p, "KS\003\364", 4) && !p[5]
                      : !memcmp(p, "\312" "KB\001\364", 5);
    if (control) {
        if (memcmp(p + 6, "KSUSB01!", 8) || !(p[14] & 0x80) ||
            memcmp(p + 22, (const uint8_t[10]){0}, 10)) return KSU_DROP;
        if (p[bt ? 4 : 5] == 2) {
            if (s->active && !memcmp(s->owner, p + 14, 8)) s->active = false;
            return KSU_DROP; // release has no reply
        }
        if (p[bt ? 4 : 5] != 1) return KSU_DROP;
        if (s->active) {
            p[31] = 0xa2; // busy; a contender cannot extend the current session
        } else {
            memcpy(s->owner, p + 14, 8);
            s->last = now;
            s->active = true;
            p[31] = 0xa1;
        }
        return KSU_REPLY;
    }

    // Replace constant request bytes only. Replies retain their normal shape.
    // Reject expired or foreign tagged packets even when no session is active.
    if (bt && (p[0] & 0x80)) {
        if (!s->active || memcmp(p, s->owner, 3)) return KSU_DROP;
        memcpy(p, "KS\003", 3);
    } else if (!bt && (p[0] == 0xcb || p[0] == 0xcc)) {
        if (!s->active || memcmp(p + 1, s->owner, 3)) return KSU_DROP;
        if (p[0] == 0xcb) {
            memcpy(p, "\312" "KB\001", 4);
        } else {
            // VIA / Vial: the host reserves the last four padding bytes.
            if (p[4] != 0xfe && (p[4] < 1 || p[4] > 0x13)) return KSU_DROP;
            if ((p[4] == 0x0f || p[4] == 0x13) && p[7] > 24) return KSU_DROP;
            memmove(p, p + 4, 28);
            memset(p + 28, 0, 4);
        }
    } else {
        return s->active ? KSU_DROP : KSU_DISPATCH;
    }
    s->last = now;
    return KSU_DISPATCH;
}
