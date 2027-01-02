// The renderer's surfaces: what the game draws, copies and shows. Runs on the submitting thread and never writes to
// guest memory.
//
// A color or depth surface is read from memory the first time it is drawn to, whether or not the game cleared it.
// It stays here as plain rows of pixels. When something else needs the same memory (another layout or format, a
// texture, a different target) its pixels are put back into the chip's memory (gpu_memory.h) in the console's own tile
// layout, so every view of the same bytes agrees.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "aperture.h"
#include "movie_planes.h"
#include "commands.h"
#include "latte_raster.h"
#include "phases.h"
#include "presentation.h"
#include "scan.h"
#include "surface.h"
#include "../ppc/ppc.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace gfx {
struct Surface {
  uint32_t address = 0, pitch = 0, rows = 0, mode = 0, swizzle = 0, format = 0;
  bool operator==(const Surface&) const = default;
  uint32_t bytes() const { return pitch * rows * color::bytes(format); }
  // The address the chip is given, with the bank and pipe bits mixed in.
  uint32_t base() const { return address | swizzle << 8; }
  aperture::Slice slice() const { return {pitch, rows, color::bytes(format), mode, 0, swizzle, 0, 0}; }
};
// A graphics card that can do the drawing. Pixels exist here, on the card, or both. Each side says when its copy is the
// newer one, and the other fetches it only when it needs it. Without a card the CPU draws.
struct CardCopy {
  uint64_t id = 0;
  bool stale = true, newer = false;              // stale: the card's copy is old. newer: ours is
  bool waiting = false;                          // neither has it yet: it is still in the chip's memory, as the console lays it out
};
struct ColorSurface {
  Surface s;
  uint64_t used = 0;
  bool dirty = false, other = false;             // other: drawn in frames that the game took back since
  bool lasting = false;                          // a later frame than the one it was drawn in used it
  uint64_t written = 0, frame = 0;
  bool composited = false;                      // signed light pass since the last swap
  std::vector<uint64_t> pixels;
  CardCopy card;
  std::vector<uint64_t> seen;                    // a sum of the game's own bytes for each page, from when we took over
  std::vector<uint8_t> guest_lines;               // exact snapshot for small, line-aligned targets
  // Not 0: only this much of it, from the upper left corner, was ever drawn. The rest is still in memory, see `whole`.
  uint32_t wide = 0, tall = 0;
  bool sized = false;                            // somebody used it as a picture of exactly that size
  size_t size() const { return size_t(s.pitch) * s.rows; }
};
struct DepthSurface { uint32_t address = 0, bytes = 0, size = 0, mode = 0, swizzle = 0; uint64_t used = 0, written = 0; bool dirty = false, other = false; latte::DepthTarget pixels; CardCopy card; };
constexpr size_t color_surfaces = 20, depth_surfaces = 8;
struct CardDraw {
  std::array<ColorSurface*, 8> color{};
  std::array<bool, 8> srgb{}, sign{};
  DepthSurface* depth = nullptr;
  const latte::Sampler::Targets* textures = nullptr;
  std::array<ColorSurface, color_surfaces>* surfaces = nullptr;
  std::array<DepthSurface, depth_surfaces>* depths = nullptr;
  const GpuMemory* memory = nullptr;
  bool assume = false;                           // see latte::Shader::assume
};
struct StreamTarget { uint32_t address = 0, stride = 0; bool ready = false; };   // ready: the game set a buffer with room for it
// What a finished picture looked like, for finding black and frozen ones in a long run.
struct Look {
  uint64_t tag = 0; uint32_t lit = 0, cells = 0; uint64_t sum = 0;
  bool dark() const { return uint64_t(lit) * 200 < cells; }          // less than half a hundredth of it is anything but black
  static Look of(uint64_t tag, const uint32_t* rgba, size_t n) {     // 0xRRGGBBAA
    Look l{tag, 0, (uint32_t)n, 0xCBF29CE484222325ull};
    for (size_t i = 0; i < n; ++i) { l.lit += (rgba[i] & 0xF8F8F800) != 0; l.sum = (l.sum ^ rgba[i] >> 8) * 0x100000001B3ull; }
    return l;
  }
};
class Card {
public:
  virtual ~Card() = default;
  Phases phases;                                 // where the time of everything between DrawBridge and here goes
  virtual bool draw(const DrawPacket& packet, const CardDraw& to) = 0;
  bool approximate = false;                      // something in the last draw follows a rule that is not proven
  virtual const char* fault() const = 0;
  virtual bool read(ColorSurface& c) = 0;        // the card's pixels into ours
  virtual bool read(DepthSurface& d) = 0;
  virtual void drop(uint64_t id) = 0;            // the surface is gone
  // Whether a texture can be the depth buffer itself.
  virtual bool can_sample(const DepthSurface&) const { return false; }
  virtual bool clear(ColorSurface&, uint64_t, bool) { return false; }
  virtual bool clear(DepthSurface&, uint32_t, float, uint8_t) { return false; }
  // Whole pictures from one surface to another without leaving the card. False: do it here.
  virtual bool copy(ColorSurface&, ColorSurface&, uint32_t, uint32_t) { return false; }
  virtual bool copy(DepthSurface&, ColorSurface&, uint32_t, uint32_t) { return false; }
  // Works out streamed vertices and leaves them on the card. written: the buffers it wrote. False: do it here.
  virtual bool stream(const DrawPacket&, GpuMemory&, const std::array<StreamTarget, 4>&, const std::vector<uint32_t>&, bool, unsigned&) { return false; }
  virtual bool fetch(uint32_t, uint32_t, uint8_t*) { return false; }
  // The card's copy of the chip's memory. `put` lays a surface out in it, `complete` in `chip` says which parts are newest
  // there, and `fetch_copy` brings some back. False: it has to be done here.
  GpuMemory* chip = nullptr;
  // going: the surface is dropped right after. Then the card may wait until somebody looks at the memory, and often
  // nobody does before the next picture is there.
  virtual bool put(ColorSurface&, bool going) { (void)going; return false; }
  virtual bool put(DepthSurface&, bool going) { (void)going; return false; }
  virtual bool can_take(const ColorSurface&) { return false; }         // whether a surface can be read from the copy later
  virtual bool can_take(const DepthSurface&) { return false; }
  virtual bool fill(ColorSurface&, uint32_t width, uint32_t height) { (void)width; (void)height; return false; }   // everything beyond this from the copy
  virtual bool fetch_copy(uint32_t, uint32_t, uint8_t*) { return false; }
  // A finished picture for the screen. It stays on the card until somebody wants to look at it here. 0: cannot.
  virtual uint64_t keep_screen(ColorSurface&, uint32_t, uint32_t) { return 0; }
  virtual bool read_screen(uint64_t, std::vector<uint32_t>&) { return false; }
  virtual bool put_back(uint64_t, ColorSurface&) { return false; }   // what `keep_screen` kept, into the surface it came from
  virtual void drop_screen(uint64_t) {}
  // Kept screens in a window. HOST.md says what the program with the window can count on. False: `fault` says why, and
  // the window has to be closed here. A picture that could not be shown for a passing reason is counted, not a failure.
  virtual bool window(void*, void*, uint32_t, uint32_t) { return false; }
  virtual bool resize(uint32_t, uint32_t) { return false; }
  virtual bool present(uint64_t screen, uint64_t number) { (void)screen; (void)number; return false; }
  bool present(uint64_t screen) { return present(screen, ++numbered_); }              // the pictures count themselves
  uint64_t presented() const { return presents().shown() + presents().count(PresentLog::Again); }                 // that the window took
  virtual void close_window() {}
  virtual const PresentLog& presents() const { static const PresentLog none; return none; }
  virtual void pretend(int acquire, int present) { (void)acquire; (void)present; }    // for tests: how the window answers next, as VkResult
  // Seconds this thread waited for the card, and spent on pixels coming back besides. What the card itself took for each
  // frame, in milliseconds: empty when it cannot tell.
  struct Spent { double waited = 0, back = 0; };
  virtual Spent spent() const { return {}; }
  virtual const std::vector<float>& card_times() const { static const std::vector<float> none; return none; }
  // Takes a look at a kept screen without waiting. `watched` hands over the looks that are ready, or all of them.
  virtual bool watch(uint64_t, uint64_t) { return false; }
  virtual std::vector<Look> watched(bool) { return {}; }
  virtual uint64_t texture_bytes() const { return 0; }
  // What the driver has compiled so far, for a file that saves the next start from compiling it again. It is made from the
  // game's programs: keep it private. `use_compiled` before the first draw. False: it is damaged or from another card or driver.
  virtual std::vector<uint8_t> compiled() { return {}; }
  virtual bool use_compiled(const uint8_t* bytes, size_t count) { (void)bytes; (void)count; return false; }
  virtual void touched(uint32_t, uint32_t) {}    // these bytes may have changed: look at textures there again
  // CPU invalidations and explicit ranges always go through touched().
  virtual bool reuse_on_global_texture_flush() const { return false; }
  virtual void next_frame() {}
  virtual std::string report() const { return {}; }

private:
  uint64_t numbered_ = 0;
};

class Scanout {
public:
  Card* card = nullptr;
  // Off: the first thing we cannot do ends the picture, so nothing wrong is ever shown. On, for finding out what a game
  // needs: leave that one thing out, count it by name and go on. Pictures made this way may be wrong.
  bool keep_going = false;
  // Broad reset for a headless diagnostic run.
  bool clear_signed_scene = false;
  bool prevent_light_feedback = false;          // diagnostic preview only, never used by gameplay
  uint64_t scene_clears = 0;
  const std::map<std::string, uint64_t>& left_out() const { return left_out_; }
  void leave_out(const char* why) { ++left_out_[why]; }
  // The first draw that was left out for each reason, in numbers. And draws that were made although something in them is
  // not certain.
  const std::map<std::string, std::string>& examples() const { return examples_; }
  const std::map<std::string, uint64_t>& assumed() const { return assumed_; }
  Scanout() = default;
  Scanout(const Scanout&) = delete;
  Scanout& operator=(const Scanout&) = delete;
  ~Scanout() { for (auto& k : kept_) if (card && k.card) card->drop_screen(k.card); for (auto* set : {&pending_, &front_}) for (auto& s : *set) forget(s); for (auto& c : colors_) let_go(c); for (auto& d : depths_) let_go(d); if (card && card->chip == &memory_) card->chip = nullptr; }
  // Visible source pixels before screen scaling, packed as 0xRRGGBBAA.
  struct Image { uint32_t width = 0, height = 0; std::vector<uint32_t> rgba; };

