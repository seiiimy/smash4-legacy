// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace gfx {
// A presentation-only translation for one stable draw. The caller owns
// identification of validated rigid transforms. Never infer a transform
// from shader addresses, pixels, or fighter input.
class PoseHistory {
public:
  using Position = std::array<float, 3>;
  struct Sample {
    uint64_t tick, object, camera;
    Position position;
  };

  void clear() { previous_.reset(); current_.reset(); }

  // Called only for confirmed ticks. A missing or unsupported sample
  // leaves the original draw unchanged and breaks the interpolation chain.
  void observe(std::optional<Sample> pose, bool camera_cut = false) {
    if (!pose || !finite(pose->position)) { clear(); return; }
    if (camera_cut || !current_ || pose->object != current_->object ||
        pose->camera != current_->camera || pose->tick <= current_->tick ||
        pose->tick - current_->tick != 1) clear();
    previous_ = current_;
    current_ = pose;
  }

  // Return an override only for a distinct interior position between
  // two known endpoints. A held draw must never count as a new pose.
  std::optional<Position> between(double phase) const {
    if (!previous_ || !current_ || !(phase > 0 && phase < 1)) return {};
    Position p;
    for (unsigned i = 0; i < p.size(); ++i)
      p[i] = std::lerp(previous_->position[i], current_->position[i], float(phase));
    if (p == previous_->position || p == current_->position || !finite(p)) return {};
    return p;
  }

private:
  static bool finite(Position p) {
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
  }
  std::optional<Sample> previous_, current_;
};
// One confirmed draw list for both displays. Draw indices refer only to
// this tick. Stable object and camera IDs must come from a validated binding.
// Unsupported slots use the original commands. Never step or wait for a tick.
class PoseBatch {
public:
  struct Override {
    std::size_t draw;
    PoseHistory::Position position;
  };
  using Slot = std::optional<PoseHistory::Sample>;

  void clear() {
    history_.clear();
    overrides_.clear();
  }

  // Pass an empty list on a held swap, and clear explicitly on restore.
  // Reordering different objects invalidates the affected slots.
  void confirm(uint64_t tick, std::span<const Slot> draws, bool cut = false) {
    overrides_.clear();
    history_.resize(draws.size());
    for (std::size_t i = 0; i < draws.size(); ++i) {
      const auto& pose = draws[i];
      if (pose && pose->tick == tick) history_[i].observe(pose, cut);
      else history_[i].clear();
    }
  }

  // Presentation-only overrides for a second draw of the confirmed interval.
  // Empty means hold. The span expires on the next batch operation.
  std::span<const Override> midpoint() {
    overrides_.clear();
    for (std::size_t i = 0; i < history_.size(); ++i)
      if (auto pos = history_[i].between(.5)) overrides_.push_back({i, *pos});
    return overrides_;
  }

private:
  std::vector<PoseHistory> history_;
  std::vector<Override> overrides_;
};
}  // namespace gfx
