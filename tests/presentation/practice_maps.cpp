// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic driver, real practice pause, menu, remapping and input tape.
#include "../../game/presentation/practice_session.h"
#include "cases.h"

namespace driver {
std::vector<Pads> received;
bool start(const char*, const os::Options&) { received.clear(); return true; }
Step step(const Pads& pads) { received.push_back(pads); return Step::Done; }
uint64_t frame() { return received.size(); }
uint32_t pictures() { return uint32_t(frame()); }
Hashes hashes() {
    uint64_t sum = 0;
    for (const auto& pads : received) for (const auto& p : pads.player)
        sum = sum * 31 + p.buttons;
    return {sum, 0, 0, 0};
}
void capture() {}
bool restore(uint64_t) { return false; } // exercise the actual tape, never the checkpoint
}

namespace {
using namespace presentation;
using namespace os;
using Step = Practice::Step;
constexpr PracticeMode offline{.profile = Profile::Legacy, .offline_training = true};

struct Host final : PracticeHost {
    void percent(int, int) override {}
    void endless_shield(int, bool) override {}
    void lock_camera(bool) override {}
    void show(Show, bool) override {}
};

MatchSettings bindings() {
    MatchSettings m;
    // A generates guest Z on P1. The physical Z does something different.
    m.players[0].buttons = {7, 2, 1, 0, 5, 4, 6, 3};
    m.players[1].buttons = {3, 7, 0, 2, 5, 4, 6, 1};
    return m;
}
struct Room {
    gameplay::Training training;
    PracticeSession session;
    Host host;
    driver::Pads pads{{{PadKind::GameCube}, {PadKind::GameCube}}};
    explicit Room(bool mapped = true) {
        CHECK(training.start("synthetic"));
        auto copy = bindings();
        if (mapped) CHECK(session.open(training, host, offline, copy));
        else CHECK(session.open(training, host, offline));
        copy = {}; // a later change must not alter this launch
    }
    ~Room() { session.close(); }
    Step frame(bool tech = false) { return session.frame(offline, pads, tech); }
    Event menu() { return session.menu(offline, pads); }
};

void tape() {
    Room r;
    auto& a = r.pads.player[0];
    auto& b = r.pads.player[1];
    a.buttons = b.buttons = PAD_A;
    a.left_trigger = .75f;
    b.right_trigger = .5f;
    CHECK(r.frame() == Step::Played);
    CHECK(driver::received.back().player[0].buttons == PAD_ZR);
    CHECK(driver::received.back().player[1].buttons == PAD_Y);
    CHECK(driver::received.back().player[0].right_trigger == .75f);
    CHECK(driver::received.back().player[1].left_trigger == .5f);
    CHECK(r.training.state.controls.buttons[0].live().buttons == PAD_ZR);
    CHECK(r.training.state.controls.buttons[1].live().buttons == PAD_Y);
    a.buttons = b.buttons = PAD_ZR;
    CHECK(r.frame() == Step::Played);
    CHECK(driver::received.back().player[0].buttons == PAD_Y);
    CHECK(driver::received.back().player[1].buttons == PAD_B);
    r.training.state.cpu = gameplay::Tech::Right;
    CHECK(r.frame(true) == Step::Played);
    CHECK(driver::received.back().player[1].buttons == PAD_R && driver::received.back().player[1].left_x == 1);
    CHECK(r.session.save(offline, 0));
    const auto expected = driver::received;
    CHECK(r.frame() == Step::Played);
    CHECK(r.session.load(offline, 0) == gameplay::Training::Loaded::Replayed);
    CHECK(driver::received.size() == expected.size());
    if (driver::received.size() != expected.size()) return;
    for (size_t n = 0; n < expected.size(); ++n) for (int i = 0; i < PORTS; ++i) {
        const auto& got = driver::received[n].player[i];
        const auto& want = expected[n].player[i];
        CHECK(got.kind == want.kind && got.buttons == want.buttons && got.left_x == want.left_x &&
              got.left_trigger == want.left_trigger && got.right_trigger == want.right_trigger);
    }
}

void raw_step() {
    for (int seat : {0, 1}) {
        Room r;
        auto& p = r.pads.player[seat];
        p.buttons = PAD_PLUS;
        CHECK(r.frame() == Step::Frozen);
        p.buttons = seat ? PAD_B : PAD_A;
        CHECK(r.frame() == Step::Frozen && driver::frame() == 0); // mapped Z cannot step
        p.buttons |= PAD_ZR;
        CHECK(r.frame() == Step::Played && driver::frame() == 1);
        CHECK(driver::received.back().player[seat].buttons == PAD_ZR); // mapped Z survives, physical Z consumed
        p.buttons = PAD_PLUS | PAD_ZR;
        CHECK(r.frame() == Step::Played && !r.session.controls().frozen());
        CHECK(!driver::received.back().player[seat].buttons);
        p.buttons = PAD_ZR;
        CHECK(r.frame() == Step::Played && !driver::received.back().player[seat].buttons);
        p.buttons = 0;
        CHECK(r.frame() == Step::Played);
        p.buttons = PAD_ZR;
        CHECK(r.frame() == Step::Played && driver::received.back().player[seat].buttons == (seat ? PAD_B : PAD_Y));
    }
}

void release_in_panel() {
    for (bool mapped : {false, true}) for (int seat : {0, 1}) for (bool released : {false, true}) {
        Room r(mapped);
        auto& p = r.pads.player[seat];
        p.buttons = PAD_PLUS;
        CHECK(r.frame() == Step::Frozen && r.session.show(offline));
        if (released) p.buttons = 0;
        CHECK(r.menu() == Event::None);
        p.buttons |= PAD_B | PAD_ZR;
        p.left_trigger = .6f;
        CHECK(r.menu() == Event::Back && driver::frame() == 0);
        p.buttons |= PAD_PLUS;
        if (!released) {
            for (int n = 0; n < 25; ++n) CHECK(r.frame() == Step::Frozen);
            p.buttons &= ~PAD_PLUS;
            CHECK(r.frame() == Step::Frozen && !driver::frame());
            p.buttons |= PAD_PLUS;
        }
        CHECK(r.frame() == Step::Played && driver::frame() == 1);
        const auto& got = driver::received.back().player[seat];
        CHECK(!got.buttons && got.left_trigger == 0 && got.right_trigger == 0);
        p.buttons = 0;
        p.left_trigger = 0;
        CHECK(r.frame() == Step::Played);
        p.buttons = PAD_B;
        p.left_trigger = .6f;
        CHECK(r.frame() == Step::Played);
        const auto& fresh = driver::received.back().player[seat];
        CHECK(fresh.buttons == (mapped ? (seat ? PAD_ZR : PAD_X) : PAD_B));
        CHECK((mapped ? fresh.right_trigger : fresh.left_trigger) == .6f);
    }
}

void rejoin() {
    for (int seat : {0, 1}) for (bool replacement : {false, true}) {
        Room r;
        auto& p = r.pads.player[seat];
        auto& other = r.pads.player[1-seat];
        CHECK(r.frame() == Step::Played);
        if (!replacement) {
            p.kind = PadKind::None;
            p.buttons = PAD_B;
            CHECK(r.frame() == Step::Played && !driver::received.back().player[seat].buttons);
        }
        p.kind = replacement ? PadKind::Pro : PadKind::GameCube;
        p.buttons = PAD_A | PAD_PLUS | PAD_ZR;
        if (!replacement) p.left_trigger = .7f;
        other.buttons = PAD_X;
        CHECK(r.frame() == Step::Played);
        CHECK(!driver::received.back().player[seat].buttons && !driver::received.back().player[seat].right_trigger);
        CHECK(driver::received.back().player[1-seat].buttons == (seat ? PAD_B : PAD_A));
        p.buttons |= PAD_X;
        CHECK(r.frame() == Step::Played && driver::received.back().player[seat].buttons == (seat ? PAD_A : PAD_B));
        p.buttons &= ~PAD_A;
        CHECK(r.frame() == Step::Played);
        p.buttons |= PAD_A;
        CHECK(r.frame() == Step::Played);
        CHECK(driver::received.back().player[seat].buttons == (seat ? (PAD_A | PAD_Y) : (PAD_B | PAD_ZR)));
        CHECK(!driver::received.back().player[seat].right_trigger);
    }
}

void invalid_map() {
    Room r;
    auto broken = bindings();
    broken.players[1].buttons[7] = 8;
    CHECK(!r.session.open(r.training, r.host, offline, broken));
    CHECK(r.frame() == Step::Closed && !driver::frame());
    CHECK(r.session.open(r.training, r.host, offline));
    r.pads.player[0].buttons = PAD_A;
    CHECK(r.frame() == Step::Played && driver::received.back().player[0].buttons == PAD_A);
}
} // namespace

int main() {
    return run_cases("practice maps", {{"guest tape", tape}, {"physical step", raw_step},
        {"panel releases", release_in_panel}, {"rejoin", rejoin}, {"invalid map", invalid_map}});
}
