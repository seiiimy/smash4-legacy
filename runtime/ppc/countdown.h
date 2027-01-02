// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ppc.h"

namespace ppc {
// An addic. followed by bge to the addic. counts the zero result as
// taken. Only fold a prefix that stays nonnegative and cannot poll.
// Leave the next addic. and branch in place, including carry, CR0,
// counter wrap, the actual scheduler call and any resume mutations.
template <uint32_t Step>
inline void countdown_prefix(Context& c, uint32_t& value) {
  static_assert(Step >= 1 && Step <= 32768);
  if (value >= 0x80000000u || c.so > 1) return;
  const uint32_t budget = 1023u - (c.backedges & 1023u);
  const uint32_t taken = value / Step;
  const uint32_t n = taken < budget ? taken : budget;
  if (!n) return;
  // n * Step <= value. Each taken subtraction sets carry (no borrow).
  value -= n * Step;
  c.ca = 1;
  cr0(c, value);
  c.backedges += n;
}
}  // namespace ppc
