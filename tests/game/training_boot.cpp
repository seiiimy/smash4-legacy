// SPDX-License-Identifier: GPL-3.0-or-later
// Test both boot paths in gameplay::Training without opening any real files.
#include "../../game/training.h"
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
using Load = gameplay::Training::Loaded;
constexpr bool os::Options::* movement[] = {
    &os::Options::legacy_jump_startup, &os::Options::legacy_run,
    &os::Options::legacy_walk, &os::Options::legacy_traction,
    &os::Options::legacy_air_drift, &os::Options::legacy_fall_speed,
    &os::Options::legacy_gravity, &os::Options::legacy_jump_momentum,
};
unsigned starts = 0;
uint64_t tick = 0;
bool checkpoint = false;
os::Options wanted;
std::string_view wanted_image;
bool same(const char* a, const char* b) {
    return a && b ? std::string_view(a) == b : a == b;
}
}

namespace driver {
bool start(const char* image, const os::Options& got) {
    CHECK(image && image == wanted_image);
    CHECK(got.start_time == wanted.start_time && same(got.game, wanted.game));
    CHECK(same(got.saves, wanted.saves) && got.read_only_saves == wanted.read_only_saves);
    CHECK(!got.probe_update_only && !got.partial_archives);
    CHECK(got.legacy_profile == wanted.legacy_profile && same(got.legacy_outfits, wanted.legacy_outfits));
    CHECK(got.legacy_auto_landing == wanted.legacy_auto_landing && same(got.legacy_dash, wanted.legacy_dash));
    for (auto field : movement) CHECK(got.*field == wanted.*field);
    ++starts;
    tick = 0;
    return true;
}
Step step(const Pads&) { ++tick; return Step::Done; }
uint64_t frame() { return tick; }
uint32_t pictures() { return uint32_t(tick); }
Hashes hashes() { return {tick, 0, 0, 0}; }
void capture() {}
bool restore(uint64_t n) { return checkpoint && n == tick; }
}

int main() {
    gameplay::Training t;
    // Check independent selections, including dash alone and all features.
    for (unsigned mask = 0; mask < 256; ++mask) {
        wanted_image = "image";
        wanted = {1234567890123ull, "title", "data"};
        wanted.read_only_saves = true;
        wanted.legacy_profile = true;
        wanted.legacy_outfits = "pack";
        wanted.legacy_dash = "table";
        wanted.legacy_auto_landing = (mask & 1) != 0;
        for (unsigned i = 0; i < 8; ++i) wanted.*movement[i] = (mask & (1u << i)) != 0;
        char image[] = "image", game[] = "title", saves[] = "data", outfits[] = "pack", dash[] = "table";
        auto o = wanted;
        o.game = game;
        o.saves = saves;
        o.legacy_outfits = outfits;
        o.legacy_dash = dash;
        CHECK(t.start(image, o) && t.step({}) && t.save(0));
        image[0] = game[0] = saves[0] = outfits[0] = dash[0] = '!';
        o = {};
        const auto before = starts;
        const auto reject = [&](os::Options bad) {
            CHECK(!t.start("invalid", bad) && starts == before && driver::frame() == 1);
        };
        auto bad = wanted;
        bad.legacy_outfits = nullptr;
        bad.legacy_profile = false;
        reject(bad);
        bad.legacy_profile = true;
        bad.game = nullptr;
        reject(bad);
        bad = wanted;
        bad.legacy_dash = "";
        reject(bad);
        bad.legacy_dash = nullptr;
        if (mask) reject(bad);
        checkpoint = true;
        CHECK(t.load(0) == Load::Checkpoint && starts == before);
        checkpoint = false;
        CHECK(t.step({}) && t.load(0) == Load::Replayed && starts == before + 1);
    }
    wanted = {0, "title"};
    wanted_image = "landing";
    wanted.legacy_profile = wanted.legacy_auto_landing = true;
    CHECK(t.start("landing", wanted) && t.save(0) && t.load(0) == Load::Replayed);
    wanted.legacy_profile = false;
    CHECK(!t.start("landing", wanted));
    wanted = {};
    wanted_image = "stock";
    CHECK(t.start("stock") && t.load(0) == Load::Missing);
    CHECK(t.save(0) && t.load(0) == Load::Replayed);
    std::puts("PASS synthetic training boot options and replay");
}
