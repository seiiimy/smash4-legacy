// SPDX-License-Identifier: GPL-3.0-or-later
// Offline Legacy only. Import the private reference once at boot. Never
// mutate the source files or keep pointers into a decoder's output.
#pragma once
#include "auto_landing.h"
#include "../ppc/ppc.h"
#include <cfenv>
#include <cmath>
#include <limits>
#include <optional>
#include "../../game/parameters.h"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace os::legacy_dash {
struct Selection {
  bool jump = false, run = false, walk = false, traction = false;
  bool air_drift = false, fall_speed = false, gravity = false, jump_momentum = false;
};

namespace vertical {
// Model the guest's estimate, single Newton step and adjacent-root check.
// Each named float is rounded to binary32. Only the two explicit multiply-
// adds fuse. Keep the runtime's strict floating-point build settings.
inline std::optional<float> launch(float height, float gravity) {
  if (!(height > 0 && height < 10000 && gravity > 0 && gravity < 1) ||
      !std::isnormal(height) || !std::isnormal(gravity * .5f)) return {};
  const double ratio = (2.0 * height) / gravity;
  // Leave headroom for the product of the two adjacent root estimates.
  if (!(ratio >= std::numeric_limits<float>::min() &&
        ratio <= std::numeric_limits<float>::max() * .5)) return {};
  const float q = float(ratio);
  const float y = float(ppc::frsqrte(q));
  const float half = (y * q) * .5f;
  const float factor = std::fma(-y, half, 1.5f);
  const float refined = y * factor;
  const float lower = q * refined;
  const float upper = std::nextafter(lower, std::numeric_limits<float>::infinity());
  const float product = lower * upper;
  const float root = product < q ? upper : lower;
  const float speed = std::fma(root, gravity, gravity * .5f);
  const float result = speed - gravity;
  if (!(result > 0) || !std::isnormal(result)) return {};
  return result;
}

// Preserve a working center even if an adjacent word is equally good.
// A miss never justifies an approximate correction or a wider search.
inline float correct(float center, float gravity, float target) {
  if (!(target > 0 && target < 10000) || !std::isnormal(target) ||
      !std::numeric_limits<float>::is_iec559 || !std::numeric_limits<double>::is_iec559 ||
      std::fegetround() != FE_TONEAREST) return center;
  const auto current = launch(center, gravity);
  if (!current || *current == target) return center;
  for (const float direction : {0.f, std::numeric_limits<float>::infinity()}) {
    const float adjacent = std::nextafter(center, direction);
    if (launch(adjacent, gravity) == target) return adjacent;
  }
  return center;
}
} // namespace vertical

class Rule {
  // Join tools/melee_stats.py codes to the *fighter kind* from
  // tools/hero_moves.py::landing_rows by name. Character-select order
  // differs. Pr is Jigglypuff. Dr uses the mariod body, not its portrait
  // alias, and is independent of Mr. No special forms inherit a value.
  struct Owner { const char* code; unsigned kind; };
  static constexpr Owner owners[] = {
    {"Mr", 3}, {"Dk", 4}, {"Lk", 5}, {"Ss", 6}, {"Ys", 7}, {"Kb", 8},
    {"Fx", 9}, {"Pk",10}, {"Lg",11}, {"Ca",12}, {"Ns",13}, {"Pe",14},
    {"Kp",15}, {"Zd",16}, {"Sk",17}, {"Ms",18}, {"Gw",19}, {"Gn",20},
    {"Fc",21}, {"Pr",35}, {"Dr",36}, {"Mt",51}, {"Fe",54}
  };
  static_assert(std::size(owners) == std::tuple_size_v<decltype(gameplay::Table::fighters)>);
  std::array<uint32_t, auto_landing::rows> speeds{}; // zero means leave this kind alone
  std::array<uint8_t, auto_landing::rows> startup{};
  // US v304 columns 9, 10 and 11, in that order. Preserve the separate
  // stick and constant terms. A full-tilt observation sees only their sum.
  std::array<std::array<uint32_t,3>, auto_landing::rows> running{};
  std::array<std::array<uint32_t,3>, auto_landing::rows> walking{};
  std::array<uint32_t, auto_landing::rows> friction{};
  std::array<std::array<uint32_t,4>, auto_landing::rows> drift{};
  std::array<std::array<uint32_t,2>, auto_landing::rows> descent{};
  std::array<std::array<uint32_t,3>, auto_landing::rows> vertical{};
  std::array<std::array<uint32_t,3>, auto_landing::rows> takeoff{};
  Selection selected{};
  std::string source_bytes;
  bool ready = false;

public:
  // Bound to the successfully parsed rule. Preserve the exact binary bytes,
  // including line endings, for the existing replay fingerprint.
  const std::string& loaded_bytes() const { return source_bytes; }

