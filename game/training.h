// SPDX-License-Identifier: GPL-3.0-or-later
// Offline only. Long-lived slots are input tapes plus value state, never
// serialized native stacks. Driver checkpoints are a short-lived fast path.
#pragma once
#include "controls.h"
#include <array>
#include <string>
#include <vector>

namespace gameplay {
enum class Tech { Miss, InPlace, Left, Right, Random };
enum class Tint { Normal, Hitstun, Actionable };

constexpr Tint training_tint(bool enabled, bool hitstun, bool can_act) {
    return !enabled ? Tint::Normal : hitstun ? Tint::Hitstun : can_act ? Tint::Actionable : Tint::Normal;
}
// Percent is a guest write. Endless shield is a persistent host switch.
// Pass these callbacks only during an edit or load. No saved pointers.
struct TrainingHost {
    virtual ~TrainingHost() = default;
    virtual void percent(int port, int value) = 0;
    virtual void endless_shield(int port, bool on) = 0;
};
struct TrainingState {
    // Last menu choices, not a measurement of current fighter damage.
    std::array<int, driver::PLAYERS> percent{};
    std::array<bool, driver::PLAYERS> shield{};
    Controls controls{};
    Tech cpu = Tech::Miss;
    bool show_status = true;
    uint32_t sequence = 1;
    // One call per tech opportunity, on the simulation thread. Save the
    // sequence with the slot so loading a drill reproduces the same choice.
    os::Pad tech_input(os::PadKind kind) {
        auto action = cpu;
        if (action == Tech::Random) {
            sequence = sequence * 1664525u + 1013904223u;
            action = Tech(sequence >> 30);
        }
        os::Pad pad{kind};
        if (kind == os::PadKind::None || action == Tech::Miss) return pad;
        pad.buttons = os::PAD_R;
        if (action == Tech::Left) pad.left_x = -1;
        if (action == Tech::Right) pad.left_x = 1;
        return pad;
    }
};

class Training {
    struct Edit {
        uint64_t frame;
        int port, value;
        bool shield;
        void apply(TrainingHost& host) const {
            if (shield) host.endless_shield(port, value != 0);
            else host.percent(port, value);
        }
        bool operator==(const Edit&) const = default;
    };
    struct Slot {
        bool occupied = false;
        std::vector<driver::Pads> inputs;
        std::vector<Edit> edits;
        TrainingState state{};
        driver::Hashes hashes{};
        uint32_t pictures = 0;
        bool checkpoint = false;
    };
    // Replays can reboot long after the caller's path buffers have gone away.
    std::string image, game, saves, outfits, dash;
    os::Options startup{};  // Value settings only. Rebind the owned paths at each boot.
    std::vector<driver::Pads> tape;
    std::vector<Edit> edits;
    std::array<Slot, 4> slots{};
    bool active = false;

