// Single-sample CPU drawing to up to eight color targets. No inferred shader outputs.
// Order for one pixel: shader and kill, alpha test, stencil, depth, blending, channel mask.
// Rounding follows the usual rules for these formats. It has not been compared with the console bit by bit.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "latte_shader.h"
#include "lines.h"
#include <vector>

namespace gfx::latte {
// The renderer's own depth and stencil, never guest memory. Kinds are the chip's: 1 is D16, 3 is D24S8,
// 6 is D32F, 7 is D32F with stencil. 2, 4 and 5 are D24 without stencil and the two with a small float. Values are kept as words that sort like the depths they stand for.
struct ColorTarget {
  std::vector<uint64_t>* pixels = nullptr;      // whole rows of the surface, padding included
  unsigned pitch = 0, rows = 0, format = 0;
  bool srgb = false, sign = false;
};
struct DepthTarget {
  unsigned kind = 0, width = 0, height = 0;
  std::vector<uint32_t> depth;
  std::vector<uint8_t> stencil;
  static bool known(unsigned kind) { return kind && kind < 8; }
  static bool has_stencil(unsigned kind) { return kind == 3 || kind == 5 || kind == 7; }
  bool has_stencil() const { return has_stencil(kind); }
  static unsigned bytes(unsigned kind) { return kind == 1 ? 2 : kind == 7 ? 8 : 4; }
  uint32_t encode(double z) const {
    z = std::clamp(z, 0.0, 1.0);
    if (kind == 1) return uint32_t(z * 65535.0 + .5);
    if (kind == 2 || kind == 3) return uint32_t(z * 16777215.0 + .5);
    if (kind == 4 || kind == 5) return color::narrow_depth(float(z));
    return std::bit_cast<uint32_t>(float(z) + 0.f);
  }
};
struct Targets {
  std::array<ColorTarget, 8> color;
  DepthTarget* depth = nullptr;
  const Sampler::Targets* textures = nullptr;   // memory whose newest contents are in the renderer
  const GpuMemory* memory = nullptr;
  bool assume = false;                           // see Shader::assume
};
// Names the kind of primitive, for a report. The text outlives everybody who has it.
inline const char* primitive(uint32_t shape) {
  static const auto names = [] {
    std::array<std::array<char, 40>, 32> t{};
    for (unsigned i = 0; i < 32; ++i) std::snprintf(t[i].data(), t[i].size(), "unsupported primitive type %u", i);
    return t;
  }();
  return shape < 32 ? names[shape].data() : "unsupported primitive type with adjacency or tessellation";
}
class Raster {
public:
  const char* fault = nullptr;
  uint64_t fragments = 0;
  explicit Raster(const DrawPacket& packet)
      : packet_(packet), vertex_(packet, 0), pixel_(packet, 1) {}

  // Inspect at most one pre-depth, pre-blend pixel shader export. This
  // cannot yield a screen image or read an unresolved texture dependency.
  bool probe_fragment() {
    const auto& target = packet_.bindings.color[0];
    const unsigned pitch = ((target.size & 1023) + 1) * 8;
    const unsigned rows = (((target.size >> 10) & 0xFFFFF) + 1) * 64 / pitch;
    probe_ = true;
    vertex_.allow_sampling = pixel_.allow_sampling = false;
    Targets area;
    area.color[0] = {nullptr, pitch, rows, 0, false};
    if (!submit(area)) return false;
    return fragments || fail("no covered pixel in probe");
  }

  // The pixels that a draw's lines have, instead of drawing them: for cards whose own lines have others. Each pixel is a
  // small triangle around its centre and no other. `to` gets its three corners, and for every one a place, where -1 to 1
  // is `side` pixels, and what goes into the pixel program, four numbers each.
  // depth: the kind of the depth buffer, or 0. Rectangles are two triangles.
  bool pixels(unsigned width, unsigned height, unsigned side, unsigned depth, const GpuMemory* memory, bool assume, std::vector<float>& to) {
    corners_ = &to; side_ = side; kind_ = depth;
    Targets area;
    area.color[0] = {nullptr, width, height, 0, false};
    area.memory = memory; area.assume = assume;
    return submit(area);
  }

