// The parts of the CPU that do not need to be inline. SPDX-License-Identifier: GPL-2.0-or-later
// lswi, stswi and the paired-single loads follow Melee Unlocked's ppc_runtime.cpp and Dolphin's interpreter.
#include "ppc.h"
#ifndef S4_LOCAL_STEP_MATH
#include "paired_store.h"
#endif
#include <algorithm>
#include <cfenv>
#include <limits>
#if defined(S4_PAIR_VLOAD) || defined(S4_PAIR_VSTORE)
#include <immintrin.h>
#endif

namespace ppc {
#include "ppc_estimates.inc"

alignas(64) uint8_t g_dirty[PAGE_COUNT];

void set_fpscr(Context& c, uint32_t v) {
  static const int modes[4] = {FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD};
  if ((c.fpscr ^ v) & 3) std::fesetround(modes[v & 3]);
  c.fpscr = v;
}

void lswi(Context& c, uint8_t* m, uint32_t ea, uint32_t rd, uint32_t n) {
  for (uint32_t i = 0; i < n; ++i) {
    uint32_t& r = c.r[(rd + i / 4) & 31];
    if (i % 4 == 0) r = 0;
    r |= ld8(c, m, ea + i) << (24 - 8 * (i % 4));
  }
}
void stswi(Context& c, uint8_t* m, uint32_t ea, uint32_t rs, uint32_t n) {
  for (uint32_t i = 0; i < n; ++i) st8(c, m, ea + i, c.r[(rs + i / 4) & 31] >> (24 - 8 * (i % 4)));
}

// ---- paired-single loads and stores ----
static float scale(uint32_t s, bool store) {   // 6-bit signed exponent
  const int e = s & 32 ? (int)s - 64 : (int)s;
  // Signed six-bit exponents and their negatives always give normal binary32 powers of two.
  return std::bit_cast<float>(uint32_t(127 + (store ? e : -e)) << 23);
}

[[gnu::noinline]] static void load_lanes(Context& c, uint8_t* m, uint32_t ea, uint32_t rd, uint32_t w, uint32_t i) {
  const uint32_t q = c.gqr[i], type = (q >> 16) & 7;
  double v[2] = {1.0, 1.0};
  const int count = w ? 1 : 2;
  if (type == 0) {
    for (int k = 0; k < count; ++k) v[k] = from_single(ld32(c, m, ea + 4 * k));
  } else if (type >= 4) {
    const float k0 = scale((q >> 24) & 63, false);
    for (int k = 0; k < count; ++k) {
      float x;
      switch (type) {
        case 4: x = (float)(uint8_t)ld8(c, m, ea + k); break;
        case 5: x = (float)(uint16_t)ld16(c, m, ea + 2 * k); break;
        case 6: x = (float)(int8_t)ld8(c, m, ea + k); break;
        default: x = (float)(int16_t)ld16(c, m, ea + 2 * k); break;
      }
      v[k] = x * k0;
    }
  } else {
    fatal(c, "psq_l: bad type in GQR", q);
  }
  c.f[rd].ps0 = v[0]; c.f[rd].ps1 = v[1];
}

// Keep the common unquantized pair out of the variable-width loops.
// Both words must fit in RAM. Leave mapped accesses and faults to the
// lane path, which commits a destination only after both reads succeed.
void psq_load(Context& c, uint8_t* m, uint32_t ea, uint32_t rd, uint32_t w, uint32_t i) {
  if (((c.gqr[i] >> 16) & 7) || w || ea > RAM_SIZE - 8)
    return load_lanes(c, m, ea, rd, w, i);
#if defined(S4_PAIR_VLOAD)
  // Both words are in RAM. Preserve signaling NaNs before any FP instruction.
  const auto raw = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(m + ea));
  const auto lanes = _mm_shuffle_epi8(raw, _mm_setr_epi8(3,2,1,0,7,6,5,4,-1,-1,-1,-1,-1,-1,-1,-1));
  const auto exp = _mm_set1_epi32(0x7f800000);
#if defined(S4_TESTZ)
  const auto special = _mm_cmpeq_epi32(_mm_and_si128(lanes, exp), exp);
  if (S4_LIKELY(_mm_testz_si128(special,special))) {
#else
  if (S4_LIKELY(!_mm_movemask_epi8(_mm_cmpeq_epi32(_mm_and_si128(lanes, exp), exp)))) {
#endif
    auto widened = _mm_cvtps_pd(_mm_castsi128_ps(lanes));
    std::memcpy(&c.f[rd], &widened, sizeof widened);
    return;
  }
  c.f[rd].ps0 = from_single(uint32_t(_mm_cvtsi128_si32(lanes)));
  c.f[rd].ps1 = from_single(uint32_t(_mm_extract_epi32(lanes, 1)));
#elif defined(S4_LOCAL_STEP_MATH)
  const uint64_t pair = ld64(c, m, ea);
  c.f[rd].ps0 = from_single(uint32_t(pair >> 32));
  c.f[rd].ps1 = from_single(uint32_t(pair));
#else
#ifdef S4_LOCAL_PAIRED_LOAD
  const uint32_t a = ld32(c, m, ea);
  const uint32_t b = ld32(c, m, ea + 4);
  // Discard the sign, then check both exponents with one unsigned bound.
  // Only finite lanes can use the host conversion. Any special requires
  // bit-preserving handling, including the signaling bit of either NaN.
  if (S4_LIKELY((std::max)(a << 1, b << 1) < 0xff000000u)) {
    c.f[rd].ps0 = static_cast<double>(std::bit_cast<float>(a));
    c.f[rd].ps1 = static_cast<double>(std::bit_cast<float>(b));
    return;
  }
  c.f[rd].ps0 = from_single(a);
  c.f[rd].ps1 = from_single(b);
#else
  const double a = from_single(ld32(c, m, ea));
  const double b = from_single(ld32(c, m, ea + 4));
  c.f[rd].ps0 = a;
  c.f[rd].ps1 = b;
#endif
#endif
}

template <typename T> static uint32_t quantize(double v, float k) {
  constexpr float lo = (float)std::numeric_limits<T>::min(), hi = (float)std::numeric_limits<T>::max();
  const float x = (float)v * k;
  if (x != x) return 0;   // Dolphin's interpreter leaves this one undefined
  return (uint32_t)(T)(x < lo ? lo : x > hi ? hi : x);
}

[[gnu::noinline]] static void store_lanes(Context& c, uint8_t* m, uint32_t ea, uint32_t rs, uint32_t w, uint32_t i) {
  const uint32_t q = c.gqr[i], type = q & 7;
  const double v[2] = {c.f[rs].ps0, c.f[rs].ps1};
  const int count = w ? 1 : 2;
  const float k0 = scale((q >> 8) & 63, true);
  for (int k = 0; k < count; ++k) {
    switch (type) {
      case 0: st32(c, m, ea + 4 * k, to_single(v[k], true)); break;
      case 4: st8(c, m, ea + k, quantize<uint8_t>(v[k], k0)); break;
      case 5: st16(c, m, ea + 2 * k, quantize<uint16_t>(v[k], k0)); break;
      case 6: st8(c, m, ea + k, quantize<int8_t>(v[k], k0)); break;
      case 7: st16(c, m, ea + 2 * k, quantize<int16_t>(v[k], k0)); break;
      default: fatal(c, "psq_st: bad type in GQR", q);
    }
  }
}

void psq_store(Context& c, uint8_t* m, uint32_t ea, uint32_t rs, uint32_t w, uint32_t i) {
  if ((c.gqr[i] & 7) || w || ea > RAM_SIZE - 8)
    return store_lanes(c, m, ea, rs, w, i);
#if defined(S4_PAIR_VSTORE)
  // Truncate the fraction as bits. Numeric double-to-float would round it.
  __m128i raw;
  std::memcpy(&raw, &c.f[rs], sizeof raw);
  const auto high = _mm_srli_epi64(raw,32);
  const auto mag = _mm_and_si128(high,_mm_set1_epi32(0x7fffffff));
#if defined(S4_BLEND)
  const auto keep = _mm_cmpgt_epi32(mag,_mm_set1_epi32(0x380fffff));
  const auto masked = _mm_and_si128(raw,_mm_shuffle_epi32(keep, _MM_SHUFFLE(2,2,0,0)));
  const auto converted = _mm_or_si128(_mm_and_si128(_mm_srli_epi64(masked,29),_mm_set1_epi32(0x3fffffff)),
                                       _mm_and_si128(high,_mm_set1_epi32(int(0xc0000000u))));
#elif defined(S4_MINI)
  const auto keep = _mm_cmpgt_epi32(mag,_mm_set1_epi32(0x380fffff));
  const auto bits = _mm_and_si128(keep,_mm_set1_epi32(0x3fffffff));
  const auto converted = _mm_or_si128(_mm_and_si128(bits,_mm_srli_epi64(raw,29)),
                                      _mm_and_si128(high,_mm_set1_epi32(int(0xc0000000u))));
#else
  const auto keep = _mm_cmpgt_epi32(mag,_mm_set1_epi32(0x380fffff));
  const auto payload = _mm_and_si128(_mm_srli_epi64(raw,29),_mm_set1_epi32(0x3fffffff));
  const auto sign_exp = _mm_and_si128(high,_mm_set1_epi32(int(0xc0000000u)));
  const auto converted = _mm_or_si128(sign_exp,_mm_and_si128(payload,keep));
#endif
  auto bytes = _mm_shuffle_epi8(converted,_mm_setr_epi8(3,2,1,0,11,10,9,8,-1,-1,-1,-1,-1,-1,-1,-1));
  _mm_storel_epi64(reinterpret_cast<__m128i*>(m + ea),bytes);
  g_dirty[ea >> PAGE_SHIFT] = g_dirty[(ea+7) >> PAGE_SHIFT] = 1;
#elif defined(S4_LOCAL_STEP_MATH)
  const uint64_t hi = to_single(c.f[rs].ps0, true);
  st64(c, m, ea, (hi << 32) | to_single(c.f[rs].ps1, true));
#else
  detail::store_ram_pair(c, m, ea, rs);
#endif
}
}  // namespace ppc
