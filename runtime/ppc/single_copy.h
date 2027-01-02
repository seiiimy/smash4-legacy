// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ppc.h"
#if defined(__SSE2__)
#include <xmmintrin.h>
#endif

namespace ppc {
// A complete lfsu/addi/cmplwi/stfsu/blt loop. Register roles and the sole
// entry are checked by the emitter. Reject before writing any state.
template<uint32_t Count>
S4_HOT bool single_copy(Context& c, uint8_t* m, uint32_t& source, uint32_t& dest,
                        uint32_t& index, FPR& last) {
  static_assert(Count >= 4 && Count <= 64);
  constexpr uint32_t bytes = 4 * Count;
  if (index || c.so > 1 || (c.backedges & 1023u) > 1024u - Count ||
      &source == &dest || &index == &source || &index == &dest ||
      source > UINT32_MAX - 4 || dest > UINT32_MAX - 4) return false;

  const uint32_t src = source + 4, dst = dest + 4;
  if ((src < dst ? dst-src : src-dst) < bytes) return false;
  // Only linear RAM and a single locked-cache bank are ordinary byte
  // ranges. MEM1 counts individual writes. Leave it and all other regions
  // on the original path, including partial effects before any fault.
  auto plain = [](uint32_t at) {
    constexpr uint32_t size = 4 * Count;
    const uint32_t off = at - LC_BASE;
    return at <= RAM_SIZE - size ||
           (off < 3 * LC_STEP && off % LC_STEP <= LC_SIZE - size);
  };
  if (!plain(src) || !plain(dst) || ((src >= RAM_SIZE || dst >= RAM_SIZE) && m != g_memory))
    return false;
  const uint8_t* in = src < RAM_SIZE ? m + src : region(src, bytes, false);
  if (!in) return false;

#if defined(__SSE2__)
  // For binary32 loaded then stored unchanged, to_single(from_single(v))
  // reconstructs v, including both NaN encodings. Binary32 subnormals
  // widen exactly to normal doubles. Retain the ordinary path on CPUs
  // configured to treat them as zeros or trap on denormal input.
  constexpr unsigned daz = 1u << 6, mask_denormal = 1u << 8;
  if ((_mm_getcsr() & (daz | mask_denormal)) != mask_denormal) return false;
#else
  // A widened normal or signed zero round-trips bit for bit. Keep even
  // signaling NaNs, infinities and subnormals entirely on the scalar path.
  // Test the exponent and fraction directly in the stored byte order.
  constexpr uint32_t exp = __builtin_bswap32(0x7f800000u);
  constexpr uint32_t frac = __builtin_bswap32(0x007fffffu);
  unsigned exceptional = 0;
  for (unsigned i = 0; i < Count; ++i) {
    uint32_t x;
    std::memcpy(&x, in + 4*i, 4);
    const uint32_t e = x & exp;
    exceptional |= unsigned(e == exp) | (unsigned(!e) & unsigned((x & frac) != 0));
  }
  if (exceptional) return false;
#endif

  uint8_t* out = dst < RAM_SIZE ? m + dst : region(dst, bytes, true);
  if (!out) return false;
  uint32_t tail;
  std::memcpy(&tail, in + bytes - 4, 4);
  std::memcpy(out, in, bytes);
  if (dst < RAM_SIZE) {
    // At most 256 contiguous bytes span one or two pages.
    g_dirty[dst >> PAGE_SHIFT] = g_dirty[(dst + bytes - 1) >> PAGE_SHIFT] = 1;
  }
  last.ps0 = last.ps1 = from_single(swapped(tail));
  source += bytes;
  dest += bytes;
  index = Count;
  cr_set_u(c, 0, index, Count);
  c.backedges += Count - 1;
  return true;
}
} // namespace ppc