  // Feed one complete sink packet at a time. An unsupported operation
  // invalidates both screens until a fresh stream starts. Never substitute
  // the last frame or CPU memory for a draw we did not execute.
  bool submit(const uint32_t* words, size_t count) {
    if (!valid_ || !words || !count || (words[0] & 0xFF000000) != MARK ||
        (words[0] & 4095) + 1 != count) return reject();
    const uint32_t op = words[0] >> 12 & 4095;
    const auto* w = words + 1;
    error_ = nullptr; command_ = op;
    switch (op) {
      case CLEAR_COLOR: return (count == 6 && clear(w[0], w + 1)) || reject();
      case CLEAR_BOTH: return (count == 10 && clear(w[0], w + 2) && clear_depth(w[1], w[6], w[7], w[8])) || reject();
      case CLEAR_DEPTH: return (count == 5 && clear_depth(w[0], w[1], w[2], w[3])) || reject();
      case COPY_SURFACE:
        return (count == 7 && copy(w[0], w[1], w[2], w[3], w[4], w[5])) || reject();
      // Without antialiasing a resolve is a copy, and there is nothing to expand.
      case RESOLVE: return (count == 5 && copy(w[0], 0, 0, w[1], w[2], w[3])) || reject();
      case EXPAND_DEPTH: return true;
      case EXPAND_COLOR: return (count >= 2 && flat(w[0], 0x74)) || reject();
      case DEPTH_TO_TEXTURE: return (count == 5 && !w[2] && !w[3] && depth_to_texture(w[0], w[1])) || reject();
      case TO_SCREEN: return (count == 10 && queue(w)) || reject();
      case SWAP:
        if (count != 1) return reject();
        for (auto& s : front_) forget(s);
        front_ = std::move(pending_);
        pending_ = {};
        ++swaps_;
        if (card) card->next_frame();
        memory_.guest.next_frame();
        return true;
      case INVALIDATE:
        if (count != 4) return reject();
        if (w[0] & 0x42) memory_.guest.touched(w[1], w[2], !(w[0] & 0x40));
        if (card && (w[0] & 0x42)) {
          // Only the full GX2 graphics-cache flush. Mask 2 is also used by
          // Pictures::before after skipped frames and must refresh everything.
          const bool gpu_flush = w[0] == 0x0f && !w[1] && w[2] == UINT32_MAX;
          if (!gpu_flush || !card->reuse_on_global_texture_flush()) {
            card->touched(w[1], w[2]);
            ++card->phases.changes;
          }
        }
        // Without the processor's bit 6 the game only empties caches of the chip. That changes nothing: it is done
        // between drawing a picture and using it as a texture. Flushing all of memory names no surface.
        if (!(w[0] & 0x40) || !w[1] || w[2] >= 0x40000000) return true;
        for (auto& c : colors_) if (c.s.address && touches(w[1], w[2], c.s.address, c.s.bytes())) {
          if (!c.guest_lines.empty()) {
            const auto* now = ppc::span(c.s.address, c.s.bytes(), false);
            if (now && !std::memcmp(now, c.guest_lines.data(), c.s.bytes())) continue;
            // Publish a merged image before dropping the stale render target.
            // Later texture reads and draws must both see the CPU edits.
            if (now && store(c, true, now)) { let_go(c); continue; }
          } else if (same_bytes(c, w[1], w[2])) continue;
          error_ = "the game wrote over a surface that was drawn";
          return reject();
        }
        return true;
      case STREAM_BUFFER: return (count == 3 && stream_buffer(w)) || reject();
      case STREAM_CONTEXT: return (count == 4 && stream_context(w)) || reject();
      case STREAM_SAVE:
        if (count != 3 || w[0] >= 4) return reject();
        if (saved_.size() > 256) saved_.clear();
        saved_[w[1]] = streams_[w[0]].offset;
        return true;
      case FLUSH: case DEFAULTS: case CONTEXT: return true;
      // State alone cannot affect a full-target clear or screen copy.
      // Reject all other actions, including draws and nested display lists.
      default:
        if (op <= TESS_MAX || (op >= COLOR_BUFFER && op <= STREAM_ENABLE)) return true;
        return reject();
    }
  }

  // ---- going back in time ----
  // The game can go back some frames and play them again with other input. What the commands left set is part of that.
  struct Range { uint32_t at, bytes; };
  struct Stream { uint32_t address = 0, bytes = 0, offset = 0; bool known = false; };
  struct Moment { std::array<Stream, 4> streams; std::map<uint32_t, uint32_t> saved; uint64_t clock; };
  Moment moment() { rewinds_ = true; return {streams_, saved_, ++clock_}; }
  // Guest memory is as it was then. ranges: where it is not as it was a moment ago. Pictures drawn since then stay as they
  // are until the game draws them again; see carried(). One that lasted over several frames before is put back.
  void back_to(const Moment& m, const Range* ranges, size_t count) {
    streams_ = m.streams; saved_ = m.saved;
    for (auto& s : pending_) forget(s);
    pending_ = {};
    for (auto& c : colors_) if (c.s.address && c.written >= m.clock) {
      c.other = true;
      for (auto& k : kept_) if (k.s == c.s && k.written < m.clock && k.until >= m.clock) {
        if (k.card ? card->put_back(k.card, c) : !k.pixels.empty()) {
          c.wide = 0;
          if (k.card) on_the_card(c); else { c.pixels = k.pixels; changed(c); }
          c.written = k.written; c.lasting = true;
        }
        break;
      }
    }
    for (auto& d : depths_) d.other |= d.address && d.written >= m.clock;
    for (size_t i = 0; i < count; ++i) {
      memory_.guest.touched(ranges[i].at, ranges[i].bytes);
      if (card) card->touched(ranges[i].at, ranges[i].bytes);
      for (auto& c : colors_) if (c.s.address && touches(ranges[i].at, ranges[i].bytes, c.s.address, c.s.bytes())) look(c);
    }
  }
  // A command of a frame that is played again and not shown. Nothing is drawn, but what it says about memory counts.
  bool follow(const uint32_t* words, size_t count) {
    if (!valid_ || !words || !count) return reject();
    const uint32_t op = words[0] >> 12 & 4095;
    auto structure = [&](uint32_t at, uint32_t bytes, uint32_t level, uint32_t slice, uint32_t slices = 1) {
      Piece p;
      for (uint32_t i = 0; i < slices && piece(p, at, bytes, level, slice + i); ++i) outdated(p.s.address);
    };
    auto view = [&](uint32_t at) { if (const auto* d = at ? ppc::span(at, 0x80, false) : nullptr) structure(at, 0x80, read(d + 0x74), read(d + 0x78), read(d + 0x7C)); };
    auto image = [&](uint32_t at) { if (const auto* d = at ? ppc::span(at, 40, false) : nullptr) outdated(read(d + 36)); };
    switch (op) {
      case INVALIDATE: case STREAM_BUFFER: case STREAM_CONTEXT: case STREAM_SAVE: return submit(words, count);
      case CLEAR_COLOR: if (count > 1) view(words[1]); return true;
      case CLEAR_DEPTH: if (count > 1) image(words[1]); return true;
      case CLEAR_BOTH: if (count > 2) { view(words[1]); image(words[2]); } return true;
      case COPY_SURFACE: if (count > 6) structure(words[4], 0x74, words[5], words[6]); return true;
      case RESOLVE: if (count > 4) structure(words[2], 0x74, words[3], words[4]); return true;
      case DEPTH_TO_TEXTURE: if (count > 2) image(words[2]); return true;
      default: return true;
    }
  }
  // Bent characters are worked out even then: the next frame may draw them.
  void follow(const DrawPacket::Bindings& b) {
    if (b.clip >> 22 & 1) return;
    for (unsigned i = 0; i < 8; ++i) if (b.color[i].address && b.channel_masks >> (4 * i) & 15) outdated(b.color[i].address);
    if (b.depth_control & 3) outdated(b.depth.address);
  }
  bool follow(const DrawPacket& packet) {
    if (!valid_) return false;
    error_ = nullptr;
    return packet.runs(keep_going) ? stream(packet) : block(explain(packet.obstacle(keep_going)));
  }
  // How often a picture from frames that were taken back was used before the game drew it again. When it grows, the frame
  // may differ from a run without going back: go back once more, one frame further, and draw all of them.
  uint64_t carried() const { return carried_; }
  // For comparing two ways of drawing: the color surface held at this address.
  bool held_pixels(uint32_t address, Surface& s, std::vector<uint64_t>& pixels) {
    for (auto& c : colors_) if (c.s.address && (c.s.address == address || c.s.address == (address & ~2047u))) { s = c.s; return contents(s, pixels); }
    return false;
  }

  const Image* presented(uint32_t target) const {
    if (!valid_ || (target != 1 && target != 4)) return nullptr;
    auto& out = front_[target == 4];
    if (out.card) {
      if (!card || !card->read_screen(out.card, out.image.rgba)) out.image.rgba.clear();
      card->drop_screen(out.card);
      out.card = 0;
      ++read_back_["a picture for the screen"];
    }
    return out.image.rgba.empty() ? nullptr : &out.image;
  }
  // Capture the guest source when submitted. Reading the snapshot back can
  // release its card handle, and the guest can already have reused the target.
  const Surface* screen_source(uint32_t target) const {
    if (!valid_ || (target != 1 && target != 4)) return nullptr;
    const auto& shown = front_[target == 4];
    return shown.card || !shown.image.rgba.empty() ? &shown.source : nullptr;
  }
  // The finished picture as the card has it, for Card::present. 0: there is none, or not on the card.
  uint64_t on_card(uint32_t target) const { return valid_ && (target == 1 || target == 4) ? front_[target == 4].card : 0; }
  uint64_t swaps() const { return swaps_; }
  // How often pixels had to come back from the card, and for what. Each time the processor waits for the card.
  std::map<std::string, uint64_t> read_back() const {
    auto all = read_back_;
    for (const auto& [why, n] : memory_.why_back()) all[why + ", from the card's memory"] += n;
    return all;
  }
  uint64_t vertices_back() const { return memory_.settled(); }
  // Surfaces whose old contents nobody had to read, because the first draw covered them.
  uint64_t covered() const { return covered_; }
  // Vertex streams the card could not do, and why. The processor did them.
  const std::map<std::string, uint64_t>& streams_here() const { return streams_here_; }

