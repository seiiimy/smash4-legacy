// SPDX-License-Identifier: GPL-3.0-or-later
// A local Windows player experiment. Fighter ownership is not proof of Training mode.
// Keep invocation out of the normal build, recording, playback, benchmarks and network sessions.
#pragma once
#include "landing_jump.h"
#include "input_timing.h"
#include "../../game/presentation/practice_step.h"

namespace play {
class OfflineStep {
  presentation::practice_input::FrameStep controls{};
  static constexpr uint32_t keys = os::PAD_PLUS | os::PAD_ZR;
  struct Seat {
    std::optional<InputTiming::Read> source;
    std::optional<driver::landing::Actor> owner;
    uint32_t held = 0, blocked = 0, consumed = 0;

    bool changed(const std::optional<driver::landing::Actor>& actor) const {
      if (!owner || !actor) return bool(owner) != bool(actor);
      return owner->handle != actor->handle || owner->kind != actor->kind;
    }
    // A GameCube sample may be cached between fresh reports. A synthetic
    // neutral sample after focus loss is not a physical release.
    bool current(const os::Pad& pad, const std::optional<InputTiming::Read>& read) const {
      return pad.kind == os::PadKind::None || read ||
             (source && source->cube && pad.kind == os::PadKind::GameCube &&
              (pad.buttons & keys) == held);
    }
  };
  std::array<Seat, driver::PLAYERS> seats{};
  bool active = false;
  enum class View { Unknown, Waiting, Running, Paused } shown = View::Unknown;
  uint64_t shown_tick = 0;

  static bool owned(const std::optional<driver::landing::ActiveActors>& actors) {
    if (!actors) return false;
    bool any = false;
    for (unsigned i = 0; i < driver::PLAYERS; ++i) {
      const auto& a = (*actors)[i];
      if (!a) continue;
      if (a->entry != i) return false;
      any = true;
    }
    static_assert(driver::PLAYERS == 2);
    const auto& slots = *actors;
    return any && !(slots[0] && slots[1] && slots[0]->handle == slots[1]->handle);
  }
public:
  static bool allowed(const os::Options& options, bool replay, bool remapped, bool check,
                      bool fast_forward, uint64_t frames) {
    return options.legacy_profile && options.game && *options.game && !options.saves &&
           !options.partial_archives && !options.probe_update_only &&
           !replay && !remapped && !check && !fast_forward && !frames;
  }

  // Only a real player poll can release a consumed diagnostic control.
  bool advance(driver::Pads& pads, const std::optional<driver::landing::ActiveActors>& actors,
               bool focused, const InputTiming::Frame& samples) {
    if (!focused) {
      for (auto& seat : seats) seat.source.reset();
      return false;
    }
    const bool next = owned(actors);
    // Inspect both seats before consuming either edge. Allow an actual
    // disconnect, but wait through a controller's post-focus neutral gap.
    if (next || active)
      for (int i = 0; i < driver::PLAYERS; ++i)
        if (!seats[i].current(pads.player[i], samples.reads[i])) return false;
    const auto raw = pads;
    for (int i = 0; i < driver::PLAYERS; ++i) {
      auto& seat = seats[i];
      auto& pad = pads.player[i];
      const auto& read = samples.reads[i];
      if (!next && active) seat.blocked |= seat.consumed;
      if (next && (!active || seat.changed((*actors)[i]))) seat.blocked |= pad.buttons & keys;
      if (next) seat.owner = (*actors)[i];
      else seat.owner.reset();
      if (pad.kind == os::PadKind::None) {
        seat.source.reset();
        pad = {};
        continue;
      }
      if (read) {
        // Keyboard and XInput have the same Pro kind. A new physical
        // port can also take a vacant channel in the very same poll.
        const auto& old = seat.source;
        if ((next || active) && (!old || old->keyboard != read->keyboard ||
            old->cube != read->cube || old->port != read->port))
          seat.blocked |= pad.buttons & keys;
        seat.source = read;
        seat.held = pad.buttons & keys;
        seat.blocked &= seat.held;
      }
      pad.buttons &= ~seat.blocked;
    }
    if (!next) {
      active = false;
      controls = {};
      return true;
    }
    active = true;
    const bool play = controls.advance(pads, false);
    for (int i = 0; i < driver::PLAYERS; ++i) {
      const auto buttons = raw.player[i].buttons;
      seats[i].consumed = buttons & keys & (play ? ~pads.player[i].buttons : ~0u);
    }
    return play;
  }

  // Refresh only on a mode change or an actual paused step.
  std::optional<std::string> caption(uint64_t tick) {
    const auto view = !active ? View::Waiting : controls.frozen() ? View::Paused : View::Running;
    if (shown == view && (view != View::Paused || shown_tick == tick)) return {};
    shown = view;
    shown_tick = tick;
    if (view == View::Paused)
      return "Offline diagnostic | paused at tick " + std::to_string(tick) + " | Z step | Start resume";
    if (view == View::Running) return "Offline diagnostic | Start freezes";
    return "Offline diagnostic | waiting for fighters";
  }
};
} // namespace play
