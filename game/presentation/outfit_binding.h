// SPDX-License-Identifier: GPL-3.0-or-later
// From both locked picks to what the game loads and draws for them, or nothing. See docs/presentation/OUTFITS.md.
#pragma once
#include "menus.h"
#include <map>

namespace presentation {
enum class PartKind { Model, Select, Stock, Results };
constexpr int PARTS = 4;
// One file, and the slot it was made for. That has to come from the file's own record, not from where it was found.
struct Part {
    std::string fighter, outfit;
    PartKind kind = PartKind::Model;
    std::string file;                           // the host's ID. Empty if it is missing
};
// One slot as the host installed it: the catalog's entry and its parts, in the order of PartKind.
struct InstalledOutfit {
    std::string fighter;
    Outfit slot;
    std::array<Part, PARTS> parts;
};

// What one seat wears. It has no tag in it, but the files are the host's own IDs and can be private paths.
// Keep it on this machine, out of reports, logs and sessions.
struct BoundOutfit {
    int port = 0;
    bool present = false;                       // false only for the empty seat of a solo practice, with nothing else set
    std::string fighter, outfit;
    std::string model, select, stock, results;
    Team team = Team::None;                     // the team's color, which the glow has if there is one
    bool glow = false;
    bool operator==(const BoundOutfit&) const = default;
};
// Both seats of one match. Nothing can change it, and only OutfitBinding makes one.
class OutfitPair {
    friend class OutfitBinding;
    std::array<BoundOutfit, PORTS> seats;
    OutfitPair() = default;
public:
    const BoundOutfit& seat(int port) const { return seats.at(size_t(port)); }
    bool operator==(const OutfitPair&) const = default;
};

enum class BindError {
    None,
    NoMatch,                                    // no game or practice, or a replay, or Vanilla
    NotLocked,                                  // a seat without a confirmed pick
    Tags,                                       // the picks and the settings are not of the same players
    Unknown,                                    // the slot is not installed
    Missing,                                    // a part or a catalog file is missing
    Mixed,                                      // a part of another slot or kind, a file in two slots or roles, or a slot that is there twice
    Team                                        // a color or glow that this pick cannot have
};

class OutfitBinding {
    using Slot = std::pair<std::string, std::string>;       // fighter, then outfit
    struct Entry { InstalledOutfit made; BindError error = BindError::None; };
    std::map<Slot, Entry> slots;

    static BindError look(const InstalledOutfit& made) {
        if (made.fighter.empty() || made.slot.id.empty() || !made.slot.complete()) return BindError::Missing;
        for (const auto& part : made.parts) if (part.file.empty()) return BindError::Missing;
        for (int i = 0; i < PARTS; ++i) {
            const auto& part = made.parts[size_t(i)];
            if (part.fighter != made.fighter || part.outfit != made.slot.id || part.kind != PartKind(i)) return BindError::Mixed;
        }
        // The catalog's files and the parts together: a body, a portrait and an icon are never the same file.
        // Within one of them they can be, such as both portraits in the catalog's bundle.
        enum Role { Body, Portrait, Icon };
        const auto file = [&](PartKind kind) -> const std::string& { return made.parts[size_t(kind)].file; };
        const std::pair<Role, const std::string&> all[] = {
            {Body, made.slot.costume}, {Portrait, made.slot.portrait}, {Icon, made.slot.stock}, {Body, file(PartKind::Model)},
            {Portrait, file(PartKind::Select)}, {Icon, file(PartKind::Stock)}, {Portrait, file(PartKind::Results)}};
        for (const auto& one : all) for (const auto& two : all)
            if (one.first != two.first && one.second == two.second) return BindError::Mixed;
        return BindError::None;
    }
    BindError dress(const View& pick, int port, BoundOutfit& out) const {
        const auto at = slots.find({pick.focus, pick.preview.id});
        if (at == slots.end()) return BindError::Unknown;
        if (at->second.error != BindError::None) return at->second.error;
        const auto& made = at->second.made;
        if (pick.preview != made.slot) return BindError::Mixed;     // the menus showed other files than these
        if (pick.team < Team::None || pick.team > Team::Green || (pick.glow && pick.team == Team::None) ||
            (pick.team != Team::None && !pick.glow && made.slot.color != pick.team)) return BindError::Team;
        const auto file = [&](PartKind kind) { return made.parts[size_t(kind)].file; };
        out = {port, true, made.fighter, made.slot.id, file(PartKind::Model), file(PartKind::Select), file(PartKind::Stock),
               file(PartKind::Results), pick.team, pick.glow};
        return BindError::None;
    }

public:
    struct Result {
        std::optional<OutfitPair> pair;         // both seats or neither
        BindError error = BindError::None;
        int port = -1;                          // the seat it is about, if it is about one
    };

    // Once, when the content is installed. A bad slot refuses only itself and whatever it shares a file with.
    explicit OutfitBinding(const std::vector<InstalledOutfit>& installed) {
        std::map<std::string, Slot> owner;
        const auto refuse = [&](const Slot& slot) { if (auto& e = slots[slot].error; e == BindError::None) e = BindError::Mixed; };
        for (const auto& made : installed) {
            const Slot slot{made.fighter, made.slot.id};
            if (!slots.try_emplace(slot, Entry{made, look(made)}).second) refuse(slot);
            std::vector<std::string> files{made.slot.costume, made.slot.portrait, made.slot.stock};
            for (const auto& part : made.parts) files.push_back(part.file);
            for (const auto& file : files) {
                if (file.empty()) continue;
                const auto& first = owner.try_emplace(file, slot).first->second;
                if (first != slot) refuse(first), refuse(slot);
            }
        }
    }
    // For the host's own check of the content, and to leave a bad slot out of the catalog before anybody can pick it.
    BindError check(const std::string& fighter, const std::string& outfit) const {
        const auto at = slots.find({fighter, outfit});
        return at == slots.end() ? BindError::Unknown : at->second.error;
    }

    // When Menus starts a game or practice, next to match_settings(). It gives the same until the results are left.
    Result bind(const Menus& menus) const {
        const auto settings = menus.match_settings();
        if (!settings) return {{}, BindError::NoMatch, -1};
        return bind(menus.game(), *settings, menus.playing() == Go::Practice);
    }
    Result bind(const Matchup& game, const MatchSettings& settings, bool practice = false) const {
        OutfitPair pair;
        int present = 0;
        for (int i = 0; i < PORTS; ++i) {
            const auto& pick = game.players[size_t(i)];
            auto& seat = pair.seats[size_t(i)];
            seat.port = i;
            if (!pick.plugged && practice) continue;
            if (!pick.plugged || !pick.confirmed) return {{}, BindError::NotLocked, i};
            if (pick.tag != settings.players[size_t(i)].tag) return {{}, BindError::Tags, i};
            if (const auto error = dress(pick, i, seat); error != BindError::None) return {{}, error, i};
            ++present;
        }
        if (!present) return {{}, BindError::NotLocked, -1};
        return {pair, BindError::None, -1};
    }
};
} // namespace presentation
