#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define KSLS_VERSION 4u
#define KSLS_PAYLOAD_BYTES 25u
#define KSLS_MAX_MATRIX_BYTES 10u

#define KSLS_FLAG_CAPS_LOCK        (1u << 0)
#define KSLS_FLAG_NUM_LOCK         (1u << 1)
#define KSLS_FLAG_SCROLL_LOCK      (1u << 2)
#define KSLS_FLAG_CAPS_WORD        (1u << 3)
#define KSLS_FLAG_MATRIX_UNLOCKED  (1u << 4)
#define KSLS_FLAG_MATRIX_POSITIONS (1u << 5)
#define KSLS_FLAG_OVERLAY_ARMED    (1u << 6)
#define KSLS_FLAG_MACRO_PLAYING    (1u << 7)

#define KSLS_FLAG2_MACRO_RECORDING     (1u << 0)
#define KSLS_FLAG2_KEY_OVERRIDES_OFF   (1u << 1)
#define KSLS_FLAG2_LEADER_ACTIVE       (1u << 2)
#define KSLS_FLAG2_LEADER_COUNT_SHIFT  3u
#define KSLS_FLAG2_LEADER_COUNT_MASK   0x38u
#define KSLS_FLAG2_LEADER_RESULT_SHIFT 6u
#define KSLS_FLAG2_LEADER_RESULT_MASK  0xc0u

#define KSLS_LEADER_RESULT_NONE      0u
#define KSLS_LEADER_RESULT_MATCHED   1u
#define KSLS_LEADER_RESULT_FAILED    2u
#define KSLS_LEADER_RESULT_CANCELLED 3u

#define KSLS_OP_ACTIVE 0u
#define KSLS_OP_WATCH  1u
#define KSLS_OP_DISARM 2u

#define KSLS_OVERLAY_TIMEOUT_MS 2000u

/* Scoped volatile overlay-matrix arming controlled by physical Overlay Toggle presses.
 * Never grants full Vial/Studio unlock; automatically disarms on toggle off, USB
 * disconnect, or if Studio stops active live-state polling for > 2 seconds. */
struct ksls_overlay {
    bool armed;
    uint8_t toggle_seq;
    uint32_t deadline_ms;
};

static inline void ksls_overlay_disarm(struct ksls_overlay *o) {
    o->armed = false;
}

static inline void ksls_overlay_tick(struct ksls_overlay *o, uint32_t now_ms, bool usb_ready) {
    if (!usb_ready || (o->armed && (int32_t)(now_ms - o->deadline_ms) >= 0)) {
        o->armed = false;
    }
}

static inline void ksls_overlay_press(struct ksls_overlay *o, uint32_t now_ms, bool usb_ready) {
    ksls_overlay_tick(o, now_ms, usb_ready);
    if (!usb_ready) {
        return;
    }
    o->toggle_seq++;
    o->armed = !o->armed;
    if (o->armed) {
        o->deadline_ms = now_ms + KSLS_OVERLAY_TIMEOUT_MS;
    }
}

static inline bool ksls_overlay_request(struct ksls_overlay *o, uint8_t op, uint32_t now_ms,
                                        bool usb_ready) {
    ksls_overlay_tick(o, now_ms, usb_ready);
    if (op == KSLS_OP_DISARM) {
        o->armed = false;
        return false;
    }
    if (op == KSLS_OP_ACTIVE && o->armed) {
        o->deadline_ms = now_ms + KSLS_OVERLAY_TIMEOUT_MS;
        return true;
    }
    return false;
}

struct ksls_snapshot {
    uint8_t active_layer;
    uint8_t default_layer;
    uint16_t layer_mask;
    uint8_t modifiers;
    uint8_t flags;
    uint8_t computer;
    uint8_t matrix_len;
    uint8_t matrix[KSLS_MAX_MATRIX_BYTES];
    uint8_t toggle_seq;
    uint8_t flags2;
    bool leader_active;
    uint8_t leader_count;
    uint32_t leader_match_mask;
    uint8_t leader_result;
    uint8_t leader_result_index;
    uint16_t last_repeat_code;
    uint8_t last_repeat_mods;
};

/* Pack volatile live overlay telemetry. Matrix, leader progress/result, and last-key
 * repeat bytes are strictly zeroed unless unlocked. */
static inline void ksls_pack(uint8_t out[KSLS_PAYLOAD_BYTES], const struct ksls_snapshot *s,
                             bool unlocked, bool positions_format) {
    memset(out, 0, KSLS_PAYLOAD_BYTES);
    uint8_t flags = s->flags & (KSLS_FLAG_CAPS_LOCK | KSLS_FLAG_NUM_LOCK |
                                KSLS_FLAG_SCROLL_LOCK | KSLS_FLAG_CAPS_WORD |
                                KSLS_FLAG_OVERLAY_ARMED | KSLS_FLAG_MACRO_PLAYING);
    if (positions_format) {
        flags |= KSLS_FLAG_MATRIX_POSITIONS;
    }
    uint8_t def = s->default_layer & 15u;
    uint16_t mask = s->layer_mask | (uint16_t)(1u << def);
    out[0] = KSLS_VERSION;
    out[1] = s->active_layer;
    out[2] = def;
    out[3] = (uint8_t)(mask & 0xffu);
    out[4] = (uint8_t)(mask >> 8);
    out[5] = s->modifiers;
    out[7] = s->computer;
    uint8_t flags2 = s->flags2 & (KSLS_FLAG2_MACRO_RECORDING | KSLS_FLAG2_KEY_OVERRIDES_OFF);
    if (unlocked) {
        uint8_t n = s->matrix_len;
        if (n > KSLS_MAX_MATRIX_BYTES) {
            n = KSLS_MAX_MATRIX_BYTES;
        }
        flags |= KSLS_FLAG_MATRIX_UNLOCKED;
        out[8] = n;
        if (n) {
            memcpy(out + 9, s->matrix, n);
        }
        if (s->leader_active) {
            uint8_t lc = s->leader_count <= 5u ? s->leader_count : 5u;
            flags2 |= KSLS_FLAG2_LEADER_ACTIVE |
                      (uint8_t)((lc << KSLS_FLAG2_LEADER_COUNT_SHIFT) & KSLS_FLAG2_LEADER_COUNT_MASK);
            out[21] = (uint8_t)(s->leader_match_mask & 0xffu);
            out[22] = (uint8_t)((s->leader_match_mask >> 8) & 0xffu);
            out[23] = (uint8_t)((s->leader_match_mask >> 16) & 0xffu);
            out[24] = (uint8_t)((s->leader_match_mask >> 24) & 0xffu);
        } else {
            uint8_t res = s->leader_result <= KSLS_LEADER_RESULT_CANCELLED ? s->leader_result : KSLS_LEADER_RESULT_NONE;
            flags2 |= (uint8_t)((res << KSLS_FLAG2_LEADER_RESULT_SHIFT) & KSLS_FLAG2_LEADER_RESULT_MASK);
            out[21] = (uint8_t)(s->last_repeat_code & 0xffu);
            out[22] = (uint8_t)(s->last_repeat_code >> 8);
            out[23] = s->last_repeat_mods;
            out[24] = (res == KSLS_LEADER_RESULT_MATCHED && s->leader_result_index < 32u)
                          ? (uint8_t)(s->leader_result_index + 1u)
                          : 0u;
        }
    }
    out[6] = flags;
    out[19] = s->toggle_seq;
    out[20] = flags2;
}
