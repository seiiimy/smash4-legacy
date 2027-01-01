// SPDX-License-Identifier: GPL-3.0-or-later
// A whole session on the example host, from the title to a rematch and back, and again in a second process.
#include "../../game/presentation/host_files.h"
#include "caller.h"
#include "cases.h"
#include <cstdlib>
#include <random>
#ifdef _WIN32
#include <process.h>
#else
#include <cerrno>
// Declared here, because unistd.h has a function named sync and the runtime a namespace. On Linux sys/wait.h brings it too.
extern "C" {
int fork(void);
int execl(const char*, const char*, ...);
int waitpid(int, int*, int);
}
#endif

using namespace caller;
using namespace os;
namespace {
namespace fs = std::filesystem;
fs::path self;                                              // this program, to start it again
using Lines = std::vector<std::string>;

void whole_way() {
    // Player two sets a buffer, both pick, one plays a look of the second stage, and then they play again.
    const auto play = [](int me) {                          // whoever drives the shared screens, it goes the same way
        Content content;
        auto s = Host::named();
        s.friendlies.rotation = Rotation::Same;
        Host h(content, s);
        const auto shared = [&](uint32_t b) { return me ? h.tap(0, b) : h.tap(b, 0); };
        for (uint32_t b : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) shared(b);
        h.tap(0, PAD_R);
        h.tap(0, PAD_DOWN);
        h.tap(0, PAD_RIGHT);
        for (uint32_t b : {PAD_B, PAD_UP, PAD_UP, PAD_A}) shared(b);
        h.tap(PAD_X, PAD_RIGHT);
        h.tap(PAD_A, 0);
        h.tap(0, PAD_A);
        shared(PAD_PLUS);
        shared(PAD_RIGHT);
        shared(PAD_X);
        const StagePick selected{"harbor", "alt1", "harbor-alt1-picture"};
        CHECK(preview(h.menus).stage.pick == selected);
        CHECK(shared(PAD_A) == Go::Game && h.started == 1 && h.ended == 0);
        CHECK(h.match && h.match->stage == selected);
        CHECK(h.menus.game().stage == selected);
        // A catalog refresh must not change the selected stage by slot on rematch.
        std::reverse(content.list.begin(), content.list.end());
        CHECK(h.descriptor.action_buffer[0] == 0 && h.descriptor.action_buffer[1] == 1);
        CHECK(h.finish(Outcome::PlayerTwo) == Go::Moved && shared(PAD_A) == Go::Game && h.started == 2);
        CHECK(h.match && h.match->stage == selected);
        CHECK(h.menus.game().stage == selected);
        CHECK(h.finish(Outcome::PlayerOne) == Go::Moved && h.ended == 2 && content.games.size() == 2);
        for (uint32_t b : {PAD_B, PAD_B, PAD_B, PAD_B}) shared(b);
        return h.renderer.log;
    };
    const Lines expected = {
        "Title",
        "Main versus", "Main practice", "Main options",
        "Options: P1 a 0, P2 a 0", "Options: P1 a 0, P2 manual_landing 0", "Options: P1 a 0, P2 buffer 0", "Options: P1 a 0, P2 buffer 1",
        "Main options", "Main practice", "Main versus",
        "Fighters: P1 AAA alpha/c0, P2 BBB alpha/c1", "Fighters: P1 AAA alpha/c2, P2 BBB beta/c0",
        "Fighters: P1 AAA alpha/c2 ready, P2 BBB beta/c0", "Fighters: P1 AAA alpha/c2 ready, P2 BBB beta/c0 ready",
        "Stages: arena/legal", "Stages: harbor/legal", "Stages: harbor/alt1",
        "Play: P1 AAA alpha/c2 ready, P2 BBB beta/c0 ready on harbor/alt1",
        "Results: P1 AAA alpha/c2 ready, P2 BBB beta/c0 ready on harbor/alt1, 0 to 1",
        "Play: P1 AAA alpha/c2 ready, P2 BBB beta/c0 ready on harbor/alt1",
        "Results: P1 AAA alpha/c2 ready, P2 BBB beta/c0 ready on harbor/alt1, 1 to 1",
        "Fighters: P1 AAA alpha/c2 ready, P2 BBB beta/c0 ready"};
    for (int me : {0, 1}) {
        auto log = play(me);
        CHECK(log.size() > expected.size());
        const bool same = std::equal(expected.begin(), expected.end(), log.begin(), log.begin() + long(std::min(log.size(), expected.size())));
        CHECK(same);
        for (size_t i = 0; !same && i < std::max(log.size(), expected.size()); ++i)
            std::fprintf(stderr, "%s  | %s\n", i < log.size() ? log[i].c_str() : "", i < expected.size() ? expected[i].c_str() : "");
        // The first B takes back that player's pick, the others leave.
        const auto taken = me ? "Fighters: P1 AAA alpha/c2 ready, P2 BBB beta/c0" : "Fighters: P1 AAA alpha/c2, P2 BBB beta/c0 ready";
        CHECK((Lines(log.begin() + long(expected.size()), log.end()) == Lines{taken, "Main versus", "Title"}));
    }
}
void to_stages(Host& h) {
    for (int i = 0; i < 2; ++i) h.tap(PAD_A, 0);
    h.tap(PAD_A, PAD_A);
    h.tap(PAD_PLUS, 0);
    CHECK(h.menus.place() == Place::Stages);
}
void one_step_per_press() {
    // Every button held from the title on: one step, and then nothing until it is let go.
    for (uint32_t b : {PAD_A, PAD_PLUS}) for (int me : {0, 1}) {
        Content content;
        Host h(content);
        h.held.player[me].buttons = b;
        CHECK(h.step() == Go::Moved);
        for (int i = 0; i < 200; ++i) CHECK(h.step() == Go::Stay);
        CHECK(h.menus.place() == Place::Main && h.started == 0);
    }
    // Held through the end of a game too.
    Content content;
    Host h(content);
    to_stages(h);
    h.held.player[0].buttons = PAD_A;
    CHECK(h.step() == Go::Game);
    for (int i = 0; i < 50; ++i) CHECK(h.step() == Go::Stay);
    CHECK(h.started == 1 && h.finish(Outcome::Tie) == Go::Moved);
    for (int i = 0; i < 50; ++i) CHECK(h.step() == Go::Stay);
    CHECK(h.menus.place() == Place::Results && h.started == 1 && content.games.size() == 1);
    CHECK(h.finish(Outcome::PlayerOne) == Go::Stay && content.games.size() == 1 && preview(h.menus).score == Score{{0, 0}, 1});    // a second end counts for nothing
}
void controller_gone_at_confirm() {
    for (int gone : {0, 1}) {
        Content content;
        Host h(content);
        to_stages(h);
        h.held.player[gone].kind = PadKind::None;
        h.held.player[1 - gone].buttons = PAD_A;            // in the very same frame
        CHECK(h.step() == Go::Moved && h.menus.place() == Place::Fighters && h.started == 0 && !h.match);
        CHECK(h.renderer.last->players[gone].state == PlayerPanel::Absent && h.renderer.panels[gone].first.empty());
    }
}
void what_the_game_gets() {
    // The same two people on swapped controllers: tag, outfit, buffer, landing and buttons follow each of them.
    Content content;
    {
        Host h(content);
        for (uint32_t b : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) h.tap(b, 0);
        h.tap(PAD_RIGHT, PAD_R);                            // AAA: A acts as B. BBB: manual landing and a buffer of two
        h.tap(0, PAD_RIGHT);
        h.tap(0, PAD_DOWN);
        h.tap(0, PAD_RIGHT);
        h.tap(0, PAD_RIGHT);
        for (uint32_t b : {PAD_B, PAD_UP, PAD_UP, PAD_A}) h.tap(b, 0);
        h.tap(PAD_X, PAD_RIGHT);
        h.tap(PAD_A, PAD_X);
        h.tap(0, PAD_A);
        CHECK(content.fighters.tags.size() == 2);
    }
    for (bool swapped : {false, true}) {
        auto s = Host::named();
        if (swapped) std::swap(s.names[0], s.names[1]);
        Host h(content, s);
        const int a = swapped, b = !swapped;
        h.tap(PAD_A, 0);
        h.tap(PAD_A, 0);
        if (b) h.tap(0, PAD_RIGHT); else h.tap(PAD_RIGHT, 0);
        h.tap(PAD_A, PAD_A);
        h.tap(PAD_PLUS, 0);
        CHECK(h.tap(PAD_A, 0) == Go::Game && h.match);
        if (!h.match) return;
        const auto& p = h.match->players;
        CHECK(p[a].tag == "AAA" && p[a].fighter == "alpha" && p[a].outfit.id == "c2" && p[b].tag == "BBB" && p[b].fighter == "beta" && p[b].outfit.id == "c1");
        CHECK(h.descriptor.action_buffer[a] == 0 && h.descriptor.action_buffer[b] == 2 && h.descriptor.manual_l_cancel == 1 << b);
        CHECK(h.game_pad(a, {PadKind::Pro, PAD_A}).buttons == PAD_B && h.game_pad(b, {PadKind::Pro, PAD_A}).buttons == PAD_A);
    }
}
void what_cannot_be_used() {
    // Wrong settings open nothing, and the session that was there goes on.
    Content content;
    Host h(content);
    to_stages(h);
    auto s = Host::named();
    s.friendlies.rotation = Rotation(4);
    const auto before = preview(h.menus);
    CHECK(!h.menus.open(content.sources(), s) && preview(h.menus) == before);
    // A look whose collision differs is not on the screen and cannot be reached.
    Content other;
    other.list[0].alternates[0].geometry.collision[0].bits ^= 1;
    Host picky(other);
    to_stages(picky);
    picky.tap(PAD_X, 0);
    CHECK(preview(picky.menus).stage.pick == (StagePick{"arena", "legal", "arena-picture"}) && picky.menus.stage_screen().refused().size() == 1);
    // A competitive session has no practice, and its games do not follow each other by themselves.
    s = Host::named();
    s.competitive = true;
    s.friendlies = {Rotation::Same, true};
    Host set(content, s);
    set.tap(PAD_A, 0);
    for (int i = 0; i < 8; ++i) {
        set.tap(PAD_DOWN, 0);
        CHECK(preview(set.menus).entry != MainEntry::Practice);
    }
    while (preview(set.menus).entry != MainEntry::Versus) set.tap(PAD_DOWN, 0);
    set.tap(PAD_B, 0);
    to_stages(set);
    CHECK(set.tap(PAD_A, 0) == Go::Game && set.finish(Outcome::Tie) == Go::Moved && set.menus.place() == Place::Results);
    set.tap(PAD_A, 0);
    CHECK(set.menus.place() == Place::Fighters && set.started == 1);
}
void full_disk() {
    Content content;
    content.full = true;
    Host h(content);
    for (uint32_t b : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A, PAD_R, PAD_RIGHT, PAD_B, PAD_UP, PAD_UP, PAD_B}) h.tap(b, 0);
    CHECK(content.settings.empty());
    to_stages(h);
    CHECK(h.tap(PAD_A, 0) == Go::Game && h.descriptor.manual_l_cancel == 1);     // it applies anyway
    CHECK(h.finish(Outcome::Tie) == Go::Moved && content.games.empty() && h.menus.place() == Place::Results);
    content.full = false;
    CHECK(h.menus.options().save() && content.settings.size() == 1);
    CHECK(h.menus.replays().save_previous() == Kept::Saved && content.games.size() == 1);
}
void vanilla() {
    Content content;
    auto s = Host::named();
    s.profile = Profile::Vanilla;
    Host h(content, s);
    mu_net::SessionDescriptor d;
    d.profile = Profile::Vanilla;
    d.action_buffer[0] = 3;
    d.manual_l_cancel = 2;
    d.cancel_switches = 9;
    CHECK(h.opened && !h.menus.options().apply(d));
    CHECK(d.action_buffer[0] == 3 && d.action_buffer[1] == 0 && d.manual_l_cancel == 2 && d.cancel_switches == 9);
    const Pad pad{PadKind::GameCube, PAD_A | PAD_L, .3f, -.2f, .1f, 0, .5f, .7f};
    for (int port : {0, 1}) {
        const auto out = h.game_pad(port, pad);
        CHECK(out.buttons == pad.buttons && out.left_x == pad.left_x && out.left_trigger == pad.left_trigger && out.right_trigger == pad.right_trigger);
        for (uint32_t b = 1; b <= PAD_STICK_R; b <<= 1) CHECK((port ? h.tap(0, b) : h.tap(b, 0)) == Go::Stay);
    }
    CHECK(h.started == 0 && h.finish(Outcome::PlayerOne) == Go::Stay && content.all_calls() == 0 && h.renderer.log == Lines{"Closed"});
}

