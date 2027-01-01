// SPDX-License-Identifier: GPL-3.0-or-later
// What follows a game: results, another game or fighter select. See docs/presentation/FRIENDLIES.md.
#pragma once
#include "stages.h"

namespace presentation {
enum class Rotation { Off, Same, Random, RoundRobin };
enum class Outcome { PlayerOne, PlayerTwo, Tie, NoContest };
enum class Next { None, Results, Game, Select };
struct Score {
    std::array<int, PORTS> wins{};
    int ties = 0;
    bool operator==(const Score&) const = default;
};
struct FriendlySettings { Rotation rotation = Rotation::Off; bool skip_results = false; };

class Friendlies {
    std::vector<StagePick> pool;          // empty unless a Legacy session is open
    FriendlySettings active;              // what applies now, which in competition is nothing
    std::mt19937 random;
    StagePick current;
    int place = 0;                        // of the current stage in the pool
    Score tally;
    bool results = false;

    static uint32_t together(const std::array<uint32_t, PORTS>& presses, const MenuInput& input) {
        uint32_t all = 0;
        for (int i = 0; i < PORTS; ++i) if (input.plugged[i]) all |= presses[i];
        return all;
    }
    static bool everyone(const MenuInput& input) {
        return std::find(input.plugged.begin(), input.plugged.end(), false) == input.plugged.end();
    }
    Next again() {
        results = false;
        if (active.rotation == Rotation::Off) return Next::Select;
        if (active.rotation == Rotation::Random) place = int(random() % pool.size());
        if (active.rotation == Rotation::RoundRobin) place = (place + 1) % int(pool.size());
        if (active.rotation != Rotation::Same) current = pool[place];
        return Next::Game;
    }

public:
    // When the first game starts, on the stage that was picked. The pool is what may follow, in order.
    // A competitive session never uses the settings. They are passed by value, so nothing here can change them.
    bool open(std::vector<StagePick> stages, const StagePick& first, FriendlySettings settings, uint32_t seed,
              bool competitive, Profile profile = Profile::Legacy) {
        if (profile != Profile::Legacy && profile != Profile::Vanilla) return false;
        if (settings.rotation < Rotation::Off || settings.rotation > Rotation::RoundRobin) return false;
        Friendlies next;
        if (profile == Profile::Legacy) {
            if (first.stage.empty() || first.variant.empty() || stages.empty()) return false;
            for (const auto& s : stages) if (s.stage.empty() || s.variant.empty()) return false;
            next.pool = std::move(stages);
            // Random rotation must agree across catalogs. Round robin follows menu order.
            if (!competitive && settings.rotation == Rotation::Random)
                std::sort(next.pool.begin(), next.pool.end(), [](const StagePick& a, const StagePick& b) {
                    return a.stage == b.stage ? a.variant < b.variant : a.stage < b.stage;
                });
            next.current = first;
            // StageSelect::offered lists only legal looks. An alternate starts
            // at its stage's slot unless the pool lists that variant itself.
            // Local preview files never affect rotation. Hidden stages start at the beginning.
            next.place = -1;
            for (int i = 0; i < int(next.pool.size()); ++i) {
                const auto& entry = next.pool[i];
                if (entry.stage != first.stage) continue;
                if (entry.variant == first.variant) {
                    next.place = i;
                    break;
                }
                if (entry.variant == "legal") next.place = i;
            }
            if (!competitive) next.active = settings;
            next.random.seed(seed);
        }
        *this = std::move(next);
        return true;
    }
    // Once per game, when it ends. A tie is a game like any other. A game that was called off does not count.
    Next finished(Outcome outcome, const MenuInput& input, bool allow_skip = true) {
        if (pool.empty() || results) return Next::None;
        if (outcome == Outcome::Tie) ++tally.ties;
        if (outcome == Outcome::PlayerOne || outcome == Outcome::PlayerTwo) ++tally.wins[int(outcome)];
        // Holding B leaves an endless run. A missing controller stops it at the results.
        if (active.skip_results && active.rotation != Rotation::Off) {
            if (together(input.held, input) & MENU_CANCEL) return Next::Select;
            if (allow_skip && everyone(input)) return again();
        }
        results = true;
        return Next::Results;
    }
    // A failed save may defer a rematch. Do not consume a rotation draw
    // while waiting for both players and a fresh, unambiguous confirm.
    bool requests_game(const MenuInput& input) const {
        return results && active.rotation != Rotation::Off && everyone(input) &&
               together(input.pressed, input) == MENU_CONFIRM;
    }
    // Every menu frame while the results show. As on stage select, two different presses at once do nothing.
    Next tick(const MenuInput& input) {
        if (!results) return Next::None;
        const auto pressed = together(input.pressed, input);
        if (pressed == MENU_CANCEL) {
            results = false;
            return Next::Select;
        }
        if (active.rotation == Rotation::Off && pressed == MENU_CONFIRM) return again();
        return requests_game(input) ? again() : Next::None;
    }
    const StagePick& stage() const { return current; }    // of the game being played or about to start
    const Score& score() const { return tally; }
};
} // namespace presentation
