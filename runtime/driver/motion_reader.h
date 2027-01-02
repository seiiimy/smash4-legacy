// SPDX-License-Identifier: GPL-3.0-or-later
// US v304. Read a pair of live fighters at a stopped driver boundary.
// No guest addresses leave the reader. Resolve anew after every restore.
#pragma once
#include "landing_reader.h"

namespace driver::motion {
struct Body {
  landing::Actor a{};
  uint32_t x{}, y{}, z{}, gate{}, mask{};
  std::array<uint32_t,16> slots{};
  uint64_t completed{}; // driver::frame(), not an action callback tick
  bool operator==(const Body&) const = default;
};
using Pair = std::array<Body,PLAYERS>;

// Explicit read only, for full-title offline diagnostics in either profile.
// The caller must match both expected kinds and verify the script separately.
[[nodiscard]] std::optional<Pair> offline_snapshot();

template<class Read>
[[nodiscard]] std::optional<Pair> observe(Read read, uint32_t limit, uint64_t completed) {
  // Never follow the manager a second time to look up an already-checked owner.
  const auto actors = landing::detail::slots<false>(read,limit);
  if (!actors) return {};
  bool ok = true;
  const auto word = [&](uint64_t address) -> uint32_t {
    if (!ok || address < 0x10000000 || (address & 3) || address+4 > limit) {
      ok = false;
      return 0;
    }
    const std::optional<uint32_t> result = read(uint32_t(address));
    if (!result) ok = false;
    return result.value_or(0);
  };
  const auto real = [&](uint64_t address) {
    const auto bits = word(address);
    if ((bits & 0x7f800000) == 0x7f800000) ok = false;
    return bits;
  };
  Pair result{};
  std::array<uint32_t,PLAYERS> postures{}, kinetics{};
  for (unsigned seat=0; seat<PLAYERS; ++seat) {
    const auto& actor = (*actors)[seat];
    const uint64_t owner = actor.accessor;
    const uint64_t posture = postures[seat] = word(owner+0x18);
    const uint64_t kinetic = kinetics[seat] = word(owner+0x34);
    if (!ok || posture != word(owner+0x72e4) || word(posture) != 0x10129264 ||
        word(posture+0x78) != owner || kinetic != word(owner+0x7278) ||
        word(kinetic) != 0x1012c5c0 || word(kinetic+4) != owner ||
        word(kinetic+12) != 8 || word(kinetic+16) != kinetic+24) return {};
    auto& b = result[seat];
    b.a = actor.actor;
    b.completed = completed;
    b.x = real(posture+16);
    b.y = real(posture+20);
    b.z = real(posture+24);
    b.gate = word(kinetic+0x120) >> 24;
    if (!ok) return {};
    if (b.gate) continue;
    constexpr uint32_t offsets[]{0x2c0,0x334,0x370,0x3d8,0x430,0x488,0x4e0,0x514};
    for (unsigned i=0; i<8; ++i) {
      const uint64_t row = kinetic+24+16*i, source = word(row);
      if (source != kinetic+offsets[i] || word(row+4) != i) return {};
      const auto enabled = word(source+24) >> 24;
      if (!ok) return {};
      if (!enabled) continue;
      b.mask |= 1u << i;
      b.slots[2*i] = real(source);
      b.slots[2*i+1] = real(source+4);
      if (!ok) return {};
    }
  }
  // Reject a torn pair. The second pass verifies identity, never supplies data.
  const auto check = landing::detail::slots<false>(read,limit);
  if (!check) return {};
  for (unsigned i=0; i<PLAYERS; ++i) {
    const auto& first = (*actors)[i];
    const auto& last = (*check)[i];
    const uint64_t owner = first.accessor;
    if (last.actor != first.actor || last.accessor != owner || last.status != first.status ||
        last.motion != first.motion || word(owner+0x18) != postures[i] ||
        word(owner+0x34) != kinetics[i] || word(owner+0x72e4) != postures[i] ||
        word(owner+0x7278) != kinetics[i] || word(uint64_t(postures[i])+0x78) != owner ||
        word(uint64_t(kinetics[i])+4) != owner || !ok) return {};
  }
  return result;
}
} // namespace driver::motion