  // The caller must discard the destinations on failure. All writes are
  // private renderer state, never written back to the emulated CPU.
  bool approximate() const { return pixel_.approximate || vertex_.approximate; }
  bool submit(const Targets& targets) {
    targets_ = targets;
    if (targets.textures) vertex_.render_targets = pixel_.render_targets = *targets.textures;
    vertex_.memory = pixel_.memory = targets.memory;
    vertex_.assume = pixel_.assume = targets.assume;
    const auto& b = packet_.bindings;
    const auto& draw = packet_.draw;
    if (!packet_.runs(targets.assume)) return fail(explain(packet_.obstacle(targets.assume)));
    // Draw only where every attached target has pixels.
    width_ = height_ = 0;
    auto limit = [&](unsigned w, unsigned h) { width_ = width_ ? std::min(width_, w) : w; height_ = height_ ? std::min(height_, h) : h; };
    for (const auto& t : targets_.color) if (t.pitch) {
      if (t.pitch > 8192 || !t.rows || t.rows > 8192 || (draws() && (!t.pixels || t.pixels->size() != size_t(t.pitch) * t.rows)))
        return fail("invalid target dimensions");
      limit(t.pitch, t.rows);
    }
    if (targets_.depth) { limit(targets_.depth->width, targets_.depth->height); kind_ = targets_.depth->kind; }
    if (!width_ || !height_) return fail("invalid target dimensions");
    if (b.mode > 1 || b.special || (b.clip & (1u << 22))) return fail("unsupported raster state");
    if (b.polygon >> 3 & 3) return fail("polygons drawn as points or lines");
    if (draws() && !output_state()) return false;
    const unsigned corners = Primitives::corners(draw.shape), group = Primitives::group(draw.shape);
    if (!corners) return fail(primitive(draw.shape));
    if (const char* why = corners < 3 ? thickness(packet_, corners, size_, tall_) : nullptr) return fail(why);
    if (Primitives::upright(draw.shape) && moves(b)) if (const char* why = offsets()) return fail(why);
    if (draw.count < Primitives::least(draw.shape) || (group && draw.count % group) ||
        uint64_t(draw.count) * draw.instances > (probe_ ? 256 : corners_ ? 4194304 : 65536)) return fail("invalid or oversized primitive batch");
    if (!link()) return false;
    left_ = std::min(width_, b.scissor[0] & 32767);
    top_ = std::min(height_, (b.scissor[0] >> 16) & 32767);
    right_ = std::min(width_, b.scissor[1] & 32767);
    bottom_ = std::min(height_, (b.scissor[1] >> 16) & 32767);
    if (!(b.scissor[0] >> 31)) return fail("missing scissor");
    for (unsigned i = 0; i < 4; ++i) {
      viewport_[i] = std::bit_cast<float>(b.viewport[i]);
      if (!std::isfinite(viewport_[i])) return fail("invalid viewport");
    }
    if (!viewport_[0] || !viewport_[2]) return fail("empty viewport");
    for (unsigned i = 0; i < 2; ++i) {
      range_[i] = std::bit_cast<float>(b.viewport[4 + i]);
      if (!std::isfinite(range_[i])) return fail("invalid depth range");
    }
    for (unsigned instance = 0; instance < draw.instances; ++instance) {
      // The newest vertices, and the first one of a fan or a loop
      std::array<Vertex, 4> recent;
      Vertex start;
      unsigned begin = 0;
      Primitives shape(draw.shape);
      bool found = false;                        // the probe has its pixel
      auto vertex = [&](unsigned i) -> const Vertex& { return i == begin ? start : recent[i % recent.size()]; };
      auto make = [&](unsigned i, unsigned j, unsigned k) {
        if (!(draw.shape == RECTANGLES ? rectangle(vertex(i), vertex(j), vertex(k)) : corners == 3 ? clip(vertex(i), vertex(j), vertex(k)) : corners == 2 ? line(vertex(i), vertex(j)) : point(vertex(i)))) return false;
        found = probe_ && fragments;
        return !found;
      };
      for (unsigned i = 0; i < draw.count; ++i) {
        unsigned id = draw.first + i;
        if (draw.indexed) {
          const unsigned stride = draw.index_format & 1 ? 4 : 2;
          const auto* p = ppc::span(draw.indices + i * stride, stride, false);
          if (!p) return fail("unmapped index");
          unsigned index = 0;
          for (unsigned j = 0; j < stride; ++j)
            index = (index << 8) | p[draw.index_format < 2 ? stride - 1 - j : j];
          if (packet_.restarts(index)) {
            if (group) return fail("restart inside primitive list");
            if (!shape.end(make)) return found;
            begin = i + 1;
            continue;
          }
          id = index + draw.first;
        }
        auto& v = recent[i % recent.size()];
        if (!vertex_.vertex(id, instance, v.out)) return fail(vertex_.fault);
        // On a card an output that the program leaves out is zero.
        if (corners_) for (auto& p : v.out.parameters) for (float& f : p) if (absent(f)) f = 0;
        if (i == begin) start = v;
        if (!shape.add(i, make)) return found;
      }
      if (!shape.end(make)) return found;
    }
    return true;
  }

private:
  struct Vertex {
    Output out;
    double x, y, z, inv_w;
  };
  const DrawPacket& packet_;
  Shader vertex_, pixel_;
  unsigned width_ = 0, height_ = 0, left_ = 0, top_ = 0, right_ = 0, bottom_ = 0;
  unsigned inputs_ = 0;
  std::array<unsigned, 16> semantic_{};
  std::array<unsigned, 16> how_{};             // 1: from the first corner only, 2: without perspective
  std::array<float, 4> viewport_{};
  std::array<float, 2> range_{};                // depth scale and offset
  Targets targets_;
  unsigned writes_ = 0;                         // which color targets this draw changes
  const Output* first_ = nullptr;
  bool thin_ = false;                            // a point, a line or a rectangle
  float size_ = 1, tall_ = 1;                    // how wide those are, and how high points
  unsigned kind_ = 0;                            // of the depth buffer
  const lines::Line* path_ = nullptr;            // the line whose pixels are drawn
  Shader::Coordinates beside_, below_;
  uint64_t budget_ = 8388608;
  unsigned probe_budget_ = 4096;
  bool probe_ = false;
  std::vector<float>* corners_ = nullptr;        // see pixels
  unsigned side_ = 0;
  bool draws() const { return !probe_ && !corners_; }
  bool fail(const char* reason) { fault = reason; return false; }