// The same profile folder in one process after the other. The second one is told what to expect.
struct Files final {
    Content content;                                        // stages and replays, which are not in the folder
    FileOptions options;
    FileCatalog fighters;
    Menus menus;
    driver::Pads held{{{PadKind::GameCube}, {PadKind::Pro}}};
    bool opened;
    Files(const fs::path& folder, std::array<std::string, PORTS> names) : options(folder / "legacy"), fighters(folder / "outfits.txt", folder / "legacy") {
        auto s = Host::named();
        s.names = std::move(names);
        opened = menus.open({fighters, content, options, content}, s);
        menus.frame(held);
    }
    void tap(uint32_t one, uint32_t two) {
        for (uint32_t on : {1u, 0u}) {
            held.player[0].buttons = one * on; held.player[1].buttons = two * on;
            menus.frame(held);
        }
    }
};
const std::string odd = "\xC3\xB1/..\\con:";                // a tag that is no file name anywhere
int second_process(const fs::path& folder) {
    Files again(folder, {"BBB", odd});                      // on the other ports, too
    const auto p = preview(again.menus);
    const auto value = [&](int port, const char* id) { return *again.menus.options().value(port, id); };
    if (!again.opened || value(1, "manual_landing") != 1 || value(0, "manual_landing") != 0 ||
        value(0, "buffer") != 1 || value(1, "buffer") != 0 || p.players[1].tag != odd) return 1;
    return again.menus.fighters().view(1).preview.id == "c02" ? 0 : 42;
}
// Do not interpret temporary directory names as shell commands. A launch error
// or crash must never count as detecting the missing outfit preference.
int restart(const fs::path& folder) {
#ifdef _WIN32
    const auto exe = L"\"" + self.wstring() + L"\"";
    const auto arg = L"\"" + folder.wstring() + L"\"";
    return int(_wspawnl(_P_WAIT, self.c_str(), exe.c_str(), L"again", arg.c_str(), static_cast<const wchar_t*>(nullptr)));
#else
    const auto pid = fork();
    if (pid < 0) return -1;
    if (!pid) {
        execl(self.c_str(), self.c_str(), "again", folder.c_str(), static_cast<char*>(nullptr));
        std::_Exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) if (errno != EINTR) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}
