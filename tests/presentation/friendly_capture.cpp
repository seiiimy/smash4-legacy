// SPDX-License-Identifier: GPL-3.0-or-later
// In-memory host. Outcomes and hashes here are supplied, never title proof.
#include "../../host/friendly_capture.h"
#include "../../game/presentation/screens.h"
#include "caller.h"
#include "cases.h"

namespace {
using namespace caller;
using namespace os;
using host::menu::FriendlyCapture;
constexpr driver::Hashes first{11, 12, 13, 14}, second{21, 22, 23, 24};

SessionSetup setup(bool competitive = false) {
    auto s = Host::named();
    s.friendlies = {Rotation::Same, true};
    s.competitive = competitive;
    return s;
}

struct Fixture {
    Content data;
    Host h;
    modes::StageRun stages;
    explicit Fixture(bool competitive = false) : h(data, setup(competitive)) {
        h.tap(PAD_A, 0);
        h.tap(PAD_A, 0);
        h.tap(PAD_A, PAD_A);
        h.tap(PAD_PLUS, 0);
        CHECK(h.tap(PAD_A, 0) == Go::Game);
        CHECK(stages.open(data, {Profile::Legacy, h.setup.build, "rules", h.setup.alternates, h.setup.seed}));
        CHECK(stages.confirm("arena"));
    }
};

void disconnect_and_retry() {
    Fixture f;
    auto& h = f.h;
    FriendlyCapture capture(h.menus, f.stages, "match", 2200);
    CHECK(capture.ready());
    auto played = h.held;
    played.player[0].buttons = PAD_X;
    CHECK(capture.confirm(2201, played, first));
    played.player[1].buttons = PAD_Y;
    CHECK(capture.confirm(2202, played, second));
    h.held.player[1] = {};
    f.data.full = true;
    auto result = capture.complete(Outcome::PlayerTwo, 2202, second, h.held);
    CHECK(result && result->next == Go::Moved && result->replay_write_failed);
    CHECK(!capture.ready() && !capture.complete(Outcome::Tie, 2202, second, h.held));
    auto view = preview(h.menus);
    CHECK(view.place == Place::Results && view.outcome == Outcome::PlayerTwo && view.replay_retry);
    CHECK(view.score == Score{{0, 1}, 0} && f.data.games.empty());
    const auto sprites = other_screen(view, {});
    CHECK(std::any_of(sprites.begin(), sprites.end(), [](const auto& s) {
        return s.kind == Sprite::Text && s.id.find("Replay not saved") != std::string::npos;
    }));
    CHECK(h.tap(PAD_A, 0) == Go::Stay);
    h.held.player[1].kind = PadKind::Pro;
    CHECK(h.tap(0, PAD_A) == Go::Stay); // held at reconnect
    CHECK(h.tap(0, PAD_A) == Go::Stay && f.data.games.empty());
    f.data.full = false;
    CHECK(h.tap(PAD_A, 0) == Go::Game && f.data.games.size() == 1);
    const auto game = replay_file::read(f.data.read("replay-000001").value_or(""));
    CHECK(game && game->build == h.setup.build && game->pads.size() == 2 &&
          game->settings == modes::replay_settings(f.stages, "match") && game->end == second.memory);
    if (!game || game->pads.size() != 2) return;
    CHECK(game->pads[0].player[0].buttons == PAD_X && game->pads[0].player[1].buttons == 0);
    CHECK(game->pads[1].player[1].kind == PadKind::Pro && game->pads[1].player[1].buttons == PAD_Y);
}

void stale_skip() {
    Fixture f;
    auto& h = f.h;
    FriendlyCapture first_game(h.menus, f.stages, "one", 0), stale(h.menus, f.stages, "one", 0);
    CHECK(first_game.confirm(1, h.held, first) && stale.confirm(1, h.held, first));
    const auto result = first_game.complete(Outcome::Tie, 1, first, h.held);
    CHECK(result && result->next == Go::Game && !result->replay_write_failed);
    CHECK(!stale.ready() && !stale.complete(Outcome::PlayerOne, 1, first, h.held));
    CHECK(f.data.games.size() == 1 && h.menus.after_game().score() == Score{{0, 0}, 1});
    FriendlyCapture next(h.menus, f.stages, "two", 1);
    CHECK(next.confirm(2, h.held, second));
    CHECK(next.complete(Outcome::PlayerOne, 2, second, h.held).has_value());
    CHECK(f.data.games.size() == 2 && h.menus.after_game().score() == Score{{1, 0}, 1});
}

void invalid() {
    Fixture f;
    auto& h = f.h;
    Fixture competitive(true);
    CHECK(!FriendlyCapture(competitive.h.menus, competitive.stages, "match", 0).ready());
    CHECK(!FriendlyCapture(h.menus, f.stages, "", 0).ready());
    auto other = f.stages;
    CHECK(other.confirm("harbor") && !FriendlyCapture(h.menus, other, "match", 0).ready());
    for (int bad = 0; bad < 7; ++bad) {
        FriendlyCapture capture(h.menus, f.stages, "match", 10);
        CHECK(capture.confirm(11, h.held, first));
        if (bad < 2) CHECK(!capture.confirm(bad ? 13 : 11, h.held, second));
        if (bad == 2) {
            auto lossy = h.held;
            lossy.player[1].left_x = .125f;
            CHECK(!capture.confirm(12, lossy, second));
        }
        const auto winner = bad == 3 ? Outcome::NoContest : bad == 4 ? Outcome(99) : Outcome::PlayerTwo;
        CHECK(!capture.complete(winner, bad == 5 ? 12 : 11, bad == 6 ? second : first, h.held));
        CHECK(!capture.ready() && !capture.complete(Outcome::PlayerOne, 11, first, h.held));
        CHECK(h.menus.playing() == Go::Game && f.data.games.empty() && h.menus.after_game().score() == Score{});
    }
}
} // namespace

int main() {
    return run_cases("friendly capture", {{"confirmed bytes survive reconnect", disconnect_and_retry},
        {"skip rejects stale callbacks", stale_skip}, {"invalid capture and end", invalid}});
}