  const char* offsets() const {
    if (!packet_.bindings.written[POLYGON_OFFSET]) return "polygon offset never set";
    for (const uint32_t v : packet_.bindings.polygon_offset) if (!std::isfinite(std::bit_cast<float>(v))) return "invalid polygon offset";
    return nullptr;
  }
  static bool factor(unsigned f) { return f <= 10 || f == 13 || f == 14 || f == 19 || f == 20; }
  static bool constant(unsigned f) { return f >= 13; }
  // Everything after the shader that we do not do is refused here, before the first pixel.
  bool output_state() {
    const auto& b = packet_.bindings;
    if (b.inherited) for (unsigned op : {ALPHA_TEST, ALPHA_TO_MASK, DEPTH_STENCIL, POLYGON, CHANNEL_MASKS, CLIP})
      if (!b.written[op]) return fail("state left from another context");
    if (b.alpha_to_mask) return fail("alpha to mask");
    if (b.polygon >> 11 & 3 && b.depth_control & 2) if (const char* why = offsets()) return fail(why);
    if (b.depth_control & 3) {
      const auto* depth_ = targets_.depth;
      if (!depth_ || depth_->depth.size() != size_t(depth_->width) * depth_->height) return fail("no matching depth target");
      if (b.depth_control & 1) {
        if (!depth_->has_stencil() || depth_->stencil.size() != depth_->depth.size()) return fail("no stencil in the depth target");
        if (!b.stencil_masks_set) return fail("stencil masks never set");
      }
    }
    if ((b.alpha_test & 8) && !std::isfinite(std::bit_cast<float>(b.alpha_reference))) return fail("invalid alpha reference");
    writes_ = 0;
    if (!(b.color_control & 16)) for (unsigned i = 0; i < 8; ++i) if (targets_.color[i].pitch && (b.channel_masks >> (4 * i) & 15)) writes_ |= 1u << i;
    if (writes_ && (b.color_control >> 16 & 255) != 0xCC) return fail("unsupported logic operation");
    for (unsigned i = 0; i < 8; ++i) if (writes_ >> i & 1) {
      const auto& t = targets_.color[i];
      if (!color::bytes(t.format)) return fail("unsupported color format");
      if (t.srgb && t.format != color::RGBA8) return fail("sRGB for this format");
      if (!blends(i)) continue;
      const uint32_t w = b.blend[i];
      for (unsigned at : {0u, 16u}) {
        if (at && !(w >> 29 & 1)) break;
        const unsigned src = w >> at & 31, how = w >> (at + 5) & 7, dst = w >> (at + 8) & 31;
        if (how > 4 || !factor(src) || !factor(dst)) return fail("unsupported blend equation");
        if ((how == 2 || how == 3) && (src != 1 || dst != 1)) return fail("minimum or maximum blend with factors");
        if ((constant(src) || constant(dst)) && !b.blend_color_set) return fail("blend color never set");
      }
    }
    return true;
  }
  bool blends(unsigned target) const { return packet_.bindings.color_control >> (8 + target) & 1; }
  template <typename T> static bool passes(unsigned how, T a, T b) {
    switch (how) {
      case 0: return false;
      case 1: return a < b;
      case 2: return a == b;
      case 3: return a <= b;
      case 4: return a > b;
      case 5: return a != b;
      case 6: return a >= b;
      default: return true;
    }
  }
  static uint8_t stencil_result(unsigned how, uint8_t old, uint8_t reference) {
    switch (how) {
      case 1: return 0;
      case 2: return reference;
      case 3: return old == 255 ? old : uint8_t(old + 1);
      case 4: return old ? uint8_t(old - 1) : old;
      case 5: return uint8_t(~old);
      case 6: return uint8_t(old + 1);
      case 7: return uint8_t(old - 1);
      default: return old;
    }
  }
  // Stencil and depth tests with their writes. True: the pixel is visible.
  bool visible(unsigned x, unsigned y, double z, bool front) {
    const uint32_t control = packet_.bindings.depth_control;
    if (!(control & 3)) return true;
    auto* depth_ = targets_.depth;
    const size_t at = size_t(y) * depth_->width + x;
    const uint32_t value = depth_->encode(z);
    const bool near_enough = !(control & 2) || passes(control >> 4 & 7, value, depth_->depth[at]);
    if (control & 1) {
      const bool back = !front && (control & 128);
      const uint32_t rules = control >> (back ? 20 : 8), masks = packet_.bindings.stencil_masks[back];
      const uint8_t reference = uint8_t(masks), test = uint8_t(masks >> 8), write = uint8_t(masks >> 16);
      uint8_t& stored = depth_->stencil[at];
      const bool passed = passes<unsigned>(rules & 7, reference & test, stored & test);
      const unsigned how = rules >> (!passed ? 3 : near_enough ? 6 : 9) & 7;
      stored = uint8_t((stored & ~write) | (stencil_result(how, stored, reference) & write));
      if (!passed) return false;
    }
    if (!near_enough) return false;
    if ((control & 6) == 6) depth_->depth[at] = value;
    return true;
  }
  // A new pixel value for one target. Blending happens on linear colors, limited to what the format holds unless it is a float.
  uint64_t merged(unsigned target, uint64_t old, Vec src) const {
    const auto& t = targets_.color[target];
    const auto& b = packet_.bindings;
    const unsigned channels = b.channel_masks >> (4 * target) & 15;
    Vec out = src;
    if (blends(target)) {
      const bool limited = !color::is_float(t.format);
      const float lowest = t.sign ? -1.f : 0.f;
      Vec dst = color::unpack(t.format, old, t.sign), fixed;
      if (t.srgb) for (unsigned i = 0; i < 3; ++i) dst[i] = color::to_linear(dst[i]);
      for (unsigned i = 0; i < 4; ++i) {
        fixed[i] = std::bit_cast<float>(b.blend_color[i]);
        if (limited) { src[i] = std::clamp(src[i], lowest, 1.f); fixed[i] = std::clamp(fixed[i], lowest, 1.f); }
      }
      const uint32_t w = b.blend[target];
      for (unsigned i = 0; i < 4; ++i) {
        const unsigned at = i == 3 && (w >> 29 & 1) ? 16 : 0;
        auto weight = [&](unsigned f) {
          switch (f) {
            case 0: return 0.f;
            case 1: return 1.f;
            case 2: return src[i];
            case 3: return 1 - src[i];
            case 4: return src[3];
            case 5: return 1 - src[3];
            case 6: return dst[3];
            case 7: return 1 - dst[3];
            case 8: return dst[i];
            case 9: return 1 - dst[i];
            case 10: return i == 3 ? 1.f : std::min(src[3], 1 - dst[3]);
            case 13: return fixed[i];
            case 14: return 1 - fixed[i];
            case 19: return fixed[3];
            default: return 1 - fixed[3];
          }
        };
        auto share = [&](unsigned f) { return limited ? std::min(weight(f), 1.f) : weight(f); };
        const float a = src[i] * share(w >> at & 31), c = dst[i] * share(w >> (at + 8) & 31);
        switch (w >> (at + 5) & 7) {
          case 0: out[i] = a + c; break;
          case 1: out[i] = a - c; break;
          case 2: out[i] = std::min(a, c); break;
          case 3: out[i] = std::max(a, c); break;
          default: out[i] = c - a; break;
        }
      }
    }
    if (t.srgb) for (unsigned i = 0; i < 3; ++i) out[i] = color::to_srgb(std::clamp(out[i], 0.f, 1.f));
    const uint64_t bits = color::channel_bits(t.format, channels);
    return (color::pack(t.format, out, t.sign) & bits) | (old & ~bits);
  }

