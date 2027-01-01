// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "parameters.h"
#include <algorithm>
#include <cmath>
#include <optional>

namespace gameplay::ground {
// Restore the fighter's action, adjusted speed cap, walk scale and effective
// floor friction multiplier. Without a check this only resolves physics.
enum class Action { Wait, Walk, Dash, Run, RunBrake };
// Supply only the check reached after higher-priority interrupts. Run needs
// the dash script's cmd_vars[0], Brake needs run.x0 <= 0. The guest owns
// backward turns, animation completion, tilt age and action state on restore.
enum class Check { None, ForwardDash, Run, Brake };
struct Snapshot {
    Action action;
    float traction, cap, scale;
    Check check = Check::None;
    unsigned tilt_age = 0xfe;
};
struct Motion {
    float acceleration;
    std::optional<float> walk_x0;
    std::optional<Action> transition{};
    float entry_impulse{}; // additional ground channel (xE8), already scaled
    std::optional<float> run_x4{};
    bool operator==(const Motion&) const = default;
};

inline bool valid(const Parameters& p, const Snapshot& g) {
    if (!(g.traction >= 0 && g.traction < 10000 && p.ground_friction > 0 &&
          p.ground_friction < 10000)) return false;
    const bool slow = g.action == Action::Wait || g.action == Action::Walk;
    if (g.action == Action::RunBrake) return g.check == Check::None;
    if (!slow && g.action != Action::Dash && g.action != Action::Run) return false;
    if (g.check != Check::None && !(slow && g.check == Check::ForwardDash && g.tilt_age <= 255) &&
        !(g.action == Action::Dash && g.check == Check::Run) &&
        !(g.action == Action::Run && g.check == Check::Brake)) return false;
    if (!slow || g.check == Check::ForwardDash) {
        if (!(g.cap > 0 && g.cap < 10000 && p.dash_initial_velocity > 0 &&
              p.dash_initial_velocity < 10000 && p.dash_max_velocity > 0 &&
              p.dash_max_velocity < 10000 && p.dash_accel_base >= 0 &&
              p.dash_accel_base < 10000 && p.dash_accel_mul >= 0 &&
              p.dash_accel_mul < 10000 && p.dash_accel_base + p.dash_accel_mul > 0)) return false;
        if (!slow) return true;
    }
    if (!(p.walk_max_vel > 0 && p.walk_max_vel < 10000)) return false;
    if (g.action == Action::Wait) return true;
    return g.scale > 0 && g.scale < 10000 && g.cap > 0 && g.cap < 10000 &&
           p.walk_accel_mul > 0 && p.walk_accel_mul < 10000 &&
           p.walk_accel_base >= 0 && p.walk_accel_base < 10000;
}

inline Motion step(const Parameters& p, const Snapshot& g, float speed, float stick,
                   int facing = 1, bool redash = false) {
    // NTSC 1.02 PlCo +3c/+40, +58/+5c/+60, +440. ftCo_Dash_Enter
    // consumes the tilt timer (guest resets to 0xfe on the transition).
    Motion out{};
    auto action = g.action;
    // A resolver-approved fresh forward flick during Dash reaches
    // ftCo_Dash_CheckInput before the ordinary transition to Run.
    const bool enter = g.check == Check::ForwardDash || (redash && g.action == Action::Dash);
    if (enter && stick * facing >= .8f && g.tilt_age < 2) {
        out.transition = action = Action::Dash;
        const float initial = facing * p.dash_initial_velocity;
        const float delta = speed * facing < 0 ? initial : initial - speed;
        // Dash_Phys skips the first normal impulse iff the unscaled x0
        // was nonzero. ftCommon_800804A0 scales the entry channel once.
        if (delta != 0) {
            out.entry_impulse = delta * std::min(g.traction,1.f);
            return out;
        }
    } else if (g.check == Check::Run && stick * facing >= .625f) {
        out.transition = action = Action::Run;
    } else if (g.check == Check::Brake && std::abs(stick) < .625f) {
        out.transition = action = Action::RunBrake;
    }
    // ft_80084F3C doubles braking only in ordinary wait above walk speed.
    // Walking through zero uses plain traction, even with excess momentum.
    const bool walk = action == Action::Walk;
    const bool run = action == Action::Run;
    const float target = walk ? stick * p.walk_max_vel * g.scale :
                         (run || action == Action::Dash) ? stick * p.dash_max_velocity : 0;
    if (walk) out.walk_x0 = target * 1.3f;
    if (run) out.run_x4 = target * 1.3f;
    if (target == 0) {
        // RunBrake_Phys and Dash/Run use the +60 multiplier (1.0).
        const bool extra = action == Action::Wait && std::abs(speed) > p.walk_max_vel;
        const float brake = p.ground_friction * (extra ? 2.f : 1.f);
        out.acceleration = -std::clamp(speed, -brake, brake);
    } else {
        // ftWalkCommon_800E0060 and ftCommon_CalcGroundAccel_DashRun.
        // Work along the intended direction. Opposing momentum takes the
        // full impulse, even if the resulting speed would pass the target.
        const float sign = stick > 0 ? 1.f : -1.f;
        float impulse = walk ? std::abs(stick) * p.walk_accel_mul * g.scale + p.walk_accel_base * g.scale
                             : std::abs(stick) * p.dash_accel_mul + p.dash_accel_base;
        const float ratio = speed / target;
        if ((walk || run) && ratio > 0 && ratio < 1) impulse *= (1 - ratio) * (walk ? .5f : .4f);
        const float along = sign * speed;
        const float aim = std::abs(target);
        if (along >= 0 && along + impulse > aim) {
            impulse = -p.ground_friction;
            if (along + impulse < aim) impulse = aim - along;
            if (along + impulse > g.cap) impulse = g.cap - along;
        }
        out.acceleration = sign * impulse;
    }
    // SetSelfMovementFromGroundedMovement scales acceleration before
    // projection. The guest owns the floor normal and integrates once.
    if (g.traction < 1) out.acceleration *= g.traction;
    return out;
}
} // namespace gameplay::ground
