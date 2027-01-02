// Plays the game with no picture, no sound and an input script, and writes down a hash of every frame.
//
//     headless --image image.bin --script input.txt --frames N --log out.txt [--game game.wua] [--saves folder | --new-test-saves folder]
//              [--time ticks] [--from frame] [--check-restore every] [--draw card|cpu|both|coverage [--pictures 1500,2940]]
//              [--sample-only] [--draw-from-to 2673-3190,13250-13850 [--warm-up 60]]
//              [--probe-update-only --probe-base-files DIR --probe-pictures]
//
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
// --legacy-record DIR: save a successful full-title script from boot in the Legacy replay format.
// --legacy-replay DIR/replay-NNNNNN: replace --script with the recorded pads. Keep --frames and rules.
// --legacy-save-mode auto|previous: persist this record directory's automatic or save-previous policy.
// --legacy-retry DIR: retry the same recording here only if writing failed. Replay runs need a new log.
// --saves is only read: this program never changes it. Without it the game finds no save data.
// --new-test-saves: exclusively create a fresh test profile and store on successful completion.
// --from: log only from that frame on, for example the start of a match. The frames before it still run.
// --check-restore E: after every E frames go back 7 and play them again; they must end the same.
// S4_AUDIO_TRACE=1 writes AUDIO tick tv blocks nonzero pad blocks nonzero to stderr.
// Counts include ticks before --from and exclude replayed ticks. Disable during timing.
// --draw coverage compares native and fixed Vulkan color targets at requested frames. Ignore its timings.
// --draw: draw it too, on the graphics card or slowly on the CPU, and save the frames named by --pictures in pictures/.
// Drawing never changes the game: the log is the same with and without it.
// --sample-only: draw only the frames named by --pictures and the two before each.
// --draw-from-to: draw every frame of these windows and nothing else, or with --sample-only those of --pictures too. The
// frames of --warm-up before each window are drawn and neither judged nor timed: see draw_windows.h. times.txt then has the
// frames of the windows alone, and windows.txt says what was drawn.
// Two runs with the same arguments must write identical logs. The log has hashes and counts, no game data. Times and
// the game's own messages go to stderr. Exit: 0 all frames done, 1 the game stopped or a check failed, 2 wrong use.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "script.h"
#include "../files/disk.h"
#include "../os/video_trace.h"
#include "../sound/output.h"
#ifdef S4_TRACE_WAITS
#include "../sched/wait_trace.h"
#include "../os/os.h"
#include "draw_windows.h"
#endif
#include <filesystem>
#include "../platform/trace_target.h"
#include "../state/save.h"
#include "graphics_probe.h"
#include "pictures.h"
#include "../gfx/draw_probe.h"
#include "game.h"
#include "../../host/title_replay.h"
#include "../os/legacy_dash.h"
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include "arguments.h"
#include "movement_files.h"
#include "landing_jump.h"
#ifdef S4_NEUTRAL_LANDING
#include "manual_landing.h"
#endif
#ifndef S4_REVISION
#define S4_REVISION "unknown"
#endif
#ifndef S4_BUILD
#define S4_BUILD "unknown"
#endif

// Count mixer output without recording samples or including rollback replays.
// Each block is sound::PAIRS stereo pairs. Nonzero data need not be movie audio.
struct AudioBlocks {
  unsigned total = 0, nonzero = 0;
};
static AudioBlocks audio_blocks[2];
static void trace_audio(sound::Device device, const int16_t* samples) {
  sound::driver_digest(device, samples);
  auto& blocks = audio_blocks[device];
  ++blocks.total;
  for (int i = 0; i < sound::PAIRS * 2; ++i) {
    if (samples[i]) { ++blocks.nonzero; break; }
  }
}