  // The bridge supplies the complete state after expanding display lists. An unsupported
  // operation invalidates all output, including any partial raster writes.
  bool draw(const DrawPacket& packet, MoviePlanes planes = {}) {
    const bool ok = attempt(packet, planes);
    draws_left_out_ += ok && error_;
    if (error_ && examples_.size() < 64 && !examples_.count(error_)) examples_[error_] = packet.describe();
    if (ok && !error_) {
      if (packet.draw.unbound) ++assumed_["a vertex input that nothing is bound to is zero"];
      if (packet.draw.short_restart) ++assumed_["index FFFF starts a new strip"];
      if (packet.draw.lacks_block) ++assumed_["a uniform block that is missing or too short goes on with zeros"];
      if (packet.draw.lacks_buffer) ++assumed_["a vertex buffer that nothing is bound to is zero"];
      else if (packet.draw.past_end) ++assumed_["vertices past the end of their buffer are zero"];
    }
    return ok;
  }
  uint64_t draws_left_out() const { return draws_left_out_; }
  // For tests: every pixel of a GX2 color buffer, rows of its full width.
  bool inspect(uint32_t structure, std::vector<uint64_t>& pixels) {
    const auto* d = flat(structure, 0x80);
    Surface s;
    return valid_ && d && describe(s, d) && contents(s, pixels);
  }
  const char* render_error() const { return error_; }
  uint64_t fragments() const { return fragments_; }
  uint64_t movie_draws() const { return movie_draws_; }
  uint64_t approximate_draws() const { return approximate_; }
  uint64_t streamed() const { return streamed_; }

private:
  uint64_t swaps_ = 0;
  uint64_t movie_draws_ = 0;
  // The opening can submit an empty shader address with both linear
  // planes still bound. Preserve the normal color surface and copies.
  bool movie_quad(const DrawPacket& packet, MoviePlanes planes) {
    const auto& d = packet.draw;
    const auto& b = packet.bindings;
    const auto& t = b.color[0];
    constexpr uint32_t width = 1920, height = 1080;
    if (d.issue != DrawIssue::VertexShader || d.shaders[0].program.address ||
        d.indexed || d.shape != 6 || d.count != 4 || d.first || d.instances != 1 ||
        b.stream_out || t.view || (t.info >> 2 & 63) != 0x1A || (t.info >> 12 & 255) ||
        (t.info >> 8 & 15) != 4 || b.scissor[0] != 0x80000000u ||
        b.scissor[1] != (width | (height << 16))) return false;
    const auto s = from_registers(t.address, t.size, 4, 0x1A, 0);
    if (!planes.y || uint64_t(planes.y) + MoviePlanes::bytes != planes.uv ||
        s.pitch != width || s.rows != 1088 || uint64_t(planes.y) + MoviePlanes::bytes * 3 / 2 > (1ull << 32)) return false;
    const auto* data = ppc::span(planes.y, MoviePlanes::bytes * 3 / 2, false);
    if (!data) return false;
    ++clock_;
    Color* c = target(s, true);
    if (!c || !whole(*c) || !sync(*c, "movie target") || c->pixels.size() < width * height) return false;
    keep(*c);
    for (uint32_t row = 0; row < height; ++row) {
      const auto sy = (2 * row + 1) / 3;
      const auto* luma = data + sy * MoviePlanes::width;
      const auto* chroma = data + MoviePlanes::bytes + (sy / 2) * MoviePlanes::width;
      for (uint32_t x = 0; x < width; ++x) {
        const auto sx = (2 * x + 1) / 3, pair = sx & ~1u;
        c->pixels[row * width + x] = MoviePlanes::rgba(luma[sx], chroma[pair], chroma[pair + 1]);
      }
    }
    changed(*c);
    ++movie_draws_;
    ++approximate_;
    return true;
  }
  bool attempt(const DrawPacket& packet, MoviePlanes planes) {
    if (!valid_) return false;
    error_ = nullptr;
    meet();
    if (keep_going && planes.uv && movie_quad(packet, planes)) return true;
    if (!packet.runs(keep_going)) return block(explain(packet.obstacle(keep_going)));
    const auto& b = packet.bindings;
    expose(packet, 0);
    if (b.stream_out) {
      if (!stream(packet)) return false;
      if (error_) return true;                                        // left out, see keep_going
      if (b.clip >> 22 & 1) return true;                              // only the vertices were wanted
    } else if (b.clip >> 22 & 1) return true;                         // nothing can come out of this
    if (b.inherited) for (unsigned op : {CLIP, VIEWPORT, SCISSOR, DEPTH_STENCIL, CHANNEL_MASKS, COLOR_CONTROL, BLEND})
      if (!b.written[op] && (op != BLEND || b.color_control >> 8 & 255)) return block("state left from another context");
    ++clock_;
    // Textures first: a surface that a texture sees in another way goes to memory. The targets of this draw come after,
    // so sampling one of them is refused.
    expose(packet, 1);
    latte::Targets targets;
    std::array<Color*, 8> color{};
    // Targets that start out black because this draw covers them. If nothing comes of it, memory still has what was there.
    struct Forget { Scanout& s; ~Forget() { for (auto* c : s.blank_) if (!c->dirty) s.let_go(*c); s.blank_.clear(); } } forget_them{*this};
    for (size_t i = 0; i < b.color.size(); ++i) {
      const auto& t = b.color[i];
      if (!t.address || !(b.channel_masks >> (4 * i) & 15) || (b.color_control & 16)) continue;
      const unsigned format = t.info >> 2 & 63, number = t.info >> 12 & 15, mode = t.info >> 8 & 15, slice = t.view & 2047;
      const bool sign = number == 1 && color::can_sign(format);
      if ((t.view & ~0xFFE7FFu) || (t.view >> 13) != slice) return block("color target with several slices");
      if (!color::bytes(format) || (t.info >> 16 & 15) || (!sign && number != (color::is_float(format) ? 7u : number == 6 ? 6u : 0u)))
        return block("unsupported color target");
      const Surface s = from_registers(t.address, t.size, mode, format, slice);
      uint32_t width = 0, height = 0;
      // Look up the attachment once. Only a miss needs the coverage test.
      color[i] = held(s);
      const bool over = !color[i] && covers(packet, s, unsigned(i), width, height);
      if (color[i]) color[i]->used = clock_;
      else if (!(color[i] = new_target(s, !over))) return block("color target layout or memory");
      if (over) {
        blank_.push_back(color[i]); ++covered_;
        if (width < s.pitch || height < s.rows) { color[i]->wide = width; color[i]->tall = height; }
      } else if (color[i]->wide && ((b.scissor[1] & 32767) > color[i]->wide || (b.scissor[1] >> 16 & 32767) > color[i]->tall) && !whole(*color[i])) return block("color target layout or memory");
      keep(*color[i]);
      targets.color[i] = {&color[i]->pixels, color[i]->s.pitch, color[i]->s.rows, format, number == 6, sign};
    }
    Depth* depth = nullptr;
    if (b.depth_control & 3) {
      const auto& d = b.depth;
      const uint32_t slice = d.view & 2047;                            // DB_DEPTH_VIEW: the first one and the last one
      if ((d.view & ~0xFFE7FFu) || d.view >> 13 != slice) return block("depth target with several slices");
      if (!latte::DepthTarget::known(d.info & 7)) return block("unsupported depth target");
      if (!(depth = depth_target(d.address, d.size, d.info >> 15 & 15, d.info & 7, true, slice))) return block("depth target layout or memory");
      targets.depth = &depth->pixels;
    }
    // Check after depth allocation, which can evict aliased color memory.
    // Track physical slots, not attachment indices, for sampler hazards.
    static_assert(colors <= 32);
    uint32_t attached = 0;
    for (auto* c : color) if (c) {
      const auto bit = uint32_t{1} << (c - colors_.data());
      if (attached & bit) return block("one surface as two targets");
      attached |= bit;
    }
    for (auto* c : color) if (c && !c->s.address) return block("color targets share memory");
    if (depth && !depth->address) return block("depth and color targets share memory");
    if (!depth && !attached) return true;

    std::array<latte::Sampler::Picture, colors + depths> pictures;
    latte::Sampler::Targets ranges{};
    static_assert(colors + depths <= std::tuple_size_v<latte::Sampler::Targets>);
    for (size_t i = 0; i < colors_.size(); ++i) {
      const auto& c = colors_[i];
      if (!c.s.address) continue;
      const bool drawn = (attached & (uint32_t{1} << i)) != 0;
      pictures[i] = {c.pixels.data(), c.s.base(), c.s.pitch, c.s.rows, c.s.format, c.s.mode, i + 1};
      ranges[i] = {c.s.address, c.s.bytes(), drawn ? nullptr : &pictures[i], !c.dirty && !drawn};
    }
    // Looking at the depth buffer in use is fine as long as this draw does not change it.
    const bool changes = (b.depth_control & 6) == 6 || ((b.depth_control & 1) && ((b.stencil_masks[0] | b.stencil_masks[1]) >> 16 & 255));
    for (size_t i = 0; i < depths_.size(); ++i) if (const auto& d = depths_[i]; d.address) {
      const bool drawn = &d == depth && changes, picture = card && !drawn && card->can_sample(d);
      if (picture) pictures[colors + i] = {nullptr, d.address | d.swizzle << 8, d.pixels.width, d.pixels.height, depth_format(d.pixels.kind), d.mode, colors + i + 1, true};
      ranges[colors + i] = {d.address, d.bytes, picture ? &pictures[colors + i] : nullptr, !d.dirty && !drawn};
    }
    targets.textures = &ranges;
    targets.memory = &memory_;
    targets.assume = keep_going;
    // Test whether a prior frame's postprocessing is fed back into an
    // uncleared scene. Never erase a clear, copy or draw from this swap.
    if (keep_going && color[0] && (clear_signed_scene || (prevent_light_feedback && color[0]->composited)) && targets.color[0].sign &&
        color[0]->s.format == color::RGB10A2 && color[0]->frame != swaps_) {
      auto& c = *color[0];
      c.wide = 0;
      if (card && card->clear(c, 0, true)) on_the_card(c);
      else { c.pixels.assign(c.size(), 0); changed(c); }
      ++scene_clears;
    }
    // Only mark a scene after a successful signed, RGB-only fullscreen
    // blend. Later overlays in this same frame do not undo the blend.
    const bool light_pass = prevent_light_feedback && color[0] && targets.color[0].sign &&
        color[0]->s.format == color::RGB10A2 && packet.draw.shape == 6 && packet.draw.count == 3 &&
        (b.channel_masks & 15) == 7 && (b.blend[0] & 0x1fff) == 0x501 &&
        (b.stages[1].textures[0][4] & 255) == 0x55;
    const bool keep_light = color[0] && color[0]->frame == swaps_ && color[0]->composited;
    if (card) {
      CardDraw to{color, {}, {}, depth, &ranges, &colors_, &depths_, &memory_, keep_going};
      for (unsigned i = 0; i < 8; ++i) { to.srgb[i] = targets.color[i].srgb; to.sign[i] = targets.color[i].sign; }
      if (!card->draw(packet, to)) return block(card->fault());
      approximate_ += card->approximate;
      for (auto* c : color) if (c) on_the_card(*c);
      if (color[0]) color[0]->composited = light_pass || keep_light;
      if (depth && changes) on_the_card(*depth);
      return true;
    }
    latte::Raster raster(packet);
    if (!raster.submit(targets)) return block(raster.fault);
    for (auto* c : color) if (c) { c->dirty = true; wrote(*c); }
    if (color[0]) color[0]->composited = light_pass || keep_light;
    if (depth) { depth->dirty = true; if (changes) wrote(*depth); }
    fragments_ += raster.fragments;
    approximate_ += raster.approximate();
    return true;
  }

