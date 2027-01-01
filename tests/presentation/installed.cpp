// SPDX-License-Identifier: GPL-3.0-or-later
// The real menus on an installed folder, one command per line, for test_installed.py to change the folder in between.
// Without arguments there is nothing to do, so run.py only compiles it.
#include "../../game/presentation/host_files.h"
#include "caller.h"
#include <iostream>

using namespace caller;
using namespace os;
namespace {
const char* const errors[] = {"none", "no match", "not locked", "tags", "unknown", "missing", "mixed", "team"};
struct Run {
    Content other;
    FileCatalog catalog;
    FileOptions options;
    Menus menus;
    std::optional<OutfitBinding> binding;
    std::optional<OutfitPair> pair;
    driver::Pads held{{{PadKind::GameCube}, {PadKind::Pro}}};

    Run(const files::fs::path& root, const files::fs::path& profile) : catalog(root / "outfits.txt", profile), options(profile) {}
    void tap(uint32_t one, uint32_t two) {
        for (bool down : {true, false}) {
            held.player[0].buttons = down ? one : 0;
            held.player[1].buttons = down ? two : 0;
            menus.frame(held);
        }
    }
    std::string told(const OutfitBinding::Result& r) {
        pair = r.pair;
        return r.pair ? "pair " + r.pair->seat(0).outfit + " " + r.pair->seat(1).outfit : std::string(errors[int(r.error)]) + " " + std::to_string(r.port + 1);
    }
    std::string command(const std::vector<std::string>& w) {
        auto& select = menus.fighters();
        if (w[0] == "open") {                               // two tags
            auto setup = Host::named();
            setup.names = {w.at(1), w.at(2)};
            if (!menus.open({catalog, other, options, other}, setup)) return "closed";
            binding.emplace(catalog.installed());
            tap(0, 0); tap(PAD_A, 0); tap(PAD_A, 0);
            return "open " + select.view(0).preview.id + " " + select.view(1).preview.id;
        }
        if (w[0] == "read") {                               // the lists again, with the menus as they are
            catalog.fighters();
            binding.emplace(catalog.installed());
            std::string out = "found";
            for (const auto& f : catalog.findings()) out += " [" + f + "]";
            return out;
        }
        const int port = w.size() > 1 && w[1] == "2";
        if (w[0] == "pick") return select.choose(port, "Fx", w.at(2)) ? "yes" : "no";
        if (w[0] == "team") return select.set_team(port, w.at(2) == "red" ? Team::Red : w[2] == "blue" ? Team::Blue : Team::None) ? "yes" : "no";
        if (w[0] == "start") {                              // both lock, and the match begins
            for (int i : {0, 1}) if (!select.view(i).confirmed) tap(i ? 0u : uint32_t(PAD_A), i ? uint32_t(PAD_A) : 0u);
            tap(PAD_PLUS, 0);
            tap(PAD_A, 0);
            return menus.playing() == Go::Game ? told(binding->bind(menus)) : "no game";
        }
        if (w[0] == "bind") return told(binding->bind(menus));
        if (w[0] == "swapped") {                            // the picks with what belongs to the other seat
            auto game = menus.game();
            auto settings = menus.match_settings().value_or(MatchSettings{});
            if (w.at(1) == "tags") std::swap(settings.players[0].tag, settings.players[1].tag);
            if (w[1] == "teams") std::swap(game.players[0].team, game.players[1].team);
            if (w[1] == "stocks") std::swap(game.players[0].preview.stock, game.players[1].preview.stock);
            return told(binding->bind(game, settings));
        }
        if (w[0] == "load") {
            if (!pair) return "no pair";
            const auto got = catalog.load(*pair);
            if (got.port >= 0) return got.files.empty() ? "stop " + std::to_string(got.port + 1) : "files of a stopped match";
            std::string out = "files";
            for (const auto& [id, data] : got.files) out += " " + id + "=" + files::sha256(data);
            return out;
        }
        if (w[0] == "off") {                                // the match does not begin. Both picks stay
            menus.ended(Outcome::NoContest, held);
            for (int i = 0; i < 4 && menus.place() != Place::Fighters; ++i) tap(PAD_B, 0);
            pair.reset();
            return std::string("locked ") + (select.view(0).confirmed ? "1" : "") + (select.view(1).confirmed ? "2" : "");
        }
        if (w[0] == "free") {
            tap(port ? 0u : uint32_t(PAD_B), port ? uint32_t(PAD_B) : 0u);
            return select.view(port).confirmed ? "no" : "yes";
        }
        return "unknown command";
    }
};
} // namespace

int main(int count, char** words) {
    if (count != 3) return 0;
    Run run(words[1], words[2]);
    for (std::string line; std::getline(std::cin, line);) std::cout << run.command(files::split(line, ' ')) << std::endl;
}
