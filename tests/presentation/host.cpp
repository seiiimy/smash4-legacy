// SPDX-License-Identifier: GPL-3.0-or-later
// Menus on real files: settings and tag outfits over a restart, the outfit list, and both players on the screen.
#include "../../game/presentation/fighter_screen.h"
#include "../../game/presentation/host_files.h"
#include "../../game/presentation/menus.h"
#include "cases.h"
#include <random>
#include <stdexcept>

using namespace presentation;
using namespace os;
namespace {
namespace fs = std::filesystem;
struct Other final : StageCatalog, ReplayStore {
    std::vector<Stage> stages() override {
        const auto one = [](const char* n) { return Field{n, 1}; };
        const Geometry g{{one("floor")}, {one("ledge")}, {one("1x"), one("1y"), one("2x"), one("2y")},
                         {one("box")}, {one("l"), one("r"), one("t"), one("b")}};
        return {{"arena", "picture", g, {}}};
    }
    std::vector<std::string> names() override { return {}; }
    std::optional<std::string> read(const std::string&) override { return {}; }
    bool write(const std::string&, const std::string&) override { return true; }
};
struct Folder {
    fs::path path = fs::temp_directory_path() / ("s4-host-" + std::to_string(std::random_device{}()));
    fs::path profile = path / "legacy", list = path / "outfits.txt";
    Folder() {
        if (!fs::create_directory(path)) throw std::runtime_error("test directory already exists");
        std::string text = "s4-outfits-1\n";
        for (const std::string who : {"Fx\tFox", "Fc\tFalco", "sonic\tSonic"}) for (int i = 0; i < 10; ++i) {
            const auto slot = "c0" + std::to_string(i);
            text += who + "\t" + slot + "\n";
            for (const char* name : {"costume.zip", "portrait.zip", "stock.nut"})
                CHECK(files::write(path / "review/fighters" / who.substr(0, who.find('\t')) / slot / name, "made up"));
        }
        CHECK(files::write(list, text));
    }
    ~Folder() { fs::remove_all(path); }
};
// One start of the program.
struct Run {
    FileCatalog fighters;
    FileOptions options;
    Other other;
    Menus menus;
    driver::Pads held{{{PadKind::GameCube}, {PadKind::Pro}}};
    bool opened;

