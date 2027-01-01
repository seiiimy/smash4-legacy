// SPDX-License-Identifier: GPL-3.0-or-later
// One timeline per simulation. Fighter events come from the action and stage
// resolvers, never from an inferred state ID or a controller gesture alone.
#pragma once
#include "ground_motion.h"
#include "air_drift.h"
#include "techniques.h"
#include "influence.h"
#include "shield.h"
#include "launch_decay.h"
#include "attack_modifiers.h"
#include "platform_drop.h"
#include "defense.h"
#include "ground_evade.h"
#include "../net/session_types.h"
#include <optional>

namespace gameplay {
using Profile = mu_net::GameplayProfile;
struct FighterSetup {
    Parameters stats{};
    float flick = 0, neutral = 0;  // caller's calibrated horizontal gates
    uint32_t jump_buttons = 0;
    uint32_t dodge_buttons = os::PAD_L | os::PAD_R;
    uint32_t grab_buttons = 0; // supplied by the player's action mapping
};
struct MatchSetup {
    Rules rules{};
    std::array<FighterSetup,driver::PLAYERS> players{};
};

enum class DodgeTick { None, Begin, Hold, Decay, Replace, Interrupt };
enum class DamageTick { None, Impact, Frozen, Release, Interrupt };
struct FighterEvents {
    bool present = false, new_stock = false, hitlag = false;
    int facing = 1;
    float speed = 0;
    bool can_turn = false, can_pivot = false, can_jump = false;
    SpecialPhase special = SpecialPhase::Outside;
    bool reversible = false;
    DacusFrame dash{};
    uint32_t eligible_press = 0;
    std::optional<Cancel> cancel{};
    unsigned state_age = 0;

    // Only the entry tick of a lagged aerial landing carries this event.
    std::optional<Aerial> landing{};
    DodgeTick dodge = DodgeTick::None;
    DodgeOrigin origin = DodgeOrigin::Ground;
    bool can_dodge = false;
    DodgeContact contact = DodgeContact::None;

    DamageTick damage = DamageTick::None;
    crouch::Pose pre_hit = crouch::Pose::Other;
    float base_knockback = 0, hitlag_multiplier = 1, minimum_hitlag = 0;
    int damage_points = 0;
    bool can_sdi = false, can_steer = false, secondary_available = false;
    // DodgeTick::Replace supplies a script override. DamageTick::Release
    // supplies the resolved pre-DI velocity, independently of impact KB.
    influence::Velocity velocity{};
    // Separate callbacks for a blocked hit. can_sdi gates frozen ticks only.
    shield::Event guard{};
    // Windows supplied by the fighter resolver, never inferred from a stick alone.
    bool can_redash = false, can_extend_dash = false, can_pivot_grab = false;
    // Ordinary reaction only. Supply post-armor, post-crouch KB at impact.
    // Other damage states keep the guest's own action timing.
    std::optional<float> resolved_knockback{};
    // Ordinary airborne physics only. The fighter owns the tilt timer and
    // the fast-fall bit across action changes, landing and rollback.
    struct Fall { float vertical; uint8_t tilt_age; bool fast; };
    std::optional<Fall> fall{};
    // The fighter identified the input on entry. Keep that source through
    // the ordinary ground jump. Frame zero is entry, not a release check.
    enum class JumpSource { Buttons, MainStick, CStick };
    struct Squat { JumpSource source; float frame; bool animation_done; };
    std::optional<Squat> squat{};
    std::optional<ground::Snapshot> ground_motion{};
    // Ordinary falling only. speed must be horizontal self velocity before
    // acceleration. This limit is independent of the stick target speed.
    std::optional<float> drift_limit{};
    // Resolver-confirmed ordinary second-jump request only. The fighter
    // owns the rewindable count (including ground takeoff), input window,
    // animation and exceptions. Never emit for special or multijump paths.
    struct BasicAirJump { unsigned used; JumpSource source; };
    std::optional<BasicAirJump> basic_air_jump{};
    std::optional<shield::MeterEvent> shield_meter{};
    std::optional<platform::Window> platform_drop{};
    defense_input::Event defense{};
    evade::Snapshot escape{};
    // Ordinary airborne launches only. Supply the pre-DI velocity and
    // resolved source. Only Directional accepts steering. On each
    // following airborne tick, including hitlag, supply
    // continue_launch instead. Omit on ground, loss of ownership or exit.
    struct AirRelease { float knockback; AirLaunch::Axis axis; };
    std::optional<AirRelease> air_release{};
    bool continue_launch = false;
};
using Events = std::array<FighterEvents,driver::PLAYERS>;

struct FighterEffects {
    Press press{};
    Turn turn = Turn::None;
    bool reversed = false, dacus = false;
    int facing = 0;
    float speed = 0;
    std::optional<float> landing_lag{};
    LCancelFlash flash{};
    std::optional<influence::Velocity> dodge_velocity{};
    DodgeResult contact{};
    struct Impact { float knockback, hitlag; };
    std::optional<Impact> impact{};
    crouch::Stick shift{};
    std::optional<influence::Velocity> launch{};
    shield::Result guard{};
    int hitstun_ticks = 0;
    struct Fall { float vertical; bool entered; };
    std::optional<Fall> fall{};
    struct Takeoff { Jump velocity; bool short_hop, backward; };
    std::optional<Takeoff> takeoff{};
    std::optional<ground::Motion> ground_motion{};
    std::optional<float> drift_acceleration{};
    struct AirImpulse { Jump velocity; unsigned used; };
    std::optional<AirImpulse> air_jump{};
    std::optional<shield::MeterResult> shield_meter{};
    std::optional<platform::Pass> platform_pass{};
    defense_input::Result defense{};
    evade::Request escape = evade::Request::None;
    // Subsequent launch component only. Release still uses launch above.
    // Replace this component, never add it again to self-motion or gravity.
    std::optional<influence::Velocity> decayed_launch{};
};
using Effects = std::array<FighterEffects,driver::PLAYERS>;

class RuntimeAdapter {
    static_assert(driver::PLAYERS == 2);
    struct Fighter {
        os::PadKind kind = os::PadKind::None;
        uint32_t held = 0;
        int direction = 0;
        int grab_facing = 0;
        bool redash_ready = false;
        int redash_facing = 0; // zero for turn-only callbacks without ground physics
        Dacus dacus{};
        AirDodgeSlide dodge{};
        shield::Reaction guard{};
    };
    struct State {
        std::array<shield::Meter,driver::PLAYERS> meter{};
        std::array<platform::Latch,driver::PLAYERS> drops{};
        std::array<defense_input::State,driver::PLAYERS> defense{};
        std::array<int,driver::PLAYERS> stun{};
        std::array<influence::Reaction,driver::PLAYERS> reactions{};
        std::array<std::optional<AirLaunch>,driver::PLAYERS> launches{};
        std::array<bool,driver::PLAYERS> short_hop{}; // fighter state, survives a device change
        std::array<std::optional<FighterEvents::JumpSource>,driver::PLAYERS> squat_source{};
        // Distinguish a completed squat from an initial mid-animation snapshot.
        std::array<bool,driver::PLAYERS> squat_ended{};
        uint64_t frame = 0; // completed driver frames, zero before the first tick
        uint64_t presentation = 0; // local image identity, excluded from match checks
        Controls controls{};
        std::array<Fighter,driver::PLAYERS> fighter{};
    };
    State state{};
    // Save the state at the start of each tick. The current one lives separately.
    std::array<std::optional<State>, driver::MOST_CAPTURES> history{};
    MatchSetup setup{};
    bool started = false, legacy = false;
    uint64_t issued = 0; // never rewind or reuse a discarded picture's identity