  bool load(const char* path, bool with_jump = false, bool with_run = false) {
    return load(path, Selection{.jump = with_jump, .run = with_run});
  }
  bool load(const char* path, Selection options) {
    if (!path || !*path) return false;
    try {
      std::ifstream input(std::filesystem::path(reinterpret_cast<const char8_t*>(path)), std::ios::binary);
      return input && load(input, options);
    } catch (const std::filesystem::filesystem_error&) {
      return false;
    }
  }

  bool load(std::istream& input, bool with_jump = false, bool with_run = false) {
    return load(input, Selection{.jump = with_jump, .run = with_run});
  }
  bool load(std::istream& input, Selection options) {
    // game/prepare.py emits a bounded ASCII table of unsigned decimal
    // words. Unsigned stream extraction alone would accept wrapped negatives.
    std::string bytes(65536, '\0');
    input.read(bytes.data(), std::streamsize(bytes.size()));
    if (!input.eof() || input.bad()) return false;
    bytes.resize(size_t(input.gcount()));
    constexpr std::string_view header = "s4-parameters-v1";
    if (!bytes.starts_with(header) || bytes.find_first_of("+-", header.size()) != bytes.npos) return false;
    std::istringstream file(bytes);
    file.imbue(std::locale::classic());
    gameplay::Table table;
    if (!table.load(file)) return false;
    Rule next;
    next.selected = options;
    for (const auto& owner : owners) {
      const auto* stats = table.find(owner.code);
      if (!stats || owner.kind >= next.speeds.size() || next.speeds[owner.kind] ||
          !(stats->dash_initial_velocity > 0)) return false;
      // Table::load already checks that the reference has finite whole frames.
      if (options.jump) {
        const float frames = stats->jump_startup_time;
        if (!(frames >= 1 && frames <= 9)) return false;
        next.startup[owner.kind] = static_cast<uint8_t>(frames);
      }
      next.speeds[owner.kind] = std::bit_cast<uint32_t>(stats->dash_initial_velocity);
      if (options.walk) {
        // A zero additive term is valid. The multiplier and cap must be positive.
        if (!(stats->walk_accel_mul > 0 && stats->walk_max_vel > 0)) return false;
        next.walking[owner.kind] = {
            std::bit_cast<uint32_t>(stats->walk_accel_mul),
            std::bit_cast<uint32_t>(stats->walk_accel_base),
            std::bit_cast<uint32_t>(stats->walk_max_vel)};
      }
      if (options.traction) {
        if (!(stats->ground_friction > 0)) return false;
        next.friction[owner.kind] = std::bit_cast<uint32_t>(stats->ground_friction);
      }
      if (options.jump_momentum) {
        // Grounded jump: stick impulse, carried ground speed, then cap.
        // Keep these independent of airborne acceleration and double jumps.
        if (!(stats->jump_h_initial_velocity > 0 && stats->ground_to_air_jump_momentum_multiplier > 0 &&
              stats->jump_h_max_velocity > 0)) return false;
        next.takeoff[owner.kind] = {
            std::bit_cast<uint32_t>(stats->jump_h_initial_velocity),
            std::bit_cast<uint32_t>(stats->ground_to_air_jump_momentum_multiplier),
            std::bit_cast<uint32_t>(stats->jump_h_max_velocity)};
      }
      if (options.air_drift) {
        // The shared reader already requires finite, nonnegative terms.
        if (!(stats->air_drift_stick_mul > 0 && stats->air_drift_max > 0 && stats->aerial_friction > 0)) return false;
        next.drift[owner.kind] = {
            std::bit_cast<uint32_t>(stats->air_drift_stick_mul),
            std::bit_cast<uint32_t>(stats->aerial_drift_base),
            std::bit_cast<uint32_t>(stats->air_drift_max),
            std::bit_cast<uint32_t>(stats->aerial_friction)};
      }
      if (options.fall_speed) {
        // A new terminal speed can exceed the old fast-fall speed. Import
        // these as a pair. Gravity uses its own coordinated launch option.
        if (!(stats->terminal_velocity > 0 && stats->fast_fall_velocity > stats->terminal_velocity)) return false;
        next.descent[owner.kind] = {
            std::bit_cast<uint32_t>(stats->terminal_velocity),
            std::bit_cast<uint32_t>(stats->fast_fall_velocity)};
      }
      if (options.gravity) {
        // The two native fields are heights. Match the first airborne
        // velocity v = sqrt(2*g*h) - g/2, then test guest rounding.
        const double g = stats->gravity;
        if (!(g > 0 && g < 1 && stats->jump_v_initial_velocity > stats->hop_v_initial_velocity)) return false;
        const auto height = [g](double velocity) {
          const double adjusted = velocity + g * 0.5;
          return adjusted * adjusted / (2.0 * g);
        };
        const double high = height(stats->jump_v_initial_velocity);
        const double low = height(stats->hop_v_initial_velocity);
        if (!(high < 10000 && float(high) > float(low) && float(low) > 0)) return false;
        const float full = os::legacy_dash::vertical::correct(float(high), stats->gravity,
                                                              stats->jump_v_initial_velocity);
        const float hop = os::legacy_dash::vertical::correct(float(low), stats->gravity,
                                                             stats->hop_v_initial_velocity);
        // Never merge or invert two distinct, already validated heights.
        next.vertical[owner.kind] = {std::bit_cast<uint32_t>(full > hop ? full : float(high)),
                                     std::bit_cast<uint32_t>(full > hop ? hop : float(low)),
                                     std::bit_cast<uint32_t>(stats->gravity)};
      }
      if (options.run) {
        // Table::load bounds each finite nonnegative input. Some fighters
        // have one zero term, or a faster initial dash than their run.
        if (!(stats->dash_accel_mul + stats->dash_accel_base > 0)) return false;
        next.running[owner.kind] = {
            std::bit_cast<uint32_t>(stats->dash_accel_mul),
            std::bit_cast<uint32_t>(stats->dash_accel_base),
            std::bit_cast<uint32_t>(stats->dash_max_velocity)};
      }
    }
    next.source_bytes = std::move(bytes);
    next.ready = true;
    *this = std::move(next);
    return true;
  }

