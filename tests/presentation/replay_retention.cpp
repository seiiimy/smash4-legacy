// SPDX-License-Identifier: GPL-3.0-or-later
// Autosaves that fail while nothing waits for them: no game of a set is lost, and both players are told.
// Made-up games, real menus and replay bytes, in memory and in a temporary folder.
#include "../../game/modes/replay.h"
#include "../../game/presentation/screens.h"
#include "caller.h"
#include "cases.h"
#include <random>
#include <stdexcept>

using namespace caller;
using namespace os;
namespace {
std::string name(int n) { return "replay-00000" + std::to_string(n); }
struct Set {
    Content content;
    Host h;
    int played = 0;
    static SessionSetup make(bool competitive, FriendlySettings friendlies = {}) {
        auto s = Host::named();
        s.competitive = competitive;
        s.friendlies = friendlies;
        return s;
    }
    explicit Set(bool competitive, FriendlySettings friendlies = {}) : h(content, make(competitive, friendlies)) { h.tap(PAD_A, 0); h.tap(PAD_A, 0); }

    Go tap(int port, uint32_t b) { return port ? h.tap(0, b) : h.tap(b, 0); }
    void start(int port) {
        for (int i : {0, 1}) if (!h.menus.fighters().view(i).confirmed) tap(i, PAD_A);
        tap(port, PAD_PLUS);
        CHECK(tap(port, PAD_A) == Go::Game);
    }
    // Every game has other bytes, so one that is missing, twice or out of order shows.
    Go end(Outcome outcome) {
        ++played;
        const Go go = h.menus.ended(outcome, h.held, {"", "game " + std::to_string(played), std::vector<driver::Pads>(size_t(played), h.held), uint64_t(played)});
        h.follow(go);
        return go;
    }
    // The files are games 1 to n, each whole and in order.
    bool saved(int n) {
        if (int(content.games.size()) != n) return false;
        for (int i = 1; i <= n; ++i) {
            const auto r = content.games.contains(name(i)) ? replay_file::read(content.games[name(i)]) : std::nullopt;
            if (!r || r->settings != "game " + std::to_string(i) || r->pads.size() != size_t(i) || r->end != uint64_t(i)) return false;
        }
        return true;
    }
    std::string warning() const {
        std::string out;
        const auto p = preview(h.menus);
        const auto all = other_screen(p, {});
        for (const auto& s : all) if (s.kind == Sprite::Text && s.id.find("not saved") != std::string::npos && s.id.find("eplay") != std::string::npos) {
            CHECK(out.empty());
            out = s.id;
            for (const auto& other : all) if (&other != &s && other.kind == Sprite::Text)
                CHECK(s.x >= other.x + other.w || other.x >= s.x + s.w || s.y >= other.y + other.h || other.y >= s.y + s.h);
        }
        return out;
    }
    int unsaved() const { return preview(h.menus).unsaved_replays; }
};

void nothing_lost_in_a_set() {
    // Five games. The disk takes none of the first `bad`, and nobody is held up for it, in a tournament or without a rotation.
    for (bool competitive : {false, true}) for (int me : {0, 1}) for (int bad = 0; bad <= 5; ++bad) {
        Set s(competitive);
        for (int g = 1; g <= 5; ++g) {
            s.start(me);
            CHECK(s.warning().empty() && s.unsaved() == 0);         // nothing over the game
            s.content.full = g <= bad;
            CHECK(s.end(g % 2 ? Outcome::PlayerOne : Outcome::PlayerTwo) == Go::Moved && s.h.menus.place() == Place::Results);
            const int left = g <= bad ? g : 0;
            CHECK(s.unsaved() == left && s.saved(g - left));
            CHECK(!preview(s.h.menus).replay_retry && preview(s.h.menus).score == Score{{1 - (g + 1) % 2, g % 2 ? 0 : 1}, 0});
            CHECK(s.warning() == (!left ? "" : left == 1 ? "1 replay not saved. X in Replays retries." : std::to_string(left) + " replays not saved. X in Replays retries."));
            const int calls = s.content.calls;                      // idle frames do not touch the disk
            for (int i = 0; i < 30; ++i) CHECK(s.h.step() == Go::Stay);
            CHECK(s.content.calls == calls);
            CHECK(s.tap(1 - me, PAD_A) == Go::Moved && s.h.menus.place() == Place::Fighters);
        }
    }
}
void saved_from_the_list() {
    // Either player saves them in Replays, also one at a time if the disk takes only some, and with the other one gone.
    for (int me : {0, 1}) for (bool alone : {false, true}) {
        Set s(false);
        s.content.full = true;
        for (int g = 1; g <= 3; ++g) { s.start(me); s.end(Outcome::Tie); s.tap(me, PAD_B); }
        if (alone) { s.h.held.player[1 - me] = {}; s.h.step(); }
        while (s.h.menus.place() != Place::Main) s.tap(me, PAD_B);
        CHECK(s.warning() == "3 replays not saved. Press X in Replays.");
        s.tap(me, PAD_UP);
        s.tap(me, PAD_A);
        CHECK(s.h.menus.place() == Place::Replays && s.warning() == "3 replays not saved. Press X to retry." && s.content.games.empty());
        CHECK(s.tap(me, PAD_X) == Go::Stay && s.unsaved() == 3 && s.content.games.empty());
        s.content.full = false;
        CHECK(s.tap(me, PAD_X) == Go::Moved && s.saved(3) && s.unsaved() == 0 && s.warning().empty());
        CHECK(preview(s.h.menus).replays.size() == 3 && preview(s.h.menus).replays[0].id == name(3));
        CHECK(s.tap(me, PAD_X) == Go::Stay && s.saved(3));          // one game is one file
        CHECK(s.tap(me, PAD_A) == Go::Replay && s.h.menus.replays().pick()->settings == "game 3");
    }
}
// Takes only so many files.
struct Small final : ReplayStore {
    std::map<std::string, std::string> files;
    size_t room = 0;
    std::vector<std::string> names() override { std::vector<std::string> n; for (const auto& f : files) n.push_back(f.first); return n; }
    std::optional<std::string> read(const std::string& n) override { if (!files.contains(n)) return {}; return files[n]; }
    bool write(const std::string& n, const std::string& d) override { return files.size() < room && files.emplace(n, d).second; }
};
Recording game(int n, size_t frames = 3) {
    return {"", "game " + std::to_string(n), std::vector<driver::Pads>(frames, {{{PadKind::GameCube, PAD_A}, {PadKind::Pro}}}), uint64_t(n)};
}
std::string listed(ReplayStore& store) {
    std::string out;
    auto names = store.names();
    std::sort(names.begin(), names.end());
    for (const auto& n : names) { const auto r = replay_file::read(store.read(n).value_or("")); out += r ? r->settings.substr(5) + " " : "? "; }
    return out;
}
void some_go_through() {
    Small disk;
    Replays replays;
    CHECK(replays.open(disk, "build", true));
    for (int n = 1; n <= 4; ++n) CHECK(replays.finished(game(n)) == Kept::Failed && replays.unsaved() == n);
    MenuInput x;
    x.plugged = {true, true};
    x.pressed[1] = MENU_NEXT;
    for (size_t room = 1; room <= 4; ++room) {
        CHECK(replays.tick(x) == Event::None && replays.unsaved() == int(5 - room));
        disk.room = room;
        CHECK(replays.tick(x) == Event::Preview && replays.unsaved() == int(4 - room) && replays.list().size() == room);
    }
    CHECK(listed(disk) == "1 2 3 4 " && replays.tick(x) == Event::None && !replays.pending_autosave());
    // One goes through with the next game, and the order stays.
    disk.room = 4;
    CHECK(replays.finished(game(5)) == Kept::Failed && replays.finished(game(6)) == Kept::Failed);
    disk.room = 5;
    CHECK(replays.finished(game(7)) == Kept::Failed && listed(disk) == "1 2 3 4 5 " && replays.unsaved() == 2);
    disk.room = 99;
    CHECK(replays.finished(game(8)) == Kept::Saved && listed(disk) == "1 2 3 4 5 6 7 8 " && replays.unsaved() == 0);
}
void manual_and_limits() {
    // Without autosave only the last game is kept, as before. What waited from autosave is still saved with it.
    Small disk;
    Replays replays;
    CHECK(replays.open(disk, "build", false));
    for (int n = 1; n <= 3; ++n) CHECK(replays.finished(game(n)) == Kept::Memory && replays.unsaved() == 0);
    disk.room = 99;
    CHECK(replays.save_previous() == Kept::Saved && listed(disk) == "3 ");
    disk = {};
    CHECK(replays.open(disk, "build", true));
    for (int n = 1; n <= 3; ++n) CHECK(replays.finished(game(n)) == Kept::Failed);
    replays.autosave(false);  // game three was recorded before the change
    CHECK(!replays.pending_autosave() && replays.unsaved() == 3);
    CHECK(replays.finished(game(4)) == Kept::Memory && replays.unsaved() == 3 && disk.files.empty());
    disk.room = 99;
    CHECK(replays.save_previous() == Kept::Saved && listed(disk) == "1 2 3 4 " && replays.unsaved() == 0);
    // A game that cannot be written takes nobody's place.
    disk.room = 0;
    replays.autosave(true);
    CHECK(replays.finished(game(5)) == Kept::Failed && replays.finished(game(6, 0)) == Kept::Failed && replays.unsaved() == 1);
    disk.room = 99;
    CHECK(replays.save_previous() == Kept::Saved && listed(disk) == "1 2 3 4 5 ");
    // Memory is not endless. Games of an hour, and the oldest go first.
    disk = {};
    CHECK(replays.open(disk, "build", true));
    for (int n = 1; n <= 25; ++n) CHECK(replays.finished(game(n, replay_file::most_frames)) == Kept::Failed);
    const int kept = replays.unsaved();
    CHECK(kept > 15 && kept < 25);
    disk.room = 99;
    CHECK(replays.save_previous() == Kept::Saved && int(disk.files.size()) == kept);
    CHECK(replay_file::read(disk.files.begin()->second)->end == uint64_t(26 - kept) && replay_file::read(disk.files.rbegin()->second)->end == 25);
}
void rotations_still_wait() {
    // With a rotation the next game waits for the save, so there is never more than one.
    for (auto rotation : {Rotation::Same, Rotation::Random, Rotation::RoundRobin}) for (bool skip : {false, true}) {
        Set s(false, {rotation, skip});
        s.start(0);
        s.content.full = true;
        CHECK(s.end(Outcome::Tie) == Go::Moved && s.h.menus.place() == Place::Results && s.unsaved() == 1);
        CHECK(s.warning() == "Replay not saved. A retries before play." && s.tap(0, PAD_A) == Go::Stay && s.unsaved() == 1);
        s.content.full = false;
        CHECK(s.tap(1, PAD_A) == Go::Game && s.saved(1) && s.unsaved() == 0);
    }
}
void on_a_real_folder() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("s4-replays-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(root)) throw std::runtime_error("test directory already exists");
    {
        std::ofstream(root / "legacy") << "a file where the folder should be";
        modes::ReplayDirectory disk(root / "legacy");
        Replays replays;
        CHECK(replays.open(disk, "build", true));
        for (int n = 1; n <= 3; ++n) CHECK(replays.finished(game(n)) == Kept::Failed);
        CHECK(fs::is_regular_file(root / "legacy") && replays.unsaved() == 3);
        fs::remove(root / "legacy");
        CHECK(replays.finished(game(4)) == Kept::Saved && listed(disk) == "1 2 3 4 " && replays.unsaved() == 0);
        // Another start finds them all, and nothing else was left behind.
        modes::ReplayDirectory again(root / "legacy");
        Replays next;
        CHECK(next.open(again, "build", true));
        next.refresh();
        CHECK(next.list().size() == 4 && next.list()[0].id == name(4) && next.list()[3].state == Playable::Ready);
        CHECK(std::distance(fs::directory_iterator(root / "legacy"), fs::directory_iterator{}) == 4);
    }
    fs::remove_all(root);
}
void vanilla() {
    Content content;
    auto setup = Host::named();
    setup.profile = Profile::Vanilla;
    Host h(content, setup);
    content.full = true;
    for (int i = 0; i < 3; ++i) CHECK(h.menus.ended(Outcome::PlayerOne, h.held, game(1)) == Go::Stay && h.menus.replays().finished(game(1)) == Kept::Nothing);
    CHECK(h.menus.unsaved_replays() == 0 && preview(h.menus) == Preview{} && content.all_calls() == 0);
}
} // namespace

int main() {
    return run_cases("replay retention", {{"nothing lost in a set", nothing_lost_in_a_set}, {"saved from the list", saved_from_the_list},
        {"some go through", some_go_through}, {"manual retention and limits", manual_and_limits}, {"rotations still wait", rotations_still_wait},
        {"on a real folder", on_a_real_folder}, {"Vanilla", vanilla}});
}