    bool valid(int port, const FighterEvents& e, const os::Pad& p, const State& before) const {
        if (!e.present) return true;
        if (!defense_input::valid(e.defense)) return false;
        const bool resolving = e.defense.contact || e.defense.guard != defense_input::GuardCheck::None;
        const auto slot = e.escape.window;
        if (e.air_release || e.continue_launch) {
            if (resolving || e.new_stock || e.ground_motion || e.platform_drop || e.squat ||
                e.landing || e.basic_air_jump || e.dodge != DodgeTick::None ||
                e.contact != DodgeContact::None || e.special != SpecialPhase::Outside ||
                e.dash.grounded || e.dash.dash_attack ||
                slot != evade::Window::None || e.guard.tick != shield::Tick::None ||
                (e.shield_meter && e.shield_meter->tick != shield::MeterTick::Recover)) return false;
            if (e.air_release) {
                if (e.continue_launch || e.damage != DamageTick::Release || e.hitlag)
                    return false;
                const auto& r = *e.air_release;
                if ((e.can_steer && r.axis != AirLaunch::Axis::Directional) ||
                    !AirLaunch::from_release(Profile::Legacy, setup.rules, r.knockback, r.axis, e.velocity))
                    return false;
            } else if (e.damage != DamageTick::None) return false;
        }
        if (slot != evade::Window::None) {
            if (slot < evade::Window::Wait || slot > evade::Window::GuardOff ||
                resolving || e.dodge != DodgeTick::None || e.contact != DodgeContact::None ||
                e.basic_air_jump || e.squat || e.fall || e.landing || e.ground_motion ||
                e.special != SpecialPhase::Outside || e.dash.dash_attack) return false;
            if (e.platform_drop && (slot != evade::Window::Guard ||
                e.platform_drop->action != platform::Action::Guard ||
                e.platform_drop->tilt_age != e.escape.age_y)) return false;
            if (e.shield_meter && e.shield_meter->tick == shield::MeterTick::Drain &&
                slot != evade::Window::Guard) return false;
        }
        if (resolving && (e.platform_drop || e.shield_meter || e.guard.tick != shield::Tick::None ||
            (e.damage != DamageTick::None && e.damage != DamageTick::Interrupt) || e.squat ||
            e.fall || e.basic_air_jump || e.landing || e.ground_motion || e.dash.dash_attack ||
            e.contact != DodgeContact::None || e.special != SpecialPhase::Outside ||
            (e.dodge != DodgeTick::None && e.dodge != DodgeTick::Interrupt))) return false;
        if ((e.defense.contact || e.defense.guard == defense_input::GuardCheck::Raise ||
             e.defense.guard == defense_input::GuardCheck::Convert) && e.hitlag) return false;
        if (e.platform_drop && (!platform::valid(*e.platform_drop) || !std::isfinite(p.left_y) ||
            std::abs(p.left_y) > 1 || e.fall || e.ground_motion || e.basic_air_jump || e.squat ||
            e.landing || e.contact != DodgeContact::None)) return false;
        if (e.shield_meter && (setup.rules.shield_health != 60.f ||
            !shield::valid_meter(*e.shield_meter,e.guard) ||
            (e.shield_meter->tick != shield::MeterTick::Recover &&
             (e.basic_air_jump || e.squat || e.fall || e.landing || e.ground_motion ||
              (e.dodge != DodgeTick::None && e.dodge != DodgeTick::Interrupt) ||
              e.contact != DodgeContact::None)) ||
            (e.shield_meter->tick == shield::MeterTick::Drain &&
             (e.hitlag || e.damage != DamageTick::None))))
            return false;
        if (e.basic_air_jump) {
            using Source = FighterEvents::JumpSource;
            const auto& cfg = setup.players[port];
            const auto& s = cfg.stats;
            const auto& a = *e.basic_air_jump;
            if (s.max_jumps != 2 || !a.used || a.used > s.max_jumps ||
                (a.source != Source::MainStick && a.source != Source::Buttons) ||
                (a.source == Source::Buttons && !cfg.jump_buttons) ||
                e.new_stock || e.squat || e.ground_motion || e.fall || e.landing ||
                e.dash.grounded || e.dash.dash_attack || e.dodge != DodgeTick::None ||
                e.contact != DodgeContact::None || p.kind == os::PadKind::None) return false;
            for (float v : {s.jump_v_initial_velocity, s.air_jump_v_multiplier})
                if (!(v > 0 && v < 10000)) return false;
            if (!(s.air_jump_h_multiplier >= 0 && s.air_jump_h_multiplier < 10000)) return false;
        }
        if (e.drift_limit && (!e.fall || e.dash.dash_attack || e.dash.grounded ||
            !valid_drift(setup.players[port].stats,*e.drift_limit)))
            return false;
        if (e.ground_motion && (e.fall || e.squat ||
            !ground::valid(setup.players[port].stats,*e.ground_motion))) return false;
        if (e.squat) {
            using Source = FighterEvents::JumpSource;
            const auto& cfg = setup.players[port];
            const auto& s = cfg.stats;
            const auto& q = *e.squat;
            // A continuing jump cannot switch release controls. Check the
            // state at the corrected tick, not the discarded prediction.
            const auto& source = before.squat_source[port];
            if (q.frame == 0 && q.animation_done) return false;
            if (!e.new_stock && q.frame > 0 &&
                (before.squat_ended[port] || (source && *source != q.source))) return false;
            if (e.fall || q.source < Source::Buttons || q.source > Source::CStick ||
                (q.source == Source::Buttons && !cfg.jump_buttons) ||
                !(q.frame >= 0 && std::isfinite(q.frame)) ||
                std::trunc(s.jump_startup_time) != s.jump_startup_time) return false;
            for (float rate : {s.jump_startup_time, s.jump_h_max_velocity, s.jump_v_initial_velocity,
                               s.hop_v_initial_velocity})
                if (!(rate > 0 && rate < 10000)) return false;
            for (float rate : {s.jump_h_initial_velocity, s.ground_to_air_jump_momentum_multiplier})
                if (!(rate >= 0 && rate < 10000)) return false;
        }
        if (e.fall) {
            const auto& stats = setup.players[port].stats;
            if (!std::isfinite(e.fall->vertical)) return false;
            for (float rate : {stats.gravity, stats.terminal_velocity, stats.fast_fall_velocity})
                if (!(rate > 0 && rate < 10000)) return false;
        }
        if (e.resolved_knockback && (e.damage != DamageTick::Impact ||
            setup.rules.hitstun_per_knockback != .4f ||
            !(*e.resolved_knockback >= 0 && *e.resolved_knockback * .4f < 0x1p31f))) return false;
        if (e.facing != -1 && e.facing != 1) return false;
        if (!std::isfinite(e.speed) || !std::isfinite(e.velocity.x) || !std::isfinite(e.velocity.y))
            return false;
        // Reject unknown callback tags before corrected() restores an older
        // frame. In particular, SpecialTurn treats its final branch as After.
        if (e.special < SpecialPhase::Outside || e.special > SpecialPhase::After ||
            e.dodge < DodgeTick::None || e.dodge > DodgeTick::Interrupt ||
            e.origin < DodgeOrigin::Ground || e.origin > DodgeOrigin::Airborne ||
            e.contact < DodgeContact::None || e.contact > DodgeContact::LandPlatform ||
            e.damage < DamageTick::None || e.damage > DamageTick::Interrupt ||
            e.pre_hit > crouch::Pose::SquatRv ||
            (e.cancel && (*e.cancel < Cancel::JumpGrab || *e.cancel > Cancel::DashAttackUpSmash)))
            return false;
        if (e.landing) {
            if (*e.landing < Aerial::Neutral || *e.landing > Aerial::Down) return false;
            // Only a mapped, lagged aerial can enter this policy. A missing
            // duration would give a manual miss zero frames and a hit one.
            const float full = 2.f * landing(setup.players[port].stats,*e.landing);
            if (!(full >= 1.f && full <= 255.f)) return false;
        }
        if (!shield::valid(e.guard) || (e.guard.tick != shield::Tick::None &&
            e.damage != DamageTick::None && e.damage != DamageTick::Interrupt)) return false;
        if (e.damage == DamageTick::Impact && (!(e.base_knockback >= 0) || !std::isfinite(e.base_knockback) ||
            e.damage_points < 0 || !(e.hitlag_multiplier >= 0) || !std::isfinite(e.hitlag_multiplier) ||
            !(e.minimum_hitlag >= 0) || !std::isfinite(e.minimum_hitlag))) return false;
        for (float axis : {p.left_x, p.left_y, p.right_x, p.right_y})
            if (!(axis >= -1 && axis <= 1)) return false;
        for (float trigger : {p.left_trigger, p.right_trigger})
            if (!(trigger >= 0 && trigger <= 1)) return false;
        return p.kind >= os::PadKind::None && p.kind <= os::PadKind::GameCube;
    }

