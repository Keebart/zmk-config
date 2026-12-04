#pragma once
#include <stdbool.h>
#include <stdint.h>

#define KS_ONESHOT_HELD 8

struct ks_oneshot_slot {
    unsigned pos;
    uint8_t mods;
    int64_t press_time;
    bool active;
    bool promoted;
};

struct ks_oneshot_state {
    uint8_t oneshot_mods;
    uint8_t locked_mods;
    uint8_t real_mods;
    int64_t oneshot_time;
    uint8_t last_mods;
    uint8_t tap_count;
    int64_t last_release_time;
    struct ks_oneshot_slot held[KS_ONESHOT_HELD];
};

struct ks_oneshot_io {
    void *context;
    void (*register_mods)(void *ctx, uint8_t mods);
    void (*unregister_mods)(void *ctx, uint8_t mods);
    void (*changed)(void *ctx);
};

static inline bool ks_oneshot_is_code(uint16_t code) {
    return code >= 0x52a0u && code <= 0x52bfu && (code & 0x0fu) != 0;
}

static inline uint8_t ks_oneshot_code_mods(uint16_t code) {
    uint8_t mods = (uint8_t)(code & 0x0fu);
    return (code & 0x10u) ? (uint8_t)(mods << 4) : mods;
}

void ks_oneshot_event(struct ks_oneshot_state *s, unsigned pos, uint16_t code, bool down,
                      int64_t now, uint16_t hold_term, uint16_t timeout, uint8_t tap_toggle,
                      const struct ks_oneshot_io *io);
void ks_oneshot_before_key(struct ks_oneshot_state *s, uint16_t code, bool down,
                           const struct ks_oneshot_io *io);
void ks_oneshot_tick(struct ks_oneshot_state *s, int64_t now, uint16_t hold_term,
                     uint16_t timeout, const struct ks_oneshot_io *io);
int64_t ks_oneshot_deadline(const struct ks_oneshot_state *s, uint16_t hold_term,
                            uint16_t timeout);
uint8_t ks_oneshot_mods(struct ks_oneshot_state *s, int64_t now, uint16_t timeout,
                        const struct ks_oneshot_io *io);
uint8_t ks_oneshot_locked_mods(const struct ks_oneshot_state *s);
uint8_t ks_oneshot_take(struct ks_oneshot_state *s, int64_t now, uint16_t timeout,
                        const struct ks_oneshot_io *io);
void ks_oneshot_set(struct ks_oneshot_state *s, uint8_t mods, int64_t now,
                    const struct ks_oneshot_io *io);
void ks_oneshot_clear(struct ks_oneshot_state *s, const struct ks_oneshot_io *io);
void ks_oneshot_cancel(struct ks_oneshot_state *s, const struct ks_oneshot_io *io);