static bool number(const char* text, uint64_t& v) {
  const char* end = text + std::strlen(text);
  const auto r = std::from_chars(text, end, v);
  return r.ec == std::errc{} && r.ptr == end;
}
static const char* platform() { return platform_info::trace_target(); }
static void messages(const char* s, size_t n) { std::fwrite(s, 1, n, stderr); }
static driver::GraphicsProbe graphics;
static std::unique_ptr<gfx::DrawProbe> draw_probe;
static std::unique_ptr<driver::Pictures> pictures;
static decltype(gfx::sink) hash_commands;
static void draw(const uint32_t* w, size_t n) { hash_commands(w, n); pictures->command(w, n); }
static void inspect(const uint32_t* w, size_t n) {
  hash_commands(w, n);
  if (draw_probe) draw_probe->submit(w, n);
  if (n && (w[0] & 0xFF000000) == gfx::MARK && (w[0] & 4095) + 1 == n)
    graphics.command(w[0] >> 12 & 4095, w + 1, (uint32_t)n - 1);
}
// A diagnostic picture needs both observers. Only inspect forwards the
// packet to the driver's command digest. A replay uses the digest alone.
static void inspect_and_draw(const uint32_t* w, size_t n) {
  inspect(w, n);
  pictures->command(w, n);
}