    void resolve(int i, const FighterEvents& e, FighterEffects& out) {
        auto& c = state.controls;
        auto& f = state.fighter[i];
        const auto& cfg = setup.players[i];
        const auto& pad = c.buttons[i].live();
        const auto edges = pad.buttons & ~f.held;
        f.held = pad.buttons;
        const int side = int(pad.left_x >= cfg.flick) - int(pad.left_x <= -cfg.flick);
        const bool flick = side && side != f.direction;
        const bool back = side == -e.facing && flick;
        f.direction = side;
        const crouch::Stick main{pad.left_x, pad.left_y};
        const crouch::Stick secondary = e.secondary_available
            ? crouch::Stick{pad.right_x, pad.right_y} : crouch::Stick{};

        const bool damage = e.damage == DamageTick::Impact || e.damage == DamageTick::Frozen ||
                            e.damage == DamageTick::Release;
        const bool guarding = e.guard.tick != shield::Tick::None ||
                              (e.shield_meter && e.shield_meter->tick == shield::MeterTick::Drain);
        const bool resolving = e.defense.contact || e.defense.guard != defense_input::GuardCheck::None;
        if (damage || guarding || resolving) f.dodge.interrupt();
        if (e.shield_meter)
            out.shield_meter = state.meter[i].update(*e.shield_meter, e.guard.damage);
        // A break takes precedence over the ordinary guard reaction. Clear
        // any previous impact so a later hitlag callback cannot move us.
        if (out.shield_meter && out.shield_meter->broken != shield::Break::None)
            f.guard = {};
        else
            out.guard = f.guard.step(e.guard, main.x, e.can_sdi);
        auto& reaction = state.reactions[i];
        const bool connected = pad.kind != os::PadKind::None;
        const auto damage_stick = connected ? main : crouch::Stick{};
        switch (e.damage) {
        case DamageTick::Impact:
            out.impact = {crouch::knockback(e.pre_hit, e.base_knockback),
                          crouch::victim_hitlag(e.pre_hit, e.damage_points,
                                                e.hitlag_multiplier, e.minimum_hitlag)};
            reaction.begin(damage_stick);
            break;
        case DamageTick::Frozen:
            out.shift = reaction.tick(damage_stick, e.can_sdi);
            break;
        case DamageTick::Release: {
            const auto release = reaction.release(damage_stick, connected ? secondary : crouch::Stick{},
                                                  e.velocity, e.can_steer);
            if (release.consumed) {
                out.shift = release.shift;
                out.launch = release.launch;
            }
            break;
        }
        case DamageTick::None:
        case DamageTick::Interrupt: reaction.reset(); break;
        }

        auto& airborne = state.launches[i];
        if (e.air_release && out.launch) {
            const auto& r = *e.air_release;
            airborne = AirLaunch::from_release(Profile::Legacy, setup.rules, r.knockback, r.axis,
                                               e.velocity, out.launch);
        } else if (e.continue_launch && airborne) {
            airborne->tick(e.hitlag);
            out.decayed_launch = airborne->velocity();
            if (*out.decayed_launch == influence::Velocity{}) airborne.reset();
        } else {
            airborne.reset();
        }

        // Truncate once at action entry. Count ordinary action ticks only,
        // never hitlag, the release callback or a change of pad type.
        auto& stun = state.stun[i];
        if (e.damage == DamageTick::Impact)
            stun = e.resolved_knockback ? int(*e.resolved_knockback * setup.rules.hitstun_per_knockback) : 0;
        if (e.damage == DamageTick::Interrupt || guarding) stun = 0;
        if (!damage && !e.hitlag && stun > 0) --stun;
        auto decision = e.defense;
        // An input timer still advances during a rejected guard request.
        // A confirmed tumble contact may legitimately interrupt hitstun.
        if (stun > 0) decision.guard = defense_input::GuardCheck::None;
        out.defense = state.defense[i].step(decision,pad.buttons,cfg.dodge_buttons,
                                            cfg.jump_buttons,e.facing,main.x,main.y);
        if (out.defense.contact && out.defense.contact->action != tech::Action::MissWall &&
            out.defense.contact->action != tech::Action::MissFloor) stun = 0;
        out.hitstun_ticks = stun;
        bool busy = damage || guarding || resolving || e.hitlag || stun > 0;
        // At the Guard interrupt, spot dodge and roll precede platform
        // pass. An ordinary held-shield tick can reach that interrupt.
        if (e.escape.window != evade::Window::None && !damage && !stun && !e.hitlag &&
            !e.dash.conflicting_action && e.guard.tick == shield::Tick::None &&
            (!out.shield_meter || out.shield_meter->broken == shield::Break::None)) {
            out.escape = evade::select(e.escape,e.facing,main.x,main.y,secondary.x,secondary.y);
            if (out.escape != evade::Request::None) {
                busy = true;
                f.dodge.interrupt();
            }
        }
        if (!busy) {
            switch (e.dodge) {
            case DodgeTick::Begin:
                if (f.dodge.begin(setup.rules, e.origin, e.can_dodge, edges & cfg.dodge_buttons, main.x, main.y))
                    c.buttons[i].consume_live(edges & cfg.dodge_buttons);
                break;
            case DodgeTick::Decay: f.dodge.decay(setup.rules); break;
            case DodgeTick::Replace: f.dodge.replace_velocity(e.velocity.x, e.velocity.y); break;
            case DodgeTick::Hold: break;
            case DodgeTick::Interrupt:
            case DodgeTick::None: f.dodge.interrupt(); break;
            }
            if (f.dodge.active()) {
                busy = true;
                out.contact = f.dodge.contact(setup.rules, e.contact);
                if (f.dodge.active()) out.dodge_velocity = {f.dodge.x(), f.dodge.y()};
            } else if (e.landing) {
                busy = true;
                out.landing_lag = c.l_cancel[i].land(cfg.stats, *e.landing);
            }
        } else if (e.dodge == DodgeTick::Interrupt) f.dodge.interrupt();
        auto& hop = state.short_hop[i];
        auto& source = state.squat_source[i];
        auto& ended = state.squat_ended[i];
        auto end_squat = [&] {
            hop = false;
            source.reset();
            ended = true;
        };
        if (e.squat) {
            source = e.squat->source;
            if (e.squat->frame == 0) {
                hop = false;
                ended = false;
            }
        } else if (source && (!e.hitlag || damage || guarding || resolving || e.special != SpecialPhase::Outside)) {
            // Frozen animation can skip its callback. An actual action
            // change still interrupts startup, including on impact.
            end_squat();
        }
        if (!busy && e.squat && e.special == SpecialPhase::Outside) {
            // KneeBend_Anim runs before IASA. Releasing on takeoff is too
            // late. A prior release stays latched even after pressing again.
            using Source = FighterEvents::JumpSource;
            const auto& q = *e.squat;
            if (q.animation_done || q.frame >= cfg.stats.jump_startup_time) {
                out.takeoff = {Jump::takeoff(cfg.stats,e.speed,main.x,hop),hop,main.x * e.facing <= -.125f};
                end_squat();
            } else if (q.frame == 0) {
                if (q.source == Source::Buttons) c.buttons[i].consume_live(edges & cfg.jump_buttons);
            } else if (e.eligible_press && (e.cancel == Cancel::JumpGrab || e.cancel == Cancel::JumpUpSmash) &&
                       allow(c.switches,*e.cancel,e.state_age) && c.buttons[i].take(e.eligible_press,out.press)) {
                end_squat();
            } else {
                hop |= q.source == Source::Buttons ? !(pad.buttons & cfg.jump_buttons) :
                       (q.source == Source::MainStick ? main.y : pad.right_y) < .3f;
            }
            busy = true;
        }
        if (!busy && e.basic_air_jump && !e.dash.conflicting_action &&
            e.special == SpecialPhase::Outside && e.basic_air_jump->used < cfg.stats.max_jumps) {
            // Ordinary aerial entry replaces both axes, with no carried run speed.
            const auto& s = cfg.stats;
            out.air_jump = {{main.x * s.air_jump_h_multiplier,
                             s.jump_v_initial_velocity * s.air_jump_v_multiplier},
                            e.basic_air_jump->used + 1};
            if (e.basic_air_jump->source == FighterEvents::JumpSource::Buttons)
                c.buttons[i].consume_live(edges & cfg.jump_buttons);
            busy = true;
        }
        if (!busy && e.fall && e.special == SpecialPhase::Outside) {
            // ftCommon_CheckFallFast runs BEFORE gravity. PlCo +0x88/+0x8c
            // (NTSC 1.02): inclusive downward threshold, exclusive tilt age.
            const auto& fall = *e.fall;
            const bool entered = !fall.fast && fall.vertical < 0 &&
                                 main.y <= -.6625f && fall.tilt_age < 4;
            out.fall = {fall.fast || entered ? -cfg.stats.fast_fall_velocity :
                        std::max(fall.vertical - cfg.stats.gravity, -cfg.stats.terminal_velocity),
                        entered};
        }
        out.flash = c.l_cancel[i].flash();

        // Keep the edge detectors current even when another transition wins.
        auto dash = e.dash;
        dash.conflicting_action |= busy || e.special != SpecialPhase::Outside;
        out.dacus = f.dacus.update(dash);
        busy |= out.dacus;
        int facing = e.facing;
        float speed = e.speed;
        out.reversed = c.special[i].sample(busy ? SpecialPhase::Outside : e.special,
                                           side < 0, side > 0, e.reversible, facing, speed);
        if (out.reversed || out.dacus) {
            out.facing = facing;
            out.speed = speed;
        }
        busy |= e.special != SpecialPhase::Outside || e.dash.conflicting_action;
        const bool neutral = std::abs(main.x) <= cfg.neutral;
        const bool jump = e.can_jump && (edges & cfg.jump_buttons);
        const bool turnable = !busy && (e.can_turn || e.can_extend_dash);
        out.turn = c.turn[i].update(turnable, back, neutral, jump, !busy && e.can_pivot);
        // A fresh direction replaces an older pivot. Retain the target facing
        // through the fighter's turn window even if its facing already flipped.
        if (busy || !e.can_pivot_grab || jump || flick)
            f.grab_facing = back && turnable && e.can_pivot_grab && !jump ? side : 0;
        if (f.grab_facing && (edges & cfg.grab_buttons)) {
            out.turn = Turn::PivotGrab;
            out.facing = f.grab_facing;
            out.speed = e.speed;
            f.grab_facing = 0;
            c.turn[i].pending = false;
            c.buttons[i].consume_live(edges & cfg.grab_buttons);
        }
        // Keep a neutral release on this fighter's uninterrupted Dash.
        // A turn-only callback cannot arm a later physics transition.
        const int redash_facing = e.ground_motion ? e.facing : 0;
        const bool eligible = e.can_redash && connected && !busy && !jump &&
                              !e.dash.dash_attack && out.turn == Turn::None &&
                              (!e.ground_motion || e.ground_motion->action == ground::Action::Dash);
        const bool armed = eligible && f.redash_ready && f.redash_facing == redash_facing;
        f.redash_ready = eligible && (neutral || (armed && !side));
        f.redash_facing = f.redash_ready ? redash_facing : 0;
        const bool redash = armed && flick && side == e.facing;
        if (redash && !e.ground_motion) out.turn = Turn::Foxtrot;
        if (out.turn == Turn::ReverseJump) c.buttons[i].consume_live(edges & cfg.jump_buttons);
        if (!busy && out.turn == Turn::None && e.eligible_press &&
            (!e.cancel || (*e.cancel != Cancel::DashAttackUpSmash &&
                           allow(c.switches, *e.cancel, e.state_age))))
            c.buttons[i].take(e.eligible_press, out.press);
        // Ordinary ground physics runs only after action interrupts have lost.
        if (out.press.buttons) f.redash_ready = false;
        if (e.ground_motion && !busy && !jump && !e.dash.dash_attack &&
            out.turn == Turn::None && !out.press.buttons) {
            out.ground_motion = ground::step(cfg.stats,*e.ground_motion,e.speed,main.x,e.facing,redash);
            if (redash && out.ground_motion->transition == ground::Action::Dash)
                out.turn = Turn::Foxtrot;
        }
        // A combined fall callback must apply both axes or neither. Leave
        // older vertical-only callbacks unchanged.
        if (e.drift_limit && out.fall) {
            if (busy || jump || out.turn != Turn::None || out.press.buttons)
                out.fall.reset();
            else
                out.drift_acceleration = air_drift(Profile::Legacy,cfg.stats,*e.drift_limit,e.speed,main.x);
        }
        // A Guard interrupt is allowed during ordinary shield drain. A
        // blocked strike or broken shield always wins over a drop.
        auto& latch = state.drops[i];
        const bool holding = e.shield_meter && e.shield_meter->tick == shield::MeterTick::Drain;
        if (!e.platform_drop || out.escape != evade::Request::None || damage || stun ||
            e.guard.tick != shield::Tick::None ||
            (out.shield_meter && out.shield_meter->broken != shield::Break::None) ||
            (holding && e.platform_drop->action != platform::Action::Guard) ||
            e.dodge != DodgeTick::None || e.special != SpecialPhase::Outside ||
            e.dash.conflicting_action || e.dash.dash_attack || out.dacus || jump ||
            out.turn != Turn::None || out.press.buttons) {
            latch = {};
        } else {
            out.platform_pass = latch.step(*e.platform_drop, main.y, e.hitlag);
        }
    }

