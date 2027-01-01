// SPDX-License-Identifier: GPL-3.0-or-later
// Plays a script of presses on the real menus and prints what the last screen shows. Built and drawn by screen.py.
#include "../../game/presentation/host_files.h"
#include "../../game/presentation/screens.h"
#include "../../game/presentation/stage_files.h"
#include "../../game/presentation/practice_screen.h"
#include <cstdio>
#include <cstring>
#include <string_view>

using namespace presentation;
namespace {
// The stages screen.py put in a folder: <stage>/picture.nut and <stage>/legal/, and stages.txt with the
// names. Replays are kept in memory.
struct Content final : StageCatalog, ReplayStore {
    files::fs::path folder;
    std::map<std::string, std::string> games;
    std::vector<Stage> stages() override {
        std::vector<Stage> all;
        std::error_code error;
        for (const auto& entry : files::fs::directory_iterator(folder, error))
            if (auto geometry = read_geometry(entry.path() / "legal"))
                all.push_back({entry.path().filename().string(), (entry.path() / "picture.nut").generic_string(), std::move(*geometry), {}});
        std::sort(all.begin(), all.end(), [](const Stage& a, const Stage& b) { return a.id < b.id; });
        return all;
    }
    std::vector<std::string> names() override { std::vector<std::string> n; for (const auto& g : games) n.push_back(g.first); return n; }
    std::optional<std::string> read(const std::string& name) override { if (!games.contains(name)) return {}; return games[name]; }
    bool write(const std::string& name, const std::string& data) override { return games.emplace(name, data).second; }
};
} // namespace

// outfits.txt, the profile folder, the stage folder or "", the two tags, and then one word for each frame: "right,x" is
// player one's right and player two's X in the same frame, and "." is no press. "win1", "win2" and "tie" end a game.
int main(int count, char** words) {
    if (count < 6) return 2;
    FileCatalog fighters(words[1], words[2]);
    FileOptions options(words[2]);
    Content content;
    content.folder = words[3];
    Menus menus;
    SessionSetup setup;
    setup.build = "preview";
    setup.names = {words[4], words[5]};
    int first = 6;
    if (first < count && std::string_view(words[first]) == "--rotation") {
        if (++first == count) return std::fputs("Missing rotation.\n", stderr), 2;
        const std::string_view mode = words[first++];
        if (mode == "same") setup.friendlies.rotation = Rotation::Same;
        else if (mode == "random") setup.friendlies.rotation = Rotation::Random;
        else if (mode == "round-robin") setup.friendlies.rotation = Rotation::RoundRobin;
        else if (mode != "off") return std::fputs("Unknown rotation.\n", stderr), 2;
    }
    if (!menus.open({fighters, content, options, content}, setup)) return std::fputs("The outfit list cannot be used.\n", stderr), 1;
    const std::pair<const char*, uint32_t> buttons[] = {{".", 0}, {"a", os::PAD_A}, {"b", os::PAD_B}, {"x", os::PAD_X}, {"y", os::PAD_Y},
        {"zr+a", os::PAD_ZR | os::PAD_A},  // GameCube Z and Pro ZR share one raw bit
        {"l", os::PAD_L}, {"r", os::PAD_R}, {"left", os::PAD_LEFT}, {"right", os::PAD_RIGHT}, {"up", os::PAD_UP}, {"down", os::PAD_DOWN}, {"plus", os::PAD_PLUS}};
    Practice practice;
    MenuPads controls;
    const auto begin_practice = [&](const driver::Pads& pads) {
        controls = {};
        controls.read(pads);
        practice.open_preview(setup.competitive, setup.profile);
    };
    const auto frame = [&](const driver::Pads& pads) {
        if (practice.opened()) {
            if (practice.tick(controls.read(pads)) == Event::Back) {
                practice.close();
                if (menus.place() == Place::Play) menus.ended(Outcome::NoContest, pads);
            }
        } else if (menus.frame(pads) == Go::Practice) {
            begin_practice(pads);
        }
    };
    const auto tap = [&](uint32_t one, uint32_t two) {
        driver::Pads pads{{{os::PadKind::GameCube, one}, {os::PadKind::Pro, two}}};
        frame(pads);
        pads.player[0].buttons = pads.player[1].buttons = 0;
        frame(pads);
    };
    tap(0, 0);
    for (int i = first; i < count; ++i) {
        const std::string word = words[i];
        if (i == first && word == "practice") {
            tap(os::PAD_A, 0);
            tap(os::PAD_DOWN, 0);
            begin_practice(driver::Pads{{{os::PadKind::GameCube}, {os::PadKind::Pro}}});
            continue;
        }
        if (word == "win1" || word == "win2" || word == "tie") {
            const driver::Pads pads{{{os::PadKind::GameCube}, {os::PadKind::Pro}}};
            if (practice.opened() || menus.place() != Place::Play) return std::fputs("No game runs that could end.\n", stderr), 2;
            menus.ended(word == "win1" ? Outcome::PlayerOne : word == "win2" ? Outcome::PlayerTwo : Outcome::Tie, pads,
                        {"", "settings", std::vector<driver::Pads>(9000, pads), 1});
            continue;
        }
        const auto parts = files::split(words[i], ',');
        uint32_t held[2] = {};
        for (size_t p = 0; p < 2 && p < parts.size(); ++p) {
            const auto at = std::find_if(std::begin(buttons), std::end(buttons), [&](const auto& b) { return parts[p] == b.first; });
            if (at == std::end(buttons)) return std::fprintf(stderr, "Unknown button %s\n", parts[p].c_str()), 2;
            held[p] = at->second;
        }
        tap(held[0], held[1]);
    }
    const auto name = [&](const std::string& id) { return fighters.name(id); };
    const auto list = fighters.fighters();
    ScreenInfo info;
    info.stages = menus.stage_screen().offered();
    info.fighter = name;
    const auto stage_names = read_names(content.folder / "stages.txt");
    info.stage = [&](const std::string& id) { return stage_names.contains(id) ? stage_names.at(id) : id; };
    auto screen = practice.opened() ? practice_screen(practice) :
                  menus.place() == Place::Fighters ? fighter_screen(menus.fighters(), list, name) : other_screen(preview(menus), info);
    if (menus.place() == Place::Fighters && !screen.empty()) screen.push_back(fighter_status(preview(menus)));
    if (screen.empty()) return std::fputs("Nothing to draw. A game runs, or the outfit list changed.\n", stderr), 1;
    for (auto& s : screen) {
        if (s.kind == Sprite::Portrait || s.kind == Sprite::Stock) {        // screen.py draws from the file itself
            const auto file = fighters.resolve(s.id);
            if (!file) return std::fputs("Nothing to draw. An outfit's file is gone.\n", stderr), 1;
            s.id = file->generic_string();
        }
        std::printf("%d\t%d\t%g\t%g\t%g\t%g\t%s\n", s.kind, s.port, s.x, s.y, s.w, s.h, s.id.c_str());
    }
}
