// SPDX-License-Identifier: GPL-3.0-or-later
// US v304. Use the roster_match link inputs with this entry point instead.
// landing_window_match IMAGE PADS GAME stock|auto SCRIPT_ID KIND1 KIND2 UP1 UP2 n:25:17 [f:...:...]
// UP is independently supplied startup. Each strike is a zero-based tick
// after the neutral capture, separately for P1 and P2. Keep stdout private.
// The paired Python reader checks the actual motion IDs and native lag.
#include "motion_probe.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

namespace {
constexpr U base = 3253, length = 96, stride = 8;
static_assert(2 + (length - 1) / stride + 1 <= MOST_CAPTURES);
Script script;
Event begin;
U up[2];

struct Trial {
    std::string_view side = "plain";
    U hit[2]{length, length};
};
constexpr std::string_view sides[]{"n", "f", "b", "hi", "lw"};
using Trace = std::array<Event, length>;

W number(std::string_view token, W limit, int radix = 10) {
    W v{};
    const auto end = token.data() + token.size();
    const auto result = std::from_chars(token.data(), end, v, radix);
    if (result.ec != std::errc{} || result.ptr != end || v > limit)
        std::exit(2);
    return v;
}

Event tick(const Trial& trial, U k, U jumpSeat = PLAYERS) {
    need(k < length && frame() == base + k, "tick boundary");
    auto p = script.at(base + k);
    for (U s = 0; s < PLAYERS; ++s) {
        auto& pad = p.player[s];
        need(pad.kind == (s ? os::PadKind::Pro : os::PadKind::GamePad), "pad changed");
        pad = os::Pad{pad.kind};
        if (k == 0 || jumpSeat == s)
            pad.buttons = os::PAD_X;
        if (k == trial.hit[s]) {
            need(!pad.buttons, "overlapping input");
            pad.buttons = os::PAD_A;
            const float inward = s ? -1.f : 1.f;
            if (trial.side == "f") pad.left_x = inward;
            if (trial.side == "b") pad.left_x = -inward;
            if (trial.side == "hi") pad.left_y = 1;
            if (trial.side == "lw") pad.left_y = -1;
        }
    }
    need(step(p) == Step::Done && frame() == base + k + 1, "step");
    auto e = sample();
    for (U s = 0; s < PLAYERS; ++s)
        need(e.fighters[s].a.handle == begin.fighters[s].a.handle &&
             e.fighters[s].a.kind == begin.fighters[s].a.kind, "seat changed");
    return e;
}

void rewindTo(U k, const Trace& trace) {
    need(restore(base + k) && frame() == base + k && sample() == (k ? trace[k - 1] : begin),
         "restored state differs");
}

void jump(const Body& b, U s, U k) {
    const auto floor = std::bit_cast<float>(begin.fighters[s].y);
    const auto y = std::bit_cast<float>(b.y);
    if (k < up[s])
        need(b.a.status == 10 && b.a.motion == 24 && y == floor && vertical(b) == 0, "jump startup");
    else
        need(b.a.status == 11 && b.a.motion == 26 && y > floor && vertical(b) > 0, "short takeoff");
}

// Returning to the original floor must coincide with the actual native
// landing transition. No inferred contacts from a timer or motion alone.
U contact(const Trial& trial, const Trace& trace, U s) {
    const U hit = trial.hit[s];
    const auto floor = std::bit_cast<float>(begin.fighters[s].y);
    for (U k = 0; k <= up[s]; ++k)
        jump(trace[k].fighters[s], s, k);
    for (U k = up[s] + 1; k < length; ++k) {
        const auto& b = trace[k].fighters[s];
        const float y = std::bit_cast<float>(b.y);
        if (y <= floor) {
            if (y != floor || vertical(b) != 0 || b.a.clock != 0)
                return 0;
            if (hit == length)
                return b.a.status == 22 || b.a.status == 23 ? k : 0;
            return k > hit && b.a.status == 24 ? k : 0;
        }
        if (k >= hit && (b.a.status != 52 || b.a.motion != trace[hit].fighters[s].a.motion))
            return 0;
        if (k < hit && b.a.status != 11)
            return 0;
    }
    return 0;
}

// Each X is a separate one-tick experiment. An earlier press buffered
// until a later frame is not an immediate response. Use at most twelve
// baseline captures per seat, retaining the original neutral checkpoint.
bool probe(const Trial& trial, const Trace& trace, U j, U s, U land) {
    rewindTo(0, trace);
    for (U k = 0; k < land; ++k)
        need(tick(trial, k) == trace[k], "approach repeat");
    const U after = std::max(6u, up[s]);
    U anchor = land;
    for (U at = land; at + after < length; ++at) {
        if ((at - land) % stride == 0) {
            anchor = at;
            capture();
        }
        auto back = [&] {
            rewindTo(anchor, trace);
            for (U k = anchor; k < at; ++k)
                need(tick(trial, k) == trace[k], "probe prefix");
        };
        Event expected[7]{};
        expected[0] = tick(trial, at, s);
        report(1 + s, j, int(at), expected[0]);
        const auto& a = expected[0].fighters[s].a;
        if (a.status != 10) {
            if (a.status != 24 || a.motion != trace[land].fighters[s].a.motion)
                return false;
            back();
            need(tick(trial, at) == trace[at], "rejected edge contaminated baseline");
            continue;
        }
        if (at == land)
            return false;
        jump(expected[0].fighters[s], s, 0);
        for (U n = 1; n <= after; ++n) {
            auto e = tick(trial, at + n);
            if (n <= up[s])
                jump(e.fighters[s], s, n);
            if (n < 7)
                expected[n] = e;
            report(1 + s, j, int(at + n), e);
        }
        back();
        capture();
        for (U n = 0; n < 7; ++n) {
            auto predicted = tick(trial, at + n);
            need(predicted == trace[at + n], "prediction not baseline");
            if (!n)
                need(predicted.fighters[s].a.status != 10, "unchanged prediction");
        }
        rewindTo(at, trace);
        for (U n = 0; n < 7; ++n) {
            auto e = tick(trial, at + n, n ? PLAYERS : s);
            need(e == expected[n], "corrected step");
            report(3 + s, j, int(at + n), e);
        }
        std::printf("window %u %u %u %u\n", j, s, land, at);
        return true;
    }
    return false;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 11 || argc > 15)
        return 2;
    const auto mode = std::string_view(argv[4]);
    const auto id = number(argv[5], std::numeric_limits<W>::max(), 16);
    const U kinds[] = {U(number(argv[6], 57)), U(number(argv[7], 57))};
    up[0] = U(number(argv[8], 9));
    up[1] = U(number(argv[9], 9));
    if ((mode != "stock" && mode != "auto") || !id || !up[0] || !up[1])
        return 2;
    const U count = U(argc - 9); // includes the unmodified short hop
    Trial trials[6]{};
    for (U j = 1; j < count; ++j) {
        std::string_view text = argv[9 + j];
        auto& trial = trials[j];
        const auto first = text.find(':'), second = text.find(':', first + 1);
        if (first == text.npos || second == text.npos)
            return 2;
        trial.side = text.substr(0, first);
        if (std::find(std::begin(sides), std::end(sides), trial.side) == std::end(sides))
            return 2;
        for (U previous = 1; previous < j; ++previous)
            if (trial.side == trials[previous].side)
                return 2;
        trial.hit[0] = U(number(text.substr(first + 1, second - first - 1), length - 9));
        trial.hit[1] = U(number(text.substr(second + 1), length - 9));
        if (trial.hit[0] <= up[0] || trial.hit[1] <= up[1])
            return 2;
    }
    std::string error;
    need(script.read(argv[2], error) && script.id == id, "recording");
    os::Options opt{};
    opt.game = argv[3];
    opt.legacy_profile = opt.legacy_auto_landing = mode == "auto";
    need(*opt.game && opt.valid_landing() && start(argv[1], opt), "full boot");
    for (U k = 0; k < base; ++k)
        need(frame() == k && step(script.at(k)) == Step::Done && frame() == k + 1, "approach");
    capture_window_start();
    begin = sample();
    for (U s = 0; s < PLAYERS; ++s) {
        const auto& b = begin.fighters[s];
        need(b.a.kind == kinds[s] && b.a.status == 0 && vertical(b) == 0, "selection or nonidle");
    }
    need(begin.fighters[0].a.handle != begin.fighters[1].a.handle, "duplicate owner");
    std::printf("landing-window 1 %s %016llX %u %u %u %u %u\n", argv[4],
                (unsigned long long)script.id, kinds[0], kinds[1], up[0], up[1], count);
    static Trace traces[6];
    U passed = 0;
    for (U j = 0; j < count; ++j) {
        auto& trace = traces[j];
        const auto& trial = trials[j];
        rewindTo(0, trace);
        std::printf("trial %u %.*s %u %u\n", j, int(trial.side.size()), trial.side.data(),
                    trial.hit[0], trial.hit[1]);
        report(0, j, -1, begin);
        for (U k = 0; k < length; ++k) {
            trace[k] = tick(trial, k);
            report(0, j, int(k), trace[k]);
        }
        std::fflush(stdout);
    }
    for (U n = 0; n < count; ++n) {
        const U j = count - 1 - n;
        const auto& trace = traces[j];
        const auto& trial = trials[j];
        rewindTo(0, trace);
        for (U k = 0; k < length; ++k)
            need(tick(trial, k) == trace[k], "reverse order");
        for (U s = 0; s < PLAYERS; ++s) {
            const auto land = contact(trial, trace, s);
            if (!j) {
                need(land, "plain hop never returned to floor");
                std::printf("plain %u %u\n", s, land);
            } else if (land && probe(trial, trace, j, s, land)) {
                ++passed;
            } else {
                std::fprintf(stderr, "no usable landing for trial %u seat %u\n", j, s);
                std::printf("miss %u %u\n", j, s);
            }
        }
        std::fflush(stdout);
    }
    std::printf("done %u %u %u\n", count, passed, 7 * passed);
    return passed == (count - 1) * PLAYERS ? 0 : 3;
}
