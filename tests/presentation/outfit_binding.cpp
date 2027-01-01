// SPDX-License-Identifier: GPL-3.0-or-later
// Both locked picks as the game gets them: every slot on both seats, and the same slot for the model and all pictures.
#include "../../game/presentation/outfit_binding.h"
#include "caller.h"
#include "cases.h"
#include <random>
#include <type_traits>

using namespace caller;
using namespace os;
namespace {
using Installed = std::vector<InstalledOutfit>;
constexpr PartKind kinds[] = {PartKind::Model, PartKind::Select, PartKind::Stock, PartKind::Results};
constexpr const char* endings[] = {"-model", "-select", "-hud", "-results"};
constexpr const char* NAMES[] = {"AAA", "BBB"};
const std::string fighters[] = {"alpha", "beta"};
std::string slot(int i) { return "c" + std::to_string(i); }

Installed install(const synthetic::Catalog& catalog) {
    Installed out;
    for (const auto& f : catalog.list) for (const auto& o : f.outfits) {
        InstalledOutfit made{f.id, o, {}};
        for (size_t i = 0; i < PARTS; ++i) made.parts[i] = {f.id, o.id, kinds[i], f.id + "-" + o.id + endings[i]};
        out.push_back(made);
    }
    return out;
}
// Written out from the names alone, so it cannot repeat a mistake of the binding.
BoundOutfit worn(int port, const std::string& fighter, int i, Team team = Team::None, bool glow = false) {
    const auto at = fighter + "-" + slot(i);
    return {port, true, fighter, slot(i), at + "-model", at + "-select", at + "-hud", at + "-results", team, glow};
}
// A whole session on the example host, and the binding as the host would keep it.
struct Table {
    Content content;
    Host host;
    OutfitBinding binding;
    std::optional<OutfitPair> pair;
    explicit Table(SessionSetup s = Host::named()) : host(content, std::move(s)), binding(install(content.fighters)) { CHECK(host.opened); }

