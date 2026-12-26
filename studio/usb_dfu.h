#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "hardware.h"

// Only a fresh local Bootmagic press during a short-lived USB request can
// authorize entry. Never grant a configuration unlock or expose key events.
struct ks_dfu {
    int64_t until, since;
    bool captured, holding;
};
static inline void ks_dfu_cancel(struct ks_dfu *s) {
    s->until = 0;
    s->holding = false;
    // Keep consuming a captured key through release, even on USB loss.
}
static inline bool ks_dfu_key(struct ks_dfu *s, unsigned pos, bool down, int64_t now) {
    if (pos != (KS_IS_RIGHT_HALF ? KS_BOOTMAGIC_RIGHT : KS_BOOTMAGIC_LEFT)) {
        if (down) ks_dfu_cancel(s);
        return false;
    }
    if (!down) {
        bool captured = s->captured;
        s->captured = s->holding = false;
        return captured;
    }
    if (s->captured) return true;
    if (now >= s->until) return false;
    s->since = now;
    s->captured = s->holding = true;
    return true;
}

static inline uint16_t ks_dfu_hold(struct ks_dfu *s, unsigned key, int64_t now, uint64_t pressed) {
    if (now >= s->until || (pressed & ~(1ULL << key)))
        ks_dfu_cancel(s);
    if (!pressed && !s->captured) s->until = now + 1000;
    if (!s->holding || pressed != (1ULL << key)) return 0;
    s->until = now + 1000;
    if (now - s->since < 2500) return (uint16_t)(now - s->since);
    ks_dfu_cancel(s);
    return 2500;
}

static inline bool ks_dfu_request(struct ks_dfu *s, const uint8_t in[32], uint8_t out[32],
                                  int64_t now, bool ready, uint64_t pressed) {
    memset(out, 0, 32);
    memcpy(out, in, 5);
    // Older Studio versions require all padding bytes to stay zero.
    bool timed = in[9] == 2;
    const uint8_t body[27] = {0, 'D', 'F', 'U', timed ? 2 : 1};
    if (memcmp(in, "KS\x03\x19", 4) || memcmp(in + 5, body, sizeof(body))) {
        ks_dfu_cancel(s);
        out[5] = 2;
        return false;
    }
    if (!ready || KS_ROLE != 1) {
        ks_dfu_cancel(s);
        out[5] = 5;
        return false;
    }
    uint16_t ms = ks_dfu_hold(s, KS_BOOTMAGIC_LEFT, now, pressed);
    if (timed) {
        out[7] = (uint8_t)ms;
        out[8] = (uint8_t)(ms >> 8);
    }
    out[6] = ms == 2500;
    return out[6];
}
