// SPDX-License-Identifier: GPL-3.0-or-later
// FileCatalog -> OutfitSelect -> two committed pads -> fresh catalog, opposite ports.
// Argument is a fresh private output folder created by mii_kits.py.
#include "../../game/presentation/host_files.h"
#include <iostream>
#include <source_location>
#include <stdexcept>

using namespace presentation;
namespace fs = std::filesystem;

static void require(bool ok, std::source_location loc = std::source_location::current()) {
    if (!ok) throw std::runtime_error("Mii catalog or selection mismatch at " + std::to_string(loc.line()));
}

static void check(const FileCatalog& catalog, const fs::path& dir, const std::string& fighter, const Outfit& kit) {
    const auto base = dir / "review" / "fighters" / fighter / kit.id;
    require(kit.complete() && catalog.resolve(kit.costume) == base / "costume.zip" &&
            catalog.resolve(kit.portrait) == base / "portrait.zip" &&
            catalog.resolve(kit.stock) == base / "stock.nut");
}

static void exercise(const fs::path& dir) {
    const auto list = dir / "outfits.txt", profile = dir / "profile";
    require(fs::create_directory(profile));
    FileCatalog initial(list, profile);
    const auto fighters = initial.fighters();
    require(fighters.size() == 3);
    for (const auto& f : fighters) {
        require(f.outfits.size() == 13);
        for (int s = 0; s < 10; ++s) {
            require(f.outfits[s].id == "c0" + std::to_string(s));
            check(initial, dir, f.id, f.outfits[s]);
        }
        for (int s = 10; s < 13; ++s) {
            const auto& o = f.outfits[s];
            require(o.id == "c" + std::to_string(s) && !o.complete());
            require(o.costume.empty() == (s == 10) && o.portrait.empty() == (s == 11) &&
                    o.stock.empty() == (s == 12));
        }
    }
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 10; ++j) {
        const std::string suffix = std::to_string(i * 10 + j);
        for (int reload : {0, 1}) {
            FileCatalog catalog(list, profile);
            OutfitSelect picks;
            MenuPads pads;
            driver::Pads input{{{os::PadKind::GameCube}, {os::PadKind::Pro}}};
            require(picks.open(catalog));
            picks.tick(pads.read(input));
            require(picks.choose(1, fighters[(i+2)%3].id));
            for (int port : {0, 1}) {
                int side = port ^ reload;
                const auto& f = fighters[(i+side)%3];
                const auto& o = f.outfits[(j+side)%10];
                require(picks.set_tag(port, (side ? "B" : "A") + suffix));
                require(picks.choose(port, f.id, reload ? "" : o.id));
                const auto v = picks.view(port);
                require(v.focus == f.id && v.preview == o && !v.confirmed);
                for (const char* bad : {"c99", "c10", "c11", "c12"})
                    require(!picks.choose(port, f.id, bad) && picks.view(port) == v);
                input.player[port].buttons = os::PAD_A;
            }
            picks.tick(pads.read(input));
            for (int port : {0, 1}) {
                const auto v = picks.view(port);
                require(v.confirmed && !catalog.failed && catalog.saved(v.tag, v.focus) == v.preview.id);
            }
        }
    }
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        exercise(fs::canonical(argv[1]));
        std::cout << "kits=30 confirmed=60 reversed_reloads=60 rejected=120 incomplete_rejected=360 gameplay_accepted=0\n";
        return 0;
    } catch (const std::runtime_error& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
