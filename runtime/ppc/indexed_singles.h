// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ppc.h"
#if defined(__SSE4_1__)
#include <immintrin.h>
#endif

namespace ppc {
// Two arbitrary RAM addresses, not necessarily adjacent, ordered or aligned.
// A rejection leaves both destinations untouched. The emitter then executes
// each original load in order, with any intervening integer instructions.
S4_HOT bool indexed_singles(Context& c, const uint8_t* m, uint32_t a, uint32_t b,
                            unsigned d, unsigned e) {
#if defined(__SSE4_1__)
  if (!S4_LIKELY(a <= RAM_SIZE - 4 && b <= RAM_SIZE - 4)) return false;
  int32_t x, y;
  std::memcpy(&x, m + a, 4);
  std::memcpy(&y, m + b, 4);
  const __m128i words = _mm_shuffle_epi8(_mm_set_epi32(0, 0, y, x),
    _mm_set_epi8(-1,-1,-1,-1,-1,-1,-1,-1, 4,5,6,7, 0,1,2,3));
  // Signed zero and normal binary32 values widen exactly. Keep subnormals
  // (including ambient DAZ and traps), infinities and all NaN payloads on
  // the original path. The upper lanes are zero.
  const __m128i mag = _mm_and_si128(words, _mm_set1_epi32(0x7fffffff));
  const __m128i zero = _mm_setzero_si128();
  const __m128i tiny = _mm_and_si128(_mm_cmpgt_epi32(mag, zero),
                                    _mm_cmpgt_epi32(_mm_set1_epi32(0x00800000), mag));
  const __m128i bad = _mm_or_si128(tiny, _mm_cmpgt_epi32(mag, _mm_set1_epi32(0x7f7fffff)));
  if (!S4_LIKELY(_mm_testz_si128(bad, bad))) return false;
  const __m128d pair = _mm_cvtps_pd(_mm_castsi128_ps(words));
  c.f[d].ps0 = c.f[d].ps1 = _mm_cvtsd_f64(pair);
  c.f[e].ps0 = c.f[e].ps1 = _mm_cvtsd_f64(_mm_unpackhi_pd(pair, pair));
  return true;
#else
  (void)c; (void)m; (void)a; (void)b; (void)d; (void)e;
  return false;
#endif
}
} // namespace ppc
