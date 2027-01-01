// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic matches, real menus and replay bytes. No controller, disk or window.
#include "caller.h"
#include "cases.h"

using namespace caller;
using namespace os;
namespace {
void begin(Host& h) {
    h.tap(PAD_A, 0);
    h.tap(PAD_A, 0);
    h.tap(PAD_A, PAD_A);
    h.tap(PAD_PLUS, 0);
    CHECK(h.tap(PAD_A, 0) == Go::Game && h.started == 1);
}

// Compare to an independent, uninterrupted rotation. A failed save must
// neither draw a stage nor count the game twice.
void retry_sequence() {
    for (auto rotation : {Rotation::Same, Rotation::Random, Rotation::RoundRobin})
    for (bool skip : {false, true}) for (bool unplug : {false, true}) {
        Content content, good;
        auto setup = Host::named();
        setup.friendlies = {rotation, skip};
        Host h(content, setup), reference(good, setup);
        begin(h);
        begin(reference);
        content.full = true;
        if (unplug) h.held.player[1] = {};
        const auto first = replay_file::write({setup.build, "settings", {h.held, h.held}, 5});
        CHECK(!first.empty());
        CHECK(h.finish(Outcome::PlayerTwo) == Go::Moved && h.menus.place() == Place::Results);
        CHECK(content.games.empty() && h.menus.replays().pending_autosave());
        const auto before = h.menus.game().stage;
        const int calls = content.calls;
        if (unplug) {
            CHECK(h.tap(PAD_A, 0) == Go::Stay);
            h.held.player[1].kind = PadKind::Pro;
            CHECK(h.tap(0, PAD_A) == Go::Stay); // reconnect while holding
        }
        CHECK(h.tap(PAD_A, PAD_B) == Go::Stay && content.calls == calls);
        CHECK(h.tap(0, PAD_A) == Go::Stay && content.calls == calls + 2); // one names + one write
        CHECK(h.started == 1 && h.ended == 1 && h.menus.game().stage == before);
        CHECK(h.menus.after_game().score() == Score{{0, 1}, 0});
        CHECK(h.menus.replays().pending_autosave() && content.games.empty());
        content.full = false;
        CHECK(h.tap(PAD_A, 0) == Go::Game && h.started == 2);
        CHECK(!h.menus.replays().pending_autosave() && content.games.size() == 1);
        CHECK(content.read("replay-000001") == first);
        for (int i = 0; i < 4; ++i) {
            const auto outcome = i == 0 ? Outcome::PlayerTwo : Outcome::Tie;
            CHECK(reference.finish(outcome) == (skip ? Go::Game : Go::Moved));
            if (!skip) CHECK(reference.tap(PAD_A, 0) == Go::Game);
            CHECK(h.menus.game().stage == reference.menus.game().stage);
            CHECK(h.menus.after_game().score() == reference.menus.after_game().score());
            h.held.player[0].buttons = PAD_X;
            CHECK(h.finish(Outcome::Tie) == (skip ? Go::Game : Go::Moved));
            h.held.player[0].buttons = 0;
            if (!skip) CHECK(h.tap(PAD_A, 0) == Go::Game);
        }
        CHECK(content.games.size() == 5 && content.read("replay-000001") == first);
        const auto second = replay_file::read(content.read("replay-000002").value_or(""));
        CHECK(second && second->pads.size() == 2 && second->pads[0].player[0].buttons == PAD_X);
    }
}

void leave_and_reselect() {
    Content content;
    auto setup = Host::named();
    setup.friendlies = {Rotation::Random, true};
    Host h(content, setup);
    begin(h);
    content.full = true;
    h.held.player[0].buttons = PAD_B;
    CHECK(h.finish(Outcome::Tie) == Go::Moved && h.menus.place() == Place::Fighters);
    h.held.player[0].buttons = 0;
    h.step();
    h.tap(PAD_PLUS, 0);
    CHECK(h.menus.place() == Place::Stages);
    const auto pick = h.menus.stage_screen().pick();
    CHECK(h.tap(PAD_PLUS, 0) == Go::Stay && h.tap(PAD_A, 0) == Go::Stay);
    CHECK(h.menus.stage_screen().pick() == pick && content.games.empty());
    content.full = false;
    CHECK(h.menus.replays().save_previous() == Kept::Saved);
    CHECK(h.tap(PAD_PLUS, 0) == Go::Game && content.games.size() == 1);
}

void manual_and_empty() {
    Content content;
    auto setup = Host::named();
    setup.friendlies = {Rotation::RoundRobin, true};
    setup.autosave = false;
    Host h(content, setup);
    begin(h);
    CHECK(h.finish(Outcome::Tie) == Go::Game && content.games.empty());
    CHECK(!h.menus.replays().pending_autosave());
    h.menus.replays().autosave(true);
    // An omitted recording is not a failed write. Enabling autosave must
    // not turn a previous manual recording into an automatic one.
    CHECK(h.menus.ended(Outcome::Tie, h.held) == Go::Game && content.games.empty());
    CHECK(h.menus.replays().save_previous() == Kept::Saved && content.games.size() == 1);
    content.full = true;
    CHECK(h.finish(Outcome::Tie) == Go::Moved && h.menus.replays().pending_autosave());
    h.menus.replays().autosave(false);
    CHECK(h.tap(PAD_A, 0) == Go::Game && content.games.size() == 1);
}
} // namespace
int main() {
    return run_cases("friendly retry", {{"failed autosave across rejoin", retry_sequence},
        {"leave and reselect", leave_and_reselect}, {"manual and empty recordings", manual_and_empty}});
}
