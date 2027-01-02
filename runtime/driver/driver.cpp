// SPDX-License-Identifier: GPL-3.0-or-later
#include "driver.h"
#include "motion_reader.h"
#include "landing_routes.h"
#ifdef S4_NEUTRAL_LANDING
#include "manual_landing.h"
#endif
#include "../gfx/commands.h"
#include "../sound/output.h"
#include "../state/save.h"
#include <cstdio>
#include <deque>
#include <iterator>

namespace driver {
static bool started;
static uint64_t number, drawn, heard;
static bool full_title, pilot_allowed, movement_timing;
static std::optional<landing::Windows> jump_windows;
// Fixed before frame zero. Only the windows can change during a session.
static landing::JumpButtons jump_buttons=landing::default_buttons;
static landing::History jump_history;
static bool standalone_aerial_window, offline_windows;
#ifdef S4_LOCAL_JUMP_TIMINGS
static constexpr landing::Timing jump_timings[] = {
#include <s4_jump_timings.inc>
};
static_assert(std::size(jump_timings)==16);
#else
static constexpr std::span<const landing::Timing> jump_timings{};
#endif
struct Capture {
  uint64_t frame, drawn, heard;
  landing::History history;
  std::optional<landing::Windows> windows;
#ifdef S4_NEUTRAL_LANDING
  neutral::History shoulders;
#endif
};
static std::deque<Capture> captures;                     // what state:: does not know about each of its saves

#ifdef S4_NEUTRAL_LANDING
namespace neutral {
static History current;
static bool eligible, sampling;
static std::array<Contact,PLAYERS> contacts;
bool enable(Modes modes,Scope scope) {
  if (!started || !pilot_allowed || !eligible || number || !captures.empty() || current.modes ||
      standalone_aerial_window)
    return false;
  if (scope!=Scope::Neutral && scope!=Scope::AllAerials) return false;
  current.modes=modes;
  current.scope=scope;
  return true;
}
History history() { return current; }
static std::optional<uint32_t> read(uint32_t addr) {
  const auto* p=ppc::span(addr,4,false);
  if (!p) return {};
  return uint32_t(p[0])<<24 | uint32_t(p[1])<<16 | uint32_t(p[2])<<8 | p[3];
}
static void begin(const Pads& pads) {
  if (!current.modes) return;
  const auto pair=neutral::bind_active(read,ppc::RAM_SIZE);
  current.push(pair,pads);
  contacts={};
  sampling=pair.has_value();
}

// These callbacks consume values from the current simulation tick.
// A vacant seat has no callback owner. bind_active checked every live
// module and its bounds before the first query.
void query(uint32_t owner,uint32_t key,uint32_t value) {
  if (!sampling || !owner) return;
  for (int i=0;i<PLAYERS;i++) {
    const auto& b=current.seats[i].owner;
    if (owner!=b.work) continue;
    const auto state=read(b.status+160).value_or(0)>>16;
    const auto motion=read(b.motion+56).value_or(0);
    if (key==0x2100000d) contacts[i].flag(value==1,state,motion,current.scope);
    if (key==0x11000002) contacts[i].attack(value,state,motion);
  }
}
void commit(uint32_t owner,uint32_t before,uint32_t after) {
  if (!sampling || !owner) return;
  for (int i=0;i<PLAYERS;i++) {
    const auto& b=current.seats[i].owner;
    if (owner!=b.status) continue;
    current.seats[i].clear_landing();
    contacts[i].committed(before,after,read(b.status+160).value_or(0)>>16,
                          read(b.motion+56).value_or(0));
  }
}
void adjust(uint32_t owner,uint32_t key,double& value) {
  if (!sampling || !owner) return;
  if (current.scope==Scope::Neutral && key!=neutral_lag) return;
  for (int i=0;i<PLAYERS;i++) {
    auto& seat=current.seats[i];
    const auto& b=seat.owner;
    if (owner==b.work)
      contacts[i].lag(seat,read(b.status+160).value_or(0)>>16,read(b.motion+56).value_or(0),value,key);
  }
}
} // namespace neutral
#endif

static void draw(const uint32_t* w, size_t n) { for (size_t i = 0; i < n; ++i) { drawn = (drawn ^ w[i]) * 0x100000001B3ull; drawn ^= drawn >> 31; } }
static void listen(sound::Device d, const int16_t* s) { for (int i = 0; i < sound::PAIRS * 2; ++i) { heard = (heard ^ (uint16_t)s[i] ^ (uint64_t)d << 16) * 0x100000001B3ull; heard ^= heard >> 31; } }
static uint64_t end_of(uint64_t frame) { return (frame + 1) * sched::TICKS_PER_SECOND * 1001 / 60000; }

bool start(const char* image, const os::Options& options) {
  started = false; number = 0; drawn = heard = 0;
  captures.clear();
  full_title = pilot_allowed = movement_timing = false;
#ifdef S4_NEUTRAL_LANDING
  neutral::current = {};
  neutral::sampling = false;
  neutral::eligible = !options.legacy_auto_landing;
#endif
  jump_windows.reset();
  standalone_aerial_window = offline_windows = false;
  jump_buttons = landing::default_buttons;
  jump_history = {};
  gfx::sink = gfx::driver_digest = draw; sound::sink = sound::driver_digest = listen;
  if (!os::boot(image, options)) return false;
  state::keep(MOST_CAPTURES);
  for (int i = 0; i < os::MAX_PADS; ++i) os::set_pad(i, {});
  os::set_pad(PLAYERS, {os::PadKind::GamePad});           // the console always has its GamePad. This one lies on the table
  full_title = options.game && *options.game && !options.probe_update_only && !options.partial_archives;
  pilot_allowed = options.legacy_profile && full_title;
  movement_timing = pilot_allowed && options.legacy_jump_startup && options.legacy_dash;
  return started = true;
}
bool landing::enable(Windows windows) {
  return enable(windows, default_buttons);
}
bool landing::calibrated_windows() { return !std::empty(jump_timings); }
bool landing::enable(Windows windows, JumpButtons buttons) {
  if (!started || !pilot_allowed || number || !captures.empty() || jump_windows ||
      windows[0] > 10 || windows[1] > 10) return false;
  for (auto button : buttons)
    if (button!=os::PAD_X && button!=os::PAD_Y) return false;
  jump_buttons = buttons;
  jump_windows = windows;
  return true;
}
bool landing::enable_offline(Windows windows, JumpButtons buttons, bool aerial_window) {
#ifdef S4_NEUTRAL_LANDING
  if (aerial_window && neutral::current.modes) return false;
#endif
  if (!enable(windows,buttons)) return false;
  offline_windows = true;
  standalone_aerial_window = aerial_window;
  return true;
}
landing::History landing::history() { return jump_history; }
std::optional<landing::Windows> landing::configured() { return jump_windows; }
bool landing::adjust(unsigned seat, unsigned ticks) {
  if (!jump_windows || seat >= PLAYERS || ticks > 10 || jump_history.seats[seat].raw) return false;
  (*jump_windows)[seat] = ticks;
  return true;
}

static std::optional<uint32_t> fighter_word(uint32_t address) {
  const auto* p = ppc::span(address,4,false);
  if (!p) return {};
  return (uint32_t(p[0])<<24) | (uint32_t(p[1])<<16) | (uint32_t(p[2])<<8) | p[3];
}
static std::optional<landing::ActiveActors> read_actors(std::array<uint32_t,PLAYERS>* clocks) {
  return landing::observe_active(fighter_word,ppc::RAM_SIZE,clocks);
}
std::optional<motion::Pair> motion::offline_snapshot() {
  if (!started || !full_title || sched::on_thread() || os::finished(nullptr)) return {};
  return motion::observe(fighter_word,ppc::RAM_SIZE,number);
}
std::optional<landing::ActiveActors> landing::offline_actors() {
  if (!started || !pilot_allowed) return {};
  return read_actors(nullptr);
}
static std::optional<landing::ActiveActors> sample_actors() {
  auto actors = read_actors(nullptr);
  // Direct play retains the original two-fighter requirement.
  if (!offline_windows && actors && (!(*actors)[0] || !(*actors)[1])) return {};
  return actors;
}
static void align_takeoff() {
  std::array<uint32_t,PLAYERS> clocks{};
  const auto pair = read_actors(&clocks);
  if (!pair) return;
  for (int i=0; i<PLAYERS; ++i) {
    const auto address = landing::takeoff_byte((*pair)[i], clocks[i]);
    if (!address) continue;
    // The low byte of the validated big-endian clock is 0xaa. Mark
    // its page through the same write path used by restored frames.
    if (auto* low = ppc::span(*address,1,true)) ++*low;
  }
}
Step step(const Pads& pads) {
  if (!started) return Step::Not_started;
  if (os::finished(nullptr)) return Step::Ended;
  if (movement_timing) align_takeoff();
#ifdef S4_NEUTRAL_LANDING
  neutral::begin(pads);
#endif
  if (jump_windows) {
    bool directional = standalone_aerial_window;
#ifdef S4_NEUTRAL_LANDING
    directional = directional || (neutral::current.modes && neutral::current.scope==neutral::Scope::AllAerials);
#endif
    const auto timings = landing::select_timings(jump_timings,directional);
    const auto effective = jump_history.filter(pads,*jump_windows,sample_actors,jump_buttons,timings);
    for (int i = 0; i < PLAYERS; ++i) os::set_pad(i, effective.player[i]);
  } else {
    for (int i = 0; i < PLAYERS; ++i) os::set_pad(i, pads.player[i]);
  }
  drawn = heard = 0;
  const sched::Ran ran = sched::run(end_of(number));
#ifdef S4_NEUTRAL_LANDING
  neutral::sampling = false;
#endif
  if (os::finished(nullptr)) return Step::Ended;
  if (ran == sched::Ran::Deadlock) return Step::Stuck;
  ++number;
  // Time alone still passes when every thread waits for something that cannot come.
  for (uint32_t i = 0; i < sched::state().used; ++i) {
    const sched::Thread& t = sched::state().threads[i];
    if (!t.suspended && (t.status == sched::Status::Ready || (t.status == sched::Status::Waiting && t.deadline != sched::NEVER))) return Step::Done;
  }
  return Step::Stuck;
}
uint64_t frame() { return number; }
uint32_t pictures() { return started ? os::swaps() : 0; }
Hashes hashes() { return started ? Hashes{state::hash_memory(), sched::hash(), drawn, heard} : Hashes{}; }
uint64_t draw_hash() { return started ? drawn : 0; }
void capture() {
  if (!started) return;
  while (!captures.empty() && captures.back().frame >= number) captures.pop_back();
  state::save(number);
  captures.push_back({number, drawn, heard, jump_history, jump_windows,
#ifdef S4_NEUTRAL_LANDING
                      neutral::current,
#endif
  });
  while (captures.size() > MOST_CAPTURES) captures.pop_front();
}
void capture_window_start() {
  if (!started) return;
  // Forget both halves of the history. Keep the shadow and dirty map
  // intact so save still refreshes every changed page and thread. There
  // is no predecessor to receive an unused copy of its old dirty pages.
  captures.clear();
  state::forget();
  capture();
}
bool restore(uint64_t frame) {
  return restore(frame, nullptr, nullptr);
}
bool restore(uint64_t frame, RestoredRange emit, void* userdata) {
  if (!started) return false;
  bool found = false;
  for (const Capture& k : captures) found |= k.frame == frame;
  if (!found || !state::load(frame, emit, userdata)) return false;
  while (captures.back().frame != frame) captures.pop_back();
#ifdef S4_NEUTRAL_LANDING
  neutral::current = captures.back().shoulders;
  neutral::sampling = false;
#endif
  jump_history = captures.back().history;
  jump_windows = captures.back().windows;
  number = frame; drawn = captures.back().drawn; heard = captures.back().heard;
  return true;
}
std::string threads() {
  std::string out;
  static const char* const names[] = {"free", "ready", "waiting", "done"};
  for (uint32_t i = 0; started && i < sched::state().used; ++i) {
    const sched::Thread& t = sched::state().threads[i];
    if (t.status == sched::Status::Free) continue;
    char line[256];
    std::snprintf(line, sizeof line, "thread %08X  %-7s priority %2d cores %X entry %08X  last call returns to %08X", t.handle, names[(int)t.status], t.priority, t.affinity, t.entry, t.c.lr);
    out += line;
    if (t.status == sched::Status::Waiting) { std::snprintf(line, sizeof line, "  waits for %08X%s", t.wait_key, t.deadline == sched::NEVER ? "" : " or a time"); out += line; if (t.wait_owner) { std::snprintf(line, sizeof line, " held by %08X", t.wait_owner); out += line; } }
    if (t.suspended) out += "  suspended";
    out += '\n';
  }
  return out;
}
}  // namespace driver
