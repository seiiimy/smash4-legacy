// SPDX-License-Identifier: GPL-3.0-or-later
// Settings, tag outfits and the outfit list on disk, for Menus. See docs/presentation/HOST.md.
#pragma once
#include "options.h"
#include "outfit_binding.h"
#include "outfits.h"
#include <array>
#include <bit>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace presentation {
namespace files {
namespace fs = std::filesystem;
constexpr size_t LIMIT = 1 << 20;                   // more than any of these lists and settings has
constexpr size_t OUTFIT_LIMIT = 1 << 28;            // and more than any file of an outfit

// A tag can be any text, such as "a/b" or "con". Its bytes as digits are a name everywhere.
inline std::string safe(const std::string& name) {
    std::string out;
    for (unsigned char c : name) for (int digit : {c >> 4, c & 15}) out += "0123456789abcdef"[digit];
    return out + ".txt";
}
inline std::string read(const fs::path& path, size_t limit = LIMIT) {
    std::error_code error;
    if (!fs::is_regular_file(path, error)) return {};
    std::ifstream file(path, std::ios::binary);
    std::string text(size_t(std::min<uintmax_t>(fs::file_size(path, error), limit)) + 1, '\0');
    file.read(text.data(), std::streamsize(text.size()));
    text.resize(size_t(file.gcount()));
    return error || file.bad() || text.size() > limit || !file.eof() ? "" : text;
}
// SHA-256 in lower case, as roster.json has it.
inline std::string sha256(const std::string& data) {
    static constexpr uint32_t k[] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
        0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
        0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
        0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const auto block = [&](const unsigned char* p) {
        uint32_t w[64], v[8];
        for (int i = 0; i < 16; ++i) w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3];
        for (int i = 16; i < 64; ++i)
            w[i] = w[i - 16] + w[i - 7] + (std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ w[i - 15] >> 3) +
                   (std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ w[i - 2] >> 10);
        std::copy(std::begin(h), std::end(h), v);
        for (int i = 0; i < 64; ++i) {
            const uint32_t one = v[7] + (std::rotr(v[4], 6) ^ std::rotr(v[4], 11) ^ std::rotr(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
            const uint32_t two = (std::rotr(v[0], 2) ^ std::rotr(v[0], 13) ^ std::rotr(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
            std::copy_backward(v, v + 7, v + 8);
            v[4] += one;
            v[0] = one + two;
        }
        for (int i = 0; i < 8; ++i) h[i] += v[i];
    };
    const auto* bytes = reinterpret_cast<const unsigned char*>(data.data());
    const size_t whole = data.size() / 64 * 64;
    for (size_t i = 0; i < whole; i += 64) block(bytes + i);
    std::array<unsigned char, 128> end{};
    const size_t rest = data.size() - whole, size = rest < 56 ? 64 : 128;
    std::copy_n(bytes + whole, rest, end.begin());
    end[rest] = 0x80;
    for (int i = 0; i < 8; ++i) end[size - 1 - size_t(i)] = uint8_t(uint64_t(data.size()) * 8 >> 8 * i);
    for (size_t i = 0; i < size; i += 64) block(end.data() + i);
    std::string out;
    for (uint32_t x : h) for (int i = 28; i >= 0; i -= 4) out += "0123456789abcdef"[x >> i & 15];
    return out;
}
// Own a staging directory before opening any stream. Never truncate or remove
// a pre-existing file, link or another writer's staging area.
inline bool write(const fs::path& path, const std::string& text) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    if (error) return false;
    auto fresh = path;
    fresh += ".new";
    if (!fs::create_directory(fresh, error)) return false;
    const auto staged = fresh / "data";
    std::ofstream file(staged, std::ios::binary);
    file.write(text.data(), std::streamsize(text.size()));
    file.close();
    if (file) fs::rename(staged, path, error);
    std::error_code ignored;
    if (!file || error) fs::remove(staged, ignored);
    fs::remove(fresh, ignored);
    return file && !error;
}
inline bool component(const std::string& id) {
    return !id.empty() && id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos;
}
inline std::vector<std::string> split(const std::string& line, char at) {
    std::vector<std::string> parts(1);
    for (char c : line) if (c == at) parts.emplace_back(); else parts.back() += c;
    return parts;
}
inline bool next_row(std::istream& in, std::string& line) {
    if (!std::getline(in, line)) return false;
    if (line.ends_with('\r')) line.pop_back();
    return true;
}
// A list with this first line and so many columns. Nothing if it is damaged, and no rows if there is no such file.
inline std::optional<std::vector<std::vector<std::string>>> rows(const fs::path& path, const std::string& first, size_t columns) {
    std::error_code error;
    std::vector<std::vector<std::string>> all;
    if (fs::symlink_status(path, error).type() == fs::file_type::not_found) return all;
    std::istringstream in(read(path));
    std::string line;
    if (!next_row(in, line) || line != first) return {};
    while (next_row(in, line)) {
        all.push_back(split(line, '\t'));
        if (all.back().size() != columns) return {};
    }
    return all;
}
} // namespace files

// Names to show by ID, such as the stages.txt of tools/presentation/tables.py. Empty if it is missing or damaged. An
// ID without a name is shown as it is.
inline std::map<std::string, std::string> read_names(const files::fs::path& path) {
    std::map<std::string, std::string> names;
    std::istringstream in(files::read(path));
    std::string line;
    if (!std::getline(in, line) || line != "s4-names-1") return {};
    while (std::getline(in, line)) {
        const auto parts = files::split(line, '\t');
        if (parts.size() != 2 || parts[0].empty() || parts[1].empty() || !names.emplace(parts[0], parts[1]).second) return {};
    }
    return names;
}

// Both take the Legacy profile's folder. They make nothing in it until something is saved.
struct FileOptions final : OptionStore {
    files::fs::path folder;
    explicit FileOptions(const files::fs::path& profile) : folder(profile / "options") {}
    std::string load(const std::string& name) override { return files::read(folder / files::safe(name)); }
    bool save(const std::string& name, const std::string& text) override { return files::write(folder / files::safe(name), text); }
};

// The outfits that tools/presentation/recolor.py --all wrote, from the outfits.txt next to its review folder. Next to it can
// be parts.txt, with what each file was made for, and teams.txt, with the team colors. See docs/presentation/HOST.md.
class FileCatalog final : public Catalog {
    using Slot = std::pair<std::string, std::string>;   // fighter, then outfit
    files::fs::path list, folder;
    std::map<std::string, std::string> names;
    struct Place {
        files::fs::path path;
        uintmax_t size = 0;
        files::fs::file_time_type time{};
        std::string digest;                             // from its record. Empty in an older folder
    };
    std::map<std::string, Place> places;                // every file there is, by its ID
    std::vector<InstalledOutfit> content;
    std::vector<std::string> problems;

    static std::optional<Place> look(const files::fs::path& path) {
        std::error_code error;
        if (!files::fs::is_regular_file(path, error) || files::fs::canonical(path, error) != path) return {};
        Place at{path, files::fs::file_size(path, error), files::fs::last_write_time(path, error), ""};
        if (error || !at.size) return {};
        return at;
    }
    static bool same(const Place& at) {
        const auto now = look(at.path);
        return now && now->size == at.size && now->time == at.time;
    }
    // The bytes, if they are what the record says. Without a record: if the file was not touched since the list was read.
    std::optional<std::string> bytes(const std::string& id) const {
        const auto at = places.find(id);
        if (at == places.end()) return {};
        const auto& [path, size, time, digest] = at->second;
        // With a record the right file is right again as soon as it is back, whatever its time says.
        if (digest.empty() ? !same(at->second) : !look(path)) return {};
        auto data = files::read(path, files::OUTFIT_LIMIT);
        if (data.empty()) return {};       // read errors and over-limit files have no usable bytes
        if (digest.empty() ? data.size() != size : files::sha256(data) != digest) return {};
        return data;
    }
    std::vector<Fighter> damaged(const char* what) {
        places.clear();
        content.clear();
        problems = {what};
        return {};
    }
    // What to say about a parts.txt that cannot be used. Nothing opens with any of them. Only a list that is whole in the older
    // format, with four columns, can be upgraded: it says every part of each of its slots once, and nothing of another slot.
    static const char* unusable(const files::fs::path& path) {
        const auto text = files::read(path);
        std::istringstream in(text);
        std::string line;
        if (!text.ends_with('\n') || !files::next_row(in, line) || line != "s4-parts-1") return "parts.txt is damaged";
        std::map<Slot, std::set<std::string>> kinds;
        size_t older = 0, rows = 0;
        bool whole = true;
        for (; files::next_row(in, line); ++rows) {
            const auto row = files::split(line, '\t');
            if (row.size() != 4 && row.size() != 5) return "parts.txt is damaged";
            older += row.size() == 4;
            whole = whole && files::component(row[0]) && files::component(row[1]) && row[3] == row[0] + "/" + row[1] &&
                    (row[2] == "model" || row[2] == "select" || row[2] == "stock" || row[2] == "results") &&
                    kinds[{row[0], row[1]}].insert(row[2]).second;
        }
        for (const auto& slot : kinds) whole = whole && slot.second.size() == PARTS;
        if (older && older != rows) return "parts.txt has old and new rows mixed";
        if (!older || !whole) return "parts.txt is damaged";
        return "parts.txt is an older list. Run: python tools/presentation/upgrade_parts.py --manifest <folder>/roster.json";
    }
    // "Fx<tab>c03<tab>red". A slot that is there twice has no color, and a damaged file gives none to anybody.
    std::map<Slot, Team> teams(const files::fs::path& path) {
        std::map<Slot, Team> colors;
        static constexpr std::pair<const char*, Team> known[] = {{"red", Team::Red}, {"blue", Team::Blue}, {"green", Team::Green}};
        const auto rows = files::rows(path, "s4-teams-1", 3);
        bool good = rows.has_value();
        if (good) for (const auto& row : *rows) {
            const auto color = std::find_if(std::begin(known), std::end(known), [&](const auto& k) { return row[2] == k.first; });
            good = good && files::component(row[0]) && files::component(row[1]) && color != std::end(known);
            if (!good) break;
            if (const auto [at, fresh] = colors.try_emplace({row[0], row[1]}, color->second); !fresh) {
                at->second = Team::None;
                problems.push_back(row[0] + "/" + row[1] + " has more than one team color");
            }
        }
        if (good) return colors;
        problems.push_back("teams.txt is damaged");
        return {};
    }

    using Saved = std::map<std::string, std::string>;   // fighter, then outfit
    std::map<std::string, Saved> waiting;               // by tag, what the disk did not take yet
    Saved tag_file(const std::string& tag) const {
        Saved all;
        std::istringstream in(files::read(folder / files::safe(tag)));
        std::string line;
        if (!std::getline(in, line) || line != "s4-tag-1") return {};
        while (std::getline(in, line)) {
            const auto parts = files::split(line, '\t');
            if (parts.size() != 2 || !files::component(parts[0]) || !files::component(parts[1]) ||
                !all.emplace(parts[0], parts[1]).second) return {};
        }
        return all;
    }

public:
    bool failed = false;                                // a save did not reach the disk. It is kept, see retry()
    FileCatalog(const files::fs::path& outfits, const files::fs::path& profile) : list(outfits), folder(profile / "tags") {}

    // Empty if a list is damaged or outfits.txt is missing. A slot that is not whole, or whose files are not surely its
    // own, comes without files, and is passed over. The file IDs are not paths: see resolve().
    std::vector<Fighter> fighters() override {
        names.clear();
        places.clear();
        content.clear();
        problems.clear();
        std::vector<Fighter> all;
        std::istringstream in(files::read(list));
        std::string line;
        if (!files::next_row(in, line) || line != "s4-outfits-1") return damaged("outfits.txt is damaged");
        std::error_code ec;
        const auto parent = files::fs::canonical(list.parent_path() / ".", ec);
        if (ec) return damaged("outfits.txt is damaged");
        const auto review = parent / "review" / "fighters";
        std::map<std::string, std::string> parsed;
        std::set<Slot> listed, twice;
        while (files::next_row(in, line)) {             // "Fx<tab>Fox<tab>c03"
            const auto parts = files::split(line, '\t');
            if (parts.size() != 3 || !files::component(parts[0]) || parts[1].empty() || !files::component(parts[2]))
                return damaged("outfits.txt is damaged");
            parsed[parts[0]] = parts[1];
            if (!listed.insert({parts[0], parts[2]}).second) {
                twice.insert({parts[0], parts[2]});
                continue;
            }
            if (find_id(all, parts[0]) < 0) all.push_back({parts[0], {}});
            auto& fighter = all[size_t(find_id(all, parts[0]))];
            const auto file = [&](const char* name, const char* part) {
                const auto path = review / parts[0] / parts[2] / name;
                const auto at = look(path);
                if (!at) return std::string{};
                const auto id = parts[0] + "/" + parts[2] + "/" + part;
                places[id] = *at;
                return id;
            };
            fighter.outfits.push_back({parts[2], file("costume.zip", "costume"), file("portrait.zip", "portrait"), file("stock.nut", "stock")});
        }
        std::map<Slot, std::array<std::vector<Slot>, PARTS>> made;      // for which slot, as its record says
        const auto records = files::rows(parent / "parts.txt", "s4-parts-1", 5);
        const bool known = files::fs::symlink_status(parent / "parts.txt", ec).type() != files::fs::file_type::not_found;
        if (!records || (known && records->empty())) return damaged(unusable(parent / "parts.txt"));
        for (const auto& row : *records) {              // "Fx<tab>c03<tab>model<tab>Fx/c03<tab>its SHA-256"
            static constexpr const char* kinds[] = {"model", "select", "stock", "results"};
            const auto kind = std::find(std::begin(kinds), std::end(kinds), row[2]);
            const auto from = files::split(row[3], '/');
            if (!files::component(row[0]) || !files::component(row[1]) || kind == std::end(kinds) ||
                from.size() != 2 || !files::component(from[0]) || !files::component(from[1]) ||
                row[4].size() != 64 || row[4].find_first_not_of("0123456789abcdef") != std::string::npos) return damaged("parts.txt is damaged");
            static constexpr const char* names[] = {"/costume", "/portrait", "/stock", "/portrait"};
            const auto part = size_t(kind - std::begin(kinds));
            made[{row[0], row[1]}][part].push_back({from[0], from[1]});
            const auto at = places.find(row[0] + "/" + row[1] + names[part]);
            if (at == places.end()) continue;
            // Both portraits share one file. Once its records disagree, retire that ID for
            // this reading. A later duplicate cannot restore it or erase an earlier owner.
            if (!at->second.digest.empty() && at->second.digest != row[4]) places.erase(at);
            else at->second.digest = row[4];
        }
        const auto colors = teams(parent / "teams.txt");
        for (auto& f : all) for (auto& o : f.outfits) {
            const Slot slot{f.id, o.id};
            if (const auto at = colors.find(slot); at != colors.end()) o.color = at->second;
            InstalledOutfit entry{f.id, o, {}};
            const std::string* ids[] = {&o.costume, &o.portrait, &o.stock, &o.portrait};
            for (size_t i = 0; i < PARTS; ++i) {
                // Without records a file's place is all there is to go by. With them, one that has none or two is nobody's.
                const auto from = twice.contains(slot) ? std::vector<Slot>{} : known ? made[slot][i] : std::vector<Slot>{slot};
                entry.parts[i] = {"", "", PartKind(i), from.size() == 1 && places.contains(*ids[i]) ? *ids[i] : ""};
                if (from.size() == 1) entry.parts[i].fighter = from[0].first, entry.parts[i].outfit = from[0].second;
            }
            content.push_back(std::move(entry));
        }
        // The binding's own rules decide, so the menus offer exactly what a match can start with.
        const OutfitBinding binding(content);
        for (auto& f : all) for (auto& o : f.outfits) if (const auto error = binding.check(f.id, o.id); error != BindError::None) {
            problems.push_back(f.id + "/" + o.id + (twice.contains({f.id, o.id}) ? " is listed twice" :
                error == BindError::Missing ? " is not whole" : " has files of another outfit"));
            // What is there stays visible in a slot that only lacks a file. Any other slot shows nothing.
            if (o.complete()) o.costume = o.portrait = o.stock = "";
        }
        names = std::move(parsed);
        return all;
    }
    // What OutfitBinding needs, as of the last fighters(). Bad slots are in it too, and it refuses them.
    const std::vector<InstalledOutfit>& installed() const { return content; }
    // What was wrong then, by fighter and slot. No paths, tags or names.
    const std::vector<std::string>& findings() const { return problems; }
    // Where a file is, for the pictures of the menus. Nothing for an unknown ID, or for a file that is gone, a link or
    // another one than when the list was read. It does not look inside: a match takes load().
    std::optional<files::fs::path> resolve(const std::string& id) const {
        const auto at = places.find(id);
        if (at == places.end() || !same(at->second)) return {};
        return at->second.path;
    }
    // For a match, before anything of it is loaded: the files of both seats by their IDs, each read once and checked.
    // If one is not what it should be there are none, and `port` is the first seat that has to choose again.
    struct Loaded { std::map<std::string, std::string> files; int port = -1; };
    Loaded load(const OutfitPair& pair) const {
        Loaded out;
        for (int i = 0; i < PORTS; ++i) {
            const auto& seat = pair.seat(i);
            if (!seat.present) continue;
            for (const auto* id : {&seat.model, &seat.select, &seat.stock, &seat.results}) {
                if (out.files.contains(*id)) continue;
                auto data = bytes(*id);
                if (!data) return {{}, i};
                out.files.emplace(*id, std::move(*data));
            }
        }
        return out;
    }
    // To show. The IDs stay what saves and sessions use.
    std::string name(const std::string& fighter) const {
        const auto at = names.find(fighter);
        return at == names.end() ? fighter : at->second;
    }
    std::string saved(const std::string& tag, const std::string& fighter) override {
        const auto all = waiting.contains(tag) && waiting[tag].contains(fighter) ? waiting[tag] : tag_file(tag);
        const auto at = all.find(fighter);
        return at == all.end() ? "" : at->second;
    }
    void save(const std::string& tag, const std::string& fighter, const std::string& outfit) override {
        if (!files::component(fighter) || !files::component(outfit)) { failed = true; return; }
        waiting[tag][fighter] = outfit;
        retry();
    }
    // Tries again what did not reach the disk. True if nothing is left. Every later save does the same, so a host
    // only calls it when the storage is back, or before it ends. Until then the outfits hold for this session.
    bool retry() {
        for (auto at = waiting.begin(); at != waiting.end();) {
            auto all = tag_file(at->first);
            for (const auto& [f, o] : at->second) all[f] = o;
            std::string text = "s4-tag-1\n";
            for (const auto& [f, o] : all) text += f + "\t" + o + "\n";
            at = files::write(folder / files::safe(at->first), text) ? waiting.erase(at) : std::next(at);
        }
        return !(failed = !waiting.empty());
    }
};
} // namespace presentation
