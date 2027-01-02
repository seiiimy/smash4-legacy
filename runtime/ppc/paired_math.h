// SPDX-License-Identifier: GPL-2.0-or-later
// Optional paired arithmetic. The generator proves Wide using the same
// straight-line facts as wide_mac. All inputs are consumed before committing.
#pragma once
#include "ppc.h"
#if defined(__AVX2__) && defined(__FMA__) && !defined(__FAST_MATH__)
#include <immintrin.h>
#endif

namespace ppc {
enum class PairMath { Add, Sub, Mul, Madd, Msub, Nmadd, Nmsub };

template<PairMath Op, int Lane, bool Wide>
S4_HOT void paired_math(Context& c, FPR& dst, const FPR& a, const FPR& b, const FPR& k) {
    constexpr bool simple = Op == PairMath::Add || Op == PairMath::Sub;
    constexpr bool fused = !simple && Op != PairMath::Mul;
    constexpr bool subtract = Op == PairMath::Msub || Op == PairMath::Nmsub;
    constexpr bool negate = Op == PairMath::Nmadd || Op == PairMath::Nmsub;
    static_assert(Lane >= -1 && Lane <= 1);
#if defined(__AVX2__) && defined(__FMA__) && !defined(__FAST_MATH__)
    const auto read = [](const FPR& pair) {
        __m128d v;
        static_assert(sizeof v == sizeof pair);
        std::memcpy(&v, &pair, sizeof v);
        return v;
    };
    const auto x = read(a);
    __m128d result, source = _mm_setzero_pd(), factor = _mm_setzero_pd();
    if constexpr (Op == PairMath::Add) result = _mm_add_pd(x, read(b));
    else if constexpr (Op == PairMath::Sub) result = _mm_sub_pd(x, read(b));
    else {
        factor = read(k);
        if constexpr (Lane == 0) factor = _mm_unpacklo_pd(factor, factor);
        if constexpr (Lane == 1) factor = _mm_unpackhi_pd(factor, factor);
        source = factor;
        if constexpr (!Wide) {
            // f25 rounds normal binary64 by adding the guard bit then
            // discarding 28 bits. For subnormals the cut moves with the
            // leading digit, so retain the scalar handling there.
            auto u = _mm_castpd_si128(factor);
            auto mag = _mm_and_si128(u, _mm_set1_epi64x(0x7fffffffffffffffLL));
            auto tiny = _mm_cmpgt_epi64(_mm_set1_epi64x(0x0010000000000000LL), mag);
            auto nonzero = _mm_cmpgt_epi64(mag, _mm_setzero_si128());
            if (!S4_LIKELY(_mm_testz_si128(tiny, nonzero))) goto scalar;
            u = _mm_add_epi64(u, _mm_set1_epi64x(0x08000000));
            factor = _mm_castsi128_pd(_mm_and_si128(u, _mm_set1_epi64x(-0x10000000LL)));
        }
        if constexpr (!fused) result = _mm_mul_pd(x, factor);
        else if constexpr (subtract) result = _mm_fmsub_pd(x, factor, read(b));
        else result = _mm_fmadd_pd(x, factor, read(b));
    }
    {
        // A genuine halfway result still needs the exact residual.
        if constexpr (fused) {
            auto low = _mm_and_si128(_mm_castpd_si128(result), _mm_set1_epi64x(0x1fffffff));
            auto tie = _mm_cmpeq_epi64(low, _mm_set1_epi64x(0x10000000));
            if (!S4_LIKELY(_mm_testz_si128(tie, tie))) goto scalar;
        }
        // Guest NaN priority is A, B, C, then the positive default.
        // Fix only the affected lanes. Multiplication selects the rounded
        // factor, whereas fused operations preserve its original payload.
        const auto nan = _mm_cmpunord_pd(result, result);
        if (!S4_LIKELY(!_mm_movemask_pd(nan))) {
            const auto pick = [](__m128d operand, __m128d fallback) {
                return _mm_blendv_pd(fallback, operand, _mm_cmpunord_pd(operand, operand));
            };
            auto payload = _mm_set1_pd(DEFAULT_NAN);
            if constexpr (!simple) payload = pick(fused ? source : factor, payload);
            if constexpr (Op != PairMath::Mul) payload = pick(read(b), payload);
            payload = pick(x, payload);
            const auto quiet_bit = _mm_castsi128_pd(_mm_set1_epi64x(0x0008000000000000LL));
            result = _mm_blendv_pd(result, _mm_or_pd(payload, quiet_bit), nan);
        }
        const auto sign = _mm_set1_pd(-0.0);
        if (c.fpscr & FPSCR_NI) {
            const auto magnitude = _mm_andnot_pd(sign, result);
            auto small = _mm_cmp_pd(magnitude, _mm_set1_pd(0x1p-126), _CMP_LT_OQ);
            result = _mm_andnot_pd(_mm_andnot_pd(sign, small), result);
        }
        result = _mm_cvtps_pd(_mm_cvtpd_ps(result));
        if constexpr (negate) result = _mm_xor_pd(result, _mm_andnot_pd(nan, sign));
        std::memcpy(&dst, &result, sizeof result);
        return;
    }
scalar:
#endif
    const auto lane = [&](double left, double right, double scale) {
        if constexpr (Op == PairMath::Add) return fs(c, add(left, right));
        if constexpr (Op == PairMath::Sub) return fs(c, sub(left, right));
        if constexpr (!fused) return fs(c, mul(left, f25(scale)));
        const double v = fs(c, subtract ? msubs(left, scale, right) : madds(left, scale, right));
        return negate ? negated(v) : v;
    };
    const double lo = lane(a.ps0, b.ps0, Lane == 1 ? k.ps1 : k.ps0);
    const double hi = lane(a.ps1, b.ps1, Lane == 0 ? k.ps0 : k.ps1);
    dst.ps0 = lo;
    dst.ps1 = hi;
}
}  // namespace ppc
