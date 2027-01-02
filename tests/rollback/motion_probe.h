// SPDX-License-Identifier: GPL-3.0-or-later
// US v304, two human seats. Bounded, read-only sampling for offline trials.
// The caller must check the expected kind to avoid crediting the wrong fighter.
#pragma once
#include "../../host/boundary_motion.h"
#include "../../runtime/driver/script.h"
#include "ppc.h"
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <string_view>
namespace {
using namespace driver;
using U = uint32_t;
using W = uint64_t;
void need(bool ok, const char *why) {
    if (!ok) {
        std::fprintf(stderr, "failed %s at %llu\n", why, (unsigned long long)frame());
        std::exit(3);
    }
}
using Body = motion::Body;
[[maybe_unused]] float vertical(const Body& body) {
    const auto channels = host::boundary_motion(body);
    need(channels && !channels->suppressed, "kinetic gate");
    const auto total = channels->sum(channels->enabled);
    need(total.has_value(), "finite velocity");
    return total->y;
}
struct Event {
    Hashes h{};
    U pictures{};
    Body fighters[2]{};
    bool operator==(const Event &) const = default;
};
Event sample() {
    const auto pair = motion::offline_snapshot();
    need(pair && (*pair)[0].completed == frame() && (*pair)[1].completed == frame(), "motion snapshot");
    return {hashes(), pictures(), {(*pair)[0], (*pair)[1]}};
}
void emit(U p, const Hashes &h) {
    std::printf(" %u %016llX %016llX %016llX %016llX", p, (unsigned long long)h.memory,
                (unsigned long long)h.threads, (unsigned long long)h.drawn, (unsigned long long)h.heard);
}
void report(U pass, U branch, int tick, const Event &e) {
    std::printf("obs %u %u %d", pass, branch, tick);
    emit(e.pictures, e.h);
    for (const auto &b : e.fighters) {
        const auto &a = b.a;
        for (U x : {a.entry, a.handle, a.kind, a.status, a.motion, a.clock, a.previous, a.offset, a.rate, b.x,
                    b.y, b.z, b.gate, b.mask})
            std::printf(" %08X", x);
        for (U x : b.slots)
            std::printf(" %08X", x);
    }
    std::puts("");
}
} // namespace
