// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic guest only (tests/driver/guest.c). Real pads-to-guest dispatch,
// restore, command words and host accounting. Injected ports, presentation
// outcomes and slot times. No retail renderer, physical input or scanout.
#include "../../runtime/driver/display_clock.h"
#include "../../runtime/driver/play_pads.h"
#include "../../runtime/driver/present_pacing.h"
#include "../../runtime/gfx/commands.h"
#include "../../runtime/gfx/pose_history.h"
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {
using Clock = std::chrono::steady_clock;
using Ns = std::chrono::nanoseconds;
using Log = gfx::PresentLog;
constexpr unsigned depth = 7;
constexpr unsigned pulse = 1, interrupt = 4;
static_assert(driver::PLAYERS == 2);
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "refresh response line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

// In this guest alone, one alpha reference per swap is explicitly bound
// to the sum of both players' X coordinates. Never infer a retail pose.
struct Draw {
  unsigned samples = 0, swaps = 0;
  float x = 0;
} draw;
void observe(const uint32_t* p, size_t n) {
  gfx::driver_digest(p,n);
  if (n == 3 && p[0] == gfx::head(gfx::ALPHA_TEST,2)) {
    CHECK(!draw.swaps && ++draw.samples == 1);
    draw.x = std::bit_cast<float>(p[2]);
    CHECK(std::isfinite(draw.x));
  } else if (n == 1 && p[0] == gfx::head(gfx::SWAP,0)) {
    CHECK(draw.samples == 1 && ++draw.swaps == 1);
  }
}

driver::Pads action(unsigned mask, unsigned t) {
  driver::Pads p{};
  p.player[0].kind = os::PadKind::GameCube;
  p.player[1].kind = os::PadKind::Pro;
  if (t == pulse) {
    if (mask & 1) p.player[0].left_x = .75f;
    if (mask & 2) p.player[1].left_x = -.5f;
  }
  return p;
}

enum class Fault { None, LateInput, LatePresent, Busy, Repeat, Stale };
struct Trial {
  std::array<driver::Hashes,depth> hashes{};
  std::array<float,depth> positions{};
  unsigned extras = 0, extra_ticks = 0;
  unsigned response = depth;
  Ns offset{};
};

// One optional midpoint on settled input only. Changed-input ticks must
// show the newly confirmed endpoint immediately, even at high refresh.
// The simulated window may decline slots. Do not stretch the guest step.
Trial replay(uint64_t first, unsigned mask, unsigned hz, Fault fault = Fault::None,
             const Trial* omitted = nullptr) {
  // For an interruption, replay the same moving branch with an additional
  // impulse on the other seat. Compare to the unmodified branch at each tick.
  const unsigned target = omitted ? interrupt : pulse;
  const unsigned apply = target + unsigned(fault == Fault::LateInput);
  CHECK(!omitted || mask == 1 || mask == 2);
  CHECK(driver::restore(first) && driver::frame() == first);
  driver::DisplayClock cadence(hz);
  play::PadSlots<4> ports;
  play::InputTiming timing(depth);
  driver::PresentPacing pacing;
  gfx::PoseBatch poses;
  Log log;
  Trial trial;
  Ns elapsed{};
  float previous = 0;
  std::array<float,2> last_sticks{};
  unsigned calls[2]{};
  uint64_t serial = 0;
  for (unsigned t = 0; t < depth; ++t) {
    const auto window = cadence.advance();
    CHECK(hz ? window.count >= 2 : !window.count);
    auto supplied = action(mask, omitted ? t : (t == apply ? pulse : depth));
    if (omitted && t == apply) supplied = action(3u ^ mask, pulse);
    play::InputTiming::Frame markers;
    const auto pads = ports.poll(true, Clock::now(), [&](unsigned port, os::Pad& pad) {
      if (port != 1 && port != 3) return false;
      const unsigned seat = port == 1 ? 0 : 1;
      ++calls[seat];
      pad = supplied.player[seat];
      return true;
    }, []() -> os::Pad { std::abort(); }, &markers);
    for (int s = 0; s < 2; ++s) {
      CHECK(markers.reads[s] && markers.reads[s]->port == unsigned(1 + s*2));
      CHECK(calls[s] == t+1 && pads.player[s].left_x == supplied.player[s].left_x);
    }
    const std::array<float,2> sticks{pads.player[0].left_x, pads.player[1].left_x};
    const bool changed = sticks != last_sticks;
    last_sticks = sticks;
    const auto before = driver::pictures();
    draw = {};
    const auto begin = Clock::now();
    CHECK(driver::step(pads) == driver::Step::Done);
    const auto done = Clock::now();
    CHECK(driver::frame() == first+t+1 && driver::pictures() == before+1);
    CHECK(draw.samples == 1 && draw.swaps == 1);
    trial.hashes[t] = driver::hashes();
    trial.positions[t] = draw.x;

    const std::array<gfx::PoseBatch::Slot,1> slot = {
        gfx::PoseHistory::Sample{first+t, 1, 1, {draw.x, 0, 0}}};
    poses.confirm(first+t, slot);
    const auto mid = poses.midpoint();
    CHECK(mid.size() == size_t(t && draw.x != previous));
    if (!mid.empty()) {
      CHECK(mid[0].draw == 0);
      const float x = mid[0].position[0];
      CHECK(x > std::min(previous,draw.x) && x < std::max(previous,draw.x));
    }
    // Compare only confirmed endpoints. An interior draw differs from a
    // moving endpoint even when both branches receive identical controls.
    const float absent = omitted ? omitted->positions[t] : 0.f;
    const auto submit = [&](float x, Ns offset, Log::Outcome outcome, bool original) {
      const auto shown = log.shown();
      const auto when = Clock::time_point{} + std::chrono::duration_cast<Clock::duration>(elapsed+offset);
      log.add(outcome == Log::Again ? log.last() : ++serial, outcome, when);
      pacing.after(log.shown() + log.count(Log::Again), when);
      if (original)
        markers.returned(shown, log.shown(), driver::pictures() > before, Clock::now());
      if (original && log.shown() > shown && x != absent && trial.response == depth) {
        trial.response = t;
        trial.offset = offset;
      }
    };
    Ns offset{};
    // Only interior display slots can take a later endpoint. First output
    // remains immediate; never wait for another controller or guest sample.
    const bool extra = hz && !changed && !mid.empty();
    if (extra || (fault == Fault::LatePresent && t == target)) {
      for (uint64_t j = 0; j < window.count; ++j) {
        if (window.phase(j) < .5) continue;
        offset = Ns(int64_t(window.phase(j) * window.duration.count()));
        break;
      }
      CHECK(offset > Ns{} && offset < window.duration);
    }
    if (extra) {
      submit(mid[0].position[0], Ns{}, Log::Shown, false);
      ++trial.extras;
      trial.extra_ticks |= 1u << t;
    }
    Log::Outcome outcome = Log::Shown;
    if (t == target && fault == Fault::Busy) outcome = Log::Busy;
    if (t == target && fault == Fault::Repeat) outcome = Log::Again;
    // A fresh serial carrying the still-moving control is also stale.
    const bool stale = t == target && fault == Fault::Stale;
    submit(stale ? absent : draw.x, offset, outcome, true);
    CHECK(bool(markers.shown) == (outcome == Log::Shown));
    timing.record(markers, begin, done);
    for (int s = 0; s < 2; ++s) {
      const auto& group = timing.groups[s][0];
      CHECK(!group.omitted && group.begin.size() == t+1 && group.done.size() == t+1);
      CHECK(group.shown.size() + trial.extras == log.shown());
    }
    CHECK(driver::frame() == first+t+1 && driver::hashes() == trial.hashes[t]);
    elapsed += window.duration;
    CHECK(elapsed == Ns((t+1)*1001000000000ULL/60000));
    previous = draw.x;
  }
  CHECK(pacing.attempts == depth+trial.extras);
  CHECK(pacing.queued == log.shown()+log.count(Log::Again));
  return trial;
}

bool same_response(const Trial& off, const Trial& on, unsigned target = pulse) {
  return off.response == target && on.response == target && off.offset == Ns{} && on.offset == Ns{} &&
         off.hashes == on.hashes && off.positions == on.positions;
}
} // namespace

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  CHECK(driver::start(argv[1], {}));
  for (unsigned i = 0; i < 20; ++i) CHECK(driver::step(action(0,i)) == driver::Step::Done);
  CHECK(gfx::driver_digest && gfx::sink == gfx::driver_digest);
  const auto first = driver::frame();
  driver::capture();
  std::array<Trial,4> controls;
  for (unsigned mask = 0; mask < 4; ++mask) {
    // An independent straight pass bypasses host polling and observation.
    if (mask) CHECK(driver::restore(first));
    gfx::sink = gfx::driver_digest;
    std::array<driver::Hashes,depth> expected{};
    for (unsigned t = 0; t < depth; ++t) {
      CHECK(driver::step(action(mask,t)) == driver::Step::Done);
      expected[t] = driver::hashes();
    }
    gfx::sink = observe;
    auto& off = controls[mask];
    off = replay(first,mask,0);
    CHECK(off.hashes == expected && !off.extras);
    CHECK(off.response == (mask ? pulse : depth));
    CHECK(off.positions[0] == 0);
    if (mask) {
      // guest.c converts the GameCube byte and Pro stick independently.
      const float x = ((mask & 1) ? 42*.01f : 0.f) + ((mask & 2) ? -.5f*.3f : 0.f);
      CHECK(std::abs(off.positions[pulse]-x) < 1.e-6f);
    }
    CHECK(off.hashes[0] == controls[0].hashes[0]);
    for (unsigned k = 0; k < mask; ++k) {
      CHECK(off.hashes[pulse].drawn != controls[k].hashes[pulse].drawn);
      CHECK(off.positions[pulse] != controls[k].positions[pulse]);
    }
    for (unsigned hz : {120u,144u,240u}) {
      const auto on = replay(first,mask,hz);
      CHECK(on.hashes == expected && on.positions == off.positions);
      if (!mask) CHECK(on.response == depth && !on.extras);
      else CHECK(same_response(off,on) && on.extras == depth-pulse-2);
    }
  }
  for (unsigned mask : {1u,2u,3u}) {
    for (auto fault : {Fault::LateInput, Fault::LatePresent, Fault::Busy, Fault::Repeat, Fault::Stale}) {
      const auto bad = replay(first,mask,120,fault);
      CHECK(!same_response(controls[mask],bad));
      CHECK((bad.hashes == controls[mask].hashes) == (fault != Fault::LateInput));
      if (fault == Fault::LatePresent) CHECK(bad.response == pulse && bad.offset > Ns{});
      else CHECK(bad.response == pulse+1);
    }
  }
  for (unsigned mask : {1u,2u}) {
    const auto& omitted = controls[mask];
    const auto off = replay(first,mask,0,Fault::None,&omitted);
    for (unsigned t = 0; t < interrupt; ++t) {
      CHECK(off.hashes[t] == omitted.hashes[t]);
      CHECK(off.positions[t] == omitted.positions[t]);
    }
    CHECK(omitted.positions[interrupt-1] != omitted.positions[interrupt]);
    CHECK(off.hashes[interrupt].drawn != omitted.hashes[interrupt].drawn);
    const float impulse = mask == 1 ? -.5f*.3f : 42*.01f;
    CHECK(std::abs(off.positions[interrupt]-omitted.positions[interrupt]-impulse) < 1.e-6f);
    CHECK(off.response == interrupt && off.offset == Ns{} && !off.extras);
    for (unsigned hz : {120u,144u,240u}) {
      const auto on = replay(first,mask,hz,Fault::None,&omitted);
      CHECK(same_response(off,on,interrupt));
      // Both the opposite-port pulse and its release interrupt interpolation.
      CHECK(on.extras == 2 && on.extra_ticks == ((1u << (interrupt-1)) | (1u << (interrupt+2))));
    }
    for (auto fault : {Fault::LateInput, Fault::LatePresent, Fault::Busy, Fault::Repeat, Fault::Stale}) {
      const auto bad = replay(first,mask,120,fault,&omitted);
      CHECK(!same_response(off,bad,interrupt));
      CHECK((bad.hashes == off.hashes) == (fault != Fault::LateInput));
      if (fault == Fault::LatePresent) CHECK(bad.response == interrupt && bad.offset > Ns{});
      else CHECK(bad.response == interrupt+1);
    }
  }
  gfx::sink = gfx::driver_digest;
  std::puts("PASS synthetic refresh response, 6 controls, 18 paired replays, 25 rejected delays or stale submissions. No scanout measured.");
}
