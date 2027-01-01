// SPDX-License-Identifier: GPL-2.0-or-later
// Opt-in arithmetic groups emitted by recomp. No memory or scheduler operations.
#pragma once
#include "ppc.h"
#if defined(__AVX__)
#include <immintrin.h>
#endif

namespace ppc {
#ifdef S4_COUNT_PAIRED_PRODUCTS
struct PairedProductCounts { uint64_t fast, fallback; };
inline thread_local PairedProductCounts paired_product_counts{};
#endif

// The emitter proves independent products, distinct product destinations
// and no entry between instructions. Sources may otherwise alias results.
// Returning false leaves every register intact for the original instructions.
template<bool Reverse>
S4_HOT bool try_paired_products(Context& c, unsigned d, unsigned e, unsigned sum,
                               unsigned a, unsigned k, unsigned b, unsigned j) {
  const auto finish = [](bool taken) {
#ifdef S4_COUNT_PAIRED_PRODUCTS
    ++(taken ? paired_product_counts.fast : paired_product_counts.fallback);
#endif
    return taken;
  };
#if defined(__AVX__) && !defined(__FAST_MATH__)
  // Exclude unmasked traps, DAZ and FTZ. Packed instructions use the
  // current rounding direction, including directed binary32 conversions.
  if ((_mm_getcsr() & 0x9fc0u) != 0x1f80u) return finish(false);
  const auto& x = c.f[k];
  const auto& y = c.f[j];
  // f25 leaves this grid unchanged, including every widened binary32.
  if ((bits(x.ps0) | bits(x.ps1) | bits(y.ps0) | bits(y.ps1)) & 0x0fffffffull)
    return finish(false);
  const auto read = [](const FPR& f) {
    __m128d v;
    static_assert(sizeof v == sizeof f);
    std::memcpy(&v, &f, sizeof v);
    return v;
  };
  auto products = _mm256_mul_pd(_mm256_set_m128d(read(c.f[b]), read(c.f[a])),
                                _mm256_set_m128d(read(y), read(x)));
  // NI checks magnitude before rounding and preserves the sign of zero.
  if (c.fpscr & FPSCR_NI) {
    const auto sign = _mm256_set1_pd(-0.0);
    const auto absval = _mm256_andnot_pd(sign, products);
    const auto tiny = _mm256_cmp_pd(absval, _mm256_set1_pd(0x1p-126), _CMP_LT_OQ);
    products = _mm256_andnot_pd(_mm256_andnot_pd(sign, tiny), products);
  }
  // The two separate conversions are observable. Never contract into FMA.
  products = _mm256_cvtps_pd(_mm256_cvtpd_ps(products));
  const auto left = _mm256_castpd256_pd128(products);
  const auto right = _mm256_extractf128_pd(products, 1);
  auto total = Reverse ? _mm_add_pd(right, left) : _mm_add_pd(left, right);
  const auto sign = _mm_set1_pd(-0.0);
  const auto absval = _mm_andnot_pd(sign, total);
  // A NaN or infinity in either product always reaches this check. Defer
  // all exceptional sums to the scalar path, including guest NaN priority.
  if (_mm_movemask_pd(_mm_cmplt_pd(absval, _mm_set1_pd(0x1p128))) != 3)
    return finish(false);
  if (c.fpscr & FPSCR_NI) {
    const auto tiny = _mm_cmplt_pd(absval, _mm_set1_pd(0x1p-126));
    total = _mm_andnot_pd(_mm_andnot_pd(sign, tiny), total);
  }
  const auto rounded = _mm_cvtps_pd(_mm_cvtpd_ps(total));
  // Commit in guest order. The sum can overwrite either product.
  std::memcpy(&c.f[d], &left, sizeof left);
  std::memcpy(&c.f[e], &right, sizeof right);
  std::memcpy(&c.f[sum], &rounded, sizeof rounded);
  return finish(true);
#else
  (void)c; (void)d; (void)e; (void)sum; (void)a; (void)k; (void)b; (void)j;
  return finish(false);
#endif
}
} // namespace ppc
