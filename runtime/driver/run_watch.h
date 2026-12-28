// Accounts for every frame of a run that was drawn: which screens got a new picture, whether it was black or the same as
// before, what was left out and since when, and where the time went. It looks at a small copy of each finished picture,
// some frames later, so nothing waits for it. What it writes comes from the game: it stays in private/.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../gfx/draw_bridge.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>
#ifdef _WIN32
extern "C" __declspec(dllimport) int __stdcall K32GetProcessMemoryInfo(void*, void*, unsigned long);
extern "C" __declspec(dllimport) void* __stdcall GetCurrentProcess();
extern "C" __declspec(dllimport) void* __stdcall GetCurrentThread();
extern "C" __declspec(dllimport) int __stdcall QueryThreadCycleTime(void*, unsigned long long*);
#else
#include <ctime>
#include <sys/resource.h>
#endif

namespace driver {
class RunWatch {
public:
  static constexpr uint64_t block = 600;
  enum State {
    Old,                                                 // no new picture in this frame: the screen still has the last one
    New,
    Empty,                                               // the pictures were changed, but there was none for this screen
    Unknown                                              // there was one, and nobody could look at it
  };
  struct Screen { State state = Old; gfx::Look look; };
  struct Row { unsigned swaps = 0; Screen screen[2]; };  // TV, GamePad
  // Seconds since the start: drawing without the waits, writing files and looking at pictures.
  struct Cost { double drawing = 0, writing = 0; };

