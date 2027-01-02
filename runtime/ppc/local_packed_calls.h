// SPDX-License-Identifier: GPL-2.0-or-later
// Included only in opted-in generated units. The runtime retains its
// ordinary six-argument ABI, including all quantization and fault behavior.
#pragma once
#include "ppc.h"
#if defined(__AVX2__) && !defined(__FAST_MATH__)
#include <immintrin.h>
#endif

namespace ppc {
S4_HOT void local_pair_load(Context& c, uint8_t* m, uint32_t ea, uint32_t r, uint32_t w, uint32_t i) {
#if defined(__AVX2__) && !defined(__FAST_MATH__)
  // W and I are literals in the generated caller. The GQR value is mutable.
  if (!w && S4_LIKELY(ea <= RAM_SIZE - 8 && !(c.gqr[i] & 0x70000u))) {
    __m128i src = _mm_setzero_si128();
    std::memcpy(&src, m + ea, 8);
    const auto lanes = _mm_shuffle_epi8(src, _mm_setr_epi8(3,2,1,0,7,6,5,4,-1,-1,-1,-1,-1,-1,-1,-1));
    const auto exp = _mm_set1_epi32(0x7f800000);
    const auto special = _mm_cmpeq_epi32(_mm_and_si128(lanes, exp), exp);
    // Never feed a signaling NaN to the widening instruction.
    if (S4_LIKELY(!_mm_movemask_ps(_mm_castsi128_ps(special)))) {
      const auto widened = _mm_cvtps_pd(_mm_castsi128_ps(lanes));
      static_assert(sizeof(FPR) == sizeof widened);
      std::memcpy(&c.f[r], &widened, sizeof widened);
      return;
    }
    // Expand special lanes as integer fields. Zero them before converting
    // any regular neighbor so a signaling payload can never be quieted.
    const auto finite = _mm_cvtps_pd(_mm_castsi128_ps(_mm_andnot_si128(special, lanes)));
    const auto bits = _mm_cvtepu32_epi64(_mm_and_si128(special, lanes));
    const auto mask = _mm_cvtepi32_epi64(special);
    const auto top = _mm_slli_epi64(_mm_and_si128(bits, _mm_set1_epi64x(0xc0000000LL)), 32);
    const auto frac = _mm_slli_epi64(_mm_and_si128(bits, _mm_set1_epi64x(0x3fffffff)), 29);
    const auto fill = _mm_and_si128(mask, _mm_set1_epi64x(0x3800000000000000LL));
    const auto expanded = _mm_or_si128(_mm_or_si128(top, frac), fill);
    const auto pair = _mm_or_si128(_mm_castpd_si128(finite), expanded);
    std::memcpy(&c.f[r], &pair, sizeof pair);
    return;
  }
#endif
  psq_load(c,m,ea,r,w,i);
}

S4_HOT void local_pair_store(Context& c, uint8_t* m, uint32_t ea, uint32_t r, uint32_t w, uint32_t i) {
#if defined(__AVX2__) && !defined(__FAST_MATH__)
  if (!w && S4_LIKELY(ea <= RAM_SIZE - 8 && !(c.gqr[i] & 7u))) {
    __m128i src;
    std::memcpy(&src, &c.f[r], sizeof src);
    // As in the packed runtime, these are bit transfers. A double-to-float
    // conversion would round the low bits and could quiet a signaling NaN.
    const auto hi = _mm_srli_epi64(src,32);
    const auto mag = _mm_and_si128(hi,_mm_set1_epi32(0x7fffffff));
    const auto keep = _mm_cmpgt_epi32(mag,_mm_set1_epi32(0x380fffff));
    const auto low = _mm_and_si128(_mm_srli_epi64(src,29),_mm_set1_epi32(0x3fffffff));
    const auto top = _mm_and_si128(hi,_mm_set1_epi32(-1073741824));
    const auto bits32 = _mm_or_si128(top,_mm_and_si128(keep,low));
    const auto pair = _mm_shuffle_epi8(bits32,_mm_setr_epi8(3,2,1,0,11,10,9,8,-1,-1,-1,-1,-1,-1,-1,-1));
    std::memcpy(m+ea, &pair, 8);
    g_dirty[ea >> PAGE_SHIFT] = g_dirty[(ea+7) >> PAGE_SHIFT] = 1;
    return;
  }
#endif
  psq_store(c,m,ea,r,w,i);
}
}  // namespace ppc