    bool process(uint64_t n, const driver::Pads& pads, const Events& event,
                 Effects& out, Controls* already_sampled) {
        out = {};
        if (!started || n != state.frame || n == UINT64_MAX || issued == UINT64_MAX) return false;
        if (legacy) {
            for (int i = 0; i < driver::PLAYERS; ++i)
                if (!valid(i, event[i], pads.player[i], state)) return false;
        }
        auto& checkpoint = history[n % history.size()];
        checkpoint = state;
        ++state.frame;
        state.presentation = ++issued;
        if (!legacy) return true;
        auto& controls = state.controls;
        if (already_sampled) controls = *already_sampled;
        for (int i = 0; i < driver::PLAYERS; ++i) {
            const auto& e = event[i];
            const auto& p = pads.player[i];
            auto& f = state.fighter[i];
            const bool reset = e.new_stock || !e.present || p.kind != f.kind;
            if (e.new_stock || !e.present) {
                state.meter[i] = {};
                state.drops[i] = {};
                state.defense[i] = {};
                state.stun[i] = 0;
                state.reactions[i].reset();
                state.launches[i].reset();
                state.short_hop[i] = false;
                state.squat_source[i].reset();
                state.squat_ended[i] = false;
            } else if (reset) {
                state.reactions[i].rebind(p.kind == os::PadKind::None ? crouch::Stick{} :
                                          crouch::Stick{p.left_x, p.left_y});
            }
            if (reset) {
                f = {};
                controls.reset(i);
                // Corrected ticks already sampled the current pad. Use
                // the pre-tick hold to distinguish a genuinely new edge.
                const auto& prior = checkpoint->controls;
                const auto& sample = e.present ? prior.buttons[i].live() : p;
                if (sample.kind == p.kind && sample.kind != os::PadKind::None) {
                    f.held = sample.buttons;
                    controls.buttons[i].clear_fighter(sample);
                }
                if (e.new_stock || !e.present) state.defense[i].previous = f.held;
                if (e.present) controls.l_cancel[i] = prior.l_cancel[i];
                else controls.l_cancel[i].push(p);
                controls.l_cancel[i].clear_fighter();
            }
            if (!e.present) continue;
            f.kind = p.kind;
            if (!already_sampled || reset) {
                controls.buttons[i].push(p);
                controls.l_cancel[i].push(p,e.hitlag);
            }
            resolve(i,e,out[i]);
        }
        if (already_sampled) *already_sampled = controls;
        return true;
    }

public:
    // The network handshake validates the whole descriptor. Validate the
    // gameplay subset here as well for local callers without a network session.
    bool start(const mu_net::SessionDescriptor& d, const MatchSetup& cfg = {}) {
        const bool use_legacy = d.profile == Profile::Legacy;
        if ((!use_legacy && d.profile != Profile::Vanilla) || d.manual_l_cancel > 3 ||
            d.cancel_switches > 31 || (!use_legacy && (d.manual_l_cancel || d.cancel_switches)))
            return false;
        const auto& rules = cfg.rules;
        if (use_legacy && (!(rules.air_dodge_speed > 0 && rules.air_dodge_speed < 10000) ||
                           !(rules.air_dodge_decay >= 0 && rules.air_dodge_decay <= 1) ||
                           !(rules.air_dodge_landing_lag >= 0 && rules.air_dodge_landing_lag < 10000)))
            return false;
        State fresh{};
        for (int i = 0; i < driver::PLAYERS; ++i) {
            if (!use_legacy) {
                if (d.action_buffer[i]) return false;
                continue;
            }
            const auto& p = cfg.players[i];
            if (!(0 <= p.neutral && p.neutral < p.flick && p.flick <= 1) ||
                !fresh.controls.buttons[i].configure(d.action_buffer[i])) return false;
            for (auto side : {Aerial::Neutral, Aerial::Forward, Aerial::Back, Aerial::Up, Aerial::Down}) {
                const auto lag = landing(p.stats, side);
                if (!(lag >= 0 && lag < 5000)) return false;
            }
            fresh.controls.l_cancel[i].configure(d.manual_l_cancel & (1u << i));
        }
        const auto m = d.cancel_switches;
        fresh.controls.switches = {bool(m&1), bool(m&2), bool(m&4), bool(m&8), bool(m&16)};
        setup = cfg;
        state = fresh;
        for (auto& slot : history) slot.reset();
        legacy = use_legacy;
        started = true;
        return true;
    }
    uint64_t frame() const { return state.frame; }
    // Attach this transient token to the untinted picture and its coverage.
    // No host address or sequence number goes on the wire or into guest RAM.
    struct Picture {
        const RuntimeAdapter* owner = nullptr;
        uint64_t frame = 0, id = 0;
    };
    Picture picture() const {
        if (!started || !state.frame) return {};
        return {this, state.frame, state.presentation};
    }
    using Tints = std::array<LCancelFlash,driver::PLAYERS>;
    bool tints(Picture picture, Tints& out) const {
        out = {};
        if (!started || picture.owner != this || !picture.frame || picture.frame > state.frame) return false;
        const auto& older = history[picture.frame % history.size()];
        const auto* frame = picture.frame == state.frame ? &state : older ? &*older : nullptr;
        if (!frame || frame->frame != picture.frame || frame->presentation != picture.id) return false;
        if (legacy) {
            for (int i = 0; i < driver::PLAYERS; ++i) out[i] = frame->controls.l_cancel[i].flash();
        }
        return true;
    }
    bool can_restore(uint64_t n) const {
        const auto& slot = history[n % history.size()];
        return started && n <= frame() && slot && slot->frame == n;
    }
    bool restore(uint64_t n) {
        if (!can_restore(n)) return false;
        state = *history[n % history.size()];
        for (auto& slot : history) if (slot && slot->frame > n) slot.reset();
        return true;
    }
    // The hit resolver calls this at each named operation, before using
    // the returned scalar in the next one. The caller owns staling, order,
    // percent, rounding and fighter-specific effects. Only use immutable
    // session rules here. On rewind the driver has already restored but
    // the adapter still holds the previous head until it validates events.
    std::optional<float> hit_modifier(attack::Modifier source, float before, float applied) const {
        if (!started) return {};
        if (!legacy) return applied;
        if (!std::isfinite(before) || !std::isfinite(applied)) return {};
        return attack::select(Profile::Legacy, source, before, applied);
    }

