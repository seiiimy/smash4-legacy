// SPDX-License-Identifier: GPL-3.0-or-later
// clang++ -std=c++20 -Wall -Wextra -Werror -Iruntime/ppc -ffp-contract=off tests/game/legacy_dash.cpp -o dash
// python -B tests/rollback/parameter_test.py ./dash
// The runner supplies 23 synthetic entries using game/prepare.py.
#include "../../runtime/os/legacy_parameters.h"
#include "../../runtime/os/os.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

// This standalone fixture does not link the recompiler runtime.
namespace ppc {
#include "../../runtime/ppc/ppc_estimates.inc"
}

namespace {
using os::legacy_dash::Rule;
using Bytes = std::vector<uint8_t>;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

// In extractor order, independent of production iteration order. These
// are internal kind IDs. A CSS position would swap several of the owners.
constexpr struct { const char* code; unsigned row; } roster[] = {
    {"Kp",15}, {"Ca",12}, {"Dk",4}, {"Dr",36}, {"Fc",21}, {"Fx",9},
    {"Gn",20}, {"Pr",35}, {"Kb",8}, {"Lk",5}, {"Lg",11}, {"Mr",3},
    {"Ms",18}, {"Mt",51}, {"Gw",19}, {"Ns",13}, {"Pe",14}, {"Pk",10},
    {"Fe",54}, {"Ss",6}, {"Sk",17}, {"Ys",7}, {"Zd",16}
};
static_assert(std::size(roster) == 23);

unsigned field(unsigned row, unsigned col) { return 13 + 1770 * row + 5 * col; }
void word(Bytes& bytes, unsigned pos, uint32_t value) {
    bytes.at(pos) = uint8_t(value >> 24);
    bytes.at(pos+1) = uint8_t(value >> 16);
    bytes.at(pos+2) = uint8_t(value >> 8);
    bytes.at(pos+3) = uint8_t(value);
}
Bytes stock() {
    Bytes b(115063);
    for (unsigned i = 13; i < b.size(); ++i) b[i] = uint8_t(i * 31);
    b[0] = b[1] = 0xff;
    b[8] = 0x20;
    word(b, 9, 65);
    for (unsigned i = 0; i < 65; ++i) {
        b[field(i, 0)] = 5;
        word(b, field(i, 0) + 1, i);
        for (const auto col : {1u,2u,3u,7u,13u,14u,15u,16u,17u,18u,19u,20u,21u,22u,23u,24u,25u,26u,27u}) {
            b[field(i, col)] = 7;
            word(b, field(i, col) + 1, std::bit_cast<uint32_t>(float(col)));
        }
        if (i == 31) word(b, field(i, 14)+1, 0); // allowed only on untouched rows
        word(b, field(i, 17)+1, std::bit_cast<uint32_t>(35.f));
        word(b, field(i, 24)+1, std::bit_cast<uint32_t>(.125f));
        b[field(i, 8)] = 7;
        word(b, field(i, 8) + 1, std::bit_cast<uint32_t>(91.25f));
        for (unsigned col = 9; col <= 11; ++col) {
            b[field(i, col)] = 7;
            word(b, field(i, col) + 1, std::bit_cast<uint32_t>(float(col)));
        }
        b[field(i, 12)] = 5;
        word(b, field(i, 12) + 1, 9); // signed integer frames, unlike prepared float words
        for (unsigned k = 28; k <= 32; ++k) {
            b[field(i, k)] = 7;
            word(b, field(i, k) + 1, std::bit_cast<uint32_t>(float(k)));
        }
    }
    return b;
}

void exercise(const Rule& rule, const Bytes& expected) {
    auto b = stock();
    CHECK(rule.apply(b) && b == expected);
    CHECK(rule.apply(b) && b == expected);
    CHECK(os::auto_landing::shorten(b));
    auto first = stock();
    CHECK(os::auto_landing::shorten(first) && first != stock());
    CHECK(rule.apply(first) && first == b);
}

void combined(const Rule& rule, Bytes expected) {
    os::Options cfg{};
    cfg.legacy_dash = "dash.txt";
    CHECK(!cfg.valid_landing());
    cfg.legacy_profile = true;
    CHECK(!cfg.valid_landing());
    cfg.game = "game";
    CHECK(cfg.valid_landing());
    cfg.partial_archives = "partial";
    CHECK(!cfg.valid_landing());
    cfg.partial_archives = nullptr;
    cfg.legacy_dash = "";
    CHECK(!cfg.valid_landing());

    const auto apply = [](Bytes& b) {
        return os::legacy_parameters::apply(b.data(), b.size(), b.size(), 0xbd18d9fdu,
            [](uint32_t,const uint8_t*,uint32_t) { return 0x9bb67f12u; });
    };
    os::legacy_dash::enabled = true;
    auto b = stock();
    CHECK(!apply(b) && b == stock()); // table not loaded
    os::legacy_dash::active = rule;
    CHECK(apply(b) && b == expected);
    os::auto_landing::enabled = true;
    CHECK(os::auto_landing::shorten(expected));
    b = stock();
    CHECK(apply(b) && b == expected);
    for (auto broken : {field(64,32),field(54,8)}) {
        b = stock();
        b[broken] ^= 1;
        auto before = b;
        CHECK(!apply(b) && b == before);
    }
    os::legacy_dash::active = {};
    os::legacy_dash::enabled = os::auto_landing::enabled = false;
}

void invalid_decode(const Rule& rule) {
    auto reject = [&](Bytes b) {
        const auto before = b;
        CHECK(!rule.apply(b) && b == before);
    };
    for (auto n : {0u, 13u, 115062u, 115064u}) {
        auto b = stock();
        b.resize(n);
        reject(b);
    }
    for (auto i : {0u, 8u, 12u, field(64, 0), field(64, 0)+4, field(64, 8), field(54, 8)}) {
        auto b = stock();
        b[i] ^= 1;
        reject(b);
    }
    for (uint32_t bits : {0u, 0xbf800000u, 0x7fc00001u, 0x7f800000u}) {
        auto b = stock();
        word(b, field(54, 8) + 1, bits);
        reject(b);
    }
}

void reference(Rule& rule, const std::string& src, const Bytes& expected) {
    const auto loaded = rule.loaded_bytes();
    auto reject = [&](const std::string& text) {
        std::istringstream input(text);
        CHECK(!rule.load(input));
        CHECK(rule.loaded_bytes() == loaded);
        auto b = stock();
        CHECK(rule.apply(b) && b == expected);
    };
    reject("");
    reject(src.substr(0, src.find("end\n")));
    reject(src + "extra\n");
    reject(src + std::string(65536, ' '));
    for (const auto& owner : roster) {
        auto data = src;
        const auto start = data.find(std::string("fighter ") + owner.code + "\n");
        CHECK(start != std::string::npos);
        data.replace(start + 8, 2, "XX");
        reject(data);
    }
    auto duplicate = src;
    duplicate.replace(src.find("fighter Dr"), 10, "fighter Mr");
    reject(duplicate);
    const std::string key = "dash_initial_velocity ";
    const auto start = src.rfind(key);
    CHECK(start != std::string::npos);
    const auto pos = start + key.size();
    for (auto value : {"0", "2147483648", "2143289344", "2139095040", "4294967296", "-3229614080", "1.5"}) {
        auto data = src;
        data.replace(pos, data.find('\n', pos) - pos, value);
        reject(data);
    }
    // Reordering the first two tagged records cannot change the owner.
    const auto a = src.find("fighter "), b = src.find("fighter ", a + 1), c = src.find("fighter ", b + 1);
    CHECK(a < b && b < c && c < src.size());
    std::istringstream swapped(src.substr(0,a) + src.substr(b,c-b) + src.substr(a,b-a) + src.substr(c));
    Rule other;
    CHECK(other.load(swapped));
    CHECK(other.loaded_bytes() == swapped.str() && other.loaded_bytes() != loaded);
    exercise(other, expected);
}

void running(const char* path, const std::string& src, const gameplay::Table& local, const Bytes& dash) {
    os::Options cfg{};
    CHECK(!cfg.legacy_run);
    cfg.game = "game";
    cfg.legacy_profile = cfg.legacy_run = true;
    CHECK(!cfg.valid_landing());
    cfg.legacy_dash = path;
    CHECK(cfg.valid_landing());
    cfg.legacy_profile = false;
    CHECK(!cfg.valid_landing());
    cfg.legacy_profile = true;
    cfg.partial_archives = "partial";
    CHECK(!cfg.valid_landing());
    cfg.partial_archives = nullptr;
    cfg.probe_update_only = true;
    CHECK(!cfg.valid_landing());

    auto run = dash;
    for (const auto& owner : roster) {
        const auto* p = local.find(owner.code);
        CHECK(p);
        word(run, field(owner.row, 9)+1, std::bit_cast<uint32_t>(p->dash_accel_mul));
        word(run, field(owner.row,10)+1, std::bit_cast<uint32_t>(p->dash_accel_base));
        word(run, field(owner.row,11)+1, std::bit_cast<uint32_t>(p->dash_max_velocity));
    }
    CHECK(run != dash);
    Rule rule;
    CHECK(rule.load(path, false, true));
    exercise(rule, run);
    combined(rule, run);
    auto all = run;
    for (const auto& owner : roster)
        word(all, field(owner.row,12)+1, uint32_t(local.find(owner.code)->jump_startup_time));
    CHECK(rule.load(path, true, true));
    exercise(rule, all);
    combined(rule, all);

    // A malformed last row must not partially change earlier owners.
    Rule entry;
    CHECK(entry.load(path));
    for (unsigned col : {9u,10u,11u}) {
        for (uint32_t bits : {0u,0xbf800000u,0x7f800000u,0x7fc00000u,0x3f800000u}) {
            auto bytes = stock();
            const auto pos = field(64,col);
            word(bytes,pos+1,bits);
            if (bits == 0x3f800000u) bytes[pos] = 5;
            auto before = bytes;
            if (bits == 0 && col != 11) CHECK(rule.apply(bytes));
            else CHECK(!rule.apply(bytes) && bytes == before);
            CHECK(entry.apply(before));
        }
    }
    auto edit = [](std::string& text, const std::string& key, float value) {
        const auto owner = text.find("fighter Fe\n");
        const auto at = text.find(key+" ",owner);
        CHECK(at != text.npos && at < text.find("fighter ",owner+1));
        const auto pos = at+key.size()+1;
        text.replace(pos,text.find('\n',pos)-pos,std::to_string(std::bit_cast<uint32_t>(value)));
    };
    for (const char* term : {"dash_accel_mul","dash_accel_base"}) {
        auto text = src;
        edit(text,term,0);
        edit(text,"dash_max_velocity",.125f); // allow entry above cap
        std::istringstream input(text);
        CHECK(rule.load(input,false,true));
        auto changed = run;
        const unsigned col = std::string_view(term) == "dash_accel_mul" ? 9 : 10;
        word(changed,field(54,col)+1,0);
        word(changed,field(54,11)+1,std::bit_cast<uint32_t>(.125f));
        exercise(rule,changed);
    }
    CHECK(rule.load(path,true,true));
    for (bool zero_cap : {false,true}) {
        auto text = src;
        if (zero_cap) edit(text,"dash_max_velocity",0);
        else {
            edit(text,"dash_accel_mul",0);
            edit(text,"dash_accel_base",0);
        }
        std::istringstream invalid(text);
        CHECK(!rule.load(invalid,true,true));
        exercise(rule,all); // failed load kept the previous selection
    }
    CHECK(rule.load(path));
    exercise(rule,dash);
}

void vertical_rounding() {
    using namespace os::legacy_dash::vertical;
    // Synthetic binary32 cases. Expected launches in center, lower, upper order.
    constexpr struct {
        float gravity, target;
        uint32_t center, speeds[3], chosen;
    } cases[] = {
        {3.f/128, 2.f, 0x42acac2b, {0x40000000,0x40000000,0x40000000}, 0x42acac2b},
        {10.f/128, 2.4375f, 0x421d039a, {0x401c0001,0x401c0000,0x401c0001}, 0x421d0399},
        {17.f/128, 1.4375f, 0x41083c78, {0x3fb7ffff,0x3fb7ffff,0x3fb80000}, 0x41083c79},
        {25.f/128, 1.6875f, 0x410287d7, {0x3fd80001,0x3fd7ffff,0x3fd80001}, 0x410287d7},
        {1.f/128, 1.96875f, 0x43790c40, {0x3ffc0001,0x3ffc0000,0x3ffc0000}, 0x43790c3f},
    };
    for (const auto& c : cases) {
        const float center = std::bit_cast<float>(c.center);
        unsigned i = 0;
        for (const auto bits : {c.center,c.center-1,c.center+1}) {
            const auto observed = launch(std::bit_cast<float>(bits), c.gravity);
            CHECK(observed && std::bit_cast<uint32_t>(*observed) == c.speeds[i++]);
        }
        CHECK(std::bit_cast<uint32_t>(correct(center,c.gravity,c.target)) == c.chosen);
    }
    for (const float bad : {0.f,-1.f,1.f,std::numeric_limits<float>::denorm_min(),
                            std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()}) {
        CHECK(!launch(32.f,bad) && correct(32.f,bad,2.f) == 32.f);
    }
    CHECK(!launch(10000.f,.25f) && !launch(0.f,.125f) && !launch(9000.f,0x1p-124f));
}

void movement_options(const char* path, const std::string& src, const gameplay::Table& local, const Bytes& dash) {
    using os::legacy_dash::Selection;
    for (auto flag : {&os::Options::legacy_walk, &os::Options::legacy_traction,
                      &os::Options::legacy_air_drift, &os::Options::legacy_fall_speed, &os::Options::legacy_gravity,
                      &os::Options::legacy_jump_momentum}) {
        os::Options cfg{};
        CHECK(!(cfg.*flag));
        cfg.*flag = true;
        cfg.game = "game";
        cfg.legacy_profile = true;
        CHECK(!cfg.valid_landing());
        cfg.legacy_dash = path;
        CHECK(cfg.valid_landing());
        cfg.legacy_profile = false;
        CHECK(!cfg.valid_landing());
        cfg.legacy_profile = true;
        cfg.probe_update_only = true;
        CHECK(!cfg.valid_landing());
        cfg.probe_update_only = false;
        cfg.partial_archives = "partial";
        CHECK(!cfg.valid_landing());
    }
    Rule rule;
    auto expected = dash;
    for (unsigned mask = 0; mask < 256; ++mask) {
        const Selection pick{bool(mask & 1),bool(mask & 2),bool(mask & 4),bool(mask & 8),
                             bool(mask & 16),bool(mask & 32),bool(mask & 64),bool(mask & 128)};
        expected = dash;
        for (const auto& owner : roster) {
            const auto* p = local.find(owner.code);
            CHECK(p);
            const auto put = [&](unsigned col, float value) {
                word(expected, field(owner.row,col)+1, std::bit_cast<uint32_t>(value));
            };
            if (pick.walk) {
                put(1,p->walk_accel_mul);
                put(2,p->walk_accel_base);
                put(3,p->walk_max_vel);
            }
            if (pick.traction) put(7,p->ground_friction);
            if (pick.jump_momentum) {
                put(13,p->jump_h_initial_velocity);
                put(14,p->ground_to_air_jump_momentum_multiplier);
                put(15,p->jump_h_max_velocity);
            }
            if (pick.air_drift) {
                put(20,p->air_drift_stick_mul);
                put(21,p->aerial_drift_base);
                put(22,p->air_drift_max);
                put(23,p->aerial_friction);
            }
            if (pick.fall_speed) {
                put(25,p->terminal_velocity);
                put(27,p->fast_fall_velocity);
            }
            if (pick.gravity) {
                const double g = p->gravity;
                for (unsigned col : {17u,18u}) {
                    const double v = col == 17 ? p->jump_v_initial_velocity : p->hop_v_initial_velocity;
                    const float h = float(v*v/(2*g) + v/2 + g/8);
                    CHECK(std::abs(std::sqrt(2*g*h)-g/2-v) < 1e-6);
                    // Exactly four of parameter_test.py's 46 synthetic heights
                    // have a missed launch recoverable within one adjacent word.
                    uint32_t bits = std::bit_cast<uint32_t>(h);
                    if (bits == 0x421d039a || bits == 0x41fac262 || bits == 0x4102aaab) --bits;
                    else if (bits == 0x41083c78) ++bits;
                    put(col,std::bit_cast<float>(bits));
                }
                put(24,p->gravity);
            }
            if (pick.run) {
                put(9,p->dash_accel_mul);
                put(10,p->dash_accel_base);
                put(11,p->dash_max_velocity);
            }
            if (pick.jump) word(expected,field(owner.row,12)+1,uint32_t(p->jump_startup_time));
        }
        CHECK(rule.load(path,pick));
        // Compare every byte, including animation thresholds, unselected
        // fields, all 42 unowned rows and the landing combination.
        exercise(rule,expected);
        combined(rule,expected);
    }
    // Corruption in the last returning fighter invalidates the entire
    // import. The original jump timing option still ignores these columns.
    Rule timing;
    CHECK(timing.load(path,true));
    for (unsigned col : {13u,14u,15u}) {
        for (uint32_t bits : {0u,0xbf800000u,0x7f800000u,0x7fc00000u,0x3f800000u}) {
            auto bytes = stock();
            const auto pos = field(54,col);
            word(bytes,pos+1,bits);
            if (bits == 0x3f800000u) bytes[pos] = 5;
            auto before = bytes;
            CHECK(!rule.apply(bytes) && bytes == before);
            CHECK(timing.apply(before));
        }
    }
    for (unsigned col : {1u,2u,3u,7u,13u,14u,15u,17u,18u,20u,21u,22u,23u,24u,25u,27u}) {
        Rule independent;
        CHECK(independent.load(path,Selection{.walk=col==7,.traction=col!=7}));
        for (uint32_t bits : {0u,0xbf800000u,0x7f800000u,0x7fc00000u,0x3f800000u}) {
            auto bytes = stock();
            const auto pos = field(64,col);
            word(bytes,pos+1,bits);
            if (bits == 0x3f800000u) bytes[pos] = 5;
            auto before = bytes;
            if (bits == 0 && (col == 2 || col == 14 || col == 21)) CHECK(rule.apply(bytes));
            else CHECK(!rule.apply(bytes) && bytes == before);
            CHECK(independent.apply(before));
        }
    }
    for (float invalid : {17.0f,18.0f}) {
        auto bytes = stock();
        word(bytes,field(64,17)+1,std::bit_cast<uint32_t>(invalid));
        const auto before = bytes;
        CHECK(!rule.apply(bytes) && bytes == before);
    }
    for (float invalid : {24.0f,25.0f}) {
        auto bytes = stock();
        word(bytes,field(64,27)+1,std::bit_cast<uint32_t>(invalid));
        const auto before = bytes;
        CHECK(!rule.apply(bytes) && bytes == before);
    }
    for (const std::string key : {"walk_accel_mul ","walk_accel_base ","walk_max_vel ","ground_friction ",
                                  "air_drift_stick_mul ","aerial_drift_base ","air_drift_max ","aerial_friction ",
                                  "jump_h_initial_velocity ","ground_to_air_jump_momentum_multiplier ","jump_h_max_velocity ",
                                  "terminal_velocity ","fast_fall_velocity ","gravity ",
                                  "jump_v_initial_velocity ","hop_v_initial_velocity "}) {
        auto text = src;
        const auto owner = text.find("fighter Fe\n");
        const auto at = text.find(key,owner);
        CHECK(at != text.npos && at < text.find("fighter ",owner+1));
        const auto pos = at+key.size();
        text.replace(pos,text.find('\n',pos)-pos,"0");
        std::istringstream stream(text);
        const Selection tested{.walk=true,.traction=true,.air_drift=true,.fall_speed=true,.gravity=true,.jump_momentum=true};
        if (key == "walk_accel_base " || key == "aerial_drift_base ") {
            Rule zero;
            CHECK(zero.load(stream,tested));
            auto bytes = stock();
            CHECK(zero.apply(bytes));
            CHECK(os::auto_landing::word(bytes.data()+field(54,key == "aerial_drift_base " ? 21 : 2)+1) == 0);
        } else {
            CHECK(!rule.load(stream,tested));
            exercise(rule,expected); // last valid selection survives invalid input
        }
    }
    CHECK(rule.load(path));
    exercise(rule,dash);
}

void startup(const char* path, const std::string& src, const gameplay::Table& local, const Bytes& dash) {
    os::Options cfg{};
    CHECK(!cfg.legacy_jump_startup && cfg.valid_landing());
    cfg.game = "game";
    cfg.legacy_profile = cfg.legacy_jump_startup = true;
    CHECK(!cfg.valid_landing());
    cfg.legacy_auto_landing = true;
    CHECK(!cfg.valid_landing());
    cfg.legacy_dash = "";
    CHECK(!cfg.valid_landing());
    cfg.legacy_dash = path;
    CHECK(cfg.valid_landing());
    cfg.legacy_auto_landing = false;
    CHECK(cfg.valid_landing());
    cfg.probe_update_only = true;
    CHECK(!cfg.valid_landing());
    cfg.probe_update_only = cfg.legacy_profile = false;
    CHECK(!cfg.valid_landing());

    // The full byte comparison covers all 42 untouched kinds and every
    // other field, even when the two opt-in fields change on the same row.
    auto expected = dash;
    for (const auto& owner : roster) {
        const auto* p = local.find(owner.code);
        CHECK(p && p->jump_startup_time >= 1 && p->jump_startup_time <= 9);
        word(expected, field(owner.row, 12) + 1, uint32_t(p->jump_startup_time));
    }
    CHECK(expected != dash);
    Rule rule;
    CHECK(rule.load(path, true));
    exercise(rule, expected);
    combined(rule, expected);

    // Fe is the last mapped kind. A bad startup there must leave even the
    // earlier dash values intact. Dash-only must ignore the entire field.
    const auto jump = field(54, 12);
    Rule plain;
    CHECK(plain.load(path));
    for (auto bits : {0u, 10u, 0xffffffffu, std::bit_cast<uint32_t>(3.0f), 9u}) {
        auto bytes = stock(), only_dash = dash;
        for (auto* table : {&bytes, &only_dash}) {
            word(*table, jump + 1, bits);
            if (bits == 9) (*table)[jump] = 7; // wrong type with an otherwise valid value
        }
        const auto before = bytes;
        CHECK(!rule.apply(bytes) && bytes == before);
        CHECK(plain.apply(bytes) && bytes == only_dash);
    }

    const auto with_startup = [&](float value) {
        auto text = src;
        const std::string key = "jump_startup_time ";
        const auto owner = text.find("fighter Fe\n");
        const auto at = text.find(key, owner);
        CHECK(at != text.npos && at < text.find("fighter ", owner + 1));
        const auto pos = at + key.size();
        text.replace(pos, text.find('\n', pos) - pos, std::to_string(std::bit_cast<uint32_t>(value)));
        return std::istringstream(text);
    };
    for (float value : {0.f, 1.5f, 10.f, 9999.f}) {
        auto bad = with_startup(value);
        CHECK(!rule.load(bad, true));
        auto bytes = stock();
        CHECK(rule.apply(bytes) && bytes == expected); // last good table still active
    }
    for (unsigned frames : {1u, 9u}) {
        auto valid = with_startup(float(frames));
        CHECK(rule.load(valid, true));
        auto edge = expected;
        word(edge, jump + 1, frames);
        exercise(rule, edge);
    }
    // A subsequent plain load must clear any previous startup selection.
    auto ten = with_startup(10.f);
    CHECK(rule.load(ten));
    exercise(rule, dash);
}
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::ifstream input(argv[1]);
    std::string src{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    CHECK(input && !src.empty());
    gameplay::Table local;
    std::istringstream values(src);
    CHECK(local.load(values));
    auto original = stock(), expected = original;
    for (const auto& owner : roster) {
        const auto* row = local.find(owner.code);
        CHECK(row);
        word(expected, field(owner.row, 8) + 1, std::bit_cast<uint32_t>(row->dash_initial_velocity));
    }
    CHECK(!os::legacy_dash::enabled && !os::legacy_dash::active.apply(original) && original == stock());
    Rule rule;
    CHECK(!rule.load(nullptr) && !rule.load("") && !rule.apply(original) && original == stock());
    CHECK(rule.loaded_bytes().empty());
    CHECK(rule.load(argv[1]));
    std::ifstream binary(argv[1],std::ios::binary);
    const std::string exact{std::istreambuf_iterator<char>(binary),std::istreambuf_iterator<char>()};
    CHECK(rule.loaded_bytes() == exact);
    CHECK(!rule.load(nullptr) && !rule.load(""));
    CHECK(rule.loaded_bytes() == exact);
    exercise(rule, expected);
    invalid_decode(rule);
    combined(rule, expected);
    reference(rule, src, expected);
    startup(argv[1], src, local, expected);
    running(argv[1], src, local, expected);
    vertical_rounding();
    movement_options(argv[1], src, local, expected);
    std::puts("PASS dash: 23 owners, 42 untouched rows, decode validation, import rollback and landing composition, 256 movement selections");
}
