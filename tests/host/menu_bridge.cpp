// SPDX-License-Identifier: GPL-3.0-or-later
// The actual host port allocator, menus, option mapper and wire serializer.
// Only device reports, content IDs and storage are synthetic.
#include "../../host/menu_load.h"
#include <filesystem>
#include <random>
#include <stdexcept>
#include "../../game/presentation/screens.h"
#include <cmath>
#include "../../host/controller_input.h"
#include "../../host/driver_pad.h"
#include "../../runtime/driver/play_pads.h"
#include "../presentation/caller.h"
#include "../presentation/cases.h"

namespace {
using namespace os;
using namespace presentation;
using namespace std::chrono_literals;
using mu_net::SessionDescriptor;
using host::menu::versus;

std::vector<InstalledOutfit> installed(const caller::Content& data) {
    std::vector<InstalledOutfit> all;
    for (const auto& f : data.fighters.list) for (const auto& o : f.outfits) {
        InstalledOutfit slot{f.id, o, {}};
        const std::string files[] = {o.costume, o.portrait, o.stock, f.id + "-" + o.id + "-results"};
        for (int k = 0; k < PARTS; ++k)
            slot.parts[k] = {f.id, o.id, PartKind(k), files[k]};
        all.push_back(slot);
    }
    return all;
}

host::menu::Bindings bindings(const caller::Content& data) {
    host::menu::Bindings ids;
    ids.outfits = OutfitBinding(installed(data));
    for (const auto& s : data.list) {
        const uint16_t stage = s.id == "arena" ? 511 : 301;
        ids.stages[{s.id, "legal"}] = {stage, 0};
        ids.stages[{s.id, "alt1"}] = {stage, 7};
    }
    for (const auto& f : data.fighters.list) {
        const uint8_t character = f.id == "alpha" ? 71 : 13;
        uint8_t color = 40;
        for (const auto& o : f.outfits) ids.fighters[{f.id, o.id}] = {character, color++};
    }
    return ids;
}

std::vector<uint8_t> bytes(const SessionDescriptor& d) {
    std::vector<uint8_t> out;
    mu_net::serialize(d, out);
    return out;
}

struct Host {
    caller::Content data;
    host::menu::Bindings ids = bindings(data);
    caller::Renderer renderer;
    Menus menus;
    SessionDescriptor base;
    SessionSetup setup;
    play::PadSlots<4> ports;
    std::chrono::steady_clock::time_point now{};
    driver::Pads raw{};
    Go event = Go::Stay;
    bool connected[2] = {true, true};
    Host() {
        setup.build = base.build_id = std::string(mu_net::kPadSchema) + "host-fixture";
        setup.names = {"private A", "private B"};
        setup.seed = base.rng_seed = 27;
        base.players[0].present = base.players[1].present = true;
        base.players[0].name = "One";
        base.players[1].name = "Two";
    }
    void open() {
        CHECK(menus.open(data.sources(), setup));
        CHECK(frame() == Go::Stay);
    }
    Go frame(uint32_t one = 0, uint32_t two = 0, bool focused = true) {
        now += 16ms;
        raw = ports.poll(focused, now, [&](unsigned index, Pad& p) {
            if (index != 1 && index != 3) return false;
            const int i = index == 1 ? 0 : 1;
            if (!connected[i]) return false;
            p = {i ? PadKind::Pro : PadKind::GameCube, i ? two : one};
            return true;
        }, [] { return Pad{PadKind::Pro}; });
        event = menus.frame(raw);
        renderer.draw(preview(menus));
        return event;
    }
    void tap(uint32_t one, uint32_t two = 0) { frame(one, two); frame(); }
    void select(bool reversed = false) {
        // The fixture's button arguments address physical devices.
        auto tap = [&](uint32_t a, uint32_t b = 0) { this->tap(reversed ? b : a, reversed ? a : b); };
        tap(0, PAD_A);
        tap(PAD_A);
        CHECK(menus.place() == Place::Fighters);
        tap(0, PAD_RIGHT);
        tap(PAD_X);
        tap(PAD_A);
        tap(0, PAD_PLUS);
        CHECK(menus.place() == Place::Fighters && !launch());
        tap(0, PAD_A);
        tap(PAD_PLUS);
        CHECK(menus.place() == Place::Stages && !launch());
    }
    std::optional<SessionDescriptor> launch() { return versus(menus, event, raw, ids, base); }
};

// Drive the shared screen from the physical slot allocator, through the host
// preview, and into the presentation draw list. No title artwork is needed.
void main_screen() {
    struct Mode { MainEntry entry; const char* layer; const char* hint; };
    constexpr Mode modes[] = {
        {MainEntry::Versus, "main-menu/smash-button-plain", "Smash: "},
        {MainEntry::Practice, "main-menu/practice-button", "Practice: "},
        {MainEntry::Options, "main-menu/options-button", "Options: "},
        {MainEntry::Replays, "main-menu/replays-button", "Replays: "},
    };
    for (bool tournament : {false, true}) for (int device : {0, 1}) {
        Host h;
        h.setup.competitive = tournament;
        h.open();
        auto press = [&](uint32_t key) { h.tap(device ? 0 : key, device ? key : 0); };
        auto verify_screen = [&](int selected) {
            CHECK(h.renderer.last && h.renderer.last->place == Place::Main);
            CHECK(h.renderer.last->entry == modes[selected].entry);
            CHECK(!h.launch());
            const auto sprites = other_screen(*h.renderer.last, {});
            const Sprite *cursor = nullptr, *button = nullptr;
            int seen[4]{}, hints = 0;
            for (const auto& s : sprites) {
                CHECK(s.x >= 0 && s.y >= 0 && s.w > 0 && s.h > 0);
                CHECK(s.x+s.w <= 1456.5f && s.y+s.h <= 819.5f);
                if (s.kind == Sprite::Text) {
                    for (int i=0; i<4; ++i) if (s.id.starts_with(modes[i].hint)) {
                        CHECK(i == selected);
                        ++hints;
                    }
                }
                if (s.kind != Sprite::Layer) continue;
                if (s.id == "main-menu/cursor") {
                    CHECK(!cursor);
                    cursor = &s;
                }
                for (int i=0; i<4; ++i) if (s.id == modes[i].layer) {
                    ++seen[i];
                    if (i == selected) button = &s;
                }
            }
            for (int i=0; i<4; ++i) CHECK(seen[i] == (tournament && i == 1 ? 0 : 1));
            CHECK(hints == 1 && cursor && button);
            CHECK(cursor->x < button->x && cursor->x+cursor->w >= button->x);
            CHECK(std::abs((cursor->y+cursor->h/2)-(button->y+button->h/2)) < .01f);
        };
        press(PAD_A);
        verify_screen(0);
        // Opposite edges on two devices must not publish a phantom selection.
        h.tap(PAD_DOWN, PAD_UP);
        verify_screen(0);
        for (int i : {1, 2, 3, 0}) {
            if (i == 1 && tournament) continue;
            press(PAD_DOWN);
            verify_screen(i);
        }
        for (int i : {3, 2, 1, 0}) {
            if (i == 1 && tournament) continue;
            press(PAD_UP);
            verify_screen(i);
        }
        press(PAD_B);
        CHECK(h.menus.place() == Place::Title);
        press(PAD_PLUS);
        verify_screen(0);
    }
}

void players() {
    Host h;
    h.open();
    h.select();
    h.connected[0] = false;
    h.frame(0, PAD_A);
    CHECK(h.raw.player[0].kind == PadKind::None && h.raw.player[1].kind == PadKind::Pro);
    CHECK(h.menus.place() == Place::Fighters && !h.launch());
    CHECK(h.renderer.last->players[0].state == PlayerPanel::Absent);
    CHECK(h.renderer.panels[0].first.empty() && h.renderer.panels[0].second.empty());
    CHECK(h.renderer.last->players[1].state == PlayerPanel::Ready);
    h.frame();
    h.connected[0] = true;
    h.now += 2s;
    h.frame(PAD_PLUS);
    CHECK(h.menus.place() == Place::Fighters); // held on rejoin is not a press
    h.frame();
    h.tap(0, PAD_PLUS);
    CHECK(h.menus.place() == Place::Stages);
    h.tap(0, PAD_RIGHT);
    h.tap(PAD_X);
    CHECK(h.renderer.last->stage.pick == StagePick{"harbor", "alt1", "harbor-alt1-picture"});
    h.frame(PAD_A, PAD_A, false);
    CHECK(!h.launch() && h.menus.place() == Place::Stages);
    CHECK(h.frame(0, PAD_A) == Go::Game);
    const auto original = bytes(h.base);
    const auto match = h.launch();
    CHECK(match.has_value());
    if (!match) return;
    const modes::SinglesStage allowed[] = {{match->stage,match->alt_stage}};
    auto preset = host::menu::singles(h.menus,h.event,h.raw,h.ids,h.base,allowed);
    CHECK(preset.has_value());
    if (!preset) return;
    CHECK(!host::menu::singles(h.menus,h.event,h.raw,h.ids,h.base,{}));
    const auto& d=preset->descriptor;
    CHECK(d.stocks==2 && d.timer_seconds==300 && !preset->items && !preset->custom_moves);
    const auto packet=bytes(d);
    SessionDescriptor other;
    CHECK(mu_net::parse(packet.data(),packet.size(),other) && preset->accepts(other));
    other.stocks=3;
    CHECK(!preset->accepts(other));
    other=d; other.timer_seconds++;
    CHECK(!preset->accepts(other));
    other=d; other.alt_stage++;
    CHECK(!preset->accepts(other) && !modes::Singles::resolve(other,allowed));
    other=d; other.rules_profile++;
    CHECK(!preset->accepts(other) && !modes::Singles::resolve(other,allowed));
    other=d; other.content_hash[0]^=1;
    CHECK(!preset->accepts(other));
    other=d;
    other.profile=Profile::Vanilla;
    other.manual_l_cancel=other.cancel_switches=other.action_buffer[0]=other.action_buffer[1]=0;
    const auto stock=modes::Singles::resolve(other,allowed);
    CHECK(stock && stock->accepts(other) && !preset->accepts(other) && !stock->accepts(d));
    CHECK(h.renderer.last->playing == Go::Game && h.renderer.last->match.has_value());
    CHECK(h.renderer.last->match && h.renderer.last->match->stage.stage == "harbor" &&
          h.renderer.last->match->stage.variant == "alt1");
    CHECK(h.renderer.panels[0] == std::pair<std::string, std::string>{"alpha-c1-portrait", "alpha-c1-stock"});
    CHECK(h.renderer.panels[1] == std::pair<std::string, std::string>{"beta-c0-portrait", "beta-c0-stock"});
    CHECK(match->players[0].character == 71 && match->players[0].color == 41);
    CHECK(match->players[1].character == 13 && match->players[1].color == 40);
    CHECK(match->stage == 301 && match->alt_stage == 7 && match->rng_seed == 27);
    CHECK(match->players[0].name == "One" && match->players[1].name == "Two");
    CHECK(!match->manual_l_cancel && !match->action_buffer[0] && !match->action_buffer[1]);
    auto ids = h.ids;
    ids.fighters.erase({"beta","c0"});
    CHECK(!versus(h.menus, h.event, h.raw, ids, h.base));
    ids = h.ids;
    ids.stages.erase({"harbor","alt1"});
    CHECK(!versus(h.menus, h.event, h.raw, ids, h.base));
    auto missing = h.raw;
    missing.player[1] = {};
    CHECK(!versus(h.menus, h.event, missing, h.ids, h.base));
    auto bad = h.base;
    bad.profile = Profile::Vanilla;
    CHECK(!versus(h.menus, h.event, h.raw, h.ids, bad));
    bad = h.base;
    bad.players[1].present = false;
    CHECK(!versus(h.menus, h.event, h.raw, h.ids, bad));
    bad = h.base;
    bad.input_delay = 1;
    CHECK(!versus(h.menus, h.event, h.raw, h.ids, bad));
    CHECK(!versus(h.menus, Go::Practice, h.raw, h.ids, h.base));
    CHECK(!versus(h.menus, Go::Replay, h.raw, h.ids, h.base));
    CHECK(bytes(h.base) == original);
    CHECK(h.frame(0, PAD_A) == Go::Stay && !h.launch());
}

void installed_pair() {
    Host h;
    h.setup.friendlies = {Rotation::Same, false};
    h.open();
    h.select();
    CHECK(h.frame(PAD_A) == Go::Game);
    auto start = [&] { return host::menu::launch_versus(h.menus, h.event, h.raw, h.ids, h.base); };
    CHECK(!host::menu::launch_practice(h.menus, Go::Practice, h.raw, h.ids, {Profile::Legacy, true}));
    const auto first = start();
    CHECK(first.has_value());
    if (!first) return;
    const modes::SinglesStage allowed[] = {{first->descriptor.stage, first->descriptor.alt_stage}};
    const auto reject = [&] {
        CHECK(!start() && !h.launch());
        CHECK(!host::menu::singles(h.menus, h.event, h.raw, h.ids, h.base, allowed));
    };
    for (int i = 0; i < PORTS; ++i) {
        const auto& seat = first->outfits.seat(i);
        const std::string key = i ? "beta-c0" : "alpha-c1";
        CHECK(seat.present && seat.port == i && seat.model == key + "-costume" &&
              seat.select == key + "-portrait" && seat.stock == key + "-stock" && seat.results == key + "-results");
        CHECK(first->descriptor.players[i].character == (i ? 13 : 71) &&
              first->descriptor.players[i].color == (i ? 40 : 41));
        for (int k = 0; k < PARTS; ++k) {
            auto all = installed(h.data);
            auto& part = all[i ? 10 : 1].parts[k];
            part.file.clear();
            h.ids.outfits = OutfitBinding(all);
            reject();
            part.file = "other";
            part.outfit = "c9";
            h.ids.outfits = OutfitBinding(all);
            reject();
        }
    }
    h.ids.outfits = OutfitBinding({});
    reject();
    h.ids = bindings(h.data);
    h.frame();
    h.event = h.menus.ended(Outcome::Tie, h.raw);
    CHECK(h.menus.place() == Place::Results && !start());
    CHECK(h.ids.outfits.bind(h.menus).pair == first->outfits);
    CHECK(h.frame(0, PAD_A) == Go::Game);
    const auto again = start();
    CHECK(again && again->outfits == first->outfits && bytes(again->descriptor) == bytes(first->descriptor));
}

void offline_practice() {
    using host::menu::launch_practice;
    const PracticeMode offline{Profile::Legacy, true};
    for (unsigned seats : {1u, 2u, 3u}) {
        caller::Content data;
        caller::Host h(data);
        auto ids = bindings(data);
        const int lead = seats == 2 ? 1 : 0;
        const auto tap = [&](uint32_t key) { return lead ? h.tap(0, key) : h.tap(key, 0); };
        const auto start = [&] { return launch_practice(h.menus, Go::Practice, h.held, ids, offline); };
        for (int i = 0; i < PORTS; ++i) if (!(seats & (1u << i))) h.held.player[i] = {};
        for (auto key : {PAD_A, PAD_DOWN, PAD_A}) tap(key);
        CHECK(h.menus.practice() && !start());
        if (seats & 1) CHECK(h.menus.fighters().choose(0, "alpha", "c3"));
        if (seats & 2) CHECK(h.menus.fighters().choose(1, "beta", "c4"));
        h.tap(seats & 1 ? uint32_t(PAD_A) : 0u, seats & 2 ? uint32_t(PAD_A) : 0u);
        tap(PAD_PLUS);
        CHECK(h.menus.place() == Place::Stages && !start());
        CHECK(h.menus.stage_screen().choose("harbor", "alt1"));
        h.held.player[lead].buttons = PAD_A;
        CHECK(h.step() == Go::Practice && h.settings.has_value());
        const auto first = start();
        CHECK(first.has_value());
        if (!first) return;
        CHECK(first->stage.stage == 301 && first->stage.alternate == 7 && first->settings == h.settings);
        CHECK(!host::menu::launch_versus(h.menus, Go::Game, h.held, ids, h.descriptor));
        for (int i = 0; i < PORTS; ++i) {
            const bool occupied = (seats & (1u << i)) != 0;
            const auto& look = first->outfits.seat(i);
            const auto& player = first->players[i];
            CHECK(look.port == i && look.present == occupied && player.has_value() == occupied);
            if (occupied) {
                CHECK(look.model == (i ? "beta-c4-costume" : "alpha-c3-costume"));
                CHECK(player && player->character == (i ? 13 : 71) && player->color == (i ? 44 : 43));
                auto bad = ids;
                bad.fighters.erase({look.fighter, look.outfit});
                CHECK(!launch_practice(h.menus, Go::Practice, h.held, bad, offline));
                auto all = installed(data);
                all[i ? 14 : 3].parts[0].outfit = "c9";
                bad = ids;
                bad.outfits = OutfitBinding(all);
                CHECK(!launch_practice(h.menus, Go::Practice, h.held, bad, offline));
            } else {
                CHECK(look.model.empty() && look.stock.empty() && look.fighter.empty());
            }
            auto changed = h.held;
            changed.player[i].kind = occupied ? PadKind::None : PadKind::Pro;
            CHECK(!launch_practice(h.menus, Go::Practice, changed, ids, offline));
            changed.player[i].kind = PadKind(99);
            CHECK(!launch_practice(h.menus, Go::Practice, changed, ids, offline));
        }
        for (const auto event : {Go::Stay, Go::Moved, Go::Game, Go::Replay})
            CHECK(!launch_practice(h.menus, event, h.held, ids, offline));
        for (const PracticeMode denied : {PracticeMode{Profile::Vanilla, true}, PracticeMode{Profile::Legacy},
                PracticeMode{Profile::Legacy, true, true}, PracticeMode{Profile::Legacy, true, false, true},
                PracticeMode{Profile::Legacy, true, false, false, true}})
            CHECK(!launch_practice(h.menus, Go::Practice, h.held, ids, denied));
        CHECK(h.menus.options().bind_players({}));
        CHECK(h.menus.stage_screen().choose("arena", "legal"));
        const auto again = start();
        CHECK(again && again->settings == first->settings && again->outfits == first->outfits &&
              again->stage.stage == 301 && again->stage.alternate == 7);
        ids.stages.erase({"harbor", "alt1"});
        CHECK(!start());
        ids = bindings(data);
        CHECK(h.finish(Outcome::NoContest) == Go::Moved && !start());
    }
    // A controller disappears on the very frame the other seat starts.
    for (int missing : {0, 1}) {
        caller::Content data;
        caller::Host h(data);
        for (auto key : {PAD_A, PAD_DOWN, PAD_A}) h.tap(key, 0);
        h.tap(PAD_A, PAD_A);
        h.tap(PAD_PLUS, 0);
        h.held.player[missing] = {};
        h.held.player[1 - missing].buttons = PAD_A;
        const auto event = h.step();
        CHECK(event == Go::Practice && h.menus.game().players[missing].confirmed);
        CHECK(!launch_practice(h.menus, event, h.held, bindings(data), offline));
    }
}

// A tiny catalog of invented byte strings. Replace a stock icon while
// preserving both size and mtime so a path/metadata-only check would pass.
struct OutfitFolder {
    std::filesystem::path root = std::filesystem::temp_directory_path() /
        ("s4-menu-load-" + std::to_string(std::random_device{}()));
    static std::string id(int port) { return port ? "beta" : "alpha"; }
    std::filesystem::path slot(int port, const std::string& outfit) const {
        return root / "review" / "fighters" / id(port) / outfit;
    }
    OutfitFolder() {
        if (!std::filesystem::create_directory(root)) throw std::runtime_error("test folder unavailable");
        std::string list = "s4-outfits-1\n", records = "s4-parts-1\n";
        for (int i : {0, 1}) for (const std::string outfit : {"c0", "c1"}) {
            const auto key = id(i) + "/" + outfit;
            list += id(i) + "\tTest\t" + outfit + "\n";
            const auto add = [&](const char* role, const char* part) {
                records += id(i) + "\t" + outfit + "\t" + role + "\t" + key + "\t" +
                           files::sha256(key + "/" + part) + "\n";
            };
            add("model", "costume");
            add("select", "portrait");
            add("results", "portrait");
            add("stock", "stock");
            const auto dir = slot(i, outfit);
            CHECK(files::write(dir / "costume.zip", key + "/costume"));
            CHECK(files::write(dir / "portrait.zip", key + "/portrait"));
            CHECK(files::write(dir / "stock.nut", key + "/stock"));
        }
        CHECK(files::write(root / "outfits.txt", list) && files::write(root / "parts.txt", records));
    }
    ~OutfitFolder() { std::error_code ec; std::filesystem::remove_all(root, ec); }
};

void checked_files() {
    enum Path { Versus, Rematch, Drill, Solo };
    for (Path path : {Versus, Rematch, Drill, Solo}) for (int bad : {0, 1}) {
        const bool practice = path == Drill || path == Solo;
        const int other = 1 - bad;
        OutfitFolder folder;
        FileCatalog catalog(folder.root / "outfits.txt", folder.root / "profile");
        Host h;
        h.setup.friendlies = {Rotation::Same, true};
        h.setup.names = {};
        auto& m = h.menus;
        CHECK(m.open({catalog, h.data, h.data, h.data}, h.setup));
        h.ids.outfits = OutfitBinding(catalog.installed());
        driver::Pads raw{{{PadKind::GameCube}, {PadKind::Pro}}};
        if (path == Solo) raw.player[other] = {};
        auto press = [&](uint32_t button) {
            raw.player[bad].buttons = button;
            const auto go = m.frame(raw);
            raw.player[bad].buttons = 0;
            m.frame(raw);
            return go;
        };
        CHECK(m.frame(raw) == Go::Stay && m.cancel_launch(raw) == Go::Stay);
        press(PAD_A);
        if (practice) press(PAD_DOWN);
        press(PAD_A);
        CHECK(m.place() == Place::Fighters);
        for (int i : {0, 1}) if (raw.player[i].kind != PadKind::None) {
            CHECK(m.fighters().choose(i, OutfitFolder::id(i), "c0"));
            raw.player[i].buttons = PAD_A;
        }
        m.frame(raw);
        for (auto& p : raw.player) p.buttons = 0;
        m.frame(raw);
        auto start = [&] {
            press(PAD_PLUS);
            CHECK(m.place() == Place::Stages);
            raw.player[bad].buttons = PAD_A;
            return m.frame(raw);
        };
        auto event = start();
        const PracticeMode mode{Profile::Legacy, true};
        using host::menu::load_versus;
        using host::menu::load_practice;
        CHECK(event == (practice ? Go::Practice : Go::Game));
        const auto pair = h.ids.outfits.bind(m);
        CHECK(pair.pair.has_value());
        if (!pair.pair) return;
        const auto kept = pair.pair->seat(other);
        const auto settings = m.match_settings();
        if (path == Rematch) {
            const auto first = load_versus(m, event, raw, h.ids, h.base, catalog);
            CHECK(first.ready && first.ready->files.size() == 6 && first.ready->launch.outfits == *pair.pair);
            const auto previous = m.friendly_launch();
            event = m.ended(Outcome::PlayerOne, raw, {"", "rules", {raw}, 7});
            CHECK(event == Go::Game && m.friendly_launch() && m.friendly_launch() != previous);
            CHECK(h.data.games.size() == 1 && m.after_game().score().wins[0] == 1);
        }
        const auto score = m.after_game().score();
        const auto games = h.data.games;
        const auto stock = folder.slot(bad, "c0") / "stock.nut";
        const auto time = std::filesystem::last_write_time(stock);
        CHECK(files::write(stock, OutfitFolder::id(bad) + "/c1/stock"));
        std::filesystem::last_write_time(stock, time);
        CHECK(catalog.resolve(pair.pair->seat(bad).stock).has_value());
        auto check_result = [&](const auto& result, bool retry) {
            if (!retry) {
                CHECK(!result.ready && result.port == bad);
                return;
            }
            CHECK(result.ready && result.port == -1);
            if (!result.ready) return;
            const auto& loaded = *result.ready;
            const auto& seat = loaded.launch.outfits.seat(bad);
            CHECK(loaded.launch.outfits.seat(other) == kept && seat.outfit == "c1");
            CHECK(loaded.files.size() == (path == Solo ? 3u : 6u));
            CHECK(!loaded.files.contains(pair.pair->seat(bad).stock));
            for (const auto& [id, data] : loaded.files) CHECK(data == id);
            CHECK(loaded.files.contains(seat.model) && loaded.files.contains(seat.stock) &&
                  loaded.files.contains(seat.select) && seat.select == seat.results);
        };
        auto load = [&](bool retry) {
            if (practice) check_result(load_practice(m, event, raw, h.ids, mode, catalog), retry);
            else check_result(load_versus(m, event, raw, h.ids, h.base, catalog), retry);
        };
        CHECK(!load_versus(m, Go::Stay, raw, h.ids, h.base, catalog).ready && m.playing() == event);
        load(false);
        CHECK(m.place() == Place::Fighters && !m.match_settings() && !m.friendly_launch());
        CHECK(h.data.games == games && m.after_game().score() == score);
        CHECK(m.cancel_launch(raw) == Go::Stay && m.frame(raw) == Go::Stay);
        CHECK(m.fighters().view(bad).confirmed && m.fighters().view(other).confirmed == kept.present);
        raw.player[bad].buttons = 0;
        m.frame(raw);
        press(PAD_X);
        event = start();
        CHECK(event == (practice ? Go::Practice : Go::Game) && m.match_settings() == settings);
        load(true);
        CHECK(m.playing() == event && h.data.games == games);
    }
}

void singles_teams() {
    std::vector<uint8_t> plain;
    for (int mask = 0; mask < 4; ++mask) for (bool glow : {false, true}) {
        Host h;
        h.open();
        h.select();
        for (int port = 0; port < 2; ++port)
            if (mask & (1 << port)) CHECK(h.menus.fighters().set_team(port, Team::Blue, glow));
        CHECK(h.frame(PAD_A) == Go::Game);
        const auto local = h.launch();
        CHECK(local.has_value());
        if (!local) continue;
        // Changing glow alone does not affect the outfit. These bytes cannot
        // distinguish a team match from the ordinary singles selection.
        if (plain.empty()) plain = bytes(*local);
        if (glow) CHECK(bytes(*local) == plain);
        const modes::SinglesStage allowed[] = {{local->stage, local->alt_stage}};
        const auto preset = [&] {
            return host::menu::singles(h.menus, h.event, h.raw, h.ids, h.base, allowed);
        };
        CHECK(preset().has_value() == (mask == 0));
        // A later edit of either panel must not rewrite the committed pick.
        for (int port = 0; port < 2; ++port)
            CHECK(h.menus.fighters().set_team(port, mask ? Team::None : Team::Red, true));
        CHECK(preset().has_value() == (mask == 0));
        const auto unchanged = host::menu::launch_versus(h.menus, h.event, h.raw, h.ids, h.base);
        CHECK(unchanged && bytes(unchanged->descriptor) == bytes(*local));
        for (int port = 0; unchanged && port < PORTS; ++port) {
            const auto& seat = unchanged->outfits.seat(port);
            const bool team = mask & (1 << port);
            CHECK(seat.team == (team ? Team::Blue : Team::None) && seat.glow == (team && glow));
        }
    }
}

void second_port() {
    Host h;
    h.open();
    h.select();
    h.frame(PAD_A, PAD_RIGHT);         // conflicting simultaneous stage inputs
    CHECK(h.menus.place() == Place::Stages && !h.launch());
    h.frame();
    h.connected[1] = false;
    h.frame(PAD_A);
    CHECK(h.raw.player[0].kind == PadKind::GameCube && h.raw.player[1].kind == PadKind::None);
    CHECK(h.menus.place() == Place::Fighters && !h.launch());
    h.tap(PAD_PLUS);
    CHECK(h.menus.place() == Place::Fighters && !h.launch());
    h.connected[1] = true;
    h.now += 2s;
    h.frame(0, PAD_PLUS);
    CHECK(h.menus.place() == Place::Fighters && !h.launch());
    h.frame();
    h.tap(PAD_PLUS);
    CHECK(h.frame(PAD_A) == Go::Game);
    const auto match = h.launch();
    CHECK(match && match->stage == 511 && match->alt_stage == 0);
}

void arrival_order() {
    std::vector<uint8_t> canonical;
    for (int first : {0, 1}) {
        for (int lost : {0, 1}) {
            Host h;
            h.connected[1 - first] = false;
            h.open();
            h.connected[1 - first] = true;
            h.now += 2s;
            h.frame();
            const PadKind kinds[] = {PadKind::GameCube, PadKind::Pro};
            CHECK(h.raw.player[0].kind == kinds[first] && h.raw.player[1].kind == kinds[1 - first]);
            h.select(first != 0);
            const int device = first ^ lost;
            h.connected[device] = false;
            h.frame(PAD_A, PAD_A);
            CHECK(h.menus.place() == Place::Fighters && !h.launch());
            CHECK(h.raw.player[lost].kind == PadKind::None && h.raw.player[1 - lost].kind == kinds[1 - device]);
            CHECK(h.renderer.last->players[lost].state == PlayerPanel::Absent);
            CHECK(h.renderer.last->players[1 - lost].state == PlayerPanel::Ready);
            // Replay from inside the reconnect cooldown, before any launch or storage writes.
            const auto menus = h.menus;
            const auto ports = h.ports;
            const auto now = h.now;
            h.connected[device] = true;
            for (int repeat = 0; repeat < 2; ++repeat) {
                if (repeat) {
                    h.menus = menus;
                    h.ports = ports;
                    h.now = now;
                }
                h.now += 2s - 32ms;
                auto held = [&] { h.frame(device ? 0 : PAD_PLUS, device ? PAD_PLUS : 0); };
                held(); // 16 ms before the next probe
                CHECK(h.raw.player[lost].kind == PadKind::None && !h.launch());
                held(); // exactly at the next probe, held Start is not a press
                CHECK(h.raw.player[0].kind == kinds[first] && h.raw.player[1].kind == kinds[1 - first]);
                CHECK(h.menus.place() == Place::Fighters && !h.launch());
                h.frame();
                h.tap(device ? 0 : PAD_PLUS, device ? PAD_PLUS : 0);
                CHECK(h.menus.place() == Place::Stages);
                CHECK(h.frame(device ? PAD_A : 0, device ? 0 : PAD_A) == Go::Game);
                const auto match = h.launch();
                CHECK(match.has_value());
                if (!match) return;
                CHECK(match->players[0].character == 71 && match->players[0].color == 41);
                CHECK(match->players[1].character == 13 && match->players[1].color == 40);
                if (canonical.empty()) canonical = bytes(*match);
                CHECK(bytes(*match) == canonical);
            }
        }
    }
}

void settings() {
    Host h;
    h.open();
    h.tap(PAD_A);
    h.tap(PAD_DOWN);
    h.tap(PAD_DOWN);
    h.tap(0, PAD_A);
    CHECK(h.menus.place() == Place::Options);
    h.tap(PAD_RIGHT);                 // P1 maps A to B only in gameplay
    h.tap(PAD_R, PAD_R);              // Assist
    h.tap(0, PAD_RIGHT);             // P2 manual
    h.tap(PAD_DOWN, PAD_DOWN);
    h.tap(PAD_RIGHT, PAD_RIGHT);
    h.tap(0, PAD_RIGHT);
    h.tap(PAD_R);                     // Rules
    h.tap(PAD_RIGHT);
    h.tap(0, PAD_B);
    CHECK(h.data.settings.size() == 3);
    h.open();                          // re-read the same in-memory profile
    const Pad a{PadKind::Pro, PAD_A};
    CHECK(host::menu::local_pad(h.menus, 0, a).buttons == PAD_A);
    h.select();
    h.frame(PAD_A);
    const auto match = h.launch();
    CHECK(match.has_value());
    if (!match) return;
    CHECK(match->manual_l_cancel == 2 && match->cancel_switches == 1);
    CHECK(match->action_buffer[0] == 1 && match->action_buffer[1] == 2);
    CHECK(host::menu::local_pad(h.menus, 0, a).buttons == PAD_B);
    CHECK(host::menu::local_pad(h.menus, 1, a).buttons == PAD_A);
    // Tags can change after open. Both the wire settings and the physical
    // button map must follow the names committed at fighter selection.
    h.setup.friendlies.rotation = Rotation::Same;
    h.open();
    h.select();
    CHECK(!h.menus.fighters().set_tag(1, "rules"));
    CHECK(h.menus.fighters().view(1).tag == h.setup.names[1]);
    CHECK(h.menus.fighters().set_tag(0, ""));
    CHECK(h.menus.fighters().set_tag(1, h.setup.names[0]));
    CHECK(h.menus.fighters().set_tag(0, h.setup.names[1]));
    CHECK(h.frame(PAD_A) == Go::Game);
    const auto swapped = h.launch();
    CHECK(swapped && swapped->manual_l_cancel == 1 && swapped->cancel_switches == 1);
    CHECK(swapped && swapped->action_buffer[0] == 2 && swapped->action_buffer[1] == 1);
    CHECK(host::menu::local_pad(h.menus, 0, a).buttons == PAD_A);
    CHECK(host::menu::local_pad(h.menus, 1, a).buttons == PAD_B);
    CHECK(h.menus.fighters().set_tag(1, ""));
    CHECK(host::menu::local_pad(h.menus, 1, a).buttons == PAD_B);
    CHECK(h.menus.ended(Outcome::Tie, h.raw) == Go::Moved);
    h.frame();
    CHECK(h.frame(PAD_A) == Go::Game);
    const auto rematch = h.launch();
    CHECK(rematch && rematch->manual_l_cancel == 1 && rematch->action_buffer[1] == 1);
    CHECK(host::menu::local_pad(h.menus, 1, a).buttons == PAD_B);

    // Changing one seat to a guest must not leak the former tag's map.
    h.open();
    h.select();
    CHECK(h.menus.fighters().set_tag(0, ""));
    CHECK(h.frame(PAD_A) == Go::Game);
    const auto guest = h.launch();
    CHECK(guest && guest->manual_l_cancel == 2 && guest->cancel_switches == 1);
    CHECK(guest && guest->action_buffer[0] == 0 && guest->action_buffer[1] == 2);
    CHECK(host::menu::local_pad(h.menus, 0, a).buttons == PAD_A);
    const int before = h.data.all_calls();
    h.setup.profile = h.base.profile = Profile::Vanilla;
    h.open();
    h.tap(PAD_A, PAD_PLUS);
    CHECK(h.menus.place() == Place::Closed && !h.launch());
    CHECK(h.renderer.last == Preview{});
    CHECK(host::menu::local_pad(h.menus, 0, a).buttons == PAD_A);
    CHECK(!host::menu::local_rumble(h.menus, 0, a));
    CHECK(before == h.data.all_calls());
}

void unsaved_tags() {
    Host h;
    h.open();
    h.tap(PAD_A);
    h.tap(PAD_DOWN);
    h.tap(PAD_DOWN);
    h.tap(PAD_A);
    h.tap(PAD_RIGHT);                  // P1 maps A to B
    h.tap(0, PAD_RIGHT);              // P2 maps A to B, then X
    h.tap(0, PAD_RIGHT);
    h.data.full = true;
    h.tap(PAD_B);
    CHECK(h.data.settings.empty());
    CHECK(h.menus.fighters().set_tag(1, ""));
    CHECK(h.menus.fighters().set_tag(0, ""));
    h.tap(PAD_A);
    CHECK(h.menus.place() == Place::Options);
    CHECK(h.menus.options().value(0, "a") == 0 && h.menus.options().value(1, "a") == 0);
    CHECK(!h.menus.options().save());
    h.tap(PAD_B);
    CHECK(h.menus.fighters().set_tag(1, h.setup.names[0]));
    h.tap(PAD_A);
    CHECK(h.menus.options().value(1, "a") == 1);
    CHECK(h.data.settings.empty());
    h.data.full = false;
    h.tap(PAD_B);
    CHECK(h.data.settings.size() == 2);
    h.open();
    CHECK(h.menus.options().value(0, "a") == 1 && h.menus.options().value(1, "a") == 2);
    h.select();
    CHECK(h.frame(PAD_A) == Go::Game);
    const Pad a{PadKind::Pro, PAD_A};
    CHECK(host::menu::local_pad(h.menus, 0, a).buttons == PAD_B);
    CHECK(host::menu::local_pad(h.menus, 1, a).buttons == PAD_X);
}

void option_discard() {
    Host h;
    h.setup.friendlies.rotation = Rotation::Same;
    h.open();
    const auto text = [&](const std::string& words) {
        const auto list = other_screen(*h.renderer.last, {});
        return std::any_of(list.begin(), list.end(), [&](const Sprite& s) {
            return s.kind == Sprite::Text && s.id.find(words) != std::string::npos;
        });
    };
    for (uint32_t key : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) h.tap(key);
    constexpr uint32_t undo = PAD_ZR | PAD_A;
    CHECK(text("discard page"));
    h.tap(PAD_RIGHT, PAD_L);            // A as B, P2 on rules
    h.tap(PAD_R, PAD_RIGHT);            // shared jump grab on
    h.tap(PAD_RIGHT, PAD_R);            // P1 manual landing, P2 controls
    h.tap(PAD_B);
    const auto saved = h.data.settings;
    CHECK(saved.size() == 2);
    h.tap(PAD_A);
    h.tap(PAD_X, PAD_RIGHT);            // P1 resets landing, P2 maps A as B
    h.tap(PAD_L, PAD_L);
    h.tap(PAD_X, PAD_Y);                 // P1 resets controls, P2 resets rules
    h.tap(PAD_A, PAD_A);                 // A alone must not discard
    CHECK(h.menus.options().value(0, "a") == 0 && h.menus.options().value(0, "jump_grab") == 0);
    h.data.full = true;
    h.tap(PAD_B);
    CHECK(h.menus.place() == Place::Main && text("Options not saved"));
    CHECK(h.data.settings == saved);
    h.tap(PAD_A);
    CHECK(text("Options not saved"));
    h.tap(0, undo);                       // restore shared page independently
    CHECK(h.menus.options().value(0, "jump_grab") == 1);
    CHECK(h.menus.options().value(0, "manual_landing") == 0);
    h.tap(PAD_PLUS); h.tap(0, PAD_PLUS); h.tap(PAD_PLUS);
    CHECK(h.renderer.last->players[1].tag == h.setup.names[0]);
    h.tap(0, undo);                       // saved P1 controls now belong to P2
    CHECK(h.menus.options().value(1, "a") == 1 && h.menus.options().value(0, "a") == 1);
    CHECK(h.menus.options().value(1, "manual_landing") == 0);
    h.tap(PAD_R, PAD_R);
    h.tap(PAD_DOWN, 0);
    h.tap(PAD_RIGHT, undo);               // P1 edits buffer while P2 restores Assist
    h.data.full = false;
    h.tap(PAD_B);
    CHECK(!text("Options not saved") && h.data.settings.size() == 3);
    CHECK(h.data.settings.at(h.setup.names[0]) == saved.at(h.setup.names[0]));
    CHECK(h.data.settings.at("rules") == saved.at("rules"));
    std::swap(h.setup.names[0], h.setup.names[1]);
    h.open();
    h.select();
    const auto verify = [&] {
        const auto d = h.launch();
        CHECK(d && d->manual_l_cancel == 2 && d->action_buffer[0] == 1 && d->action_buffer[1] == 0);
        CHECK(d && d->cancel_switches == 1);
        for (int i : {0, 1})
            CHECK(host::menu::local_pad(h.menus, i, {PadKind::Pro, PAD_A}).buttons == PAD_B);
    };
    CHECK(h.frame(PAD_A) == Go::Game);
    verify();
    CHECK(h.menus.ended(Outcome::Tie, h.raw) == Go::Moved);
    h.frame();
    CHECK(h.frame(0, PAD_A) == Go::Game);
    verify();
}

void tag_shortcuts() {
    caller::Content defaults;
    Host h;
    h.setup.friendlies.rotation = Rotation::Same;
    h.open();
    for (uint32_t key : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) h.tap(key);
    CHECK(h.menus.place() == Place::Options);
    const auto list = other_screen(*h.renderer.last, {});
    CHECK(std::any_of(list.begin(), list.end(), [](const auto& s) {
        return s.kind == Sprite::Text && s.id.find("Start: tag") != std::string::npos;
    }));
    h.tap(PAD_RIGHT, PAD_L);       // P1 A acts as B, P2 opens shared rules
    h.tap(PAD_R, PAD_RIGHT);       // jump-cancel grab on
    h.tap(PAD_RIGHT);               // manual landing
    h.tap(PAD_DOWN);
    h.tap(PAD_RIGHT);               // buffer one frame
    h.tap(PAD_DOWN);
    h.tap(PAD_RIGHT);               // rumble off
    CHECK(!h.menus.options().rumble(0) && h.menus.options().rumble(1));
    // Neither port can take the other's active tag. Let P1 go guest,
    // P2 claim A, then P1 claim B, with no save/reload between them.
    CHECK(h.frame(PAD_PLUS) == Go::Moved);
    CHECK(h.renderer.last->players[0].tag.empty() && h.renderer.last->values[0][0] == 0);
    CHECK(h.frame(PAD_PLUS) == Go::Stay && h.renderer.last->players[0].tag.empty());
    h.frame();
    h.tap(0, PAD_PLUS);
    h.tap(PAD_PLUS);
    CHECK(h.renderer.last->players[0].tag == h.setup.names[1]);
    CHECK(h.renderer.last->players[1].tag == h.setup.names[0]);
    CHECK(h.renderer.last->values[0][0] == 0 && h.renderer.last->values[1][0] == 1);
    CHECK(h.menus.options().rumble(0) && !h.menus.options().rumble(1));
    CHECK(h.data.settings.empty());
    for (uint32_t key : {PAD_B, PAD_UP, PAD_UP, PAD_B}) h.tap(key);
    CHECK(h.data.settings.size() == 2 && h.data.settings.contains("rules") && h.data.settings.contains("private A"));
    h.select();
    CHECK(h.frame(PAD_A) == Go::Game);
    const auto launched = h.launch();
    using launcher::io::Phase;
    launcher::io::SyntheticInput device(1);
    host::menu::MappedDevice mapped(h.menus, device, 1);
    const auto verify = [&] {
        const auto d = h.launch();
        CHECK(launched && d && bytes(*d) == bytes(*launched));
        CHECK(d && d->manual_l_cancel == 2 && d->cancel_switches == 1);
        CHECK(d && d->action_buffer[0] == 0 && d->action_buffer[1] == 1);
        CHECK(host::menu::local_pad(h.menus, 0, {PadKind::GameCube, PAD_A}).buttons == PAD_A);
        CHECK(host::menu::local_pad(h.menus, 1, {PadKind::Pro, PAD_A}).buttons == PAD_B);
        CHECK(host::menu::local_rumble(h.menus, 0, h.raw.player[0]));
        CHECK(!host::menu::local_rumble(h.menus, 1, h.raw.player[1]));
        for (auto phase : {Phase::Early, Phase::Revised, Phase::Commit}) {
            Pad sample;
            CHECK(mapped.sample(5, phase, sample) && sample.buttons == PAD_B);
        }
    };
    verify();
    // Deliberately replace every editable option, including shared rules.
    // Neither this match nor its rematch may read that replacement.
    CHECK(h.menus.options().open(defaults, {}));
    CHECK(h.menus.options().value(1, "a") == 0 && h.menus.options().rumble(1));
    CHECK(h.menus.options().value(0, "jump_grab") == 0);
    verify();
    const Pad stale{PadKind::None, PAD_A, .5f, -.5f, 0, 0, .75f, .25f};
    const auto cleared = host::menu::local_pad(h.menus, 1, stale);
    CHECK(cleared.kind == PadKind::None && !cleared.buttons && !cleared.left_x && !cleared.left_y);
    CHECK(!cleared.left_trigger && !cleared.right_trigger);
    CHECK(!host::menu::local_rumble(h.menus, 0, stale));
    CHECK(!host::menu::local_rumble(h.menus, -1, h.raw.player[0]));
    CHECK(!host::menu::local_rumble(h.menus, PORTS, h.raw.player[0]));
    CHECK(h.menus.ended(Outcome::Tie, h.raw) == Go::Moved);
    CHECK(!host::menu::local_rumble(h.menus, 0, h.raw.player[0]));
    CHECK(host::menu::local_pad(h.menus, 1, {PadKind::Pro, PAD_A}).buttons == PAD_A);
    h.frame();
    CHECK(h.frame(0, PAD_A) == Go::Game);
    verify();

    // A new selection adopts the original tag order and the saved profiles.
    h.open();
    h.select();
    CHECK(h.frame(PAD_A) == Go::Game);
    CHECK(!host::menu::local_rumble(h.menus, 0, h.raw.player[0]));
    CHECK(host::menu::local_rumble(h.menus, 1, h.raw.player[1]));
    Pad fresh;
    CHECK(mapped.sample(5, Phase::Commit, fresh) && fresh.buttons == PAD_A);

    // A host-supplied tag change during Options must redirect the very
    // next edit to the new player, without overwriting the prior profile.
    h.open();
    for (uint32_t key : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) h.tap(key);
    CHECK(h.menus.fighters().set_tag(0, "New"));
    h.tap(PAD_RIGHT);
    CHECK(h.renderer.last->players[0].tag == "New" && h.renderer.last->values[0][0] == 1);
    h.tap(PAD_B);
    CHECK(h.data.settings.contains("New"));
    h.open();
    CHECK(h.menus.options().value(0, "a") == 1);

    for (uint32_t key : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) h.tap(key);
    CHECK(h.frame(PAD_PLUS, PAD_PLUS) == Go::Moved);
    CHECK(h.menus.fighters().tags() == std::array<std::string, PORTS>{});
    CHECK(h.frame(PAD_PLUS, PAD_PLUS) == Go::Stay);
    h.frame();
    h.tap(PAD_PLUS, PAD_PLUS);
    CHECK(h.menus.fighters().tags() == h.setup.names);
    h.connected[1] = false;
    h.frame();
    h.connected[1] = true;
    h.now += 2s;
    h.tap(0, PAD_PLUS);             // first sample after reconnect is held
    CHECK(h.menus.fighters().tags() == h.setup.names);
    h.tap(0, PAD_PLUS);
    CHECK(h.menus.fighters().view(1).tag.empty());

    h.setup.names = {};
    h.open();
    for (uint32_t key : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) h.tap(key);
    const auto no_tags = other_screen(*h.renderer.last, {});
    CHECK(std::none_of(no_tags.begin(), no_tags.end(), [](const auto& s) {
        return s.kind == Sprite::Text && s.id.find("Start: tag") != std::string::npos;
    }));
    const auto calls = h.data.all_calls();
    CHECK(h.frame(PAD_PLUS, PAD_PLUS) == Go::Stay && h.data.all_calls() == calls);

    for (int owner : {0, 1}) {
        h.setup.names = {};
        h.setup.names[owner] = "Only";
        h.open();
        for (uint32_t key : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) h.tap(key);
        h.tap(owner ? 0 : PAD_PLUS, owner ? PAD_PLUS : 0);
        CHECK(h.menus.fighters().tags() == std::array<std::string, PORTS>{});
        const int before = h.data.all_calls();
        CHECK(h.frame(PAD_PLUS, PAD_PLUS) == Go::Stay);
        CHECK(h.menus.fighters().tags() == std::array<std::string, PORTS>{} && h.data.all_calls() == before);
        h.frame();
        h.tap(owner ? PAD_PLUS : 0, owner ? 0 : PAD_PLUS);
        CHECK(h.menus.fighters().view(1-owner).tag == "Only" && h.menus.fighters().view(owner).tag.empty());
    }
}

void options_repeat() {
    Host h;
    h.open();
    h.tap(PAD_A);
    h.tap(PAD_DOWN);
    h.tap(PAD_DOWN);
    CHECK(h.frame(PAD_A) == Go::Moved && h.menus.place() == Place::Options);
    CHECK(h.frame(0, PAD_RIGHT) == Go::Moved); // P2 deliberately maps A to B
    for (int tick = 1; tick < 23; ++tick) h.frame(0, PAD_RIGHT);
    CHECK(h.frame(PAD_B, PAD_RIGHT) == Go::Moved && h.menus.place() == Place::Main);
    CHECK(h.frame(PAD_A, PAD_RIGHT) == Go::Moved && h.menus.place() == Place::Options);
    for (int tick = 0; tick < 30; ++tick) h.frame(0, PAD_RIGHT);
    CHECK(h.menus.options().value(1, "a") == 1);
    h.connected[1] = false;
    h.frame();
    h.connected[1] = true;
    h.now += 2s;
    for (int tick = 0; tick < 36; ++tick) h.frame(0, PAD_RIGHT);
    CHECK(h.menus.options().value(1, "a") == 1);
    h.tap(PAD_B);
    h.open();
    h.select();
    CHECK(h.frame(PAD_A) == Go::Game && h.launch());
    const Pad a{PadKind::Pro, PAD_A};
    CHECK(host::menu::local_pad(h.menus, 0, a).buttons == PAD_A);
    CHECK(host::menu::local_pad(h.menus, 1, a).buttons == PAD_B);
}

uint64_t elapsed;
uint64_t clock_us() { return elapsed; }

void reports() {
    using launcher::io::Phase;
    using State = host::ControllerInput::State;
    elapsed = 100;
    host::ControllerInput source(clock_us), other(clock_us);
    launcher::io::Sampler sampler(source), spectator(other);
    Pad p;
    CHECK(!sampler.poll(0, Phase::Commit, p));
    CHECK(!source.bind(4, PadKind::GameCube, 20000));
    CHECK(!source.bind(0, PadKind::None, 20000));
    CHECK(!source.bind(0, PadKind::Pro, 0));
    CHECK(source.bind(2, PadKind::GameCube, 20000));
    CHECK(!source.bind(1, PadKind::GameCube, 20000));
    CHECK(other.bind(0, PadKind::GameCube, 20000));
    CHECK(sampler.poll(0, Phase::Commit, p) && p.kind == PadKind::None);
    CHECK(source.last_poll().state == State::Waiting);
    constexpr host::AdapterCalibration cal{
        {128,128,128,128,0,0}, {100,100,100,100}, {100,100,100,100,100,100}};
    std::array<uint8_t,37> data{0x21, 0x10, 2, 0, 128,128,128,128};
    auto* port = data.data() + 19;
    port[0] = 0x10;
    port[1] = 1;
    port[2] = 2;
    port[3] = 178;
    port[4] = 78;
    port[5] = port[6] = 128;
    port[7] = 75;
    elapsed = 6683;
    CHECK(!source.adapter(1, 99, data, cal));
    CHECK(!source.adapter(1, 6684, data, cal));
    CHECK(!source.adapter(1, 6600, {}, cal));
    CHECK(source.adapter(1, 6600, data, cal));
    CHECK(other.adapter(1, 6600, data, cal));
    CHECK(spectator.poll(0, Phase::Commit, p) && p.buttons == PAD_B);
    CHECK(!sampler.poll(1, Phase::Revised, p));
    CHECK(!sampler.poll(1, Phase(42), p));
    CHECK(sampler.poll(1, Phase::Early, p) && p.buttons == (PAD_A | PAD_ZR));
    CHECK(p.left_x == .5f && p.left_y == -.5f && p.left_trigger == .75f);
    CHECK(source.last_poll().capture_us == 6600 && source.last_poll().poll_us == 6683);
    elapsed = 12683;
    port[1] = port[2] = 0;
    CHECK(!source.adapter(1, 12600, data, cal));
    CHECK(!source.adapter(2, 6599, data, cal));
    CHECK(source.adapter(2, 12600, data, cal));
    CHECK(sampler.poll(1, Phase::Revised, p) && p.kind == PadKind::GameCube && !p.buttons);
    CHECK(source.last_poll().poll_us == 12683 && source.last_poll().phase == Phase::Revised);
    elapsed = 16683;
    port[1] = 4;
    CHECK(source.adapter(3, 16680, data, cal));
    CHECK(sampler.poll(1, Phase::Commit, p) && p.buttons == PAD_X);
    CHECK(source.last_poll().poll_us == 16683 && source.last_poll().serial == 3);
    CHECK(sampler.revised_changes == 1 && sampler.final_changes == 1);
    CHECK(!sampler.poll(1, Phase::Commit, p));
    port[0] = 0;
    CHECK(source.adapter(4, elapsed, data, cal));
    port[0] = 0x10;
    CHECK(source.adapter(5, elapsed, data, cal));
    CHECK(sampler.poll(2, Phase::Early, p) && p.kind == PadKind::None);
    CHECK(sampler.poll(2, Phase::Commit, p) && p.kind == PadKind::None && !p.buttons);
    CHECK(source.last_poll().state == State::Disconnected);
    CHECK(sampler.poll(3, Phase::Commit, p) && p.buttons == PAD_X);
    elapsed += 20000;
    CHECK(sampler.poll(4, Phase::Early, p) && p.buttons == PAD_X);
    ++elapsed;
    CHECK(sampler.poll(4, Phase::Commit, p) && p.kind == PadKind::None);
    CHECK(source.last_poll().state == State::Expired);
    CHECK(!source.adapter(6, 16683, data, cal));
    CHECK(source.adapter(6, elapsed, data, cal));
    CHECK(sampler.poll(5, Phase::Commit, p) && p.buttons == PAD_X);
    elapsed += 30000;
    CHECK(source.adapter(7, elapsed, data, cal));
    CHECK(sampler.poll(6, Phase::Commit, p) && p.kind == PadKind::None);
    CHECK(source.last_poll().state == State::Expired);
    CHECK(sampler.poll(7, Phase::Commit, p) && p.buttons == PAD_X);
}

void session() {
    // Use the upstream example caller, without treating its empty descriptor
    // as a negotiated session. Inject a separately prepared host baseline.
    caller::Content data;
    auto setup = caller::Host::named();
    setup.friendlies.rotation = Rotation::Same;
    setup.build = std::string(mu_net::kPadSchema) + "caller";
    caller::Host h(data, setup);
    SessionDescriptor base;
    base.build_id = setup.build;
    base.rng_seed = setup.seed;
    base.players[0].present = base.players[1].present = true;
    const auto ids = bindings(data);
    for (uint32_t key : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A, PAD_RIGHT, PAD_B, PAD_UP, PAD_UP, PAD_A})
        h.tap(key, 0);
    h.tap(PAD_A, PAD_A);
    h.tap(0, PAD_PLUS);
    const auto go = h.tap(0, PAD_A);
    CHECK(go == Go::Game && h.started == 1 && h.match == preview(h.menus).match);
    const auto first = versus(h.menus, go, h.held, ids, base);
    CHECK(first && first->stage == 511 && first->players[0].color != first->players[1].color);
    const Pad a{PadKind::GameCube, PAD_A, .5f, -.5f, 0, 0, .75f, .25f};
    CHECK(h.game_pad(0, a).buttons == PAD_B && host::menu::local_pad(h.menus, 0, a).buttons == PAD_B);
    using launcher::io::Phase;
    for (int i = 0; i < PORTS; ++i) {
        host::pad_wire::Bytes packet{};
        Pad decoded;
        CHECK(host::pad_wire::pack(host::menu::local_pad(h.menus, i, a), packet));
        CHECK(host::pad_wire::unpack(packet, decoded));
        CHECK(decoded.buttons == (i ? PAD_A : PAD_B) && decoded.kind == a.kind);
        CHECK(decoded.left_x == a.left_x && decoded.left_y == a.left_y);
        CHECK(decoded.left_trigger == a.left_trigger && decoded.right_trigger == a.right_trigger);
        launcher::io::SyntheticInput device(i);
        host::menu::MappedDevice mapped(h.menus, device, i);
        launcher::io::Sampler sampler(mapped);
        // The first provisional report still carries the old button on the
        // change frame. Its revision and commit must agree on the remapping.
        const int change = 3 + i;
        for (int frame = 0; frame <= change + 1; ++frame) {
            for (auto phase : {Phase::Early, Phase::Revised, Phase::Commit}) {
                Pad sampled;
                CHECK(sampler.poll(frame, phase, sampled));
                const bool pressed = frame > change || (frame == change && phase != Phase::Early);
                CHECK(sampled.buttons == (pressed ? uint32_t(i ? PAD_A : PAD_B) : 0u));
            }
        }
        CHECK(sampler.early == change + 2 && sampler.revisions == change + 2 && sampler.commits == change + 2);
        host::ControllerInput live(clock_us), vanilla(clock_us);
        host::menu::MappedDevice remapped(h.menus, live, i);
        launcher::io::Sampler legacy_poll(remapped), vanilla_poll(vanilla);
        const unsigned port = 3 - i;
        const Pad pro{PadKind::Pro, PAD_A, .417f};
        CHECK(live.bind(port, PadKind::Pro, 20000) && vanilla.bind(port, PadKind::Pro, 20000));
        CHECK(!live.report(0, 1, elapsed, pro) && !live.report(port, 1, elapsed, a));
        CHECK(!live.report(port, 1, elapsed, {PadKind::Pro, PAD_A, 2.f}));
        CHECK(live.report(port, 1, elapsed, pro) && vanilla.report(port, 1, elapsed, pro));
        for (auto phase : {Phase::Early, Phase::Revised, Phase::Commit}) {
            CHECK(legacy_poll.poll(0, phase, decoded) && decoded.buttons == (i ? PAD_A : PAD_B));
            CHECK(decoded.left_x == .42f);
            CHECK(vanilla_poll.poll(0, phase, decoded) && decoded.buttons == PAD_A);
        }
        CHECK(!live.disconnect(0, 2, elapsed) && live.disconnect(port, 2, elapsed));
        CHECK(legacy_poll.poll(1, Phase::Commit, decoded) && decoded.kind == PadKind::None);
        CHECK(vanilla_poll.poll(1, Phase::Commit, decoded) && decoded.buttons == PAD_A);
    }
    launcher::io::SyntheticInput device(0);
    host::menu::MappedDevice local(h.menus, device, 0);
    Pad ignored;
    CHECK(!host::menu::MappedDevice(h.menus, device, PORTS).sample(0, Phase::Commit, ignored));
    const auto played = preview(h.menus).match;
    h.held.player[1] = {};
    CHECK(h.finish(Outcome::PlayerTwo) == Go::Moved && preview(h.menus).place == Place::Results);
    CHECK(preview(h.menus).players[1].state == PlayerPanel::Absent && preview(h.menus).match == played);
    CHECK(!local.sample(0, Phase::Commit, ignored));
    CHECK(h.tap(PAD_A, 0) == Go::Stay && h.started == 1);
    h.held.player[1].kind = PadKind::Pro;
    h.step();
    CHECK(preview(h.menus).players[1].state == PlayerPanel::Ready && preview(h.menus).match == played);
    CHECK(host::menu::local_pad(h.menus, 0, a).buttons == PAD_A);
    CHECK(!versus(h.menus, Go::Game, h.held, ids, base));
    const auto again = h.tap(PAD_A, 0);
    CHECK(again == Go::Game && h.started == 2);
    const auto next = versus(h.menus, again, h.held, ids, base);
    CHECK(first && next && first->stage == next->stage && first->alt_stage == next->alt_stage);
    CHECK(h.finish(Outcome::Tie) == Go::Moved && data.games.size() == 2);
    for (uint32_t key : {PAD_B, PAD_B, PAD_B, PAD_UP, PAD_A}) h.tap(key, 0);
    CHECK(h.menus.place() == Place::Replays);
    CHECK(h.tap(PAD_A, 0) == Go::Replay && h.replay.has_value() && !preview(h.menus).match);
    CHECK(h.menus.cancel_launch(h.held) == Go::Stay && h.menus.playing() == Go::Replay);
    CHECK(!local.sample(0, Phase::Early, ignored));
    CHECK(!versus(h.menus, Go::Game, h.held, ids, base));
    CHECK(host::menu::local_pad(h.menus, 0, a).buttons == PAD_A);
    CHECK(!host::menu::local_rumble(h.menus, 0, a));
    CHECK(h.finish(Outcome::Tie) == Go::Moved && h.menus.place() == Place::Replays);
    for (uint32_t key : {PAD_B, PAD_DOWN, PAD_DOWN, PAD_A}) h.tap(key, 0);
    h.tap(PAD_A, PAD_A);
    h.tap(PAD_PLUS, 0);
    CHECK(h.tap(PAD_A, 0) == Go::Practice && preview(h.menus).match.has_value());
    CHECK(!versus(h.menus, Go::Game, h.held, ids, base));
    CHECK(h.menus.options().bind_players({}));
    CHECK(h.menus.options().value(0, "a") == 0);
    const auto drill = host::menu::launch_practice(h.menus, Go::Practice, h.held, ids, {Profile::Legacy, true});
    CHECK(drill && drill->settings.remap(0, a).buttons == PAD_B && drill->settings.remap(1, a).buttons == PAD_A);
    CHECK(host::menu::local_pad(h.menus, 0, a).buttons == PAD_B);
    CHECK(host::menu::local_rumble(h.menus, 0, a));
    CHECK(local.sample(4, Phase::Commit, ignored) && ignored.buttons == PAD_B);
}

