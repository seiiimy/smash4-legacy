// SPDX-License-Identifier: GPL-3.0-or-later
#include "../../runtime/gfx/pose_history.h"
#include "../../runtime/driver/display_clock.h"
#include <cstdio>
#include <limits>

int main() {
  using History = gfx::PoseHistory;
  using Sample = History::Sample;
  History poses;
  auto tick = [&](uint64_t frame, float x, uint64_t object = 1, uint64_t camera = 1, bool cut = false) {
    poses.observe(Sample{frame, object, camera, {x, 1, 2}}, cut);
  };
  tick(1, 0);
  if (poses.between(.5)) return 1;
  tick(2, 10);
  if (poses.between(.5) != History::Position{5, 1, 2}) return 2;
  for (double p : {-1., 0., 1., 2., std::numeric_limits<double>::quiet_NaN()})
    if (poses.between(p)) return 3;
  tick(3, 10);
  if (poses.between(.5)) return 4;
  poses.observe(std::nullopt);
  tick(5, 30);
  if (poses.between(.5)) return 5;
  tick(6, 40, 1, 1, true);
  if (poses.between(.5)) return 6;
  tick(7, 50, 1, 2);
  if (poses.between(.5)) return 7;
  tick(8, 60, 2, 2);
  if (poses.between(.5)) return 8;
  for (unsigned frame : {8u, 7u, 19u}) {
    tick(frame, float(frame), 2, 2);
    if (poses.between(.5)) return 9;
  }
  tick(20, std::numeric_limits<float>::infinity(), 2, 2);
  if (poses.between(.5)) return 10;
  // A discontinuity discards both old endpoints, even on adjacent ticks.
  tick(21, 21, 2, 2);
  if (poses.between(.5)) return 13;
  poses.observe(std::nullopt);
  tick(22, 22, 2, 2);
  if (poses.between(.5)) return 14;
  tick(23, 23, 2, 2, true);
  if (poses.between(.5)) return 15;
  tick(24, 24, 2, 2);
  if (poses.between(.5) != History::Position{23.5f, 1, 2}) return 16;
  tick(24, 25, 2, 2);
  if (poses.between(.5)) return 17;
  tick(25, 27, 2, 2);
  if (poses.between(.5) != History::Position{26, 1, 2}) return 18;
  for (unsigned hz : {120u, 144u, 240u}) {
    poses.clear();
    driver::DisplayClock clock(hz);
    tick(0, 0);
    for (unsigned i = 1; i <= 600; ++i) {
      tick(i, float(i));
      const auto window = clock.advance();
      for (uint64_t slot = 0; slot < window.count; ++slot) {
        const double phase = window.phase(slot);
        const auto p = poses.between(phase);
        if (phase == 0 ? bool(p) : !p || (*p)[0] <= i - 1 || (*p)[0] >= i) return 11;
      }
    }
    poses.clear();
    if (poses.between(.5)) return 12;
  }
  gfx::PoseBatch batch;
  std::array<gfx::PoseBatch::Slot, 3> draws{};
  for (uint64_t n = 0; n < 600; ++n) {
    draws[0] = Sample{n, 2, 7, {1, 2, 3}};  // stationary HUD
    draws[2] = Sample{n, 3, 7, {float(n * 2), 1, 2}};
    batch.confirm(n, draws, n == 300);
    const auto mid = batch.midpoint();
    if (n == 0 || n == 300) {
      if (!mid.empty()) return 19;
    } else if (mid.size() != 1 || mid[0].draw != 2 ||
               mid[0].position != History::Position{float(n * 2 - 1), 1, 2}) return 20;
    if (draws[2]->position[0] != float(n * 2)) return 21;
  }
  batch.confirm(600, {}); // no guest swap
  if (!batch.midpoint().empty()) return 22;
  batch.confirm(601, draws); // stale slots
  draws[2] = Sample{602, 3, 7, {1204, 1, 2}};
  batch.confirm(602, draws);
  if (!batch.midpoint().empty()) return 23;
  batch.clear();
  draws[2] = Sample{603, 3, 7, {1206, 1, 2}};
  batch.confirm(603, draws);
  if (!batch.midpoint().empty()) return 24;
  std::puts("PASS rigid pose phases, holds, rewinds and camera cuts (synthetic only)");
}