    OutfitSelect& select() { return host.menus.fighters(); }
    Go tap(int port, uint32_t b) { return port ? host.tap(0, b) : host.tap(b, 0); }
    void to_fighters(MainEntry entry = MainEntry::Versus) {
        for (int i = 0; i < 8 && host.menus.place() != Place::Main; ++i) tap(0, host.menus.place() == Place::Title ? PAD_A : PAD_B);
        while (host.menus.focus() != entry) tap(0, PAD_DOWN);
        tap(0, PAD_A);
        CHECK(host.menus.place() == Place::Fighters);
    }
    void unlock() { for (int i = 0; i < PORTS; ++i) if (select().view(i).confirmed) tap(i, PAD_B); }
    void lock() { for (int i = 0; i < PORTS; ++i) if (select().view(i).plugged && !select().view(i).confirmed) tap(i, PAD_A); }
    // From locked picks to the game, and what the binding gives for it.
    bool launch(Go want = Go::Game) {
        lock();
        CHECK(binding.bind(host.menus).error == BindError::NoMatch);
        tap(0, PAD_PLUS);
        if (host.menus.place() != Place::Stages || tap(0, PAD_A) != want) return false;
        const auto got = binding.bind(host.menus);
        pair = got.pair;
        CHECK(got.error == BindError::None && got.port == -1 && pair.has_value());
        return pair.has_value();
    }
    // Results show the same pair, and then it is over.
    void leave() {
        CHECK(host.finish(Outcome::PlayerOne) == Go::Moved);
        const auto after = binding.bind(host.menus);
        CHECK(after.pair == pair);
        tap(0, PAD_B);
        CHECK(host.menus.place() == Place::Fighters && !binding.bind(host.menus).pair);
    }
    bool wears(const BoundOutfit& one, const BoundOutfit& two) const { return pair && pair->seat(0) == one && pair->seat(1) == two; }
};

void every_slot() {
    // Each slot of each fighter on each seat: against the other fighter, and against every slot of the same one.
    Table t;
    t.to_fighters();
    for (const auto& one : fighters) for (const auto& two : fighters) for (int i = 0; i < 10; ++i) for (int j = 0; j < 10; ++j) {
        const bool mirror = one == two;
        if (!mirror && i != j) continue;
        t.unlock();
        // Out of each other's way first, so that neither blocks the other.
        CHECK(t.select().choose(0, two == "alpha" ? "beta" : "alpha") && t.select().choose(1, two));
        CHECK(t.select().choose(1, two, slot(j)));
        CHECK(t.select().choose(0, one, slot(i)) == !(mirror && i == j));       // a mirror match never shares
        if (mirror && i == j) continue;
        CHECK(t.launch() && t.wears(worn(0, one, i), worn(1, two, j)));
        t.leave();
    }
}
void cycling() {
    // By pad, before and after locking. What is bound is always the panel that was on the screen.
    Table t;
    t.to_fighters();
    t.tap(1, PAD_RIGHT);
    for (bool locked : {false, true}) for (int me : {0, 1}) {
        int at = 0;
        t.unlock();
        for (int i = 0; i < PORTS; ++i) CHECK(t.select().choose(i, fighters[i], "c0"));
        if (locked) t.lock();
        const auto press = [&](uint32_t b, int by) {
            t.tap(me, b);
            at = (at + by + 10) % 10;
            CHECK(t.launch());
            const auto mine = worn(me, fighters[me], at), other = worn(1 - me, fighters[1 - me], 0);
            CHECK(me ? t.wears(other, mine) : t.wears(mine, other));
            t.leave();
            if (!locked) t.unlock();
        };
        // A quarter of ten is two. An odd step first reaches the odd slots too.
        for (int i = 0; i < 5; ++i) press(PAD_R, 2);
        press(PAD_X, 1);
        for (int i = 0; i < 5; ++i) press(PAD_L, -2);
        for (int i = 0; i < 10; ++i) press(PAD_Y, -1);
    }
}
void teams() {
    constexpr Team all[] = {Team::Red, Team::Blue, Team::Green};
    Table t;
    t.to_fighters();
    // By color: every slot of it, on both seats, also the same one twice. Any other slot cannot be picked.
    for (Team team : all) for (const auto& who : fighters) {
        t.unlock();
        for (int i = 0; i < PORTS; ++i) CHECK(t.select().set_team(i, team) && t.select().choose(i, who));
        for (int i = 0; i < 10; ++i) {
            t.unlock();
            const bool fits = synthetic::colors[i] == team;
            for (int port : {0, 1}) CHECK(t.select().choose(port, who, slot(i)) == fits);
            if (!fits) continue;
            CHECK(t.launch() && t.wears(worn(0, who, i, team), worn(1, who, i, team)));
            t.leave();
        }
    }
    // By glow: every slot in every team, one seat against the other.
    for (Team one : all) for (Team two : all) for (int i = 0; i < 10; ++i) {
        t.unlock();
        CHECK(t.select().set_team(0, one, true) && t.select().set_team(1, two, true));
        CHECK(t.select().choose(0, "alpha", slot(i)) && t.select().choose(1, "alpha", slot((i + 9) % 10)));
        CHECK(t.launch() && t.wears(worn(0, "alpha", i, one, true), worn(1, "alpha", (i + 9) % 10, two, true)));
        t.leave();
    }
    // Changed on locked picks: the color moves the outfit, the glow does not, and leaving the team takes both away.
    t.unlock();
    for (int i = 0; i < PORTS; ++i) CHECK(t.select().set_team(i, Team::None));
    CHECK(t.select().choose(0, "alpha", "c0") && t.select().choose(1, "beta", "c8"));
    t.lock();
    CHECK(t.select().set_team(0, Team::Green) && t.select().set_team(1, Team::Blue, true));
    CHECK(t.launch() && t.wears(worn(0, "alpha", 3, Team::Green), worn(1, "beta", 8, Team::Blue, true)));
    t.leave();
    CHECK(t.select().set_team(0, Team::None) && t.select().set_team(1, Team::None));
    CHECK(t.launch() && t.pair->seat(0).team == Team::None && !t.pair->seat(1).glow && t.pair->seat(1) == worn(1, "beta", 8));
}
void tag_swaps() {
    // Both tags want their own slot of the same fighter, and change seats through guest in either order.
    for (int first : {0, 1}) for (int a = 0; a < 10; ++a) {
        const int b = (a + 3) % 10;
        Table t;
        t.content.fighters.tags = {{{"AAA", "alpha"}, slot(a)}, {{"BBB", "alpha"}, slot(b)}};
        CHECK(t.host.menus.open(t.content.sources(), Host::named()));
        t.host.step();
        t.to_fighters();
        CHECK(t.launch() && t.wears(worn(0, "alpha", a), worn(1, "alpha", b)));
        const auto kept = t.pair;
        // While the game runs the menus can already have the next seats. This match keeps its own.
        const std::string names[] = {"AAA", "BBB"};
        CHECK(t.select().set_tag(first, "") && t.select().set_tag(1 - first, names[first]) && t.select().set_tag(first, names[1 - first]));
        CHECK(t.binding.bind(t.host.menus).pair == kept);
        t.leave();
        CHECK(t.launch() && t.wears(worn(0, "alpha", b), worn(1, "alpha", a)) && t.pair != kept);
        CHECK(t.host.settings->players[0].tag == "BBB" && t.host.settings->players[1].tag == "AAA");
    }
}
void lost_and_back() {
    for (int gone : {0, 1}) {
        auto s = Host::named();
        s.friendlies.rotation = Rotation::Same;
        Table t(s);
        t.to_fighters();
        CHECK(t.select().choose(0, "beta", "c4") && t.select().choose(1, "beta", "c7"));
        t.lock();
        auto& pad = t.host.held.player[gone];
        const auto kind = pad.kind;
        // Every button held on the way back leaves the pick alone, here and on stage select.
        for (bool stages : {false, true}) for (uint32_t b : {PAD_X, PAD_Y, PAD_R, PAD_L, PAD_B, PAD_A, PAD_RIGHT}) {
            if (stages) { t.tap(0, PAD_PLUS); CHECK(t.host.menus.place() == Place::Stages); }
            pad = {PadKind::None, b};
            t.host.step();
            CHECK(t.host.menus.place() == Place::Fighters && t.tap(1 - gone, PAD_PLUS) != Go::Game && !t.binding.bind(t.host.menus).pair);
            pad = {kind, b};
            for (int i = 0; i < 5; ++i) t.host.step();
            pad.buttons = 0;
            t.host.step();
        }
        CHECK(t.launch() && t.wears(worn(0, "beta", 4), worn(1, "beta", 7)));
        // Lost in the match, and still away at the results. The pair stays, and so does the rematch's.
        pad = {};
        CHECK(t.binding.bind(t.host.menus).pair == t.pair);
        CHECK(t.host.finish(Outcome::Tie) == Go::Moved && t.binding.bind(t.host.menus).pair == t.pair);
        pad = {kind, PAD_X};
        t.host.step();
        pad.buttons = 0;
        t.host.step();
        CHECK(t.tap(gone, PAD_A) == Go::Game && t.binding.bind(t.host.menus).pair == t.pair);
    }
}
void practice_and_replays() {
    for (int alone : {0, 1}) {
        Table t;
        t.to_fighters(MainEntry::Practice);
        CHECK(t.select().choose(alone, "beta", "c6"));
        t.lock();
        t.host.held.player[1 - alone] = {};
        t.host.step();
        t.tap(alone, PAD_PLUS);
        CHECK(t.tap(alone, PAD_A) == Go::Practice);
        const auto got = t.binding.bind(t.host.menus);
        BoundOutfit nobody;
        nobody.port = 1 - alone;
        CHECK(got.pair && got.pair->seat(alone) == worn(alone, "beta", 6) && got.pair->seat(1 - alone) == nobody);
    }
    Table t;
    t.to_fighters();
    CHECK(t.launch());
    t.leave();
    t.unlock();
    for (int i = 0; i < 4 && t.host.menus.place() != Place::Main; ++i) t.tap(0, PAD_B);
    t.tap(0, PAD_UP);
    t.tap(0, PAD_A);
    CHECK(t.tap(0, PAD_A) == Go::Replay && t.binding.bind(t.host.menus).error == BindError::NoMatch);
}
void refused_content() {
    const synthetic::Catalog catalog;
    const auto good = install(catalog);
    const auto at = [](const std::string& fighter, int i) { return size_t((fighter == "beta" ? 10 : 0) + i); };
    Matchup game;
    const auto pick = [&](int port, const std::string& who, int i) {
        game.players[size_t(port)] = {who, catalog.list[who == "beta"].outfits[size_t(i)], true, true, NAMES[port]};
    };
    MatchSettings settings;
    for (int i = 0; i < PORTS; ++i) settings.players[size_t(i)].tag = NAMES[i];
    // The bad slot is refused on either seat, and every other slot still works.
    const auto only = [&](const Installed& content, BindError error, std::set<size_t> bad) {
        const OutfitBinding binding(content);
        for (const auto& who : fighters) for (int i = 0; i < 10; ++i) {
            const bool refused = bad.contains(at(who, i));
            CHECK(binding.check(who, slot(i)) == (refused ? error : BindError::None));
            for (int me : {0, 1}) {
                pick(me, who, i);
                pick(1 - me, "beta", 9);
                const auto got = binding.bind(game, settings);
                CHECK(got.pair.has_value() == !refused && got.error == (refused ? error : BindError::None) && got.port == (refused ? me : -1));
            }
        }
    };
    only(good, BindError::None, {});
    for (size_t part = 0; part < PARTS; ++part) for (size_t bad : {size_t(2), size_t(13)}) {
        auto c = good;
        c[bad].parts[part].file.clear();
        only(c, BindError::Missing, {bad});
        c = good; c[bad].parts[part].outfit = "c5"; only(c, BindError::Mixed, {bad});
        c = good; c[bad].parts[part].fighter = "gamma"; only(c, BindError::Mixed, {bad});
        c = good; c[bad].parts[part].kind = kinds[(part + 1) % PARTS]; only(c, BindError::Mixed, {bad});
        // The right label on another slot's file. Nobody can say whose it is, so both are refused.
        c = good; c[bad].parts[part].file = c[4].parts[part].file; only(c, BindError::Mixed, {bad, 4});
        c = good; c[bad].parts[part] = c[4].parts[part]; only(c, BindError::Mixed, {bad, 4});
    }
    auto c = good;
    std::swap(c[2].parts[1], c[2].parts[3]);                // the two portraits of one slot the wrong way round
    only(c, BindError::Mixed, {2});
    // Every file of a slot against every other, over the catalog and the parts. The letters are what each is.
    const auto file = [](InstalledOutfit& o, size_t i) -> std::string& {
        std::string* all[] = {&o.slot.costume, &o.slot.portrait, &o.slot.stock, &o.parts[0].file, &o.parts[1].file, &o.parts[2].file, &o.parts[3].file};
        return *all[i];
    };
    const std::string roles = "BPIBPIP";                    // body, portrait, icon
    for (size_t bad : {size_t(2), size_t(13)}) for (size_t to = 0; to < 7; ++to) for (size_t from = 0; from < 7; ++from) {
        if (to == from) continue;
        c = good;
        file(c[bad], to) = file(c[bad], from);
        if (roles[to] != roles[from]) only(c, BindError::Mixed, {bad});
        else if (to > 2) only(c, BindError::None, {});      // one file can be the model in both, and every portrait
        else CHECK(OutfitBinding(c).check(c[bad].fighter, c[bad].slot.id) == BindError::None);      // here the menus have it too
    }
    c = good;                                               // one bundle for the catalog's portrait and both of the game's
    for (auto& o : c) o.parts[1].file = o.parts[3].file = o.slot.portrait;
    only(c, BindError::None, {});
    c = good; c.push_back(c[2]); only(c, BindError::Mixed, {2});
    c = good; c.erase(c.begin() + 2); only(c, BindError::Unknown, {2});
    c = good; c[2].slot.stock.clear(); only(c, BindError::Missing, {2});
    // The menus and the installed content do not have the same files for a slot.
    for (auto field : {&Outfit::costume, &Outfit::portrait, &Outfit::stock}) {
        const OutfitBinding binding(good);
        pick(0, "alpha", 1);
        pick(1, "alpha", 2);
        game.players[1].preview.*field = catalog.list[0].outfits[3].*field;
        const auto got = binding.bind(game, settings);
        CHECK(!got.pair && got.error == BindError::Mixed && got.port == 1);
    }
}
void refused_picks() {
    const synthetic::Catalog catalog;
    const OutfitBinding binding(install(catalog));
    MatchSettings settings;
    for (int i = 0; i < PORTS; ++i) settings.players[size_t(i)].tag = NAMES[i];
    for (int me : {0, 1}) {
        Matchup good;
        for (size_t i = 0; i < PORTS; ++i) good.players[i] = {"alpha", catalog.list[0].outfits[i + 1], true, true, NAMES[i]};
        const auto refuses = [&](auto edit, BindError error, bool practice = false) {
            auto game = good;
            edit(game.players[size_t(me)]);
            const auto got = binding.bind(game, settings, practice);
            return !got.pair && got.error == error && got.port == me;
        };
        CHECK(binding.bind(good, settings).pair.has_value());
        CHECK(refuses([](View& v) { v.confirmed = false; }, BindError::NotLocked));
        CHECK(refuses([](View& v) { v.confirmed = false; }, BindError::NotLocked, true));
        CHECK(refuses([](View& v) { v.plugged = false; }, BindError::NotLocked));
        CHECK(refuses([&](View& v) { v.tag = NAMES[1 - me]; }, BindError::Tags));
        CHECK(refuses([](View& v) { v.tag.clear(); }, BindError::Tags));
        CHECK(refuses([](View& v) { v.focus = "beta"; }, BindError::Mixed));
        CHECK(refuses([](View& v) { v.focus = "gamma"; }, BindError::Unknown));
        CHECK(refuses([](View& v) { v.preview.id = "c10"; }, BindError::Unknown));
        CHECK(refuses([](View& v) { v.glow = true; }, BindError::Team));
        CHECK(refuses([](View& v) { v.team = Team::Green; }, BindError::Team));
        CHECK(refuses([](View& v) { v.team = Team(4); v.glow = true; }, BindError::Team));
    }
    Matchup empty;
    const auto got = binding.bind(empty, settings, true);
    CHECK(!got.pair && got.error == BindError::NotLocked);
    static_assert(!std::is_default_constructible_v<OutfitPair>);
    static_assert(std::is_same_v<decltype(std::declval<OutfitPair&>().seat(0)), const BoundOutfit&>);
}
void random_play() {
    // Whatever two players press, each game gets the two panels that were on the screen.
    constexpr uint32_t buttons[] = {0, 0, PAD_A, PAD_A, PAD_A, PAD_PLUS, PAD_PLUS, PAD_B, PAD_X, PAD_Y, PAD_L, PAD_R, PAD_LEFT, PAD_RIGHT};
    int games = 0;
    for (unsigned seed = 1; seed <= 8; ++seed) {
        std::mt19937 random(seed);
        Table t;
        const auto any = [&] { return buttons[random() % std::size(buttons)]; };
        for (int i = 0; i < 9000; ++i) {
            if (random() % 40 == 0) t.select().set_team(int(random() % 2), Team(random() % 4), random() % 2);
            if (random() % 40 == 0) { auto& p = t.host.held.player[random() % 2]; p.kind = p.kind == PadKind::None ? PadKind::Pro : PadKind::None; }
            const auto go = t.host.tap(any(), any());
            const auto got = t.binding.bind(t.host.menus);
            if (go == Go::Game || go == Go::Practice) {
                ++games;
                CHECK(got.pair.has_value() && t.host.match.has_value());
                for (int p = 0; got.pair && p < PORTS; ++p) {
                    const auto& shown = t.host.match->players[size_t(p)];
                    const auto& seat = got.pair->seat(p);
                    CHECK(seat.present == (shown.state == PlayerPanel::Ready));
                    if (seat.present) CHECK(seat == worn(p, shown.fighter, shown.outfit.id[1] - '0', shown.team, shown.glow));
                }
            }
            if (t.host.menus.playing() != Go::Stay) t.host.finish(Outcome::Tie);
        }
    }
    CHECK(games > 100);
}
void vanilla() {
    auto s = Host::named();
    s.profile = Profile::Vanilla;
    Table t(s);
    for (uint32_t b = 1; b <= PAD_STICK_R; b <<= 1) for (int port : {0, 1}) CHECK(t.tap(port, b) == Go::Stay);
    const auto got = t.binding.bind(t.host.menus);
    CHECK(!got.pair && got.error == BindError::NoMatch && t.content.all_calls() == 0);
}
} // namespace

int main() {
    return run_cases("outfit binding", {{"every slot on both seats", every_slot}, {"cycling and shoulder jumps", cycling},
        {"team colors and glow", teams}, {"tag swaps", tag_swaps}, {"controller lost and back", lost_and_back},
        {"practice and replays", practice_and_replays}, {"refused content", refused_content}, {"refused picks", refused_picks},
        {"random play", random_play}, {"Vanilla", vanilla}});
}