int main(int argc, char** argv) {
#ifdef _WIN32
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
  const char *image = nullptr, *script_path = nullptr, *log_path = nullptr;
  host::title_replay::Request replay;
  constexpr uint64_t replay_depth = 7;
  uint64_t frames = 0, from = 0, every = 0, time = 0;
  driver::DrawWindows windows;
  os::Options options;
  std::optional<driver::landing::Windows> jump_windows;
  bool aerial_window = false;
  std::optional<driver::landing::JumpButtons> jump_buttons;
#ifdef S4_NEUTRAL_LANDING
  std::optional<driver::neutral::Modes> modes;
  auto scope = driver::neutral::Scope::Neutral;
#endif
  bool profile_seen = false, new_saves = false;
  bool inspect_draws = false, sample_only = false, clear_signed_scene = false, probe_pictures = false;
  std::string draw_with, picture_frames;
  const char* draw_from_to = nullptr;
  bool warm_up_seen = false;
  const std::vector<std::string> args = arguments(argc, argv);
  for (size_t i = 1; i < args.size(); i += 2) {
    const std::string k = args[i];
    if (k == "--probe-update-only") { options.probe_update_only = true; --i; continue; }
    if (k == "--probe-draws") { inspect_draws = true; --i; continue; }
    if (k == "--probe-pictures") { probe_pictures = true; --i; continue; }
    if (k == "--sample-only") { sample_only = true; --i; continue; }
    if (k == "--clear-signed-scene") { clear_signed_scene = true; --i; continue; }
    const char* v = i + 1 < args.size() ? args[i + 1].c_str() : nullptr;
    bool ok = v != nullptr;
    if (!ok) {}
    else if (k == "--image") image = v;
    else if (k == "--script") script_path = v;
    else if (k == "--legacy-record" && !replay.record && !replay.replay) replay.record = v;
    else if (k == "--legacy-replay" && !replay.record && !replay.replay) replay.replay = v;
    else if (k == "--legacy-save-mode" && !replay.mode) replay.mode = v;
    else if (k == "--legacy-retry" && !replay.retry) replay.retry = v;
    else if (k == "--log") log_path = v;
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
    else if (k == "--legacy-outfits" && !options.legacy_outfits) options.legacy_outfits = v;
    else if (k == "--probe-base-files") options.partial_archives = v;
    else if (k == "--saves" || k == "--new-test-saves") {
      ok = !options.saves && *v;
      options.saves = v;
      new_saves = k == "--new-test-saves";
    }
    else if (k == "--draw") draw_with = v;
    else if (k == "--pictures") picture_frames = v;
    else if (k == "--draw-from-to") draw_from_to = v;
    else if (k == "--warm-up") { warm_up_seen = true; ok = number(v, windows.warm_up) && windows.warm_up <= 100000; }
    else if (k == "--frames") ok = number(v, frames);
    else if (k == "--from") ok = number(v, from);
    else if (k == "--time") ok = number(v, time);
    else if (k == "--check-restore") ok = number(v, every) && every >= replay_depth && every <= 1000000;
    else ok = false;
    if (!ok) { std::fprintf(stderr, "wrong argument: %s\n", k.c_str()); return 2; }
  }
  if (!image || (!script_path && !replay.replay) || !log_path || !frames || from >= frames || frames > 100000000) { std::fputs("needs --image, --script, --log and --frames, with --from below --frames\n", stderr); return 2; }
  if (replay && !replay.valid(options, script_path != nullptr, new_saves, frames)) {
    std::fputs("Use a complete Legacy game, no new saves and at most 216000 frames. "
               "--legacy-record DIR requires --script and accepts --legacy-save-mode auto|previous and --legacy-retry OTHER_DIR. "
               "--legacy-replay FILE replaces --script.\n", stderr);
    return 2;
  }
  options.start_time = time;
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
  if (!picture_frames.empty() && draw_with.empty()) { std::fputs("--pictures needs --draw\n", stderr); return 2; }
  if (sample_only && picture_frames.empty()) { std::fputs("--sample-only needs --pictures\n", stderr); return 2; }
  if (draw_from_to ? draw_with.empty() : warm_up_seen) { std::fputs("--warm-up needs --draw-from-to, and that needs --draw\n", stderr); return 2; }
  if (clear_signed_scene && draw_with != "card") { std::fputs("--clear-signed-scene requires --draw card\n", stderr); return 2; }
  if (sample_only) std::fputs("Diagnostic samples only. Intermediate graphics history is incomplete.\n", stderr);
  if (probe_pictures && (!options.probe_update_only || !options.partial_archives || draw_with.empty() || picture_frames.empty())) {
    std::fputs("--probe-pictures requires --probe-update-only, --probe-base-files, --draw and --pictures\n", stderr);
    return 2;
  }
  if (!draw_with.empty() && options.probe_update_only && !probe_pictures) {
    std::fputs("partial drawing needs explicit --probe-pictures\n", stderr);
    return 2;
  }
  if (options.partial_archives && !options.probe_update_only) { std::fputs("--probe-base-files requires --probe-update-only\n", stderr); return 2; }
  if (inspect_draws && !options.probe_update_only) { std::fputs("--probe-draws requires --probe-update-only\n", stderr); return 2; }
  if (options.probe_update_only) {
    if (!options.game) { std::fputs("a partial boot probe requires --game\n", stderr); return 2; }
    std::fputs("DIAGNOSTIC: incomplete base title. Excluded from gameplay and replay acceptance.\n", stderr);
    if (options.partial_archives) std::fputs("Testing four additional data archives.\n", stderr);
  }
  driver::Script script;
  std::string problem;
  if (draw_from_to && !windows.read(draw_from_to, frames, problem)) { std::fprintf(stderr, "%s\n", problem.c_str()); return 2; }
#ifdef S4_TRACE_WAITS
  driver::DrawWindows wait_windows;
  if (const char* ranges = std::getenv("S4_WAIT_WINDOWS")) {
    if (every || !wait_windows.read(ranges, frames, problem)) {
      std::fputs("S4_WAIT_WINDOWS needs ordered, nonoverlapping start-end ranges within a forward run without --check-restore\n", stderr);
      return 2;
    }
    sched::wait_trace::out = stderr;
  }
#else
  if (std::getenv("S4_WAIT_WINDOWS")) {
    std::fputs("S4_WAIT_WINDOWS needs a separate -DS4_TRACE_WAITS=ON build\n", stderr);
    return 2;
  }
#endif
  if (script_path && !script.read(script_path, problem)) { std::fprintf(stderr, "%s\n", problem.c_str()); return 2; }
  if (options.legacy_dash && !driver::movement_files::allowed(options.legacy_dash,
      {.log=log_path, .policy_dir=replay.mode ? replay.record : nullptr, .draw=draw_with,
       .windows=draw_from_to != nullptr, .cache=std::getenv("S4_PIPELINES"),
       .shader_dump=std::getenv("S4_SHADER_DUMP")})) {
    std::fputs("Use an existing Legacy movement file separate from diagnostic outputs.\n", stderr);
    return 2;
  }
  if (new_saves) {
    if (!options.game || options.probe_update_only) {
      std::fputs("--new-test-saves requires a complete game\n", stderr);
      return 2;
    }
    std::error_code error;
    const auto target = std::filesystem::path(reinterpret_cast<const char8_t*>(options.saves));
    if (!std::filesystem::create_directory(target, error)) {
      std::fputs("--new-test-saves requires a new directory under an existing parent\n", stderr);
      return 2;
    }
  }
  options.read_only_saves = options.saves && !new_saves;
  // Never truncate the recording, policy or a hard link to either as a log.
  FILE* log = std::fopen(log_path, replay ? "wbx" : "wb");
  if (!log) { std::fprintf(stderr, "cannot write %s\n", log_path); return 2; }
  os::print = messages;
  if (const char* trace = std::getenv("S4_VIDEO_TRACE"); trace && !std::strcmp(trace, "1")) {
    os::video_trace = [](const char* event, double timestamp, uint32_t result) {
      std::fprintf(stderr, "VIDEO %llu %s %.17g %u\n",
                   (unsigned long long)driver::frame(), event, timestamp, result);
    };
  }
  if (!driver::start(image, options)) return 1;
#ifdef S4_NEUTRAL_LANDING
  if (modes && !driver::neutral::enable(*modes, scope)) return 1;
#endif
  if (jump_windows && !driver::landing::enable_offline(*jump_windows,selected_buttons,aerial_window)) return 1;
  std::unique_ptr<host::title_replay::Run> recording;
  if (replay) {
    host::title_replay::Start boot{S4_REVISION, S4_BUILD, platform(), driver::hashes(), jump_windows, {}};
    boot.movement(os::legacy_dash::active.loaded_bytes());
    boot.jump_buttons = selected_buttons;
#ifdef S4_NEUTRAL_LANDING
    boot.manual = modes;
    boot.all_aerials = scope == driver::neutral::Scope::AllAerials;
#endif
    boot.aerial_window = aerial_window;
    boot.calibrated = (boot.all_aerials || aerial_window) && driver::landing::calibrated_windows();
    recording = std::make_unique<host::title_replay::Run>();
    if (!recording->start(replay, options, boot, frames, script.id, problem)) {
      std::fprintf(stderr, "%s\n", problem.c_str());
      std::fclose(log);
      return 1;
    }
    if (replay.record) {
      const auto& policy = recording->save_mode();
      std::fprintf(stderr, "Legacy replay mode %s (%s)\n", policy.automatic ? "auto" : "previous",
                   replay.mode ? "explicit" : policy.persisted ? "persisted" : "default");
    }
  }
  hash_commands = gfx::sink;
  if (!draw_with.empty()) {
    pictures = std::make_unique<driver::Pictures>();
    pictures->windows = windows;
    if (!pictures->open(draw_with, picture_frames, problem, clear_signed_scene, options.legacy_dash)) { std::fprintf(stderr, "%s\n", problem.c_str()); return 2; }
    if (const uint64_t* lost = windows && !sample_only ? pictures->outside() : nullptr) { std::fprintf(stderr, "picture %llu is outside the windows: it needs --sample-only\n", (unsigned long long)*lost); return 2; }
    for (const auto& w : windows.all) std::fprintf(stderr, "WINDOW %llu-%llu: every frame is drawn, and from %llu on for the warm-up\n", (unsigned long long)w.first, (unsigned long long)w.last, (unsigned long long)w.from);
  }
  if (inspect_draws) draw_probe = std::make_unique<gfx::DrawProbe>();
  if (options.probe_update_only) std::fputs("diagnostic incomplete base title\n", log);
#ifdef S4_NEUTRAL_LANDING
  if (modes) std::fprintf(log,"diagnostic Legacy %s landing %s %s\n",
                          scope == driver::neutral::Scope::AllAerials ? "aerial" : "neutral",
                          (*modes)[0] ? "manual" : "auto",(*modes)[1] ? "manual" : "auto");
#endif
  if (aerial_window) std::fputs("diagnostic Legacy standalone aerial window\n", log);
  if (jump_windows) std::fprintf(log, "diagnostic Legacy landing jump windows %u %u\n", (*jump_windows)[0], (*jump_windows)[1]);
  if (selected_buttons != driver::landing::default_buttons)
    std::fprintf(log, "diagnostic Legacy landing jump buttons %c %c\n",
                 selected_buttons[0] == os::PAD_X ? 'x' : 'y', selected_buttons[1] == os::PAD_X ? 'x' : 'y');
  if (options.legacy_outfits) std::fputs("diagnostic Legacy outfit overlay\n", log);
  if (options.legacy_auto_landing) std::fputs("diagnostic Legacy automatic landing requested\n", log);
  if (options.legacy_jump_startup) std::fputs("diagnostic Legacy jump startup requested\n", log);
  if (options.legacy_run) std::fputs("diagnostic Legacy run acceleration and speed requested\n", log);
  if (options.legacy_walk) std::fputs("diagnostic Legacy walk acceleration and speed requested\n", log);
  if (options.legacy_traction) std::fputs("diagnostic Legacy ground friction requested\n", log);
  if (options.legacy_air_drift) std::fputs("diagnostic Legacy horizontal air movement requested\n", log);
  if (options.legacy_fall_speed) std::fputs("diagnostic Legacy terminal and fast-fall speeds requested\n", log);
  if (options.legacy_jump_momentum) std::fputs("diagnostic Legacy horizontal jump momentum requested\n", log);
  if (options.legacy_gravity) std::fputs("diagnostic Legacy gravity and launch heights requested\n", log);
  if (options.legacy_dash) std::fputs("diagnostic Legacy initial dash requested\n", log);
  int missing = 0;
  for (uint32_t i = 0; i < game::import_count; ++i) missing += !game::import_list[i].is_data && !os::written(game::import_list[i].module, game::import_list[i].name);
  std::fprintf(log, "s4 frame log 1\nrevision %s\nbuild %s\nplatform %s\nstart_memory %016llX\nscript %016llX\nstart_time %llu\nfrom %llu\nframes %llu\nsystem_functions_missing %d\nframe pictures memory threads drawn heard\n", S4_REVISION, S4_BUILD, platform(),
               (unsigned long long)driver::hashes().memory, (unsigned long long)script.id, (unsigned long long)time, (unsigned long long)from, (unsigned long long)frames, missing);
  std::fflush(log);
  const auto t0 = std::chrono::steady_clock::now();
  uint64_t restores = 0, different = 0;
  driver::Hashes last{};
  using Clock = std::chrono::steady_clock;
  const char* audio_flag = std::getenv("S4_AUDIO_TRACE");
  const bool audio_trace = audio_flag && !std::strcmp(audio_flag, "1");
  const bool profile = std::getenv("S4_FRAME_PHASES") != nullptr;
  auto stamp = [&] { return profile ? Clock::now() : Clock::time_point{}; };
  while (driver::frame() < frames) {
    const uint64_t f = driver::frame();
    if (every) driver::capture();
    if (options.probe_update_only) { graphics.begin_frame(); gfx::sink = inspect; }
    const bool drawing = pictures && (windows ? windows.drawn(f) || (sample_only && pictures->near_sample(f)) : !sample_only || pictures->near_sample(f));
    if (pictures) { gfx::sink = probe_pictures ? inspect_and_draw : draw; pictures->drawing = drawing; }
    if (drawing) pictures->before(f);
    const auto start_step = stamp();
    const auto pads = recording ? recording->next(f, script) : std::optional{script.at(f)};
    if (!pads) { std::fputs("unexpected Legacy replay frame\n", stderr); std::fclose(log); return 1; }
#ifdef S4_TRACE_WAITS
    const bool watch = wait_windows && wait_windows.at(f);
    if (wait_windows) sched::wait_trace::select(f, watch);
    const auto before = watch ? os::display_counts() : os::DisplayCounts{};
#endif
    if (audio_trace) {
      audio_blocks[sound::TV] = audio_blocks[sound::GAMEPAD] = {};
      sound::sink = trace_audio;
    }
    const driver::Step s = driver::step(*pads);
    if (audio_trace) {
      sound::sink = sound::driver_digest;
      const auto tv = audio_blocks[sound::TV], pad = audio_blocks[sound::GAMEPAD];
      if (s == driver::Step::Done)
        std::fprintf(stderr, "AUDIO %llu tv %u %u pad %u %u\n",
                     (unsigned long long)f, tv.total, tv.nonzero, pad.total, pad.nonzero);
    }
#ifdef S4_TRACE_WAITS
    if (watch && s == driver::Step::Done) {
      ++sched::wait_trace::rows;
      const auto after = os::display_counts();
      std::fprintf(stderr, "WAIT display frame=%llu asked=%u shown=%u syncs=%u queued=%u\n", (unsigned long long)f,
                   after.asked - before.asked, after.shown - before.shown, after.syncs - before.syncs, after.asked - after.shown);
      sched::wait_trace::boundary();
    }
#endif
    const auto end_step = stamp();
    if (profile && !pictures && s == driver::Step::Done) {
      std::fprintf(stderr, "SIMULATION %llu step_ms %.4f\n", (unsigned long long)f,
                   std::chrono::duration<double, std::milli>(end_step - start_step).count());
    }
    if (pictures) {
      gfx::sink = hash_commands;                          // the replayed frames are not drawn
      if (!drawing) pictures->skipped();
      else if (s == driver::Step::Done) pictures->after(f, sample_only || windows);
      if (s != driver::Step::Done || (f + 1) % 600 == 0 || f + 1 == frames) pictures->report();
      if (s != driver::Step::Done || f + 1 == frames) pictures->finish();
    }
    if (options.probe_update_only) {
      gfx::sink = hash_commands;  // exclude the seven replayed frames from the counters
      if (s != driver::Step::Done || (f + 1) % 120 == 0 || f + 1 == frames)
        graphics.report(driver::frame());
    }
    if (s != driver::Step::Done) {
      uint32_t code = 0; os::finished(&code);
      std::fprintf(log, "stopped in frame %llu: %s\n", (unsigned long long)f, s == driver::Step::Ended ? "the game ended" : "no thread can run");
      std::fclose(log);
      std::fprintf(stderr, "\nstopped in frame %llu: %s, code %u\n%s", (unsigned long long)f, s == driver::Step::Ended ? "the game ended" : "no thread can run", code, driver::threads().c_str());
      return 1;
    }
    // During warmup only restore endpoints need a reference hash. Keep
    // capturing every frame so the first rollback can cross the log boundary.
    const bool checking = every && driver::frame() % every == 0;
    if (f < from && !checking) {
      if (profile && drawing) {
        const auto end = stamp();
        std::fprintf(stderr, "UNLOGGED %llu step_with_draw_ms %.4f after_step_ms %.4f\n", (unsigned long long)f,
                     std::chrono::duration<double, std::milli>(end_step - start_step).count(),
                     std::chrono::duration<double, std::milli>(end - end_step).count());
      }
      continue;
    }
    const auto start_hash = stamp();
    last = driver::hashes();
    if (profile && drawing) {
      const auto end_hash = stamp();
      auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
      std::fprintf(stderr, "PHASE %llu step_with_draw_ms %.4f after_step_ms %.4f hashes_ms %.4f\n",
                   (unsigned long long)f, ms(end_step - start_step), ms(start_hash - end_step), ms(end_hash - start_hash));
    }
    if (f >= from) std::fprintf(log, "%llu %u %016llX %016llX %016llX %016llX\n", (unsigned long long)f, driver::pictures(), (unsigned long long)last.memory, (unsigned long long)last.threads, (unsigned long long)last.drawn, (unsigned long long)last.heard);
    if (f % 600 == 0 || options.probe_update_only || (sample_only && drawing)) std::fflush(log);
    if (checking) {
      const auto before_replay = driver::landing::history();
#ifdef S4_NEUTRAL_LANDING
      const auto shoulders = driver::neutral::history();
#endif
      if (!driver::restore(driver::frame() - replay_depth)) { std::fputs("a capture is missing\n", stderr); return 1; }
      // At endpoint F the next restore starts at F + every - replay_depth,
      // at or beyond F. The forward loop captures that boundary, so no
      // intermediate replay checkpoint can be used by this diagnostic.
      for (uint64_t i = 0; i < replay_depth; ++i) {
        if (driver::step(recording ? recording->at(driver::frame()) : script.at(driver::frame())) != driver::Step::Done) break;
      }
      ++restores;
      if (driver::frame() != f + 1 || !(driver::hashes() == last) || driver::landing::history() != before_replay ||
#ifdef S4_NEUTRAL_LANDING
          driver::neutral::history() != shoulders ||
#endif
          driver::landing::configured() != jump_windows) { if (++different <= 3) std::fprintf(stderr, "frame %llu differs after going back 7\n", (unsigned long long)f); }
    }
  }
  if (every) std::fprintf(log, "restores %llu different %llu\n", (unsigned long long)restores, (unsigned long long)different);
  if (state::stats.digest_fallback) {
    std::fputs("configured digest mode unavailable\n", log);
    std::fclose(log);
    return 87;
  }
  if (replay.replay && !recording->finish(last, driver::pictures())) {
    std::fputs("Legacy playback ended in a different state\n", stderr);
    std::fputs("Legacy playback mismatch\n", log);
    std::fclose(log);
    return 1;
  }
  std::fputs("complete\n", log);
  const bool written = !std::ferror(log);
  if (std::fclose(log) || !written) { std::fputs("the log could not be written\n", stderr); return 1; }
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  if (draw_probe) draw_probe->report();
  std::fprintf(stderr, "\n%llu frames in %.1f s, %u pictures asked for\n", (unsigned long long)frames, seconds, driver::pictures());
  if (pictures && pictures->unwritten) { std::fputs("a picture could not be written\n", stderr); return 1; }
  if (recording && !different) {
    if (replay.record && !recording->finish(last, driver::pictures())) {
      std::fputs(recording->retried() ? "Legacy replay retry failed\n" : "Legacy replay save failed\n", stderr);
      return 1;
    }
    if (recording->retried()) std::fputs("Legacy replay recovered after failed write\n", stderr);
    std::fputs(replay.record ? "Legacy replay saved\n" : "Legacy playback matched\n", stderr);
  }
  if (new_saves && !different) {
    const bool pending = disk::pending();
    if (!disk::store(problem)) {
      std::fprintf(stderr, "test save failed: %s\n", problem.c_str());
      return 1;
    }
    std::fprintf(stderr, "TEST SAVE stored, pending flush before exit: %s\n", pending ? "yes" : "no");
  }
#ifdef S4_TRACE_WAITS
  if (wait_windows && !different) {
    std::fprintf(stderr, "WAIT complete frames=%llu rows=%llu\n", (unsigned long long)frames,
                 (unsigned long long)sched::wait_trace::rows);
    if (std::fflush(stderr) || std::ferror(stderr)) return 1;
  }
#endif
  return different ? 1 : 0;
}