  using Color = ColorSurface;
  using Depth = DepthSurface;
  void outdated(uint32_t address) {
    for (auto& c : colors_) c.other |= c.s.address && (c.s.address == address || c.s.address == (address & ~2047u));
    for (auto& d : depths_) d.other |= d.address && d.address == address;
  }
  static constexpr size_t colors = color_surfaces, depths = depth_surfaces;
  struct Shown { Image image; uint64_t card = 0; Surface source{}; };                    // card: it is still there, under this number
  std::array<Color, colors> colors_{};
  std::array<Depth, depths> depths_{};
  std::array<Stream, 4> streams_{};
  std::map<uint32_t, uint32_t> saved_;           // stream structure -> how far it had been filled
  GpuMemory memory_;
  std::array<Shown, 2> pending_{};
  mutable std::array<Shown, 2> front_{};
  mutable std::map<std::string, uint64_t> read_back_;
  void forget(Shown& s) const { if (card && s.card) card->drop_screen(s.card); s = {}; }
  bool valid_ = true;
  const char* error_ = nullptr;
  std::string why_;                              // where error_ points when it is put together
  uint32_t command_ = 0;
  std::map<std::string, uint64_t> left_out_, streams_here_, assumed_;
  std::map<std::string, std::string> examples_;
  uint64_t draws_left_out_ = 0, fragments_ = 0, clock_ = 0, approximate_ = 0, streamed_ = 0, carried_ = 0;
  std::vector<uint8_t> scratch_, tiled_;

  bool block(const char* reason) { error_ = reason; return reject(); }
  bool reject() {
    if (keep_going) { ++left_out_[error_ ? std::string(error_) : "graphics command " + std::to_string(command_)]; return true; }
    valid_ = false;
    return false;
  }
  static uint32_t read(const uint8_t* p) {
    uint32_t word;
    std::memcpy(&word, p, 4);
    return ppc::swapped(word);
  }
  static bool touches(uint32_t at, uint32_t bytes, uint32_t address, uint32_t size) {
    return uint64_t(at) < uint64_t(address) + size && uint64_t(address) < uint64_t(at) + bytes;
  }

