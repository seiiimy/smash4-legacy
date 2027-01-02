// The original game in a window, with controllers, keyboard and sound. Legacy pilots require explicit opt-in.
//
//     play --image image.bin --game game.wua [--saves folder] [--frames N] [--fast-forward yes]
//
// --saves: a folder of its own for this program. It is read at the start and written when the window closes. Without it
// nothing is kept. --frames: stop after that many, for tests, and say which screens were black. --fast-forward: do not wait for the clock, to see how fast
// this PC could go.
// --legacy-movement FILE: apply initial dash and jump squat together, offline Legacy only.
// --legacy-run yes: also import both acceleration terms and top speed with either movement file.
// --legacy-walk yes and --legacy-traction yes: select walking and ground friction independently.
// --legacy-air-drift yes: horizontal acceleration, speed cap and air friction.
// --legacy-fall-speed yes: terminal and fast-fall speeds, retaining native input rules.
// --legacy-jump-momentum yes: horizontal jump impulse, ground speed carry and takeoff cap.
// --legacy-gravity yes: gravity and matching full and short ground jump heights together.
// --legacy-dash FILE: read initial dash speeds from a prepared local table, offline Legacy only.
// --legacy-auto-landing yes: halve aerial landing parameters on the US v304 offline Legacy profile.
// --legacy-neutral-landing manual,auto: experimental two-seat neutral aerial rule, special build only.
// --legacy-aerial-landing manual,auto: opt into all five measured aerial contacts on the same two fighters.
// --legacy-jump-window P1,P2: neutral by default, all five with --legacy-aerial-landing.
// --legacy-aerial-window P1,P2: all five with no per-seat rule. Offline Legacy only, 0..10 each.
// --legacy-jump-buttons x,y: select the jump button per seat for those windows. Default x,x.
// --legacy-control-maps 10234567,01324567: two local Legacy maps from launcher tags.
// --legacy-record DIR or --legacy-replay DIR/replay-NNNNNN: fresh Legacy boot with --frames N
// and optional --time TICKS. Recording rounds controls to the file's 1/100 precision before play.
// --legacy-save-mode auto|previous and --legacy-retry DIR are recording-only, as in headless.
// Windows: --legacy-save-prompt yes asks X to save or B to discard in previous mode.
// The choice screen runs after rendering and cannot advance the simulation.
// No --saves on either route. Playback ignores live controls and cannot take --gc-pads.
// --gc-pads: use two fixed ports on a single GameCube adapter instead (optional Windows build).
// --gc-check yes: print aggregate travel and reconnect observations for these ports.
// Controllers: the first two XInput ones. Keyboard: WASD moves, J attack, K special, I and U jump, L shield, O grab, arrows
// for the right stick, Enter is +, Backspace is -. Alt+Enter: whole screen.
//
// One thread runs the game, draws and shows. The game runs at the console's 60000/1001 frames a second; when this PC
// cannot keep up it runs slower, never with skipped frames. What the renderer cannot draw is left out and listed at the end.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "driver.h"
#include "play_controls.h"
#if defined(_WIN32) && defined(S4_LOCAL_FRAME_STEP) && S4_LOCAL_FRAME_STEP
#include "offline_step.h"
#endif
#include "../files/disk.h"
#include "../gfx/draw_bridge.h"
#include "../gfx/vulkan_draw.h"
#include "run_watch.h"
#include "present_pacing.h"
#include "display_clock.h"
#include "replay_choice.h"
#include "../../host/title_replay.h"
#include "../os/legacy_dash.h"
#include "../platform/trace_target.h"
#include "../state/save.h"
#include <algorithm>
#include <charconv>
#include <cstring>
#include <memory>
#include <vector>
#include "play_window.h"
#include "arguments.h"
#include "movement_files.h"
#include "landing_jump.h"
#ifdef S4_NEUTRAL_LANDING
#include "manual_landing.h"
#endif
#ifdef S4_PLAYER_GC
// libusb undefines the Windows interface macro, so include it after audio.
#include "play_gc.h"
#include <filesystem>
#include <fstream>
#endif
#ifndef S4_REVISION
#define S4_REVISION "unknown"
#endif
#ifndef S4_BUILD
#define S4_BUILD "unknown"
#endif