    void capture() {
        // A second save or a step can replace a capture without advancing
        // the frame. The guest hash need not reflect a pending menu edit.
        for (auto& s : slots)
            if (s.checkpoint && s.inputs.size() == tape.size() && s.edits != edits)
                s.checkpoint = false;
        driver::capture();
    }
    bool change(TrainingHost& host, int port, int value, bool shield) {
        if (!active || port < 0 || port >= driver::PLAYERS || driver::frame() != tape.size() ||
            value < 0 || value > (shield ? 1 : 999)) return false;
        edits.push_back({driver::frame(), port, value, shield});
        edits.back().apply(host);
        if (shield) state.shield[port] = value != 0;
        else state.percent[port] = value;
        return true;
    }
    bool boot() const {
        auto options = startup;
        options.game = game.empty() ? nullptr : game.c_str();
        options.saves = saves.empty() ? nullptr : saves.c_str();
        options.legacy_dash = dash.empty() ? nullptr : dash.c_str();
        options.legacy_outfits = outfits.empty() ? nullptr : outfits.c_str();
        return driver::start(image.c_str(), options);
    }
    static bool matches(const Slot& s) {
        return driver::frame() == s.inputs.size() && driver::pictures() == s.pictures && driver::hashes() == s.hashes;
    }
public:
    TrainingState state{};
    enum class Loaded { Missing, Checkpoint, Replayed, Failed };
    bool start(const char* path, const os::Options& options = {}) {
        // Practice cannot replay update-only or partial-archive probes. Reject
        // unsupported requests before discarding the current tape and slots.
        if (!path || !*path || options.probe_update_only || options.partial_archives ||
            (options.game && !*options.game) || (options.saves && !*options.saves) ||
            !options.valid_outfits() || !options.valid_landing()) return false;
        image = path;
        game = options.game ? options.game : "";
        saves = options.saves ? options.saves : "";
        outfits = options.legacy_outfits ? options.legacy_outfits : "";
        dash = options.legacy_dash ? options.legacy_dash : "";
        startup = options;
        startup.game = startup.saves = startup.legacy_outfits = startup.legacy_dash = nullptr;
        state = {};
        tape.clear();
        edits.clear();
        slots = {};
        return active = boot();
    }
    bool percent(TrainingHost& host, int port, int value) { return change(host, port, value, false); }
    bool endless_shield(TrainingHost& host, int port, bool on) { return change(host, port, on, true); }
    bool step(const driver::Pads& pads) {
        if (!active || driver::frame() != tape.size()) return false;
        capture();
        if (driver::step(pads) != driver::Step::Done) return active = false;
        state.controls.push(pads);
        tape.push_back(pads);
        return true;
    }
    // Produce a one-frame CPU input only on the caller's game-state signal.
    bool practice(driver::Pads pads, int cpu_slot, bool tech_now) {
        if (cpu_slot < 0 || cpu_slot >= driver::PLAYERS) return false;
        if (tech_now) pads.player[cpu_slot] = state.tech_input(pads.player[cpu_slot].kind);
        return step(pads);
    }
    bool save(unsigned index) {
        if (!active || index >= slots.size() || driver::frame() != tape.size()) return false;
        slots[index] = {true, tape, edits, state, driver::hashes(), driver::pictures(), true};
        capture();
        return true;
    }
    Loaded load(unsigned index, TrainingHost* host = nullptr) {
        if (index >= slots.size() || !slots[index].occupied) return Loaded::Missing;
        const Slot& s = slots[index];
        // A missing host must not destroy the active drill or silently
        // replay an edited slot as a pad-only recording.
        if (!host && (!edits.empty() || !s.edits.empty())) return Loaded::Failed;
        const bool quick = active && s.checkpoint && driver::restore(s.inputs.size()) && matches(s);
        if (quick) {
            // restore() discards every later capture. A new branch may
            // recapture its frame number with the same visible hashes,
            // but only the saved tape can recover the original branch.
            for (auto& slot : slots)
                if (slot.inputs.size() > s.inputs.size()) slot.checkpoint = false;
            // Checkpoint memory already contains the actual damage, which
            // can differ from the last menu choice. Only sync host switches.
            if (host) for (int i = 0; i < driver::PLAYERS; ++i)
                if (state.shield[i] != s.state.shield[i]) host->endless_shield(i, s.state.shield[i]);
        } else {
            active = false;
            for (auto& slot : slots) slot.checkpoint = false;
            if (host) for (int i = 0; i < driver::PLAYERS; ++i)
                if (state.shield[i]) host->endless_shield(i, false);
            state.shield = {};
            state.percent = {};
            if (!boot()) return Loaded::Failed;
            auto fail = [&] {
                if (host) for (int i = 0; i < driver::PLAYERS; ++i) host->endless_shield(i, false);
                return Loaded::Failed;
            };
            // Edits happen at the start of frame n. Include the boundary
            // after the last pad, even at frame zero or while frozen.
            auto edit = s.edits.begin();
            for (size_t n = 0; ; ++n) {
                while (edit != s.edits.end() && edit->frame == n) (edit++)->apply(*host);
                if (n == s.inputs.size()) break;
                if (driver::step(s.inputs[n]) != driver::Step::Done) return fail();
            }
            if (edit != s.edits.end() || !matches(s)) return fail();
        }
        state = s.state;
        tape = s.inputs;
        edits = s.edits;
        active = true;
        return quick ? Loaded::Checkpoint : Loaded::Replayed;
    }
};
} // namespace gameplay
