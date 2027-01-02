// SPDX-License-Identifier: GPL-3.0-or-later
// Raw two-seat input gate shared by Practice and the private offline frame diagnostic.
#pragma once
#include "options.h"

namespace presentation {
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

class FrameStep {
    std::array<uint32_t, PORTS> before{};      // Start and Z of the last frame
    std::array<os::PadKind, PORTS> previous_kind{};
    std::array<uint32_t, PORTS> blocked{};
    std::array<bool, PORTS> seen{};
    bool sampled = false;
    int slow = 0;
    bool stopped = false;

public:
    bool frozen() const { return stopped; }
    void restored() {
        slow = 0;
        for (int i = 0; i < PORTS; ++i) blocked[i] |= before[i];
    }
    // Observe releases while the panel owns the raw controls. Do not
    // toggle pause, step, or retain repeat time from before the panel.
    void panel_sample(const driver::Pads& pads) {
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

    // Call once per display sample before mapping. False consumes the sample without a guest tick.
    bool advance(driver::Pads& pads, bool mapped) {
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
                if (mapped && seen[i])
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
        if (stopped && (start || !(z || (slow >= wait && (slow - wait) % every == 0)))) return false;
        for (int i = 0; i < PORTS; ++i) {
            auto& buttons = pads.player[i].buttons;
            // A held step button must not suppress the other seat's next Z.
            if (start) blocked[i] |= buttons & os::PAD_ZR;
            buttons &= ~(os::PAD_PLUS | (stopped ? uint32_t(os::PAD_ZR) : blocked[i]));
        }
        return true;
    }
};
} // namespace practice_input
} // namespace presentation
