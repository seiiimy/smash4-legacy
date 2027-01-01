// SPDX-License-Identifier: GPL-3.0-or-later
// clang++ -std=c++20 -O2 -ffp-contract=off -Iruntime/ppc tests/game/movement_parity.cpp -o parity
// Run parity --write trace.txt on one host and parity --compare trace.txt on another.
// Synthetic two-seat callbacks and world integration, real Legacy adapter and history.
#include "../../game/runtime_adapter.h"
#include <bit>
#include <cfenv>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <limits>
#include <string_view>
#include <iterator>

namespace {
using namespace gameplay;
constexpr unsigned depth = 7, ticks = 28 * 40;
constexpr const char* names[] = {"tick", "seat", "stick_x", "stick_y", "buttons", "acceleration",
    "entry_impulse", "transition", "walk_x0", "run_x4", "vx", "vy", "x", "fast", "lag", "flash_green", "flash_amount"};
using Row = std::array<uint32_t, std::size(names)>;
using Frame = std::array<Row, 2>;
using Tape = std::array<Frame, ticks>;
struct Body { float x = 0, vx = 0, vy = 0; bool fast = false; };
using World = std::array<Body, 2>;

[[noreturn]] void fail(unsigned tick, const char* why) {
    std::fprintf(stderr, "tick %u: %s\n", tick, why);
    std::exit(1);
}
uint32_t bits(float x) {
    return std::bit_cast<uint32_t>(x);
}
void check_math() {
    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
    volatile float one = 1, half = 0x1p-24f, a = 1 + 0x1p-23f, b = 1 - 0x1p-23f;
    if (std::fegetround() != FE_TONEAREST || bits(one + half) != 0x3f800000 ||
        bits(-0.f) != 0x80000000 || bits(a*b - one) != 0 ||
        bits(std::fma(float(a), float(b), -float(one))) != bits(-0x1p-46f))
        fail(0, "binary32 rounding or contraction");
}
void start(RuntimeAdapter& adapter) {
    mu_net::SessionDescriptor d{};
    d.profile = Profile::Legacy;
    d.manual_l_cancel = 3;
    MatchSetup setup{};
    setup.rules.air_dodge_speed = 3;
    for (auto& p : setup.players) {
        p.flick = .7f;
        p.neutral = .2f;
        auto& s = p.stats;
        s.walk_accel_mul = .073f; s.walk_accel_base = .041f; s.walk_max_vel = 1.09f;
        s.dash_initial_velocity = 1.47f; s.dash_accel_mul = .11f; s.dash_accel_base = .19f;
        s.dash_max_velocity = 1.93f; s.ground_friction = .083f;
        s.air_drift_max = 1.21f; s.air_drift_stick_mul = .121f;
        s.aerial_drift_base = .023f; s.aerial_friction = .018f;
        s.gravity = .133f; s.terminal_velocity = 1.1f; s.fast_fall_velocity = 2.09f;
        s.landingairn_lag = 13.5f;
    }
    if (!adapter.start(d, setup)) fail(0, "adapter start");
}

Frame advance(RuntimeAdapter& adapter, World& world, unsigned tick, bool prediction) {
    using Action = ground::Action;
    using Check = ground::Check;
    driver::Pads pads{{{os::PadKind::GameCube}, {os::PadKind::Pro}}};
    Events events{};
    const unsigned t = tick % 28, lap = tick / 28;
    for (unsigned i : {0u, 1u}) {
        auto& pad = pads.player[i];
        auto& e = events[i];
        auto& w = world[i];
        e.present = true;
        e.facing = (lap + i) % 2 ? -1 : 1;
        e.speed = w.vx;
        const float fine = .21f + .013f * float((tick * 17 + i * 7) % 38);
        const float x = t < 6 ? fine : t < 11 ? .93f : t < 13 ? 0.f : t < 18 ? -fine : fine;
        pad.left_x = e.facing * (prediction ? -.83f : x);
        if (t < 13 || t == 27) {
            ground::Snapshot g{Action::Walk, i ? .82f : .97f, 2.02f, .919f};
            if (t == 6) { g.check = Check::ForwardDash; g.tilt_age = 0; }
            if (t == 7) { g.action = Action::Dash; g.check = Check::Run; }
            if (t >= 8 && t <= 11) g.action = Action::Run;
            if (t == 11) g.check = Check::Brake;
            if (t == 12) g.action = Action::RunBrake;
            if (t == 27) g.action = Action::Wait;
            e.ground_motion = g;
        } else if (t == 26) e.landing = Aerial::Neutral;
        else {
            if (t == 13) { w.vy = .63f; w.fast = false; }
            if (t == 20 && ((lap + i) % 2 == 0) != prediction) pad.buttons = os::PAD_R;
            if (t == 21 && ((lap + i) % 2 == 1) != prediction) pad.left_y = -.71f;
            e.fall = {w.vy, 1, w.fast};
            e.drift_limit = 1.17f;
        }
    }
    Effects fx{};
    if (!adapter.tick(tick, pads, events, fx)) fail(tick, "adapter tick");
    Frame rows{};
    for (unsigned i : {0u, 1u}) {
        const auto& pad = pads.player[i];
        const auto& out = fx[i];
        const auto& e = events[i];
        auto& w = world[i];
        if (bool(e.ground_motion) != bool(out.ground_motion) || bool(e.fall) != bool(out.fall) ||
            bool(e.fall) != bool(out.drift_acceleration) || bool(e.landing) != bool(out.landing_lag))
            fail(tick, "missing motion result");
        const auto g = out.ground_motion.value_or(ground::Motion{});
        const float accel = out.drift_acceleration.value_or(g.acceleration);
        w.vx += accel + g.entry_impulse;
        w.x += w.vx;
        w.vy = out.fall ? out.fall->vertical : 0;
        w.fast = out.fall && (w.fast || out.fall->entered);
        if (!std::isfinite(w.x) || !std::isfinite(w.vx) || !std::isfinite(w.vy)) fail(tick, "nonfinite movement");
        if (!prediction && t == 26 && *out.landing_lag != ((lap + i) % 2 ? 13.5f : 6.f))
            fail(tick, "landing timer crossed a correction incorrectly");
        if (!prediction && t == 21 && w.fast != bool((lap + i) % 2))
            fail(tick, "fast fall");
        rows[i] = {tick, i, bits(pad.left_x), bits(pad.left_y), pad.buttons, bits(accel),
            bits(g.entry_impulse), g.transition ? 1u + unsigned(*g.transition) : 0u,
            bits(g.walk_x0.value_or(0)), bits(g.run_x4.value_or(0)), bits(w.vx), bits(w.vy), bits(w.x),
            uint32_t(w.fast), bits(out.landing_lag.value_or(0)), bits(out.flash.g), bits(out.flash.amount)};
    }
    return rows;
}

void compare(const Row& actual, const Row& expected, const char* source) {
    for (unsigned k = 0; k < actual.size(); ++k) if (actual[k] != expected[k]) {
        std::fprintf(stderr, "%s tick %u P%u %s expected %08x got %08x\n",
            source, actual[0], actual[1] + 1, names[k], expected[k], actual[k]);
        std::exit(1);
    }
}
uint64_t replay(Tape& tape, bool rewind) {
    uint64_t hash = 14695981039346656037ull;
    RuntimeAdapter adapter;
    start(adapter);
    World world{};
    for (unsigned at = 0; at < ticks; at += depth) {
        if (rewind) {
            const auto saved = world;
            bool changed = false;
            for (unsigned n = at; n < at + depth; ++n) {
                const auto wrong = advance(adapter, world, n, true);
                for (unsigned i : {0u, 1u})
                    changed |= wrong[i][10] != tape[n][i][10] || wrong[i][11] != tape[n][i][11];
            }
            if (!changed) fail(at, "prediction did not alter velocity");
            if (adapter.frame() != at + depth || !adapter.restore(at)) fail(at, "restore");
            world = saved;
        }
        for (unsigned n = at; n < at + depth; ++n) {
            const auto now = advance(adapter, world, n, false);
            // FNV-1a in fixed byte order, never native structs or presentation IDs.
            for (const auto& row : now) for (auto word : row)
                for (unsigned shift = 0; shift < 32; shift += 8)
                    hash = (hash ^ uint8_t(word >> shift)) * 1099511628211ull;
            if (!rewind) tape[n] = now;
            else for (unsigned i : {0u, 1u}) compare(now[i], tape[n][i], "rollback");
        }
    }
    return hash;
}
} // namespace

