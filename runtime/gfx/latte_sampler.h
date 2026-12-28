// Texture sampling with mipmaps: flat ones, cubes, several slices and three dimensions. A view we do not handle is refused. It never falls back to a constant color, nor to
// guest bytes that the chip has drawn over since.
//
// Anisotropic filters are sampled as ordinary ones, and `approximate` says so.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "aperture.h"
#include "color_format.h"
#include "draw_packet.h"
#include "gpu_memory.h"
#include <cmath>
#include <cstdio>

namespace gfx { class VulkanDraw; }
namespace gfx::latte {
// What surface.h works out for the levels 0 to `last` of a texture. A frame asks a thousand times for the same few sizes.
struct Levels {
  std::array<surface::Level, 14> level;
  surface::Layout all{};                         // empty when there is only one level
  static const Levels& of(const surface::Shape& s, uint32_t last, uint32_t swizzle) {
    struct Entry { std::array<uint32_t, 11> key{}; Levels value; };
    static thread_local std::array<Entry, 64> known;
    const std::array<uint32_t, 11> key{s.dim, s.width, s.height, s.depth, s.format, s.aa, s.mode, uint32_t(s.for_depth) | uint32_t(s.for_screen) << 1, last, swizzle, 1};
    uint32_t h = 0;
    for (const uint32_t v : key) h = (h ^ v) * 0x9E3779B1u, h ^= h >> 15;
    auto& e = known[h & 63];
    if (e.key == key) return e.value;
    e.value = {};
    for (uint32_t i = 0; i <= last && i < e.value.level.size(); ++i) e.value.level[i] = surface::level(s, i);
    if (last) e.value.all = surface::layout(s, last + 1, 0, swizzle);
    e.key = key;
    return e.value;
  }
};
class Sampler {
  friend class gfx::VulkanDraw;
public:
  using Pixel = std::array<float, 4>;
  // Memory whose newest contents are in the renderer. A texture that is exactly that surface reads the pixels directly.
  // Written: the same contents are in the chip's memory too, so any other view can read them there.
  struct Picture { const uint64_t* pixels; uint32_t base, pitch, rows, format, mode; uint64_t id = 0; bool deep = false; };
  struct Range { uint32_t address, bytes; const Picture* picture = nullptr; bool written = false; };
  using Targets = std::array<Range, 32>;

  bool approximate = false;
  bool later = false;                            // do not read any bytes until fetch
  const char* fault = "unsupported texture or sampler";
  // Whether the size on the screen matters: more than one level, or two different filters.
  bool wants_lod() const { return count_ > 1 ? mips_ != 0 || mag_ != min_ : mag_ != min_; }
  unsigned width() const { return levels_[0].width; }
  unsigned height() const { return levels_[0].height; }
  unsigned depth() const { return kind_ == VOLUME ? levels_[0].planes : 1; }
  // STACK: flat pictures behind one another. A number chooses one of them, and nothing is mixed between two.
  enum Kind { FLAT, CUBE, STACK, VOLUME };
  static Kind kind_of(const std::array<uint32_t, 7>& t) { return std::array{FLAT, FLAT, VOLUME, CUBE, STACK, STACK, FLAT, STACK}[t[0] & 7]; }
  // One row of texels: the second coordinate says nothing.
  static bool is_line(const std::array<uint32_t, 7>& t) { return (t[0] & 7) == surface::D1 || (t[0] & 7) == surface::D1_ARRAY; }
  // The filter mixes texels of one slice, but not two slices.
  static bool one_slice(const std::array<uint32_t, 3>& filter) { return (filter[0] >> 15 & 3) == 1 && (filter[0] >> 9 & 3) == 1 && (filter[0] >> 12 & 3) == 1; }
  Kind kind() const { return kind_; }
  bool cube() const { return kind_ == CUBE; }
  bool line() const { return line_; }
  bool ready() const { return count_; }
  unsigned sampler() const { return sampler_; }
  // For a vertex program, which has no pixels beside it: whether a sample whose level comes from the screen could take
  // another one than the first. Without slopes the level is 0 or below everything, and both end at the same one unless
  // something above 0 is added. See tests/gfx/draw_bridge.md.
  bool needs_screen(float added) const { return wants_lod() && !(added + bias_ <= 0); }
  bool exchanged() const { return channels_[0] != 0; }    // the game's first channel is not the first one stored
  std::array<float, 2> shift{};                  // texels of whichever level is read, added to where it is read
  // One texel by its number, as the game sees it.
  bool load(uint32_t x, uint32_t y, uint32_t z, uint32_t index, Pixel& out) const {
    if (line_) y = 0;
    if (index >= count_ || x >= levels_[index].width || y >= levels_[index].height) return false;
    const auto& l = levels_[index];
    if (kind_ == STACK) { if (z > last_ - first_) return false; z += first_ - l.from; }
    else if (kind_ == VOLUME) { if (z >= l.planes) return false; }
    else z = 0;
    return texel(l, plane(l, z), int(x), int(y), out, nullptr);
  }
  // False: the view leaves slices out, and which number the chip gives then is not known.
  bool size(uint32_t index, std::array<uint32_t, 4>& out) const {
    index = std::min(index, count_ - 1);
    out = {levels_[index].width, levels_[index].height, kind_ == VOLUME ? levels_[index].planes : kind_ == STACK ? last_ + 1 : 1, count_};
    return kind_ != STACK || (!first_ && last_ + 1 == slices_);
  }
  static bool is_cube(const std::array<uint32_t, 7>& t) { return (t[0] & 7) == surface::CUBE; }

