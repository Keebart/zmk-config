/* Turn a portrait preset picture into panel lines, 1 bit per pixel, without LVGL.
 * Freestanding C11, no OS headers, so it can be tested on a PC.
 */
#ifndef KEEBART_STUDIO_MIP_DIRECT_H
#define KEEBART_STUDIO_MIP_DIRECT_H

#include "mip_preset.h"
#include <stdbool.h>

#define KSM_LINES 68u
#define KSM_LINE_BYTES 20u
_Static_assert(KSM_WIDTH == KSM_LINES && KSM_HEIGHT == KSM_LINE_BYTES * 8u,
               "The last four-pixel tile requires a 68x160 portrait frame");

/* 8 pixels of one picture row from column px on. Beyond the right edge they are 0. */
static inline uint8_t ksm_eight(const uint8_t *fb, unsigned py, unsigned px) {
    unsigned at = py * KSM_WIDTH + px;
    unsigned v = fb[at >> 3];
    if ((at >> 3) + 1u < KSM_FB_BYTES) {
        v |= (unsigned)fb[(at >> 3) + 1u] << 8;
    }
    v >>= at & 7u;
    return (uint8_t)(px + 8u > KSM_WIDTH ? v & 15u : v);
}

/* The same pixels that LVGL would send: in dark mode, lit pixels are 1 (silver), else 0 (ink). */
static inline void ksm_to_lines(const uint8_t fb[KSM_FB_BYTES], uint8_t out[KSM_LINES][KSM_LINE_BYTES],
                                bool dark, bool rotate_180) {
    for (unsigned b = 0; b < KSM_LINE_BYTES; b++) {
        for (unsigned px = 0; px < KSM_WIDTH; px += 8u) {
            uint32_t lo = 0, hi = 0, t;
            for (unsigned i = 0; i < 4u; i++) {
                unsigned a = b * 8u + i;
                lo |= (uint32_t)ksm_eight(fb, rotate_180 ? a : KSM_HEIGHT - 1u - a, px) << (i * 8u);
                hi |= (uint32_t)ksm_eight(fb, rotate_180 ? a + 4u : KSM_HEIGHT - 5u - a, px) << (i * 8u);
            }
            /* Transpose an 8x8 tile. Exchange individual bits, pairs and then
             * nibbles between the two 32-bit halves, without unaligned loads. */
            t = (lo ^ (lo >> 7)) & 0x00AA00AAu;
            lo ^= t ^ (t << 7);
            t = (hi ^ (hi >> 7)) & 0x00AA00AAu;
            hi ^= t ^ (t << 7);
            t = (lo ^ (lo >> 14)) & 0x0000CCCCu;
            lo ^= t ^ (t << 14);
            t = (hi ^ (hi >> 14)) & 0x0000CCCCu;
            hi ^= t ^ (t << 14);
            t = (lo & 0x0F0F0F0Fu) | ((hi & 0x0F0F0F0Fu) << 4);
            hi = ((lo >> 4) & 0x0F0F0F0Fu) | (hi & 0xF0F0F0F0u);
            lo = t;
            for (unsigned i = 0; i < 8u && px + i < KSM_WIDTH; i++) {
                uint8_t v = (uint8_t)((i < 4u ? lo : hi) >> ((i & 3u) * 8u));
                out[rotate_180 ? KSM_LINES - 1u - px - i : px + i][b] = dark ? v : (uint8_t)~v;
            }
        }
    }
}

#endif
