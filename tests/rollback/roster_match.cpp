// SPDX-License-Identifier: GPL-3.0-or-later
// US v304 offline two-player selection recording. Keep logs and dash.txt private.
// roster_match IMAGE PADS GAME stock|dash|movement SCRIPT_ID_HEX KIND1 KIND2 TICKS1 TICKS2 [--timing-batch] [--saves EXISTING_PROFILE]
// TICKS are independently expected startup counts. Do not derive them from the run.
// The optional sweep shares the boot and neutral capture. Extra observations
// have IDs >= 42 and timing_trial ID NAME LENGTH CHECKPOINT before their rows.
// timing_done EXTRA_TRIALS CORRECTIONS DISTINCT precedes the standard footer.
#include "motion_probe.h"
#include "roster_timing.h"
#include "../../runtime/files/disk.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
namespace {
constexpr U base = 3253;
Script script;
// Each visit replays both fighters from the same live neutral state.
constexpr unsigned spanTicks = 18;
const char *names[] = {"idle",    "tap1",       "hold2",       "hold3",  "hold4", "hold5",        "hold6",
                       "hold7",   "hold8",      "hold9",       "hold",   "walk",  "dash",         "flick",
                       "retreat", "crouch",     "guard",       "grab",   "jab",   "up",           "side",
                       "down",    "neutralB",   "upB",         "sideB",  "downB", "double",       "air",
                       "nair",    "fair",       "uair",        "bair",   "dair",  "aerial_guard", "roll",
                       "spot",    "second_jab", "dash_attack", "reverse",
                       "stick_up", "stick_down", "early_dash_attack"};
constexpr unsigned count = sizeof names / sizeof names[0];
void supply(os::Pad &v, U s, U trial, U k) {
    using namespace os;
    v = Pad{v.kind};
    float f = s ? -1.f : 1.f;
    if (trial <= 10) {
        if (k < trial || trial == 10)
            v.buttons = PAD_X;
        return;
    }
    if (trial >= 26 && trial <= 33) {
        if (!k)
            v.buttons = PAD_X;
        if (k == 10) {
            if (trial == 26)
                v.buttons = PAD_X;
            if (trial >= 28 && trial <= 32)
                v.buttons = PAD_A;
            if (trial == 29)
                v.left_x = f;
            if (trial == 30)
                v.left_y = 1;
            if (trial == 31)
                v.left_x = -f;
            if (trial == 32)
                v.left_y = -1;
            if (trial == 33)
                v.buttons = PAD_R;
        }
        if (trial == 27 && k >= 7)
            v.left_x = f;
        return;
    }
    // The current first spawn has a ladder overhead. Compare vertical
    // A inputs with C-stick attacks without steering toward the ladder.
    if (trial == 39 || trial == 40) {
        if (!k)
            v.buttons = PAD_X;
        if (k == 10)
            v.right_y = trial == 39 ? 1.f : -1.f;
        return;
    }
    // The opposite platform can end before the original attack on tick 6.
    if (trial == 41) {
        v.left_x = f;
        if (k == 2)
            v.buttons = PAD_A;
        return;
    }
    switch (trial) {
    case 11:
        v.left_x = f * .55f;
        break;
    case 12:
        v.left_x = f;
        break;
    case 13:
        if (!k)
            v.left_x = f;
        break;
    case 14:
        v.left_x = -f;
        break;
    case 15:
        v.left_y = -1;
        break;
    case 16:
        v.buttons = PAD_R;
        break;
    case 17:
        if (!k)
            v.buttons = PAD_ZR;
        break;
    case 34:
    case 35:
        v.buttons = PAD_R;
        if (k == 5) {
            if (trial == 34)
                v.left_x = f;
            else
                v.left_y = -1;
        }
        break;
    case 36:
        if (!k || k == 8)
            v.buttons = PAD_A;
        break;
    case 37:
        v.left_x = f;
        if (k == 6)
            v.buttons = PAD_A;
        break;
    case 38:
        v.left_x = (k >= 5 ? -f : f);
        break;
    default:
        if (!k) {
            v.buttons = trial < 22 ? PAD_A : PAD_B;
            if (trial == 19 || trial == 23)
                v.left_y = 1;
            if (trial == 20 || trial == 24)
                v.left_x = f;
            if (trial == 21 || trial == 25)
                v.left_y = -1;
        }
    }
}
Event tick(U j, U k, const U (&frames)[2], bool predict = false) {
    need(frame() == base + k, "step boundary");
    auto p = script.at(base + k);
    need(p.player[0].kind == os::PadKind::GamePad && p.player[1].kind == os::PadKind::Pro, "pads");
    for (U s = 0; s < 2; s++) {
        if (j < count)
            supply(p.player[s], s, predict ? 0 : j, k);
        else
            p.player[s] = roster_timing::trials[j-count].pad(p.player[s].kind, s, frames[s], k, predict);
    }
    need(step(p) == Step::Done && frame() == base + k + 1, "step");
    return sample();
}

// Use the same kinetic, status and motion checks for immediate and delayed X.
float checkJump(const Event *events, U seat, float floor, U start, U up, bool shortHop) {
    for (U k = 0; k <= up; k++) {
        const auto &b = events[k].fighters[seat];
        const float dy = vertical(b);
        const float y = std::bit_cast<float>(b.y);
        if (k < start) {
            need(b.a.status == 0 && y == floor && dy == 0, "delayed jump idle");
        } else if (k < up) {
            need(b.a.status == 10 && b.a.motion == 24 && y == floor && dy == 0, "startup");
        } else {
            need(b.a.status == 11 && b.a.motion == (shortHop ? 26u : 25u) && y > floor &&
                     std::isfinite(dy) && dy > 0,
                 "takeoff");
            return dy;
        }
    }
    return 0;
}
} // namespace
int main(int argc, char **argv) {
    using namespace driver;
    const auto selection = roster_timing::selection(argc, argv);
    const auto batch = selection.mode;
    if (batch == roster_timing::Mode::invalid)
        return 2;
    const U extra = batch == roster_timing::Mode::extended ? roster_timing::count : 0;
    auto number = [](std::string_view token, uint64_t limit, int radix = 10) {
        uint64_t value = 0;
        const auto end = token.data() + token.size();
        const auto result = std::from_chars(token.data(), end, value, radix);
        if (result.ec != std::errc{} || result.ptr != end || value > limit)
            std::exit(2);
        return value;
    };
    const auto id = number(argv[5], std::numeric_limits<uint64_t>::max(), 16);
    const U kinds[] = {U(number(argv[6], 57)), U(number(argv[7], 57))};
    const U frames[] = {U(number(argv[8], 9)), U(number(argv[9], 9))};
    if (!roster_timing::validSeats(batch, kinds[0], kinds[1], frames[0], frames[1]))
        return 2;
    const auto mode = std::string_view(argv[4]);
    if (mode != "stock" && mode != "movement" && mode != "dash")
        return 2;
    std::string why;
    need(script.read(argv[2], why) && script.id == id, "recording");
    os::Options opt{};
    opt.game = argv[3];
    opt.saves = selection.saves;
    opt.read_only_saves = opt.saves != nullptr;
    if (mode != "stock") {
        opt.legacy_profile = true;
        opt.legacy_jump_startup = mode == "movement";
        opt.legacy_dash = "dash.txt";
    }
    need(start(argv[1], opt), "boot");
    if (selection.saves) {
        // Refuse blank, one-sided and incomplete snapshots before the first
        // tick. Only the observed match identifies the selected fighters.
        const auto present = [](const char *quota, const char *leaf) {
            const int q = disk::find(disk::ROOT, quota);
            const int d = q < 0 ? -1 : disk::find(U(q), "save_data");
            const int f = d < 0 ? -1 : disk::find(U(d), leaf);
            return f >= 0 && disk::kind(U(f)) == disk::FILE_ && disk::size(U(f)) > 0;
        };
        need(present("common", "system_data.bin") && present("80000001", "account_data.bin"),
             "incomplete roster profile");
        std::fputs("roster source: read-only profile\n", stderr);
    }
    for (U i = 0; i < base; i++)
        need(frame() == i && step(script.at(i)) == Step::Done && frame() == i + 1, "warmup");
    capture_window_start();
    const Event begin = sample();
    std::printf("route %016llX %s %u %u\n", (unsigned long long)script.id, argv[4], begin.fighters[0].a.kind,
                begin.fighters[1].a.kind);
    std::fflush(stdout);
    for (U s = 0; s < 2; s++) {
        need(begin.fighters[s].a.kind == kinds[s], "selection");
        need(begin.fighters[s].a.status == 0, "not idle");
    }
    need(begin.fighters[0].a.handle != begin.fighters[1].a.handle, "same owner");
    static_assert(spanTicks <= roster_timing::longest);
    static Event all[count + roster_timing::count][roster_timing::longest];
    U corrected = 0, distinct = 0, extraCorrected = 0, extraDistinct = 0;
    for (U pass = 0; pass < 2; pass++)
        for (U n = 0; n < count + extra; n++) {
            const U j = pass ? count + extra - 1 - n : n;
            const auto *timing = j < count ? nullptr : &roster_timing::trials[j-count];
            const U at = timing ? timing->checkpoint() :
                         ((j >= 26 && j <= 33) || j == 39 || j == 40) ? 7u : 0u;
            const U length = timing ? timing->length() : spanTicks;
            need(restore(base) && frame() == base && sample() == begin, "rewind");
            if (!pass) {
                if (timing)
                    std::printf("timing_trial %u %s %u %u\n", j, timing->name, length, at);
                else
                    std::printf("trial %u %s\n", j, names[j]);
                report(pass, j, -1, begin);
            }
            for (U k = 0; k < length; k++) {
                if (pass && k && k == at)
                    capture();
                auto e = tick(j, k, frames);
                for (U s = 0; s < 2; s++)
                    need(e.fighters[s].a.handle == begin.fighters[s].a.handle &&
                             e.fighters[s].a.kind == begin.fighters[s].a.kind,
                         "seat change");
                if (!pass) {
                    all[j][k] = e;
                    report(pass, j, int(k), e);
                } else
                    need(e == all[j][k], "reversed repeat");
            }
            if (pass) {
                auto reset = [&] {
                    need(restore(base + at) && frame() == base + at &&
                             sample() == (at ? all[j][at - 1] : begin),
                         "prediction start");
                };
                reset();
                bool changed = false;
                for (U k = at; k < at + 7; k++)
                    if (!(tick(j, k, frames, true) == all[j][k]))
                        changed = true;
                if (!j)
                    need(!changed, "idle prediction");
                if (timing) {
                    need(changed, "timing prediction");
                    ++extraDistinct;
                } else if (changed)
                    ++distinct;
                reset();
                for (U k = at; k < at + 7; k++) {
                    auto e = tick(j, k, frames);
                    need(e == all[j][k], "correction");
                    report(2, j, int(k), e);
                    if (timing)
                        ++extraCorrected;
                    else
                        ++corrected;
                }
            }
            std::fflush(stdout);
        }
    // These assertions require actual takeoff at the independently supplied
    // tick. A different animation alone cannot establish a faster jump.
    for (U s = 0; s < 2; s++) {
        const float floor = std::bit_cast<float>(begin.fighters[s].y);
        const U up = frames[s];
        float maxShort = 0, minFull = std::numeric_limits<float>::max();
        for (U k = 0; k < spanTicks; k++) {
            auto &b = all[0][k].fighters[s];
            need(b.a.status == 0 && std::bit_cast<float>(b.y) == floor, "idle control");
        }
        auto recordJump = [&](U j, U start, bool shortHop) {
            const float dy = checkJump(all[j], s, floor, start, start + up, shortHop);
            if (shortHop)
                maxShort = std::max(maxShort, dy);
            else
                minFull = std::min(minFull, dy);
        };
        for (U j = 1; j <= 10; j++)
            recordJump(j, 0, j <= up);
        for (U t = 0; t < extra; ++t) {
            const auto &trial = roster_timing::trials[t];
            if (trial.action == roster_timing::Action::jump)
                recordJump(count + t, roster_timing::takeoff - up, !trial.full(s));
        }
        need(maxShort > 0 && minFull > maxShort && minFull < std::numeric_limits<float>::max(),
             "hop separation");
    }
    need(distinct >= 10 && distinct < count, "prediction controls");
    if (extra) {
        need(extraCorrected == 7 * extra && extraDistinct == extra, "timing counts");
        std::printf("timing_done %u %u %u\n", extra, extraCorrected, extraDistinct);
    }
    std::printf("done %u %u %u %u\n", count, spanTicks, corrected, distinct);
}