void second_start() {
    const auto folder = fs::temp_directory_path() / ("s4-session-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(folder)) { CHECK(false); return; }
    std::string list = "s4-outfits-1\n";
    for (int i = 0; i < 4; ++i) {
        const auto slot = "c0" + std::to_string(i);
        list += "Fx\tFox\t" + slot + "\n";
        for (const char* name : {"costume.zip", "portrait.zip", "stock.nut"}) CHECK(files::write(folder / "review/fighters/Fx" / slot / name, "made up"));
    }
    CHECK(files::write(folder / "outfits.txt", list));
    {
        Files f(folder, {odd, "BBB"});
        CHECK(f.opened);
        for (uint32_t b : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) f.tap(b, 0);
        f.tap(PAD_R, PAD_R);
        f.tap(PAD_RIGHT, PAD_DOWN);
        f.tap(0, PAD_RIGHT);
        for (uint32_t b : {PAD_B, PAD_UP, PAD_UP, PAD_A}) f.tap(b, 0);
        f.tap(PAD_X, 0);                                    // c01 is on player two
        f.tap(PAD_A, 0);
        CHECK(f.menus.fighters().view(0).preview.id == "c02" && !f.fighters.failed);
    }
    CHECK(restart(folder) == 0);
    CHECK(fs::remove(folder / "legacy" / "tags" / files::safe(odd)));
    CHECK(restart(folder) == 42);                           // missing outfit only
    fs::remove_all(folder);
}
} // namespace

int main(int count, char** words) {
    if (count == 3 && std::string(words[1]) == "again") return second_process(words[2]);
    self = fs::absolute(words[0]);
    return run_cases("session", {{"the whole way, as drawn", whole_way}, {"one step per press", one_step_per_press},
        {"controller gone at confirm", controller_gone_at_confirm}, {"what the game gets", what_the_game_gets},
        {"what cannot be used", what_cannot_be_used}, {"full disk", full_disk}, {"Vanilla", vanilla}, {"second start", second_start}});
}