  bool link() {
    const auto& s = packet_.draw.shaders;
    const auto* v = ppc::span(s[0].descriptor, 0x134, false);
    const auto* p = ppc::span(s[1].descriptor, 0xE8, false);
    if (!v || !p) return fail("invalid shader descriptor");
    inputs_ = guest(p + 0x10);
    const unsigned outputs = guest(v + 0x0C);
    if (inputs_ > semantic_.size() || outputs > 10 || (guest(p + 0x08) & 0x78100) || (guest(p + 0x0C) & 0x1000101))
      return fail("unsupported pixel input configuration");
    for (unsigned i = 0; i < inputs_; ++i) {
      const uint32_t input = guest(p + 0x14 + i * 4);
      // Bit 10: flat. Bit 11: centroid, the same as the center with one sample. Bit 12: no perspective.
      if (input & ~0x1FFFu) return fail("unsupported interpolation mode");
      how_[i] = input >> 10 & 1 ? 1 : input >> 12 & 1 ? 2 : 0;
      if (how_[i] == 1 && !Primitives::flat(packet_.draw.shape)) return fail("flat color of four corners or more");
      bool matched = false;
      for (unsigned j = 0; j < std::min(16u, outputs * 4); ++j) {
        const uint32_t sem = (guest(v + 0x10 + (j / 4) * 4) >> ((j & 3) * 8)) & 255;
        if ((input & 255) == sem) { semantic_[i] = j; matched = true; break; }
      }
      if (!matched) return fail("unmatched pixel semantic");
    }
    return true;
  }
  // How far inside the near limit, the far limit or the half space before the eye. Below zero it is outside.
  float within(const Vertex& v, unsigned side) const {
    const auto& p = v.out.position;
    return side == 0 ? (packet_.bindings.clip >> 19 & 1 ? p[2] : p[2] + p[3]) : side == 1 ? p[3] - p[2] : p[3] - 1e-6f;
  }
  static Vertex between(const Vertex& a, const Vertex& b, float t) {
    Vertex made{};
    auto mix = [&](Vec& r, const Vec& x, const Vec& y) { for (unsigned k = 0; k < 4; ++k) r[k] = x[k] + (y[k] - x[k]) * t; };
    mix(made.out.position, a.out.position, b.out.position);
    for (unsigned k = 0; k < made.out.parameters.size(); ++k) mix(made.out.parameters[k], a.out.parameters[k], b.out.parameters[k]);
    return made;
  }
  // Points are squares around their place, and drawn when that place is visible.
  bool point(const Vertex& from) {
    const uint32_t control = packet_.bindings.clip;
    const auto& p = from.out.position;
    first_ = &from.out; thin_ = true;
    if (within(from, 2) < 0 || (!(control >> 26 & 1) && within(from, 0) < 0) || (!(control >> 27 & 1) && within(from, 1) < 0) || std::abs(p[0]) > p[3] || std::abs(p[1]) > p[3]) return true;
    Vertex v = from;
    if (!project(v)) return false;
    std::array<Vertex, 4> c{v, v, v, v};
    for (unsigned i = 0; i < 4; ++i) { c[i].x += i & 1 ? size_ / 2 : -size_ / 2; c[i].y += i & 2 ? tall_ / 2 : -tall_ / 2; }
    return side(c[0], c[1], c[2]) && side(c[2], c[1], c[3]);
  }
  // Lines are as wide as they should be up and down, or to the sides when they are steep. Which pixels they have is in lines.h.
  // What is between the ends comes from a triangle along the line, and goes on as evenly where a pixel's centre is past an end.
  bool line(const Vertex& from, const Vertex& to) {
    const uint32_t control = packet_.bindings.clip;
    first_ = &from.out; thin_ = true;
    Vertex a = from, b = to;
    for (unsigned at = 0; at < 3; ++at) {
      if ((at == 0 && (control >> 26 & 1)) || (at == 1 && (control >> 27 & 1))) continue;
      const float d0 = within(a, at), d1 = within(b, at);
      if (d0 < 0 && d1 < 0) return true;
      if (d0 < 0) a = between(b, a, d1 / (d1 - d0)); else if (d1 < 0) b = between(a, b, d0 / (d0 - d1));
    }
    if (!project(a) || !project(b)) return false;
    // The register reference has the offset's formula for polygons, and not which slope a line counts with
    if (moves(packet_.bindings) && kind_ && a.z != b.z && (packet_.bindings.polygon_offset[0] & 0x7FFFFFFF)) return fail("polygon offset by the slope of a line");
    const bool steep = std::abs(b.y - a.y) > std::abs(b.x - a.x);
    std::array<Vertex, 3> c{a, a, b};
    for (unsigned i = 0; i < 3; ++i) (steep ? c[i].x : c[i].y) += i & 1 ? size_ / 2 : -size_ / 2;
    const lines::Line path{a.x, a.y, b.x, b.y};
    path_ = &path;
    const bool ok = side(c[0], c[1], c[2]);
    path_ = nullptr;
    return ok;
  }
  // Three corners of a rectangle along the screen, and the chip finds the fourth: the one across from the corner that the
  // other two have a side with, whichever of the three that is. What is in it goes on evenly. See tests/gfx/draw_bridge.md.
  // The chip does not cut rectangles, so nothing here may need that.
  bool rectangle(const Vertex& p, const Vertex& q, const Vertex& r) {
    const auto& b = packet_.bindings;
    first_ = &p.out; thin_ = true;
    if (b.polygon & 3) return fail("a rectangle while a side is not drawn");
    std::array<Vertex, 3> v{p, q, r};
    for (auto& c : v) {
      const auto &at = c.out.position, &one = p.out.position;
      if (at[2] != one[2] || at[3] != one[3]) return fail("a rectangle that is not flat to the screen");
      if (within(c, 2) < 0 || (!(b.clip >> 26 & 1) && within(c, 0) < 0) || (!(b.clip >> 27 & 1) && within(c, 1) < 0)) return fail("a rectangle past the depth limits");
      if (!project(c)) return false;
      if (std::abs(c.x) > 32768 || std::abs(c.y) > 32768) return fail("outside raster guard band");
    }
    auto level = [](double s, double t) { return std::abs(s - t) < 1. / 512; };      // half of the chip's own steps
    for (unsigned i = 0; i < 3; ++i) {
      const Vertex &m = v[i], &s = v[(i + 1) % 3], &t = v[(i + 2) % 3];
      const bool along = level(s.y, m.y) && level(t.x, m.x);
      if (!along && !(level(s.x, m.x) && level(t.y, m.y))) continue;
      const Vertex &wide = along ? s : t, &high = along ? t : s;
      Vertex last = m;
      last.x = wide.x; last.y = high.y;
      for (unsigned j = 0; j < last.out.parameters.size(); ++j) for (unsigned k = 0; k < 4; ++k) last.out.parameters[j][k] = wide.out.parameters[j][k] + high.out.parameters[j][k] - m.out.parameters[j][k];
      if (!corners_) return side(m, wide, high) && side(high, wide, last);
      if (m.x == wide.x || m.y == high.y) return true;
      // For a card: from the left to the right and down, so that it sees the front as well
      const Vertex* c[4]{&m, &wide, &high, &last};
      if (wide.x < m.x) { std::swap(c[0], c[1]); std::swap(c[2], c[3]); }
      if (high.y < m.y) { std::swap(c[0], c[2]); std::swap(c[1], c[3]); }
      const float z = float(std::clamp(m.z + moved(m, wide, high, 1, true), 0., 1.));
      for (const unsigned k : {0u, 2u, 1u, 1u, 2u, 3u}) {
        for (const double at : {c[k]->x * 2 / side_ - 1, c[k]->y * 2 / side_ - 1, double(z), 1.}) corners_->push_back(float(at));
        for (unsigned n = 0; n < inputs_; ++n) for (const float f : c[k]->out.parameters[semantic_[n]]) corners_->push_back(f);
      }
      return true;
    }
    return fail("a rectangle that does not lie along the screen");
  }
  // Half of a point or of a rectangle, or a line. They have no back.
  bool side(const Vertex& a, const Vertex& b, const Vertex& c) {
    const double area = edge(a, b, c.x, c.y);
    return area == 0 || (area > 0 ? fill(a, b, c, area, true) : fill(a, c, b, -area, true));
  }
  // Cut one triangle to the visible depths, then draw what is left as a fan. Corners where an edge meets the limit
  // are always worked out from the inside end, so two triangles that share the edge agree on them.
  bool clip(const Vertex& a, const Vertex& b, const Vertex& c) {
    const uint32_t control = packet_.bindings.clip;
    first_ = &a.out; thin_ = false;
    std::array<Vertex, 8> shape{a, b, c}, cut;
    unsigned corners = 3;
    for (unsigned side = 0; side < 3; ++side) {
      if ((side == 0 && (control >> 26 & 1)) || (side == 1 && (control >> 27 & 1))) continue;
      auto inside_by = [&](const Vertex& v) { return within(v, side); };
      unsigned n = 0;
      for (unsigned i = 0; i < corners; ++i) {
        const Vertex &from = shape[i], &to = shape[(i + 1) % corners];
        const float d0 = inside_by(from), d1 = inside_by(to);
        if (d0 >= 0) cut[n++] = from;
        if ((d0 >= 0) == (d1 >= 0)) continue;
        const Vertex &in = d0 >= 0 ? from : to, &out = d0 >= 0 ? to : from;
        const float in_by = std::max(d0, d1), t = in_by / (in_by - std::min(d0, d1));
        cut[n++] = between(in, out, t);
      }
      std::swap(shape, cut);
      corners = n;
      if (corners < 3) return true;
    }
    for (unsigned i = 0; i < corners; ++i) if (!project(shape[i])) return false;
    for (unsigned i = 1; i + 1 < corners; ++i) {
      if (!triangle(shape[0], shape[i], shape[i + 1])) return false;
      if (probe_ && fragments) return true;
    }
    return true;
  }
  bool project(Vertex& v) {
    const auto& c = v.out.position;
    if (c[3] <= 0) return fail("corner at the eye");
    v.inv_w = 1.0 / c[3];
    v.x = c[0] * v.inv_w * viewport_[0] + viewport_[1];
    v.y = c[1] * v.inv_w * viewport_[2] + viewport_[3];
    v.z = c[2] * v.inv_w * range_[0] + range_[1];
    // Points are in the picture, and of lines only the part near it is looked at.
    if (!thin_ && (std::abs(v.x) > 32768 || std::abs(v.y) > 32768)) return fail("outside raster guard band");
    return true;
  }
  // How much further away all of a triangle counts, so that marks on a wall can be drawn over it. PA_SU_POLY_OFFSET: slopes
  // in sixteenths of a pixel, constants in steps of the depth buffer. A float's steps depend on the farthest corner.
  double moved(const Vertex& a, const Vertex& b, const Vertex& c, double area, bool front) const {
    const auto& s = packet_.bindings;
    if (!(s.polygon >> (thin_ ? 13 : front ? 11 : 12) & 1) || !kind_ || !(s.depth_control & 2)) return 0;
    auto number = [&](unsigned k) { return double(std::bit_cast<float>(s.polygon_offset[k])); };
    const double across = ((b.z - a.z) * (c.y - a.y) - (c.z - a.z) * (b.y - a.y)) / area, down = ((c.z - a.z) * (b.x - a.x) - (b.z - a.z) * (c.x - a.x)) / area;
    const unsigned kind = kind_;
    int e = 0;
    std::frexp(std::max({std::abs(a.z), std::abs(b.z), std::abs(c.z)}), &e);
    const double step = std::ldexp(1., kind == 1 ? -16 : kind < 6 ? -24 : e - 1 - 23), limit = number(4);
    const double by = number(front ? 0 : 2) / 16 * std::max(std::abs(across), std::abs(down)) + number(front ? 1 : 3) * step;
    return limit > 0 ? std::min(by, limit) : limit < 0 ? std::max(by, limit) : by;
  }
  static double edge(const Vertex& a, const Vertex& b, double x, double y) {
    return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
  }
  static bool inside(double e, const Vertex& a, const Vertex& b) {
    return e > 0 || (e == 0 && (b.y < a.y || (b.y == a.y && b.x > a.x)));
  }
  bool triangle(const Vertex& a, const Vertex& b, const Vertex& c) {
    // With y going down, a positive area is clockwise on the screen. Front is counterclockwise unless bit 2 is set.
    const double area = edge(a, b, c.x, c.y);
    if (area == 0) return true;
    const uint32_t polygon = packet_.bindings.polygon;
    const bool front = (area > 0) == ((polygon >> 2 & 1) != 0);
    if (!probe_ && (polygon >> (front ? 0 : 1) & 1)) return true;
    return area > 0 ? fill(a, b, c, area, front) : fill(a, c, b, -area, front);
  }
  bool fill(const Vertex& a, const Vertex& b, const Vertex& c, double area, bool front) {
    const double more = path_ ? size_ : 0;                           // the corner of a line that its triangle leaves out
    if (left_ >= right_ || top_ >= bottom_) return true;
    auto limited = [](double v, int low, int high) { return int(std::clamp(v, double(low), double(high))); };
    const int x0 = limited(std::floor(std::min({a.x, b.x, c.x}) - more), left_, right_), x1 = limited(std::ceil(std::max({a.x, b.x, c.x}) + more), left_, right_);
    const int y0 = limited(std::floor(std::min({a.y, b.y, c.y}) - more), top_, bottom_), y1 = limited(std::ceil(std::max({a.y, b.y, c.y}) + more), top_, bottom_);
    if (x0 >= x1 || y0 >= y1) return true;
    auto spend = [&](unsigned candidates) { if (candidates > budget_) return fail("draw exceeded fragment budget"); budget_ -= candidates; return true; };
    if (!path_ && !spend((x1 - x0) * (y1 - y0))) return false;
    std::array<Vec, 16> inputs;
    inputs.fill(unbound);
    const double nearer = moved(a, b, c, area, front);
    double ea = 0, eb = 0, ec = 0;
    auto place = [&](int x, int y) {
      ea = edge(b, c, x + .5, y + .5); eb = edge(c, a, x + .5, y + .5); ec = edge(a, b, x + .5, y + .5);
    };
    auto interpolate = [&] {
      const double wa = ea * a.inv_w, wb = eb * b.inv_w, wc = ec * c.inv_w;
      for (unsigned i = 0; i < inputs_; ++i) {
        const unsigned j = semantic_[i];
        for (unsigned k = 0; k < 4; ++k) {
          if (how_[i] == 1) inputs[i][k] = first_->parameters[j][k];
          else if (how_[i] == 2) inputs[i][k] = (float)((ea * a.out.parameters[j][k] + eb * b.out.parameters[j][k] +
                                                        ec * c.out.parameters[j][k]) / area);
          else inputs[i][k] = (float)((wa * a.out.parameters[j][k] + wb * b.out.parameters[j][k] +
                                  wc * c.out.parameters[j][k]) / (wa + wb + wc));
        }
      }
    };
    // Where a line can have pixels in this row
    auto row = [&](int y, int& from, int& to) {
      from = x0; to = x1;
      if (path_->ay != path_->by) {
        const double slope = (path_->bx - path_->ax) / (path_->by - path_->ay), at = path_->ax + (y + .5 - path_->ay) * slope, reach = size_ / 2 * std::max(1., std::abs(slope)) + 2;
        from = limited(at - reach, x0, x1); to = limited(at + reach, x0, x1);
      }
      return spend(to - from);
    };
    int from = x0, to = x1;
    for (int y = y0; y < y1; ++y) if (path_ && !row(y, from, to)) return false; else for (int x = from; x < to; ++x) {
      if (probe_ && !probe_budget_--) return fail("fragment search limit");
      place(x, y);
      if (path_ ? !lines::covers(*path_, size_, x, y) : !inside(ea, b, c) || !inside(eb, c, a) || !inside(ec, a, b)) continue;
      if (corners_) {
        const float z = float(std::clamp((ea * a.z + eb * b.z + ec * c.z) / area + nearer, 0., 1.));
        interpolate();
        const auto here = inputs;
        place(x ^ 1, y); interpolate();
        const auto beside = inputs;
        place(x, y ^ 1); interpolate();
        // The centre is halfway from the first corner to the middle of the other two, and what goes into the program is
        // right there and in the other pixels of its block, as for the size of a texel. Steeper slopes are only met past
        // the end of a line near the eye. They would cost the value itself its digits.
        for (const auto& [right, down] : {std::pair{-.375, -.375}, std::pair{-.375, 1.125}, std::pair{1.125, -.375}}) {
          for (const double v : {(x + .5 + right) * 2 / side_ - 1, (y + .5 + down) * 2 / side_ - 1, double(z), 1.}) corners_->push_back(float(v));
          for (unsigned i = 0; i < inputs_; ++i) for (unsigned k = 0; k < 4; ++k) {
            const float v = here[i][k];
            auto slope = [&](const Vec& next, int at) { const double s = double(next[k]) - v, most = 1024 * std::max(1.f, std::abs(v)); return std::isfinite(s) ? std::clamp(at & 1 ? -s : s, -most, most) : 0.; };
            corners_->push_back(how_[i] == 1 || !std::isfinite(v) ? v : float(v + slope(beside[i], x) * right + slope(inputs[i], y) * down));
          }
        }
        continue;
      }
      Vec color;
      pixel_.beside = pixel_.below = nullptr;
      if (pixel_.wants_neighbours) {
        // Pixels are shaded in blocks of two by two. The other two give the size of a texel here.
        place(x ^ 1, y); interpolate();
        if (!pixel_.pixel(inputs, color, 0)) return fail(pixel_.fault);
        beside_ = pixel_.coordinates;
        place(x, y ^ 1); interpolate();
        if (!pixel_.pixel(inputs, color, 0)) return fail(pixel_.fault);
        below_ = pixel_.coordinates;
        place(x, y);
        pixel_.beside = &beside_; pixel_.below = &below_;
        pixel_.across = x & 1 ? -1.f : 1.f; pixel_.down = y & 1 ? -1.f : 1.f;
      }
      interpolate();
      // Alpha test looks at the first color even when only depth is written.
      const auto& state = packet_.bindings;
      const bool tests_alpha = state.alpha_test & 8;
      const bool copies = state.color_control & 2;                    // the first color goes to every target
      const unsigned wanted = probe_ || copies || tests_alpha ? (copies ? 1u : writes_ | 1u) : writes_;
      const bool knew = pixel_.wants_neighbours;
      if (!pixel_.pixel(inputs, color, wanted)) return fail(pixel_.fault);
      if (!knew && pixel_.wants_neighbours) { --x; continue; }        // found out just now: this pixel again
      if (probe_) { ++fragments; return true; }
      if (pixel_.killed) continue;
      if (tests_alpha && !(pixel_.exported & 1)) return fail("alpha test without a color");
      if (tests_alpha && !passes(state.alpha_test & 7, pixel_.colors[0][3], std::bit_cast<float>(state.alpha_reference))) continue;
      if (pixel_.own_depth && !std::isfinite(*pixel_.own_depth)) return fail("pixel depth that is no number");
      if (!visible(unsigned(x), unsigned(y), pixel_.own_depth ? double(*pixel_.own_depth) : (ea * a.z + eb * b.z + ec * c.z) / area + nearer, front)) continue;
      // A target that the program has no color for keeps what it has (CB_SHADER_MASK)
      for (unsigned i = 0; i < 8; ++i) if ((writes_ >> i & 1) && (pixel_.exported >> (copies ? 0 : i) & 1)) {
        auto& old = (*targets_.color[i].pixels)[size_t(y) * targets_.color[i].pitch + unsigned(x)];
        old = merged(i, old, pixel_.colors[copies ? 0 : i]);
      }
      ++fragments;
    }
    return true;
  }
};
}  // namespace gfx::latte