    explicit Run(const Folder& f, std::array<std::string, PORTS> names = {"a/b", "con"}, Profile profile = Profile::Legacy)
        : fighters(f.list, f.profile), options(f.profile) {
        SessionSetup s;
        s.build = "build 1";
        s.friendlies.rotation = Rotation::Same;
        s.names = names;
        s.profile = profile;
        opened = menus.open({fighters, other, options, other}, s);
        menus.frame(held);
    }
    void tap(uint32_t one, uint32_t two) {
        held.player[0].buttons = one; held.player[1].buttons = two;
        menus.frame(held);
        held.player[0].buttons = held.player[1].buttons = 0;
        menus.frame(held);
    }
    void to_fighters() { tap(PAD_A, 0); tap(PAD_A, 0); CHECK(menus.place() == Place::Fighters); }
    std::vector<Sprite> screen() {
        return fighter_screen(menus.fighters(), fighters.fighters(), [&](const std::string& id) { return fighters.name(id); });
    }
};
const Sprite* find(const std::vector<Sprite>& all, Sprite::Kind kind, const std::string& id, int port) {
    for (const auto& s : all) if (s.kind == kind && s.id == id && s.port == port) return &s;
    return nullptr;
}

void restart() {
    Folder f;
    {
        Run run(f);
        CHECK(run.opened);
        run.to_fighters();
        run.tap(0, PAD_RIGHT);                          // off player one's fighter, or they would not share outfits
        run.tap(PAD_X, PAD_R);
        run.tap(PAD_X, 0);
        run.tap(PAD_A, PAD_A);
        CHECK(run.menus.game().players[0].preview.id == "c02" && run.menus.game().players[1].preview.id == "c02");
        CHECK(!run.fighters.failed);
        run.tap(PAD_B, 0);
        run.tap(PAD_B, 0);                              // back to the main menu, then options
        run.tap(PAD_DOWN, 0);
        run.tap(PAD_DOWN, 0);
        run.tap(PAD_A, 0);
        CHECK(run.menus.place() == Place::Options);
        run.tap(PAD_R, PAD_R);
        run.tap(PAD_RIGHT, PAD_DOWN);
        run.tap(0, PAD_RIGHT);
        run.tap(PAD_B, 0);
    }
    CHECK(fs::exists(f.profile / "options" / files::safe("a/b")) && fs::exists(f.profile / "tags" / files::safe("con")));
    for (const auto& file : fs::recursive_directory_iterator(f.profile)) CHECK(file.path().extension() != ".new");
    Run again(f);
    CHECK(again.menus.options().value(0, "manual_landing") == 1 && again.menus.options().value(1, "manual_landing") == 0);
    CHECK(again.menus.options().value(0, "buffer") == 0 && again.menus.options().value(1, "buffer") == 1);
    CHECK(again.menus.fighters().view(0).focus == "Fx" && again.menus.fighters().view(0).preview.id == "c02");
    again.to_fighters();
    again.tap(0, PAD_RIGHT);
    CHECK(again.menus.fighters().view(1).focus == "Fc" && again.menus.fighters().view(1).preview.id == "c02");
    // Settings follow the tag to the other port, and a guest has none.
    Run swapped(f, {"con", ""});
    CHECK(swapped.menus.options().value(0, "buffer") == 1 && swapped.menus.options().value(1, "manual_landing") == 0);
    CHECK(swapped.menus.fighters().view(1).preview.id != "c02");
}

void single_tag_claim() {
    for (int owner : {0, 1}) {
        Folder f;
        std::array<std::string, PORTS> names{};
        names[owner] = "Solo";
        const auto enter = [](Run& run) {
            for (uint32_t key : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) run.tap(key, 0);
            CHECK(run.menus.place() == Place::Options);
        };
        {
            Run save(f, names);
            enter(save);
            for (uint32_t key : {PAD_RIGHT, PAD_R, PAD_RIGHT, PAD_DOWN, PAD_RIGHT, PAD_B})
                save.tap(owner ? 0 : key, owner ? key : 0);
            CHECK(save.menus.place() == Place::Main && !save.menus.options().save_failed());
        }
        Run run(f, names);
        enter(run);
        const auto verify = [&](int holder) {
            for (int seat : {0, 1}) {
                const bool named = seat == holder;
                CHECK(run.menus.fighters().tags()[seat] == (named ? "Solo" : ""));
                for (const char* id : {"a", "manual_landing", "buffer"})
                    CHECK(run.menus.options().value(seat, id) == int(named));
                auto pad = run.held.player[seat];
                pad.buttons = PAD_A;
                CHECK(run.menus.options().remap(seat, pad).buttons == (named ? PAD_B : PAD_A));
            }
        };
        const auto change = [&](int seat) { run.tap(seat ? 0u : uint32_t(PAD_PLUS), seat ? uint32_t(PAD_PLUS) : 0u); };
        verify(owner);
        change(owner);
        verify(-1);
        run.tap(PAD_PLUS, PAD_PLUS);
        verify(-1);
        for (int seat : {1 - owner, owner}) {
            change(seat);
            verify(seat);
            change(seat);
            verify(-1);
        }
    }
}

void mirror_tag_swap() {
    Folder f;
    {
        Run first(f);
        first.to_fighters();
        CHECK(first.menus.fighters().choose(0, "Fx", "c02"));
        CHECK(first.menus.fighters().choose(1, "Fx", "c04"));
        first.tap(PAD_A, PAD_A);
        CHECK(!first.fighters.failed);
        first.tap(PAD_B, PAD_B);
        first.tap(PAD_B, PAD_B);
        first.tap(PAD_DOWN, 0);
        first.tap(PAD_DOWN, 0);
        first.tap(PAD_A, 0);
        first.tap(PAD_R, 0);
        first.tap(PAD_RIGHT, 0);
        first.tap(PAD_B, 0);
    }
    for (int guest : {0, 1}) {
        Run run(f);
        for (uint32_t key : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) run.tap(key, 0);
        CHECK(run.menus.place() == Place::Options);
        // Each saved outfit initially occupies the slot the other tag needs.
        const auto swap = [&](int port) { run.tap(port ? 0u : uint32_t(PAD_PLUS), port ? uint32_t(PAD_PLUS) : 0u); };
        swap(guest);
        swap(1-guest);
        swap(guest);
        for (uint32_t key : {PAD_B, PAD_UP, PAD_UP, PAD_A}) run.tap(key, 0);
        CHECK(run.menus.place() == Place::Fighters);
        run.tap(PAD_A, PAD_A);
        run.tap(PAD_PLUS, 0);
        run.tap(PAD_A, 0);
        const auto verify = [&] {
            CHECK(run.menus.playing() == Go::Game);
            const auto p = run.menus.game().players;
            CHECK(p[0].tag == "con" && p[0].preview.id == "c04");
            CHECK(p[1].tag == "a/b" && p[1].preview.id == "c02");
            mu_net::SessionDescriptor d;
            CHECK(run.menus.options().apply(d) && d.manual_l_cancel == 2);
        };
        verify();
        run.held.player[1] = {};
        CHECK(run.menus.ended(Outcome::Tie, run.held) == Go::Moved);
        run.tap(PAD_A, 0);
        CHECK(run.menus.place() == Place::Results);
        run.held.player[1] = {PadKind::Pro};
        run.tap(0, PAD_A);
        CHECK(run.menus.place() == Place::Results);
        run.tap(0, PAD_A);
        verify();
        CHECK(run.fighters.saved("con", "Fx") == "c04" && run.fighters.saved("a/b", "Fx") == "c02");
    }
}

void vanilla() {
    Folder f;
    Run run(f, {"a/b", "con"}, Profile::Vanilla);
    CHECK(run.fighters.installed().empty() && run.fighters.findings().empty() && !run.fighters.resolve("Fx/c00/stock"));    // not even read
    CHECK(run.opened && run.menus.place() == Place::Closed && run.screen().empty());
    run.tap(PAD_A, PAD_X);
    CHECK(!fs::exists(f.profile));                      // nothing was made
}

void damaged_and_missing() {
    Folder f;
    const auto good = files::read(f.list);
    for (const std::string text : {"", "s4-outfits-2\nFx\tFox\tc00\n", "s4-outfits-1\nFx\tFox\n", "s4-outfits-1\nFx\t\tc00\n", "s4-outfits-1\n\n",
                                   "s4-outfits-1\nFx\tFox\tc00\tmore\n"}) {
        CHECK(files::write(f.list, text));
        CHECK(!Run(f).opened);
    }
    CHECK(files::write(f.list, good));
    fs::remove(f.path / "review/fighters/Fx/c01/stock.nut");
    Run run(f);
    CHECK(run.opened);
    run.to_fighters();
    run.tap(0, PAD_RIGHT);
    run.tap(PAD_X, 0);
    CHECK(run.menus.fighters().view(0).preview.id == "c02");    // the one without a stock is passed over
    FileCatalog catalog(f.list, f.profile);
    for (const std::string row : {"../Fx\tFox\tc00", "Fx\tFox\t..", "C:\\Fx\tFox\tc00", "Fx\tFox\t/slot"}) {
        CHECK(files::write(f.list, "s4-outfits-1\nFx\tFox\tc00\n" + row + "\n"));
        CHECK(catalog.fighters().empty() && catalog.name("Fx") == "Fx");
    }
    catalog.save("t", "Fx", "c03");
    catalog.save("t", "Fc", "c04");
    catalog.save("t", "Fx", "c00\nFc\tc08");
    CHECK(catalog.failed);
    CHECK(catalog.saved("t", "Fx") == "c03" && catalog.saved("t", "Fc") == "c04" && catalog.saved("T", "Fx").empty());
    CHECK(files::write(f.profile / "tags" / files::safe("t"), "s4-tag-1\nFx\tc03\nFc"));
    CHECK(catalog.saved("t", "Fx").empty());
    CHECK(files::write(f.profile / "tags" / files::safe("t"), "s4-tag-2\nFx\tc03\n") && catalog.saved("t", "Fx").empty());
    std::string long_one = "s4-tag-1\nFx\tc03\n";
    while (long_one.size() <= files::LIMIT) long_one += "Fc\tc04\n";
    CHECK(files::write(f.profile / "tags" / files::safe("t"), long_one) && catalog.saved("t", "Fx").empty());
}

void names_to_show() {
    Folder f;
    const auto path = f.path / "stages.txt";
    CHECK(read_names(path).empty());
    CHECK(files::write(path, "s4-names-1\narena\tThe Arena\nharbor\tL'\xC3\xAEle\n"));
    CHECK((read_names(path) == std::map<std::string, std::string>{{"arena", "The Arena"}, {"harbor", "L'\xC3\xAEle"}}));
    for (const char* text : {"s4-names-2\narena\tA\n", "s4-names-1\narena\n", "s4-names-1\narena\t\n", "s4-names-1\n\tA\n", "s4-names-1\na\tA\tB\n",
                             "s4-names-1\na\tA\na\tB\n"})
        CHECK(files::write(path, text) && read_names(path).empty());
}

void storage_that_fails() {
    Folder f;
    CHECK(files::write(f.profile, "a file where the folder should be"));
    Run run(f);
    run.to_fighters();
    run.tap(0, PAD_RIGHT);
    run.tap(PAD_X, 0);
    run.tap(PAD_A, 0);
    CHECK(run.fighters.failed && run.menus.fighters().view(0).confirmed && run.menus.fighters().view(0).preview.id == "c01");
    CHECK(!run.options.save("a", "text") && run.options.load("a").empty());
    // The old text stays if the new one cannot take its place.
    CHECK(files::write(f.path / "kept.txt", "old") && fs::create_directory(f.path / "kept.txt.new"));
    CHECK(!files::write(f.path / "kept.txt", "new") && files::read(f.path / "kept.txt") == "old");
    CHECK(fs::is_directory(f.path / "kept.txt.new"));
    CHECK(files::write(f.path / "other", "old") && files::write(f.path / "other.new", "not ours"));
    CHECK(!files::write(f.path / "other", "new") && files::read(f.path / "other") == "old");
    CHECK(files::read(f.path / "other.new") == "not ours");
    CHECK(!files::write(f.path / "review", "a file where a full folder is") && !fs::exists(f.path / "review.new"));
    std::error_code error;                              // a full disk, where the system has one to try
    if (fs::exists("/dev/full", error)) {
        fs::remove(f.path / "kept.txt.new");
        fs::create_symlink("/dev/full", f.path / "kept.txt.new");
        CHECK(!files::write(f.path / "kept.txt", "new") && files::read(f.path / "kept.txt") == "old");
    }
}

void discard_page() {
    Folder f;
    {
        Run run(f);
        for (uint32_t key : {PAD_A, PAD_DOWN, PAD_DOWN, PAD_A}) run.tap(key, 0);
        run.tap(PAD_R, PAD_R);
        run.tap(PAD_RIGHT, PAD_DOWN);
        run.tap(0, PAD_RIGHT);
        run.tap(PAD_B, 0);
        const auto saved = run.options.load("a/b");
        CHECK(!saved.empty());
        // Fail only the first player's save. The second player's baseline must advance.
        CHECK(fs::create_directories(run.options.folder / (files::safe("a/b") + ".new")));
        run.tap(PAD_A, 0);
        run.tap(PAD_LEFT, PAD_RIGHT);
        run.tap(PAD_B, 0);
        CHECK(run.menus.options().save_failed() && run.options.load("a/b") == saved);
        run.tap(PAD_A, 0);
        run.tap(0, PAD_RIGHT);
        run.tap(PAD_ZR | PAD_A, PAD_ZR | PAD_A);
        CHECK(!run.menus.options().save_failed());
        run.tap(0, PAD_B);
        CHECK(!run.menus.options().save_failed() && run.options.load("a/b") == saved);
    }
    Run reload(f);
    CHECK(reload.menus.options().value(0, "manual_landing") == 1);
    CHECK(reload.menus.options().value(1, "buffer") == 2);
}

void save_again() {
    // Two tags wait for the disk. Until then they hold for the session, and afterwards nothing older is lost.
    Folder f;
    FileCatalog catalog(f.list, f.profile);
    catalog.save("one", "Fx", "c01");
    fs::rename(f.profile, f.path / "away");
    CHECK(files::write(f.profile, "in the way"));
    catalog.save("one", "Fc", "c02");
    catalog.save("two", "Fx", "c03");
    CHECK(catalog.failed && !catalog.retry() && catalog.failed);
    CHECK(catalog.saved("one", "Fc") == "c02" && catalog.saved("two", "Fx") == "c03" && catalog.saved("two", "Fc").empty());
    fs::remove(f.profile);
    fs::rename(f.path / "away", f.profile);
    CHECK(catalog.saved("one", "Fx") == "c01");             // on the disk, while another fighter of the tag waits
    CHECK(catalog.retry() && !catalog.failed);
    FileCatalog fresh(f.list, f.profile);
    CHECK(fresh.saved("one", "Fx") == "c01" && fresh.saved("one", "Fc") == "c02" && fresh.saved("two", "Fx") == "c03");
    // It is not kept longer than that: what another start saves is seen.
    fresh.save("two", "Fx", "c00");
    CHECK(catalog.saved("two", "Fx") == "c00" && catalog.retry() && fresh.saved("two", "Fx") == "c00");
    // One tag that cannot be saved does not hold up the other.
    CHECK(fs::create_directories(f.profile / "tags" / (files::safe("one") + ".new")));
    catalog.save("one", "Fx", "c04");
    catalog.save("two", "Fx", "c05");
    CHECK(catalog.failed && fresh.saved("one", "Fx") == "c01" && fresh.saved("two", "Fx") == "c05" && catalog.saved("one", "Fx") == "c04");
}

void both_players_on_screen() {
    Folder f;
    Run run(f, {"", "TAG"});
    run.to_fighters();
    const auto portrait = [&](const char* who, const char* slot) {
        return std::string(who) + "/" + slot + "/portrait";     // an ID, never a path
    };
    run.tap(0, PAD_RIGHT);
    run.tap(PAD_X, 0);
    auto s = run.screen();
    const auto* one = find(s, Sprite::Portrait, portrait("Fx", "c01"), 0);
    const auto* two = find(s, Sprite::Portrait, portrait("Fc", "c00"), 1);
    CHECK(one && two && one->x + one->w < two->x && one->y == two->y);
    CHECK(find(s, Sprite::Text, "Fox", 0) && find(s, Sprite::Text, "Falco", 1));
    CHECK(find(s, Sprite::Text, "2 / 10", 0) && find(s, Sprite::Text, "1 / 10", 1));
    CHECK(find(s, Sprite::Text, "PLAYER 1", 0) && find(s, Sprite::Text, "TAG", 1) && !find(s, Sprite::Text, "READY", 1));
    const auto* cursor = find(s, Sprite::Layer, "cell-selected-p2", 1);
    CHECK(cursor && cursor->x == fighter_cell(1, 3).x - 7);
    // Both on one fighter: two portraits, two tokens that do not cover each other.
    run.tap(0, PAD_LEFT);
    run.tap(0, PAD_A);
    s = run.screen();
    const auto *a = find(s, Sprite::Layer, "token-p1", 0), *b = find(s, Sprite::Layer, "token-p2", 1);
    CHECK(a && b && a->x + a->w <= b->x && find(s, Sprite::Text, "READY", 1));
    CHECK(find(s, Sprite::Portrait, portrait("Fx", "c01"), 0) && find(s, Sprite::Portrait, portrait("Fx", "c00"), 1));
    // Without a second controller its panel says so, and nothing of it stays behind.
    run.held.player[1].kind = PadKind::None;
    run.menus.frame(run.held);
    s = run.screen();
    CHECK(find(s, Sprite::Layer, "slot-none-p2", 1) && !find(s, Sprite::Layer, "cell-selected-p2", 1));
    for (const auto& x : s) CHECK(x.port != 1 || x.id == "slot-none-p2");
    for (const auto& x : s) CHECK(x.id.find("cpu") == std::string::npos);
    fs::remove(f.path / "review/fighters/Fx/c01/stock.nut");
    CHECK(run.screen().empty());
    CHECK(files::write(f.list, "s4-outfits-1\nFc\tFalco\tc00\n"));
    CHECK(run.screen().empty());
    fs::remove(f.list);
    CHECK(run.screen().empty());
}

const std::string digest = files::sha256("made up");       // of every file in Folder
// The part records that recolor.py writes, and team colors written by hand. Fox has two reds and one of the others.
std::vector<std::string> records() {
    std::vector<std::string> rows;
    for (const std::string who : {"Fx", "Fc", "sonic"}) for (int i = 0; i < 10; ++i) for (const char* kind : {"model", "select", "stock", "results"}) {
        const auto slot = "c0" + std::to_string(i);
        rows.push_back(who + "\t" + slot + "\t" + kind + "\t" + who + "/" + slot + "\t" + digest);
    }
    return rows;
}
bool put(const fs::path& path, const std::string& first, const std::vector<std::string>& rows, const std::string& end = "\n") {
    std::string text = first + end;
    for (const auto& r : rows) text += r + end;
    return files::write(path, text);
}
const std::vector<std::string> colors = {"Fx\tc01\tred", "Fx\tc04\tred", "Fx\tc02\tblue", "Fx\tc03\tgreen", "Fc\tc05\tred", "sonic\tc06\tblue"};
// Both seats lock a slot and start a game, and both get exactly that slot's files.
void plays(Run& run, int a, int b, Team one = Team::None, Team two = Team::None) {
    const auto id = [](int i) { return "c0" + std::to_string(i); };
    run.tap(PAD_A, PAD_A);
    CHECK(run.menus.fighters().view(0).confirmed && run.menus.fighters().view(1).confirmed);
    run.tap(PAD_PLUS, 0);
    run.tap(PAD_A, 0);
    CHECK(run.menus.playing() == Go::Game);
    const OutfitBinding binding(run.fighters.installed());
    const auto got = binding.bind(run.menus);
    CHECK(got.pair.has_value());
    if (got.pair) for (int i : {0, 1}) {
        const auto& s = got.pair->seat(i);
        const auto at = "Fx/" + id(i ? b : a) + "/";
        CHECK(s.fighter == "Fx" && s.outfit == id(i ? b : a) && s.team == (i ? two : one) && !s.glow);
        CHECK(s.model == at + "costume" && s.select == at + "portrait" && s.results == at + "portrait" && s.stock == at + "stock");
        for (const auto* file : {&s.model, &s.select, &s.stock, &s.results}) CHECK(run.fighters.resolve(*file).has_value());
    }
    run.menus.ended(Outcome::Tie, run.held);
    while (run.menus.place() != Place::Fighters) run.tap(PAD_B, 0);
    run.tap(PAD_B, PAD_B);
}

void file_ids() {
    Folder f;
    const auto root = fs::canonical(f.path);
    FileCatalog catalog(f.list, f.profile);
    CHECK(!catalog.resolve("Fx/c01/stock") && catalog.installed().empty());      // nothing before the list is read
    const auto all = catalog.fighters();
    CHECK(all.size() == 3 && catalog.installed().size() == 30 && catalog.findings().empty());
    for (const auto& x : all) for (const auto& o : x.outfits) {
        const auto folder = root / "review/fighters" / x.id / o.id;
        CHECK(o.complete() && o.color == Team::None);
        CHECK(catalog.resolve(o.costume) == folder / "costume.zip" && catalog.resolve(o.portrait) == folder / "portrait.zip" &&
              catalog.resolve(o.stock) == folder / "stock.nut");
        for (const auto* id : {&o.costume, &o.portrait, &o.stock})
            CHECK(id->find(f.path.filename().string()) == std::string::npos && id->find("review") == std::string::npos &&
                  id->find(':') == std::string::npos && id->find('\\') == std::string::npos && id->front() != '/');
    }
    // Only an ID from the list, never a path.
    for (const auto& id : std::vector<std::string>{"", "Fx", "Fx/c01", "Fx/c10/stock", "../outfits.txt", "Fx/c01/../c02/stock", "Fx/c01/stock.nut",
                                                   (root / "outfits.txt").generic_string()})
        CHECK(!catalog.resolve(id));
    // A file that goes, or is a link by then, is not handed out. Nor is anything of a list that cannot be used any more.
    const auto stock = root / "review/fighters/Fx/c01/stock.nut";
    fs::remove(stock);
    CHECK(!catalog.resolve("Fx/c01/stock") && catalog.resolve("Fx/c01/portrait"));
    std::error_code error;
    fs::create_symlink(root / "outfits.txt", stock, error);
    if (!error) CHECK(!catalog.resolve("Fx/c01/stock") && catalog.fighters()[0].outfits[1].stock.empty());
    // A good row before the bad one leaves nothing behind, in a catalog that was used before or not.
    const std::string good = "s4-outfits-1\nFx\tFox\tc02\n";
    FileCatalog fresh(f.list, f.profile);
    for (auto* c : {&catalog, &fresh}) for (const std::string& text : {good + "Fx\tFox\n", good + "Fx\tFox\tc03\tmore\n", good + "../Fx\tFox\tc03\n", good + "\n",
                                                                      std::string("damaged")}) {
        CHECK(files::write(f.list, good) && c->fighters().size() == 1 && c->installed().size() == 1 && c->resolve("Fx/c02/stock"));
        CHECK(files::write(f.list, text) && c->fighters().empty() && c->installed().empty() && c->name("Fx") == "Fx");
        for (const char* id : {"Fx/c02/costume", "Fx/c02/portrait", "Fx/c02/stock"}) CHECK(!c->resolve(id));
        CHECK(c->findings() == std::vector<std::string>{"outfits.txt is damaged"});
    }
    fs::remove(f.list);
    CHECK(catalog.fighters().empty() && !catalog.resolve("Fx/c02/stock"));
}

void older_folder() {
    // Without the two new lists: everything as before, no team colors, and both seats can start.
    Folder f;
    Run run(f);
    run.to_fighters();
    CHECK(run.fighters.findings().empty());
    CHECK(!run.menus.fighters().set_team(0, Team::Red) && !run.menus.fighters().set_team(1, Team::Blue));
    for (int a = 0; a < 10; ++a) {
        const int b = (a + 1) % 10;
        auto& select = run.menus.fighters();
        CHECK(select.choose(1, "Fc") && select.choose(0, "Fx", "c0" + std::to_string(a)) && select.choose(1, "Fx", "c0" + std::to_string(b)));
        plays(run, a, b);
    }
}

void team_colors() {
    for (const char* end : {"\n", "\r\n"}) {
        Folder f;
        CHECK(put(f.path / "parts.txt", "s4-parts-1", records(), end) && put(f.path / "teams.txt", "s4-teams-1", colors, end));
        Run run(f, {"", ""});
        run.to_fighters();
        auto& select = run.menus.fighters();
        const auto wears = [&](int port, const char* slot) { return select.view(port).focus == "Fx" && select.view(port).preview.id == slot; };
        for (int me : {0, 1}) {
            const auto press = [&](uint32_t b) { run.tap(me ? 0 : b, me ? b : 0); };
            CHECK(select.choose(1 - me, "Fc") && select.choose(me, "Fx", "c00"));
            CHECK(select.set_team(me, Team::Red) && wears(me, "c01"));
            press(PAD_X); CHECK(wears(me, "c04"));
            press(PAD_X); CHECK(wears(me, "c01"));
            press(PAD_R); CHECK(wears(me, "c04"));
            for (const char* other : {"c00", "c02", "c03", "c05"}) CHECK(!select.choose(me, "Fx", other) && wears(me, "c04"));
            CHECK(select.set_team(me, Team::Green) && wears(me, "c03"));
            CHECK(select.set_team(me, Team::None));
        }
        CHECK(select.choose(0, "Fx", "c00") && select.choose(1, "Fx", "c05"));
        CHECK(select.set_team(0, Team::Red) && select.set_team(1, Team::Blue) && wears(0, "c01") && wears(1, "c02"));
        plays(run, 1, 2, Team::Red, Team::Blue);
        CHECK(select.set_team(0, Team::Green) && select.set_team(1, Team::Red) && wears(0, "c03"));
        plays(run, 3, select.view(1).preview.id == "c04" ? 4 : 1, Team::Green, Team::Red);
        // Falco has a red one only, and Sonic a blue one.
        CHECK(select.choose(1, "Fc") && select.view(1).preview.id == "c05" && !select.set_team(1, Team::Blue));
        CHECK(!select.choose(1, "sonic") && select.view(1).focus == "Fc");
    }
    // Missing, unknown, twice and damaged. Only the color is gone, never the outfit.
    const auto color_of = [](const std::vector<std::string>& rows, size_t findings, const std::string& first = "s4-teams-1") {
        Folder f;
        CHECK(put(f.path / "teams.txt", first, rows));
        FileCatalog catalog(f.list, f.profile);
        const auto all = catalog.fighters();
        CHECK(all.size() == 3 && catalog.findings().size() == findings);
        std::string out;
        for (const auto& o : all[0].outfits) { CHECK(o.complete()); out += "-RBG"[int(o.color)]; }
        return out;
    };
    CHECK(color_of(colors, 0) == "-RBGR-----" && color_of({}, 0) == "----------");
    CHECK(color_of({"Fx\tc01\tred", "Fx\tc10\tred", "Fz\tc01\tred"}, 0) == "-R--------");
    CHECK(color_of({"Fx\tc01\tred", "Fx\tc01\tblue", "Fx\tc02\tblue"}, 1) == "--B-------");
    CHECK(color_of({"Fx\tc01\tred", "Fx\tc01\tred", "Fx\tc01\tred"}, 2) == "----------");
    for (const std::string bad : {"Fx\tc02\tpurple", "Fx\tc02\tRed", "Fx\tc02\t", "Fx\tc02", "Fx\tc02\tred\tmore", "../Fx\tc02\tred", "Fx\t..\tred", ""})
        CHECK(color_of({"Fx\tc01\tred", bad}, 1) == "----------");
    CHECK(color_of(colors, 1, "s4-teams-2") == "----------");
}

void part_records() {
    // A slot whose files are not surely its own cannot be picked on either seat. The others can, and start a game.
    const auto edited = [](const std::string& from, const std::vector<std::string>& to) {
        std::vector<std::string> out;
        for (const auto& r : records()) if (r == from) out.insert(out.end(), to.begin(), to.end()); else out.push_back(r);
        return out;
    };
    for (const std::string kind : {"model", "select", "stock", "results"}) {
        const std::string row = "Fx\tc02\t" + kind + "\t", end = "\t" + digest, own = row + "Fx/c02" + end;
        const std::vector<std::vector<std::string>> cases = {{}, {own, own}, {own, row + "Fx/c03" + end}, {row + "Fx/c03" + end}, {row + "Fc/c02" + end}};
        for (size_t i = 0; i < cases.size(); ++i) {
            Folder f;
            CHECK(put(f.path / "parts.txt", "s4-parts-1", edited(own, cases[i])));
            Run run(f);
            CHECK(run.opened);
            run.to_fighters();
            CHECK(run.fighters.findings() == std::vector<std::string>{i < 3 ? "Fx/c02 is not whole" : "Fx/c02 has files of another outfit"});
            const OutfitBinding binding(run.fighters.installed());
            CHECK(binding.check("Fx", "c02") == (i < 3 ? BindError::Missing : BindError::Mixed));
            auto& select = run.menus.fighters();
            CHECK(select.choose(0, "Fc") && select.choose(1, "Fc"));
            for (int me : {0, 1}) {
                CHECK(!select.choose(me, "Fx", "c02") && select.choose(me, "Fx", "c01"));
                run.tap(me ? 0u : uint32_t(PAD_X), me ? uint32_t(PAD_X) : 0u);
                CHECK(select.view(me).preview.id == "c03");
                CHECK(select.choose(me, "Fc"));
            }
            CHECK(select.choose(0, "Fx", "c01") && select.choose(1, "Fx", "c03"));
            plays(run, 1, 3);
        }
    }
    for (const std::string kind : {"select", "results"}) {
        Folder f;
        const auto row = "Fx\tc02\t" + kind + "\tFx/c02\t";
        CHECK(put(f.path / "parts.txt", "s4-parts-1", edited(row + digest, {row + files::sha256("other")})));
        FileCatalog catalog(f.list, f.profile);
        CHECK(!catalog.fighters()[0].outfits[2].complete() && catalog.findings() == std::vector<std::string>{"Fx/c02 is not whole"});
    }
    // A damaged record says nothing about any slot, so nothing opens. A list entry that is there twice costs only itself.
    const auto d = "\t" + digest;
    for (const std::string& bad : std::vector<std::string>{"Fx\tc02\tmodel", "Fx\tc02\tmodel\tFx/c02", "Fx\tc02\tmodel\tFx" + d, "Fx\tc02\tbody\tFx/c02" + d,
            "Fx\tc02\tmodel\tFx/c02/costume" + d, "Fx\tc02\tmodel\t../c02" + d, "Fx\t..\tmodel\tFx/c02" + d, "Fx\tc02\tmodel\tFx/c02" + d + "0",
            "Fx\tc02\tmodel\tFx/c02\t", "Fx\tc02\tmodel\tFx/c02\tX" + digest.substr(1), ""}) {
        Folder f;
        auto rows = records();
        rows.push_back(bad);
        CHECK(put(f.path / "parts.txt", "s4-parts-1", rows) && !Run(f).opened);
        FileCatalog catalog(f.list, f.profile);
        CHECK(catalog.fighters().empty() && catalog.installed().empty() && !catalog.resolve("Fx/c01/stock"));
        const bool mixed = files::split(bad, '\t').size() == 4;     // an older row among the new ones
        CHECK(catalog.findings() == std::vector<std::string>{mixed ? "parts.txt has old and new rows mixed" : "parts.txt is damaged"});
    }
    Folder f;
    CHECK(files::write(f.list, files::read(f.list) + "Fx\tFox\tc04\n"));
    Run run(f);
    CHECK(run.opened && run.fighters.findings() == std::vector<std::string>{"Fx/c04 is listed twice"});
    run.to_fighters();
    for (int me : {0, 1}) CHECK(!run.menus.fighters().choose(me, "Fx", "c04"));
    CHECK(run.menus.fighters().choose(0, "Fx", "c05") && run.menus.fighters().choose(1, "Fx", "c06"));
    plays(run, 5, 6);
}

// A conflicting digest followed by two identical correct rows used to leave just
// one owner and the correct digest. Test both orderings of the shared portrait.
void conflicting_records() {
    Folder f;
    const auto path = f.path / "parts.txt";
    CHECK(put(path, "s4-parts-1", records()));
    Run run(f, {"", ""});
    run.to_fighters();
    // Move both cursors away from Fx before selecting its first two alternates.
    auto& select = run.menus.fighters();
    CHECK(select.choose(0, "Fc") && select.choose(1, "Fc"));
    CHECK(select.choose(0, "Fx", "c01"));
    CHECK(select.choose(1, "Fx", "c02"));
    run.tap(PAD_A, PAD_A);
    run.tap(PAD_PLUS, 0);
    run.tap(PAD_A, 0);
    const auto saved = OutfitBinding(run.fighters.installed()).bind(run.menus);
    CHECK(saved.pair && saved.pair->seat(0).outfit == "c01" && saved.pair->seat(1).outfit == "c02");
    CHECK(saved.pair && run.fighters.load(*saved.pair).files.size() == 6);
    if (!saved.pair) return;
    for (const std::string first : {"select", "results", "model", "stock"}) {
        const std::string second = first == "select" ? "results" : first == "results" ? "select" : first;
        const auto row = [](const std::string& kind) { return "Fx\tc02\t" + kind + "\tFx/c02\t"; };
        std::vector<std::string> rows;
        for (const auto& r : records()) if (!r.starts_with(row(first)) && !r.starts_with(row(second))) rows.push_back(r);
        rows.push_back(row(first) + files::sha256("other"));
        rows.push_back(row(second) + digest);
        rows.push_back(row(second) + digest);
        CHECK(put(path, "s4-parts-1", rows));
        const auto all = run.fighters.fighters();
        CHECK(!all.empty() && all[0].outfits.size() == 10 && !all[0].outfits[2].complete());
        CHECK(run.fighters.findings() == std::vector<std::string>{"Fx/c02 is not whole"});
        const OutfitBinding broken(run.fighters.installed());
        CHECK(broken.check("Fx", "c01") == BindError::None && broken.check("Fx", "c02") == BindError::Missing);
        const auto refused = broken.bind(run.menus);
        CHECK(!refused.pair && refused.port == 1);
        const auto stale = run.fighters.load(*saved.pair);
        CHECK(stale.port == 1 && stale.files.empty());
        // A corrected list can admit the same picks again, including the shared portrait.
        CHECK(put(path, "s4-parts-1", records()));
        run.fighters.fighters();
        CHECK(run.fighters.findings().empty());
        CHECK(OutfitBinding(run.fighters.installed()).bind(run.menus).pair == saved.pair);
        CHECK(run.fighters.load(*saved.pair).files.size() == 6);
    }
}

void digests() {
    const std::pair<size_t, const char*> known[] = {
        {0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {1, "ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb"},
        {55, "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"},
        {56, "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"},
        {63, "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34"},
        {64, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"},
        {65, "635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0"},
        {119, "31eba51c313a5c08226adf18d4a359cfdfd8d2e816b13f4af952f7ea6584dcfb"},
        {120, "2f3d335432c70b580af0e8e1b3674a7c020d683aa5f73aaaedfdc55af904c21c"},
        {1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"}};
    for (const auto& [n, text] : known) CHECK(files::sha256(std::string(n, 'a')) == text);
    CHECK(files::sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    std::string bytes;
    for (int i = 0; i < 256; ++i) bytes += char(i);
    CHECK(files::sha256(bytes) == "40aff2e9d2d8922e47afd4648e6967497158785fbd1da870e7110266bf944880");
}

void part_gone_or_replaced() {
    // Something happens to one file of one seat. The launch stops and names that seat. The other one keeps its pick, its settings
    // and its files, and both play as soon as the first has chosen another outfit.
    enum Harm { Removed, Link, Directory, Empty, OtherSlot, Edited, EditedQuietly };
    const char* const names[] = {"costume.zip", "portrait.zip", "stock.nut"};
    for (bool recorded : {true, false}) for (int me : {0, 1}) for (const std::string name : names)
        for (Harm harm : {Removed, Link, Directory, Empty, OtherSlot, Edited, EditedQuietly}) for (bool before : {true, false}) {
            // An older folder has nothing to tell a file by that was changed before its list was read, or keeps its size and time.
            if (!recorded && ((before && harm >= OtherSlot) || harm == EditedQuietly)) continue;
            Folder f;
            const auto at = [&](const std::string& slot, const std::string& file) { return fs::canonical(f.path) / "review/fighters/Fx" / slot / file; };
            for (const std::string slot : {"c01", "c02", "c03"}) for (const std::string file : names) CHECK(files::write(at(slot, file), slot + file));
            if (recorded) {
                auto rows = records();
                for (auto& row : rows) for (const std::string slot : {"c01", "c02", "c03"}) if (row.starts_with("Fx\t" + slot)) {
                    const auto kind = files::split(row, '\t')[2];
                    row = row.substr(0, row.rfind('\t') + 1) + files::sha256(slot + (kind == "model" ? names[0] : kind == "stock" ? names[2] : names[1]));
                }
                CHECK(put(f.path / "parts.txt", "s4-parts-1", rows));
            }
            const auto path = at(me ? "c02" : "c01", name);
            const auto spoil = [&] {
                const auto time = fs::last_write_time(path);
                if (harm == Edited || harm == EditedQuietly) {
                    auto text = files::read(path);
                    text[0] ^= 1;
                    CHECK(files::write(path, text + (harm == Edited ? "!" : "")));
                } else if (harm == Empty) std::ofstream(path, std::ios::trunc);
                else {
                    fs::remove(path);
                    if (harm == Directory) CHECK(fs::create_directory(path));
                    if (harm == OtherSlot) fs::copy_file(at("c03", name), path);
                    std::error_code error;
                    if (harm == Link) fs::create_symlink(at("c03", name), path, error);
                }
                if (harm == EditedQuietly) fs::last_write_time(path, time);
                if (harm == OtherSlot) fs::last_write_time(path, time + std::chrono::seconds(5));    // not the same tick by chance
            };
            if (before) spoil();
            Run run(f, {"", ""});
            CHECK(run.opened);
            run.to_fighters();
            auto& select = run.menus.fighters();
            CHECK(select.choose(0, "Fc") && select.choose(1, "Fc"));
            const auto mine = me ? "c02" : "c01", other = me ? "c01" : "c02";
            CHECK(select.choose(1 - me, "Fx", other));
            if (before && harm <= Empty) {                  // the list already shows it
                CHECK(!select.choose(me, "Fx", mine) && run.fighters.findings() == std::vector<std::string>{std::string("Fx/") + mine + " is not whole"});
                continue;
            }
            CHECK(select.choose(me, "Fx", mine));
            const OutfitBinding binding(run.fighters.installed());
            const auto start = [&] { run.tap(PAD_PLUS, 0); run.tap(PAD_A, 0); CHECK(run.menus.playing() == Go::Game); return binding.bind(run.menus); };
            run.tap(PAD_A, PAD_A);
            auto looks = start();
            CHECK(looks.pair.has_value());
            if (!looks.pair) continue;
            if (!before) {
                const auto good = run.fighters.load(*looks.pair);
                CHECK(good.port == -1 && good.files.size() == 6 && good.files.at(looks.pair->seat(me).model) == std::string(mine) + names[0]);
                spoil();
            }
            const auto settings = run.menus.match_settings();
            const auto kept = looks.pair->seat(1 - me);
            const auto bad = run.fighters.load(*looks.pair);
            CHECK(bad.port == me && bad.files.empty());
            CHECK(run.menus.match_settings() == settings && binding.bind(run.menus).pair == looks.pair);

            // The host calls the match off. Only the seat it names has to change anything.
            CHECK(run.menus.cancel_launch(run.held) == Go::Moved && run.menus.place() == Place::Fighters);
            CHECK(run.menus.frame(run.held) == Go::Stay); // First post-load sample.
            for (int i : {0, 1}) CHECK(select.view(i).confirmed);
            run.tap(me ? 0u : uint32_t(PAD_B), me ? uint32_t(PAD_B) : 0u);
            CHECK(select.view(1 - me).confirmed && select.choose(me, "Fx", "c03"));
            run.tap(me ? 0u : uint32_t(PAD_A), me ? uint32_t(PAD_A) : 0u);
            looks = start();
            CHECK(looks.pair && looks.pair->seat(1 - me) == kept && run.menus.match_settings() == settings);
            if (!looks.pair) continue;
            const auto now = run.fighters.load(*looks.pair);
            CHECK(now.port == -1 && now.files.size() == 6 && now.files.at(kept.model) == std::string(other) + names[0]);
        }
}

void grid() {
    for (int count : {1, 12, 13, 48, 56, 58, 60}) for (int i = 0; i < count; ++i) {
        const auto c = fighter_cell(i, count);
        CHECK(c.x >= 180 && c.x + c.w <= 1276 && c.y >= 140 && c.y + c.h <= 504);
        for (int j = 0; j < i; ++j) {
            const auto o = fighter_cell(j, count);
            CHECK(c.y != o.y ? c.y - o.y >= c.h : c.x - o.x >= 86);
        }
    }
    CHECK(fighter_cell(0, 57).x == 194 && fighter_cell(56, 57).x == 194 + 1.5f * 86 + 8 * 86);   // as the design has it
}
} // namespace

// run.py starts a fresh process for each step. The fixture recreates
// its catalog, while only the dedicated profile survives the restart.
int restart_step(const std::string& step, const fs::path& profile) {
    Folder f;
    f.profile = profile;
    Run run(f);
    CHECK(run.opened);
    const auto& settings = run.menus.options();
    CHECK(settings.value(0, "manual_landing") == (step == "save" ? 0 : 1));
    CHECK(settings.value(1, "buffer") == (step == "save" ? 0 : 1));
    CHECK(settings.value(0, "buffer") == 0 && settings.value(1, "manual_landing") == 0);
    if (step != "verify") {
        run.tap(PAD_A, 0);
        run.tap(PAD_DOWN, 0);
        run.tap(PAD_DOWN, 0);
        run.tap(PAD_A, 0);
        CHECK(run.menus.place() == Place::Options);
        run.tap(PAD_R, PAD_R);
        run.tap(step == "save" ? PAD_RIGHT : PAD_LEFT, PAD_DOWN);
        run.tap(0, PAD_RIGHT);
        CHECK(settings.value(0, "manual_landing") == (step == "save" ? 1 : 0));
        CHECK(settings.value(1, "buffer") == (step == "save" ? 1 : 2));
        if (step == "save") {
            run.tap(PAD_B, 0);
            CHECK(run.menus.place() == Place::Main);
        }
        // In the discard process, exit while editing without pressing Back.
    }
    std::printf("profile %s, %u checks, %u failures\n", step.c_str(), checks, failures);
    return failures ? 1 : 0;
}

int main(int argc, char** argv) {
    if (argc == 3) {
        const std::string step = argv[1];
        if (step == "save" || step == "discard" || step == "verify") return restart_step(step, argv[2]);
    }
    if (argc != 1) return 2;
    return run_cases("host", {{"settings and tags after a restart", restart}, {"Vanilla makes nothing", vanilla},
        {"one saved tag claimed by either pad", single_tag_claim},
        {"mirror tag swap through restart, reconnect and rematch", mirror_tag_swap},
        {"damaged and missing files", damaged_and_missing}, {"names to show", names_to_show}, {"storage that fails", storage_that_fails},
        {"save again", save_again}, {"discard after partial save", discard_page},
        {"both players on the screen", both_players_on_screen}, {"grid", grid},
        {"file IDs", file_ids}, {"older folder", older_folder}, {"team colors", team_colors}, {"part records", part_records},
        {"conflicting part records stay invalid", conflicting_records},
        {"digests", digests}, {"part gone or replaced before a match", part_gone_or_replaced}});
}