void alternate_rotation() {
    for (bool reverse : {false, true}) for (bool skip : {false, true}) {
        Host h;
        if (reverse) std::reverse(h.data.list.begin(), h.data.list.end());
        h.setup.friendlies = {Rotation::RoundRobin, skip};
        h.open();
        h.select();
        h.tap(0, PAD_X);
        CHECK(h.frame(PAD_A) == Go::Game);
        const auto first = h.launch();
        CHECK(first && first->stage == (reverse ? 301 : 511) && first->alt_stage == 7);
        if (!first) return;
        // Keep the fighters, advance to the next stage's legal look, then wrap.
        for (int next : {1, 0}) {
            h.frame();
            h.event = h.menus.ended(Outcome::Tie, h.raw);
            if (!skip) {
                CHECK(h.event == Go::Moved && h.menus.place() == Place::Results);
                h.frame(0, PAD_A);
            }
            const auto again = h.launch();
            CHECK(again.has_value());
            if (!again) return;
            auto expected = *first;
            expected.stage = h.data.list[next].id == "arena" ? 511 : 301;
            expected.alt_stage = 0;
            CHECK(bytes(*again) == bytes(expected));
        }
    }
}

void seeded() {
    for (uint32_t seed : {0u, 27u, 123456u}) {
        std::vector<uint8_t> canonical;
        for (int reverse = 0; reverse < 2; ++reverse) {
            Host h;
            if (reverse) std::reverse(h.data.list.begin(), h.data.list.end());
            h.setup.seed = h.base.rng_seed = seed;
            h.setup.alternates = Alternates::Random;
            h.open();
            h.select();
            CHECK(h.renderer.last->stage.state == StagePanel::AnyLook);
            CHECK(!h.renderer.last->match && h.renderer.last->stage.pick.variant.empty());
            // Keep the stores alive. This is an in-process pre-confirm menu
            // snapshot only. Never restore over tag writes or game results.
            const auto saved = h.menus;
            for (int repeat = 0; repeat < 2; ++repeat) {
                if (repeat) h.menus = saved;
                CHECK(h.frame(0, PAD_PLUS) == Go::Game);
                const auto match = h.launch();
                CHECK(match.has_value());
                if (!match || !h.renderer.last->match) return;
                const auto& choice = h.renderer.last->match->stage;
                const auto expected = h.ids.stages.at({choice.stage, choice.variant});
                CHECK(match->stage == expected.stage && match->alt_stage == expected.alternate);
                const auto wire = bytes(*match);
                if (canonical.empty()) canonical = wire;
                CHECK(wire == canonical);
                SessionDescriptor decoded;
                CHECK(mu_net::parse(wire.data(), wire.size(), decoded));
                CHECK(bytes(decoded) == canonical);
                CHECK(!mu_net::parse(wire.data(), wire.size() - 1, decoded));
            }
        }
    }
}
} // namespace

int main() {
    return run_cases("host menu", {{"main menu from device slots through screen layers", main_screen},
        {"two ports, readiness and ID binding", players},
        {"committed models and pictures through rematch", installed_pair},
        {"offline practice seat, settings and stage binding", offline_practice},
        {"checked local files, cancellation and retry", checked_files},
        {"singles preset checks committed teams without changing local play", singles_teams},
        {"P2 disconnect and conflicting inputs", second_port},
        {"both device orders, reconnect deadline and restore", arrival_order},
        {"timestamped reports, timeout and reconnect", reports},
        {"preview caller, rematch and replay isolation", session},
        {"alternate stage through round-robin rematch and skip", alternate_rotation},
        {"unsaved profiles survive guest play and a seat swap", unsaved_tags},
        {"recover and discard selected pages after a failed save", option_discard},
        {"held P2 input through options reopen, reconnect and launch", options_repeat},
        {"controller tag shortcuts, next match and rematch", tag_shortcuts},
        {"persisted options and Vanilla isolation", settings}, {"seeded restore and wire roundtrip", seeded}});
}
