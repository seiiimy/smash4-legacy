// SPDX-License-Identifier: GPL-3.0-or-later
// The way through all menus, from the title to a game and back. See docs/presentation/MENUS.md.
#pragma once
#include "friendlies.h"
#include "options.h"
#include "outfits.h"
#include "replays.h"
#include <memory>

namespace presentation {
enum class Place { Closed, Title, Main, Options, Replays, Fighters, Stages, Play, Results };
enum class MainEntry { Versus, Practice, Options, Replays };    // of the main menu
constexpr int ENTRIES = 4;
enum class Go { Stay, Moved, Game, Practice, Replay };      // the last three: the host starts what game() says

struct Sources {
    Catalog& fighters;
    StageCatalog& stages;
    OptionStore& options;
    ReplayStore& replays;
};
struct SessionSetup {
    std::string build;
    std::array<std::string, PORTS> names;                   // tags, empty for a guest
    Alternates alternates = Alternates::On;
    FriendlySettings friendlies;
    uint32_t seed = 0;
    bool competitive = false, autosave = true;
    Profile profile = Profile::Legacy;
};
struct Matchup {
    std::array<View, PORTS> players;
    StagePick stage;
};

// A new identity even on an instantaneous rematch on the same stage.
// Local to this menu instance, never part of the descriptor or replay.
struct FriendlyLaunch {
    std::string build;
    uint32_t seed;
    Alternates alternates;
};

class Menus {
    StageCatalog* stage_source = nullptr;                   // null unless a Legacy session is open
    SessionSetup setup;
    MenuPads pads;
    OutfitSelect outfits;
    StageSelect stages;
    Friendlies friendlies;
    OptionsMenu settings;
    Replays recordings;
    Place at = Place::Closed;
    MainEntry entry = MainEntry::Versus;
    bool stages_open = false, replaying = false, practicing = false;
    bool stage_open_failed = false;
    // Keep the already drawn stage and original settings only for a refused
    // results rematch. The host must still validate the new launch in full.
    struct Retry { Matchup picks; MatchSettings settings; };
    std::optional<Retry> retry;
    bool rematch = false, sample_after_load = false;
    int refused_port = -1;
    Matchup launched;
    std::shared_ptr<const FriendlyLaunch> active_friendly;
    std::optional<MatchSettings> launched_settings;         // taken with it, and kept for its rematches
    Outcome result = Outcome::NoContest;                    // of the last versus game

    // Keep the panels connected on every screen without interpreting menu
    // presses as outfit changes. Fighter select consumes its own input once.
    void connections(const MenuInput& input) {
        MenuInput only{};
        only.plugged = input.plugged;
        outfits.tick(only);
    }

