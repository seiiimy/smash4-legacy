// Draws the game while it runs without a window and saves chosen frames as pictures. For finding out what is still missing:
// anything we cannot draw is left out and counted by name. The pictures come from the game, so they stay in private/.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../gfx/draw_bridge.h"
#include "../gfx/vulkan_draw.h"
#include "../gfx/pipeline_file.h"
#include "draw_windows.h"
#include "run_watch.h"
#include "side_by_side.h"
#include "movement_files.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <utility>

#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
#include "driver.h"
namespace gfx::attachment_trace {
void begin(uint64_t);
void finish(uint64_t, uint64_t);
}
#endif
namespace driver {
class Pictures {
public:
  uint64_t saved = 0, unwritten = 0;
  DrawWindows windows;                           // none: whoever calls decides alone what is drawn. Set it before open()
  // where: "card", "cpu", or "both" to compare them draw by draw in the frames asked for, which are the card's then.
  // frames: numbers with commas between them.
  bool open(const std::string& where, const std::string& frames, std::string& why, bool clear_signed_scene = false,
            const char* movement = nullptr) {
    if (clear_signed_scene && where != "card") { why = "--clear-signed-scene requires --draw card"; return false; }
    const bool coverage = where == "coverage";
    if (where == "card" || where == "both" || coverage) {
      card_.reset(coverage ? gfx::open_coverage_probe(why, false) : gfx::open_vulkan(why));
      if (!card_) { why = "NO GRAPHICS CARD: " + why; return false; }
      std::fprintf(stderr, "drawing on %s\n", card_->fault());
      cache_.load(*card_);
    } else if (where != "cpu") { why = "--draw takes card, cpu, both or coverage"; return false; }
    for (size_t at = 0; at < frames.size();) {
      const size_t end = std::min(frames.find(',', at), frames.size());
      const std::string one = frames.substr(at, end - at);
      if (one.empty() || one.size() > 9 || one.find_first_not_of("0123456789") != std::string::npos) { why = "--pictures takes frame numbers with commas"; return false; }
      const auto frame = std::stoull(one);
      if (movement && (!movement_files::separate(movement_files::utf8(movement), picture_name(frame, 1)) ||
                       !movement_files::separate(movement_files::utf8(movement), picture_name(frame, 4)))) {
        why = "Keep the movement file separate from captured pictures";
        return false;
      }
      wanted_.insert(frame);
      at = end + 1;
    }
    bridge_ = std::make_unique<gfx::DrawBridge>();
    bridge_->use(card_.get());
    bridge_->keep_going();
    bridge_->surfaces().clear_signed_scene = clear_signed_scene;
    // S4_SCENE_CLEARS=0: see whether the scene still needs this help. It was written before colors with signs were rounded
    // to what their format holds, which made lights pile up.
    const char* help = std::getenv("S4_SCENE_CLEARS");
    const char* cpu = std::getenv("S4_CPU_SCENE_CLEARS");
    const bool cpu_preview = where == "cpu" && cpu && std::string(cpu) == "1";
    bridge_->surfaces().prevent_light_feedback = cpu_preview ||
        (where == "card" && !clear_signed_scene && !(help && *help == '0'));
    if (cpu_preview) std::fputs("CPU scene clear diagnostic enabled. Exclude from rendering approval.\n", stderr);
    if (where == "both" || coverage) {
      if (coverage) {
        fixed_.reset(gfx::open_coverage_probe(why, true));
        if (!fixed_) return false;
        std::fputs("COVERAGE native vs fixed Vulkan, diagnostic only. Exclude timings.\n", stderr);
      }
      other_ = std::make_unique<gfx::DrawBridge>();
      if (fixed_) other_->use(fixed_.get());
      other_->keep_going();
      sides_ = std::make_unique<SideBySide>(*bridge_, *other_, coverage ? "native Vulkan" : "the card", coverage ? "fixed Vulkan" : "the CPU");
    }
    if (!wanted_.empty()) std::filesystem::create_directories("pictures");
    for (const auto& w : windows.all) watch_.only(w.first, w.last);
    return true;
  }
  bool near_sample(uint64_t frame) const {
    const auto next = wanted_.lower_bound(frame);
    return next != wanted_.end() && *next - frame <= 2;
  }
  // The first picture asked for that no window has, or nothing
  const uint64_t* outside() const {
    for (const uint64_t& f : wanted_) if (std::none_of(windows.all.begin(), windows.all.end(), [&](const auto& w) { return f >= w.first && f <= w.last; })) return &f;
    return nullptr;
  }
  void before(uint64_t frame) {
#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
    requested_before_ = driver::pictures();
    if (card_ && !sides_) gfx::attachment_trace::begin(frame);
#endif
    // The game's notes about what it wrote went by unheard while nothing was drawn. This one is only for the caches of the
    // chip, so it says nothing about surfaces: whether the game wrote over one is seen when it is used.
    const uint32_t everything[] = {gfx::MARK | uint32_t(gfx::INVALIDATE) << 12 | 3, 2, 0, 0xFFFFFFFF};
    if (std::exchange(missed_, false) && windows) bridge_->submit(everything, 4);         // the other bridge follows this one
    if (sides_) sides_->begin(frame, wanted_.count(frame));
  }
  // false: a frame that nobody wants to see. Its commands are looked at for the state they leave.
  bool drawing = true;
  void command(const uint32_t* words, size_t count) {
    if (!drawing) { bridge_->learn(words, count); return; }
    const auto start = std::chrono::steady_clock::now();
    bridge_->submit(words, count);
    spent_ += std::chrono::steady_clock::now() - start;
  }
  void after(uint64_t frame, bool sample_only = false) {
#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
    std::fprintf(stderr, "GUEST_SWAP %llu %u %u\n", (unsigned long long)frame, requested_before_, driver::pictures());
    if (card_ && !sides_) gfx::attachment_trace::finish(bridge_->scan().on_card(1), bridge_->scan().on_card(4));
#endif
    auto seconds = [](std::chrono::steady_clock::duration d) { return std::chrono::duration<double>(d).count(); };
    watch_.after(frame, *bridge_, card_.get(), {seconds(spent_), seconds(written_)});
    const uint64_t clears = bridge_->surfaces().scene_clears - std::exchange(clears_, bridge_->surfaces().scene_clears);
    if (auto* w = windows.at(frame)) { ++w->frames; w->clears += clears; }
    if (!wanted_.count(frame)) return;
    const auto start = std::chrono::steady_clock::now();
    const auto& row = watch_.rows().at(frame);
    for (const uint32_t screen : {1u, 4u}) {
      const auto* image = bridge_->presented(screen);
      if (fixed_) {
        const auto* ref = other_->presented(screen);
        const char* label = screen == 1 ? "TV" : "GamePad";
        if (!image || !ref || !image->width || !image->height || image->width != ref->width ||
            image->height != ref->height || image->rgba.size() != size_t(image->width) * image->height ||
            image->rgba.size() != ref->rgba.size()) {
          std::fprintf(stderr, "COVERAGE %llu %s unavailable or different sizes\n", (unsigned long long)frame, label);
          ++unwritten;
        } else {
          size_t different = 0, first = 0;
          for (size_t i = 0; i < image->rgba.size(); ++i) if (image->rgba[i] != ref->rgba[i]) {
            if (!different) first = i;
            ++different;
          }
          std::fprintf(stderr, "COVERAGE %llu %s %zu/%zu RGBA pixels differ", (unsigned long long)frame, label, different, image->rgba.size());
          if (different) std::fprintf(stderr, ", first (%zu,%zu)", first % image->width, first / image->width);
          std::fputc('\n', stderr);
        }
      }
      if (image && std::getenv("S4_TRACE_SCANOUT")) {
        if (const auto* src = bridge_->surfaces().screen_source(screen))
          std::fprintf(stderr, "SCANOUT %llu %s source=%08x pitch=%u rows=%u mode=%u format=%x\n",
                       (unsigned long long)frame, screen == 1 ? "TV" : "GamePad",
                       src->base(), src->pitch, src->rows, src->mode, src->format);
      }
      const bool fresh = row.screen[screen == 4].state != RunWatch::Old;
      const std::string name = picture_name(frame, screen);
      size_t lit = 0;
      if (image) for (const uint32_t c : image->rgba) lit += (c >> 8) != 0;
      std::fprintf(stderr, "PICTURE %llu %s: %s, %zu lit pixels\n", (unsigned long long)frame, screen == 1 ? "TV" : "GamePad", image ? fresh ? "drawn" : "of an earlier frame" : "nothing", lit);
      if (image) { if (save(name, *image)) ++saved; else ++unwritten; }
    }
    written_ += std::chrono::steady_clock::now() - start;
    if (windows) watch_.waited_for_a_picture(card_.get());
    // A stop between 600-frame reports used to leave the last pictures with stale draw counts.
    // Keep the partial counts distinct from the final DRAWN report.
    if (sample_only) {
      std::fprintf(stderr, "SAMPLE through frame %llu: %llu drawn, %llu approximate, %llu left out, %llu scene clears\n",
                   (unsigned long long)frame, (unsigned long long)drawn(), (unsigned long long)bridge_->approximate_draws(),
                   (unsigned long long)left_out(), (unsigned long long)bridge_->surfaces().scene_clears);
      std::fflush(stderr);
    }
  }
  void skipped() { watch_.skipped(); missed_ = true; }
  void finish() {
    if (windows && !windows.write("windows.txt", bridge_->surfaces().prevent_light_feedback || bridge_->surfaces().clear_signed_scene, bridge_->surfaces().scene_clears)) ++unwritten;
    if (bridge_->surfaces().clear_signed_scene || bridge_->surfaces().scene_clears)
      std::fprintf(stderr, "SCENE CLEARS %llu, diagnostic only\n", (unsigned long long)bridge_->surfaces().scene_clears);
    watch_.report(card_.get(), "screens.txt", "times.txt");
    if (card_) cache_.save(*card_);
    if (fixed_) std::fprintf(stderr, "COVERAGE compared %llu draws, %llu differences, fixed omissions %llu\n",
                             (unsigned long long)sides_->compared, (unsigned long long)sides_->found, (unsigned long long)other_->draws_left_out());
    else if (sides_) std::fprintf(stderr, "COMPARED %llu draws on the card and the CPU, %llu differences\n", (unsigned long long)sides_->compared, (unsigned long long)sides_->found);
  }
  uint64_t drawn() const { return bridge_->rendered() - bridge_->draws_left_out(); }
  uint64_t left_out() const { return bridge_->draws_left_out(); }
  void report() const {
    std::fprintf(stderr, "DRAWN %llu of %llu draws, %llu streamed vertices, %.1f s spent drawing\n", (unsigned long long)drawn(),
                 (unsigned long long)bridge_->draws(), (unsigned long long)bridge_->streamed(), std::chrono::duration<double>(spent_).count());
    if (const auto movies = bridge_->scan().movie_draws())
      std::fprintf(stderr, "APPROXIMATE %llu draws including %llu NV12 movie conversions\n",
                   (unsigned long long)bridge_->approximate_draws(), (unsigned long long)movies);
    else if (bridge_->approximate_draws()) std::fprintf(stderr, "APPROXIMATE %llu draws with an anisotropic filter or four texels of exchanged channels\n", (unsigned long long)bridge_->approximate_draws());
    // Where the time goes, for the next thing to make faster
    if (card_) std::fprintf(stderr, "%s\n", card_->report().c_str());
    for (const auto& [why, n] : bridge_->scan().read_back()) std::fprintf(stderr, "BACK %llu times: %s\n", (unsigned long long)n, why.c_str());
    if (bridge_->scan().vertices_back()) std::fprintf(stderr, "BACK %llu times: streamed vertices\n", (unsigned long long)bridge_->scan().vertices_back());
    for (const auto& [why, n] : bridge_->scan().streams_here()) std::fprintf(stderr, "BY HAND %llu streams, the card could not: %s\n", (unsigned long long)n, why.c_str());
    for (const auto& [why, n] : bridge_->scan().assumed()) std::fprintf(stderr, "TAKEN AS %llu draws: %s\n", (unsigned long long)n, why.c_str());
    for (const auto& [why, n] : bridge_->left_out()) {
      const auto& examples = bridge_->scan().examples();
      const auto first = examples.find(why);
      std::fprintf(stderr, "LEFT OUT %llu %s%s%s\n", (unsigned long long)n, why.c_str(), first == examples.end() ? "" : ". The first: ", first == examples.end() ? "" : first->second.c_str());
    }
  }

private:
  static std::string picture_name(uint64_t frame, unsigned screen) {
    return "pictures/" + std::to_string(frame) + (screen == 1 ? "-tv.bmp" : "-gamepad.bmp");
  }
  std::unique_ptr<gfx::Card> card_, fixed_;              // goes after the bridge that uses it
  std::unique_ptr<gfx::DrawBridge> bridge_, other_;
  std::unique_ptr<SideBySide> sides_;            // goes before both
  std::set<uint64_t> wanted_;
  gfx::PipelineFile cache_;
  RunWatch watch_;
  bool missed_ = false;                          // frames went by that were not drawn
#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
  uint32_t requested_before_ = 0;
#endif
  uint64_t clears_ = 0;
  std::chrono::steady_clock::duration spent_{}, written_{};
  static bool save(const std::string& name, const gfx::Scanout::Image& image) {
    FILE* f = std::fopen(name.c_str(), "wb");
    if (!f) return false;
    uint8_t head[54] = {'B', 'M'};
    auto put = [&](int at, uint32_t v) { for (int i = 0; i < 4; ++i) head[at + i] = uint8_t(v >> (8 * i)); };
    put(2, 54 + image.width * image.height * 4); put(10, 54); put(14, 40); put(18, image.width); put(22, 0u - image.height); put(26, 1 | 32u << 16);
    std::vector<uint8_t> rows(size_t(image.width) * image.height * 4);
    for (size_t i = 0; i < image.rgba.size(); ++i) { const uint32_t c = image.rgba[i]; rows[i * 4] = uint8_t(c >> 8); rows[i * 4 + 1] = uint8_t(c >> 16); rows[i * 4 + 2] = uint8_t(c >> 24); rows[i * 4 + 3] = 255; }
    const bool ok = std::fwrite(head, 1, sizeof head, f) == sizeof head && std::fwrite(rows.data(), 1, rows.size(), f) == rows.size();
    return !std::fclose(f) && ok;
  }
};
}  // namespace driver