  // ---- surfaces ----
  static Surface from_registers(uint32_t base, uint32_t size, uint32_t mode, uint32_t format, uint32_t slice = 0) {
    const uint32_t pitch = ((size & 1023) + 1) * 8, tiles = (size >> 10 & 0xFFFFF) + 1;
    const bool macro = surface::macro_tiled(mode);
    Surface s{macro ? base & ~2047u : base, pitch, uint32_t(uint64_t(tiles) * 64 / pitch), mode, macro ? base >> 8 & 7 : 0, format};
    if (slice) {                                                       // one side of a cube, for example
      if (macro) s.swizzle = (s.swizzle + slice * (mode < 12 ? 2 : 1)) & 7;
      s.address += slice * s.bytes();
    }
    return s;
  }
  // The texture format that reads the numbers of a depth buffer.
  static uint32_t depth_format(uint32_t kind) { return kind == 1 ? color::R16 : kind == 6 ? color::R32F : kind == 7 ? color::D32FS8 : color::D24S8; }
  // Sums of the game's bytes, page by page. They tell later whether the game wrote there.
  static uint64_t sum(const uint8_t* p, uint32_t n) {
    uint64_t h = n;
    for (; n >= 8; p += 8, n -= 8) { uint64_t v; std::memcpy(&v, p, 8); h = (h ^ v) * 0x9E3779B97F4A7C15ull; h ^= h >> 32; }
    for (; n; ++p, --n) h = (h ^ *p) * 0x100000001B3ull;
    return h;
  }
  uint64_t page_sum(const ColorSurface& c, uint32_t page) const {
    const uint64_t start = uint64_t(page) << 12, from = std::max<uint64_t>(start, c.s.address), until = std::min<uint64_t>(start + 4096, uint64_t(c.s.address) + c.s.bytes());
    if (until - from == 4096) return memory_.guest.of(page);
    const auto* p = ppc::span(uint32_t(from), uint32_t(until - from), false);        // it shares this page with something else
    return p ? sum(p, uint32_t(until - from)) : 0;
  }
  void look(ColorSurface& c) const {
    // Bound the extra storage to 8 KiB per slot. Large targets retain
    // page checks and reject ambiguous writes as before.
    c.guest_lines.clear();
    if (c.s.bytes() <= 8192 && !((c.s.address | c.s.bytes()) & 31))
      if (const auto* p = ppc::span(c.s.address, c.s.bytes(), false)) {
        c.guest_lines.assign(p, p + c.s.bytes());
        return;
      }
    const uint32_t first = c.s.address >> 12, last = (c.s.address + c.s.bytes() - 1) >> 12;
    c.seen.clear();
    c.seen.reserve(last - first + 1);
    for (uint32_t page = first; page <= last; ++page) c.seen.push_back(page_sum(c, page));
  }
  bool same_bytes(const ColorSurface& c, uint32_t at, uint32_t bytes) const {
    const uint32_t first = c.s.address >> 12, from = std::max(at, c.s.address) >> 12, last = uint32_t((std::min<uint64_t>(uint64_t(at) + bytes, uint64_t(c.s.address) + c.s.bytes()) - 1) >> 12);
    for (uint32_t page = from; page <= last; ++page) if (page - first >= c.seen.size() || c.seen[page - first] != page_sum(c, page)) return false;
    return true;
  }
  // Our pixels, up to date.
  bool take(Color& c) { return load(c.s, c.pixels); }
  bool take(Depth& d) { return load(d); }
  static void blank(Color& c) { if (c.pixels.size() != c.size()) c.pixels.assign(c.size(), 0); }
  static void blank(Depth&) {}
  template <typename T> bool sync(T& t, const char* why) {
    if (t.card.waiting) {
      t.card.waiting = false; t.card.stale = true;
      memory_.reason = why;
      const bool ok = take(t);
      memory_.reason = nullptr;
      return ok;
    }
    if (!t.card.newer) { blank(t); return true; }
    if (!card || !card->read(t)) return false;
    ++read_back_[why];
    t.card.newer = false; t.card.stale = false;
    return true;
  }
  void wrote(Depth& d) { d.written = clock_; d.other = false; }
  void wrote(Color& c) { c.written = clock_; c.frame = swaps_; c.other = c.lasting = c.composited = false; }
  // Before something new is drawn into a surface. A picture that already lasted, like the scene behind a pause, may be
  // wanted again when the game goes back. Others are drawn anew in every frame, and keeping those would cost too much.
  struct Kept { Surface s; uint64_t written = 0, until = 0, card = 0; std::vector<uint64_t> pixels; };
  std::array<Kept, 4> kept_;
  std::map<uint32_t, uint32_t> swizzles_;        // of depth buffers, by address
  bool rewinds_ = false;                         // somebody asked for a moment
  void keep(Color& c) {
    if (!rewinds_ || !c.lasting || c.other || !whole(c)) return;
    auto& k = *std::min_element(kept_.begin(), kept_.end(), [](auto& a, auto& b) { return a.until < b.until; });
    if (card && k.card) card->drop_screen(k.card);
    k = {c.s, c.written, clock_, 0, {}};
    if (card && (c.card.newer || c.card.waiting)) k.card = card->keep_screen(c, c.s.pitch, c.s.rows);
    else k.pixels = c.pixels;
    c.lasting = false;
  }
  template <typename T> void changed(T& t) { t.dirty = true; t.card.stale = true; t.card.newer = t.card.waiting = false; wrote(t); }
  template <typename T> void on_the_card(T& t) { t.dirty = true; t.card.newer = true; t.card.stale = t.card.waiting = false; wrote(t); }
  // Who does what for whom. Called before anything that uses the card.
  void meet() {
    if (!card || (card->chip == &memory_ && memory_.card == card)) return;
    card->chip = &memory_; memory_.card = card;
    memory_.fetch = [](void* c, uint32_t at, uint32_t bytes, uint8_t* out) { return static_cast<Card*>(c)->fetch(at, bytes, out); };
    memory_.fetch_copy = [](void* c, uint32_t at, uint32_t bytes, uint8_t* out) { return static_cast<Card*>(c)->fetch_copy(at, bytes, out); };
  }
  bool in_the_copy(uint32_t at, uint32_t bytes) const { return card && memory_.owns(at, bytes) && !memory_.holes(at, bytes); }
  // Into the card's copy of memory, without the pixels coming here.
  template <typename T> bool put(T& t, uint32_t at, uint32_t bytes, bool going) {
    if (!card || !t.card.newer || !GpuMemory::ownable(at, bytes)) return false;
    meet();
    if (!card->put(t, going)) return false;
    card->touched(at, bytes);
    return memory_.own(at, bytes);
  }
  bool into_memory(uint32_t at, const uint8_t* bytes, uint32_t count) {
    if (card) card->touched(at, count);
    return memory_.write(at, bytes, count);
  }
  template <typename T> void let_go(T& t) { if (card && t.card.id) card->drop(t.card.id); t = {}; }
  // Puts a color surface back into memory in the console's layout.
  bool store(Color& c, bool going = false, const uint8_t* guest = nullptr) {
    if (!c.dirty) return true;
    if (c.wide) {
      const auto l = surface::level({surface::D2, c.wide, c.tall, 1, c.s.format, 0, c.s.mode, false, false}, 0);
      if (c.sized && l.pitch == c.s.pitch && l.height == c.s.rows && l.mode == c.s.mode) c.wide = 0;       // only there to fill the last tiles
      else if (!whole(c)) return false;
    }
    // Eviction drops this slot immediately. Only retained surfaces need
    // another snapshot to recognize later guest writes.
    if (!guest && put(c, c.s.address, c.s.bytes(), going)) {
      c.dirty = false;
      if (!going) look(c);
      return true;
    }
    if (!sync(c, "a color picture used in another form")) return false;
    const aperture::Slice slice = c.s.slice();
    const aperture::Addressing layout(slice);
    tiled_.resize(slice.size());
    if (slice.bytes == 4 && slice.mode >= 2 && !slice.depth && std::endian::native == std::endian::little) {
      layout.words<false>(c.s.pitch, c.s.rows, [&](size_t n, uint32_t at) {
        const uint32_t v = uint32_t(c.pixels[n]);
        std::memcpy(tiled_.data() + at, &v, 4);
      });
    } else for (uint32_t y = 0; y < c.s.rows; ++y) for (uint32_t x = 0; x < c.s.pitch; ++x) {
      const uint64_t v = c.pixels[size_t(y) * c.s.pitch + x];
      const uint32_t at = layout.offset(x, y);
      for (uint32_t i = 0; i < slice.bytes; ++i) tiled_[at + i] = uint8_t(v >> (8 * i));
    }
    // As in GpuMemory, a CPU write returns the whole cache line to
    // the guest. Compare every line since one flush may follow many edits.
    if (guest) {
      if (slice.size() != c.guest_lines.size()) return false;
      for (size_t n = 0; n < slice.size(); n += 32)
        if (std::memcmp(guest + n, c.guest_lines.data() + n, 32))
          std::memcpy(tiled_.data() + n, guest + n, 32);
    }
    if (!into_memory(c.s.address, tiled_.data(), (uint32_t)slice.size())) return false;
    c.dirty = false;
    if (!going) look(c);
    return true;
  }
  // Depth goes back as the chip writes it: 24 bits with the stencil above them, or a float with the stencil in a second word.
  bool store(Depth& d, bool going = false) {
    if (!d.dirty) return true;
    d.dirty = false;
    if (put(d, d.address, d.bytes, going)) return true;
    const auto& p = d.pixels;
    if (!sync(d, "a depth buffer used in another form")) return false;
    if (p.depth.empty()) return memory_.lose(d.address, d.bytes);
    const aperture::Slice slice{p.width, p.height, latte::DepthTarget::bytes(p.kind), d.mode, 0, d.swizzle, 1, 0};
    if (!slice.valid()) return memory_.lose(d.address, d.bytes);
    const aperture::Addressing layout(slice);
    tiled_.resize(slice.size());
    if (slice.bytes == 4 && slice.mode >= 2 && std::endian::native == std::endian::little) {
      layout.words<true>(p.width, p.height, [&](size_t n, uint32_t at) {
        const uint32_t v = p.depth[n] | (p.stencil.empty() ? 0u : uint32_t(p.stencil[n]) << 24);
        std::memcpy(tiled_.data() + at, &v, 4);
      });
    } else for (uint32_t y = 0; y < p.height; ++y) for (uint32_t x = 0; x < p.width; ++x) {
      const size_t n = size_t(y) * p.width + x;
      const uint32_t at = layout.offset(x, y);
      const uint64_t mark = p.stencil.empty() ? 0 : p.stencil[n], v = p.depth[n] | (p.kind == 7 ? mark << 32 : mark << 24);
      for (uint32_t i = 0; i < slice.bytes; ++i) tiled_[at + i] = uint8_t(v >> (8 * i));
    }
    return into_memory(d.address, tiled_.data(), (uint32_t)slice.size());
  }
  // Another use of this memory: whatever we hold there goes back, and is let go unless it is only being looked at.
  bool release(uint32_t at, uint32_t bytes, bool forget = true) {
    bool ok = true;
    for (auto& c : colors_) if (c.s.address && touches(at, bytes, c.s.address, c.s.bytes())) { ok &= store(c, forget); if (forget) let_go(c); }
    for (auto& d : depths_) if (d.address && touches(at, bytes, d.address, d.bytes)) { ok &= store(d, forget); if (forget) let_go(d); }
    return ok;
  }
  static bool sensible(const Surface& s) {
    return s.address && s.pitch && s.pitch <= 8192 && s.rows && s.rows <= 8192 && color::bytes(s.format) && s.slice().valid() &&
           s.slice().size() <= 256 * 1024 * 1024 && ppc::span(s.address, s.bytes(), false);
  }
  // What was never drawn of a surface comes from memory now.
  bool whole(Color& c) {
    if (!c.wide) return true;
    const uint32_t width = std::exchange(c.wide, 0), height = c.tall;
    if (card && c.card.newer && !memory_.holes(c.s.address, c.s.bytes()) && card->fill(c, width, height)) return true;
    std::vector<uint64_t> old;
    if (!sync(c, "the edge of a picture") || !load(c.s, old)) return false;
    for (uint32_t y = 0; y < c.s.rows; ++y) for (uint32_t x = y < height ? width : 0; x < c.s.pitch; ++x) c.pixels[size_t(y) * c.s.pitch + x] = old[size_t(y) * c.s.pitch + x];
    c.card.stale = true;
    return true;
  }
  // Somebody looks at this much of it.
  bool whole(Color& c, uint32_t width, uint32_t height) {
    if (c.wide && (width > c.wide || height > c.tall)) return whole(c);
    c.sized |= width == c.wide && height == c.tall;
    return true;
  }
  std::vector<Color*> blank_;
  uint64_t covered_ = 0;
  // Whether this draw replaces everything that can be seen of a surface that is not here yet. Effects do that: each covers
  // memory that was another picture before, and nobody will look at that one again. width, height: how much it draws. What
  // is beyond stays in memory until somebody wants it.
  bool covers(const DrawPacket& packet, const Surface& s, unsigned target, uint32_t& width, uint32_t& height) const {
    const auto& b = packet.bindings;
    const auto& d = packet.draw;
    if (d.count < 3 || d.count > 6 || d.instances != 1 || (b.channel_masks >> (4 * target) & 15) != 15 || (b.color_control >> (8 + target) & 1) ||
        (b.color_control >> 16 & 255) != 0xCC || (b.alpha_test & 8) || b.alpha_to_mask || b.special || b.mode > 1 || !(b.scissor[0] >> 31) || (b.scissor[0] & 0x7FFF7FFF) ||
        (b.depth_control & 1) || ((b.depth_control & 2) && (b.depth_control >> 4 & 7) != 7) || (b.polygon >> 3 & 3)) return false;
    if (Primitives::corners(d.shape) != 3 || d.shape == RECTANGLES) return false;
    std::vector<unsigned> t;                     // the corners of its triangles
    Primitives shape(d.shape);
    for (unsigned i = 0; i < d.count; ++i) shape.add(i, [&](unsigned i, unsigned j, unsigned k) { t.insert(t.end(), {i, j, k}); return true; });
    width = std::min(s.pitch, b.scissor[1] & 32767); height = std::min(s.rows, b.scissor[1] >> 16 & 32767);
    if (!width || !height || !sensible(s)) return false;
    const latte::PixelEnd end(latte::Program(d.shaders[1].program));
    if (end.drops || !(end.colors >> (b.color_control & 2 ? 0 : target) & 1)) return false;
    // Where its corners are
    latte::Shader shader(packet, 0);
    shader.memory = &memory_; shader.assume = keep_going;
    double x[6], y[6];
    const bool half = b.clip >> 19 & 1;
    auto real = [&](unsigned k) { return double(std::bit_cast<float>(b.viewport[k])); };
    for (unsigned i = 0; i < d.count; ++i) {
      uint32_t id = d.first + i;
      if (d.indexed) {
        const unsigned size = d.index_format & 1 ? 4 : 2;
        const auto* p = ppc::span(d.indices + i * size, size, false);
        if (!p) return false;
        uint32_t index = 0;
        for (unsigned j = 0; j < size; ++j) index = index << 8 | p[d.index_format < 2 ? size - 1 - j : j];
        if (packet.restarts(index)) return false;
        id = d.first + index;
      }
      latte::Output out;
      if (!shader.vertex(id, 0, out)) return false;
      const auto& p = out.position;
      if (!(p[3] > 0) || (!(b.clip >> 26 & 1) && p[2] < (half ? 0 : -p[3])) || (!(b.clip >> 27 & 1) && p[2] > p[3])) return false;
      x[i] = p[0] / p[3] * real(0) + real(1); y[i] = p[1] / p[3] * real(2) + real(3);
      if (!std::isfinite(x[i]) || !std::isfinite(y[i])) return false;
    }
    auto turn = [&](unsigned a, unsigned c, double px, double py) { return (x[c] - x[a]) * (py - y[a]) - (y[c] - y[a]) * (px - x[a]); };
    // One triangle over all pixel centers, or two that share the longest line of one rectangle
    auto shown = [&](double area) { const bool front = (area > 0) == ((b.polygon >> 2 & 1) != 0); return area != 0 && !(b.polygon >> (front ? 0 : 1) & 1); };
    const double right = width - .5, bottom = height - .5;
    // A card draws nothing outside of the viewport, however large the triangle is
    if (real(1) - std::abs(real(0)) > .5 || real(1) + std::abs(real(0)) < right || real(3) - std::abs(real(2)) > .5 || real(3) + std::abs(real(2)) < bottom) return false;
    auto one = [&](unsigned i, unsigned j, unsigned k) {
      const double area = turn(i, j, x[k], y[k]), sign = area > 0 ? 1 : -1;
      if (!shown(area)) return false;
      for (const auto& [px, py] : {std::pair{.5, .5}, std::pair{right, .5}, std::pair{.5, bottom}, std::pair{right, bottom}})
        if (turn(i, j, px, py) * sign <= 0 || turn(j, k, px, py) * sign <= 0 || turn(k, i, px, py) * sign <= 0) return false;
      return true;
    };
    if (t.size() >= 3 && one(t[0], t[1], t[2])) return true;
    if (t.size() != 6) return false;
    const double left = *std::min_element(x, x + d.count), far = *std::max_element(x, x + d.count), top = *std::min_element(y, y + d.count), low = *std::max_element(y, y + d.count);
    if (left >= .5 || far <= right || top >= .5 || low <= bottom) return false;
    unsigned corners[2]{};                       // which of the four each triangle has
    for (unsigned k = 0; k < 6; ++k) {
      const double px = x[t[k]], py = y[t[k]];
      if ((px != left && px != far) || (py != top && py != low)) return false;
      corners[k / 3] |= 1u << ((px == far) + 2 * (py == low));
    }
    auto missing = [&](unsigned k) { const unsigned gone = 15 & ~corners[k]; return std::has_single_bit(gone) ? std::countr_zero(gone) : 9; };
    return missing(0) + missing(1) == 3 && shown(turn(t[0], t[1], x[t[2]], y[t[2]])) && shown(turn(t[3], t[4], x[t[5]], y[t[5]]));
  }
  // The surface as a target. Its old contents are read unless they are about to be replaced.
  Color* target(const Surface& s, bool contents = true) {
    if (auto* c = held(s)) { c->used = clock_; return c; }
    return new_target(s, contents);
  }
  Color* new_target(const Surface& s, bool contents) {
    if (!sensible(s) || !release(s.address, s.bytes())) return nullptr;
    Color* slot = nullptr;
    for (auto& c : colors_) if (!c.s.address) slot = &c;
    if (!slot) {
      slot = &*std::min_element(colors_.begin(), colors_.end(), [](auto& a, auto& b) { return a.used < b.used; });
      if (!store(*slot, true)) return nullptr;
    }
    let_go(*slot);
    slot->s = s; slot->used = clock_;
    // With a card the pixels only come here when somebody asks for them. Until then nobody has them, or they are zero.
    if (contents && in_the_copy(s.address, s.bytes()) && card->can_take(*slot)) slot->card.waiting = true;
    else if (contents ? !load(s, slot->pixels) : !card && (blank(*slot), false)) { *slot = {}; return nullptr; }
    look(*slot);
    return slot;
  }
  bool load(const Surface& s, std::vector<uint64_t>& pixels) {
    const auto* bytes = memory_.read(s.address, s.bytes(), scratch_);
    if (!bytes) return false;
    const aperture::Slice slice = s.slice();
    const aperture::Addressing layout(slice);
    pixels.resize(size_t(s.pitch) * s.rows);
    if (slice.bytes == 4 && slice.mode >= 2 && !slice.depth && std::endian::native == std::endian::little) {
      layout.words<false>(s.pitch, s.rows, [&](size_t n, uint32_t at) {
        uint32_t v;
        std::memcpy(&v, bytes + at, 4);
        pixels[n] = v;
      });
    } else for (uint32_t y = 0; y < s.rows; ++y) for (uint32_t x = 0; x < s.pitch; ++x) {
      const uint32_t at = layout.offset(x, y);
      uint64_t v = 0;
      for (uint32_t i = 0; i < slice.bytes; ++i) v |= uint64_t(bytes[at + i]) << (8 * i);
      pixels[size_t(y) * s.pitch + x] = v;
    }
    return true;
  }
  static uint32_t size_word(uint32_t pitch, uint32_t rows) { return (pitch / 8 - 1) | (pitch * rows / 64 - 1) << 10; }
  // How far the banks and pipes of a slice are turned from those of the first one: see from_registers
  static uint32_t turned(uint32_t mode, uint32_t slice) { return surface::macro_tiled(mode) ? slice * (mode < 12 ? 2 : 1) & 7 : 0; }
  Depth* depth_target(uint32_t address, uint32_t size, uint32_t mode, uint32_t kind, bool contents = true, uint32_t slice = 0) {
    if (slice) {
      const uint64_t to = address + uint64_t(slice) * ((size >> 10 & 0xFFFFF) + 1) * 64 * latte::DepthTarget::bytes(kind);
      if (!address || to > UINT32_MAX) return nullptr;
      address = uint32_t(to);
    }
    for (auto& d : depths_) if (d.address && d.address == address && d.size == size && d.mode == mode && d.pixels.kind == kind) { d.used = clock_; return &d; }
    const uint32_t pitch = ((size & 1023) + 1) * 8, rows = uint32_t(uint64_t((size >> 10 & 0xFFFFF) + 1) * 64 / pitch);
    const uint32_t each = latte::DepthTarget::bytes(kind), bytes = pitch * rows * each;
    if (!address || !rows || rows > 8192 || pitch > 8192 || !ppc::span(address, bytes, false) || !release(address, bytes)) return nullptr;
    Depth* slot = nullptr;
    for (auto& d : depths_) if (!d.address) slot = &d;
    if (!slot) {
      slot = &*std::min_element(depths_.begin(), depths_.end(), [](auto& a, auto& b) { return a.used < b.used; });
      if (!store(*slot, true)) return nullptr;
    }
    let_go(*slot);
    slot->address = address; slot->bytes = bytes; slot->size = size; slot->mode = mode; slot->used = clock_;
    if (const auto s = swizzles_.find(address); s != swizzles_.end() && surface::macro_tiled(mode)) slot->swizzle = s->second; else slot->swizzle = turned(mode, slice);
    slot->pixels.kind = kind; slot->pixels.width = pitch; slot->pixels.height = rows;
    if (contents && in_the_copy(address, bytes) && card->can_take(*slot)) slot->card.waiting = true;
    else if (contents && !load(*slot)) { *slot = {}; return nullptr; }
    return slot;
  }
  bool load(Depth& d) {
    const uint32_t kind = d.pixels.kind, pitch = d.pixels.width, rows = d.pixels.height, each = latte::DepthTarget::bytes(kind);
    auto& depth = d.pixels.depth;
    auto& stencil = d.pixels.stencil;
    {
      const aperture::Slice slice{pitch, rows, each, d.mode, 0, d.swizzle, 1, 0};
      const auto* old = slice.valid() ? memory_.read(d.address, d.bytes, scratch_) : nullptr;
      if (!old) return false;
      const aperture::Addressing layout(slice);
      depth.resize(size_t(pitch) * rows);
      if (latte::DepthTarget::has_stencil(kind)) stencil.resize(depth.size());
      for (uint32_t y = 0; y < rows; ++y) for (uint32_t x = 0; x < pitch; ++x) {
        const uint32_t at = layout.offset(x, y);
        const size_t n = size_t(y) * pitch + x;
        uint64_t v = 0;
        for (uint32_t i = 0; i < each; ++i) v |= uint64_t(old[at + i]) << (8 * i);
        if (!stencil.empty()) stencil[n] = uint8_t(v >> (kind == 7 ? 32 : 24));
        uint32_t z = uint32_t(v);
        if (kind >= 2 && kind <= 5) z &= 0xFFFFFF;
        if (kind == 4 || kind == 5) z = std::min(z, 0xF00000u);
        // Whatever was here before need not be a depth. A graphics card only takes 0 to 1.
        if (kind >= 6 && z > 0x3F800000) z = z >> 31 || z > 0x7F800000 ? 0 : 0x3F800000;
        depth[n] = z;
      }
    }
    return true;
  }
  // The textures of one of a draw's programs. A vertex program also runs here, for streams, for lines and in `covers`, where
  // the surfaces are not at hand: so its textures are always in memory.
  void expose(const DrawPacket& packet, unsigned stage) {
    const auto& s = packet.draw.shaders[stage];
    for (uint32_t i = 0; i < s.sampler_count && i < DrawPacket::sampler_slots; ++i) {
      const auto* entry = ppc::span(s.samplers + i * 12 + 8, 4, false);
      const uint32_t slot = entry ? read(entry) : DrawPacket::sampler_slots;
      if (slot < DrawPacket::sampler_slots) expose(packet.bindings.stages[stage].textures[slot], !stage);
    }
  }
  // A texture may look at a surface we hold. Unless it is exactly that surface, it reads it through memory.
  // bytes: in any case.
  void expose(const std::array<uint32_t, 7>& t, bool bytes_too) {
    if (!t[2]) return;
    const uint32_t format = t[1] >> 26;
    const uint32_t pitch = (1 + (t[0] >> 8 & 2047)) * 8, mode = t[0] >> 3 & 15, last = t[5] & 15;
    const uint32_t dim = t[0] & 7, slices = dim == surface::CUBE ? 6 : 1 + (t[1] >> 13 & 0x1FFF);
    const bool plain = !last && dim == surface::D2, macro = surface::macro_tiled(mode);
    if (dim > surface::D2_ARRAY) return;                             // the sampler refuses it
    // Exactly what the sampler will read: a neighbour in memory must not be dragged along
    const surface::Shape shape{dim, 1 + (t[0] >> 19), latte::Sampler::is_line(t) ? 1 : 1 + (t[1] & 8191), slices, format, 0, mode, (t[0] & 128) != 0, false};
    const auto& levels = latte::Levels::of(shape, last < 14 ? last : 0, last && last < 14 && macro ? t[3] & 0x700 : 0);
    const auto top = levels.level[0];                                // copies: storing a surface may look up others
    uint64_t from = 0, size = top.size;
    if (latte::Sampler::kind_of(t) == latte::Sampler::STACK && top.depth) {
      const uint32_t thick = aperture::Slice{top.pitch, top.height, 4, top.mode, 0, 0, 0, 0}.thickness(), first = (t[5] >> 4 & 0x1FFF) & ~(thick - 1), end = ((t[5] >> 17 & 0x1FFF) + thick) & ~(thick - 1);
      if (first < end && end <= top.depth) { from = top.size / top.depth * first; size = top.size / top.depth * (end - first); }
    }
    const auto below = levels.all.mip_size;
    for (const auto& [at, much] : {std::pair<uint32_t, uint64_t>{(macro ? t[2] & ~2047u : t[2]) + (uint32_t)from, size}, {last ? t[3] & (macro ? ~2047u : ~0u) : 0u, below}}) {
      const uint32_t bytes = (uint32_t)std::min<uint64_t>(much, 1u << 28);
      if (!at || !bytes) continue;
      for (auto& c : colors_) if (c.s.address && touches(at, bytes, c.s.address, c.s.bytes())) { carried_ += c.other; c.lasting |= c.frame != swaps_; }
      for (const auto& d : depths_) carried_ += d.other && d.address && touches(at, bytes, d.address, d.bytes);
      for (auto& c : colors_) if (c.s.address && touches(at, bytes, c.s.address, c.s.bytes())) {
        if (!bytes_too && plain && c.s.base() == t[2] && c.s.pitch == pitch && c.s.rows == top.height && c.s.format == format && c.s.mode == mode) whole(c, shape.width, shape.height);
        else store(c);
      }
      for (auto& d : depths_) if (d.address && touches(at, bytes, d.address, d.bytes)) {
        // The runtime does not pass on the bank and pipe bits of a depth buffer. The texture knows them, and they stay
        // the same for the next depth buffer there.
        const bool same = plain && (t[0] & 128) && d.address == (t[2] & ~2047u) && d.pixels.width == pitch && d.pixels.height == top.height && d.mode == mode && depth_format(d.pixels.kind) == format;
        if (same && surface::macro_tiled(mode)) swizzles_[d.address] = d.swizzle = t[2] >> 8 & 7;
        // And those of each slice when it is one of several
        if (const uint32_t start = t[2] & (macro ? ~2047u : ~0u); macro && !last && dim == surface::D2_ARRAY && (t[0] & 128) && d.pixels.width == pitch && d.pixels.height == top.height && d.mode == mode && depth_format(d.pixels.kind) == format &&
            d.address >= start && (d.address - start) % d.bytes == 0) swizzles_[d.address] = d.swizzle = ((t[2] >> 8 & 7) + turned(mode, (d.address - start) / d.bytes)) & 7;
        if (!same || bytes_too || !card || !card->can_sample(d)) store(d);
      }
    }
  }

