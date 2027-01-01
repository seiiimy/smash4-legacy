// SPDX-License-Identifier: GPL-3.0-or-later
// Host boundary for a committed, Legacy versus or offline practice launch. Feed
// Menus::frame only once and pass its result and the same pads here. The host
// owns the catalog bindings, session identity, build, content and seed.
#pragma once
#include "../game/presentation/preview.h"
#include "../game/presentation/outfit_binding.h"
#include "../game/presentation/practice_session.h"
#include "../game/modes/singles.h"
#include "../launcher/session_input.h"
#include <array>
#include <map>
#include <optional>

namespace host::menu {
struct Bindings {
    // Explicit IDs from the same content revision, never cursor positions,
    // display names or paths. No fallback to fighter or stage zero.
    using Choice = std::pair<std::string, std::string>;
    struct Fighter { uint8_t character, color; };
    struct Stage { uint16_t stage; uint8_t alternate; };
    std::map<Choice, Fighter> fighters;
    std::map<Choice, Stage> stages;
    presentation::OutfitBinding outfits{{}};
};

// Results retains the launched settings for a rematch, but its controls are
// raw. Never consult the editable profiles for a match already in progress.
inline std::optional<presentation::MatchSettings> active_settings(const presentation::Menus& menus) {
    const auto mode = menus.playing();
    if (mode != presentation::Go::Game && mode != presentation::Go::Practice) return {};
    return menus.match_settings();
}

// Call once on a local device sample, before packing it for the simulation.
// Menus consume raw controls. Remote and recorded pads are already mapped.
inline os::Pad local_pad(const presentation::Menus& menus, int port, const os::Pad& raw) {
    const auto settings = active_settings(menus);
    return settings ? settings->remap(port, raw) : raw;
}

// Permission for a Legacy gameplay rumble request only. The host owns the
// actual device and must still stop any active effect when a pad is lost.
inline bool local_rumble(const presentation::Menus& menus, int port, const os::Pad& raw) {
    if (port < 0 || port >= presentation::PORTS ||
        raw.kind == os::PadKind::None || raw.kind > os::PadKind::GameCube) return false;
    const auto settings = active_settings(menus);
    return settings && settings->players[port].rumble;
}

// Device -> this provider -> launcher::io::Sampler. The same local mapping
// applies before quantization to early reports, revisions and final inputs.
// Construct per Legacy match. Both references stay on the host thread and
// must outlive this provider. Vanilla uses the original provider directly.
class MappedDevice final : public launcher::io::InputProvider {
    const presentation::Menus& menus_;
    launcher::io::InputProvider& device_;
    int port_;
public:
    MappedDevice(const presentation::Menus& menus, launcher::io::InputProvider& device, int port)
        : menus_(menus), device_(device), port_(port) {}
    bool sample(int frame, launcher::io::Phase phase, os::Pad& result) override {
        if (port_ < 0 || port_ >= presentation::PORTS) return false;
        const auto settings = active_settings(menus_);
        if (!settings) return false;
        os::Pad raw{};
        if (!device_.sample(frame, phase, raw)) return false;
        result = settings->remap(port_, raw);
        return true;
    }
};

// Local only. A solo drill keeps the occupied port and has no second
// fighter or network descriptor. Pass settings to PracticeSession::open
// and raw pads to menu/frame. PracticeSession rechecks the live mode.
struct PracticeLaunch {
    Bindings::Stage stage;
    std::array<std::optional<Bindings::Fighter>, presentation::PORTS> players;
    presentation::MatchSettings settings;
    presentation::OutfitPair outfits;
};

inline std::optional<PracticeLaunch> launch_practice(
    const presentation::Menus& menus, presentation::Go event, const driver::Pads& raw,
    const Bindings& ids, presentation::PracticeMode mode) {
    if (!mode.allowed() || event != presentation::Go::Practice || menus.playing() != event) return {};
    const auto settings = menus.match_settings();
    if (!settings) return {};
    const auto game = menus.game();
    const auto stage = ids.stages.find({game.stage.stage, game.stage.variant});
    if (stage == ids.stages.end()) return {};
    const auto bound = ids.outfits.bind(game, *settings, true);
    if (!bound.pair) return {};
    PracticeLaunch result{stage->second, {}, *settings, *bound.pair};
    for (int i = 0; i < presentation::PORTS; ++i) {
        const auto kind = raw.player[i].kind;
        const auto& look = result.outfits.seat(i);
        if (kind > os::PadKind::GameCube || (kind != os::PadKind::None) != look.present) return {};
        // A missing pad with a locked pick is a disconnect, not an empty seat.
        if (!look.present) {
            if (game.players[i].confirmed) return {};
            continue;
        }
        const auto fighter = ids.fighters.find({look.fighter, look.outfit});
        if (fighter == ids.fighters.end()) return {};
        result.players[i] = fighter->second;
    }
    return result;
}

// Keep this local snapshot through results. Only the descriptor goes on the wire.
// The renderer and loader use the same two committed choices as the simulation.
struct VersusLaunch {
    mu_net::SessionDescriptor descriptor;
    presentation::OutfitPair outfits;
};

// No value means do not launch a Legacy match. Vanilla uses the host's stock
// path. Local profile tags stay private and never replace public player names.
inline std::optional<VersusLaunch> launch_versus(
    const presentation::Menus& menus, presentation::Go event, const driver::Pads& raw,
    const Bindings& ids, const mu_net::SessionDescriptor& base) {
    if (base.profile != presentation::Profile::Legacy || event != presentation::Go::Game ||
        menus.place() != presentation::Place::Play || base.input_delay != 0) return {};
    // Read the committed pick, never the stage cursor or a cached screen.
    const auto view = presentation::preview(menus);
    if (view.playing != event || !view.match) return {};
    const auto settings = active_settings(menus);
    if (!settings) return {};
    const auto bound = ids.outfits.bind(menus.game(), *settings);
    if (!bound.pair) return {};
    const auto& pick = *view.match;
    const auto stage = ids.stages.find({pick.stage.stage, pick.stage.variant});
    if (stage == ids.stages.end()) return {};
    auto result = base;
    result.stage = stage->second.stage;
    result.alt_stage = stage->second.alternate;
    for (int i = 0; i < presentation::PORTS; ++i) {
        const auto& player = pick.players[i];
        const auto kind = raw.player[i].kind;
        if (kind == os::PadKind::None || kind > os::PadKind::GameCube ||
            player.port != i || player.state != presentation::PlayerPanel::Ready ||
            !player.outfit.complete()) return {};
        const auto& look = bound.pair->seat(i);
        if (!look.present || look.port != i || look.fighter != player.fighter ||
            look.outfit != player.outfit.id || look.team != player.team || look.glow != player.glow) return {};
        const auto fighter = ids.fighters.find({look.fighter, look.outfit});
        if (fighter == ids.fighters.end()) return {};
        result.players[i].character = fighter->second.character;
        result.players[i].color = fighter->second.color;
    }
    if (!settings->apply(result) || !mu_net::validate(result, nullptr)) return {};
    return VersusLaunch{result, *bound.pair};
}

// Descriptor-only users still validate both installed looks.
inline std::optional<mu_net::SessionDescriptor> versus(
    const presentation::Menus& menus, presentation::Go event, const driver::Pads& raw,
    const Bindings& ids, const mu_net::SessionDescriptor& base) {
    const auto launch = launch_versus(menus, event, raw, ids, base);
    if (!launch) return {};
    return launch->descriptor;
}
// Explicit selection only. Stock hosts use Singles::resolve directly without
// loading Legacy menus. Never turn a rejected room into a default match.
inline std::optional<modes::Singles> singles(
    const presentation::Menus& menus, presentation::Go event, const driver::Pads& raw,
    const Bindings& ids, const mu_net::SessionDescriptor& base,
    std::span<const modes::SinglesStage> approved) {
    const auto launch = launch_versus(menus, event, raw, ids, base);
    if (!launch) return {};
    // The singles invitation carries character and costume, but no team
    // assignment or glow. Reject a committed team pick before issuing it.
    for (int i = 0; i < presentation::PORTS; ++i) {
        const auto& player = launch->outfits.seat(i);
        if (player.team != presentation::Team::None || player.glow) return {};
    }
    return modes::Singles::resolve(launch->descriptor, approved);
}
} // namespace host::menu
