// SPDX-License-Identifier: GPL-3.0-or-later
// Settings, tag outfits and the outfit list on disk, for Menus. See docs/presentation/HOST.md.
#pragma once
#include "options.h"
#include "outfit_binding.h"
#include "outfits.h"
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace presentation {
namespace files {
namespace fs = std::filesystem;
constexpr size_t LIMIT = 1 << 20;                   // more than any of these files has

// A tag can be any text, such as "a/b" or "con". Its bytes as digits are a name everywhere.
inline std::string safe(const std::string& name) {
    std::string out;
    for (unsigned char c : name) for (int digit : {c >> 4, c & 15}) out += "0123456789abcdef"[digit];
    return out + ".txt";
}
inline std::string read(const fs::path& path) {
    std::error_code error;
    if (!fs::is_regular_file(path, error)) return {};
    std::ifstream file(path, std::ios::binary);
    std::string text(LIMIT + 1, '\0');
    file.read(text.data(), std::streamsize(text.size()));
    text.resize(size_t(file.gcount()));
    return file.bad() || text.size() > LIMIT ? "" : text;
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
// A list with this first line and so many columns. Nothing if it is damaged, and no rows if there is no such file.
inline std::optional<std::vector<std::vector<std::string>>> rows(const fs::path& path, const std::string& first, size_t columns) {
    std::error_code error;
    std::vector<std::vector<std::string>> all;
    if (fs::symlink_status(path, error).type() == fs::file_type::not_found) return all;
    std::istringstream in(read(path));
    std::string line;
    const auto next = [&] {
        if (!std::getline(in, line)) return false;
        if (line.ends_with('\r')) line.pop_back();          // written by hand on Windows
        return true;
    };
    if (!next() || line != first) return {};
    while (next()) {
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
    std::map<std::string, files::fs::path> places;      // of every file there is, by its ID
    std::vector<InstalledOutfit> content;
    std::vector<std::string> problems;

    static bool there(const files::fs::path& path) {
        std::error_code error;
        return files::fs::is_regular_file(path, error) && files::fs::canonical(path, error) == path;
    }
    std::vector<Fighter> damaged(const char* what) {
        places.clear();
        content.clear();
        problems = {what};
        return {};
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
        if (!std::getline(in, line) || line != "s4-outfits-1") return damaged("outfits.txt is damaged");
        std::error_code ec;
        const auto parent = files::fs::canonical(list.parent_path() / ".", ec);
        if (ec) return damaged("outfits.txt is damaged");
        const auto review = parent / "review" / "fighters";
        std::map<std::string, std::string> parsed;
        std::set<Slot> listed, twice;
        while (std::getline(in, line)) {                // "Fx<tab>Fox<tab>c03"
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
                if (!there(path)) return std::string{};
                const auto id = parts[0] + "/" + parts[2] + "/" + part;
                places[id] = path;
                return id;
            };
            fighter.outfits.push_back({parts[2], file("costume.zip", "costume"), file("portrait.zip", "portrait"), file("stock.nut", "stock")});
        }
        std::map<Slot, std::array<std::vector<Slot>, PARTS>> made;      // for which slot, as its record says
        const auto records = files::rows(parent / "parts.txt", "s4-parts-1", 4);
        const bool known = files::fs::symlink_status(parent / "parts.txt", ec).type() != files::fs::file_type::not_found;
        if (!records) return damaged("parts.txt is damaged");
        for (const auto& row : *records) {              // "Fx<tab>c03<tab>model<tab>Fx/c03"
            static constexpr const char* kinds[] = {"model", "select", "stock", "results"};
            const auto kind = std::find(std::begin(kinds), std::end(kinds), row[2]);
            const auto from = files::split(row[3], '/');
            if (!files::component(row[0]) || !files::component(row[1]) || kind == std::end(kinds) ||
                from.size() != 2 || !files::component(from[0]) || !files::component(from[1])) return damaged("parts.txt is damaged");
            made[{row[0], row[1]}][size_t(kind - std::begin(kinds))].push_back({from[0], from[1]});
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
                entry.parts[i] = {"", "", PartKind(i), from.size() == 1 ? *ids[i] : ""};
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
    // Where a file is, for whoever loads it on this machine. Nothing for an unknown ID or a file that is gone or a link by now.
    std::optional<files::fs::path> resolve(const std::string& id) const {
        const auto at = places.find(id);
        if (at == places.end() || !there(at->second)) return {};
        return at->second;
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