  bool prepare(const DrawPacket::Stage& s, unsigned image, unsigned sampler, const Targets& targets, const GpuMemory* memory = nullptr) {
    if (image >= s.textures.size() || sampler >= s.samplers.size() || !s.sampler_set[sampler]) return refuse("sampler never set");
    if (count_) return sampler_ == sampler || refuse("one texture with two samplers");
    const auto& t = s.textures[image];
    const auto& filter = s.samplers[sampler];
    format_ = t[1] >> 26;
    const bool compressed = surface::compressed(format_), deep = t[0] & 128;
    kind_ = kind_of(t); line_ = is_line(t);
    const unsigned dim = t[0] & 7, slices = 1 + (t[1] >> 13 & 0x1FFF);
    const unsigned block = compressed ? 4 : 1, width = 1 + (t[0] >> 19), height = line_ ? 1 : 1 + (t[1] & 8191), mode = t[0] >> 3 & 15;
    const unsigned pitch = (1 + (t[0] >> 8 & 2047)) * 8 / block;
    if (dim > surface::D2_ARRAY) return refuse(dim == 6 ? "a texture with several samples" : "a texture with several samples and slices");
    if ((kind_ == FLAT || kind_ == CUBE) && slices != 1) return refuse(kind_ == CUBE ? "a cube with several cubes" : "a flat texture with several slices");
    first_ = t[5] >> 4 & 0x1FFF; last_ = t[5] >> 17 & 0x1FFF; slices_ = slices;
    const unsigned kind = t[4] >> 8 & 3, signs = t[4] & 255;
    if (kind != (color::is_float(format_) || format_ == color::D32FS8 ? 2u : 0u) && !(kind == 2 && format_ == color::D24S8)) return refuse("integer texture");
    packed_ = kind == 2 && format_ == color::D24S8;
    // A float says itself whether it has a sign.
    sign_ = signs && !color::is_float(format_) && format_ != color::D24S8 && format_ != color::D32FS8;
    if (sign_ && (signs != 0x55 || !(color::can_sign(format_) || format_ == 0x34 || format_ == 0x35))) return refuse("signed texture of this format");
    if (t[4] >> 12 & 3) return refuse("texture byte order");
    if (kind_ == STACK ? first_ > last_ || last_ >= slices : first_ || (kind_ != VOLUME && last_ > (cube() ? 5u : 0u))) return refuse("texture slices that are not there");
    if (!compressed && !color::bytes(format_) && !color::only_read(format_)) return refuse(unsupported_format(format_));
    srgb_ = t[4] >> 11 & 1;
    if (srgb_ && format_ != color::RGBA8 && (format_ < 0x31 || format_ > 0x33)) return refuse("sRGB for this format");
    if (deep && format_ != color::R16 && format_ != color::R32F && format_ != color::D24S8 && format_ != color::D32FS8) return refuse("depth layout for this format");
    const unsigned first = t[4] >> 28, last = std::max(t[5] & 15, first);
    if (last > 13) return refuse("too many mipmaps");
    const surface::Shape shape{dim, width, height, cube() ? 6 : slices, format_, 0, mode, deep, false};
    // GX2 mixes bank and pipe bits into the address of a macro-tiled image. See texture() in os/gx2.cpp.
    const bool macro = last && surface::macro_tiled(Levels::of(shape, last, 0).level[1].mode);
    const auto& levels = Levels::of(shape, last, macro ? t[3] & 0x700 : 0);
    const auto& top = levels.level[0];
    if (top.pitch != pitch || top.pitch * block < width || top.height * block < height || top.mode != mode) return refuse("texture layout");
    const auto& all = levels.all;
    for (unsigned mip = first; mip <= last; ++mip) {
      auto& to = levels_[mip - first];
      const auto& l = levels.level[mip];
      const bool tiled = surface::macro_tiled(l.mode);
      const uint32_t given = mip ? t[3] : t[2], origin = mip ? (macro ? given & ~2047u : given) : (tiled ? given & ~2047u : given);
      const uint32_t base = origin + (mip > 1 ? all.offsets[mip - 1] : 0);
      to.width = std::max(width >> mip, 1u); to.height = std::max(height >> mip, 1u);
      to.slice = {l.pitch, l.height, l.bits / 8, l.mode, 0, tiled ? given >> 8 & 7 : 0, deep ? 1u : 0u, 0};
      if (!base || !to.slice.valid(false)) return refuse("texture layout");
      // The slices from the first one somebody may read, four together when their tiles are thick. The same in all levels:
      // the small ones may have thin tiles.
      to.from = kind_ == STACK ? first_ & ~(aperture::Slice{top.pitch, top.height, 4, top.mode, 0, 0, 0, 0}.thickness() - 1) : 0;
      to.planes = kind_ == STACK ? last_ + 1 - to.from : cube() ? 6 : std::max(slices >> mip, 1u);
      const uint64_t before = to.from * to.slice.size(), needed = to.whole();
      if (needed > 128 * 1024 * 1024 || base + before + needed > UINT32_MAX) return refuse("texture layout");
      const uint32_t size = (uint32_t)needed;
      to.owned = nullptr; to.id = 0; to.bytes = nullptr; to.at = base + (uint32_t)before;
      for (const auto& span : targets) {
        if (!span.bytes || uint64_t(to.at) >= uint64_t(span.address) + span.bytes || uint64_t(span.address) >= uint64_t(to.at) + size) continue;
        const auto* p = span.picture;
        if (p && !mip && dim == surface::D2 && p->base == given && p->pitch == l.pitch && p->rows == l.height && p->format == format_ && p->mode == l.mode && p->deep == deep)
          { to.owned = p->pixels; to.id = p->id; }
        else if (!span.written) return refuse("texture overlaps a target being drawn");
      }
      if (!to.id && !to.owned && !later && !(to.bytes = chip_bytes(memory, to.at, size, to.copy))) return refuse("texture bytes not available");
    }
    for (unsigned i = 0; i < 4; ++i) {
      channels_[i] = t[4] >> (16 + 3 * i) & 7;
      if (channels_[i] > 5) return refuse("texture channel choice");
    }
    wrap_x_ = filter[0] & 7; wrap_y_ = filter[0] >> 3 & 7; wrap_z_ = kind_ == VOLUME ? filter[0] >> 6 & 7 : 2;
    border_ = filter[0] >> 22 & 3;
    between_ = filter[0] >> 15 & 3;
    if (kind_ == VOLUME && between_ == 3) return refuse("filter between slices");
    for (unsigned w : {wrap_x_, line_ ? 2u : wrap_y_, wrap_z_}) if (w == 4 || w == 5 || w == 7 || (w == 6 && border_ == 3)) return refuse("texture edge mode");
    const unsigned mag = filter[0] >> 9 & 7, min = filter[0] >> 12 & 7;
    if ((mag & 3) > 1 || (min & 3) > 1) return refuse("bicubic filter");
    mag_ = mag & 3; min_ = min & 3;
    approximate = (mag | min) & 4 || filter[0] >> 19 & 7;
    ratio_ = filter[0] >> 19 & 7;
    mips_ = filter[0] >> 17 & 3;
    if (mips_ == 3) return refuse("mipmap filter");
    compare_ = filter[0] >> 26 & 7;
    lowest_ = float(filter[1] & 1023) / 64; highest_ = float(filter[1] >> 10 & 1023) / 64;
    bias_ = float(int32_t(filter[1]) >> 20) / 64;
    sampler_ = sampler;
    count_ = last - first + 1;
    return true;
  }
  // The bytes of one level, after prepare with `later`.
  bool fetch(unsigned index, const GpuMemory* memory) {
    auto& l = levels_[index];
    if (!l.bytes && !(l.bytes = chip_bytes(memory, l.at, (uint32_t)l.whole(), l.copy))) return refuse("texture bytes not available");
    return true;
  }
  // One texel before the channels are put in the order the game asks for, and before sRGB.
  bool raw(unsigned index, unsigned slice, unsigned x, unsigned y, Pixel& out) const {
    float values[6];
    if (!stored(levels_[index], plane(levels_[index], slice), int(x), int(y), values)) return false;
    std::copy_n(values, 4, out.begin());
    return true;
  }
  // FETCH4: the first channel stored in each of the four texels a filter mixes, whatever the sampler's filter. They come in
  // the chip's own order: right of the first one, below it, across, the first one itself. x, y: in texels of the first level.
  // The chip keeps eight bits of the fraction and rounds, so the last 1/512 before a texel belongs to that texel already.
  // Sources: tests/gfx/draw_bridge.md.
  static constexpr float four_from = 1.f / 512 - .5f;
  static constexpr int four_at[4][2] = {{1, 0}, {0, 1}, {1, 1}, {0, 0}};
  bool four(float x, float y, float third, Pixel& result) const {
    if (!count_ || line_ || (kind_ != FLAT && kind_ != STACK) || !std::isfinite(third)) return false;
    if (!std::isfinite(x) || !std::isfinite(y) || std::abs(x) > 1 << 22 || std::abs(y) > 1 << 22) return false;
    const auto& l = levels_[0];
    const auto layout = plane(l, kind_ == STACK ? stacked(third) - l.from : 0);
    const int i = int(std::floor(x + (shift[0] + four_from))), j = int(std::floor(y + (shift[1] + four_from)));
    for (unsigned k = 0; k < 4; ++k) if (!first_of(l, layout, i + four_at[k][0], j + four_at[k][1], result[k])) return false;
    return true;
  }
  // lod: 0 when one texel of the first level covers one pixel. reference: depth to compare with, or null.
  // Cube: u and v go from 1 to 2 across a face, the way shaders make them from the CUBE instruction.
  // third: the side of a cube, the number of a slice, or the place from the first slice to the last.
  bool sample(float u, float v, float lod, Pixel& result, const float* reference = nullptr, float third = 0) const {
    if (line_) v = .5f;
    if (kind_ != FLAT && !std::isfinite(third)) return false;
    if (cube()) {
      if (!(third >= 0 && third < 5.5f) || !std::isfinite(u) || !std::isfinite(v)) return false;
      chosen_ = unsigned(third + .5f); u -= 1; v -= 1;
    } else if (kind_ == STACK) chosen_ = stacked(third);
    else if (kind_ == VOLUME && std::abs(third) > 32768) return false;
    third_ = third;
    if (!count_ || !std::isfinite(u) || !std::isfinite(v) || std::abs(u) > 32768 || std::abs(v) > 32768) return false;
    lod = std::clamp(lod + bias_, lowest_, std::max(lowest_, highest_));
    const bool linear = lod <= 0 ? mag_ : min_;
    const float most = float(count_ - 1), at = mips_ ? std::clamp(lod, 0.f, most) : 0.f;
    if (mips_ != 2) return level(unsigned(at + .5f), linear, u, v, result, reference);
    const unsigned lower = unsigned(at);
    if (!level(lower, linear, u, v, result, reference)) return false;
    const float part = at - float(lower);
    if (part == 0) return true;
    Pixel next;
    if (!level(lower + 1, linear, u, v, next, reference)) return false;
    for (unsigned k = 0; k < 4; ++k) result[k] += (next[k] - result[k]) * part;
    return true;
  }

private:
  struct Level {
    unsigned width = 0, height = 0;
    aperture::Slice slice{};
    const uint8_t* bytes = nullptr;
    uint32_t at = 0;                             // guest address
    unsigned from = 0, planes = 1;               // the first slice in the bytes and how many there are
    uint64_t whole() const { const unsigned t = slice.thickness(); return uint64_t(planes + t - 1) / t * t * slice.size(); }
    const uint64_t* owned = nullptr;            // the renderer's pixels for exactly this surface
    uint64_t id = 0;                             // and the surface's number
    std::vector<uint8_t> copy;
  };
  std::array<Level, 14> levels_;
  std::array<unsigned, 4> channels_{};
  Kind kind_ = FLAT;
  bool line_ = false;
  unsigned first_ = 0, last_ = 0, slices_ = 1, wrap_z_ = 2, between_ = 0;   // between_: how slices are mixed. 0: like the texels in them
  mutable unsigned chosen_ = 0;                  // slice of a stack or side of a cube
  mutable float third_ = 0;
  mutable uint64_t start_ = 0;                   // of the slice that plane() was asked for last, in the bytes
  unsigned count_ = 0, format_ = 0, sampler_ = 0, wrap_x_ = 0, wrap_y_ = 0, border_ = 0, mag_ = 0, min_ = 0, mips_ = 0, compare_ = 0, ratio_ = 0;
  float lowest_ = 0, highest_ = 0, bias_ = 0;
  bool srgb_ = false, sign_ = false, packed_ = false;
  bool refuse(const char* why) { fault = why; return false; }
  // Names the format, so a report says what to write next. The text outlives every sampler.
  static const char* unsupported_format(unsigned format) {
    static const auto names = [] {
      std::array<std::array<char, 40>, 64> t{};
      for (unsigned i = 0; i < 64; ++i) std::snprintf(t[i].data(), t[i].size(), "unsupported texture format %u", i);
      return t;
    }();
    return names[format & 63].data();
  }

