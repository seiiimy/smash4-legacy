// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ppc.h"

namespace ppc {
namespace detail {
template<bool Direct, uint32_t Bytes, uint32_t First, uint32_t End>
struct MemoryRun {
  Context& c;
  uint8_t* m;
  uint32_t start;

  template<class T, uint32_t Offset> S4_HOT T read() const {
    static_assert(Offset < Bytes && sizeof(T) <= Bytes - Offset);
    const uint32_t at = start + Offset;
    if constexpr (!Direct) return load<T>(c, m, at);
    T raw;
    std::memcpy(&raw, m + at, sizeof raw);
    return swapped(raw);
  }
  template<class T, uint32_t Offset> S4_HOT void write(T v) const {
    static_assert(Offset >= First && Offset < End && sizeof(T) <= End - Offset);
    const uint32_t at = start + Offset;
    if constexpr (!Direct) return store<T>(c, m, at, v);
    const T raw = swapped(v);
    std::memcpy(m + at, &raw, sizeof raw);
  }
};
} // namespace detail

// The emitter supplies the exact written endpoints, or [0,0) for reads only.
// The body is straight-line, uses a single unchanged effective-address base,
// and has no calls, scheduler polls, traps or entry points. Each access still
// executes in source order. An overlapping load can see an earlier store.
template<uint32_t Bytes, uint32_t First, uint32_t End, class Body>
S4_HOT void memory_run(Context& c, uint8_t* m, uint32_t start, Body body) {
  static_assert(Bytes && Bytes <= (1u << PAGE_SHIFT));
  static_assert((!First && !End) || (First < End && End <= Bytes));
  if (S4_LIKELY(start <= RAM_SIZE - Bytes)) {
    body(detail::MemoryRun<true, Bytes, First, End>{c, m, start});
    if constexpr (End) {
      // The span fits within two consecutive pages; no holes between marks.
      g_dirty[(start + First) >> PAGE_SHIFT] = 1;
      if constexpr (End-First > 1) g_dirty[(start + End - 1) >> PAGE_SHIFT] = 1;
    }
  } else {
    // Keep mapped writes, wrapping arithmetic and every effect before a fault.
    body(detail::MemoryRun<false, Bytes, First, End>{c, m, start});
  }
}
} // namespace ppc
