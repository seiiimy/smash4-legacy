// SPDX-License-Identifier: GPL-3.0-or-later
// The screens around fighter select, as sprites: what they say, that it fits, and that focus is never color alone.
#include "../../game/presentation/screens.h"
#include "caller.h"
#include "cases.h"

using namespace caller;
using namespace os;
namespace {
using Sprites = std::vector<Sprite>;
ScreenInfo about(Menus& menus) {
    ScreenInfo info;
    info.stages = menus.stage_screen().offered();
    info.fighter = [](const std::string& id) { return "The " + id; };
    info.stage = [](const std::string& id) { return "At " + id; };
    return info;
}
Sprites now(Host& h) { return other_screen(preview(h.menus), about(h.menus)); }
const Sprite* find(const Sprites& all, Sprite::Kind kind, const std::string& id, int port = -1) {
    for (const auto& s : all) if (s.kind == kind && s.id == id && s.port == port) return &s;
    return nullptr;
}
bool says(const Sprites& all, const std::string& words, int port = -1) { return find(all, Sprite::Text, words, port); }
std::vector<std::string> words(const Sprites& all) {
    std::vector<std::string> out;
    for (const auto& s : all) if (s.kind == Sprite::Text) out.push_back(s.id);
    return out;
}
// Everything inside the screen, no text on another text, and nothing empty.
bool fits(const Sprites& all) {
    for (size_t i = 0; i < all.size(); ++i) {
        const auto& a = all[i];
        if (a.id.empty() || a.w <= 0 || a.h <= 0 || a.x < 0 || a.y < 0 || a.x + a.w > 1456.5f || a.y + a.h > 819.5f) return false;
        if (a.kind != Sprite::Text) continue;
        for (size_t j = 0; j < i; ++j) {
            const auto& b = all[j];
            if (b.kind == Sprite::Text && a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h) return false;
        }
    }
    return true;
}
void go(Host& h, std::initializer_list<uint32_t> buttons) { for (uint32_t b : buttons) h.tap(b, 0); }

void title_and_main() {
    Content content;
    Host h(content);
    CHECK(says(now(h), "Press A or Start") && fits(now(h)));
    go(h, {PAD_A});
    std::vector<std::vector<std::string>> seen;
    for (const char* line : {"Smash: Two players in the same room.", "Practice: Train alone or together, one frame at a time if you like.",
                             "Options: Buttons, L-cancel, buffer, rumble and rules.", "Replays: Watch your saved games."}) {
        const auto s = now(h);
        CHECK(says(s, line) && fits(s) && find(s, Sprite::Layer, "main-menu/cursor"));
        for (const auto& before : seen) CHECK(words(s) != before);
        seen.push_back(words(s));
        go(h, {PAD_DOWN});
    }
}
void practice_availability() {
    for (bool competitive : {false, true}) {
        Content content;
        auto setup = Host::named();
        setup.competitive = competitive;
        Host h(content, setup);
        go(h, {PAD_A});
        const auto menu = now(h);
        CHECK(says(menu, "Practice") == !competitive);
        CHECK(bool(find(menu, Sprite::Layer, "main-menu/practice-button")) == !competitive);
        go(h, {PAD_DOWN});
        CHECK(h.menus.focus() == (competitive ? MainEntry::Options : MainEntry::Practice));
        CHECK(fits(now(h)));
    }
}
void missing_stages() {
    Content content;
    const auto stages = content.list;
    content.list.clear();
    Host h(content);
    go(h, {PAD_A, PAD_A});
    h.tap(PAD_A, PAD_A);
    for (int attempt = 0; attempt < 2; ++attempt) {
        h.tap(PAD_PLUS, 0);
        const auto calls = content.calls;
        h.step();
        const auto v = preview(h.menus);
        CHECK(v.place == Place::Fighters && !v.can_continue && v.can_retry_stages);
        CHECK(fighter_status(v).id == "No stages. Press Start to retry");
        CHECK(content.calls == calls);
    }
    h.held.player[1].kind = PadKind::None;
    h.step();
    CHECK(fighter_status(preview(h.menus)).id == "Player 2: connect a controller");
    h.held.player[1].kind = PadKind::Pro;
    h.step();
    if (preview(h.menus).players[1].state == PlayerPanel::Choosing) h.tap(0, PAD_A);
    CHECK(preview(h.menus).can_retry_stages);
    content.list = stages;
    h.tap(0, PAD_PLUS);
    CHECK(h.menus.place() == Place::Stages && !preview(h.menus).can_retry_stages);
    h.tap(0, PAD_B);
    CHECK(fighter_status(preview(h.menus)).id == "Press Start to choose a stage");
}
void fighter_status_line() {
    const auto status = [](Host& h) { return fighter_status(preview(h.menus)).id; };
    const auto plug = [](Host& h, bool one, bool two) {
        h.held.player[0].kind = one ? PadKind::GameCube : PadKind::None;
        h.held.player[1].kind = two ? PadKind::Pro : PadKind::None;
        h.step();
    };
    Content content;
    Host h(content);
    CHECK(status(h).empty());
    go(h, {PAD_A, PAD_A});
    CHECK(status(h) == "Both players: press A when ready");
    h.tap(PAD_A, 0);
    CHECK(status(h) == "Player 2: press A when ready");
    h.tap(PAD_PLUS, 0);
    CHECK(h.menus.place() == Place::Fighters);
    plug(h, true, false);                                   // one who is ready still waits for the other in a versus game
    CHECK(status(h) == "Player 2: connect a controller");
    plug(h, false, true);
    CHECK(status(h) == "Player 1: connect a controller");
    plug(h, false, false);
    CHECK(status(h) == "Connect two controllers");
    plug(h, true, true);
    h.tap(preview(h.menus).players[0].state == PlayerPanel::Ready ? 0u : uint32_t(PAD_A), PAD_A);
    CHECK(status(h) == "Press Start to choose a stage");
    // It lies on no other text and on no panel.
    auto all = fighter_screen(h.menus.fighters(), content.fighters.list, [](const std::string& id) { return id; });
    const auto line = fighter_status(preview(h.menus));
    for (const auto& s : all) if (s.kind == Sprite::Text || s.kind == Sprite::Portrait || s.id == "logo" || s.id == "bottom-bar")
        CHECK(s.x >= line.x + line.w || line.x >= s.x + s.w || s.y >= line.y + line.h || line.y >= s.y + s.h);
    h.tap(0, PAD_PLUS);
    CHECK(h.menus.place() == Place::Stages && status(h).empty());

    Host alone(content);                                    // in practice one player is enough
    go(alone, {PAD_A, PAD_DOWN, PAD_A});
    plug(alone, false, false);
    CHECK(status(alone) == "Connect a controller");
    plug(alone, true, false);
    CHECK(status(alone) == "Player 1: press A when ready");
    alone.tap(PAD_A, 0);
    CHECK(status(alone) == "Press Start to choose a stage");
    plug(alone, true, true);                                // whoever joins has to be ready too
    CHECK(status(alone) == "Player 2: press A when ready");
}
void option_pages() {
    Content content;
    auto setup = Host::named();
    setup.names[1] = "";
    Host h(content, setup);
    go(h, {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A});
    auto s = now(h);
    CHECK(says(s, "AAA", 0) && says(s, "Player 2, not saved", 1) && says(s, "Controls  1 / 3", 0) && says(s, "> A", 0) && says(s, "acts as A", 0));
    h.tap(PAD_RIGHT, PAD_R);
    s = now(h);
    // One changes a button, the other turns the page. A star marks what is not the standard.
    CHECK(says(s, "acts as B *", 0) && says(s, "Assist  2 / 3", 1) && says(s, "> L-cancel", 1) && says(s, "Automatic", 1) && says(s, "None", 1) && says(s, "On", 1));
    CHECK(find(s, Sprite::Layer, "options/row-lit", 0)->y == find(s, Sprite::Layer, "options/row-lit", 1)->y);
    h.tap(PAD_DOWN, PAD_RIGHT);
    h.tap(0, PAD_DOWN);
    h.tap(0, PAD_RIGHT);
    CHECK(says(now(h), "> B", 0) && says(now(h), "Manual *", 1) && says(now(h), "> Input buffer", 1) && says(now(h), "1 frame *", 1));
    h.tap(0, PAD_RIGHT);
    CHECK(says(now(h), "2 frames *", 1));
    // The rules are the same set on both sides.
    h.tap(PAD_L, PAD_R);
    h.tap(PAD_RIGHT, 0);
    s = now(h);
    for (int i : {0, 1}) CHECK(says(s, "Rules for both  3 / 3", i) && says(s, "> Jump-cancel grab", i) && says(s, "On *", i) && says(s, "Off", i));
    h.held.player[1].kind = PadKind::None;
    h.step();
    CHECK(says(now(h), "No controller", 1) && !says(now(h), "Rules for both  3 / 3", 1) && fits(now(h)));
    content.full = true;
    h.tap(PAD_B, 0);
    CHECK(says(now(h), "Options not saved. Reopen Options to retry.") && fits(now(h)));
    h.tap(PAD_A, 0);
    CHECK(says(now(h), "Options not saved. Press B to retry.") && fits(now(h)));
    CHECK(says(now(h), "Not saved: P1, rules"));             // player two is a guest and has nothing to save
    CHECK(says(now(h), "Hold Z or ZR and press A to discard page edits"));
    content.full = false;
    h.tap(PAD_B, 0);
    CHECK(!says(now(h), "Options not saved. Reopen Options to retry.") && fits(now(h)));
    // Every row of every page has a name and says something for each value.
    for (int o = 0; o < OPTIONS; ++o) {
        CHECK(*option_label(options[o].id));
        std::set<std::string> texts;
        for (int value = 0; value < options[o].count; ++value) texts.insert(option_text(o, value));
        CHECK(texts.size() == options[o].count);
    }
    CHECK(!*option_label("nothing"));
    CHECK(unsaved_text({}).empty() && unsaved_text({{true, true}, true, true}) == "Not saved: P1, P2, rules, another tag");
}
void replay_rows() {
    Content content;
    Host h(content);
    go(h, {PAD_A, PAD_UP, PAD_A});
    CHECK(says(now(h), "No replays yet") && says(now(h), "X saves the last game   B goes back") && fits(now(h)));
    for (int i = 0; i < 12; ++i) h.menus.replays().finished({"", "settings", std::vector<driver::Pads>(size_t(3600 + i * 60), h.held), 5});
    content.games["replay-000011"] = "not a replay";
    go(h, {PAD_B, PAD_A});
    auto s = now(h);
    CHECK(says(s, "1 / 12") && says(s, "> replay-000012") && says(s, "1:11") && says(s, "Damaged") && says(s, "replay-000005") && !says(s, "replay-000004") && fits(s));
    for (int i = 0; i < 12; ++i) {                          // the row under the cursor is always on the screen
        s = now(h);
        const auto name = std::string("> replay-0000") + (12 - i < 10 ? "0" : "") + std::to_string(12 - i);
        const auto *row = find(s, Sprite::Text, name), *lit = find(s, Sprite::Layer, "replays/row-lit");
        CHECK(row && lit && row->y > lit->y && row->y + row->h < lit->y + lit->h && fits(s));
        go(h, {PAD_DOWN});
    }
    CHECK(play_time(0) == "0:00" && play_time(599) == "0:09" && play_time(3600 * 12 + 60 * 59) == "12:59");
}
void to_stages(Host& h) {
    go(h, {PAD_A, PAD_A});
    h.tap(PAD_A, PAD_A);
    go(h, {PAD_PLUS});
    CHECK(h.menus.place() == Place::Stages);
}
void stage_grid() {
    Content content;
    const auto made = content.list[0];
    content.list.clear();
    for (int i = 0; i < 45; ++i) {
        auto s = made;
        s.id = "s" + std::to_string(i);
        s.preview = s.id + "-picture";
        content.list.push_back(s);
    }
    Host h(content);
    to_stages(h);
    auto s = now(h);
    CHECK(says(s, "At s0") && says(s, "Look: original") && says(s, "Page 1 / 2") && says(s, "Random") && fits(s));
    CHECK(find(s, Sprite::Picture, "s39-picture") && !find(s, Sprite::Picture, "s40-picture"));
    CHECK(find(s, Sprite::Stock, "alpha-c0-stock", 0) && find(s, Sprite::Stock, "alpha-c1-stock", 1));
    go(h, {PAD_X});
    CHECK(says(now(h), "Look: alt1") && find(now(h), Sprite::Picture, "arena-alt1-picture"));
    go(h, {PAD_LEFT});                                      // around the end, to the random entry
    s = now(h);
    CHECK(find(s, Sprite::Layer, "stage-select/tab-random-selected") && find(s, Sprite::Layer, "stage-select/preview-frame-random"));
    CHECK(!find(s, Sprite::Layer, "stage-select/thumb-lit") && !says(s, "Random") && says(s, "Page 2 / 2") && fits(s));
    go(h, {PAD_LEFT});
    s = now(h);
    const auto *lit = find(s, Sprite::Layer, "stage-select/thumb-lit"), *big = find(s, Sprite::Picture, "s44-picture");
    CHECK(says(s, "At s44") && lit && big && big->w > 600 && find(s, Sprite::Picture, "s40-picture") && !find(s, Sprite::Picture, "s39-picture"));
    for (const auto& x : s) if (x.kind == Sprite::Picture && lit && x.x == lit->x + 8 && x.y == lit->y + 8) CHECK(&x > lit);    // not covered
    CHECK(lit && lit->x + 8 == 170 + 4 * 112 && lit->y + 8 == 419);

    auto setup = Host::named();
    setup.alternates = Alternates::Random;
    Host any(content, setup);
    to_stages(any);
    CHECK(says(now(any), "Look: random"));
}
void hidden_stage() {
    Content content;
    content.list.back().offer = Offer::Hidden;
    Host h(content);
    to_stages(h);
    CHECK(h.menus.stage_screen().choose("harbor"));
    const auto hidden = now(h);
    CHECK(says(hidden, "At harbor") && find(hidden, Sprite::Picture, "harbor-picture") && fits(hidden));
    CHECK(find(hidden, Sprite::Picture, "arena-picture") && !find(hidden, Sprite::Layer, "stage-select/thumb-lit"));
    CHECK(!find(hidden, Sprite::Layer, "stage-select/tab-random-selected"));
    CHECK(h.menus.stage_screen().choose("arena"));
    const auto visible = now(h);
    CHECK(says(visible, "At arena") && find(visible, Sprite::Layer, "stage-select/thumb-lit"));
}
void failed_friendly() {
    Content content;
    auto setup = Host::named();
    setup.friendlies = {Rotation::Same, true};
    Host h(content, setup);
    to_stages(h);
    CHECK(h.tap(PAD_A, 0) == Go::Game);
    content.full = true;
    const auto warning = "Replay not saved. A retries before play.";
    CHECK(h.finish(Outcome::Tie) == Go::Moved);
    CHECK(says(now(h), warning) && fits(now(h)));
    h.tap(PAD_B, 0);
    CHECK(!preview(h.menus).replay_retry);
    h.tap(PAD_PLUS, 0);
    CHECK(says(now(h), warning) && fits(now(h)));
    content.full = false;
    CHECK(h.tap(PAD_A, 0) == Go::Game);
    CHECK(!preview(h.menus).replay_retry && content.games.size() == 1);
}
void after_a_game() {
    struct Case { Outcome outcome; const char* text; int winner; };
    for (const auto& c : {Case{Outcome::PlayerOne, "AAA wins", 0}, {Outcome::PlayerTwo, "Player 2 wins", 1}, {Outcome::Tie, "Tie", -1}, {Outcome::NoContest, "No contest", -1}}) {
        Content content;
        auto setup = Host::named();
        setup.names[1] = "";
        Host h(content, setup);
        to_stages(h);
        CHECK(h.tap(PAD_A, 0) == Go::Game && now(h).empty());
        h.finish(c.outcome);
        auto s = now(h);
        CHECK(says(s, c.text) && says(s, "Winner", 0) == (c.winner == 0) && says(s, "Winner", 1) == (c.winner == 1) && fits(s));
        CHECK(says(s, "Wins: " + std::to_string(c.winner == 0), 0) && says(s, "Wins: " + std::to_string(c.winner == 1), 1) && says(s, "Ties: 1") == (c.outcome == Outcome::Tie));
        CHECK(says(s, "The alpha", 0) && says(s, "The alpha", 1) && says(s, "At arena"));
        CHECK(find(s, Sprite::Portrait, "alpha-c0-portrait", 0) && find(s, Sprite::Portrait, "alpha-c1-portrait", 1));
        CHECK(says(s, "A goes on   B goes back to the fighters"));
        h.held.player[1].kind = PadKind::None;              // the result stays, and the screen says why A does nothing
        h.step();
        s = now(h);
        CHECK(says(s, "A controller is missing   B goes back to the fighters") && says(s, c.text) && find(s, Sprite::Portrait, "alpha-c1-portrait", 1));
    }
}
void any_frame() {
    static constexpr uint32_t buttons[] = {0, 0, PAD_A, PAD_A, PAD_A, PAD_B, PAD_PLUS, PAD_PLUS, PAD_X, PAD_Y, PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_R};
    int seen = 0;
    bool good = true;
    for (unsigned seed = 0; seed < 4; ++seed) {
        Content content;
        Host h(content);
        std::mt19937 random(seed);
        for (int n = 0; n < 4000; ++n) {
            for (auto& pad : h.held.player) pad.buttons = buttons[random() % std::size(buttons)];
            h.held.player[1].kind = random() % 100 ? PadKind::Pro : PadKind::None;
            const auto before = preview(h.menus);
            const auto old = now(h);
            if (before.place == Place::Play) h.finish(Outcome(n % 4)); else h.step();
            const auto after = preview(h.menus);
            const auto s = now(h);
            seen |= 1 << int(after.place);
            const bool drawn = after.place != Place::Play && after.place != Place::Fighters;
            good &= drawn == !s.empty() && fits(s);
            if (after.place == Place::Fighters) {           // the line tells the truth: Start goes on exactly when it says so
                Menus next = h.menus;
                auto pads = h.held;
                for (auto& pad : pads.player) pad.buttons = 0;
                next.frame(pads);
                for (auto& pad : pads.player) pad.buttons = PAD_PLUS;
                next.frame(pads);
                const auto line = fighter_status(after).id;
                good &= !line.empty() && (line == "Press Start to choose a stage") == (next.place() == Place::Stages);
            } else good &= fighter_status(after).id.empty();
            for (const auto& x : s) good &= x.id.find("cpu") == std::string::npos;
            // Moving the focus changes words or a picture on the screen, not only a layer that can be lost on someone.
            if (before.place == after.place && drawn && (before.entry != after.entry || before.options != after.options || before.replay != after.replay)) good &= words(old) != words(s);
        }
    }
    CHECK(good && seen == 0x1FE);
    CHECK(other_screen(Preview{}, {}).empty());
}
} // namespace

int main() {
    return run_cases("screen", {{"title and main menu", title_and_main}, {"practice availability", practice_availability},
        {"fighter select status", fighter_status_line}, {"missing stages", missing_stages},
        {"options", option_pages}, {"replays", replay_rows}, {"stage select", stage_grid}, {"hidden stage", hidden_stage},
        {"results", after_a_game}, {"failed friendly save", failed_friendly}, {"any frame", any_frame}});
}