    // Offline traces or a guest action callback. Never edit the pad sample.
    bool tick(uint64_t n, const driver::Pads& pads, const Events& event, Effects& out) {
        return process(n,pads,event,out,nullptr);
    }
    // DriverMatch has already sampled the controls for wire tick n, including
    // hitlag. Rewind this timeline once if the peer is correcting an old tick.
    bool corrected(int n, Controls& pushed, const Events& event, Effects& out) {
        out = {};
        if (!started || !legacy || n < 1) return false;
        // Only consume the controls of this session. An accidental rematch
        // reuse must fail before invalidating any newer checkpoints.
        const auto& expected = state.controls.switches;
        const auto& supplied = pushed.switches;
        if (expected.jump_grab != supplied.jump_grab || expected.jump_up_smash != supplied.jump_up_smash ||
            expected.glide_toss != supplied.glide_toss || expected.teeter_cancel != supplied.teeter_cancel ||
            expected.taunt_cancel != supplied.taunt_cancel) return false;
        const uint64_t at = uint64_t(n - 1);
        if (at != frame() && !can_restore(at)) return false;
        const auto& before = at == frame() ? state : *history[at % history.size()];
        driver::Pads pads{};
        for (int i = 0; i < driver::PLAYERS; ++i) {
            if (pushed.buttons[i].frames() != state.controls.buttons[i].frames() ||
                pushed.l_cancel[i].manual() != state.controls.l_cancel[i].manual()) return false;
            pads.player[i] = pushed.buttons[i].live();
            if (!valid(i, event[i], pads.player[i], before)) return false;
        }
        if (at != frame() && !restore(at)) return false;
        return process(at,pads,event,out,&pushed);
    }

    // At the real driver boundary, hand the exact same pad object to the
    // guest in both profiles. Only Legacy dispatches simulation-side effects.
    template<class Apply>
    driver::Step drive(const driver::Pads& pads, const Events& event, Apply apply) {
        const auto at = driver::frame();
        Effects effects{};
        if (!tick(at,pads,event,effects)) return driver::Step::Not_started;
        driver::capture();
        if (legacy) apply(effects);
        const auto result = driver::step(pads);
        if (result != driver::Step::Done) {
            if (!driver::restore(at) || !restore(at)) started = false;
        }
        return result;
    }
    bool rewind(uint64_t n) {
        return can_restore(n) && driver::restore(n) && restore(n);
    }
};
} // namespace gameplay
