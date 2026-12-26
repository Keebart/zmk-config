/* Event-driven split-BLE display status snapshot (dongle central -> left peripheral).
 * Freestanding C11 with zero Zephyr/OS dependencies so firmware and host fixtures
 * compile the exact same framing and CRC validation.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// v3 adds the latest physical position and a little-endian press counter.
#define KS_DISPLAY_SYNC_SIZE 77u
#define KS_DISPLAY_SYNC_TEXT_LEN 12u

struct ks_display_sync_state {
    uint8_t transport;          /* 0 = USB, 1 = BLE */
    uint8_t active_profile;     /* 0..4 */
    uint8_t profiles_bonded;    /* 5-bit mask (bits 0..4) */
    uint8_t profiles_connected; /* 5-bit mask (bits 0..4) */
    uint8_t layer;              /* 0..15 */
    uint8_t mods;               /* KSM_MOD_* bitmask (bits 0..3) */
    uint8_t locks;              /* KSM_LOCK_* bitmask (bits 0..3) */
    uint8_t wpm;                /* 0..255 */
    char layer_name[KS_DISPLAY_SYNC_TEXT_LEN + 1u];
    char last_key[KS_DISPLAY_SYNC_TEXT_LEN + 1u];
    uint8_t computer, computer_count;
    char computer_name[33];
    uint8_t position;
    uint32_t key_press_count;
};

static inline uint16_t ks_display_sync_crc(const uint8_t *data, size_t len) {
    uint16_t crc = 0xffffu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (unsigned bit = 0; bit < 8u; bit++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static inline void ks_display_sync_pack_ascii(uint8_t *dst, const char *src, size_t max_len) {
    memset(dst, 0, max_len);
    if (!src) {
        return;
    }
    for (size_t i = 0; i < max_len && src[i] != '\0'; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[i] = (c >= 32u && c <= 126u) ? c : (uint8_t)' ';
    }
}

static inline void ks_display_sync_unpack_ascii(char *dst, const uint8_t *src, size_t max_len) {
    size_t i = 0;
    for (; i < max_len && src[i] != 0u; i++) {
        uint8_t c = src[i];
        dst[i] = (c >= 32u && c <= 126u) ? (char)c : ' ';
    }
    dst[i] = '\0';
}

static inline void ks_display_sync_encode(const struct ks_display_sync_state *s,
                                          uint8_t out[KS_DISPLAY_SYNC_SIZE]) {
    memset(out, 0, KS_DISPLAY_SYNC_SIZE);
    out[0] = (uint8_t)'D';
    out[1] = (uint8_t)'S';
    out[2] = 3u;
    out[3] = KS_DISPLAY_SYNC_SIZE - 6u;
    if (s) {
        out[4] = s->transport <= 1u ? s->transport : 1u;
        out[5] = s->active_profile < 5u ? s->active_profile : 0u;
        out[6] = (uint8_t)(s->profiles_bonded & 0x1fu);
        out[7] = (uint8_t)(s->profiles_connected & 0x1fu);
        out[8] = (uint8_t)(s->layer & 0x0fu);
        out[9] = (uint8_t)(s->mods & 0x0fu);
        out[10] = (uint8_t)(s->locks & 0x0fu);
        out[11] = s->wpm;
        ks_display_sync_pack_ascii(out + 12u, s->layer_name, KS_DISPLAY_SYNC_TEXT_LEN);
        ks_display_sync_pack_ascii(out + 24u, s->last_key, KS_DISPLAY_SYNC_TEXT_LEN);
        out[70] = s->position <= 60 ? s->position : 0;
        for (unsigned i = 0; i < 4; i++) out[71 + i] = (uint8_t)(s->key_press_count >> (8 * i));
        if (s->computer && s->computer <= s->computer_count && s->computer_count <= 6u) {
            out[36] = s->computer;
            out[37] = s->computer_count;
            ks_display_sync_pack_ascii(out + 38u, s->computer_name, 32u);
        }
    }
    uint16_t crc = ks_display_sync_crc(out, KS_DISPLAY_SYNC_SIZE - 2u);
    out[KS_DISPLAY_SYNC_SIZE - 2u] = (uint8_t)(crc & 0xffu);
    out[KS_DISPLAY_SYNC_SIZE - 1u] = (uint8_t)(crc >> 8);
}

static inline bool ks_display_sync_decode(const uint8_t *pkt, unsigned len,
                                          struct ks_display_sync_state *out) {
    if (!pkt || !out || len != KS_DISPLAY_SYNC_SIZE) {
        return false;
    }
    if (pkt[0] != (uint8_t)'D' || pkt[1] != (uint8_t)'S' || pkt[2] != 3u || pkt[3] != KS_DISPLAY_SYNC_SIZE - 6u) {
        return false;
    }
    uint16_t expected = (uint16_t)pkt[len - 2u] | ((uint16_t)pkt[len - 1u] << 8);
    if (ks_display_sync_crc(pkt, len - 2u) != expected) {
        return false;
    }
    if (pkt[70] > 60 || pkt[4] > 1u || pkt[5] >= 5u || pkt[36] > pkt[37] || pkt[37] > 6u || (!pkt[36] && pkt[37])) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->transport = pkt[4];
    out->active_profile = pkt[5];
    out->profiles_bonded = (uint8_t)(pkt[6] & 0x1fu);
    out->profiles_connected = (uint8_t)(pkt[7] & 0x1fu);
    out->layer = (uint8_t)(pkt[8] & 0x0fu);
    out->mods = (uint8_t)(pkt[9] & 0x0fu);
    out->locks = (uint8_t)(pkt[10] & 0x0fu);
    out->wpm = pkt[11];
    out->position = pkt[70];
    for (unsigned i = 0; i < 4; i++) out->key_press_count |= (uint32_t)pkt[71 + i] << (8 * i);
    out->computer = pkt[36];
    out->computer_count = pkt[37];
    if (out->computer) ks_display_sync_unpack_ascii(out->computer_name, pkt + 38u, 32u);
    ks_display_sync_unpack_ascii(out->layer_name, pkt + 12u, KS_DISPLAY_SYNC_TEXT_LEN);
    ks_display_sync_unpack_ascii(out->last_key, pkt + 24u, KS_DISPLAY_SYNC_TEXT_LEN);
    return true;
}
