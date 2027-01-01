// SPDX-License-Identifier: GPL-3.0-or-later
// One local Legacy menu session. Filter before cursor selection, random
// choices, saved outfits, stage seed resolution and rematch rotation.
#pragma once
#include "../game/presentation/menus.h"
#include "../runtime/files/content.h"
#include <map>
#include <set>

namespace host::menu {
// A reviewed catalog explicitly names its base entries. Unknown IDs, missing
// files and denied or unknown rights never become selectable by omission.
// The owner of the session obtains rights independently of the mounted files.
struct Dependencies {
    using Table = std::map<std::string, std::optional<uint16_t>>;
    Table fighters, stages;
};

class InstalledMenu final : public presentation::Catalog, public presentation::StageCatalog {
    presentation::Sources source;
    Dependencies catalog;
    std::set<uint16_t> available;

    bool allowed(const Dependencies::Table& table, const std::string& id) const {
        const auto row = table.find(id);
        return !id.empty() && row != table.end() && (!row->second || available.contains(*row->second));
    }
    template<class T>
    std::vector<T> filter(std::vector<T> entries, const Dependencies::Table& table) const {
        std::set<std::string> seen, duplicates;
        for (const auto& e : entries) if (!seen.insert(e.id).second) duplicates.insert(e.id);
        std::erase_if(entries, [&](const auto& e) { return duplicates.contains(e.id) || !allowed(table, e.id); });
        return entries;
    }

public:
    InstalledMenu(presentation::Sources input, Dependencies dependencies, const content::AddonIndex& mounted,
                  const std::set<uint16_t>& authorized)
        : source(input), catalog(std::move(dependencies)) {
        if (mounted.valid)
            for (const auto id : authorized) if (mounted.markers.contains(id)) available.insert(id);
    }

    // Build once after mounting and before opening the menus. The underlying
    // stores and this adapter must outlive the menus. Rebuild on remount.
    InstalledMenu(presentation::Sources input, Dependencies dependencies, const std::set<uint16_t>& authorized)
        : InstalledMenu(input, std::move(dependencies), content::addons(), authorized) {}
    presentation::Sources sources() { return {*this, *this, source.options, source.replays}; }
    std::vector<presentation::Fighter> fighters() override {
        return filter(source.fighters.fighters(), catalog.fighters);
    }
    std::vector<presentation::Stage> stages() override {
        return filter(source.stages.stages(), catalog.stages);
    }
    std::string saved(const std::string& tag, const std::string& fighter) override {
        return allowed(catalog.fighters, fighter) ? source.fighters.saved(tag, fighter) : "";
    }
    void save(const std::string& tag, const std::string& fighter, const std::string& outfit) override {
        if (allowed(catalog.fighters, fighter)) source.fighters.save(tag, fighter, outfit);
    }
};
} // namespace host::menu
