// Which frames of a run are drawn when only some stretches of it are: each window whole, and before it a warm-up that is drawn
// and neither judged nor timed. Everything is simulated either way.
//
// What the first frames of a window lack, and what the warm-up can do about it:
// - Pictures that the game makes anew in every frame are there after one. Light that is handed on from frame to frame starts
//   from whatever its surface held when it was drawn last, so it needs frames to settle: 60 of them, a second of the game.
// - Textures and buffers that the game changed meanwhile: its notes about that were not acted on, so Pictures tells the
//   renderer that all of memory may have changed. (A sparse run does not, and finds a change within 16 frames.)
// - Pictures that are made once, for example while a stage loads, are missing in all of the window if that was before the
//   warm-up. No warm-up helps against that: begin the window soon after the loading.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace driver {
struct DrawWindows {
  static constexpr uint64_t usual_warm_up = 60;
  struct Window { uint64_t first, last, from, frames = 0, clears = 0; };   // from: with the warm-up. The other two are counted
  std::vector<Window> all;                       // in order, none inside another
  uint64_t warm_up = usual_warm_up;
  explicit operator bool() const { return !all.empty(); }
  bool read(const std::string& text, uint64_t frames, std::string& why) {
    auto number = [&](size_t& at, uint64_t& v) {
      const size_t start = at;
      for (v = 0; at < text.size() && text[at] >= '0' && text[at] <= '9' && at - start < 9; ++at) v = v * 10 + unsigned(text[at] - '0');
      return at > start;
    };
    for (size_t at = 0;; ++at) {
      Window w{};
      if (!number(at, w.first) || at >= text.size() || text[at++] != '-' || !number(at, w.last) || (at < text.size() && text[at] != ',')) { why = "--draw-from-to takes windows like 2673-3190,13250-13850"; return false; }
      if (w.last < w.first || (!all.empty() && w.first <= all.back().last)) { why = "--draw-from-to takes windows in order that do not overlap"; return false; }
      if (w.last >= frames) { why = "a window of --draw-from-to ends after the run"; return false; }
      w.from = w.first - std::min(w.first, warm_up);
      all.push_back(w);
      if (at == text.size()) return true;
    }
  }
  Window* at(uint64_t frame) { for (auto& w : all) if (frame >= w.first && frame <= w.last) return &w; return nullptr; }
  bool drawn(uint64_t frame) const { return std::any_of(all.begin(), all.end(), [&](const Window& w) { return frame >= w.from && frame <= w.last; }); }
  // What was done, for tools/run_evidence.py: a light can only be judged where every frame was drawn.
  bool write(const char* path, bool clears_on, uint64_t clears) const {
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    std::fprintf(f, "s4 drawn windows 1\nwarm_up %llu\nscene_clears_on %d\nscene_clears %llu\nfirst last drawn_from frames scene_clears\n", (unsigned long long)warm_up, clears_on, (unsigned long long)clears);
    for (const auto& w : all) std::fprintf(f, "%llu %llu %llu %llu %llu\n", (unsigned long long)w.first, (unsigned long long)w.last, (unsigned long long)w.from, (unsigned long long)w.frames, (unsigned long long)w.clears);
    const bool ok = !std::ferror(f);
    return !std::fclose(f) && ok;
  }
};
}  // namespace driver