static void messages(const char* s, size_t n) { std::fwrite(s, 1, n, stderr); }
static std::unique_ptr<gfx::DrawBridge> bridge;
static std::unique_ptr<play::Speakers> speakers;
static play::Clock::duration drawing{};
static void draw(const uint32_t* w, size_t n) {
  const auto start = play::Clock::now();
  bridge->submit(w, n);
  drawing += play::Clock::now() - start;
}
static void play_audio(sound::Device d, const int16_t* pairs) { speakers->take(d, pairs); }
// Replay end checks need the same unmodified command and sample digests as
// headless. Keep that work out of normal windowed play.
static void replay_draw(const uint32_t* w, size_t n) { gfx::driver_digest(w, n); draw(w, n); }
static void replay_listen(sound::Device d, const int16_t* pairs) { sound::driver_digest(d, pairs); play_audio(d, pairs); }

int main(int argc, char** argv) {
  const char* image = nullptr;
  const char* gc_file = nullptr;
  bool gc_check = false;
  uint64_t frames = 0;
  bool free_running = false;
#if defined(_WIN32) && defined(S4_LOCAL_FRAME_STEP) && S4_LOCAL_FRAME_STEP
  std::optional<play::OfflineStep> stepping;
#endif
  os::Options options;
  host::title_replay::Request replay;
  bool time_seen = false, prompt = false;
  std::optional<driver::landing::Windows> jump_windows;
  bool aerial_window = false;
  std::optional<driver::landing::JumpButtons> jump_buttons;
  std::optional<play::LocalControls> controls;
#ifdef S4_NEUTRAL_LANDING
  std::optional<driver::neutral::Modes> modes;
  auto scope = driver::neutral::Scope::Neutral;
#endif
  bool profile_seen = false;
  const auto args = arguments(argc, argv);
  // This path runs inside the actual player binary but never initializes a
  // window, audio endpoint, USB backend or user save destination.
  if (args.size() > 1 && args[1] == "--check-startup") {
    if ((args.size() != 3 && args.size() != 5) || args[2].empty() ||
        (args.size() == 5 && (args[3] != "--game" || args[4].empty()))) {
      std::fputs("usage: play --check-startup IMAGE [--game CONTENT]\n", stderr);
      return 2;
    }
    options.read_only_saves = true;
    if (args.size() == 5) options.game = args[4].c_str();
    os::print = messages;
    if (!driver::start(args[2].c_str(), options)) return 1;
    constexpr unsigned end = 60, depth = 7;
    driver::Hashes expected[depth]{};
    for (unsigned frame = 0; frame < end; ++frame) {
      if (frame == end - depth) driver::capture();
      if (driver::step({}) != driver::Step::Done || driver::frame() != frame + 1) {
        std::fprintf(stderr, "startup stopped at tick %u\n", frame);
        return 1;
      }
      if (frame >= end - depth) expected[frame - (end - depth)] = driver::hashes();
    }
    if (!driver::restore(end - depth) || driver::frame() != end - depth) {
      std::fputs("startup restore failed\n", stderr);
      return 1;
    }
    for (unsigned i = 0; i < depth; ++i) {
      if (driver::step({}) != driver::Step::Done || driver::frame() != end - depth + i + 1 ||
          driver::hashes() != expected[i]) {
        std::fprintf(stderr, "startup replay differs at tick %u\n", end - depth + i);
        return 1;
      }
    }
    std::puts("PASS player startup, 60 ticks and seven restored ticks (no presentation)");
    return 0;
  }
  for (size_t i = 1; i < args.size(); i += 2) {
    const std::string k = args[i];
    const char* v = i + 1 < args.size() ? args[i + 1].c_str() : nullptr;
    bool ok = v != nullptr;
    if (!ok) {}
    else if (k == "--image") image = v;
#if defined(_WIN32) && defined(S4_LOCAL_FRAME_STEP) && S4_LOCAL_FRAME_STEP
    else if (k == "--legacy-frame-step" && !stepping && !std::strcmp(v, "diagnostic")) stepping.emplace();
#endif
    else if (k == "--legacy-record" && !replay.record && !replay.replay) replay.record = v;
    else if (k == "--legacy-replay" && !replay.record && !replay.replay) replay.replay = v;
    else if (k == "--legacy-save-mode" && !replay.mode) replay.mode = v;
    else if (k == "--legacy-retry" && !replay.retry) replay.retry = v;
#ifdef _WIN32
    else if (k == "--legacy-save-prompt" && !prompt) ok = prompt = !std::strcmp(v, "yes");
#endif
    else if (k == "--time" && !time_seen) {
      time_seen = true;
      const auto r = std::from_chars(v, v + std::strlen(v), options.start_time);
      ok = r.ec == std::errc{} && !*r.ptr;
    }
    else if (k == "--game") options.game = v;
    else if (k == "--profile" && !profile_seen) {
      profile_seen = true;
      options.legacy_profile = !std::strcmp(v, "legacy");
      ok = options.legacy_profile || !std::strcmp(v, "vanilla");
    }
    else if ((k == "--legacy-dash" || k == "--legacy-movement") && !options.legacy_dash && *v) {
      options.legacy_dash = v;
      options.legacy_jump_startup = k == "--legacy-movement";
    }
    else if (k == "--legacy-walk" && !options.legacy_walk) {
      options.legacy_walk = !std::strcmp(v, "yes");
      ok = options.legacy_walk;
    }
    else if (k == "--legacy-traction" && !options.legacy_traction) {
      options.legacy_traction = !std::strcmp(v, "yes");
      ok = options.legacy_traction;
    }
    else if (k == "--legacy-air-drift" && !options.legacy_air_drift) {
      options.legacy_air_drift = !std::strcmp(v, "yes");
      ok = options.legacy_air_drift;
    }
    else if (k == "--legacy-fall-speed" && !options.legacy_fall_speed) {
      options.legacy_fall_speed = !std::strcmp(v, "yes");
      ok = options.legacy_fall_speed;
    }
    else if (k == "--legacy-jump-momentum" && !options.legacy_jump_momentum) {
      options.legacy_jump_momentum = !std::strcmp(v, "yes");
      ok = options.legacy_jump_momentum;
    }
    else if (k == "--legacy-gravity" && !options.legacy_gravity) {
      options.legacy_gravity = !std::strcmp(v, "yes");
      ok = options.legacy_gravity;
    }
    else if (k == "--legacy-run" && !options.legacy_run) {
      options.legacy_run = !std::strcmp(v, "yes");
      ok = options.legacy_run;
    }
    else if (k == "--legacy-auto-landing" && !options.legacy_auto_landing) {
      options.legacy_auto_landing = !std::strcmp(v, "yes");
      ok = options.legacy_auto_landing;
    }
#ifdef S4_NEUTRAL_LANDING
    else if ((k == "--legacy-neutral-landing" || k == "--legacy-aerial-landing") && !modes) {
      if (k == "--legacy-aerial-landing") scope = driver::neutral::Scope::AllAerials;
      modes = driver::neutral::parse(v);
      ok = modes.has_value();
    }
#endif
    else if ((k == "--legacy-jump-window" || k == "--legacy-aerial-window") && !jump_windows) {
      aerial_window = k == "--legacy-aerial-window";
      jump_windows = driver::landing::parse(v);
      ok = jump_windows.has_value();
    }
    else if (k == "--legacy-jump-buttons" && !jump_buttons) {
      jump_buttons = driver::landing::parse_buttons(v);
      ok = jump_buttons.has_value();
    }
    else if (k == "--legacy-control-maps" && !controls) {
      controls = play::LocalControls::parse(v);
      ok = controls.has_value();
    }
    else if (k == "--legacy-outfits" && !options.legacy_outfits) options.legacy_outfits = v;
    else if (k == "--gc-pads" && !gc_file && *v) gc_file = v;
    else if (k == "--gc-check" && !gc_check && !std::strcmp(v,"yes")) gc_check = true;
    else if (k == "--saves") options.saves = v;
    else if (k == "--fast-forward") free_running = !std::strcmp(v, "yes");
    else if (k == "--frames") { const auto r = std::from_chars(v, v + std::strlen(v), frames); ok = r.ec == std::errc{} && !*r.ptr; }
    else ok = false;
    if (!ok) { std::fprintf(stderr, "wrong argument: %s\n", k.c_str()); return 2; }
  }
  if (!image) { std::fputs("needs --image\n", stderr); return 2; }
#if defined(_WIN32) && defined(S4_LOCAL_FRAME_STEP) && S4_LOCAL_FRAME_STEP
  if (stepping) {
    if (!play::OfflineStep::allowed(options, bool(replay), controls.has_value(), gc_check, free_running, frames)) {
      std::fputs("Frame-step diagnostic needs complete offline Legacy without saves, replay, maps, device checks or benchmarks.\n", stderr);
      return 2;
    }
    options.read_only_saves = true;
    std::fputs("Offline frame-step diagnostic. Fighter ownership does not establish Training mode.\n", stderr);
  }
#endif
  if (controls && !play::LocalControls::allowed(options, bool(replay), gc_check)) {
    std::fputs("Control maps require complete offline Legacy without recording, replay or device checks.\n",stderr);
    return 2;
  }
  if (gc_check && (!gc_file || replay || free_running || !options.game || !*options.game)) {
    std::fputs("--gc-check needs --game and --gc-pads in live, normally paced play.\n", stderr);
    return 2;
  }
  if (prompt && (!replay.record || (replay.mode && std::strcmp(replay.mode, "previous")))) {
    std::fputs("--legacy-save-prompt yes requires --legacy-record in previous mode\n", stderr);
    return 2;
  }
  if ((time_seen && !replay) || (replay && ((replay.replay && gc_file) ||
      !replay.valid(options, replay.record != nullptr, options.saves != nullptr, frames)))) {
    std::fputs("Use --legacy-record DIR or --legacy-replay FILE with --profile legacy, "
               "--game, --frames 1..216000 and optional --time. No --saves. "
               "Only recording accepts --legacy-save-mode auto|previous, --legacy-retry DIR and --gc-pads.\n", stderr);
    return 2;
  }

  if (!options.valid_landing()) {
    std::fputs("Legacy parameters require --profile legacy and a complete game\n", stderr);
    return 2;
  }
#ifdef S4_NEUTRAL_LANDING
  if (modes && aerial_window) {
    std::fputs("Use --legacy-jump-window with per-seat landing rules.\n",stderr);
    return 2;
  }
  if (modes && (!options.legacy_profile || !options.game || !*options.game ||
                options.probe_update_only || options.partial_archives || options.legacy_auto_landing)) {
    std::fputs("Per-seat landing requires complete offline Legacy without the automatic table override.\n",stderr);
    return 2;
  }
#endif
  if (jump_buttons && !jump_windows) {
    std::fputs("jump button selection requires a landing jump window\n", stderr);
    return 2;
  }
  const auto selected_buttons = jump_buttons.value_or(driver::landing::default_buttons);
  if (jump_windows && (!options.legacy_profile || !options.game || !*options.game ||
                       options.probe_update_only || options.partial_archives)) {
    std::fputs("jump window pilot requires --profile legacy and a complete game\n", stderr);
    return 2;
  }
  if (!options.valid_outfits()) { std::fputs("outfits require --profile legacy and a complete game\n", stderr); return 2; }
  if (!driver::movement_files::allowed(options.legacy_dash,
      {.policy_dir=replay.mode ? replay.record : nullptr, .writable_saves=options.saves,
       .windowed_player=true, .cache=std::getenv("S4_PIPELINES"),
       .shader_dump=std::getenv("S4_SHADER_DUMP")})) {
    std::fputs("Keep the Legacy movement file separate from saves, replay settings and graphics outputs.\n", stderr);
    return 2;
  }
#ifdef S4_PLAYER_GC
  play::CubePlayer<> cube;
  play::CubeCheck gc_observed;
  std::optional<play::CubeConfig> mapping;
  if (gc_file) {
    auto file = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(gc_file)));
    std::error_code error;
    if (std::filesystem::is_regular_file(file,error) && std::filesystem::file_size(file,error) <= 1024 && !error) {
      std::ifstream input(file);
      if (input) mapping = play::cube_config(input);
    }
    if (!mapping) { std::fputs("Invalid GameCube port calibration file. See tests/devices/README.md.\n",stderr); return 2; }
  }