  // ---- clears, copies and the screen ----
  // GX2Surface, the first part of a color, depth or texture structure.
  static const uint8_t* flat(uint32_t address, uint32_t bytes) {
    const auto* d = address ? ppc::span(address, bytes, false) : nullptr;
    return d && read(d) == surface::D2 && read(d + 12) == 1 && !read(d + 24) ? d : nullptr;
  }
  static bool describe(Surface& s, uint32_t image, uint32_t width, uint32_t height, uint32_t pitch, uint32_t mode, uint32_t swizzle, uint32_t format) {
    if (!image || !width || !height || width > 8192 || height > 8192 || !color::bytes(format & 63) || !mode || mode > 16) return false;
    const auto l = surface::level({surface::D2, width, height, 1, format & 63, 0, mode, false, false}, 0);
    const bool macro = surface::macro_tiled(mode) && (swizzle & 0xFF0000);
    s = {image, pitch, l.height, l.mode, macro ? swizzle >> 8 & 7 : 0, format & 63};
    return pitch == l.pitch && l.height >= height && (!surface::macro_tiled(mode) || !(image & 2047)) && sensible(s);
  }
  static bool describe(Surface& s, const uint8_t* d) {
    return describe(s, read(d + 36), read(d + 4), read(d + 8), read(d + 60), read(d + 48), read(d + 52), read(d + 20)) && read(d + 32) >= s.bytes();
  }
  // One level and one slice of a GX2Surface as a picture of its own, the same one that a draw into it uses.
  // plane, place, much: the same as blocks in memory. That is all there is (`only_blocks`) for compressed pictures, for
  // formats that nobody draws into, and for thick tiles, where the pixels of four slices lie side by side.
  struct Piece { Surface s; uint32_t width = 0, height = 0; const char* fault = nullptr; aperture::Slice plane{}; uint32_t place = 0, much = 0; bool only_blocks = false; };
  static bool piece(Piece& p, uint32_t address, uint32_t bytes, uint32_t level, uint32_t slice, bool blocks_too = false) {
    p = {};
    auto stop = [&](const char* why) { p.fault = why; return false; };
    const auto* d = address ? ppc::span(address, bytes, false) : nullptr;
    if (!d) return stop("without a structure");
    const uint32_t dim = read(d), width = read(d + 4), height = read(d + 8), depth = read(d + 12), format = read(d + 20) & 63, mode = read(d + 48), swizzle = read(d + 52);
    if (read(d + 24) || (dim != surface::D2 && dim != surface::D3 && dim != surface::CUBE && dim != surface::D2_ARRAY) || (dim == surface::D2 && depth != 1)) return stop("that is not flat");
    const uint32_t slices = dim == surface::D3 ? std::max(depth >> std::min(level, 31u), 1u) : dim == surface::CUBE ? std::max(depth, 6u) : depth;
    if (level > 13 || (level && level >= read(d + 16)) || slice >= slices) return stop("without this mipmap or slice");
    const uint32_t image = read(d + (level ? 44 : 36)), room = read(d + (level ? 40 : 32));
    if (!image) return stop("without memory");
    const surface::Shape shape{dim, width, height, depth, format, 0, mode, false, false};
    if (!width || !height || width > 8192 || height > 8192 || depth > 8192 || !mode || mode > 16) return stop("of this format or layout");
    const bool drawn = color::bytes(format), moved = surface::compressed(format) || (color::only_read(format) && format != color::D24S8 && format != color::D32FS8);
    if (!drawn && !(blocks_too && moved)) return stop("of this format or layout");
    const auto l = surface::level(shape, level);
    const uint32_t offset = level > 1 ? read(d + 64 + 4 * (level - 1)) : 0;
    const bool macro = surface::macro_tiled(l.mode);
    p.s = {image + offset, l.pitch, l.height, l.mode, macro && surface::macro_tiled(mode) && level < (swizzle >> 16 & 255) ? swizzle >> 8 & 7 : 0, format};
    p.width = std::max(width >> level, 1u); p.height = std::max(height >> level, 1u);
    p.plane = {l.pitch, l.height, l.bits / 8, l.mode, slice, p.s.swizzle, 0, 0};
    const uint32_t thick = p.plane.thickness(), block = surface::compressed(format) ? 4 : 1;
    const uint64_t each = p.plane.size() * thick;                    // of the slices that share their tiles
    if ((!level && read(d + 60) != l.pitch) || l.height * block < p.height || l.pitch * block < p.width || (macro && (p.s.address & 2047)) || !each || !p.plane.valid(false) ||
        uint64_t(offset) + (slice / thick + 1) * each > room || uint64_t(image) + room > UINT32_MAX) return stop("of this format or layout");
    p.place = p.s.address + uint32_t(slice / thick * each); p.much = uint32_t(each);
    p.only_blocks = !drawn || (thick > 1 && slices > 1);
    if (p.only_blocks) return blocks_too ? ppc::span(p.place, p.much, false) || stop("without memory") : stop("with thick tiles");
    if (macro) p.s.swizzle = (p.s.swizzle + slice * (l.mode < 12 ? 2 : 1)) & 7;
    p.s.address += slice * p.s.bytes();
    return sensible(p.s) || stop("of this format or layout");
  }
  bool because(const char* what, const Piece& p) { why_ = std::string(what) + " a surface " + p.fault; error_ = why_.c_str(); return false; }
  bool clear(uint32_t address, const uint32_t* channels) {
    const auto* d = address ? ppc::span(address, 0x80, false) : nullptr;
    const uint32_t level = d ? read(d + 0x74) : 0, first = d ? read(d + 0x78) : 0, slices = d ? read(d + 0x7C) : 1;
    std::vector<Piece> pieces;
    if (!slices || slices > 8192) { error_ = "clear of a surface without this mipmap or slice"; return false; }
    for (uint32_t i = 0; i < slices; ++i) if (!piece(pieces.emplace_back(), address, 0x80, level, first + i)) return because("clear of", pieces.back());
    for (const auto& p : pieces) if (!clear(p.s, read(d + 20) >> 8 & 15, channels)) return false;
    return true;
  }
  bool clear(const Surface& s, uint32_t type, const uint32_t* channels) {
    const bool sign = type == 2 && color::can_sign(s.format);
    if (!sign && type != (color::is_float(s.format) ? 8u : type == 4 ? 4u : 0u)) { error_ = "clear of numbers of this kind"; return false; }
    latte::Vec value;
    for (unsigned i = 0; i < 4; ++i) {
      value[i] = std::bit_cast<float>(channels[i]);
      if (!std::isfinite(value[i])) return false;
      // Whether a clear color is converted to sRGB has not been checked. Black and white are the same either way.
      if (type == 4 && i < 3 && value[i] != 0 && value[i] != 1) { error_ = "sRGB clear to a color other than black or white"; return false; }
    }
    ++clock_;
    meet();
    Color* c = target(s, false);
    if (!c) return false;
    keep(*c);
    c->wide = 0;
    const uint64_t bits = color::pack(s.format, value, sign);
    if (card && card->clear(*c, bits, sign)) { on_the_card(*c); return true; }
    c->pixels.assign(c->size(), bits);
    changed(*c);
    return true;
  }
  // A depth buffer we cannot describe is only put aside: a later draw that tests against it is refused by name.
  bool clear_depth(uint32_t address, uint32_t value, uint32_t stencil, uint32_t which) {
    const auto* d = address ? ppc::span(address, 0x80, false) : nullptr;
    if (!d) return true;
    // One slice or several, of a flat buffer, a row of them or a cube
    const uint32_t dim = read(d), depth = dim == surface::CUBE ? std::max(read(d + 12), 6u) : read(d + 12), first = read(d + 0x78), slices = read(d + 0x7C);
    if (read(d + 24)) return true;                                   // several samples: a draw into it is refused
    if (dim != surface::D2 && dim != surface::D2_ARRAY && dim != surface::CUBE) { error_ = "clear of a depth buffer that is not flat"; return false; }
    if (!slices || first >= depth || slices > depth - first) { error_ = "clear of a depth buffer without this slice"; return false; }
    for (uint32_t i = 0; i < slices; ++i) if (!clear_depth(d, first + i, value, stencil, which)) return false;
    return true;
  }
  bool clear_depth(const uint8_t* d, uint32_t slice, uint32_t value, uint32_t stencil, uint32_t which) {
    const uint32_t format = read(d + 20), image = read(d + 36), depth = read(d) == surface::CUBE ? std::max(read(d + 12), 6u) : read(d + 12);
    const uint32_t kind = format == 5 ? 1 : format == 0x11 ? 3 : format == 0x811 ? 5 : format == 0x80E ? 6 : format == 0x81C ? 7 : 0;
    const surface::Shape shape{read(d), read(d + 4), read(d + 8), depth, format, 0, read(d + 48), false, false};
    const bool plain = kind && image && !(image & 255) && !read(d + 0x74) && depth <= 2048 && shape.width &&
                       shape.width <= 8192 && shape.height && shape.height <= 8192 && shape.mode && shape.mode < 16;
    const auto l = plain ? surface::level(shape, 0) : surface::Level{};
    const float z = std::bit_cast<float>(value);
    if (!plain || !l.size || l.size / depth > 256 * 1024 * 1024 || !std::isfinite(z) || (depth > 1 && l.mode != shape.mode)) {
      for (auto& k : depths_) if (k.address && (k.address == image || (depth > 1 && touches(image, uint32_t(std::min<uint64_t>(l.size, 1u << 30)), k.address, k.bytes)))) let_go(k);
      return true;
    }
    ++clock_;
    meet();
    Depth* slot = depth_target(image, size_word(l.pitch, l.height), shape.mode, kind, false, slice);
    if (!slot) return true;
    // The card needs a buffer that already has what this leaves alone
    if (card && ((which & 1 && (which & 2 || !slot->pixels.has_stencil())) || slot->card.newer || slot->card.waiting) && card->clear(*slot, which, z, (uint8_t)stencil)) {
      on_the_card(*slot);
      return true;
    }
    const size_t n = size_t(l.pitch) * l.height;
    if (which != 3 && slot->pixels.has_stencil() && !sync(*slot, "clearing only depth or only stencil")) return false;
    if (which & 1) slot->pixels.depth.assign(n, slot->pixels.encode(z));
    if ((which & 2) && slot->pixels.has_stencil()) slot->pixels.stencil.assign(n, (uint8_t)stencil);
    changed(*slot);
    return true;
  }
  // GX2CopySurface between two pictures of the same size and format, each a level and a slice of its surface. The tile
  // layouts may differ.
  bool copy(uint32_t source, uint32_t source_level, uint32_t source_slice, uint32_t destination, uint32_t level, uint32_t slice) {
    Piece from, to;
    if (!piece(from, source, 0x74, source_level, source_slice, true)) return because("copy of", from);
    if (!piece(to, destination, 0x74, level, slice, true)) return because("copy into", to);
    const Surface a = from.s, b = to.s;
    if (from.width != to.width || from.height != to.height || a.format != b.format) {
      error_ = a.format != b.format ? "copy between two formats" : "copy between two sizes";
      return false;
    }
    if (from.only_blocks || to.only_blocks) return copy_blocks(from, to);
    if (touches(a.address, a.bytes(), b.address, b.bytes())) return a == b || (error_ = "copy between overlapping surfaces", false);
    ++clock_;
    meet();
    const uint32_t width = from.width, height = from.height;
    std::vector<uint64_t> pixels;
    if (card) for (auto& from : colors_) if (from.s == a) {
      Color* c = target(b);
      auto* again = c ? held(a) : nullptr;                             // making room may have put the source aside
      if (again && (!whole(*c) || !whole(*again, width, height))) return false;
      if (again) keep(*c);
      if (again && card->copy(*again, *c, width, height)) { on_the_card(*c); return true; }
      break;
    }
    if (!contents(a, pixels, width, height)) { error_ = "copy source is not readable"; return false; }
    Color* c = target(b);
    if (!c || !whole(*c) || !sync(*c, "copying into part of a picture")) { error_ = "copy destination layout or memory"; return false; }
    keep(*c);
    for (uint32_t y = 0; y < height; ++y) std::copy_n(&pixels[size_t(y) * a.pitch], width, &c->pixels[size_t(y) * b.pitch]);
    changed(*c);
    return true;
  }
  // A depth buffer's values as an ordinary picture of the same format.
  bool depth_to_texture(uint32_t source, uint32_t destination) {
    const auto *from = flat(source, 0x80), *to = flat(destination, 0x74);
    Surface b;
    if (!from || !to || !describe(b, to) || (b.format != color::R32F && b.format != color::R16) || (read(from + 20) & 63) != b.format ||
        read(from + 4) != read(to + 4) || read(from + 8) != read(to + 8)) { error_ = "unsupported depth copy"; return false; }
    const surface::Shape shape{surface::D2, read(from + 4), read(from + 8), 1, read(from + 20), 0, read(from + 48), false, false};
    const auto l = surface::level(shape, 0);
    ++clock_;
    meet();
    Depth* d = depth_target(read(from + 36), size_word(l.pitch, l.height), shape.mode, b.format == color::R16 ? 1 : 6);
    if (!d || touches(d->address, d->bytes, b.address, b.bytes())) { error_ = "depth copy source"; return false; }
    Color* c = target(b);
    if (c && !whole(*c)) { error_ = "copy destination layout or memory"; return false; }
    if (c) keep(*c);
    if (c && card && card->copy(*d, *c, shape.width, shape.height)) { on_the_card(*c); return true; }
    if (!sync(*d, "copying a depth buffer")) { error_ = "depth copy source"; return false; }
    if (!c || !sync(*c, "copying into part of a picture")) { error_ = "copy destination layout or memory"; return false; }
    keep(*c);
    for (uint32_t y = 0; y < shape.height; ++y) std::copy_n(&d->pixels.depth[size_t(y) * d->pixels.width], shape.width, &c->pixels[size_t(y) * b.pitch]);
    changed(*c);
    return true;
  }
  Color* held(const Surface& s) { for (auto& c : colors_) if (c.s == s) return &c; return nullptr; }
  // What a surface holds now, without making it a target.
  // width, height: how much of it matters, if not all.
  // The blocks of one piece of memory into another, whatever is in them.
  bool copy_blocks(const Piece& from, const Piece& to) {
    ++clock_;
    meet();
    const uint32_t block = surface::compressed(from.s.format) ? 4 : 1, each = from.plane.bytes;
    std::vector<uint8_t> old, now;                                    // reading may move what was read before
    const auto* p = release(from.place, from.much, false) ? memory_.read(from.place, from.much, old) : nullptr;
    if (!p) { error_ = "copy source is not readable"; return false; }
    if (p != old.data()) old.assign(p, p + from.much);
    const auto* q = release(to.place, to.much) ? memory_.read(to.place, to.much, now) : nullptr;
    if (!q) { error_ = "copy destination is not readable"; return false; }
    if (q != now.data()) now.assign(q, q + to.much);
    const aperture::Addressing a(from.plane), b(to.plane);
    for (uint32_t y = 0; y < (from.height + block - 1) / block; ++y) for (uint32_t x = 0; x < (from.width + block - 1) / block; ++x) std::memcpy(&now[b.offset(x, y)], &old[a.offset(x, y)], each);
    return into_memory(to.place, now.data(), to.much);
  }
  bool contents(const Surface& s, std::vector<uint64_t>& pixels, uint32_t width = ~0u, uint32_t height = ~0u) {
    if (auto* c = held(s)) { if (!whole(*c, width, height) || !sync(*c, "looking at a whole picture")) return false; pixels = c->pixels; return true; }
    return release(s.address, s.bytes(), false) && load(s, pixels);
  }
  bool queue(const uint32_t* w) {
    meet();
    const uint32_t target = w[8];
    if (target != 1 && target != 4) return false;
    uint32_t direct[9];
    if (!w[0]) {
      for (int i = 1; i < 8; ++i) if (w[i]) return false;
      if (!os::active_scan(target, direct)) return false;
      w = direct;
    }
    Surface s;
    if (w[6] || (w[7] != 0x1A && w[7] != 0x41A) || w[1] > 1920 || w[2] > 1080 || !describe(s, w[0], w[1], w[2], w[3], w[4], w[5], w[7])) return false;
    // Snapshot when the copy is submitted. The guest can reuse its source
    // before the next swap. Never return row or tile padding as pixels.
    auto& shown = pending_[target == 4];
    forget(shown);
    shown.source = s;
    auto& out = shown.image;
    out.width = w[1]; out.height = w[2];
    if (auto* c = held(s)) { carried_ += c->other; c->lasting |= c->frame != swaps_; if (!whole(*c, w[1], w[2])) return false; }
    if (auto* c = held(s); c && card && (c->card.newer || c->card.waiting) && (shown.card = card->keep_screen(*c, w[1], w[2]))) return true;
    std::vector<uint64_t> pixels;
    if (!contents(s, pixels, w[1], w[2])) return false;
    out.rgba.resize(size_t(out.width) * out.height);
    for (uint32_t y = 0; y < out.height; ++y) for (uint32_t x = 0; x < out.width; ++x)
      out.rgba[size_t(y) * out.width + x] = ppc::swapped(uint32_t(pixels[size_t(y) * s.pitch + x]));
    return true;
  }

