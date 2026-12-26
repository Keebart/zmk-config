#pragma once
#include "usb_dfu.h"
#include "release.h"

// Private vendor collection. No keyboard reports, settings, key state or flash commands.
// Identify (0) echoes the nonce and model. Poll (1) must echo the complete identity.
static inline bool ks_right_reply(struct ks_dfu *hold, const uint8_t in[32], uint8_t out[32],
                                  const uint8_t serial[8], uint8_t flags, bool ready, int64_t now, uint64_t pressed) {
    memset(out, 0, 32);
    memcpy(out, "KDR1", 4);
    memcpy(out + 5, in + 5, 3);
    if (in[4]) out[8] = (flags << 4) | 8;
    memcpy(out + 9, KS_UID, 8);
    out[17] = KS_ROLE;
    out[4] = in[4];
    if (KS_ROLE != 2 || !ready || in[4] > 1 || memcmp(in, out, 18)) {
        ks_dfu_cancel(hold);
        return false;
    }
    if (!in[4]) {
        ks_dfu_cancel(hold);
        if (memcmp(in + 18, out + 18, 14)) return false;
    }
    out[8] = (flags << 4) | 8;
    memcpy(out + 18, serial, 8);
    for (unsigned i = 0; i < 4; ++i) out[26+i] = KEEBART_RELEASE_ID >> (8*i);
    if (in[4]) {
        if (memcmp(in, out, 32)) {
            ks_dfu_cancel(hold);
            return false;
        }
        uint16_t ms = ks_dfu_hold(hold, KS_BOOTMAGIC_RIGHT, now, pressed);
        out[30] = (uint8_t)ms;
        out[31] = (uint8_t)(ms >> 8);
    }
    return true;
}