    Go to(Place place) {
        at = place;
        return Go::Moved;
    }
    bool offered(MainEntry e) const { return e != MainEntry::Practice || !setup.competitive; }
    // A versus game needs both players. In practice everyone who holds a controller is enough.
    bool ready() const {
        int plugged = 0, confirmed = 0;
        for (int i = 0; i < PORTS; ++i) {
            const auto v = outfits.view(i);
            plugged += v.plugged;
            confirmed += v.plugged && v.confirmed;
        }
        return confirmed && confirmed == plugged && (practicing || plugged == PORTS);
    }
    Go play(bool from_results = false) {
        retry.reset();
        refused_port = -1;
        rematch = from_results;
        at = Place::Play;
        if (!practicing && !setup.competitive)
            active_friendly = std::make_shared<const FriendlyLaunch>(FriendlyLaunch{setup.build, setup.seed, setup.alternates});
        return practicing ? Go::Practice : Go::Game;
    }
    Go follow(Next next) {
        switch (next) {
        case Next::None: return Go::Stay;
        case Next::Results: return to(Place::Results);
        case Next::Select: return to(Place::Fighters);
        case Next::Game: launched.stage = friendlies.stage(); return play(true);
        }
        return Go::Stay;
    }
    Go title(uint32_t pressed) { return pressed == MENU_CONFIRM || pressed == MENU_RANDOM ? to(Place::Main) : Go::Stay; }
    bool bind_players() { return settings.bind_players(outfits.tags()); }
    Go options_frame(const MenuInput& input) {
        // Start cycles this seat's configured tag, the other tag if free,
        // then guest. Read both seats before resolving simultaneous requests.
        bool changed = false;
        if (has_tag_shortcuts() && (input.pressed[0] == MENU_RANDOM || input.pressed[1] == MENU_RANDOM)) {
            const auto before = outfits.tags();
            auto next = before;
            for (int i = 0; i < PORTS; ++i) {
                if (!input.plugged[i] || input.pressed[i] != MENU_RANDOM) continue;
                const auto& own = setup.names[i];
                const auto& other = setup.names[1-i];
                next[i].clear();
                if (before[i].empty() && !own.empty() && own != before[1-i]) next[i] = own;
                else if ((before[i].empty() || before[i] == own) && other != before[1-i]) next[i] = other;
            }
            // Two guests requesting the same tag must retry individually.
            if (next[0].empty() || next[0] != next[1]) {
                for (int i = 0; i < PORTS; ++i)
                    if (next[i] != before[i]) changed |= outfits.set_tag(i, next[i]);
            }
        }
        // The host can also change a tag while this screen stays open.
        // Bind before any edits or saving so they go to the displayed name.
        if (!bind_players()) return Go::Stay;
        const auto events = settings.tick(input);
        for (auto e : events) if (e == Event::Back) return to(Place::Main);
        return changed || std::count(events.begin(), events.end(), Event::None) != PORTS ? Go::Moved : Go::Stay;
    }
    Go main_menu(uint32_t pressed) {
        switch (pressed) {
        case MENU_UP:
        case MENU_DOWN:
            do entry = MainEntry((int(entry) + (pressed == MENU_UP ? ENTRIES - 1 : 1)) % ENTRIES); while (!offered(entry));
            return Go::Moved;
        case MENU_CANCEL: return to(Place::Title);
        case MENU_CONFIRM: break;
        default: return Go::Stay;
        }
        if (entry == MainEntry::Options) return bind_players() ? to(Place::Options) : Go::Stay;
        if (entry == MainEntry::Replays) {
            recordings.refresh();
            return to(Place::Replays);
        }
        practicing = entry == MainEntry::Practice;
        return to(Place::Fighters);
    }
    Go fighter_select(const MenuInput& input, uint32_t pressed) {
        // With both original players locked, A was otherwise idle. Retry
        // before processing edits so a confirming press cannot start play.
        if (pressed == MENU_CONFIRM && can_retry_rematch() &&
            std::find(input.plugged.begin(), input.plugged.end(), false) == input.plugged.end() &&
            can_record_next()) {
            launched = retry->picks;
            for (int i = 0; i < PORTS; ++i) launched.players[i] = outfits.view(i);
            launched_settings = retry->settings;
            return play(true);
        }
        const auto events = outfits.tick(input);
        for (auto e : events) if (e == Event::Cancel || e == Event::Back) {
            retry.reset();
            refused_port = -1;
        }
        for (auto e : events) if (e == Event::Back) return to(Place::Main);
        if (pressed == MENU_RANDOM && ready()) {
            // Opened once, so the cursor stays where it was. Without a stage to offer nobody leaves.
            if (!stages_open) {
                stages_open = stages.open(*stage_source, setup.alternates, setup.seed);
                stage_open_failed = !stages_open;
            }
            if (stages_open) return to(Place::Stages);
        }
        return std::count(events.begin(), events.end(), Event::None) == PORTS ? Go::Stay : Go::Moved;
    }
    // Never let the next friendly replace a retryable autosave. B still
    // leaves, X in Replays still saves it, and disabling autosave explicitly
    // returns to manual retention. No I/O on idle, held or disconnected frames.
    bool waiting_for_replay() const {
        return !setup.competitive && setup.friendlies.rotation != Rotation::Off &&
               recordings.pending_autosave();
    }
    bool can_record_next() {
        return !waiting_for_replay() || recordings.save_previous() == Kept::Saved;
    }
    Go stage_select(const MenuInput& input, uint32_t pressed) {
        // Refresh connections before consuming Confirm or advancing the random pool.
        // Stage buttons must never change the fighters' picks.
        if (!ready()) return to(Place::Fighters);
        // Leaving results for fighter select must not sidestep retention.
        // Check before stage selection consumes its own random draw.
        if (!practicing && (pressed == MENU_CONFIRM || pressed == MENU_RANDOM) && !can_record_next())
            return Go::Stay;
        const auto event = stages.tick(input);
        if (event == Event::Back) return to(Place::Fighters);
        if (event != Event::Confirm) return event == Event::None ? Go::Stay : Go::Moved;
        // A fresh launch adopts the latest tags. Results rematches keep
        // the settings that accompanied the original fighter picks.
        if (!bind_players() || !friendlies.open(stages.offered(), stages.pick(), setup.friendlies, setup.seed, setup.competitive))
            return to(Place::Fighters);
        launched = {{outfits.view(0), outfits.view(1)}, stages.pick()};
        launched_settings = settings.snapshot();
        return play();
    }

public:
    // Everything starts over. In Vanilla nothing is read and every call below does nothing.
    bool open(const Sources& from, const SessionSetup& session) {
        if (session.profile == Profile::Legacy &&
            (session.friendlies.rotation < Rotation::Off || session.friendlies.rotation > Rotation::RoundRobin))
            return false;
        Menus next;
        next.setup = session;
        if (!next.outfits.open(from.fighters, session.profile) || !next.settings.open(from.options, session.names, session.profile) ||
            !next.recordings.open(from.replays, session.build, session.autosave, session.profile)) return false;
        if (session.profile == Profile::Legacy) {
            for (int i = 0; i < PORTS; ++i) next.outfits.set_tag(i, session.names[i]);
            next.stage_source = &from.stages;
            next.at = Place::Title;
        }
        *this = std::move(next);
        return true;
    }
    // Every menu frame, with committed pads. Not during a game.
    Go frame(const driver::Pads& raw) {
        if (at == Place::Closed || at == Place::Play) return Go::Stay;
        auto input = pads.read(raw);
        // The committed sample predates file I/O. Seed both seats once
        // more to absorb Start, A or stick motions during a slow load.
        if (std::exchange(sample_after_load, false)) input.pressed = {};
        if (at != Place::Fighters) connections(input);
        uint32_t pressed = 0;                               // both controllers together, for the shared screens
        for (int i = 0; i < PORTS; ++i) if (input.plugged[i]) pressed |= input.pressed[i];
        switch (at) {
        case Place::Title: return title(pressed);
        case Place::Main: return main_menu(pressed);
        case Place::Fighters: return fighter_select(input, pressed);
        case Place::Stages: return stage_select(input, pressed);
        case Place::Results:
            if (friendlies.requests_game(input) && !can_record_next()) return Go::Stay;
            return follow(friendlies.tick(input));
        case Place::Options: return options_frame(input);
        case Place::Replays:
            switch (recordings.tick(input)) {
            case Event::Back: return to(Place::Main);
            case Event::Preview: return Go::Moved;
            case Event::Confirm: replaying = true; at = Place::Play; return Go::Replay;
            default: return Go::Stay;
            }
        default: return Go::Stay;
        }
    }
    // Synchronous host refusal before the game starts. Never call this
    // from a delayed callback, or for a game that actually ran. Preserve
    // both picks, any previous result and replay, and consume held inputs.
    Go cancel_launch(const driver::Pads& raw, int port = -1) {
        if (at != Place::Play || replaying) return Go::Stay;
        pads = {};
        connections(pads.read(raw));
        active_friendly.reset();
        if (rematch && launched_settings) retry = Retry{launched, *launched_settings};
        rematch = false;
        refused_port = port >= 0 && port < PORTS ? port : -1;
        sample_after_load = true;
        launched = {};
        launched_settings.reset();
        return to(Place::Fighters);
    }
    // Once, when what Go started is over. A recording is saved for a versus game only.
    Go ended(Outcome outcome, const driver::Pads& raw, Recording recording = {}) {
        if (at != Place::Play) return Go::Stay;
        pads = {};
        const auto input = pads.read(raw);                  // what is still held from the game is not a press
        connections(input);
        if (std::exchange(replaying, false)) return to(Place::Replays);
        if (practicing) return to(Place::Fighters);
        active_friendly.reset();
        recordings.finished(std::move(recording));
        result = outcome;
        return follow(friendlies.finished(outcome, input, !waiting_for_replay()));
    }

