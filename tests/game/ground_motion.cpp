// SPDX-License-Identifier: GPL-3.0-or-later
#include "../../game/runtime_adapter.h"
#include "../../host/fighter_binding.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>

namespace {
using namespace gameplay;
using ground::Action;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"failure at %d\n",__LINE__); std::exit(1); } } while (0)
unsigned checks, corrections;

// The host supplies eligibility and the pre-step floor speed. Reproduce
// the 0/14 input and its neighbors without encoding fighter-specific ages.
void repeated_dash(int port, int face, int second) {
    MatchSetup cfg{};
    cfg.rules.air_dodge_speed = 3.1f;
    for (auto& player : cfg.players) {
        player.flick = .7f;
        player.neutral = .2f;
        player.jump_buttons = os::PAD_X;
        auto& p = player.stats;
        p.walk_max_vel = 1;
        p.dash_initial_velocity = 1.25f;
        p.dash_max_velocity = 1.5f;
        p.dash_accel_mul = .125f;
        p.ground_friction = .03125f;
    }
    mu_net::SessionDescriptor d{};
    d.profile = Profile::Legacy;
    RuntimeAdapter a;
    CHECK(a.start(d,cfg));
    driver::Pads pads{{{os::PadKind::GameCube},{os::PadKind::Pro}}};
    auto& pad = pads.player[port];
    const auto original = pad.kind;
    const host::FighterSeats seats{{{0,11},{1,11}}};
    const host::FighterOwners owners{host::FighterKey{seats[0],0},host::FighterKey{seats[1],0x10000}};
    FighterEvents e{};
    e.present = true;
    e.facing = face;
    e.ground_motion = {Action::Wait,1,3,1,ground::Check::ForwardDash,0};
    auto tick = [&](float x, bool correction=false) {
        pad.left_x = x*face;
        host::FighterCallbacks callbacks{};
        const int index = (int(a.frame()) + int(correction)) % 2;
        FighterEvents other{};
        other.present = true;
        callbacks[index] = host::FighterCallback{*owners[port],e};
        callbacks[1-index] = host::FighterCallback{*owners[1-port],other};
        const auto bound = host::bind_fighters(seats,owners,callbacks,owners);
        CHECK(bound);
        Effects out{};
        if (correction) {
            Controls pushed{};
            pushed.push(pads,{});
            CHECK(a.corrected(second+1,pushed,bound->events,out));
        } else CHECK(a.tick(a.frame(),pads,bound->events,out));
        CHECK(out[1-port].turn == Turn::None && !out[1-port].ground_motion);
        return bound->callback_order(out)[index];
    };
    const auto first = tick(1);
    CHECK(first.ground_motion && first.ground_motion->transition == Action::Dash &&
          first.ground_motion->entry_impulse == face*1.25f);
    e.ground_motion = {Action::Dash,1,3,1,ground::Check::Run,0xfe};
    e.speed = face*.875f;
    e.can_redash = true;
    for (int t=1; t<second; ++t) {
        auto wait = tick(0);
        CHECK(wait.turn == Turn::None && wait.ground_motion && !wait.ground_motion->transition);
    }
    e.ground_motion->tilt_age = 0;
    auto expect_entry = [&](const FighterEffects& out, float impulse) {
        CHECK(out.turn == Turn::Foxtrot && out.ground_motion &&
              out.ground_motion->transition == Action::Dash &&
              out.ground_motion->entry_impulse == face*impulse &&
              out.ground_motion->acceleration == 0 && !out.ground_motion->run_x4);
    };
    const auto direct = tick(1);
    expect_entry(direct,.375f);
    const auto held = tick(1);
    CHECK(held.turn == Turn::None && held.ground_motion && held.ground_motion->transition == Action::Run);
    // Roll back an entire seven-tick no-flick prediction, then reverse
    // the correction. A turn label without a movement transition fails.
    CHECK(a.restore(second));
    for (int k=0;k<7;++k) CHECK(tick(0).turn == Turn::None);
    const auto replay = tick(1,true);
    expect_entry(replay,.375f);
    CHECK(replay.ground_motion == direct.ground_motion);
    const auto omitted = tick(0,true);
    CHECK(omitted.turn == Turn::None && omitted.ground_motion && !omitted.ground_motion->transition);
    e.ground_motion->tilt_age = 1;
    e.ground_motion->traction = .5f;
    expect_entry(tick(.8f,true),.1875f);
    auto ordinary = [&](float x) {
        const auto result = tick(x,true);
        CHECK(result.turn == Turn::None && result.ground_motion &&
              result.ground_motion->transition == Action::Run);
    };
    ordinary(.79f);
    e.ground_motion->tilt_age = 2;
    ordinary(1);
    e.ground_motion->tilt_age = 0;
    e.can_redash = false;
    ordinary(1);
    e.can_redash = true;
    e.new_stock = true;
    ordinary(1);
    e.new_stock = false;
    pad.kind = os::PadKind::GamePad;
    ordinary(1);
    pad.kind = original;
    e.hitlag = true;
    CHECK(!tick(1,true).ground_motion);
    e.hitlag = false;
    e.dash.dash_attack = true;
    CHECK(!tick(1,true).ground_motion);
    e.dash.dash_attack = false;
    e.eligible_press = os::PAD_A;
    pad.buttons = os::PAD_A;
    const auto attack = tick(1,true);
    CHECK(attack.press.buttons == os::PAD_A && !attack.ground_motion && attack.turn == Turn::None);
    e.eligible_press = 0;
    e.can_jump = true;
    pad.buttons = os::PAD_X;
    CHECK(!tick(1,true).ground_motion);
    pad.buttons = 0;
    e.can_jump = false;
    e.facing = -face;
    ordinary(-1);
    e.facing = face;
    CHECK(a.restore(second-1));
    e.can_redash = false;
    CHECK(tick(0).turn == Turn::None);
    e.can_redash = true;
    ordinary(1);
    d.profile = Profile::Vanilla;
    CHECK(a.start(d));
    CHECK(!tick(0).ground_motion);
    const auto vanilla = tick(1);
    CHECK(vanilla.turn == Turn::None && !vanilla.ground_motion);
}


