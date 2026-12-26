#pragma once
#include <stdint.h>

// One-based row-major index on a fixed 12 x 5 grid. Zero means no switch.
// Right-hand matrix columns run from the outside in. Compact layouts leave
// the outer columns empty. Extra inner switches share the nearest column.
static inline uint8_t ksh_display_matrix(uint16_t model, unsigned row, unsigned col) {
    unsigned half = model == 5 ? 5 : 4;
    if (row >= 2 * half || col >= (model == 4 ? 7u : 6u)) return 0;
    unsigned y = row % half + (5 - half);
    if (y == 4) {
        if (model == 5) {
            // Five thumbs and an encoder push above the inner thumb.
            if (col == 5) y = 3;
            else col++;
        } else if (col < 3 || col > 5) return 0;
    }
    if (col == 6) {
        if (y > 2) return 0;
        col = 5;
    }
    return (uint8_t)(1 + 12 * y + (row < half ? col : 11 - col));
}

// ZMK positions follow the physical transform, from left to right per row.
// Convert to the same matrix cells used by Studio and wired keyboards.
static inline uint8_t ksh_display_zmk(uint16_t model, unsigned pos) {
    unsigned width, rows, thumbs;
    switch (model) {
    case 0x0304: width = 7; rows = 4; thumbs = 3; break;
    case 0x0305: width = 6; rows = 5; thumbs = 5; break;
    case 0x0306: width = 6; rows = 4; thumbs = 3; break;
    default: return 0;
    }
    unsigned row = 0;
    for (; row < rows - 1; row++) {
        unsigned n = (width == 7 && row < 2) || (rows == 5 && row == 3) ? 7 : 6;
        if (pos < 2 * n) {
            unsigned col = pos < n ? pos : 2 * n - 1 - pos;
            if (rows == 5 && col == 6) { row = 4; col = 5; }
            return ksh_display_matrix(model & 0xff, row + (pos < n ? 0 : rows), col);
        }
        pos -= 2 * n;
    }
    if (pos >= 2 * thumbs) return 0;
    unsigned col = pos < thumbs ? pos : 2 * thumbs - 1 - pos;
    return ksh_display_matrix(model & 0xff, row + (pos < thumbs ? 0 : rows), col + (thumbs == 3 ? 3 : 0));
}

static inline void ksh_display_unpack(uint8_t position, uint8_t *column, uint8_t *row) {
    if (!position || position > 60) {
        *column = *row = UINT8_MAX;
        return;
    }
    *column = (position - 1) % 12;
    *row = (position - 1) / 12;
}