    Place place() const { return at; }
    MainEntry focus() const { return entry; }
    // On fighter select: whether it is for practice, and whether Start goes on to the stages.
    bool practice() const { return at == Place::Fighters && practicing; }
    bool can_continue() const { return at == Place::Fighters && !stage_open_failed && ready(); }
    bool can_retry_stages() const { return at == Place::Fighters && stage_open_failed && ready(); }
    int refused_seat() const { return at == Place::Fighters ? refused_port : -1; }
    bool can_retry_rematch() const {
        if (!retry || !can_continue() || practicing || setup.competitive) return false;
        for (int i = 0; i < PORTS; ++i) {
            const auto current = outfits.view(i);
            const auto& original = retry->picks.players[i];
            // A replacement outfit is fine, a different set of players is not.
            if (current.focus != original.focus || current.tag != original.tag ||
                current.team != original.team || current.glow != original.glow) return false;
        }
        return true;
    }
    bool practice_available() const { return at == Place::Main && offered(MainEntry::Practice); }
    bool has_tag_shortcuts() const { return !setup.names[0].empty() || !setup.names[1].empty(); }
    Matchup game() const {
        if (at == Place::Results || (at == Place::Play && !replaying)) return launched;
        return {{outfits.view(0), outfits.view(1)}, launched.stage};
    }
    // The settings of the game or practice that runs, and of its results. Nothing on any other screen, in a replay,
    // which brings its own, and in Vanilla.
    std::optional<MatchSettings> match_settings() const {
        if (at == Place::Results || (at == Place::Play && !replaying)) return launched_settings;
        return {};
    }
    // The screens themselves, for drawing and for the calls that are theirs alone.
    OutfitSelect& fighters() { return outfits; }
    StageSelect& stage_screen() { return stages; }
    OptionsMenu& options() { return settings; }
    // A callback retained by an old match must not end the current one.
    const std::shared_ptr<const FriendlyLaunch>& friendly_launch() const { return active_friendly; }
    bool replay_retry() const {
        return (at == Place::Results || (at == Place::Stages && !practicing)) && waiting_for_replay();
    }
    // Autosaves that are only in memory, for a warning. Only friendlies with a rotation wait for them, see replay_retry().
    int unsaved_replays() const { return at == Place::Play ? 0 : recordings.unsaved(); }
    Replays& replays() { return recordings; }
    const Friendlies& after_game() const { return friendlies; }
    Outcome outcome() const { return result; }              // for the results. NoContest before the first game
    // The same, only to look at. preview.h needs nothing else.
    const OutfitSelect& fighters() const { return outfits; }
    const StageSelect& stage_screen() const { return stages; }
    const OptionsMenu& options() const { return settings; }
    const Replays& replays() const { return recordings; }
    // What the host is running in Place::Play, as the Go that started it. Stay otherwise.
    Go playing() const {
        return at != Place::Play ? Go::Stay : replaying ? Go::Replay : practicing ? Go::Practice : Go::Game;
    }
};
} // namespace presentation
