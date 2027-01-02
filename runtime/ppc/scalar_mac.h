// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "ppc.h"

namespace ppc {
// Scalar, single-precision fused operations. Keep the original operands for
// guest NaN selection. Round before negation, including under directed modes.
namespace detail {
template<bool Subtract, bool Negate>
S4_RARE inline double exceptional_scalar_mac(const Context& c, double a, double factor,
                                              double b, double k, double r) {
  if (r != r) r = nan_result(a, b, factor);
  else if ((bits(r) & 0x1FFFFFFFull) == 0x10000000ull)
    r = fix_tie(r, a, k, Subtract ? -b : b);
  double value = fs(c, r);
  if constexpr (Negate) return negated(value);
  return value;
}
} // namespace detail

// KnownWide is reserved for the generator's existing widened-single proof.
// Otherwise test the low 28 bits. A zero residue is already on the f25 grid,
// also for subnormals whose retained payload extends farther to the right.
template<bool Subtract, bool Negate, bool KnownWide = false>
S4_HOT double scalar_mac(const Context& c, double a, double factor, double b) {
  double k = factor;
  if constexpr (!KnownWide) {
    if (!S4_LIKELY((bits(factor) & 0x0FFFFFFFull) == 0)) k = f25(factor);
  }
  const double r = std::fma(a, k, Subtract ? -b : b);
  const uint64_t raw = bits(r), mag = raw << 1;
  constexpr uint64_t tiny = uint64_t(1023 - 126) << 53, infinity = uint64_t(2047) << 53;
  // One classification for rounding and sign. Unsigned wrap admits both
  // signed zeros. Infinity converts exactly. A finite result cannot round
  // to NaN, so the ordinary negated path needs no second NaN test.
  const unsigned ordinary = (mag - 1 >= tiny - 1);
  if (S4_LIKELY(ordinary & (mag <= infinity) & ((raw & 0x1FFFFFFFull) != 0x10000000ull))) {
    const double rounded = double(float(r));
    if constexpr (Negate) return -rounded;
    return rounded;
  }
  return detail::exceptional_scalar_mac<Subtract,Negate>(c, a, factor, b, k, r);
}
} // namespace ppc