#else
  if (gc_file) { std::fputs("GameCube input requires a Windows build with S4_PLAYER_LIBUSB.\n",stderr); return 2; }
#endif
  const auto boot = [&] {
    os::print = messages;
    if (!driver::start(image, options)) return false;
#ifdef S4_NEUTRAL_LANDING
    if (modes && !driver::neutral::enable(*modes, scope)) return false;
#endif
    return !jump_windows || driver::landing::enable_offline(*jump_windows,selected_buttons,aerial_window);
  };
  std::unique_ptr<host::title_replay::Run> recording;
  if (replay) {
    // Validate playback before opening a window, adapter or audio endpoint.
    if (!boot() || !gfx::driver_digest || !sound::driver_digest) return 1;
    host::title_replay::Start initial{S4_REVISION, S4_BUILD, platform_info::trace_target(), driver::hashes(), jump_windows, {}};
    initial.movement(os::legacy_dash::active.loaded_bytes());
    initial.jump_buttons = selected_buttons;
#ifdef S4_NEUTRAL_LANDING
    initial.manual = modes;
    initial.all_aerials = scope == driver::neutral::Scope::AllAerials;
#endif
    initial.aerial_window = aerial_window;
    initial.calibrated = (initial.all_aerials || aerial_window) && driver::landing::calibrated_windows();
    uint64_t script_id = 0; // no text script for a live controller recording
    std::string problem;
    recording = std::make_unique<host::title_replay::Run>();
    if (!recording->start(replay, options, initial, frames, script_id, problem)) {
      std::fprintf(stderr, "%s\n", problem.c_str());
      return 1;
    }
    if (replay.record) {
      const auto& policy = recording->save_mode();
      if (prompt && policy.automatic) {
        std::fputs("Select --legacy-save-mode previous for the replay prompt\n",stderr);
        return 2;
      }
      std::fprintf(stderr, "Legacy replay mode %s (%s)\n", policy.automatic ? "auto" : "previous",
                   replay.mode ? "explicit" : policy.persisted ? "persisted" : "default");
    }
  }
  play::Window window;
  if (!window.open()) { std::fputs("no window\n", stderr); return 1; }
  std::string why;
  std::unique_ptr<gfx::Card> card(gfx::open_vulkan(why, false, true));
  if (!card) { std::fprintf(stderr, "%s\n", why.c_str()); return 1; }
  std::fprintf(stderr, "drawing on %s\n", card->fault());
  if (!card->window(window.program(), window.handle(), window.width, window.height)) { std::fprintf(stderr, "%s\n", card->fault()); return 1; }

  if (!recording && !boot()) return 1;