  // ---- vertices that go back to memory ----
  // GX2OutputStream: bytes, address, stride, then a GX2RBuffer {flags, element size, elements, address}, then the context.
  bool stream_buffer(const uint32_t* w) {
    if (w[0] >= 4) return false;
    const auto* d = w[1] ? ppc::span(w[1], 32, false) : nullptr;
    auto& s = streams_[w[0]];
    s = {};
    if (!d) return true;
    s.address = read(d + 4); s.bytes = read(d);
    if (!s.address) { s.address = read(d + 24); s.bytes = read(d + 16) * read(d + 20); }
    return true;
  }
  // Mode 0 goes on where the saved context stopped, 1 starts over, 2 starts at the offset given instead of a stream.
  bool stream_context(const uint32_t* w) {
    if (w[0] >= 4 || w[2] > 2) return false;
    auto& s = streams_[w[0]];
    s.known = true;
    if (w[2] == 1) s.offset = 0;
    else if (w[2] == 2) s.offset = w[1];
    else {
      const auto at = saved_.find(w[1]);
      s.known = at != saved_.end();
      if (s.known) s.offset = at->second;
    }
    return true;
  }
  bool stream(const DrawPacket& packet) {
    const auto& draw = packet.draw;
    const auto& b = packet.bindings;
    if (b.mode > 1) return block("stream output from a geometry shader");
    // Separate points and triangles keep their order. Strips and fans would have to be taken apart.
    if (draw.shape != 1 && draw.shape != 4) return block("stream output of this primitive type");
    const auto* d = ppc::span(draw.shaders[0].descriptor, 0x134, false);
    if (!d || !read(d + 0x110)) return block("stream output without a stream shader");
    std::array<uint32_t, 4> stride;
    for (unsigned i = 0; i < 4; ++i) stride[i] = read(d + 0x114 + 4 * i);
    const uint64_t total = uint64_t(draw.count) * draw.instances;
    if (total > 1048576 || (draw.shape == 4 && draw.count % 3)) return block("stream output batch");
    if (card) {
      std::array<StreamTarget, 4> to;
      for (unsigned i = 0; i < 4; ++i) {
        const auto& s = streams_[i];
        to[i] = {s.address + s.offset, stride[i], s.address && s.known && stride[i] && s.offset + total * stride[i] <= s.bytes};
      }
      std::vector<uint32_t> corners;
      if (draw.indexed) {
        const unsigned width = draw.index_format & 1 ? 4 : 2;
        const auto* p = ppc::span(draw.indices, draw.count * width, false);
        if (!p) return block("unmapped index");
        corners.resize(draw.count);
        for (uint32_t i = 0; i < draw.count; ++i) {
          uint32_t index = 0;
          for (unsigned j = 0; j < width; ++j) index = index << 8 | p[size_t(i) * width + (draw.index_format < 2 ? width - 1 - j : j)];
          if (packet.restarts(index)) return block("restart inside primitive list");
          corners[i] = draw.first + index;
        }
      }
      for (unsigned i = 0; i < 4; ++i) if (to[i].ready && !release(to[i].address, uint32_t(total * stride[i]))) to[i].ready = false;
      unsigned written = 0;
      meet();
      if (card->stream(packet, memory_, to, corners, keep_going, written)) {
        for (unsigned i = 0; i < 4; ++i) if (written >> i & 1) { card->touched(to[i].address, uint32_t(total * stride[i])); streams_[i].offset += uint32_t(total * stride[i]); }
        streamed_ += total;
        return true;
      }
      ++streams_here_[card->fault()];
    }
    latte::Shader shader(packet, 0);
    shader.memory = &memory_;
    shader.assume = keep_going;
    shader.streams_only = true;
    latte::Output out;
    std::array<std::vector<uint8_t>, 4> bytes;
    unsigned touched = 0;
    uint32_t vertex = 0;
    for (uint32_t instance = 0; instance < draw.instances; ++instance) for (uint32_t i = 0; i < draw.count; ++i, ++vertex) {
      uint32_t id = draw.first + i;
      if (draw.indexed) {
        const unsigned width = draw.index_format & 1 ? 4 : 2;
        const auto* p = ppc::span(draw.indices + i * width, width, false);
        if (!p) return block("unmapped index");
        uint32_t index = 0;
        for (unsigned j = 0; j < width; ++j) index = index << 8 | p[draw.index_format < 2 ? width - 1 - j : j];
        if (packet.restarts(index)) return block("restart inside primitive list");
        id = draw.first + index;
      }
      if (!shader.vertex(id, instance, out)) return block(shader.fault);
      for (const auto& word : shader.stream) {
        auto& to = bytes[word.buffer];
        const uint32_t step = stride[word.buffer];
        if (!step || step % 4 || step > 1024 || word.offset + 4 > step) return block("stream output outside its vertex");
        // Bytes the shader leaves out keep what memory has, so start from there.
        if (!(touched >> word.buffer & 1)) {
          const auto& s = streams_[word.buffer];
          const uint64_t size = total * step;
          if (!s.address || !s.known) return block("stream buffer or its position never set");
          if (s.offset + size > s.bytes) return block("stream buffer is full");
          const auto* old = memory_.read(s.address + s.offset, (uint32_t)size, scratch_);
          if (!old) return block("stream buffer memory");
          to.assign(old, old + size);
          touched |= 1u << word.buffer;
        }
        for (unsigned k = 0; k < 4; ++k) to[size_t(vertex) * step + word.offset + k] = uint8_t(word.value >> (8 * k));   // the chip's byte order
      }
    }
    for (unsigned i = 0; i < 4; ++i) if (touched >> i & 1) {
      auto& s = streams_[i];
      if (!release(s.address + s.offset, (uint32_t)bytes[i].size()) || !into_memory(s.address + s.offset, bytes[i].data(), (uint32_t)bytes[i].size()))
        return block("stream buffer memory");
      s.offset += (uint32_t)bytes[i].size();
    }
    streamed_ += total;
    return true;
  }
};
}  // namespace gfx
