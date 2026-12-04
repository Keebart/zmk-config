#include "oneshot.h"
#include <limits.h>
#include <string.h>

static void notify(const struct ks_oneshot_io *io) {
    if (io && io->changed)
        io->changed(io->context);
}

static uint8_t desired_real_mods(const struct ks_oneshot_state *s) {
    uint8_t mods = s->locked_mods;
    for (unsigned i = 0; i < KS_ONESHOT_HELD; i++) {
        if (s->held[i].active && s->held[i].promoted)
            mods |= s->held[i].mods;
    }
    return mods;
}

static bool sync_real_mods(struct ks_oneshot_state *s, const struct ks_oneshot_io *io) {
    uint8_t next = desired_real_mods(s);
    if (next == s->real_mods)
        return false;
    uint8_t added = (uint8_t)(next & ~s->real_mods);
    uint8_t removed = (uint8_t)(s->real_mods & ~next);
    s->real_mods = next;
    if (added && io && io->register_mods)
        io->register_mods(io->context, added);
    if (removed && io && io->unregister_mods)
        io->unregister_mods(io->context, removed);
    return true;
}

static bool expire_oneshot(struct ks_oneshot_state *s, int64_t now, uint16_t timeout) {
    if (s->oneshot_mods && timeout > 0 && now - s->oneshot_time >= (int64_t)timeout) {
        s->oneshot_mods = 0;
        s->oneshot_time = 0;
        return true;
    }
    return false;
}

static struct ks_oneshot_slot *find_slot(struct ks_oneshot_state *s, unsigned pos, uint8_t mods) {
    for (unsigned i = 0; i < KS_ONESHOT_HELD; i++) {
        if (s->held[i].active && s->held[i].pos == pos)
            return &s->held[i];
    }
    for (unsigned i = 0; i < KS_ONESHOT_HELD; i++) {
        if (s->held[i].active && s->held[i].mods == mods)
            return &s->held[i];
    }
    return NULL;
}

void ks_oneshot_event(struct ks_oneshot_state *s, unsigned pos, uint16_t code, bool down,
                      int64_t now, uint16_t hold_term, uint16_t timeout, uint8_t tap_toggle,
                      const struct ks_oneshot_io *io) {
    if (!ks_oneshot_is_code(code))
        return;
    uint8_t mods = ks_oneshot_code_mods(code);
    bool dirty = expire_oneshot(s, now, timeout);
    if (down) {
        struct ks_oneshot_slot *slot = NULL;
        for (unsigned i = 0; i < KS_ONESHOT_HELD; i++) {
            if (s->held[i].active && s->held[i].pos == pos) {
                slot = &s->held[i];
                break;
            }
            if (!s->held[i].active && !slot)
                slot = &s->held[i];
        }
        if (slot) {
            *slot = (struct ks_oneshot_slot){
                .pos = pos,
                .mods = mods,
                .press_time = now,
                .active = true,
                .promoted = false,
            };
        }
        if (dirty)
            notify(io);
        return;
    }

    struct ks_oneshot_slot *slot = find_slot(s, pos, mods);
    if (!slot) {
        if (dirty)
            notify(io);
        return;
    }
    int64_t press_time = slot->press_time;
    bool was_hold = slot->promoted || (hold_term > 0 && now - press_time >= (int64_t)hold_term);
    memset(slot, 0, sizeof(*slot));

    if (was_hold) {
        if (s->oneshot_mods & mods) {
            s->oneshot_mods &= (uint8_t)~mods;
            if (!s->oneshot_mods)
                s->oneshot_time = 0;
            dirty = true;
        }
        if (s->locked_mods & mods) {
            s->locked_mods &= (uint8_t)~mods;
            dirty = true;
        }
        s->last_mods = 0;
        s->tap_count = 0;
        dirty |= sync_real_mods(s, io);
        if (dirty)
            notify(io);
        return;
    }

    if (tap_toggle > 1 && (s->locked_mods & mods)) {
        s->locked_mods &= (uint8_t)~mods;
        s->oneshot_mods &= (uint8_t)~mods;
        if (!s->oneshot_mods)
            s->oneshot_time = 0;
        s->last_mods = 0;
        s->tap_count = 0;
        sync_real_mods(s, io);
        notify(io);
        return;
    }

    if (s->last_mods == mods && hold_term > 0 &&
        press_time - s->last_release_time < (int64_t)hold_term) {
        if (s->tap_count < 255)
            s->tap_count++;
    } else {
        s->tap_count = 1;
    }
    s->last_mods = mods;
    s->last_release_time = now;

    if (tap_toggle > 1 && s->tap_count >= tap_toggle) {
        s->oneshot_mods &= (uint8_t)~mods;
        if (!s->oneshot_mods)
            s->oneshot_time = 0;
        s->locked_mods |= mods;
        s->last_mods = 0;
        s->tap_count = 0;
        sync_real_mods(s, io);
        notify(io);
        return;
    }

    s->oneshot_mods |= mods;
    s->oneshot_time = now;
    notify(io);
}