void exercise(const Parameters& p, int port) {
    MatchSetup setup{};
    setup.rules.air_dodge_speed = 3.1f;
    for (auto& player : setup.players) player.flick = .7f;
    setup.players[port].stats = p;
    setup.players[port].jump_buttons = os::PAD_X;
    mu_net::SessionDescriptor d{};
    d.profile = Profile::Legacy;
    RuntimeAdapter a;
    CHECK(a.start(d,setup));
    driver::Pads pads{{{os::PadKind::GameCube},{os::PadKind::Pro}}};
    auto& pad = pads.player[port];
    Events events{};
    auto& e = events[port];
    e.present = true;
    Effects effects{};
    auto tick = [&] {
        CHECK(a.tick(a.frame(),pads,events,effects));
        CHECK(!effects[1-port].ground_motion);
        return effects[port].ground_motion;
    };
    CHECK(!tick());
    const float max = p.walk_max_vel, friction = p.ground_friction;
    const float accel = p.walk_accel_mul + p.walk_accel_base;
    for (float sign : {-1.f,1.f}) {
        e.facing = int(sign);
        auto expect = [&](Action action, float speed, float stick, float traction,
                          float scale, float delta) {
            e.speed = sign * speed;
            pad.left_x = sign * stick;
            e.ground_motion = {action,traction,3.f,scale};
            auto motion = tick();
            CHECK(motion && motion->acceleration == sign * delta);
            if (action == Action::Walk)
                CHECK(motion->walk_x0 && *motion->walk_x0 == pad.left_x * max * scale * 1.3f);
            else CHECK(!motion->walk_x0);
            ++checks;
        };
        expect(Action::Wait,max,1,1,1,-friction);
        expect(Action::Wait,std::nextafter(max,10.f),1,1,1,-2*friction);
        expect(Action::Wait,friction/2,1,1,1,-friction/2);
        expect(Action::Wait,friction/2,1,.5f,1,-friction/4);
        expect(Action::Walk,max+1,0,1,1,-friction);
        expect(Action::Walk,0,1,1,1,accel);
        expect(Action::Walk,-max,1,1,1,accel);
        expect(Action::Walk,max/2,1,1,1,accel/4);
        expect(Action::Walk,0,1,.5f,.5f,accel/4);
        expect(Action::Walk,max,1,1,1,0);
        expect(Action::Walk,max+.01f,1,1,1,max-(max+.01f));
        expect(Action::Walk,max+1,1,2,1,-friction);
        expect(Action::Walk,4,1,.5f,1,-.5f);
        expect(Action::Walk,0,1,0,1,0);
    }

    // Skip interrupted physics, but retain the live input edge history.
    e.hitlag = true; CHECK(!tick()); e.hitlag = false;
    e.damage = DamageTick::Impact; CHECK(!tick()); e.damage = DamageTick::None;
    e.dash.conflicting_action = true; CHECK(!tick()); e.dash.conflicting_action = false;
    e.can_jump = true; pad.buttons = os::PAD_X; CHECK(!tick());
    e.can_jump = false; pad.buttons = 0;
    e.speed = 0;
    e.ground_motion = {Action::Walk,1,3,1};
    const int first = int(a.frame()) + 1;
    auto predicted = tick();
    CHECK(predicted && predicted->acceleration == accel);
    auto old = a.picture();
    Controls pushed{};
    pad.left_x = -1;
    pushed.push(pads,{});
    e.ground_motion->traction = std::numeric_limits<float>::quiet_NaN();
    CHECK(!a.corrected(first,pushed,events,effects) && a.picture().id == old.id);
    e.ground_motion = {Action::Walk,.5f,3,1};
    e.fall = {0,0,false};
    CHECK(!a.corrected(first,pushed,events,effects) && a.picture().id == old.id);
    e.fall.reset();
    e.speed = -max/2;
    CHECK(a.corrected(first,pushed,events,effects) && a.picture().id != old.id);
    CHECK(effects[port].ground_motion && effects[port].ground_motion->acceleration == -accel/8);
    ++corrections;
    d.profile = Profile::Vanilla;
    CHECK(a.start(d) && !tick());
}
}

int main(int argc, char** argv) {
    CHECK(argc == 1 || argc == 2);
    for (int port : {0,1}) for (int face : {-1,1}) for (int t : {13,14,15})
        repeated_dash(port,face,t);
    if (argc == 2) {
        std::ifstream input(argv[1]);
        Table table;
        CHECK(table.load(input));
        for (const auto& f : table.fighters)
            for (int port : {0,1}) exercise(f.stats,port);
    } else {
        Parameters p{};
        p.walk_max_vel = 1;
        p.walk_accel_mul = .125f;
        p.walk_accel_base = .0625f;
        p.ground_friction = .0625f;
        for (int port : {0,1}) exercise(p,port);
    }
    std::printf("PASS %u ground motion checks, %u corrections, gameplay_accepted=0\n",checks,corrections);
}