  // After each frame that was drawn. Call it before anybody takes the pictures off the card.
  void after(uint64_t frame, const gfx::DrawBridge& bridge, gfx::Card* card, const Cost& cost) {
    const auto now = std::chrono::steady_clock::now();
    const auto spent = card ? card->spent() : gfx::Card::Spent{};
    const Machine machine = Machine::now();
    if (last_ != std::chrono::steady_clock::time_point{} && timed(frame)) {
      auto& b = blocks_[frame / block];
      const double ms = std::chrono::duration<double, std::milli>(now - last_).count(), waits = (spent.waited + spent.back - spent_.waited - spent_.back) * 1e3,
                   drawing = (cost.drawing - cost_.drawing) * 1e3, writing = (cost.writing - cost_.writing) * 1e3;
      b.ms += ms; b.longest = std::max(b.longest, ms); ++b.frames;
      b.left_out += bridge.draws_left_out() - left_out_;
      b.memory = memory(); b.textures = card ? card->texture_bytes() : 0;
      b.drawing += std::max(0., drawing - waits); b.waiting += waits; b.game += std::max(0., ms - drawing - writing);
      b.faults += machine.faults - machine_.faults; b.worked += machine.worked - machine_.worked; b.passed += machine.passed - machine_.passed;
      if (whole_.size() < 1 << 20) {
        whole_.push_back((float)ms); drawing_.push_back((float)std::max(0., drawing - waits)); waiting_.push_back((float)waits); game_.push_back((float)std::max(0., ms - drawing - writing));
        of_.push_back(frame); writing_.push_back((float)std::max(0., writing));
      }
    }
    if (bridge.draws_left_out() != left_out_ || bridge.left_out().size() != since_.size()) for (const auto& [why, n] : bridge.left_out()) since_.emplace(why, frame);
    left_out_ = bridge.draws_left_out(); cost_ = cost; spent_ = spent; machine_ = machine;
    last_ = now;
    auto& row = rows_[frame];
    row.swaps = unsigned(bridge.scan().swaps() - swaps_);
    swaps_ = bridge.scan().swaps();
    if (row.swaps) for (unsigned i = 0; i < 2; ++i) {
      const uint32_t which = i ? 4 : 1;
      const uint64_t id = bridge.scan().on_card(which);
      if (id && card) { row.screen[i].state = Unknown; card->watch(id, frame * 2 + i); }             // New when the look comes back
      else if (const auto* image = bridge.presented(which)) row.screen[i] = {New, gfx::Look::of(frame, image->rgba.data(), image->rgba.size())};
      else row.screen[i].state = Empty;
    }
    if (card) take(card->watched(false));
  }
  void after(uint64_t frame, const gfx::DrawBridge& bridge, gfx::Card* card) { after(frame, bridge, card, Cost()); }
  // Frames in which nothing was drawn on purpose do not count as slow or fast.
  void skipped() { last_ = {}; gaps_ = true; }
  // Only these frames count for the times, and with some of these report() writes them although others were left out. Each window
  // must come after drawn frames of its own: the first one after a gap has no time.
  void only(uint64_t first, uint64_t last) { only_.push_back({first, last}); }
  // Saving a picture waited for the card. That is part of the time to write it and not of the next frame.
  void waited_for_a_picture(const gfx::Card* card) { if (card) spent_ = card->spent(); }
  // At the end, once. times: a file for the milliseconds of each frame, without the time to save pictures. Not when frames were
  // left out on purpose: then the ones that were drawn say nothing about speed, except whole stretches of them. See only().
  void report(gfx::Card* card, const char* path, const char* times = nullptr) {
    if (FILE* f = times && (!gaps_ || !only_.empty()) ? std::fopen(times, "wb") : nullptr) {
      std::fputs("frame ms game drawing waiting\n", f);
      for (size_t i = 0; i < of_.size(); ++i)
        std::fprintf(f, "%llu %.3f %.3f %.3f %.3f\n", (unsigned long long)of_[i], std::max(0., double(whole_[i]) - writing_[i]), game_[i], drawing_[i], waiting_[i]);
      std::fclose(f);
    }
    if (card) take(card->watched(true));
    static constexpr const char* names[] = {"old", "new", "empty", "unknown"};
    FILE* f = path ? std::fopen(path, "wb") : nullptr;
    if (f) std::fputs("frame swaps tv tv_lit_per_1000 tv_changed gamepad gamepad_lit_per_1000 gamepad_changed\n", f);
    struct Total { std::vector<uint64_t> dark, empty, old, unknown; uint64_t fresh = 0, repeats = 0, still = 0, still_at = 0, run = 0, from = 0; const gfx::Look* before = nullptr; } totals[2];
    uint64_t replaced = 0;
    for (const auto& [frame, row] : rows_) {
      if (row.swaps > 1) replaced += row.swaps - 1;
      if (f) std::fprintf(f, "%llu %u", (unsigned long long)frame, row.swaps);
      for (unsigned i = 0; i < 2; ++i) {
        auto& t = totals[i];
        const auto& s = row.screen[i];
        bool changed = false;
        if (s.state == New) {
          ++t.fresh;
          if (s.look.dark()) t.dark.push_back(frame);
          changed = !t.before || t.before->sum != s.look.sum || t.before->cells != s.look.cells;
          if (changed) { t.run = 0; t.from = frame; } else { ++t.repeats; if (++t.run > t.still) { t.still = t.run; t.still_at = t.from; } }
          t.before = &s.look;
        } else (s.state == Old ? t.old : s.state == Empty ? t.empty : t.unknown).push_back(frame);
        if (f) std::fprintf(f, " %s %d %d", names[s.state], s.look.cells ? int(uint64_t(s.look.lit) * 1000 / s.look.cells) : -1, changed);
      }
      if (f) std::fputc('\n', f);
    }
    if (f) std::fclose(f);
    for (unsigned i = 0; i < 2; ++i) {
      const auto& t = totals[i];
      const char* name = i ? "GamePad" : "TV";
      std::fprintf(stderr, "SCREENS %s: %llu new pictures in %zu frames, %llu of them the same as the one before, %zu black%s\n", name, (unsigned long long)t.fresh, rows_.size(), (unsigned long long)t.repeats, t.dark.size(), ranges(t.dark).c_str());
      if (!t.old.empty()) std::fprintf(stderr, "SCREENS %s: %zu frames without a new picture%s\n", name, t.old.size(), ranges(t.old).c_str());
      if (!t.empty.empty()) std::fprintf(stderr, "SCREENS %s: %zu frames in which it got nothing%s\n", name, t.empty.size(), ranges(t.empty).c_str());
      if (!t.unknown.empty()) std::fprintf(stderr, "SCREENS %s: %zu pictures nobody could look at%s\n", name, t.unknown.size(), ranges(t.unknown).c_str());
      if (t.still) std::fprintf(stderr, "SCREENS %s: the longest without any change: %llu, from frame %llu\n", name, (unsigned long long)t.still + 1, (unsigned long long)t.still_at);
    }
    if (replaced) std::fprintf(stderr, "SCREENS %llu pictures were replaced within their own frame\n", (unsigned long long)replaced);
    for (const auto& [why, frame] : since_) std::fprintf(stderr, "SINCE frame %llu left out: %s\n", (unsigned long long)frame, why.c_str());
    for (const auto& [n, b] : blocks_)
      std::fprintf(stderr, "PACE from frame %llu: %.1f a second, longest %.1f ms, %llu draws left out, %.0f MB of textures, %.0f MB in all\n", (unsigned long long)(n * block),
                   b.ms > 0 ? double(b.frames) * 1e3 / b.ms : 0., b.longest, (unsigned long long)b.left_out, double(b.textures) / 1e6, double(b.memory) / 1e6);
    // Whether it was slow because of what we do, or because others had the processor or the memory
    for (const auto& [n, b] : blocks_)
      std::fprintf(stderr, "TIME from frame %llu, for each: the game %.1f ms, our side %.1f ms, waiting %.1f ms. This thread had a processor %.0f%% of the time, %.0f pages of memory were brought in\n", (unsigned long long)(n * block),
                   b.game / double(b.frames), b.drawing / double(b.frames), b.waiting / double(b.frames), b.passed > 0 ? b.worked * 100 / b.passed : 0., double(b.faults) / double(b.frames));
    auto time = [](const char* what, const std::vector<float>& v) { std::fprintf(stderr, "TIME %s: %s\n", what, gfx::Spread::of(v).text().c_str()); };
    time("whole frames", whole_); time("the game, with its sums for the log", game_); time("our side of drawing", drawing_);
    time("waiting for the card, with pixels coming back", waiting_);
    time("the card itself", card ? card->card_times() : std::vector<float>{});
    if (card) std::fprintf(stderr, "%s\n", card->presents().report().c_str());
    else std::fputs("PRESENT not measured: drawn without a graphics card\n", stderr);
  }
  const std::map<uint64_t, Row>& rows() const { return rows_; }
  static uint64_t memory() {                             // what this program has in real memory
#ifdef _WIN32
    struct { unsigned long size, faults; size_t most, now, rest[6]; } m{};
    m.size = sizeof m;
    return K32GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m) ? m.now : 0;
#else
    unsigned long long kb = 0;
    char line[128];
    FILE* f = std::fopen("/proc/self/status", "r");
    if (!f) return 0;
    while (std::fgets(line, sizeof line, f)) if (std::sscanf(line, "VmRSS: %llu", &kb) == 1) break;
    std::fclose(f);
    return kb * 1024;
#endif
  }

private:
  struct Block { double ms = 0, longest = 0, game = 0, drawing = 0, waiting = 0, worked = 0, passed = 0; uint64_t frames = 0, left_out = 0, textures = 0, memory = 0, faults = 0; };
  // Since some start: how long this thread was at work and how much time passed, in the same unit, and the page faults of the program.
  struct Machine {
    double worked = 0, passed = 0; uint64_t faults = 0;
    static Machine now() {
#ifdef _WIN32
      struct { unsigned long size, faults; size_t rest[8]; } m{};
      m.size = sizeof m;
      unsigned long long cycles = 0;
      QueryThreadCycleTime(GetCurrentThread(), &cycles);
      return {double(cycles), double(__builtin_ia32_rdtsc()), K32GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m) ? m.faults : 0};
#else
      timespec t{};
      clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
      rusage r{};
      getrusage(RUSAGE_SELF, &r);
      return {double(t.tv_sec) + double(t.tv_nsec) * 1e-9, std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), uint64_t(r.ru_minflt + r.ru_majflt)};
#endif
    }
  };
  std::map<uint64_t, Row> rows_;
  std::map<uint64_t, Block> blocks_;
  std::map<std::string, uint64_t> since_;                // what was left out, and the first frame with it
  std::vector<float> whole_, game_, drawing_, waiting_;
  std::vector<uint64_t> of_;                             // the frame that each of these belongs to
  std::vector<float> writing_;
  bool gaps_ = false;
  std::vector<std::pair<uint64_t, uint64_t>> only_;
  bool timed(uint64_t frame) const { return only_.empty() || std::any_of(only_.begin(), only_.end(), [&](const auto& w) { return frame >= w.first && frame <= w.second; }); }
  std::chrono::steady_clock::time_point last_{};
  Cost cost_;
  gfx::Card::Spent spent_;
  Machine machine_;
  uint64_t swaps_ = 0, left_out_ = 0;
  void take(const std::vector<gfx::Look>& seen) { for (const auto& l : seen) if (const auto r = rows_.find(l.tag / 2); r != rows_.end()) r->second.screen[l.tag & 1] = {New, l}; }
  static std::string ranges(const std::vector<uint64_t>& frames) {
    std::string out;
    unsigned n = 0;
    for (size_t i = 0; i < frames.size();) {
      size_t k = i;
      while (k + 1 < frames.size() && frames[k + 1] <= frames[k] + 1) ++k;
      if (n++ < 24) out += (out.empty() ? ": " : ", ") + std::to_string(frames[i]) + (k > i ? "-" + std::to_string(frames[k]) : "");
      i = k + 1;
    }
    return n > 24 ? out + " and " + std::to_string(n - 24) + " more stretches" : out;
  }
};
}  // namespace driver