  // Only called on an authenticated v304 decode, before or after the
  // independent landing overlay. Validate every row before changing any.
  bool apply(std::span<uint8_t> data) const {
    constexpr uint8_t header[] = {0xff,0xff,0,0,0,0,0,0,0x20};
    if (!ready || data.size() != auto_landing::size ||
        !std::equal(std::begin(header), std::end(header), data.begin()) ||
        auto_landing::word(data.data() + 9) != speeds.size()) return false;
    auto field = [&](unsigned kind, unsigned col) {
      return data.data() + 13 + 5 * (kind * auto_landing::fields + col);
    };
    for (unsigned kind = 0; kind < speeds.size(); ++kind) {
      const auto* id = field(kind, 0);
      const auto* dash = field(kind, 8);
      if (*id != 5 || auto_landing::word(id + 1) != kind || *dash != 7) return false;
      if (selected.jump) {
        // The installed US v304 squat count is signed integer column 12.
        // Check the original row before writing any movement field.
        const auto* squat = field(kind, 12);
        const auto frames = auto_landing::word(squat + 1);
        if (*squat != 5 || frames < 1 || frames > 9) return false;
      }
      const float old = std::bit_cast<float>(auto_landing::word(dash + 1));
      if (!std::isfinite(old) || (speeds[kind] && !(old > 0))) return false;
      const auto valid = [&](unsigned col, bool allow_zero) {
        const auto* source = field(kind, col);
        const float value = std::bit_cast<float>(auto_landing::word(source + 1));
        return *source == 7 && std::isfinite(value) && (allow_zero ? value >= 0 : value > 0);
      };
      if (selected.run && !(valid(9,true) && valid(10,true) && valid(11,false))) return false;
      if (selected.walk && !(valid(1,false) && valid(2,true) && valid(3,false))) return false;
      if (selected.traction && !valid(7,false)) return false;
      // The installed table contains a zero carry value on an untouched
      // fighter. No returning fighter uses zero for any of these terms.
      if (selected.jump_momentum && !(valid(13,false) && valid(14,speeds[kind]==0) && valid(15,false))) return false;
      if (selected.air_drift && !(valid(20,false) && valid(21,true) && valid(22,false) && valid(23,false))) return false;
      if (selected.gravity || selected.fall_speed) {
        const auto speed = [&](unsigned col) {
          return std::bit_cast<float>(auto_landing::word(field(kind,col)+1));
        };
        if (selected.fall_speed && !(valid(25,false) && valid(27,false) && speed(27) > speed(25))) return false;
        if (selected.gravity && !(valid(17,false) && valid(18,false) && valid(24,false) &&
                                  speed(17) > speed(18) && speed(24) < 1)) return false;
      }
    }
    const auto store = [&](unsigned kind, unsigned col, uint32_t bits) {
      auto* out = field(kind, col) + 1;
      for (unsigned i = 0; i < 4; ++i) out[i] = uint8_t(bits >> (24 - 8*i));
    };
    for (const auto& owner : owners) {
      if (selected.jump) {
        // Input and output are both in [1, 9], so the high bytes are zero.
        field(owner.kind, 12)[4] = startup[owner.kind];
      }
      store(owner.kind, 8, speeds[owner.kind]);
      // Animation thresholds at 4 through 6 always come from the title.
      if (selected.walk)
        for (unsigned i = 0; i < 3; ++i) store(owner.kind, 1+i, walking[owner.kind][i]);
      if (selected.traction) store(owner.kind, 7, friction[owner.kind]);
      if (selected.jump_momentum)
        for (unsigned i = 0; i < 3; ++i) store(owner.kind, 13+i, takeoff[owner.kind][i]);
      if (selected.gravity) {
        store(owner.kind, 17, vertical[owner.kind][0]);
        store(owner.kind, 18, vertical[owner.kind][1]);
        store(owner.kind, 24, vertical[owner.kind][2]);
      }
      if (selected.air_drift)
        for (unsigned i = 0; i < 4; ++i) store(owner.kind, 20+i, drift[owner.kind][i]);
      if (selected.fall_speed) {
        store(owner.kind, 25, descent[owner.kind][0]);
        store(owner.kind, 27, descent[owner.kind][1]); // leave unresolved field 26 unchanged
      }
      if (selected.run)
        for (unsigned i = 0; i < 3; ++i) store(owner.kind, 9+i, running[owner.kind][i]);
    }
    return true;
  }
};

inline Rule active;
inline bool enabled = false;
} // namespace os::legacy_dash
