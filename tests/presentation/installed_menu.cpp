// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic catalogs and independent availability. Never accesses a device.
#include "../../host/installed_menu.h"
#include "caller.h"
#include "cases.h"

namespace {
using namespace caller;
using namespace os;
using host::menu::Dependencies;
using host::menu::InstalledMenu;

Dependencies catalog(uint16_t stage) {
    return {{{"alpha", std::nullopt}, {"beta", 18}}, {{"arena", std::nullopt}, {"harbor", stage}}};
}

void play() {
    for (bool valid : {false, true}) for (bool shared : {false, true})
    for (unsigned files = 0; files < 4; ++files) for (unsigned rights = 0; rights < 4; ++rights) {
        Content data;
        content::AddonIndex index{};
        index.valid = valid;
        std::set<uint16_t> authorized;
        for (int i = 0; i < 2; ++i) {
            if (files & (1u << i)) index.markers.insert(uint16_t(18 + i));
            if (rights & (1u << i)) authorized.insert(uint16_t(18 + i));
        }
        InstalledMenu installed(data.sources(), catalog(shared ? 18 : 19), index, authorized);
        index.markers.clear();
        authorized.clear();
        const bool beta = valid && (files & rights & 1);
        const bool harbor = valid && (files & rights & (shared ? 1 : 2));
        CHECK(installed.fighters().size() == 1u + beta);
        CHECK(installed.stages().size() == 1u + harbor);
        auto setup = Host::named();
        setup.autosave = false;
        setup.friendlies = {Rotation::RoundRobin, true};
        Menus m;
        CHECK(m.open(installed.sources(), setup));
        driver::Pads pads{{{PadKind::GameCube}, {PadKind::Pro}}};
        m.frame(pads);
        auto tap = [&](uint32_t key) {
            pads.player[0].buttons = key;
            const auto go = m.frame(pads);
            pads.player[0].buttons = 0;
            m.frame(pads);
            return go;
        };
        tap(PAD_A);
        tap(PAD_A);
        CHECK(m.place() == Place::Fighters);
        CHECK(m.fighters().choose(0, "alpha", "c0"));
        CHECK(m.fighters().choose(1, "beta", "c1") == beta);
        if (!beta) CHECK(m.fighters().choose(1, "alpha", "c1"));
        pads.player[0].buttons = pads.player[1].buttons = PAD_A;
        m.frame(pads);
        pads.player[0].buttons = pads.player[1].buttons = 0;
        m.frame(pads);
        CHECK(m.fighters().view(0).confirmed && m.fighters().view(1).confirmed);
        tap(PAD_PLUS);
        CHECK(m.place() == Place::Stages);
        CHECK(m.stage_screen().choose("harbor", "legal") == harbor);
        if (!harbor) CHECK(m.stage_screen().choose("arena", "legal"));
        CHECK(tap(PAD_A) == Go::Game);
        for (int round = 0; round < 3; ++round) {
            CHECK(m.game().players[1].focus == (beta ? "beta" : "alpha"));
            CHECK(m.game().stage.stage == ((harbor && round % 2 == 0) ? "harbor" : "arena"));
            CHECK(m.ended(Outcome::PlayerOne, pads) == Go::Game);
        }
    }
}

void isolation() {
    Content data;
    InstalledMenu installed(data.sources(), catalog(18), {}, {18});
    SessionSetup s = Host::named();
    s.profile = Profile::Vanilla;
    Menus stock;
    CHECK(stock.open(installed.sources(), s));
    CHECK(data.all_calls() == 0);
    installed.save("AAA", "beta", "c1");
    CHECK(installed.saved("AAA", "beta").empty() && data.all_calls() == 0);
    installed.save("AAA", "alpha", "c1");
    CHECK(installed.saved("AAA", "alpha") == "c1");
    auto unknown = data.fighters.list[0];
    unknown.id = "unexpected";
    data.fighters.list.push_back(unknown);
    CHECK(installed.fighters().size() == 1);
    auto duplicate = data.list[0];
    data.list.push_back(duplicate);
    CHECK(installed.stages().empty());
}
} // namespace

int main() {
    return run_cases("installed content", {{"base and shared packs over rematches", play},
                                           {"unknown IDs, duplicate keys and Vanilla", isolation}});
}
