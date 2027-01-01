// SPDX-License-Identifier: GPL-3.0-or-later
// The real Training on a tiny made-up driver, so each step, save and replay can be counted.
#include "../../game/presentation/practice_screen.h"
#include "../../game/presentation/practice_session.h"
#include "cases.h"
#include <map>

// The made-up game: it adds up what is held, and the percent and shield that the host wrote into it.
namespace toy {
struct State { uint64_t frame = 0, sum = 0; int percent[2] = {}; };
State now;
bool shield[2] = {};       // a switch in the host, so no restore turns it off
std::map<uint64_t, State> kept;
driver::Pads last;
uint64_t steps = 0;
bool fail_start = false, fail_step = false, bad_hash = false;
struct Boot {
    std::string image, game, saves, outfits;
    uint64_t ticks;
    bool legacy;
    bool operator==(const Boot&) const = default;
};
Boot boot;
unsigned starts = 0;
struct Write {
    uint64_t frame;
    int port, value;
    bool shield;
    bool operator==(const Write&) const = default;
};
std::vector<Write> writes;
}
namespace driver {
bool start(const char* image, const os::Options& opts) {
    ++toy::starts;
    toy::boot = {image, opts.game ? opts.game : "", opts.saves ? opts.saves : "",
                 opts.legacy_outfits ? opts.legacy_outfits : "", opts.start_time, opts.legacy_profile};
    toy::now = {};
    toy::kept.clear();
    return !toy::fail_start;
}
Step step(const Pads& pads) {
    if (toy::fail_step) return Step::Ended;
    auto& s = toy::now;
    toy::last = pads;
    ++toy::steps;
    ++s.frame;
    for (int i = 0; i < PLAYERS; ++i) s.sum = s.sum * 31 + pads.player[i].buttons + uint64_t(s.percent[i]) * 7 + toy::shield[i];
    for (int i = 0; i < PLAYERS; ++i) if (pads.player[i].buttons & os::PAD_Y) ++s.percent[i];
    return Step::Done;
}
uint64_t frame() { return toy::now.frame; }
uint32_t pictures() { return uint32_t(toy::now.frame); }
Hashes hashes() { return {toy::now.sum ^ uint64_t(toy::bad_hash), 0, 0, 0}; }
void capture() { toy::kept[toy::now.frame] = toy::now; while (toy::kept.size() > size_t(MOST_CAPTURES)) toy::kept.erase(toy::kept.begin()); }
bool restore(uint64_t n) {
    if (!toy::kept.contains(n)) return false;
    toy::now = toy::kept[n];
    toy::kept.erase(toy::kept.upper_bound(n), toy::kept.end());
    return true;
}
}