#ifdef S4_PLAYER_GC
  if (mapping && !cube.start(*mapping)) {
    std::fputs("Expected one available GameCube adapter with interface zero.\n",stderr);
    return 1;
  }
#endif
  bridge = std::make_unique<gfx::DrawBridge>();
  bridge->use(card.get());
  bridge->keep_going();
  speakers = std::make_unique<play::Speakers>();
  gfx::sink = recording ? replay_draw : draw;
  sound::sink = recording ? replay_listen : play_audio;

  const auto period = std::chrono::duration_cast<play::Clock::duration>(std::chrono::duration<double>(1001. / 60000));
  play::InputTiming input(frames);
  const auto start = play::Clock::now();
  auto next = start, counted = start;
  driver::DisplayClock cadence;
  auto timeline = std::chrono::nanoseconds::zero();
  auto epoch = start;
  uint64_t before = 0, attempted = 0, queued_before = 0;
  std::vector<float> took;
  took.reserve(1 << 16);
  driver::PresentPacing pacing;
  driver::RunWatch watch;
  driver::Step step = driver::Step::Done;
  bool lost = false;
  while (!window.closing && (!frames || driver::frame() < frames)) {
    window.pump();
    if (recording && window.closing) break;
    if (window.resized) { window.resized = false; if (!card->resize(window.width, window.height)) { std::fprintf(stderr, "%s\n", card->fault()); lost = true; break; } }
    const auto began = play::Clock::now();
    play::InputTiming::Frame markers;
    const auto pictures = frames ? driver::pictures() : 0;
    auto* timing = frames || controls ? &markers : nullptr;
#if defined(_WIN32) && defined(S4_LOCAL_FRAME_STEP) && S4_LOCAL_FRAME_STEP
    if (stepping) timing = &markers;
#endif
#ifdef S4_PLAYER_GC
    play::CubeSample gc_sample;
#endif
    const auto poll = [&] {
#ifdef S4_PLAYER_GC
      if (mapping) return cube.poll(window.focused(),timing,gc_check ? &gc_sample : nullptr);
#endif
      return window.pads(timing);
    };
    driver::Pads pads;
    if (recording) {
      const auto pair = recording->next_live(driver::frame(), poll);
      if (!pair) { std::fputs("invalid Legacy replay frame or pad sample\n",stderr); lost = true; break; }
      pads = *pair;
    } else {
      pads = poll();
      if (controls) controls->apply(pads,driver::landing::offline_actors(),timing);
    }
#ifdef S4_PLAYER_GC
    if (mapping && cube.fault()) { lost = true; break; }
#endif
#if defined(_WIN32) && defined(S4_LOCAL_FRAME_STEP) && S4_LOCAL_FRAME_STEP
    const uint64_t tick = stepping ? driver::frame() : 0;
    if (stepping) {
      if (window.closing) break;
      const bool advance = stepping->advance(pads, driver::landing::offline_actors(),
                                             window.continuous_focus(), markers);
      if (!advance) {
        if (const auto text = stepping->caption(tick)) window.title(*text);
        // Pump and poll once per display interval while frozen. No game, audio,
        // draw, or pacing sample is fabricated. Resume without a catch-up burst.
        epoch = began + period;
        timeline = std::chrono::nanoseconds::zero();
        counted = epoch;
        before = tick;
        queued_before = pacing.queued;
        std::this_thread::sleep_until(epoch);
        continue;
      }
    }
#endif
    const auto sim = frames ? play::Clock::now() : began;
    step = driver::step(pads);
    const auto finished = frames ? play::Clock::now() : began;
    if (step != driver::Step::Done) break;
#if defined(_WIN32) && defined(S4_LOCAL_FRAME_STEP) && S4_LOCAL_FRAME_STEP
    if (stepping) {
      if (driver::frame() != tick + 1) {
        std::fputs("Frame-step diagnostic lost tick continuity.\n", stderr);
        lost = true;
        break;
      }
      if (const auto text = stepping->caption(driver::frame())) window.title(*text);
    }
#endif
#ifdef S4_PLAYER_GC
    if (gc_check) gc_observed.record(gc_sample,pads);
#endif
    if (frames) watch.after(driver::frame() - 1, *bridge, card.get());
    if (const uint64_t id = bridge->scan().on_card(1); id && driver::pictures() != attempted) {
      attempted = driver::pictures();
      const auto shown = frames ? card->presents().shown() : 0;
      const bool ok = card->present(id);
      const auto returned = play::Clock::now();
      pacing.after(card->presented(), returned);
      if (frames) markers.returned(shown, card->presents().shown(), attempted > pictures, returned);
      if (!ok) { std::fprintf(stderr, "%s\n", card->fault()); lost = true; }
    }
    if (frames) input.record(markers, sim, finished);
    if (lost) break;
    const auto now = play::Clock::now();
    if (took.size() < took.capacity()) took.push_back(std::chrono::duration<float, std::milli>(now - began).count());
    if (now - counted >= std::chrono::seconds(1)) {
      char text[80];
      const double elapsed = std::chrono::duration<double>(now - counted).count();
      std::snprintf(text, sizeof text, "Smash 4 | %.1f game fps | %.1f presents/s", double(driver::frame() - before) / elapsed, double(pacing.queued - queued_before) / elapsed);
      queued_before = pacing.queued;
#if defined(_WIN32) && defined(S4_LOCAL_FRAME_STEP) && S4_LOCAL_FRAME_STEP
      if (!stepping) window.title(text);
#else
      window.title(text);
#endif
      counted = now; before = driver::frame();
    }
    timeline += cadence.advance().duration;
    next = epoch + std::chrono::duration_cast<play::Clock::duration>(timeline);
    if (free_running || now > next + 4 * period) {
      epoch = now;
      timeline = std::chrono::nanoseconds::zero();
    }
    else play::wait_until(next);
  }
  const double seconds = std::chrono::duration<double>(play::Clock::now() - start).count();
  gfx::sink = nullptr; sound::sink = nullptr;
  std::string save_error;
  const bool save_failed = options.saves && step == driver::Step::Done && !disk::store(save_error);
  if (step != driver::Step::Done) std::fprintf(stderr, "stopped in frame %llu: %s\n%s", (unsigned long long)driver::frame(), step == driver::Step::Ended ? "the game ended" : "no thread can run", driver::threads().c_str());

  const double done = double(std::max<uint64_t>(driver::frame(), 1));
  std::fprintf(stderr, "\n%llu frames in %.1f s, %.1f a second. %.2f ms of each went into drawing. %llu of %llu presents accepted\n", (unsigned long long)driver::frame(), seconds, seconds > 0 ? double(driver::frame()) / seconds : 0.,
               std::chrono::duration<double, std::milli>(drawing).count() / done, (unsigned long long)pacing.queued, (unsigned long long)pacing.attempts);
  if (!took.empty()) {
    std::vector<float> sorted = took;
    std::sort(sorted.begin(), sorted.end());
    auto at = [&](double part) { return sorted[size_t(part * double(sorted.size() - 1))]; };
    std::fprintf(stderr, "TIME for a frame in ms: half under %.2f, 95%% under %.2f, 99%% under %.2f, longest %.2f. %zu of %zu took longer than 16.68\n", at(.5), at(.95), at(.99), sorted.back(),
                 (size_t)std::count_if(took.begin(), took.end(), [](float t) { return t > 16.683f; }), took.size());
  }
  auto& apart = pacing.apart;
  if (!apart.empty()) {
    std::sort(apart.begin(), apart.end());
    auto at = [&](double part) { return apart[size_t(part * double(apart.size() - 1))]; };
    std::fprintf(stderr, "PACING between accepted presents (host ms): 1%% under %.2f, half under %.2f, 99%% under %.2f, longest %.2f. %zu of %zu came over half a frame late\n", at(.01), at(.5), at(.99), apart.back(),
                 (size_t)std::count_if(apart.begin(), apart.end(), [](float t) { return t > 1.5f * 16.683f; }), apart.size());
  }
  if (frames) { input.report(); watch.report(card.get(), nullptr); }
  std::fprintf(stderr, "%s\nsound: %llu pairs too many, %llu missing\n", card->report().c_str(), (unsigned long long)speakers->dropped(), (unsigned long long)speakers->silenced());
  for (const auto& [name, n] : bridge->left_out()) std::fprintf(stderr, "LEFT OUT %llu %s\n", (unsigned long long)n, name.c_str());
  bridge.reset(); speakers.reset();
  using Decision = play::ReplayChoice::Result;
  Decision answer = Decision::Save;