  unsigned stacked(float third) const { return first_ + unsigned(std::clamp(std::nearbyint(third), 0.f, float(last_ - first_))); }
  // Which texel, or -1 for the border.
  static int coordinate(int i, int extent, unsigned mode) {
    switch (mode) {
      case 0: return ((i % extent) + extent) % extent;
      case 1: { const int j = ((i % (2 * extent)) + 2 * extent) % (2 * extent); return j < extent ? j : 2 * extent - 1 - j; }
      case 3: return std::min(i < 0 ? -1 - i : i, extent - 1);
      case 6: return i < 0 || i >= extent ? -1 : i;
      default: return std::clamp(i, 0, extent - 1);
    }
  }
  // Where the texels of one slice are. number: counted from the first one in the bytes.
  aperture::Addressing plane(const Level& l, unsigned number) const {
    auto slice = l.slice;
    const unsigned t = slice.thickness();
    slice.layer = l.from + number;
    start_ = uint64_t(number / t) * t * slice.size();
    return aperture::Addressing(slice);
  }
  bool level(unsigned index, bool linear, float u, float v, Pixel& result, const float* reference) const {
    const auto& l = levels_[index];
    if (kind_ != VOLUME) return flat(l, chosen_ - l.from, linear, u, v, result, reference);
    const bool mixed = between_ ? between_ == 2 : linear;
    const float z = third_ * float(l.planes) - (mixed ? .5f : 0.f);
    const int iz = int(std::floor(z));
    auto slice = [&](int i, Pixel& to) {
      const int n = coordinate(i, int(l.planes), wrap_z_);
      if (n >= 0) return flat(l, unsigned(n), linear, u, v, to, reference);
      return edge(to, reference);
    };
    if (!slice(iz, result)) return false;
    if (!mixed) return true;
    Pixel next;
    if (!slice(iz + 1, next)) return false;
    for (unsigned k = 0; k < 4; ++k) result[k] = result[k] * (1 - (z - float(iz))) + next[k] * (z - float(iz));
    return true;
  }
  bool flat(const Level& l, unsigned number, bool linear, float u, float v, Pixel& result, const float* reference) const {
    const float x = u * float(l.width) - (linear ? .5f : 0.f) + shift[0], y = line_ ? 0.f : v * float(l.height) - (linear ? .5f : 0.f) + shift[1];
    const int ix = int(std::floor(x)), iy = int(std::floor(y));
    if (cube()) return around(l, linear, x, y, ix, iy, result, reference);
    const auto layout = plane(l, number);
    if (!texel(l, layout, ix, iy, result, reference)) return false;
    if (!linear) return true;
    Pixel b, c, d;
    if (!texel(l, layout, ix + 1, iy, b, reference) || !texel(l, layout, ix, iy + 1, c, reference) || !texel(l, layout, ix + 1, iy + 1, d, reference)) return false;
    const float fx = x - float(ix), fy = y - float(iy);
    for (unsigned k = 0; k < 4; ++k)
      result[k] = (result[k] * (1 - fx) + b[k] * fx) * (1 - fy) + (c[k] * (1 - fx) + d[k] * fx) * fy;
    return true;
  }
  // Filtering goes on across the edges of a cube. At its corners only three texels meet: their average stands in for the fourth.
  bool around(const Level& l, bool linear, float x, float y, int ix, int iy, Pixel& result, const float* reference) const {
    const int last = int(l.width) - 1;
    if (!linear) return on_face(l, chosen_, std::clamp(ix, 0, last), std::clamp(iy, 0, last), result, reference);
    Pixel four[4];
    int hole = -1;
    for (int k = 0; k < 4; ++k) {
      int i = std::clamp(ix, -1, last) + (k & 1), j = std::clamp(iy, -1, last) + (k >> 1);
      unsigned face = chosen_;
      const bool out_x = i < 0 || i > last, out_y = j < 0 || j > last;
      if (out_x && out_y) { hole = k; continue; }
      if (out_x || out_y) {
        // The middle of the missing texel, a little past the edge, seen from the center of the cube
        std::array<float, 3> d;
        direction(face, (float(i) + .5f) / float(l.width), (float(j) + .5f) / float(l.width), d);
        float s, t, major;
        project(d[0], d[1], d[2], s, t, major, face);
        auto cell = [&](float v) { return std::clamp(int(std::floor((v / std::abs(major) + .5f) * float(l.width))), 0, last); };
        i = cell(s); j = cell(t);
      }
      if (!on_face(l, face, i, j, four[k], reference)) return false;
    }
    if (hole >= 0) for (unsigned c = 0; c < 4; ++c) {
      float sum = 0;
      for (int k = 0; k < 4; ++k) if (k != hole) sum += four[k][c];
      four[hole][c] = sum / 3;
    }
    const float fx = x - float(ix), fy = y - float(iy);
    for (unsigned k = 0; k < 4; ++k) result[k] = (four[0][k] * (1 - fx) + four[1][k] * fx) * (1 - fy) + (four[2][k] * (1 - fx) + four[3][k] * fx) * fy;
    return true;
  }
  bool on_face(const Level& l, unsigned face, int i, int j, Pixel& result, const float* reference) const {
    return texel(l, plane(l, face), i, j, result, reference);
  }
public:
  // What the CUBE instruction works out: which face a direction hits, where, and twice the longest part.
  static void project(float x, float y, float z, float& s, float& t, float& major, unsigned& face) {
    const float ax = std::abs(x), ay = std::abs(y), az = std::abs(z);
    if (az >= ax && az >= ay) { t = -y; s = z < 0 ? -x : x; major = 2 * z; face = z < 0 ? 5 : 4; }
    else if (ay >= ax) { t = y < 0 ? -z : z; s = x; major = 2 * y; face = y < 0 ? 3 : 2; }
    else { t = -y; s = x < 0 ? z : -z; major = 2 * x; face = x < 0 ? 1 : 0; }
  }
  // The other way: from a place on a face, 0 to 1 across, to a direction.
  static void direction(unsigned face, float u, float v, std::array<float, 3>& d) {
    const float a = 2 * u - 1, b = 2 * v - 1, m = face & 1 ? -1.f : 1.f;
    if (face < 2) d = {m, -b, -m * a};
    else if (face < 4) d = {a, m, m * b};
    else d = {m * a, -b, m};
  }
private:
  static float bc4(const uint8_t* bytes, unsigned pixel, bool sign = false) {
    if (sign) {
      auto end = [&](unsigned i) { return std::max(float(int8_t(bytes[i])) / 127.f, -1.f); };
      uint64_t codes = 0;
      for (unsigned i = 0; i < 6; ++i) codes |= uint64_t(bytes[2 + i]) << (i * 8);
      const unsigned code = codes >> (pixel * 3) & 7;
      if (code < 2) return end(code);
      const unsigned steps = int8_t(bytes[0]) > int8_t(bytes[1]) ? 7 : 5;
      if (code > steps) return code == 7 ? 1.f : -1.f;
      return (float(steps + 1 - code) * end(0) + float(code - 1) * end(1)) / float(steps);
    }
    uint64_t codes = 0;
    for (unsigned i = 0; i < 6; ++i) codes |= uint64_t(bytes[2 + i]) << (i * 8);
    const unsigned code = (codes >> (pixel * 3)) & 7;
    if (code < 2) return bytes[code] / 255.f;
    const unsigned steps = bytes[0] > bytes[1] ? 7 : 5;
    if (code > steps) return code == 7 ? 1.f : 0.f;
    return ((steps + 1 - code) * bytes[0] + (code - 1) * bytes[1]) / (steps * 255.f);
  }
  // The color half of BC2 and BC3 always has four colors. Only BC1 has the three-color form with holes.
  static void bc1(const uint8_t* bytes, unsigned pixel, float* channels, bool four = false) {
    const unsigned a = bytes[0] | (bytes[1] << 8), b = bytes[2] | (bytes[3] << 8);
    const unsigned code = (bytes[4 + pixel / 4] >> (pixel % 4 * 2)) & 3;
    if (!four && a <= b && code == 3) { std::fill_n(channels, 4, 0.f); return; }
    constexpr unsigned shifts[] = {11, 5, 0}, masks[] = {31, 63, 31};
    for (unsigned i = 0; i < 3; ++i) {
      const float lo = float((a >> shifts[i]) & masks[i]) / masks[i];
      const float hi = float((b >> shifts[i]) & masks[i]) / masks[i];
      if (code < 2) channels[i] = code ? hi : lo;
      else if (!four && a <= b) channels[i] = (lo + hi) * .5f;
      else channels[i] = code == 2 ? (lo * 2 + hi) / 3 : (lo + hi * 2) / 3;
    }
  }
  template <typename T> static bool holds(unsigned how, T a, T b) {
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
  // The texel's channels, then 0 and 1, which the game can ask for too.
  bool stored(const Level& l, const aperture::Addressing& layout, int u, int v, float (&values)[6]) const {
    constexpr float empty[] = {0, 0, 0, 1, 0, 1};
    std::copy_n(empty, 6, values);
    if (l.owned) {
      const auto c = color::unpack(format_, l.owned[size_t(v) * l.slice.pitch + unsigned(u)], sign_);
      std::copy_n(c.begin(), 4, values);
    } else {
      const unsigned scale = surface::compressed(format_) ? 4 : 1;
      const auto offset = layout.offset(unsigned(u) / scale, unsigned(v) / scale);
      if (uint64_t(offset) + l.slice.bytes > l.slice.size() * l.slice.thickness()) return false;
      const auto* bytes = l.bytes + start_ + offset;
      const unsigned pixel = (unsigned(u) & 3) + (unsigned(v) & 3) * 4;
      if (format_ == 0x34 || format_ == 0x35) {
        values[0] = bc4(bytes, pixel, sign_);
        if (format_ == 0x35) values[1] = bc4(bytes + 8, pixel, sign_);
      } else if (format_ == 0x31) bc1(bytes, pixel, values);
      else if (format_ == 0x32 || format_ == 0x33) {
        bc1(bytes + 8, pixel, values, true);
        values[3] = format_ == 0x33 ? bc4(bytes, pixel) : ((bytes[pixel / 2] >> (pixel % 2 * 4)) & 15) / 15.f;
      } else if (color::only_read(format_)) {
        const auto c = color::unpack_read(format_, bytes, packed_);
        std::copy_n(c.begin(), 4, values);
      } else {
        uint64_t raw = 0;
        for (unsigned i = 0; i < l.slice.bytes; ++i) raw |= uint64_t(bytes[i]) << (8 * i);
        const auto c = color::unpack(format_, raw, sign_);
        std::copy_n(c.begin(), 4, values);
      }
    }
    return true;
  }
  // What lies outside of the texture: a texel of the border color. Its format and the order of the channels count as for any other.
  bool edge(Pixel& result, const float* reference) const {
    std::array<float, 6> values{0, 0, 0, border_ ? 1.f : 0.f, 0, 1};
    std::fill_n(values.begin(), 3, border_ == 2 ? 1.f : 0.f);
    for (unsigned i = color::parts(format_); i < 4; ++i) values[i] = i == 3 ? 1.f : 0.f;
    if (!reference) for (unsigned c = 0; c < 4; ++c) result[c] = values[channels_[c]];
    else result = {holds(compare_, *reference, values[0]) ? 1.f : 0.f, 0, 0, 1};
    return true;
  }
  // The first channel stored, whichever ones the game asks for.
  bool first_of(const Level& l, const aperture::Addressing& layout, int x, int y, float& result) const {
    const int u = coordinate(x, int(l.width), wrap_x_), v = coordinate(y, int(l.height), wrap_y_);
    float values[6];
    if (u < 0 || v < 0) { result = border_ == 2 ? 1.f : 0.f; return true; }
    if (!stored(l, layout, u, v, values)) return false;
    result = srgb_ ? color::to_linear(values[0]) : values[0];
    return std::isfinite(result);
  }
  bool texel(const Level& l, const aperture::Addressing& layout, int x, int y, Pixel& result, const float* reference) const {
    const int u = coordinate(x, int(l.width), wrap_x_), v = line_ ? 0 : coordinate(y, int(l.height), wrap_y_);
    float values[6];
    if (u < 0 || v < 0) return edge(result, reference);
    if (!stored(l, layout, u, v, values)) return false;
    if (srgb_) for (unsigned i = 0; i < 3; ++i) values[i] = color::to_linear(values[i]);
    if (reference) { result = {holds(compare_, *reference, values[0]) ? 1.f : 0.f, 0, 0, 1}; return true; }
    for (unsigned c = 0; c < 4; ++c) {
      result[c] = values[channels_[c]];
      if (!std::isfinite(result[c])) return false;
    }
    return true;
  }
};
}  // namespace gfx::latte
