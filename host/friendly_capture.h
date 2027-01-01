// SPDX-License-Identifier: GPL-3.0-or-later
// Local Legacy versus. One capture per committed Go::Game including skip.
// The host retains the menus and provides the actual terminal observation.
// Never infer an outcome from a script limit, disconnect or driver exit.
#pragma once
#include "../game/modes/replay.h"
#include "../game/presentation/menus.h"

namespace host::menu {
struct FriendlyResult {
    presentation::Go next;
    bool replay_write_failed;
};

class FriendlyCapture {
    presentation::Menus& menus;
    std::shared_ptr<const presentation::FriendlyLaunch> launch;
    std::optional<modes::ConfirmedReplay> recording;
    uint64_t origin, last;
    driver::Hashes terminal{};

public:
    // before is the completed driver frame immediately before this game.
    // match is the canonical private start identity used for replay playback.
    FriendlyCapture(presentation::Menus& owner, const modes::StageRun& stage,
                    const std::string& match, uint64_t before)
        : menus(owner), launch(owner.friendly_launch()), origin(before), last(before) {
        const auto& cp = stage.checkpoint();
        if (!launch || cp.history.empty() || cp.session.profile != presentation::Profile::Legacy ||
            cp.session.build != launch->build || cp.session.seed != launch->seed ||
            cp.session.alternates != launch->alternates || cp.history.back().result != owner.game().stage ||
            modes::replay_settings(stage, match).empty()) return;
        recording.emplace(stage, match);
    }
    FriendlyCapture(const FriendlyCapture&) = delete;
    FriendlyCapture& operator=(const FriendlyCapture&) = delete;
    bool ready() const { return recording && launch == menus.friendly_launch(); }
    // Feed the exact committed pads stepped by the driver, not raw device
    // state. No observations from speculative frames or failed steps.
    bool confirm(uint64_t frame, const driver::Pads& pads, const driver::Hashes& hashes) {
        if (!ready() || frame <= origin || frame - origin > presentation::replay_file::most_frames ||
            !recording->confirm(int(frame - origin), pads, hashes.memory)) {
            recording.reset();
            return false;
        }
        last = frame;
        terminal = hashes;
        return true;
    }
    // One attempt. On abort, discard the capture without publishing a game.
    // The final raw pads are a separate menu sample (including missing P2).
    std::optional<FriendlyResult> complete(presentation::Outcome winner, uint64_t frame,
                                          const driver::Hashes& hashes, const driver::Pads& raw) {
        using presentation::Outcome;
        if (!ready() || frame != last || last == origin || hashes != terminal ||
            (winner != Outcome::PlayerOne && winner != Outcome::PlayerTwo && winner != Outcome::Tie)) {
            recording.reset();
            return {};
        }
        auto game = recording->finish(int(last - origin));
        recording.reset();
        if (!game) return {};
        const auto next = menus.ended(winner, raw, std::move(*game));
        return FriendlyResult{next, menus.replays().pending_autosave()};
    }
};
} // namespace host::menu