#ifdef _WIN32
  // The simulation is over. Keep the already-open window and the current
  // controller session, but never pass prompt inputs back to the title.
  if (prompt && !lost && step == driver::Step::Done && driver::frame() == frames) {
    card.reset();
    window.title("Legacy | Save replay?");
    constexpr auto tick = std::chrono::milliseconds(16);
    play::ReplayChoice choice(play::Clock::now());
    answer = Decision::Interrupted;
    for (;;) {
      window.replay_prompt(choice.remaining(play::Clock::now()), gc_file != nullptr);
      window.pump();
      if (window.closing) break;
      play::InputTiming::Frame reads;
      const bool focused = window.focused();
#ifdef S4_PLAYER_GC
      const auto held = mapping ? cube.poll(focused,&reads) : window.pads(&reads);
      if (mapping && cube.fault()) { lost = true; break; }
#else
      const auto held = window.pads(&reads);
#endif
      answer = choice.tick(play::Clock::now(), focused, held, reads);
      if (answer != Decision::Wait) break;
      std::this_thread::sleep_for(tick);
    }
  }
#endif
  if (save_failed) std::fprintf(stderr, "The save data was not written: %s\n", save_error.c_str());
#ifdef S4_PLAYER_GC
  if (mapping && !cube.finish()) {
    std::fputs("GameCube adapter unavailable. Reconnect and restart the player.\n",stderr);
    return 1;
  }
  if (gc_check && mapping && !lost && !save_failed &&
      (step == driver::Step::Done || step == driver::Step::Ended))
    gc_observed.report(*mapping);
#endif
  if (recording) {
    if (lost || step != driver::Step::Done || driver::frame() != frames) {
      std::fputs("Legacy replay stopped before successful completion\n", stderr);
      return 1;
    }
    if (answer == Decision::Discard) {
      std::fputs("Legacy replay discarded by player\n",stderr);
      return 0;
    }
    if (answer != Decision::Save) {
      std::fputs("Legacy replay prompt closed or timed out without saving\n",stderr);
      return 1;
    }
    const auto hashes = driver::hashes();
    if (state::stats.digest_fallback) { std::fputs("configured digest mode unavailable\n",stderr); return 87; }
    if (!recording->finish(hashes, driver::pictures())) {
      std::fputs(replay.replay ? "Legacy playback ended in a different state\n" :
                 recording->retried() ? "Legacy replay retry failed\n" : "Legacy replay save failed\n", stderr);
      return 1;
    }
    if (recording->retried()) std::fputs("Legacy replay recovered after failed write\n", stderr);
    std::fputs(replay.record ? "Legacy replay saved\n" : "Legacy playback matched\n", stderr);
  }
  return save_failed || lost || (step != driver::Step::Done && step != driver::Step::Ended) ? 1 : 0;
}
