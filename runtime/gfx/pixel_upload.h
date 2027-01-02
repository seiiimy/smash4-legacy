// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace gfx {
// Non-overlapping CPU color slots and mapped staging bytes. Take the first
// bytes of each slot in memory order. No destination alignment is required.
inline void pack_color_upload(uint8_t* dst, const uint64_t* pixels, std::size_t count, unsigned each) {
  if (each == 4) {
    // A constant copy width permits vectorization across consecutive slots.
    for (std::size_t k = 0; k < count; ++k) std::memcpy(dst + k * 4, pixels + k, 4);
  } else {
    for (std::size_t k = 0; k < count; ++k) std::memcpy(dst + k * each, pixels + k, each);
  }
}
}  // namespace gfx
