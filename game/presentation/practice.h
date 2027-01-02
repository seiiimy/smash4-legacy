// SPDX-License-Identifier: GPL-3.0-or-later
// Controls for the offline training in game/training.h. See docs/presentation/PRACTICE.md.
#pragma once
#include "practice_step.h"
#include <utility>
#include "../training.h"
#include <iterator>

namespace presentation {
enum class Show { Status, Inputs, Hitboxes, Collision, Ledges, Camera, Trails, Rate };
// What only the host can change in the guest or on the screen.
struct PracticeHost : gameplay::TrainingHost {
    virtual void lock_camera(bool on) = 0;
    virtual void show(Show what, bool on) = 0;
    // Drop cached trails and timing samples after a restore or on teardown.
    virtual void clear_practice_history() {}
};
struct Control { const char* id; int count; };
// The rows of the practice menu. The last eight are Show, in its order.
inline constexpr Control practice_controls[] = {
    {"percent_1", 1000}, {"percent_2", 1000}, {"shield_1", 2}, {"shield_2", 2}, {"cpu_tech", 5}, {"camera_lock", 2},
    {"status", 2}, {"inputs", 2}, {"hitboxes", 2}, {"collision", 2}, {"ledges", 2}, {"camera", 2}, {"trails", 2}, {"frame_rate", 2}};

class Practice {
public:
    enum class Step { Played, Frozen, Failed, Closed };
private:
    static constexpr int ROWS = int(std::size(practice_controls)), SHIELD = 2, TECH = 4, LOCK = 5, SHOWS = 6;
    static_assert(PORTS == 2 && ROWS - SHOWS == int(Show::Rate) + 1);
    gameplay::Training* training = nullptr;    // null in a competitive or Vanilla session
    PracticeHost* host = nullptr;
    // The standalone preview links no driver. Only a real session supplies
    // the callback that records edits at the current simulation frame.
    bool (*edit)(gameplay::Training&, PracticeHost&, int, int) = nullptr;
    bool preview = false;
    std::array<int, ROWS> values{};
    practice_input::FrameStep step;
    std::optional<MatchSettings> mapping;
    int row = 0;

    bool set(int at, int value) {
        if (preview) {
            values[at] = value;
            return true;
        }
        if (at < TECH) {
            if (!edit(*training, *host, at, value)) return false;
        } else if (at == TECH) training->state.cpu = gameplay::Tech(value);
        else if (at == LOCK) host->lock_camera(value);
        else {
            if (at == SHOWS) training->state.show_status = value;
            host->show(Show(at - SHOWS), value);
        }
        values[at] = value;
        return true;
    }
    void reread() {
        for (int i = 0; i < PORTS; ++i) {
            values[i] = training->state.percent[i];
            values[SHIELD + i] = training->state.shield[i];
        }
        values[TECH] = int(training->state.cpu);
        values[SHOWS] = training->state.show_status;
        host->show(Show::Status, values[SHOWS]);
    }

public:
    bool open_preview(bool competitive, Profile profile) {
        close();
        if (competitive || profile != Profile::Legacy) return false;
        preview = true;
        values[SHOWS] = gameplay::TrainingState{}.show_status;
        return true;
    }
    // After Training::start. False in a competitive or Vanilla session, where every call here does nothing.
    // With a committed settings snapshot, pass RAW pads to frame(). The
    // snapshot is copied once. Never apply the host mapper a second time.
    bool open(gameplay::Training& trainer, PracticeHost& source, bool competitive,
              Profile profile = Profile::Legacy, std::optional<MatchSettings> controls = {}) {
        close();
        if (competitive || profile != Profile::Legacy) return false;
        if (controls) for (const auto& player : controls->players)
            for (auto button : player.buttons) if (button >= std::size(remappable)) return false;
        mapping = std::move(controls);
        training = &trainer;
        host = &source;
        edit = [](gameplay::Training& session, PracticeHost& target, int at, int value) {
            return at < SHIELD ? session.percent(target, at, value)
                               : session.endless_shield(target, at - SHIELD, value != 0);
        };
        reread();
        return true;
    }
    // Turns off everything that is on, so nothing of it is left for a match.
    void close() {
        if (training) for (int i = SHIELD; i < ROWS; ++i) if (values[i]) {
            // After a failed step no more edits can be recorded.
            if (!set(i, 0) && i < TECH) {
                host->endless_shield(i - SHIELD, false);
                training->state.shield[i - SHIELD] = false;
            }
        }
        if (host) host->clear_practice_history();
        *this = {};
    }
    bool opened() const { return training || preview; }
    bool frozen() const { return step.frozen(); }
    bool showing(Show what) const {
        return what >= Show::Status && what <= Show::Rate && values[SHOWS + int(what)] != 0;
    }

    void panel_sample(const driver::Pads& pads) {
        if (training) step.panel_sample(pads);
    }

    // Every display frame, in place of Training::step. Start freezes and goes on. While frozen Z plays one frame,
    // and held it plays slowly. The game never sees that Start, nor the Z that moved the frame.
    Step frame(driver::Pads pads, bool tech_now = false) {
        if (!training) return Step::Closed;
        if (!step.advance(pads, mapping.has_value())) return Step::Frozen;
        // Only raw Z advances a frame. A gameplay binding that produces
        // Z is still a guest action. CPU tech and tape playback are already
        // in guest space and must not be mapped.
        if (mapping) for (int i = 0; i < PORTS; ++i)
            pads.player[i] = mapping->remap(i, pads.player[i]);
        return training->practice(pads, 1, tech_now) ? Step::Played : Step::Failed;
    }
    bool save(unsigned slot) { return training && training->save(slot); }
    gameplay::Training::Loaded load(unsigned slot) {
        using Loaded = gameplay::Training::Loaded;
        if (!training) return Loaded::Missing;
        const auto result = training->load(slot, host);
        if (result != Loaded::Missing) {
            step.restored();
            host->clear_practice_history();
            reread();
        }
        return result;
    }

    // The practice menu. Left and right change a value, and L and R change a percent by ten.
    Event tick(const MenuInput& input) {
        if (!opened()) return Event::None;
        uint32_t pressed = 0;
        for (int i = 0; i < PORTS; ++i) if (input.plugged[i]) pressed |= input.pressed[i];
        const auto change = [&](int by) {
            const int count = practice_controls[row].count;
            return set(row, (values[row] + by + count) % count) ? Event::Preview : Event::None;
        };
        switch (pressed) {
        case MENU_UP: row = (row + ROWS - 1) % ROWS; return Event::Preview;
        case MENU_DOWN: row = (row + 1) % ROWS; return Event::Preview;
        case MENU_LEFT: return change(-1);
        case MENU_RIGHT: return change(1);
        case MENU_JUMP: return row < SHIELD ? change(10) : Event::None;
        case MENU_JUMP_BACK: return row < SHIELD ? change(-10) : Event::None;
        case MENU_CANCEL: return Event::Back;
        }
        return Event::None;
    }
    const char* view() const { return opened() ? practice_controls[row].id : ""; }
    int value(const std::string& id) const {
        for (int i = 0; opened() && i < ROWS; ++i) if (id == practice_controls[i].id) return values[i];
        return -1;
    }
};
} // namespace presentation
