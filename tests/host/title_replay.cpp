// SPDX-License-Identifier: GPL-3.0-or-later
// Four processes share one isolated profile. No title or live controls.
#include "../../host/title_replay.h"
#include "../../runtime/driver/replay_choice.h"
#include <cassert>
#include <cstring>
#include <limits>
#include <set>

namespace content {
static std::string data((1u << 20) + 3, 'x'); // cross a full fingerprint chunk
static bool fail_read = false;
int count() { return 2; }
uint64_t title() { return 123; }
const Node& node(int i) {
    static Node tree[] = {{"",true,1,1,0,0},{"fixture",false,0,0,0,data.size()}};
    return tree[i];
}
bool read(int i, uint64_t pos, void* to, uint32_t bytes) {
    if (fail_read || i != 1 || pos + bytes > data.size()) return false;
    std::memcpy(to, data.data()+pos, bytes);
    return true;
}
} // namespace content

namespace {
using namespace host::title_replay;
constexpr uint64_t length = 211;
constexpr Request save{"replays", nullptr}, watch{nullptr, "replays/replay-000001"};
constexpr Request previous{"replays",nullptr,"previous","must-not-exist"};
constexpr Request recover{"replays",nullptr,nullptr,"recovered"};
constexpr Request restored{nullptr,"recovered/replay-000001"};
constexpr driver::Hashes end{5,6,7,8};
constexpr uint64_t pictures = 197;
const Start start{"fixture-v3", "c++20", "fixture", {1,2,3,4},
                  std::array<unsigned,2>{0,10}, std::array<bool,2>{true,false}};

// The first process changes each seat through the actual option page. Every
// subsequent process must reconstruct the replay's settings from disk.
Start profile(bool edit = false) {
    presentation::FileOptions files("legacy-profile");
    presentation::OptionsMenu menu;
    assert(menu.open(files,{"Left/Tag","Right Tag"}));
    if (edit) {
        presentation::MenuPads input;
        driver::Pads held{{{os::PadKind::GamePad},{os::PadKind::Pro}}};
        auto press = [&](uint32_t left, uint32_t right) {
            held.player[0].buttons = left;
            held.player[1].buttons = right;
            menu.tick(input.read(held));
            held.player[0].buttons = held.player[1].buttons = 0;
            menu.tick(input.read(held));
        };
        menu.tick(input.read(held));
        press(os::PAD_R,os::PAD_R);
        press(os::PAD_RIGHT,os::PAD_DOWN);
        press(0,os::PAD_LEFT);
        press(os::PAD_B,0);
        assert(!menu.save_failed());
    }
    Start result = start;
    for (int p = 0; p < driver::PLAYERS; ++p) {
        (*result.windows)[p] = unsigned(menu.value(p,"buffer").value());
        (*result.manual)[p] = menu.value(p,"manual_landing").value() != 0;
    }
    assert(result.windows == start.windows && result.manual == start.manual);
    return result;
}

os::Options options() {
    os::Options o;
    o.game = "memory";
    o.legacy_profile = true;
    return o;
}

Start landing_scope(Start boot, unsigned tag) {
    boot.manual.reset();
    if (tag==1 || tag==2 || tag==4) boot.manual=start.manual;
    boot.all_aerials=tag==2 || tag==4;
    boot.aerial_window=tag==3 || tag==5;
    boot.calibrated=tag>=4;
    return boot;
}

void landing_tags() {
    auto legacy=landing_scope(start,0);
    std::array<std::string,6> bytes;
    for (unsigned tag=0; tag<bytes.size(); ++tag) {
        auto boot=landing_scope(start,tag);
        bytes[tag]=settings(boot,options(),1);
        assert(!bytes[tag].empty());
        for (unsigned other=0;other<tag;other++) assert(bytes[tag]!=bytes[other]);
        // Absent and neutral keep their historical tag and field widths.
        auto expected=bytes[0].substr(0,bytes[0].size()-8);
        file::number(expected,tag,8);
        if (boot.manual) for (const bool mode : *boot.manual) file::number(expected,mode,8);
        assert(bytes[tag]==expected);
    }
    legacy.calibrated=true;
    assert(settings(legacy,options(),1).empty());
    legacy.calibrated=false;
    legacy.aerial_window=true;
    legacy.manual=start.manual;
    assert(settings(legacy,options(),1).empty());
    legacy.manual.reset();
    legacy.windows.reset();
    assert(settings(legacy,options(),1).empty());
}

void requests() {
    auto o = options();
    assert(save.valid(o, true, false, length));
    assert(watch.valid(o, false, false, length));
    assert(!save.valid(o, false, false, length));
    assert(!watch.valid(o, true, false, length));
    assert(!watch.valid(o, false, true, length));
    assert(!watch.valid(o, false, false, 0));
    assert(!save.valid(o, true, false, file::most_frames + 1));
    assert(!(Request{"a","b"}.valid(o,true,false,length)));
    assert(!(Request{"",nullptr}.valid(o,true,false,length)));
    assert(!(Request{"a",nullptr,"yes"}.valid(o,true,false,length)));
    assert(!(Request{nullptr,"b","auto"}.valid(o,false,false,length)));
    assert(!(Request{nullptr,"b",nullptr,"c"}.valid(o,false,false,length)));
    assert(!(Request{nullptr,nullptr,"previous"}.valid(o,true,false,length)));
    assert(!(Request{"a",nullptr,nullptr,"a"}.valid(o,true,false,length)));
    assert(!(Request{"a",nullptr,nullptr,""}.valid(o,true,false,length)));
    o.legacy_profile = false;
    assert(!save.valid(o, true, false, length) && !watch.valid(o, false, false, length));
    o = options(); o.probe_update_only = true;
    assert(!save.valid(o, true, false, length));
    o = options(); o.partial_archives = "probe";
    assert(!watch.valid(o, false, false, length));
    o = options(); o.game = nullptr;
    assert(!save.valid(o, true, false, length));
}

void check_pads(const driver::Pads& pads, uint64_t frame) {
    const auto& a = pads.player[0];
    const auto& b = pads.player[1];
    assert(a.kind == os::PadKind::GamePad && a.buttons == (frame < 21 ? os::PAD_A : 0u));
    assert(a.left_x == (frame < 21 ? -.87f : 0.f));
    assert(b.kind == os::PadKind::GameCube && b.buttons == (frame < 97 ? 0u : os::PAD_ZR));
    assert(b.right_y == (frame < 97 ? 0.f : .91f));
    assert(b.left_trigger == (frame < 97 ? 0.f : .76f));
}

// Round both live axes and triggers before stepping. Retain a disconnect and
// a keyboard diagonal exactly, including when read back through headless.
driver::Pads sampled(uint64_t f, bool quantized) {
    driver::Pads pads{};
    auto& a = pads.player[0];
    auto& b = pads.player[1];
    a.kind = os::PadKind::Pro;
    a.buttons = f % 2 ? os::PAD_X : os::PAD_PLUS;
    a.left_x = quantized ? .71f : .7071f;
    a.left_y = -a.left_x;
    if (f < 91 || f >= 98) {
        b.kind = os::PadKind::GameCube;
        b.buttons = os::PAD_B | os::PAD_ZR;
        b.right_x = quantized ? -.33f : -.331f;
        b.right_y = quantized ? .42f : .418f;
        b.left_trigger = quantized ? 1.f : .999f;
        b.right_trigger = quantized ? .19f : .194f;
    }
    return pads;
}

void window_pair(bool capture, bool from_script, bool headless, bool mapped = false) {
    Run replay;
    driver::Script empty;
    std::string problem;
    auto o = options();
    if (!from_script) o.start_time = 0x100000002ull;
    auto request = from_script ? watch : capture ? Request{"live"} : Request{nullptr,"live/replay-000001"};
    auto boot = profile();
    if (mapped) {
        assert(!from_script);
        request = capture ? Request{"mapped"} : Request{nullptr,"mapped/replay-000001"};
        boot.jump_buttons[1] = os::PAD_Y;
    }
    assert(replay.start(request,o,boot,length,empty.id,problem));
    assert((empty.id != 0) == from_script);
    unsigned polls = 0;
    const auto input = [&](uint64_t frame, bool quantized) {
        auto pads = sampled(frame,quantized);
        auto& second = pads.player[1];
        if (mapped && second.kind != os::PadKind::None && frame % 3 == 0)
            second.buttons |= os::PAD_Y;
        return pads;
    };
    const auto poll = [&]{ return input(polls++,false); };
    assert(!replay.next_live(1,poll) && !polls);
    if (capture) {
        auto invalid = sampled(0,false);
        invalid.player[1].left_x = std::numeric_limits<float>::quiet_NaN();
        assert(!replay.next_live(0,[&]{ return invalid; }));
    }
    for (uint64_t f = 0; f < length; ++f) {
        const auto pair = headless ? replay.next(f,empty) : replay.next_live(f,poll);
        assert(pair);
        if (from_script) check_pads(*pair,f);
        else {
            const auto expected = input(f,true);
            for (int p = 0; p < driver::PLAYERS; ++p) {
                const auto& a = pair->player[p];
                const auto& b = expected.player[p];
                assert(a.kind == b.kind && a.buttons == b.buttons);
                assert(a.left_x == b.left_x && a.left_y == b.left_y);
                assert(a.right_x == b.right_x && a.right_y == b.right_y);
                assert(a.left_trigger == b.left_trigger && a.right_trigger == b.right_trigger);
            }
        }
    }
    assert(!replay.next_live(length,poll));
    assert(polls == (capture ? length : 0));
    assert(replay.finish(end,pictures));
}

void run(const Request& request, bool correct_end = true, bool automatic = true, bool recovered = false) {
    Run replay;
    std::string problem;
    driver::Script script;
    if (request.record) assert(script.read("input.txt",problem));
    assert(replay.start(request,options(),profile(),length,script.id,problem));
    assert(script.id != 0);
    if (request.record) {
        assert(replay.save_mode().automatic == automatic);
        assert(replay.save_mode().persisted == (!automatic && !request.mode));
        if (automatic) std::ofstream("source-id.txt") << script.id;
    }
    else {
        uint64_t expected = 0;
        assert(!fs::exists("input.txt"));
        assert(std::ifstream("source-id.txt") >> expected);
        assert(script.id == expected);
    }
    assert(!replay.finish(end,pictures));
    assert(!replay.next(1,script));
    for (uint64_t f = 0; f < length; ++f) {
        auto pair = replay.next(f,script);
        assert(pair);
        check_pads(*pair,f);
        assert(!replay.next(f,script));
        if ((f + 1) % 15 == 0) {
            for (uint64_t i = f - 6; i <= f; ++i) check_pads(replay.at(i),i);
        }
    }
    assert(!replay.next(length,script));
    auto state = end;
    if (!correct_end) ++state.heard;
    assert(replay.finish(state,pictures) == correct_end);
    assert(replay.retried() == recovered);
    assert(!replay.finish(state,pictures));
    assert(!replay.start(request,options(),start,length,script.id,problem));
}

void reject(const Start& boot = start, const os::Options& o = options(), uint64_t n = length,
            const Request& request = watch) {
    Run replay;
    std::string problem;
    uint64_t id = 0;
    assert(!replay.start(request,o,boot,n,id,problem));
    assert(id == 0 && !problem.empty());
    assert(!replay.next(0, driver::Script{}));
}

void incompatible() {
    reject(start,options(),length-1);
    auto boot = start; boot.revision = "other";
    reject(boot);
    boot = start; boot.build += " other flags";
    reject(boot);
    boot = start; ++boot.hashes.memory;
    reject(boot);
    boot = start; boot.windows.reset();
    reject(boot);
    boot.jump_buttons[0] = os::PAD_Y;
    assert(settings(boot,options(),1).empty());
    boot = start;
    const auto original = settings(boot,options(),1);
    assert(!original.empty());
    boot.jump_buttons[0] = os::PAD_Y;
    const auto first = settings(boot,options(),1);
    assert(first.size() == original.size()+16);
    reject(boot);
    boot.jump_buttons = {os::PAD_X, os::PAD_Y};
    const auto second = settings(boot,options(),1);
    assert(second != first && second.size() == first.size());
    reject(boot);
    boot.jump_buttons[0] = os::PAD_Y;
    reject(boot);
    boot.jump_buttons[1] = os::PAD_X | os::PAD_Y;
    assert(settings(boot,options(),1).empty());
    boot = start; (*boot.manual)[1] = true;
    reject(boot);
    boot = start; boot.all_aerials = true;
    assert(!settings(boot,options(),1).empty());
    reject(boot);
    boot.manual.reset();
    assert(settings(boot,options(),1).empty());
    auto o = options(); ++o.start_time;
    reject(start,o);
    o = options(); o.legacy_auto_landing = true;
    reject(start,o);
    o = options(); o.legacy_dash = "missing-parameters";
    reject(start,o);
    o = options(); o.legacy_run = true;
    assert(settings(start,o,1).empty());
    o.legacy_dash = "run-parameters";
    const std::string consumed = "one identical private table\r\n";
    const std::string replacement = "two identical private table\r\n";
    assert(consumed.size() == replacement.size());
    std::ofstream(o.legacy_dash,std::ios::binary) << consumed;
    assert(settings(start,o,1).empty()); // a path alone cannot identify the boot
    auto imported = start;
    imported.movement(consumed);
    assert(settings(imported,options(),1).empty()); // stale identity in a stock boot
    const auto with_run = settings(imported,o,1);
    assert(!with_run.empty());
    o.legacy_run = false;
    const auto without_run = settings(imported,o,1);
    assert(with_run.size() == without_run.size() && with_run != without_run);
    // The old fingerprint occupied one eight-byte slot immediately after
    // the movement tag, before this fixture's six window/manual values.
    auto compatible = original;
    std::string legacy;
    file::number(legacy,1,8);
    file::number(legacy,file::sum(consumed,consumed.size()),8);
    compatible.replace(compatible.size()-7*8,8,legacy);
    assert(without_run == compatible);
    auto gravity = o;
    gravity.legacy_gravity = true;
    auto tagged = [&](unsigned bits) {
        auto expected = original;
        std::string fields;
        file::number(fields, bits, 8);
        file::number(fields, file::sum(consumed,consumed.size()), 8);
        expected.replace(expected.size()-7*8,8,fields);
        return expected;
    };
    const auto vertical = settings(imported,gravity,1);
    assert(vertical == tagged(1 | 64 | 256));
    assert(vertical != tagged(1 | 64)); // pre-calibration recording
    std::ofstream(o.legacy_dash,std::ios::binary) << replacement;
    assert(settings(imported,o,1) == without_run);
    auto next_boot = start;
    next_boot.movement(replacement);
    assert(settings(next_boot,o,1) != without_run);
    next_boot.movement(consumed);
    assert(settings(next_boot,o,1) == without_run);
    next_boot.movement("");
    assert(settings(next_boot,o,1).empty());
    next_boot.movement(std::string(65536,'x'));
    assert(settings(next_boot,o,1).empty());
    o.legacy_run = o.legacy_jump_startup = true;
    assert(with_run != settings(imported,o,1));
    std::array<std::string,256> movement_ids;
    std::set<std::string> combinations;
    for (unsigned mask = 0; mask < movement_ids.size(); ++mask) {
        o = options();
        o.legacy_jump_startup = mask & 1;
        o.legacy_run = mask & 2;
        o.legacy_walk = mask & 4;
        o.legacy_traction = mask & 8;
        o.legacy_air_drift = mask & 16;
        o.legacy_fall_speed = mask & 32;
        o.legacy_gravity = mask & 64;
        o.legacy_jump_momentum = mask & 128;
        if (mask) assert(settings(start,o,1).empty());
        o.legacy_dash = "run-parameters";
        movement_ids[mask] = settings(imported,o,1);
        assert(movement_ids[mask].size() == without_run.size());
        for (unsigned previous = 0; previous < mask; ++previous)
            assert(movement_ids[mask] != movement_ids[previous]);
        // Every movement set must remain distinct across all four jump-button
        // pairs, all seat modes and both stock/automatic table choices. The
        // settings must still bind the original bytes consumed before replacement.
        for (unsigned tag=0; tag<6; ++tag) {
            auto scoped = landing_scope(imported,tag);
            auto rules = o;
            const unsigned modes = scoped.manual ? 4 : 2;
            for (unsigned mode=0; mode<modes; ++mode) {
                if (scoped.manual) *scoped.manual = {bool(mode & 1),bool(mode & 2)};
                else rules.legacy_auto_landing = bool(mode);
                for (unsigned pair=0; pair<4; ++pair) {
                    scoped.jump_buttons = {pair & 1 ? os::PAD_Y : os::PAD_X,
                                           pair & 2 ? os::PAD_Y : os::PAD_X};
                    const auto id = settings(scoped,rules,1);
                    assert(!id.empty() && combinations.insert(id).second);
                    auto changed = scoped;
                    changed.movement(replacement);
                    assert(id != settings(changed,rules,1));
                }
            }
        }
    }
    // Three seat-based tags and three tags with a stock or automatic table.
    assert(combinations.size() == movement_ids.size() * 4 * (3*4 + 3*2));
    assert(movement_ids[0] == without_run && movement_ids[2] == with_run);
    content::data.back() = 'z';
    reject();
    content::data.back() = 'x';
    content::fail_read = true;
    reject();
    content::fail_read = false;
    modes::ReplayDirectory dir("replays");
    assert(dir.names().size() == 2);
    auto bytes = dir.read("replay-000001");
    assert(bytes);
    bytes->back() ^= 1;
    modes::ReplayDirectory damaged("damaged");
    assert(damaged.write("replay-000003",*bytes));
    reject(start,options(),length,{nullptr,"damaged/replay-000003"});
}

void unavailable() {
    Run blocked;
    std::ofstream("blocked") << "original";
    driver::Script script;
    std::string problem;
    assert(script.read("input.txt",problem));
    assert(blocked.start({"blocked",nullptr},options(),start,2,script.id,problem));
    assert(blocked.next(0,script) && blocked.next(1,script));
    assert(!blocked.finish(end,pictures));
    std::string result;
    assert(std::ifstream("blocked") >> result && result == "original");
    // A full name space is not a failed disk write and cannot opt into
    // fallback. Corrupt settings likewise fail without redirection.
    modes::ReplayDirectory full("full");
    assert(full.write("replay-999999999999999999","used"));
    Run overflow;
    assert(overflow.start({"full",nullptr,nullptr,"must-not-exist"},options(),start,1,script.id,problem));
    assert(overflow.next(0,script));
    assert(!overflow.finish(end,pictures) && !overflow.retried());
    std::ofstream("full/.legacy-save-mode") << "invalid";
    reject(start,options(),1,{"full",nullptr,nullptr,"must-not-exist"});
    assert(!fs::exists("must-not-exist"));
}

void replay_choice() {
    using Choice = play::ReplayChoice;
    using Result = Choice::Result;
    using Time = play::InputTiming::Time;
    constexpr auto x = os::PAD_X, b = os::PAD_B;
    Choice prompt(Time{});
    auto tick = [&](uint32_t one, uint32_t two, bool focus = true, bool keyboard = false, bool fresh = true, unsigned port = 0) {
        driver::Pads pads{{{os::PadKind::Pro,one},{os::PadKind::GameCube,two}}};
        play::InputTiming::Frame reads;
        if (fresh) {
            reads.reads[0] = play::InputTiming::Read{Time{},keyboard,false,port};
            reads.reads[1] = play::InputTiming::Read{Time{},false,true};
        }
        return prompt.tick(Time{},focus,pads,reads);
    };
    // No accidental write from the last attack, a held button after focus
    // returns, a keyboard fallback, stale samples or conflicting decisions.
    assert(tick(x,0) == Result::Wait && tick(x,0) == Result::Wait);
    assert(tick(0,0) == Result::Wait);
    assert(tick(0,x,false) == Result::Wait && tick(0,x) == Result::Wait);
    assert(tick(0,0) == Result::Wait && tick(x,b) == Result::Wait);
    assert(tick(0,0) == Result::Wait && tick(x,0,true,true) == Result::Wait);
    assert(tick(0,0) == Result::Wait && tick(x,0,true,false,false) == Result::Wait);
    assert(prompt.tick(Time{},true,{}, {}) == Result::Wait);
    assert(tick(0,x) == Result::Wait && tick(0,0) == Result::Wait);
    assert(tick(0,x) == Result::Save && tick(b,0) == Result::Save);
    prompt = Choice(Time{});
    assert(tick(0,0,true,true) == Result::Wait && tick(b,0,true,true) == Result::Discard);
    prompt = Choice(Time{});
    assert(tick(0,0) == Result::Wait && prompt.tick(Time{}+Choice::limit,true,{}, {}) == Result::Interrupted);

    prompt = Choice(Time{});
    assert(prompt.remaining(Time{}) == 45 && prompt.remaining(Time{}+Choice::limit) == 0);
    assert(prompt.remaining(Time{}+std::chrono::milliseconds(44999)) == 1);
    assert(tick(0,0) == Result::Wait);
    assert(tick(x,0,true,false,true,2) == Result::Wait);  // Different port, same pad type.
    assert(tick(0,0,true,false,true,2) == Result::Wait);
    assert(tick(x,0,true,false,true,2) == Result::Save);
    // A buffered press sampled before the decision screen must never save.
    prompt = Choice(Time{} + std::chrono::milliseconds(1));
    driver::Pads current{};
    current.player[0].kind = os::PadKind::Pro;
    play::InputTiming::Frame sample;
    const auto now = Time{} + std::chrono::milliseconds(2);
    sample.reads[0] = play::InputTiming::Read{now,false};
    assert(prompt.tick(now,true,current,sample) == Result::Wait);
    current.player[0].buttons = x;
    sample.reads[0] = play::InputTiming::Read{Time{},false};
    assert(prompt.tick(now,true,current,sample) == Result::Wait);

    // Same bounded capture, settings and explicit X save as the actual player.
    // Menu input cannot add a tick to the replay.
    const auto reference = modes::ReplayDirectory("live").read("replay-000001");
    assert(reference);
    for (bool save_it : {false,true}) {
        const char* folder = save_it ? "prompt-save" : "prompt-discard";
        const Request request{folder,nullptr,"previous"};
        auto o = options();
        o.start_time = 0x100000002ull;
        Run capture;
        uint64_t id = 0;
        std::string problem;
        assert(capture.start(request,o,profile(),length,id,problem) && !capture.save_mode().automatic);
        for (uint64_t f=0; f<length; ++f)
            assert(capture.next_live(f,[&]{ return sampled(f,false); }));
        modes::ReplayDirectory saved(folder);
        assert(saved.names().empty());
        prompt = Choice(Time{});
        assert(tick(x,0) == Result::Wait && tick(0,0) == Result::Wait);
        auto choice = tick(0,save_it ? x : b);
        assert(choice == (save_it ? Result::Save : Result::Discard));
        if (choice == Result::Save) assert(capture.finish(end,pictures));
        assert(saved.names().size() == size_t(save_it));
        if (save_it) assert(saved.read("replay-000001") == reference);
    }
}

// The presentation layer must also be able to load the recovered file,
// save it with X when autosave is off and select it with A for playback.
void menu_previous() {
    modes::ReplayDirectory recovered("recovered"), out("chosen");
    const auto bytes = recovered.read("replay-000001");
    assert(bytes);
    auto game = file::read(*bytes);
    assert(game);
    presentation::Replays menu;
    assert(menu.open(out,start.revision,false));
    assert(menu.finished(*game) == presentation::Kept::Memory && out.names().empty());
    presentation::MenuPads input;
    driver::Pads held{{{os::PadKind::GamePad},{os::PadKind::Pro}}};
    auto tap = [&](uint32_t button) {
        held.player[1].buttons = button;
        const auto result = menu.tick(input.read(held));
        held.player[1].buttons = 0;
        menu.tick(input.read(held));
        return result;
    };
    menu.tick(input.read(held));
    assert(tap(os::PAD_X) == presentation::Event::Preview);
    assert(tap(os::PAD_X) == presentation::Event::None);
    assert(out.names().size() == 1 && out.read("replay-000001") == bytes);
    assert(tap(os::PAD_A) == presentation::Event::Confirm);
    assert(menu.pick() && file::write(*menu.pick()) == *bytes);
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    landing_tags();
    requests();
    const std::string phase(argv[1]);
    if (phase == "record") {
        assert(!std::filesystem::exists("replays"));
        profile(true);
        unavailable();
        run(save);
        window_pair(true,false,false);
        window_pair(true,false,false,true);
        replay_choice();
    } else if (phase == "previous") {
        run(previous,true,false);
    } else if (phase == "recover") {
        run(recover,true,false,true);
    } else {
        assert(phase == "play");
        menu_previous();
        window_pair(false,false,true);
        window_pair(false,false,false);
        window_pair(false,false,true,true);
        window_pair(false,false,false,true);
        auto same_time = options();
        same_time.start_time = 0x100000002ull;
        reject(start,same_time,length,{nullptr,"mapped/replay-000001"});
        window_pair(false,true,false);
        reject(start,options(),length,{nullptr,"live/replay-000001"}); // missing initial time
        run(restored);
        run(watch);
        run(watch,false);
        incompatible();
    }
}