using namespace presentation;
using namespace os;
using Step = Practice::Step;
using Loaded = gameplay::Training::Loaded;
namespace {
struct Host final : PracticeHost {
    int calls = 0;
    int history_clears = 0;
    void clear_practice_history() override { ++history_clears; }
    bool camera = false, shows[8] = {};
    void percent(int port, int v) override { ++calls; CHECK(port == 0 || port == 1); toy::now.percent[port & 1] = v;
        toy::writes.push_back({driver::frame(), port, v, false});
    }
    void endless_shield(int port, bool on) override { ++calls; CHECK(port == 0 || port == 1); toy::shield[port & 1] = on;
        toy::writes.push_back({driver::frame(), port, on, true});
    }
    void lock_camera(bool on) override { ++calls; camera = on; }
    void show(Show what, bool on) override { ++calls; CHECK(what >= Show::Status && what <= Show::Rate); shows[int(what) & 7] = on; }
    bool clean() const { for (bool s : shows) if (s) return false; return !camera && !toy::shield[0] && !toy::shield[1]; }
};
struct Room {
    Host host;
    gameplay::Training training;
    Practice practice;
    MenuPads pads;
    driver::Pads held{{{PadKind::GameCube}, {PadKind::Pro}}};
    explicit Room(bool open = true) {
        toy::shield[0] = toy::shield[1] = false;
        CHECK(training.start("toy"));
        if (open) CHECK(practice.open(training, host, false));
        practice.tick(pads.read(held));
    }
    Step frame(uint32_t one = 0, uint32_t two = 0, bool tech = false) {
        held.player[0].buttons = one; held.player[1].buttons = two;
        const auto pads_now = held;
        held.player[0].buttons = held.player[1].buttons = 0;
        return tech ? practice.frame(pads_now, true) : practice.frame(pads_now);
    }
    Event press(int port, uint32_t b) {
        held.player[port].buttons = b;
        const auto e = practice.tick(pads.read(held));
        held.player[port].buttons = 0;
        CHECK(practice.tick(pads.read(held)) == Event::None);
        return e;
    }
    void go(const std::string& id) {
        for (int i = 0; i < 14 && practice.view() != id; ++i) press(0, PAD_DOWN);
        CHECK(practice.view() == id);
    }
};

void practice_page() {
    Room r;
    auto has = [&](const std::string& text) {
        for (const auto& item : practice_screen(r.practice))
            if (item.kind == Sprite::Text && item.id == text) return true;
        return false;
    };
    CHECK(has("> P1 damage") && has("Running"));
    CHECK(r.press(1, PAD_R) == Event::Preview && has("10%"));
    CHECK(r.frame(PAD_PLUS) == Step::Frozen && has("Paused"));
    for (const auto& control : practice_controls) {
        CHECK(r.practice.view() == std::string(control.id));
        int highlights = 0;
        for (const auto& item : practice_screen(r.practice)) {
            highlights += item.id == "options/row-lit";
            CHECK(item.x >= 0 && item.y >= 0 && item.x + item.w <= 1456 && item.y + item.h <= 819);
        }
        CHECK(highlights == 1);
        CHECK(r.press(1, PAD_DOWN) == Event::Preview);
    }
    CHECK(has("> P1 damage"));
    r.go("cpu_tech");
    CHECK(r.press(0, PAD_RIGHT) == Event::Preview && has("In place"));
    r.practice.close();
    CHECK(practice_screen(r.practice).empty());
    CHECK(!r.practice.open(r.training, r.host, true) && practice_screen(r.practice).empty());
    CHECK(!r.practice.open(r.training, r.host, false, Profile::Vanilla) && practice_screen(r.practice).empty());
}

void reconnect() {
    for (int port : {0, 1}) {
        Room r;
        auto& pad = r.held.player[port];
        const auto drive = [&](uint32_t bits) { return port ? r.frame(0, bits) : r.frame(bits, 0); };
        CHECK(drive(0) == Step::Played);
        CHECK(drive(PAD_PLUS) == Step::Frozen);
        CHECK(drive(0) == Step::Frozen);
        const auto start = driver::frame();
        pad.kind = PadKind::None;
        CHECK(drive(PAD_PLUS | PAD_ZR) == Step::Frozen);
        CHECK(drive(0) == Step::Frozen);
        pad.kind = PadKind::Pro;
        for (int n = 0; n < 32; ++n) CHECK(drive(PAD_PLUS | PAD_ZR) == Step::Frozen);
        CHECK(driver::frame() == start);
        CHECK(drive(PAD_ZR) == Step::Frozen);
        CHECK(drive(0) == Step::Frozen);
        CHECK(drive(PAD_ZR | PAD_A) == Step::Played);
        CHECK(driver::frame() == start + 1 && toy::last.player[port].buttons == PAD_A);
        pad.kind = PadKind::GameCube;
        CHECK(drive(PAD_PLUS) == Step::Frozen);
        CHECK(drive(0) == Step::Frozen);
        CHECK(drive(PAD_PLUS) == Step::Played);
        pad.kind = PadKind::None;
        pad.left_x = 1;
        CHECK(drive(PAD_B | PAD_ZR) == Step::Played);
        CHECK(!toy::last.player[port].buttons && toy::last.player[port].left_x == 0);
    }
}

void single_step() {
    for (int me : {0, 1}) {
        Room r;
        const auto f = [&](uint32_t b) { return me ? r.frame(0, b) : r.frame(b, 0); };
        for (int i = 0; i < 5; ++i) CHECK(f(PAD_A) == Step::Played);
        CHECK(driver::frame() == 5 && toy::last.player[me].buttons == PAD_A);
        CHECK(f(PAD_PLUS) == Step::Frozen && r.practice.frozen());
        for (int i = 0; i < 50; ++i) CHECK(f(i % 2 ? 0u : uint32_t(PAD_X)) == Step::Frozen);
        CHECK(driver::frame() == 5);
        // One press, one frame, with everything else that is held and without the Z itself.
        for (int i = 0; i < 10; ++i) {
            CHECK(f(PAD_ZR | PAD_B) == Step::Played && driver::frame() == uint64_t(6 + i) && toy::last.player[me].buttons == PAD_B);
            for (int k = 0; k < 19; ++k) CHECK(f(PAD_ZR | PAD_B) == Step::Frozen);
            CHECK(f(PAD_B) == Step::Frozen && driver::frame() == uint64_t(6 + i));
        }
        // Held, a frame in every four.
        CHECK(f(PAD_ZR) == Step::Played);
        int played = 0;
        for (int i = 1; i <= 60; ++i) played += f(PAD_ZR) == Step::Played;
        CHECK(played == 11 && driver::frame() == 27);
        // Going on: neither Start nor a Z that is still down reaches the game. The next Z does.
        CHECK(f(PAD_ZR | PAD_PLUS) == Step::Played && !r.practice.frozen() && toy::last.player[me].buttons == 0);
        CHECK(f(PAD_ZR | PAD_PLUS) == Step::Played && toy::last.player[me].buttons == 0 && f(0) == Step::Played);
        CHECK(f(PAD_ZR) == Step::Played && toy::last.player[me].buttons == PAD_ZR && f(PAD_ZR) == Step::Played && toy::last.player[me].buttons == PAD_ZR);
    }
    // Frozen steps and plain play give the same game.
    Room a;
    for (int i = 0; i < 30; ++i) a.frame(i % 3 ? uint32_t(PAD_A) : 0u, PAD_B);
    const auto plain = driver::hashes();
    Room b;
    b.frame(PAD_PLUS);
    for (int i = 0; i < 30; ++i) { b.frame((i % 3 ? uint32_t(PAD_A) : 0u) | PAD_ZR, PAD_B); b.frame(0, 0); }
    CHECK(driver::frame() == 30 && driver::hashes() == plain);
}
void menu() {
    for (int me : {0, 1}) {
        Room r;
        const auto& p = r.practice;
        CHECK(p.value("status") == 1 && r.host.shows[0]);        // as Training starts
        for (int i = 1; i <= 14; ++i) CHECK(r.press(me, PAD_DOWN) == Event::Preview && p.view() == std::string(practice_controls[i % 14].id));
        for (int i = 13; i >= 0; --i) CHECK(r.press(me, PAD_UP) == Event::Preview && p.view() == std::string(practice_controls[i].id));
        CHECK(r.press(me, PAD_LEFT) == Event::Preview && toy::now.percent[0] == 999 && r.press(me, PAD_RIGHT) == Event::Preview && toy::now.percent[0] == 0);
        CHECK(r.press(me, PAD_R) == Event::Preview && r.press(me, PAD_R) == Event::Preview && r.press(me, PAD_L) == Event::Preview && toy::now.percent[0] == 10);
        r.go("percent_2");
        CHECK(r.press(me, PAD_RIGHT) == Event::Preview && toy::now.percent[1] == 1 && toy::now.percent[0] == 10 && p.value("percent_2") == 1);
        for (int port : {0, 1}) {
            r.go("shield_" + std::to_string(port + 1));
            CHECK(r.press(me, PAD_RIGHT) == Event::Preview && toy::shield[port] && r.press(me, PAD_R) == Event::None && r.press(me, PAD_L) == Event::None);
        }
        r.go("cpu_tech");
        for (int t = 1; t <= 5; ++t) CHECK(r.press(me, PAD_RIGHT) == Event::Preview && r.training.state.cpu == gameplay::Tech(t % 5));
        r.go("camera_lock");
        CHECK(r.press(me, PAD_RIGHT) == Event::Preview && r.host.camera && r.press(me, PAD_LEFT) == Event::Preview && !r.host.camera);
        for (int i = 0; i < 8; ++i) {
            r.go(practice_controls[6 + i].id);
            const bool was = r.host.shows[i];
            CHECK(r.press(me, PAD_RIGHT) == Event::Preview && r.host.shows[i] != was && r.training.state.show_status == r.host.shows[0]);
        }
        CHECK(r.press(me, PAD_B) == Event::Back && r.press(me, PAD_X) == Event::None && r.press(me, PAD_LEFT | PAD_UP) == Event::None && p.value("nothing") == -1);
        CHECK(driver::frame() == 0);
        // Leaving practice turns all of it off.
        r.go("shield_1");
        r.practice.close();
        CHECK(r.host.clean() && !r.practice.opened() && r.training.state.show_status == false);
    }
}
void cpu_and_slots() {
    Room r;
    r.go("cpu_tech");
    r.press(0, PAD_RIGHT); r.press(0, PAD_RIGHT);             // Left
    CHECK(r.frame(PAD_A, PAD_X, true) == Step::Played && toy::last.player[1].buttons == PAD_R && toy::last.player[1].left_x == -1 && toy::last.player[0].buttons == PAD_A);
    CHECK(r.frame(PAD_A, PAD_X) == Step::Played && toy::last.player[1].buttons == PAD_X);
    CHECK(r.practice.save(0) && r.practice.load(1) == Loaded::Missing);
    const auto saved = driver::hashes();
    r.press(0, PAD_RIGHT);                                    // Right
    r.go("status");
    r.press(0, PAD_LEFT);
    r.frame(PAD_B);
    CHECK(r.practice.value("cpu_tech") == 3 && r.practice.value("status") == 0);
    CHECK(r.practice.load(0) == Loaded::Checkpoint && driver::hashes() == saved && r.practice.value("cpu_tech") == 2 && r.practice.value("status") == 1 && r.host.shows[0]);
    for (int i = 0; i < 40; ++i) r.frame(PAD_B);
    CHECK(r.practice.load(0) == Loaded::Replayed && driver::hashes() == saved);
}
void slots_after_a_change() {
    for (const char* what : {"percent_1", "percent_2", "shield_1", "shield_2"}) {
        Room r;
        r.frame(PAD_A);
        CHECK(r.practice.save(0));
        const auto saved = driver::hashes();
        r.go(what);
        r.press(0, PAD_RIGHT);
        CHECK(r.practice.save(1));
        const int calls = r.host.calls;
        CHECK(r.practice.load(3) == Loaded::Missing && r.practice.value(what) == 1 && r.host.calls == calls);
        CHECK(what[0] == 'p' || toy::shield[what[7] - '1']);       // a missing slot leaves it on
        for (int i = 0; i < 40; ++i) CHECK(r.frame(PAD_B) == Step::Played);
        // The slot from before still replays, with the shield off, and saving works again.
        CHECK(r.practice.load(0) == Loaded::Replayed && driver::hashes() == saved && !toy::shield[0] && !toy::shield[1]);
        CHECK(r.practice.value("percent_1") == 0 && r.practice.value("percent_2") == 0);
        CHECK(r.practice.value("shield_1") == 0 && r.practice.value("shield_2") == 0 && r.practice.save(2) && r.frame() == Step::Played);
        CHECK(r.practice.load(1) == Loaded::Replayed && r.practice.value(what) == 1);
        if (what[0] == 'p') CHECK(toy::now.percent[what[8] - '1'] == 1);
        else CHECK(toy::shield[what[7] - '1']);
        r.practice.close();
        CHECK(r.host.clean());
    }
    for (int port : {0, 1}) {
        Room quick;
        CHECK(quick.frame() == Step::Played && quick.practice.save(0));
        quick.go(port ? "percent_2" : "percent_1");
        CHECK(quick.press(port, PAD_R) == Event::Preview);
        CHECK(quick.practice.load(0) == Loaded::Checkpoint);
        CHECK(quick.practice.value("percent_1") == 0 && quick.practice.value("percent_2") == 0);
        CHECK(quick.press(port, PAD_RIGHT) == Event::Preview && toy::now.percent[port] == 1);
    }
}

void ordered_edits() {
    Room r;
    CHECK(!r.training.percent(r.host, -1, 0) && !r.training.endless_shield(r.host, 2, true));
    CHECK(!r.training.percent(r.host, 0, -1) && !r.training.percent(r.host, 1, 1000));
    CHECK(r.frame(PAD_PLUS) == Step::Frozen && r.practice.save(0));
    toy::writes.clear();
    r.press(0, PAD_R);
    r.go("shield_2"); r.press(0, PAD_RIGHT);
    r.go("percent_1"); r.press(0, PAD_R);
    CHECK(r.practice.save(1) && driver::frame() == 0);
    const auto writes = toy::writes;
    CHECK(writes.size() == 3);
    // Two different frame-zero slots have identical hashes. The second
    // capture replaced the first. Only a replay can restore the old one.
    CHECK(r.practice.load(0) == Loaded::Replayed && !toy::now.percent[0] && !toy::shield[1]);
    toy::writes.clear();
    CHECK(r.practice.load(1) == Loaded::Replayed && toy::writes == writes);
    CHECK(toy::now.percent[0] == 20 && toy::shield[1] && r.practice.frozen());
    CHECK(r.frame(PAD_ZR | PAD_Y) == Step::Played && r.practice.save(2));
    const auto saved = driver::hashes();
    r.go("shield_2"); r.press(1, PAD_LEFT);
    r.go("percent_1"); r.press(0, PAD_R);
    // Host switches survive a guest restore. Sync the shield but do not
    // overwrite the guest's 21 damage with the menu's last choice of 20.
    CHECK(r.practice.load(2) == Loaded::Checkpoint && toy::shield[1] && toy::now.percent[0] == 21);
    CHECK(r.practice.value("percent_1") == 20 && driver::hashes() == saved);
    CHECK(r.training.load(2) == Loaded::Failed && r.practice.save(2)); // no host
    CHECK(r.frame() == Step::Frozen && r.frame(PAD_PLUS) == Step::Played);
    r.go("shield_2"); r.press(1, PAD_LEFT);
    r.go("percent_2"); r.press(1, PAD_R);
    CHECK(r.practice.save(3));
    auto expected = writes;
    expected.push_back({2, 1, 0, true});
    expected.push_back({2, 1, 10, false});
    for (int n = 0; n < 40; ++n) CHECK(r.frame(PAD_B) == Step::Played);
    toy::writes.clear();
    CHECK(r.practice.load(3) == Loaded::Replayed && toy::writes == expected);
    CHECK(driver::frame() == 2 && toy::now.percent[0] == 21 && toy::now.percent[1] == 10 && !toy::shield[1]);
    CHECK(r.practice.load(2) == Loaded::Replayed && driver::hashes() == saved);
    CHECK(r.frame(PAD_X) == Step::Played && r.practice.save(0));
    CHECK(r.practice.load(3) == Loaded::Replayed && !toy::shield[1] && toy::now.percent[1] == 10);
    CHECK(r.practice.load(0) == Loaded::Replayed && toy::shield[1] && !toy::now.percent[1]);
    r.practice.close();
    CHECK(r.host.clean());
}

void rewind_branches() {
    // Both two-seat samples contribute 248 to the toy digest. Y changes
    // damage on different ports, which that digest cannot see until later.
    for (int port : {0, 1}) {
        Room r;
        auto branch = [&](int hit) {
            for (int n = 0; n < 6; ++n) CHECK(r.frame(PAD_A, PAD_B) == Step::Played);
            const uint32_t three = PAD_A | PAD_B | PAD_X;
            CHECK((hit ? r.frame(three, three | PAD_Y | PAD_L) : r.frame(PAD_Y)) == Step::Played);
            CHECK(toy::now.percent[hit] == 1 && toy::now.percent[1 - hit] == 0);
        };
        CHECK(r.practice.save(0));
        branch(port);
        CHECK(r.practice.save(1));
        const auto before = driver::hashes();
        CHECK(r.frame() == Step::Played);
        const auto expected = driver::hashes();
        CHECK(r.practice.load(0) == Loaded::Checkpoint);
        CHECK(r.practice.load(0) == Loaded::Checkpoint);
        branch(1 - port);
        CHECK(driver::hashes() == before && r.practice.save(2));
        CHECK(r.practice.load(2) == Loaded::Checkpoint);
        CHECK(r.practice.load(1) == Loaded::Replayed);
        CHECK(toy::now.percent[port] == 1 && toy::now.percent[1 - port] == 0);
        CHECK(r.frame() == Step::Played && driver::hashes() == expected);
        CHECK(r.practice.load(2) == Loaded::Replayed);
        CHECK(toy::now.percent[1 - port] == 1 && toy::now.percent[port] == 0);
    }
}

void edit_failures() {
    Room r;
    r.go("shield_1"); r.press(0, PAD_RIGHT);
    CHECK(r.frame() == Step::Played && r.practice.save(0));
    for (int i = 0; i < 40; ++i) CHECK(r.frame(PAD_B) == Step::Played);
    for (bool boot : {false, true}) {
        toy::fail_start = boot;
        toy::fail_step = !boot;
        CHECK(r.practice.load(0) == Loaded::Failed && !toy::shield[0] && !r.practice.value("shield_1"));
        CHECK(!r.practice.save(0) && r.frame() == Step::Failed && r.press(0, PAD_RIGHT) == Event::None);
        toy::fail_start = toy::fail_step = false;
        CHECK(r.practice.load(0) == Loaded::Replayed && toy::shield[0]);
    }
    toy::fail_step = true;
    CHECK(r.frame() == Step::Failed);
    r.practice.close();
    toy::fail_step = false;
    CHECK(r.host.clean() && !r.training.state.shield[0]);
    CHECK(r.training.start("new") && r.practice.open(r.training, r.host, false));
    CHECK(r.practice.load(0) == Loaded::Missing && !r.practice.value("shield_1") && r.frame() == Step::Played);
}
void replay_profile() {
    gameplay::Training training;
    char image[] = "toy", game[] = "base", saves[] = "private", outfits[] = "pack";
    const toy::Boot expected{image, game, saves, outfits, 34567, true};
    Options opts{34567, game, saves};
    opts.legacy_profile = true;
    opts.legacy_outfits = outfits;
    CHECK(training.start(image, opts) && toy::boot == expected);
    const auto first = toy::starts;
    CHECK(training.step({}) && training.save(0));
    auto reject = [&](Options invalid) {
        CHECK(!training.start("replacement", invalid) && toy::starts == first && driver::frame() == 1);
    };
    Options invalid{};
    invalid.probe_update_only = true;
    reject(invalid);
    invalid = {};
    invalid.partial_archives = "list";
    reject(invalid);
    invalid = opts;
    invalid.legacy_profile = false;
    reject(invalid);
    invalid = opts;
    invalid.legacy_outfits = "";
    reject(invalid);
    invalid = opts;
    invalid.game = nullptr;
    reject(invalid);
    reject(Options{0, ""});
    reject(Options{0, game, ""});
    image[0] = game[0] = saves[0] = outfits[0] = '!';
    CHECK(training.load(0) == Loaded::Checkpoint && toy::starts == first);
    for (int i = 0; i <= driver::MOST_CAPTURES; ++i) CHECK(training.step({}));
    CHECK(training.load(0) == Loaded::Replayed && toy::starts == first + 1 && toy::boot == expected);
    Options plain{};
    plain.legacy_profile = true;
    CHECK(training.start("plain", plain) && toy::boot == toy::Boot{"plain", "", "", "", 0, true});
    CHECK(training.load(0) == Loaded::Missing);
    CHECK(training.start("stock") && toy::boot == toy::Boot{"stock", "", "", "", 0, false});
}
void preview_isolation() {
    Room r(false);
    const auto steps = toy::steps;
    const auto calls = r.host.calls;
    CHECK(!r.practice.open_preview(true, Profile::Legacy));
    CHECK(!r.practice.open_preview(false, Profile::Vanilla));
    CHECK(r.practice.open_preview(false, Profile::Legacy));
    CHECK(r.press(1, PAD_R) == Event::Preview && r.practice.value("percent_1") == 10);
    r.go("shield_2");
    CHECK(r.press(0, PAD_RIGHT) == Event::Preview && r.practice.value("shield_2") == 1);
    CHECK(!r.practice.save(0) && r.practice.load(0) == Loaded::Missing);
    CHECK(r.frame() == Step::Closed && toy::steps == steps && r.host.calls == calls);
    CHECK(r.practice.open(r.training, r.host, false));
    CHECK(!r.practice.value("percent_1") && !r.practice.value("shield_2"));
    CHECK(r.press(1, PAD_RIGHT) == Event::Preview && toy::now.percent[0] == 1);
    CHECK(r.practice.save(0));
    CHECK(r.practice.open_preview(false, Profile::Legacy));
    CHECK(!r.practice.value("percent_1") && r.practice.load(0) == Loaded::Missing);
    CHECK(r.practice.open(r.training, r.host, false) && r.practice.value("percent_1") == 1);
}
constexpr PracticeMode offline{.profile = Profile::Legacy, .offline_training = true};
void session_controls() {
    for (int port : {0, 1}) {
        Room r(false);
        PracticeSession session;
        CHECK(session.open(r.training, r.host, offline));
        auto& pad = r.held.player[port];
        auto& other = r.held.player[1 - port];
        CHECK(session.frame(offline, r.held) == Step::Played);
        pad.buttons = PAD_R;
        CHECK(session.menu(offline, r.held) == Event::Preview);
        CHECK(session.menu(offline, r.held) == Event::None && toy::now.percent[0] == 10);
        CHECK(session.save(offline, 0) && !session.save(offline, 4));
        pad.left_x = 1;
        CHECK(session.menu(offline, r.held) == Event::Preview && toy::now.percent[0] == 11);
        pad.buttons = PAD_B | PAD_ZR;
        CHECK(session.menu(offline, r.held) == Event::Back && driver::frame() == 1);
        other.buttons = PAD_A;
        CHECK(session.frame(offline, r.held) == Step::Played);
        CHECK(!toy::last.player[port].buttons && toy::last.player[port].left_x == 0);
        CHECK(toy::last.player[1 - port].buttons == PAD_A);
        pad.left_x = 0;
        pad.buttons = 0;
        CHECK(session.frame(offline, r.held) == Step::Played);
        pad.buttons = PAD_PLUS;
        CHECK(session.frame(offline, r.held) == Step::Frozen);
        pad.buttons = PAD_ZR;
        CHECK(session.frame(offline, r.held) == Step::Played);
        CHECK(session.load(offline, 3) == Loaded::Missing && !r.host.history_clears);
        // Stepping with a different percent replaced the original capture.
        CHECK(session.load(offline, 0) == Loaded::Replayed && r.host.history_clears == 1);
        CHECK(toy::now.percent[0] == 10 && session.controls().frozen());
        for (int n = 0; n < 32; ++n) CHECK(session.frame(offline, r.held) == Step::Frozen);
        CHECK(driver::frame() == 1);
        CHECK(session.save(offline, 1));
        pad.buttons = 0;
        CHECK(session.frame(offline, r.held) == Step::Frozen);
        pad.buttons = PAD_ZR;
        CHECK(session.frame(offline, r.held) == Step::Played);
        pad.buttons |= PAD_PLUS;
        CHECK(session.frame(offline, r.held) == Step::Played);
        other.buttons = PAD_ZR;
        CHECK(session.frame(offline, r.held) == Step::Played);
        CHECK(!toy::last.player[port].buttons && toy::last.player[1 - port].buttons == PAD_ZR);
        CHECK(session.load(offline, 1) == Loaded::Checkpoint && driver::frame() == 1);
        CHECK(r.host.history_clears == 2);
        session.close();
        CHECK(r.host.clean() && r.host.history_clears == 3);
    }
}
void visible_session() {
    for (int seat : {0, 1}) {
        Room r(false);
        PracticeSession s;
        CHECK(s.open(r.training, r.host, offline));
        auto& pad = r.held.player[seat];
        auto& other = r.held.player[1 - seat];
        auto has = [&](const std::string& label) {
            for (const auto& item : s.screen(offline))
                if (item.kind == Sprite::Text && item.id == label) return true;
            return false;
        };
        auto tap = [&](uint32_t key) {
            pad.buttons = key;
            CHECK(s.menu(offline, r.held) == Event::Preview);
            CHECK(s.menu(offline, r.held) == Event::None);
            pad.buttons = 0;
            CHECK(s.menu(offline, r.held) == Event::None);
        };
        CHECK(s.screen(offline).empty());
        CHECK(s.frame(offline, r.held) == Step::Played);
        pad.buttons = PAD_PLUS;
        CHECK(s.frame(offline, r.held) == Step::Frozen);
        pad.buttons = 0;
        CHECK(s.show(offline) && has("Paused") && has("X Save   Y Restore   Slot 1"));
        CHECK(s.menu(offline, r.held) == Event::None);
        tap(PAD_Y);
        CHECK(has("Unavailable"));
        tap(PAD_R);
        tap(PAD_X);
        CHECK(has("Saved"));
        tap(PAD_R);
        CHECK(has("20%"));
        tap(PAD_Y);
        CHECK(has("Restored") && has("10%") && r.host.history_clears == 1);
        // Force the replay path and retry the same slot without reopening.
        toy::kept.clear();
        for (bool* failure : {&toy::fail_start, &toy::fail_step, &toy::bad_hash}) {
            *failure = true;
            tap(PAD_Y);
            *failure = false;
            CHECK(has("Restore failed") && !has("Restored") && !has("Unavailable"));
            CHECK(has("Paused") && has("X Save   Y Restore   Slot 1"));
            tap(PAD_Y);
            CHECK(has("Restored") && !has("Restore failed") && has("10%"));
            CHECK(toy::now.percent[0] == 10 && driver::frame() == 1);
        }
        CHECK(s.frame(offline, r.held) == Step::Frozen && driver::frame() == 1);
        pad.buttons = PAD_B;
        CHECK(s.menu(offline, r.held) == Event::Back && s.screen(offline).empty());
        CHECK(s.frame(offline, r.held) == Step::Frozen);
        other.buttons = PAD_PLUS | PAD_A;
        CHECK(s.frame(offline, r.held) == Step::Played);
        CHECK(toy::last.player[1 - seat].buttons == PAD_A && !toy::last.player[seat].buttons);
        for (bool online : {true, false}) {
            auto denied = offline;
            denied.online = online;
            denied.tournament = !online;
            CHECK(s.show(offline) && has("Running"));
            CHECK(s.screen(denied).empty() && !s.show(offline));
            CHECK(s.open(r.training, r.host, offline));
        }
        s.close();
    }
}

void session_modes() {
    auto online = offline, tournament = offline, competitive = offline;
    online.online = tournament.tournament = competitive.competitive = true;
    for (auto denied : {PracticeMode{}, PracticeMode{Profile::Legacy}, PracticeMode{Profile::Vanilla, true},
                        PracticeMode{Profile(2), true}, online, tournament, competitive}) {
        Room r(false);
        PracticeSession session;
        CHECK(!session.open(r.training, r.host, denied) && !r.host.calls);
        CHECK(session.open(r.training, r.host, offline));
        const auto press = [&](uint32_t button) {
            r.held.player[0].buttons = button;
            CHECK(session.menu(offline, r.held) == Event::Preview);
            r.held.player[0].buttons = 0;
            CHECK(session.menu(offline, r.held) == Event::None);
        };
        CHECK(session.menu(offline, r.held) == Event::None);
        for (int i = 0; i < int(std::size(practice_controls)); ++i) {
            if (i != 6) press(PAD_RIGHT); // Status starts enabled.
            press(PAD_DOWN);
        }
        CHECK(r.host.camera && toy::shield[0] && toy::shield[1]);
        CHECK(r.training.state.cpu == gameplay::Tech::InPlace);
        for (int i = 0; i < 8; ++i) CHECK(session.controls().showing(Show(i)) && r.host.shows[i]);
        CHECK(!session.controls().showing(Show(8)));
        CHECK(session.save(offline, 0));
        r.held.player[1].buttons = PAD_PLUS;
        CHECK(session.frame(offline, r.held) == Step::Frozen);
        CHECK(session.frame(denied, r.held) == Step::Closed);
        CHECK(r.host.clean() && r.training.state.cpu == gameplay::Tech::Miss && !session.controls().frozen());
        CHECK(practice_screen(session.controls()).empty());
        const auto calls = r.host.calls;
        CHECK(session.menu(denied, r.held) == Event::None && !session.save(denied, 0));
        CHECK(session.load(denied, 0) == Loaded::Missing && session.frame(offline, r.held) == Step::Closed);
        CHECK(!driver::frame() && r.host.calls == calls && r.host.history_clears == 1);
        // A mode change may also first be observed during a menu or slot action.
        CHECK(session.open(r.training, r.host, offline));
        CHECK(session.load(denied, 0) == Loaded::Missing && !session.controls().opened());
        CHECK(session.open(r.training, r.host, offline));
        CHECK(!session.save(denied, 1) && !session.controls().opened());
        CHECK(session.open(r.training, r.host, offline));
        CHECK(session.menu(denied, r.held) == Event::None && !session.controls().opened());
    }
}
void competitive_and_vanilla() {
    for (int kind = 0; kind < 3; ++kind) {
        Room r;                                               // practice was on just before
        r.go("hitboxes"); r.press(0, PAD_RIGHT); r.go("shield_2"); r.press(0, PAD_RIGHT); r.go("camera_lock"); r.press(0, PAD_RIGHT);
        r.frame(PAD_PLUS);
        if (kind == 0) CHECK(!r.practice.open(r.training, r.host, true));
        if (kind == 1) CHECK(!r.practice.open(r.training, r.host, false, Profile::Vanilla));
        if (kind == 2) CHECK(!r.practice.open(r.training, r.host, false, Profile(2)));
        CHECK(r.host.clean() && !r.practice.opened() && !r.practice.frozen() && r.practice.view() == std::string() && r.practice.value("hitboxes") == -1);
        const int calls = r.host.calls;
        const auto steps = toy::steps;
        for (uint32_t b = 1; b <= PAD_STICK_R; b <<= 1) for (int port : {0, 1}) {
            CHECK(r.press(port, b) == Event::None && r.frame(port ? 0 : b, port ? b : 0) == Step::Closed);
        }
        CHECK(!r.practice.save(0) && r.practice.load(0) == Loaded::Missing && r.host.calls == calls && toy::steps == steps);
        CHECK(r.practice.open(r.training, r.host, false) && !r.practice.frozen() && r.practice.value("hitboxes") == 0);
    }
    Room fresh(false);
    CHECK(!fresh.practice.open(fresh.training, fresh.host, true) && fresh.host.calls == 0);
}
} // namespace

int main() {
    return run_cases("practice", {{"preview isolation", preview_isolation}, {"practice screen", practice_page}, {"held practice controls on reconnect", reconnect}, {"single step", single_step}, {"practice menu", menu}, {"CPU and saved positions", cpu_and_slots},
        {"saved positions after a change", slots_after_a_change}, {"ordered edits", ordered_edits},
        {"rewound two-seat branches", rewind_branches}, {"failed edited replay", edit_failures}, {"replay profile", replay_profile},
        {"competitive and Vanilla", competitive_and_vanilla}, {"session controls", session_controls},
        {"visible session", visible_session}, {"session modes", session_modes}});
}