void ks_oneshot_before_key(struct ks_oneshot_state *s, uint16_t code, bool down,
                           const struct ks_oneshot_io *io) {
    if (!down || ks_oneshot_is_code(code))
        return;
    s->last_mods = 0;
    s->tap_count = 0;
    bool promoted = false;
    for (unsigned i = 0; i < KS_ONESHOT_HELD; i++) {
        if (s->held[i].active && !s->held[i].promoted) {
            s->held[i].promoted = true;
            promoted = true;
        }
    }
    if (promoted && sync_real_mods(s, io))
        notify(io);
}

void ks_oneshot_tick(struct ks_oneshot_state *s, int64_t now, uint16_t hold_term,
                     uint16_t timeout, const struct ks_oneshot_io *io) {
    bool dirty = false;
    if (hold_term > 0) {
        for (unsigned i = 0; i < KS_ONESHOT_HELD; i++) {
            if (s->held[i].active && !s->held[i].promoted &&
                now - s->held[i].press_time >= (int64_t)hold_term) {
                s->held[i].promoted = true;
            }
        }
        dirty |= sync_real_mods(s, io);
    }
    dirty |= expire_oneshot(s, now, timeout);
    if (dirty)
        notify(io);
}

int64_t ks_oneshot_deadline(const struct ks_oneshot_state *s, uint16_t hold_term,
                            uint16_t timeout) {
    int64_t due = INT64_MAX;
    if (hold_term > 0) {
        for (unsigned i = 0; i < KS_ONESHOT_HELD; i++) {
            if (s->held[i].active && !s->held[i].promoted) {
                int64_t at = s->held[i].press_time + (int64_t)hold_term;
                if (at < due)
                    due = at;
            }
        }
    }
    if (s->oneshot_mods && timeout > 0) {
        int64_t at = s->oneshot_time + (int64_t)timeout;
        if (at < due)
            due = at;
    }
    return due;
}

uint8_t ks_oneshot_mods(struct ks_oneshot_state *s, int64_t now, uint16_t timeout,
                        const struct ks_oneshot_io *io) {
    if (expire_oneshot(s, now, timeout))
        notify(io);
    return s->oneshot_mods;
}

uint8_t ks_oneshot_locked_mods(const struct ks_oneshot_state *s) {
    return s->locked_mods;
}

uint8_t ks_oneshot_take(struct ks_oneshot_state *s, int64_t now, uint16_t timeout,
                        const struct ks_oneshot_io *io) {
    uint8_t mods = ks_oneshot_mods(s, now, timeout, io);
    if (mods) {
        s->oneshot_mods = 0;
        s->oneshot_time = 0;
        notify(io);
    }
    return mods;
}

void ks_oneshot_set(struct ks_oneshot_state *s, uint8_t mods, int64_t now,
                    const struct ks_oneshot_io *io) {
    if (s->oneshot_mods != mods) {
        s->oneshot_mods = mods;
        s->oneshot_time = mods ? now : 0;
        notify(io);
    }
}

void ks_oneshot_clear(struct ks_oneshot_state *s, const struct ks_oneshot_io *io) {
    if (s->oneshot_mods) {
        s->oneshot_mods = 0;
        s->oneshot_time = 0;
        notify(io);
    }
}

void ks_oneshot_cancel(struct ks_oneshot_state *s, const struct ks_oneshot_io *io) {
    bool had_oneshot = s->oneshot_mods != 0;
    s->oneshot_mods = 0;
    s->oneshot_time = 0;
    s->locked_mods = 0;
    s->last_mods = 0;
    s->tap_count = 0;
    s->last_release_time = 0;
    memset(s->held, 0, sizeof(s->held));
    bool dirty = sync_real_mods(s, io) || had_oneshot;
    if (dirty)
        notify(io);
}
