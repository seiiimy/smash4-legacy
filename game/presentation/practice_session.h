// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "practice_screen.h"

namespace presentation {
// Supplied from the live session, including on the first frame of a mode change.
struct PracticeMode {
    Profile profile = Profile::Vanilla;
    bool offline_training = false, online = false, tournament = false, competitive = false;

    bool allowed() const {
        return offline_training && profile == Profile::Legacy && !online && !tournament && !competitive;
    }
};

// Open after Training::start. Call either menu() or frame() per display tick,
// never both. Draw practice_screen(controls()) while the menu is visible.
// Close before replacing the guest or destroying the host.
class PracticeSession {
    Practice practice;
    MenuPads reader;
    bool visible = false;
    std::string feedback;
    std::array<uint32_t, PORTS> consumed{};
    std::array<bool, PORTS> stick{};
    static bool deflected(const os::Pad& pad) {
        return std::abs(pad.left_x) >= .3f || std::abs(pad.left_y) >= .3f;
    }

    MenuInput panel_input(const driver::Pads& pads) {
        const auto input = reader.read(pads);
        practice.panel_sample(pads);
        for (int i = 0; i < PORTS; ++i) {
            // Returning from the menu while holding B, Start or a direction
            // must not turn that same press into a guest action.
            consumed[i] = input.plugged[i] ? practice_input::held(pads.player[i]) : 0;
            stick[i] = input.plugged[i] && deflected(pads.player[i]);
        }
        return input;
    }

    bool active(PracticeMode mode) {
        if (!mode.allowed()) close();
        return practice.opened();
    }
public:
    // Pass Menus::match_settings() from the committed practice launch.
    // Both menu() and frame() consume the original physical samples.
    bool open(gameplay::Training& training, PracticeHost& host, PracticeMode mode,
              std::optional<MatchSettings> controls = {}) {
        close();
        return mode.allowed() && practice.open(training, host, false, mode.profile, std::move(controls));
    }
    void close() {
        practice.close();
        reader = {};
        hide();
        consumed = {};
        stick = {};
    }
    const Practice& controls() const { return practice; }

    // Host can open the panel from play or pause. Back preserves the
    // previous freeze state. No game tick runs while the panel owns input.
    bool show(PracticeMode mode) {
        visible = active(mode);
        feedback.clear();
        return visible;
    }
    void hide() {
        visible = false;
        feedback.clear();
    }
    std::vector<Sprite> screen(PracticeMode mode) {
        if (!active(mode) || !visible) return {};
        auto out = practice_screen(practice, feedback);
        screens::Page actions;
        actions.text("X Save   Y Restore   Slot 1", 530, 676, 520, 34);
        out.insert(out.end(), actions.out.begin(), actions.out.end());
        return out;
    }

    Event menu(PracticeMode mode, const driver::Pads& pads) {
        if (!active(mode)) return Event::None;
        const auto input = panel_input(pads);
        if (visible) {
            uint32_t actions = 0;
            for (int i = 0; i < PORTS; ++i)
                if (input.plugged[i]) actions |= input.pressed[i];
            if (actions) feedback.clear();
            if (actions == MENU_NEXT || actions == MENU_PREVIOUS) {
                if (actions == MENU_NEXT) {
                    feedback = save(mode, 0) ? "Saved" : "Save failed";
                } else {
                    using Loaded = gameplay::Training::Loaded;
                    switch (load(mode, 0)) {
                    case Loaded::Missing: feedback = "Unavailable"; break;
                    case Loaded::Failed: feedback = "Restore failed"; break;
                    case Loaded::Checkpoint:
                    case Loaded::Replayed: feedback = "Restored"; break;
                    }
                }
                return Event::Preview;
            }
        }
        const auto event = practice.tick(input);
        if (event == Event::Back) hide();
        return event;
    }
    Practice::Step frame(PracticeMode mode, driver::Pads pads, bool tech_now = false) {
        if (!active(mode)) return Practice::Step::Closed;
        if (visible) {
            panel_input(pads); // No edits or guest steps, but remember releases.
            return Practice::Step::Frozen;
        }
        const auto input = reader.read(pads); // Seed edges before entering the menu.
        for (int i = 0; i < PORTS; ++i) {
            auto& pad = pads.player[i];
            if (!input.plugged[i] || input.initial[i]) {
                consumed[i] = 0;
                stick[i] = false;
            }
            consumed[i] &= practice_input::held(pad);
            practice_input::suppress(pad, consumed[i]);
            if (!deflected(pad)) stick[i] = false;
            if (stick[i]) pad.left_x = pad.left_y = 0;
        }
        return practice.frame(pads, tech_now);
    }
    bool save(PracticeMode mode, unsigned slot) {
        return active(mode) && practice.save(slot);
    }
    gameplay::Training::Loaded load(PracticeMode mode, unsigned slot) {
        return active(mode) ? practice.load(slot) : gameplay::Training::Loaded::Missing;
    }
};
} // namespace presentation
