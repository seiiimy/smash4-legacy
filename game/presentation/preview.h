// SPDX-License-Identifier: GPL-3.0-or-later
// Everything a renderer needs for one menu frame, as a value. See docs/presentation/PREVIEW.md.
#pragma once
#include "menus.h"

namespace presentation {
// One player's panel. While the controller is missing only port, tag, team and glow are filled in, so nothing of
// an earlier pick can be shown. The outfit is one thing: its portrait and stock are drawn together or not at all.
struct PlayerPanel {
    enum State { Absent, Choosing, Ready } state = Absent;
    int port = 0;
    std::string fighter;                            // the ID under this player's cursor
    Outfit outfit;
    std::string tag;                                // empty for a guest
    Team team = Team::None;
    bool glow = false;
    bool operator==(const PlayerPanel&) const = default;
};
// The cursor on stage select. What gets played is in Match, and only once it is decided.
struct StagePanel {
    enum State {
        Closed,                                     // another screen
        Look,                                       // stage, look and picture
        AnyLook,                                    // a stage whose look is drawn on confirming, with its legal picture
        AnyStage                                    // the random entry. All three are empty
    } state = Closed;
    StagePick pick;
    bool operator==(const StagePanel&) const = default;
};
// What a game was started with. It stays the same until the results are left.
struct Match {
    std::array<PlayerPanel, PORTS> players;         // Absent for whoever is not in a solo practice
    StagePick stage;
    bool operator==(const Match&) const = default;
};
struct ReplayRow {
    std::string id;
    Playable state = Playable::Missing;
    uint32_t frames = 0;
    bool operator==(const ReplayRow&) const = default;
};
struct Preview {
    Place place = Place::Closed;
    Go playing = Go::Stay;                          // Game, Practice or Replay in Place::Play
    std::optional<MainEntry> entry;                 // on the main menu
    std::array<PlayerPanel, PORTS> players;         // on every screen but the closed one
    StagePanel stage;
    std::optional<Match> match;                     // during a game or practice, and at the results
    std::optional<Score> score;                     // at the results
    std::optional<Outcome> outcome;                 // of the game before the results
    std::array<OptionView, PORTS> options;          // each player's cursor on the options screen
    std::array<std::array<int, OPTIONS>, PORTS> values{};   // and all values of each, in the order of presentation::options
    std::vector<ReplayRow> replays;                 // on the replay screen
    int replay = 0;                                 // the row under the cursor
    bool tag_shortcuts = false;                     // this session has named profiles
    bool replay_retry = false;                      // the next game waits for a failed autosave
    int unsaved_replays = 0;                        // failed autosaves that are only in memory, also where nothing waits for them
    bool options_save_failed = false;
    Unsaved unsaved;                                // and whose, by the tags in players
    bool practice_available = false;                // uses the same rule as main menu navigation
    bool practice = false;                          // on fighter select: one player is enough
    bool can_continue = false;                      // on fighter select: Start goes on to the stages
    bool can_retry_rematch = false;
    int refused_seat = -1;
    bool can_retry_stages = false;                  // on fighter select: the last Start found no stage, and another one looks again
    bool operator==(const Preview&) const = default;
};

inline PlayerPanel player_panel(int port, const View& v) {
    PlayerPanel p;
    p.port = port;
    p.tag = v.tag;
    p.team = v.team;
    p.glow = v.glow;
    if (!v.plugged) return p;
    p.state = v.confirmed ? PlayerPanel::Ready : PlayerPanel::Choosing;
    p.fighter = v.focus;
    p.outfit = v.preview;
    return p;
}

// Reading changes nothing: no save, no catalog call, no random number. Any number of times in a frame, or never.
inline Preview preview(const Menus& menus) {
    Preview out;
    out.place = menus.place();
    if (out.place == Place::Closed) return out;
    for (int i = 0; i < PORTS; ++i) out.players[i] = player_panel(i, menus.fighters().view(i));
    out.playing = menus.playing();
    out.replay_retry = menus.replay_retry();
    out.unsaved_replays = menus.unsaved_replays();
    if (out.place == Place::Main || out.place == Place::Options) {
        out.unsaved = menus.options().unsaved(menus.fighters().tags());
        out.options_save_failed = out.unsaved.any();
    }
    switch (out.place) {
    case Place::Main:
        out.entry = menus.focus();
        out.practice_available = menus.practice_available();
        break;
    case Place::Fighters:
        out.practice = menus.practice();
        out.can_continue = menus.can_continue();
        out.can_retry_rematch = menus.can_retry_rematch();
        out.refused_seat = menus.refused_seat();
        out.can_retry_stages = menus.can_retry_stages();
        break;
    case Place::Stages:
        out.stage.pick = menus.stage_screen().view();
        out.stage.state = out.stage.pick.stage.empty() ? StagePanel::AnyStage :
                          out.stage.pick.variant.empty() ? StagePanel::AnyLook : StagePanel::Look;
        break;
    case Place::Options:
        out.tag_shortcuts = menus.has_tag_shortcuts();
        for (int i = 0; i < PORTS; ++i) {
            out.options[i] = menus.options().view(i);
            for (int o = 0; o < OPTIONS; ++o) out.values[i][o] = *menus.options().value(i, options[o].id);
        }
        break;
    case Place::Replays:
        for (const auto& e : menus.replays().list()) out.replays.push_back({e.id, e.state, e.frames});
        out.replay = menus.replays().focus();
        break;
    case Place::Results:
        out.score = menus.after_game().score();
        out.outcome = menus.outcome();
        break;
    default: break;
    }
    if (out.place == Place::Results || (out.place == Place::Play && out.playing != Go::Replay)) {
        const auto game = menus.game();
        out.match.emplace();
        out.match->stage = game.stage;
        for (int i = 0; i < PORTS; ++i) out.match->players[i] = player_panel(i, game.players[i]);
    }
    return out;
}
} // namespace presentation