int main(int argc, char** argv) {
    const bool write = argc == 3 && std::string_view(argv[1]) == "--write";
    if (!write && !(argc == 3 && std::string_view(argv[1]) == "--compare")) {
        std::fputs("usage: parity --write|--compare TRACE\n", stderr);
        return 2;
    }
    check_math();
    static Tape tape;
    const auto hash = replay(tape, false);
    if (hash != replay(tape, true)) fail(ticks, "replay hash");
    std::fstream file(argv[2], write ? std::ios::out : std::ios::in);
    if (!file) fail(0, "open trace");
    if (write) file << std::hex << std::setfill('0');
    else file >> std::hex;
    for (const auto& frame : tape) for (const auto& row : frame) {
        Row expected{};
        for (unsigned k = 0; k < row.size(); ++k) {
            if (write) file << std::setw(8) << row[k] << (k + 1 == row.size() ? '\n' : ' ');
            else if (!(file >> expected[k])) fail(row[0], names[k]);
        }
        if (!write) compare(row, expected, "host");
    }
    if (write) {
        file.close();
        if (!file) fail(ticks, "write trace");
    } else if (!(file >> std::ws).eof() || file.bad()) fail(ticks, "extra trace data");
    std::printf("synthetic movement ticks=%u seats=2 depth=%u corrections=%u fnv64=%016llx\n",
        ticks, depth, ticks / depth, static_cast<unsigned long long>(hash));
}
