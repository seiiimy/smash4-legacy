// SPDX-License-Identifier: GPL-3.0-or-later
// Controls for the offline training in game/training.h. See docs/presentation/PRACTICE.md.
#pragma once
#include "options.h"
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

namespace practice_input {
// Track physical holds, including trigger travel short of a digital click.
inline uint32_t held(const os::Pad& pad) {
    auto bits = pad.buttons;
    if (pad.left_trigger > 0) bits |= os::PAD_L;
    if (pad.right_trigger > 0) bits |= os::PAD_R;
    return bits;
}
inline void suppress(os::Pad& pad, uint32_t mask) {
    pad.buttons &= ~mask;
    if (mask & os::PAD_L) pad.left_trigger = 0;
    if (mask & os::PAD_R) pad.right_trigger = 0;
}
} // namespace practice_input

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
    std::array<uint32_t, PORTS> before{};      // Start and Z of the last frame
    std::array<os::PadKind, PORTS> previous_kind{};
    std::array<uint32_t, PORTS> blocked{};
    std::optional<MatchSettings> mapping;
    std::array<bool, PORTS> seen{};
    bool sampled = false;
    int row = 0, slow = 0;
    bool stopped = false;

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
    bool frozen() const { return stopped; }
    bool showing(Show what) const {
        return what >= Show::Status && what <= Show::Rate && values[SHOWS + int(what)] != 0;
    }

    // Observe releases while the panel owns the raw controls. Do not
    // toggle pause, step, or retain repeat time from before the panel.
    void panel_sample(const driver::Pads& pads) {
        if (!training) return;
        slow = 0;
        for (int i = 0; i < PORTS; ++i) {
            const auto& pad = pads.player[i];
            const bool valid = pad.kind != os::PadKind::None && pad.kind <= os::PadKind::GameCube;
            previous_kind[i] = valid ? pad.kind : os::PadKind::None;
            seen[i] |= valid;
            before[i] = valid ? pad.buttons & (os::PAD_PLUS | os::PAD_ZR) : 0;
            blocked[i] = before[i];
        }
        sampled = true;
    }

    // Every display frame, in place of Training::step. Start freezes and goes on. While frozen Z plays one frame,
    // and held it plays slowly. The game never sees that Start, nor the Z that moved the frame.
    Step frame(driver::Pads pads, bool tech_now = false) {
        if (!training) return Step::Closed;
        bool start = false, z = false, held = false;
        for (int i = 0; i < PORTS; ++i) {
            auto& pad = pads.player[i];
            if (pad.kind == os::PadKind::None || pad.kind > os::PadKind::GameCube) pad = {};
            // A replacement may arrive holding Start or Z. Ignore each until
            // released, including the slow-step repeat while frozen.
            const auto physical = practice_input::held(pad);
            if (sampled && pad.kind != previous_kind[i]) {
                blocked[i] = physical & (os::PAD_PLUS | os::PAD_ZR);
                // In a mapped session a held action on a returning pad
                // must not turn into a different, fresh guest press.
                if (mapping && seen[i])
                    for (auto button : remappable) blocked[i] |= physical & button;
            }
            seen[i] |= pad.kind != os::PadKind::None;
            previous_kind[i] = pad.kind;
            blocked[i] &= physical;
            practice_input::suppress(pad, blocked[i]);
            const uint32_t now = pad.buttons & (os::PAD_PLUS | os::PAD_ZR), fresh = now & ~before[i];
            start |= bool(fresh & os::PAD_PLUS);
            z |= bool(fresh & os::PAD_ZR);
            held |= bool(now & os::PAD_ZR);
            before[i] = now;
        }
        sampled = true;
        if (start) stopped = !stopped;
        constexpr int wait = 20, every = 4;
        slow = stopped && held && !start ? slow + 1 : 0;
        if (z) slow = 0;
        if (stopped && (start || !(z || (slow >= wait && (slow - wait) % every == 0)))) return Step::Frozen;
        for (int i = 0; i < PORTS; ++i) {
            auto& buttons = pads.player[i].buttons;
            // A held step button must not suppress the other seat's next Z.
            if (start) blocked[i] |= buttons & os::PAD_ZR;
            buttons &= ~(os::PAD_PLUS | (stopped ? uint32_t(os::PAD_ZR) : blocked[i]));
        }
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
            slow = 0;
            for (int i = 0; i < PORTS; ++i) blocked[i] |= before[i];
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
