// Plays the game with no picture, no sound and an input script, and writes down a hash of every frame.
//
//     headless --image image.bin --script input.txt --frames N --log out.txt [--game game.wua] [--saves folder]
//              [--time ticks] [--from frame] [--check-restore every] [--draw card|cpu|both [--pictures 1500,2940]]
//              [--sample-only] [--draw-from-to 2673-3190,13250-13850 [--warm-up 60]]
//              [--probe-update-only --probe-base-files DIR --probe-pictures]
//
// --saves is only read: this program never changes it. Without it the game finds no save data.
// --from: log only from that frame on, for example the start of a match. The frames before it still run.
// --check-restore E: after every E frames go back 7 and play them again; they must end the same.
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
#include "../state/save.h"
#include "graphics_probe.h"
#include "pictures.h"
#include "../gfx/draw_probe.h"
#include "game.h"
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include "arguments.h"
#ifndef S4_REVISION
#define S4_REVISION "unknown"
#endif
#ifndef S4_BUILD
#define S4_BUILD "unknown"
#endif

static bool number(const char* text, uint64_t& v) {
  const char* end = text + std::strlen(text);
  const auto r = std::from_chars(text, end, v);
  return r.ec == std::errc{} && r.ptr == end;
}
static const char* platform() {
#if defined(_WIN32) && defined(__x86_64__)
  return "windows x86-64";
#elif defined(__APPLE__)
  return "apple arm64";
#elif defined(__aarch64__)
  return "linux arm64";
#else
  return "linux x86-64";
#endif
}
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
  uint64_t frames = 0, from = 0, every = 0, time = 0;
  driver::DrawWindows windows;
  os::Options options;
  bool profile_seen = false;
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
    else if (k == "--log") log_path = v;
    else if (k == "--game") options.game = v;
    else if (k == "--profile" && !profile_seen) {
      profile_seen = true;
      options.legacy_profile = !std::strcmp(v, "legacy");
      ok = options.legacy_profile || !std::strcmp(v, "vanilla");
    }
    else if (k == "--legacy-outfits" && !options.legacy_outfits) options.legacy_outfits = v;
    else if (k == "--probe-base-files") options.partial_archives = v;
    else if (k == "--saves") options.saves = v;
    else if (k == "--draw") draw_with = v;
    else if (k == "--pictures") picture_frames = v;
    else if (k == "--draw-from-to") draw_from_to = v;
    else if (k == "--warm-up") { warm_up_seen = true; ok = number(v, windows.warm_up) && windows.warm_up <= 100000; }
    else if (k == "--frames") ok = number(v, frames);
    else if (k == "--from") ok = number(v, from);
    else if (k == "--time") ok = number(v, time);
    else if (k == "--check-restore") ok = number(v, every) && every >= 7 && every <= 1000000;
    else ok = false;
    if (!ok) { std::fprintf(stderr, "wrong argument: %s\n", k.c_str()); return 2; }
  }
  if (!image || !script_path || !log_path || !frames || from >= frames || frames > 100000000) { std::fputs("needs --image, --script, --log and --frames, with --from below --frames\n", stderr); return 2; }
  options.start_time = time;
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
  if (!script.read(script_path, problem)) { std::fprintf(stderr, "%s\n", problem.c_str()); return 2; }
  FILE* log = std::fopen(log_path, "wb");
  if (!log) { std::fprintf(stderr, "cannot write %s\n", log_path); return 2; }
  os::print = messages;
  if (!driver::start(image, options)) return 1;
  hash_commands = gfx::sink;
  if (!draw_with.empty()) {
    pictures = std::make_unique<driver::Pictures>();
    pictures->windows = windows;
    if (!pictures->open(draw_with, picture_frames, problem, clear_signed_scene)) { std::fprintf(stderr, "%s\n", problem.c_str()); return 2; }
    if (const uint64_t* lost = windows && !sample_only ? pictures->outside() : nullptr) { std::fprintf(stderr, "picture %llu is outside the windows: it needs --sample-only\n", (unsigned long long)*lost); return 2; }
    for (const auto& w : windows.all) std::fprintf(stderr, "WINDOW %llu-%llu: every frame is drawn, and from %llu on for the warm-up\n", (unsigned long long)w.first, (unsigned long long)w.last, (unsigned long long)w.from);
  }
  if (inspect_draws) draw_probe = std::make_unique<gfx::DrawProbe>();
  if (options.probe_update_only) std::fputs("diagnostic incomplete base title\n", log);
  if (options.legacy_outfits) std::fputs("diagnostic Legacy outfit overlay\n", log);
  int missing = 0;
  for (uint32_t i = 0; i < game::import_count; ++i) missing += !game::import_list[i].is_data && !os::written(game::import_list[i].module, game::import_list[i].name);
  std::fprintf(log, "s4 frame log 1\nrevision %s\nbuild %s\nplatform %s\nstart_memory %016llX\nscript %016llX\nstart_time %llu\nfrom %llu\nframes %llu\nsystem_functions_missing %d\nframe pictures memory threads drawn heard\n", S4_REVISION, S4_BUILD, platform(),
               (unsigned long long)driver::hashes().memory, (unsigned long long)script.id, (unsigned long long)time, (unsigned long long)from, (unsigned long long)frames, missing);
  std::fflush(log);
  const auto t0 = std::chrono::steady_clock::now();
  uint64_t restores = 0, different = 0;
  driver::Hashes last{};
  while (driver::frame() < frames) {
    const uint64_t f = driver::frame();
    if (every) driver::capture();
    if (options.probe_update_only) { graphics.begin_frame(); gfx::sink = inspect; }
    const bool drawing = pictures && (windows ? windows.drawn(f) || (sample_only && pictures->near_sample(f)) : !sample_only || pictures->near_sample(f));
    if (pictures) { gfx::sink = probe_pictures ? inspect_and_draw : draw; pictures->drawing = drawing; }
    if (drawing) pictures->before(f);
    const driver::Step s = driver::step(script.at(f));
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
    if (f < from && !checking) continue;
    last = driver::hashes();
    if (f >= from) std::fprintf(log, "%llu %u %016llX %016llX %016llX %016llX\n", (unsigned long long)f, driver::pictures(), (unsigned long long)last.memory, (unsigned long long)last.threads, (unsigned long long)last.drawn, (unsigned long long)last.heard);
    if (f % 600 == 0 || options.probe_update_only || (sample_only && drawing)) std::fflush(log);
    if (checking) {
      if (!driver::restore(driver::frame() - 7)) { std::fputs("a capture is missing\n", stderr); return 1; }
      for (int i = 0; i < 7; ++i) { driver::capture(); if (driver::step(script.at(driver::frame())) != driver::Step::Done) break; }
      ++restores;
      if (driver::frame() != f + 1 || !(driver::hashes() == last)) { if (++different <= 3) std::fprintf(stderr, "frame %llu differs after going back 7\n", (unsigned long long)f); }
    }
  }
  if (every) std::fprintf(log, "restores %llu different %llu\n", (unsigned long long)restores, (unsigned long long)different);
  if (state::stats.digest_fallback) {
    std::fputs("configured digest mode unavailable\n", log);
    std::fclose(log);
    return 87;
  }
  std::fputs("complete\n", log);
  const bool written = !std::ferror(log);
  if (std::fclose(log) || !written) { std::fputs("the log could not be written\n", stderr); return 1; }
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  if (draw_probe) draw_probe->report();
  std::fprintf(stderr, "\n%llu frames in %.1f s, %u pictures asked for\n", (unsigned long long)frames, seconds, driver::pictures());
  if (pictures && pictures->unwritten) { std::fputs("a picture could not be written\n", stderr); return 1; }
  return different ? 1 : 0;
}
