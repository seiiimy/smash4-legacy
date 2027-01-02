// SPDX-License-Identifier: GPL-2.0-or-later
// Integer two-tap predictor on signed four-bit residuals. All offsets in bytes.
#pragma once
#include <cstdint>

namespace block14 {
struct Layout {
    uint32_t input, scratch, coefficients, history, output;
};
struct Tail {
    uint32_t first_product, scaled, last, previous, carry;
    bool operator==(const Tail&) const = default;
};
// Inclusive address bounds are checked before intervals are added.
inline bool admissible(Layout v, uint32_t bytes, uint32_t edges) {
    if (bytes < 28 || (edges & 1023u) > 991u) return false;
    const uint32_t starts[] = {v.input, v.scratch, v.coefficients, v.history, v.output};
    constexpr uint32_t sizes[] = {7,28,4,4,28};
    for (int i=0; i<5; ++i) {
        if (starts[i] > bytes - sizes[i]) return false;
        for (int j=0; j<i; ++j)
            if (starts[i] < starts[j]+sizes[j] && starts[j] < starts[i]+sizes[i]) return false;
    }
    return true;
}

// Only plain RAM with no observers inside the block. The caller is responsible
// for the ordinary fallback, including any poll or fault. Writes remain ordered.
template<class Memory>
inline bool run(Memory& mem, Layout v, uint32_t bytes, uint32_t edges, uint32_t gain, Tail& tail) {
    if (!admissible(v,bytes,edges)) return false;
    uint32_t residual[14];
    for (unsigned i=0; i<7; ++i) {
        uint32_t a = mem.byte(v.input+i);
        residual[2*i] = a >> 4;
        residual[2*i+1] = a & 15u;
        mem.put(v.scratch+4*i, residual[2*i]);
        mem.put(v.scratch+4*i+2, residual[2*i+1]);
    }
    for (unsigned i=0; i<14; ++i) {
        if (residual[i] >= 8) {
            residual[i] -= 16;
            mem.put(v.scratch+2*i, residual[i]);
        }
    }
    uint32_t prev = mem.signed_word(v.history);
    uint32_t older = mem.signed_word(v.history+2);
    const uint32_t a = mem.signed_word(v.coefficients);
    const uint32_t b = mem.signed_word(v.coefficients+2);
    for (unsigned i=0; i<14; ++i) {
        // All products and sums wrap at 32 bits before arithmetic shift.
        uint32_t p = prev*a, scaled = gain*residual[i];
        uint32_t bits = p + older*b + (scaled << 11) + 1024u;
        int32_t shifted = static_cast<int32_t>(bits) >> 11;
        uint32_t y = static_cast<uint32_t>(shifted > 32767 ? 32767 :
                                          shifted < -32768 ? -32768 : shifted);
        mem.put(v.output+2*i, y);
        mem.put(v.history, y);
        mem.put(v.history+2, prev);
        if (i == 13) tail = {p, scaled, y, prev, uint32_t(shifted < 0 && (bits & 2047u))};
        older = prev;
        prev = y;
    }
    return true;
}
}  // namespace block14
