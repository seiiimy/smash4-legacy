// SPDX-License-Identifier: GPL-2.0-or-later
// Scalar D-form store runs with a common base and no intervening observers.
#pragma once
#include "ppc.h"
#include <type_traits>

namespace ppc {
template<uint32_t Offset, class T> struct StoreField {
  static_assert(std::is_same_v<T, uint8_t> || std::is_same_v<T, uint16_t> ||
                std::is_same_v<T, uint32_t> || std::is_same_v<T, uint64_t>);
  static_assert(Offset <= (1u << PAGE_SHIFT) - sizeof(T));
  static constexpr uint32_t offset = Offset;
  static constexpr uint32_t end = Offset + sizeof(T);
  T value;

  S4_HOT void direct(uint8_t* start) const {
    const T raw = swapped(value);
    std::memcpy(start + Offset, &raw, sizeof raw);
  }
  S4_HOT void scalar(Context& c, uint8_t* m, uint32_t low) const {
    store<T>(c, m, low + Offset, value);
  }
};
template<uint32_t Offset, class T> S4_HOT StoreField<Offset, T> store_field(T value) {
  return {value};
}

// Values come only from registers, distinct from the RAM and dirty map.
// A region access or a wrap anywhere in the span requires ordered fallback,
// including earlier writes and page markers before a possible fault.
template<class... Fields>
S4_HOT void store_group(Context& c, uint8_t* m, uint32_t low, Fields... fields) {
  static_assert(sizeof...(Fields) >= 2 && sizeof...(Fields) <= 8);
  static_assert(((Fields::offset == 0) || ...));
  constexpr uint32_t span = [] {
    uint32_t n = 0;
    ((n = n < Fields::end ? Fields::end : n), ...);
    return n;
  }();
  if (S4_LIKELY(low <= RAM_SIZE - span)) {
    (fields.direct(m + low), ...);  // comma preserves order even on overlap
    // Both endpoints are written and the inclusive interval fits in a
    // page's worth of bytes. No intermediate page can be skipped.
    g_dirty[low >> PAGE_SHIFT] = 1;
    if constexpr (span > 1) g_dirty[(low + span - 1) >> PAGE_SHIFT] = 1;
    return;
  }
  (fields.scalar(c, m, low), ...);
}
} // namespace ppc
