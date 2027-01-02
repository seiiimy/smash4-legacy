// The console's graphics library, GX2. It writes down what to draw (gfx/commands.h) and keeps the time of the
// screen. "The graphics chip" is always done at once, so nothing waits for real hardware.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../gfx/commands.h"
#include "../gfx/scan.h"
#include "../gfx/aperture.h"
#include "../gfx/surface.h"
#include "os.h"
#include <algorithm>
#include <bit>
#include <cmath>

namespace gfx { void (*sink)(const uint32_t*, size_t); }
namespace os {
#define OS(name) static void name(Context& c, uint8_t*)
using namespace gfx;
// GX2_STATE: per core {list, bytes, used words}; then the screen's counters and callbacks
constexpr uint32_t LISTS = GX2_STATE, READY = GX2_STATE + 0x40, ASKED = GX2_STATE + 0x44, SHOWN = GX2_STATE + 0x48, INTERVAL = GX2_STATE + 0x4C;
constexpr uint32_t LAST_FLIP = GX2_STATE + 0x50, LAST_VSYNC = GX2_STATE + 0x58, STAMP = GX2_STATE + 0x60, SINCE_FLIP = GX2_STATE + 0x68, VSYNCS = GX2_STATE + 0x6C;
constexpr uint32_t CALLBACKS = GX2_STATE + 0x80;         // 5 of {function, user data}
constexpr uint32_t PENDING = GX2_STATE + 0xB0;           // how often pipe callbacks 0 and 1 are still to be called
constexpr uint32_t SCREENS = GX2_STATE + 0xC0;           // TV and GamePad: {buffer, bytes, width, height, format, buffers}
constexpr uint32_t GX2R_ALLOC = GX2_STATE + 0x100;
constexpr uint32_t VSYNC_KEY = SCREEN_THREAD + 2, FLIP_KEY = SCREEN_THREAD + 6;
uint32_t swaps() { return rd32(ASKED); }
#ifdef S4_TRACE_WAITS
DisplayCounts display_counts() { return {rd32(ASKED), rd32(SHOWN), rd32(VSYNCS)}; }
#endif
static uint32_t any(Context& c, int n) { return n < 8 ? c.r[3 + n] : rd32(c.r[1] + 8 + (n - 8) * 4); }   // the ninth is on the stack
static uint32_t fbits(double d) { return std::bit_cast<uint32_t>((float)d); }
static uint32_t F(Context& c, int n) { return fbits(c.f[n].ps0); }                                        // n from 1
static uint32_t fixed8(double v) { const float x = (float)v * 8.0f; return x >= 65535.0f ? 0xFFFFu : x > 0 ? (uint32_t)x : 0; }

// The immediate sink consumes a contiguous header and payload synchronously.
// Reserve the header at the call site so small commands need no large scratch
// buffer. Display lists still snapshot the complete packet before writing.
static void write_down(Context& c, const uint32_t* packet, uint32_t count) {
  const uint32_t l = LISTS + c.core * 16, list = rd32(l);
  if (!list) {
    if (sink) sink(packet, count);
    return;
  }
  const uint32_t used = rd32(l + 8);
  if ((used + count) * 4 > rd32(l + 4)) stop(c, "a display list is too small");
  for (uint32_t i = 0; i < count; ++i) wr32(list + (used + i) * 4, packet[i]);
  wr32(l + 8, used + count);
}
template <typename... T> static void put(Context& c, uint32_t op, T... v) {
  const uint32_t packet[] = {head(op, sizeof...(v)), (uint32_t)v...};
  write_down(c, packet, sizeof...(v) + 1);
}
template <uint32_t N> static void put_from(Context& c, uint32_t op, uint32_t at) {
  uint32_t packet[N + 1];
  packet[0] = head(op, N);
  for (uint32_t i = 0; i < N; ++i) packet[i + 1] = rd32(at + i * 4);
  write_down(c, packet, N + 1);
}

// ---- state: "Init" fills a structure of the game's, "Set...Reg" uses it, "Set" does both at once ----
#define STATE(name, op, words, fill_in) \
  static void name##_fill(Context& c, int k, uint32_t* w) { (void)c; (void)k; fill_in; } \
  OS(GX2Init##name##Reg) { uint32_t w[16]; const uint32_t to = arg(c, 0); name##_fill(c, 1, w); for (int i = 0; i < words; ++i) wr32(to + i * 4, w[i]); } \
  OS(GX2Set##name##Reg) { put_from<words>(c, op, arg(c, 0)); } \
  OS(GX2Set##name) { uint32_t w[words + 1]; w[0] = head(op, words); name##_fill(c, 0, w + 1); write_down(c, w, words + 1); }
#define A(n) any(c, k + (n))
#define B(n) (uint32_t)(A(n) != 0)
STATE(AlphaTest, ALPHA_TEST, 2, w[0] = (A(1) & 7) | B(0) << 3; w[1] = F(c, 1))
STATE(AlphaToMask, ALPHA_TO_MASK, 1, w[0] = B(0) | (A(1) & 7) << 1)                    // our own layout, unlike the rest
STATE(BlendConstantColor, BLEND_COLOR, 4, for (int i = 0; i < 4; ++i) w[i] = F(c, i + 1))
STATE(BlendControl, BLEND, 2, w[0] = A(0); w[1] = (A(1) & 31) | (A(3) & 7) << 5 | (A(2) & 31) << 8 | (A(5) & 31) << 16 | (A(7) & 7) << 21 | (A(6) & 31) << 24 | B(4) << 29)
STATE(ColorControl, COLOR_CONTROL, 1, w[0] = B(2) << 1 | (uint32_t)(A(3) == 0) << 4 | (A(1) & 0xFF) << 8 | (A(0) & 0xFF) << 16)
static uint32_t depth_only(uint32_t test, uint32_t write, uint32_t how) { return (uint32_t)(test != 0) << 1 | (uint32_t)(write != 0) << 2 | (how & 7) << 4; }
STATE(DepthStencilControl, DEPTH_STENCIL, 1, w[0] = depth_only(A(0), A(1), A(2)) | B(3) | B(4) << 7 | (A(5) & 7) << 8 | (A(8) & 7) << 11 | (A(6) & 7) << 14 | (A(7) & 7) << 17
      | (A(9) & 7) << 20 | (A(12) & 7) << 23 | (A(10) & 7) << 26 | (A(11) & 7) << 29)
STATE(StencilMask, STENCIL_MASK, 2, for (int i = 0; i < 2; ++i) w[i] = (A(i * 3 + 2) & 0xFF) | (A(i * 3) & 0xFF) << 8 | (A(i * 3 + 1) & 0xFF) << 16)
STATE(LineWidth, LINE_WIDTH, 1, w[0] = fixed8(c.f[1].ps0))
STATE(PointSize, POINT_SIZE, 1, w[0] = fixed8(c.f[2].ps0) | fixed8(c.f[1].ps0) << 16)
STATE(PointLimits, POINT_LIMITS, 1, w[0] = fixed8(c.f[1].ps0) | fixed8(c.f[2].ps0) << 16)
STATE(PolygonControl, POLYGON, 1, w[0] = (A(1) & 1) | (A(2) & 1) << 1 | (A(0) & 1) << 2 | (A(3) & 3) << 3 | (A(4) & 7) << 5 | (A(5) & 7) << 8 | (A(6) & 1) << 11 | (A(7) & 1) << 12 | (A(8) & 1) << 13)
STATE(PolygonOffset, POLYGON_OFFSET, 5, w[0] = fbits((float)c.f[2].ps0 * 16.0f); w[1] = F(c, 1); w[2] = fbits((float)c.f[4].ps0 * 16.0f); w[3] = F(c, 3); w[4] = F(c, 5))
STATE(Scissor, SCISSOR, 2, w[0] = std::min(A(0), 8192u) | std::min(A(1), 8192u) << 16 | 1u << 31; w[1] = std::min(A(0) + A(2), 8192u) | std::min(A(1) + A(3), 8192u) << 16)
static void viewport(Context& c, uint32_t* w) {
  const float x = (float)c.f[1].ps0, y = (float)c.f[2].ps0, wide = (float)c.f[3].ps0, high = (float)c.f[4].ps0, near_ = (float)c.f[5].ps0, far_ = (float)c.f[6].ps0;
  const float v[6] = {wide * 0.5f, x + wide * 0.5f, high * -0.5f, y + high * 0.5f, (far_ - near_) * 0.5f, (near_ + far_) * 0.5f};
  for (int i = 0; i < 6; ++i) w[i] = std::bit_cast<uint32_t>(v[i]);
}
STATE(Viewport, VIEWPORT, 6, viewport(c, w))
OS(GX2SetDepthOnlyControl) { put(c, DEPTH_STENCIL, depth_only(arg(c, 0), arg(c, 1), arg(c, 2))); }
OS(GX2SetCullOnlyControl) { put(c, POLYGON, (arg(c, 1) & 1) | (arg(c, 2) & 1) << 1 | (arg(c, 0) & 1) << 2); }
OS(GX2SetTargetChannelMasks) { uint32_t m = 0; for (int i = 0; i < 8; ++i) m |= (arg(c, i) & 15) << i * 4; put(c, CHANNEL_MASKS, m); }
static void clip(Context& c, uint32_t half) { const uint32_t no_z = arg(c, 1) == 0; put(c, CLIP, half << 19 | (uint32_t)(arg(c, 0) == 0) << 22 | 1u << 24 | no_z << 26 | no_z << 27); }
OS(GX2SetRasterizerClipControl) { clip(c, 0); }
OS(GX2SetRasterizerClipControlEx) { clip(c, arg(c, 2) != 0); }
OS(GX2SetPrimitiveRestartIndex) { put(c, RESTART_INDEX, arg(c, 0)); }
OS(GX2SetSpecialState) { put(c, SPECIAL, arg(c, 0), arg(c, 1)); }
OS(GX2SetTessellation) { put(c, TESSELLATION, arg(c, 0), arg(c, 1), arg(c, 2)); }
OS(GX2SetMinTessellationLevel) { put(c, TESS_MIN, F(c, 1)); }
OS(GX2SetMaxTessellationLevel) { put(c, TESS_MAX, F(c, 1)); }

// ---- surfaces ----
enum : uint32_t { S_DIM = 0, S_WIDTH = 4, S_HEIGHT = 8, S_DEPTH = 12, S_MIPS = 16, S_FORMAT = 20, S_AA = 24, S_USE = 28, S_SIZE = 32, S_IMAGE = 36, S_MIP_SIZE = 40, S_MIP_IMAGE = 44,
                  S_MODE = 48, S_SWIZZLE = 52, S_ALIGN = 56, S_PITCH = 60, S_OFFSETS = 64, S_END = 0x74 };
static surface::Shape shape_of(uint32_t s, bool use = true) {
  const uint32_t u = use ? rd32(s + S_USE) : 0;
  return {rd32(s), rd32(s + S_WIDTH), rd32(s + S_HEIGHT), rd32(s + S_DEPTH), rd32(s + S_FORMAT), rd32(s + S_AA) & 3, rd32(s + S_MODE), (u & 4) != 0, (u & 8) != 0};
}
static void calc_surface(uint32_t s) {
  const surface::Layout l = surface::layout(shape_of(s), rd32(s + S_MIPS), rd32(s + S_USE), rd32(s + S_SWIZZLE));
  wr32(s + S_MIPS, l.mips); wr32(s + S_SIZE, l.image_size); wr32(s + S_MIP_SIZE, l.mip_size); wr32(s + S_MODE, l.mode); wr32(s + S_SWIZZLE, l.swizzle); wr32(s + S_ALIGN, l.align); wr32(s + S_PITCH, l.pitch);
  wr32(s + S_OFFSETS, l.offsets[0]);
  for (uint32_t i = 1; i + 1 < l.mips && i < 13; ++i) wr32(s + S_OFFSETS + i * 4, l.offsets[i]);
}
OS(GX2CalcSurfaceSizeAndAlignment) { calc_surface(arg(c, 0)); }
OS(GX2GetSurfaceFormatBits) { const uint32_t f = arg(c, 0), b = surface::bits(f); ret(c, surface::compressed(f) ? b / 16 : b); }
OS(GX2SurfaceIsCompressed) { ret(c, surface::compressed(arg(c, 0))); }
OS(GX2GetSurfaceMipPitch) { ret(c, surface::level(shape_of(arg(c, 0)), arg(c, 1)).pitch); }
OS(GX2GetSurfaceMipSliceSize) { const uint32_t s = arg(c, 0); const auto l = surface::level(shape_of(s), arg(c, 1)); ret(c, (l.bits >> 3 << (rd32(s + S_AA) & 3)) * l.height * l.pitch); }
OS(GX2GetSurfaceSwizzleOffset) { const uint32_t s = arg(c, 0), z = rd32(s + S_SWIZZLE); ret(c, surface::macro_tiled(rd32(s + S_MODE)) && arg(c, 1) < (z >> 16 & 0xFF) ? z & 0xFFFF : 0); }
OS(GX2GetSurfaceSwizzle) { ret(c, rd32(arg(c, 0) + S_SWIZZLE) >> 8 & 0xFF); }
OS(GX2SetSurfaceSwizzle) { const uint32_t at = arg(c, 0) + S_SWIZZLE; wr32(at, (rd32(at) & ~0xFF00u) | arg(c, 1) << 8); }

// ---- temporary CPU views of a tiled surface ----
// The foreground heap stops at +0x02800000 (memory.cpp). Use only the
// system's remaining range. Handles, layout and scratch pixels all rewind.
namespace views {
constexpr uint32_t FIRST = ppc::BUCKET_BASE + 0x02800000, LIMIT = ppc::BUCKET_BASE + ppc::BUCKET_SIZE;
constexpr uint32_t SERIAL = GX2_STATE + 0x200, START = SERIAL + 4, STRIDE = 48, END = START + STRIDE * 32;
static_assert(END <= SCREEN_THREAD);

static bool allowed(uint32_t p, uint32_t n) {
  const uint64_t end = uint64_t(p) + n;
  return p && n && !(p < LIMIT && end > FIRST) && !(p < END && end > GX2_STATE) && ppc::span(p, n, false);
}
struct View {
  uint32_t image, linear;
  aperture::Slice data;
  uint32_t bytes() const { return (uint32_t)data.size(); }
  uint32_t group_bytes() const { return bytes() * data.thickness(); }
  bool transfer(bool release) const {
    if (!data.valid() || linear < FIRST || linear >= LIMIT || bytes() > LIMIT - linear ||
        !allowed(image, group_bytes())) return false;
    auto* src = ppc::span(image, group_bytes(), release);
    auto* dst = ppc::span(linear, bytes(), !release);
    if (!src || !dst) return false;
    aperture::Addressing(data).transfer(dst, src, release);
    return true;
  }
  void remember(uint32_t slot, uint32_t id) const {
    const uint32_t fields[] = {id, linear, bytes(), image, data.pitch, data.rows, data.bytes,
                               data.mode, data.layer, data.swizzle, data.depth, data.endian};
    static_assert(sizeof fields == STRIDE);
    for (uint32_t i = 0; i < STRIDE; i += 4) wr32(slot + i, fields[i / 4]);
  }
  static View recall(uint32_t p) {
    return {rd32(p + 12), rd32(p + 4), {rd32(p + 16), rd32(p + 20), rd32(p + 24), rd32(p + 28),
                                         rd32(p + 32), rd32(p + 36), rd32(p + 40), rd32(p + 44)}};
  }
};

static bool describe(View& v, uint32_t base, uint32_t mip, uint32_t layer, uint32_t endian) {
  if (!allowed(base, S_END)) return false;
  const auto s = shape_of(base);
  const uint32_t count = rd32(base + S_MIPS);
  if (s.dim > surface::D2_ARRAY || !s.width || !s.height || !s.depth || s.width > 16384 || s.height > 16384 ||
      s.depth > 65535 || !s.mode || s.mode > 16 || rd32(base + S_AA) || (s.format & ~0xF3Fu) ||
      !surface::bits(s.format) || count > 14 || mip >= count || endian > 3) return false;
  const auto slices = s.dim == surface::D3 ? std::max(s.depth >> mip, 1u) :
                      s.dim == surface::CUBE ? std::max(6u, s.depth) :
                      s.dim == surface::D1_ARRAY || s.dim == surface::D2_ARRAY ? s.depth : 1u;
  if (layer >= slices) return false;
  const auto l = surface::level(s, mip);
  if (!mip && rd32(base + S_PITCH) != l.pitch) return false;
  v.data = {l.pitch, l.height, l.bits / 8, l.mode, layer, (rd32(base + S_SWIZZLE) >> 8) & 7, s.for_depth, endian};
  if (!v.data.valid() || v.data.size() > LIMIT - FIRST) return false;

  const uint32_t allocation = rd32(base + (mip ? S_MIP_IMAGE : S_IMAGE));
  const uint32_t available = rd32(base + (mip ? S_MIP_SIZE : S_SIZE));
  // mipOffset[0] describes the gap from image to mipmaps. Mip 1
  // starts at mipmaps even when the two allocations are far apart.
  const uint32_t offset = mip > 1 ? rd32(base + S_OFFSETS + 4 * (mip - 1)) : 0;
  if (!allocation || offset > available || l.size > available - offset) return false;
  const uint64_t delta = uint64_t(layer / v.data.thickness()) * v.group_bytes();
  const uint64_t address = uint64_t(allocation) + offset + delta;
  if (delta + v.group_bytes() > l.size || address > UINT32_MAX) return false;
  v.image = (uint32_t)address;
  return allowed(v.image, v.group_bytes());
}

static uint32_t slot_of(uint32_t id) {
  for (uint32_t slot = START; slot < END; slot += STRIDE) if (rd32(slot) == id) return slot;
  return 0;
}
static uint32_t find_space(uint32_t size) {
  uint32_t address = FIRST;
  while (size <= LIMIT - address) {
    uint32_t next = address;
    for (uint32_t slot = START; slot < END; slot += STRIDE) {
      if (!rd32(slot)) continue;
      const uint32_t p = rd32(slot + 4), n = rd32(slot + 8);
      if (p < FIRST || p >= LIMIT || !n || n > LIMIT - p) return 0;
      if (p < address + size && p + n > address) next = std::max(next, (p + n + 4095) & ~4095u);
    }
    if (next == address) return address;
    address = next;
  }
  return 0;
}
}  // namespace views

OS(GX2AllocateTilingApertureEx) {
  const uint32_t s = arg(c, 0), mip = arg(c, 1), z = arg(c, 2), endian = arg(c, 3);
  const uint32_t handle = arg(c, 4), address = arg(c, 5);
  ret(c, 0);
  if ((handle | address) & 3 || handle == address || !views::allowed(handle, 4) || !views::allowed(address, 4)) return;
  views::View v{};
  const uint32_t slot = views::slot_of(0);
  if (!slot || !views::describe(v, s, mip, z, endian) || !(v.linear = views::find_space(v.bytes())) || !v.transfer(false)) {
    wr32(handle, 0);
    wr32(address, 0);
    return;
  }
  uint32_t id = rd32(views::SERIAL);
  do { ++id; } while (!id || views::slot_of(id));
  wr32(views::SERIAL, id);
  v.remember(slot, id);
  wr32(handle, id);
  wr32(address, v.linear);
}
OS(GX2FreeTilingAperture) {
  const uint32_t id = arg(c, 0);
  ret(c, 0);
  const uint32_t slot = id ? views::slot_of(id) : 0;
  if (!slot) return;
  const auto v = views::View::recall(slot);
  if (v.bytes() != rd32(slot + 8) || !v.transfer(true)) stop(c, "damaged GX2 tiling aperture");
  fill(c, slot, 0, views::STRIDE);
}

// Memory the chip uses to go faster. Ours needs none, so a small amount will do
OS(small_helper) { wr32(arg(c, 1), 0x1000); wr32(arg(c, 2), 0x100); }

static uint32_t view(uint32_t at) { const uint32_t first = rd32(at), n = rd32(at + 4); return (first & 0x7FF) | ((first + n - 1) & 0x7FF) << 13; }
static uint32_t tile_size(const surface::Level& l) { return ((l.pitch / 8 - 1) & 0x3FF) | ((l.height * l.pitch / 64 - 1) & 0xFFFFF) << 10; }
// Color buffer: view mip 0x74, first slice, slices, then registers at 0x88: size, info, view, mask
static void color_regs(uint32_t b) {
  const surface::Level l = surface::level(shape_of(b, false), rd32(b + 0x74));
  const uint32_t f = rd32(b + S_FORMAT), chip = f & 0x3F, type = f >> 8 & 0xF, whole = type & 1, mode = rd32(b + S_MODE);
  static const uint8_t number[16] = {0, 4, 1, 5, 6, 0, 0, 0, 7};
  const bool odd = f == 0x11 || f == 0x811 || f == 0x81C;                          // depth formats: no blending
  constexpr uint64_t NORMALIZED = 0x003E10710FE11FDFull;                           // which formats the chip can export as 16 bits
  uint32_t info = chip << 2 | l.mode << 8 | (uint32_t)number[type] << 12;
  if (chip == 0x0C || chip == 0x1B) info |= 2u << 16;
  if (rd32(b + S_AA)) info |= 2u << 18;
  if (whole || odd) info |= 1u << 22; else if (type != 8) info |= 1u << 20;
  if (type == 8) info |= 1u << 25;
  if (!whole) info |= (uint32_t)(NORMALIZED >> chip & 1) << 27;
  wr32(b + 0x88, tile_size(l)); wr32(b + 0x8C, info); wr32(b + 0x90, mode == 16 ? 0 : view(b + 0x78)); wr32(b + 0x94, 0);
}
OS(GX2InitColorBufferRegs) { color_regs(arg(c, 0)); }
OS(GX2InitDepthBufferRegs) { const uint32_t b = arg(c, 0); wr32(b + 0x90, tile_size(surface::level(shape_of(b, false), rd32(b + 0x74)))); }
OS(GX2InitDepthBufferHiZEnable) { (void)c; }
OS(GX2SetColorBuffer) {
  const uint32_t b = arg(c, 0), mip = rd32(b + 0x74), swizzle = rd32(b + S_SWIZZLE);
  uint32_t at = !mip ? rd32(b + S_IMAGE) : rd32(b + S_MIP_IMAGE) + (mip > 1 ? rd32(b + S_OFFSETS + (mip - 1) * 4) : 0);
  if (surface::macro_tiled(rd32(b + S_MODE)) && mip < (swizzle >> 16 & 0xFF)) at ^= swizzle & 0xFFFF;
  put(c, COLOR_BUFFER, arg(c, 1), at, rd32(b + 0x88), rd32(b + 0x90), rd32(b + 0x8C));
}
OS(GX2SetDepthBuffer) {
  const uint32_t b = arg(c, 0), f = rd32(b + S_FORMAT);
  const uint32_t kind = f == 5 ? 1 : f == 0x11 ? 3 : f == 0x80E ? 6 : f == 0x81C ? 7 : f == 0x811 ? 5 : 0;
  put(c, DEPTH_BUFFER, rd32(b + 0x90), 0, (rd32(b + S_MODE) & 15) << 15 | kind, rd32(b + S_IMAGE) >> 8, view(b + 0x78));
}

// ---- textures and samplers ----
OS(GX2InitTextureRegs) {
  const uint32_t t = arg(c, 0);                          // view: first mip 0x74, mips 0x78, first slice 0x7C, slices 0x80, channels 0x84
  for (const uint32_t at : {+S_HEIGHT, +S_DEPTH, +S_MIPS, 0x78u, 0x80u}) if (!rd32(t + at)) wr32(t + at, 1);
  const uint32_t f = rd32(t + S_FORMAT), dim = rd32(t), depth = rd32(t + S_DEPTH), aa = rd32(t + S_AA), pitch = rd32(t + S_PITCH) * (surface::compressed(f) ? 4 : 1), wide = rd32(t + S_WIDTH);
  const uint32_t mip = rd32(t + 0x74), mips = rd32(t + 0x78), slice = rd32(t + 0x7C), slices = rd32(t + 0x80), map = rd32(t + 0x84), mode = rd32(t + S_MODE);
  const uint32_t layers = dim == surface::CUBE ? depth / 6 - 1 : dim == surface::D3 || dim == surface::D2_MSAA_ARRAY || dim == surface::D2_ARRAY || dim == surface::D1_ARRAY ? depth - 1 : 0;
  wr32(t + 0x88, (dim & 7) | (mode & 15) << 3 | (uint32_t)((rd32(t + S_USE) & 4) != 0) << 7 | ((pitch ? pitch / 8 - 1 : 0x7FF) & 0x7FF) << 8 | ((wide ? wide - 1 : 0x1FFF) & 0x1FFF) << 19);
  wr32(t + 0x8C, ((rd32(t + S_HEIGHT) - 1) & 0x1FFF) | (layers & 0x1FFF) << 13 | (f & 0x3F) << 26);
  wr32(t + 0x90, (f & 0x200 ? 0x55 : 0) | (f & 0x800 ? 2u : f & 0x100 ? 1u : 0u) << 8 | (uint32_t)((f & 0x400) != 0) << 11 | 2u << 14
                 | (map >> 24 & 7) << 16 | (map >> 16 & 7) << 19 | (map >> 8 & 7) << 22 | (map & 7) << 25 | (mip & 15) << 28);
  wr32(t + 0x94, ((aa >= 1 && aa <= 3 ? aa : mip + mips - 1) & 15) | (slice & 0x1FFF) << 4 | ((slice + slices - 1) & 0x1FFF) << 17 | (uint32_t)(dim == surface::CUBE && layers) << 30);
  wr32(t + 0x98, 4u << 2 | 7u << 5 | 2u << 30);
}
static void texture(Context& c, uint32_t stage) {
  const uint32_t t = arg(c, 0), swizzle = rd32(t + S_SWIZZLE), until = swizzle >> 16 & 0xFF;
  uint32_t image = rd32(t + S_IMAGE), mips = rd32(t + S_MIP_IMAGE);
  if (!mips) mips = image;
  if (surface::macro_tiled(rd32(t + S_MODE))) { if (until > 0) image ^= swizzle & 0xFFFF; if (until > 1) mips ^= swizzle & 0xFFFF; }
  put(c, TEXTURE, stage << 16 | arg(c, 1), rd32(t + 0x88), rd32(t + 0x8C), image, mips, rd32(t + 0x90), rd32(t + 0x94), rd32(t + 0x98));
}
OS(GX2SetVertexTexture) { texture(c, 0); }
OS(GX2SetPixelTexture) { texture(c, 1); }
static void change(uint32_t at, uint32_t mask, uint32_t v) { wr32(at, (rd32(at) & ~mask) | (v & mask)); }
OS(GX2InitSampler) {
  const uint32_t s = arg(c, 0), clamp = arg(c, 1) & 7, xy = arg(c, 2) & 7;
  wr32(s, clamp * 0x49 | xy << 9 | xy << 12 | 1u << 15 | 1u << 17 | 1u << 25); wr32(s + 4, 0x3FFu << 10); wr32(s + 8, 1u << 31);
}
OS(GX2InitSamplerBorderType) { change(arg(c, 0), 3u << 22, arg(c, 1) << 22); }
OS(GX2InitSamplerClamping) { change(arg(c, 0), 0x1FF, (arg(c, 1) & 7) | (arg(c, 2) & 7) << 3 | (arg(c, 3) & 7) << 6); }
OS(GX2InitSamplerXYFilter) { const uint32_t more = arg(c, 3) ? 4 : 0; change(arg(c, 0), 0x3F << 9 | 7u << 19, ((arg(c, 1) & 3) | more) << 9 | ((arg(c, 2) & 3) | more) << 12 | (arg(c, 3) & 7) << 19); }
OS(GX2InitSamplerZMFilter) { change(arg(c, 0), 15u << 15, (arg(c, 1) & 3) << 15 | (arg(c, 2) & 3) << 17); }
OS(GX2InitSamplerLOD) {
  auto lod = [](double v, double lo, double hi) { return std::isnan(v) ? 0 : (int)std::clamp(std::floor(v * 64), lo, hi); };
  wr32(arg(c, 0) + 4, (uint32_t)lod(c.f[1].ps0, 0, 1023) | (uint32_t)lod(c.f[2].ps0, 0, 1023) << 10 | ((uint32_t)lod(c.f[3].ps0, -2048, 2047) & 0xFFF) << 20);
}
static void sampler(Context& c, uint32_t stage) { const uint32_t s = arg(c, 0); put(c, SAMPLER, stage << 16 | arg(c, 1), rd32(s), rd32(s + 4), rd32(s + 8)); }
OS(GX2SetVertexSampler) { sampler(c, 0); }
OS(GX2SetPixelSampler) { sampler(c, 1); }
static void border(Context& c, uint32_t stage) { put(c, BORDER_COLOR, stage << 16 | arg(c, 0), F(c, 1), F(c, 2), F(c, 3), F(c, 4)); }
OS(GX2SetVertexSamplerBorderColor) { border(c, 0); }
OS(GX2SetPixelSamplerBorderColor) { border(c, 1); }
OS(GX2SetGeometrySamplerBorderColor) { border(c, 2); }

// ---- shaders and their data ----
static uint32_t fetch_size(uint32_t n) { return ((((n + 15) / 16 + 1) * 8 + 15) & ~15u) + n * 16; }
OS(GX2CalcFetchShaderSizeEx) { if (arg(c, 1) || arg(c, 2)) stop(c, "a fetch shader for tessellation"); ret(c, fetch_size(arg(c, 0))); }
// The program is ours: after the console's header size, 4 words for each attribute: location << 16 | buffer,
// offset, format | per copy << 31 | byte order << 28, channels
OS(GX2InitFetchShaderEx) {
  const uint32_t f = arg(c, 0), to = arg(c, 1), n = arg(c, 2), from = arg(c, 3), start = fetch_size(n) - n * 16;
  if (arg(c, 4) || arg(c, 5)) stop(c, "a fetch shader for tessellation");
  fill(c, f, 0, 32); fill(c, to, 0, start);
  uint32_t divisor[2], known = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t a = from + i * 32, p = to + start + i * 16, per_copy = rd32(a + 16), step = rd32(a + 20);
    uint32_t which = 0;
    if (per_copy && step > 1) {                          // how many copies share one value: only two choices per shader
      while (which < known && divisor[which] != step) ++which;
      if (which == known) { if (known == 2) stop(c, "a fetch shader with three divisors"); divisor[known++] = step; }
      ++which;
    }
    wr32(p, rd32(a) << 16 | (rd32(a + 4) & 0xFF) | which << 8); wr32(p + 4, rd32(a + 8));
    wr32(p + 8, (rd32(a + 12) & 0xFFFF) | (rd32(a + 28) & 3) << 28 | (uint32_t)(per_copy != 0) << 31); wr32(p + 12, rd32(a + 24));
  }
  wr32(f + 8, fetch_size(n)); wr32(f + 12, to); wr32(f + 16, n); wr32(f + 20, known);
  for (uint32_t i = 0; i < known; ++i) wr32(f + 24 + i * 4, divisor[i]);
}
OS(GX2SetFetchShader) { const uint32_t f = arg(c, 0); put(c, FETCH_SHADER, rd32(f + 12), rd32(f + 16), rd32(f + 24), rd32(f + 28)); }
OS(GX2SetVertexShader) { put(c, SHADER, 0, arg(c, 0)); }
OS(GX2SetPixelShader) { put(c, SHADER, 1, arg(c, 0)); }
OS(GX2SetGeometryShader) { put(c, SHADER, 2, arg(c, 0)); }
OS(GX2SetShaderModeEx) { put(c, SHADER_MODE, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4), arg(c, 5), arg(c, 6)); }
static void uniforms(Context& c, uint32_t stage) {
  const uint32_t n = arg(c, 1), from = arg(c, 2); uint32_t w[1026];
  // Minus one is GX2's answer when a shader has no uniform of that name. Smash 4 sets it all the same. The console would
  // write far outside the registers a shader can read, so there is nothing to write down. Any other place still counts.
  if (arg(c, 0) == UINT32_MAX) return;
  if (arg(c, 0) + (uint64_t)n > 1024) stop(c, "uniform registers out of range");
  w[0] = head(UNIFORMS, n + 1);
  w[1] = stage << 16 | arg(c, 0);
  for (uint32_t i = 0; i < n; ++i) w[i + 2] = rd32(from + i * 4);
  write_down(c, w, n + 2);
}
OS(GX2SetVertexUniformReg) { uniforms(c, 0); }
OS(GX2SetPixelUniformReg) { uniforms(c, 1); }
static void block(Context& c, uint32_t stage) { put(c, UNIFORM_BLOCK, stage << 16 | arg(c, 0), arg(c, 1), arg(c, 2)); }
OS(GX2SetVertexUniformBlock) { block(c, 0); }
OS(GX2SetPixelUniformBlock) { block(c, 1); }
OS(GX2SetGeometryUniformBlock) { block(c, 2); }
OS(ring_size) { ret(c, arg(c, 0) * 4 * 0x1000); }
OS(GX2SetGeometryShaderInputRingBuffer) { put(c, RING_IN, arg(c, 0), arg(c, 1)); }
OS(GX2SetGeometryShaderOutputRingBuffer) { put(c, RING_OUT, arg(c, 0), arg(c, 1)); }
OS(GX2SetStreamOutBuffer) { put(c, STREAM_BUFFER, arg(c, 0), arg(c, 1)); }
OS(GX2SetStreamOutContext) { put(c, STREAM_CONTEXT, arg(c, 0), arg(c, 1), arg(c, 2)); }
OS(GX2SaveStreamOutContext) { put(c, STREAM_SAVE, arg(c, 0), arg(c, 1)); }
OS(GX2SetStreamOutEnable) { put(c, STREAM_ENABLE, arg(c, 0)); }

// ---- drawing ----
OS(GX2SetAttribBuffer) { put(c, ATTRIBUTES, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3)); }
OS(GX2DrawEx) { put(c, DRAW, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3)); }
OS(GX2DrawIndexedEx) { put(c, DRAW_INDEXED, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4), arg(c, 5)); }
OS(GX2ClearColor) { put(c, CLEAR_COLOR, arg(c, 0), F(c, 1), F(c, 2), F(c, 3), F(c, 4)); }
OS(GX2ClearDepthStencilEx) { put(c, CLEAR_DEPTH, arg(c, 0), F(c, 1), arg(c, 1) & 0xFF, arg(c, 2)); }
OS(GX2ClearBuffersEx) { put(c, CLEAR_BOTH, arg(c, 0), arg(c, 1), F(c, 1), F(c, 2), F(c, 3), F(c, 4), F(c, 5), arg(c, 2) & 0xFF, arg(c, 3)); }
OS(GX2CopySurface) { put(c, COPY_SURFACE, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4), arg(c, 5)); }
OS(GX2ResolveAAColorBuffer) { put(c, RESOLVE, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3)); }
OS(GX2ExpandAAColorBuffer) { put(c, EXPAND_COLOR, arg(c, 0)); }
OS(GX2ExpandDepthBuffer) { put(c, EXPAND_DEPTH, arg(c, 0)); }
OS(GX2ConvertDepthBufferToTextureSurface) { put(c, DEPTH_TO_TEXTURE, arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3)); }
OS(GX2Invalidate) { put(c, INVALIDATE, arg(c, 0), arg(c, 1), arg(c, 2)); }
OS(GX2SetDefaultState) { put(c, DEFAULTS); }
OS(GX2SetContextState) { put(c, CONTEXT, arg(c, 0)); }
OS(GX2SetupContextStateEx) { const uint32_t s = arg(c, 0); fill(c, s, 0, 0xA100); put(c, CONTEXT, s); put(c, DEFAULTS); }

// ---- display lists: one per core at a time ----
OS(GX2BeginDisplayListEx) {
  const uint32_t l = LISTS + c.core * 16;
  if (rd32(l)) stop(c, "a display list begun inside another");
  wr32(l, arg(c, 0)); wr32(l + 4, arg(c, 1)); wr32(l + 8, 0);
}
OS(GX2EndDisplayList) {                                  // returns its size, in steps of 32 bytes
  const uint32_t l = LISTS + c.core * 16, list = rd32(l); uint32_t used = rd32(l + 8);
  if (!list || list != arg(c, 0)) stop(c, "a display list ended that was not begun");
  for (; used & 7; ++used) if ((used + 1) * 4 <= rd32(l + 4)) wr32(list + used * 4, head(PAD, 0));
  wr32(l, 0);
  ret(c, used * 4);
}
OS(GX2CallDisplayList) { put(c, CALL, arg(c, 0), arg(c, 1)); }

// ---- buffers the library allocates with the game's own functions ----
// {flags, size of one, how many, address}
static uint32_t buffer_align(uint32_t flags) { return flags & 0x5C0 ? 0x100 : flags & 0x230 ? 0x40 : 0x100; }
static uint32_t buffer_bytes(uint32_t b) { return rd32(b + 4) * rd32(b + 8); }
OS(GX2RGetBufferAlignment) { ret(c, buffer_align(arg(c, 0))); }
OS(GX2RGetBufferAllocationSize) { ret(c, (buffer_bytes(arg(c, 0)) + 63) & ~63u); }
OS(GX2RCreateBuffer) {
  const uint32_t b = arg(c, 0), flags = rd32(b), f = rd32(GX2R_ALLOC), bytes = (buffer_bytes(b) + 63) & ~63u;
  // The game never sets functions of its own, so the console's default applies: the main heap
  const uint32_t at = f ? call_guest(c, f, flags, bytes, buffer_align(flags)) : heap_alloc(c, rd32(BASE_HEAPS + 4), bytes, (int32_t)buffer_align(flags));
  wr32(b + 12, at); wr32(b, (flags & ~(1u << 30)) | 1u << 29);
  ret(c, at != 0);
}
OS(GX2RCreateBufferUserMemory) { const uint32_t b = arg(c, 0); wr32(b + 12, arg(c, 1)); wr32(b, rd32(b) & ~(3u << 29)); ret(c, 1); }
OS(GX2RDestroyBufferEx) {
  const uint32_t b = arg(c, 0), f = rd32(GX2R_ALLOC + 4);
  if (rd32(b) & 1u << 29) { if (f) call_guest(c, f, rd32(b), rd32(b + 12)); else heap_free(c, rd32(BASE_HEAPS + 4), rd32(b + 12)); }
  wr32(b + 12, 0);
}
OS(GX2RLockBufferEx) { ret(c, rd32(arg(c, 0) + 12)); }
OS(GX2RUnlockBufferEx) { const uint32_t b = arg(c, 0); put(c, INVALIDATE, 0x40, rd32(b + 12), buffer_bytes(b)); }
OS(GX2RSetAttributeBuffer) { const uint32_t b = arg(c, 0), o = arg(c, 3); put(c, ATTRIBUTES, arg(c, 1), buffer_bytes(b) - o, arg(c, 2), rd32(b + 12) + o); }
OS(GX2RDrawIndexed) { const uint32_t b = arg(c, 1); put(c, DRAW_INDEXED, arg(c, 0), arg(c, 3), arg(c, 2), rd32(b + 12) + arg(c, 4) * rd32(b + 4), arg(c, 5), arg(c, 6)); }

// ---- the screen ----
// A frame every 1001/60000 of a second, at moments that do not depend on when anything was called
static uint64_t frame_time(uint64_t n) { return n * sched::TICKS_PER_SECOND * 1001 / 60000; }
static void tell(Context& c, uint32_t kind) { const uint32_t at = CALLBACKS + kind * 8; if (const uint32_t f = rd32(at)) call_guest(c, f, kind, rd32(at + 4)); }
OS(screen_loop) {
  for (;;) {
    for (uint32_t k = 0; k < 2; ++k) while (const uint32_t n = rd32(PENDING + k * 4)) { wr32(PENDING + k * 4, n - 1); tell(c, k); }
    if (rd32(PENDING) | rd32(PENDING + 4)) continue;
    const uint64_t now = sched::now(), n = rd32(VSYNCS);
    if (now < frame_time(n + 1)) { sched::wait(SCREEN_THREAD + 1, frame_time(n + 1) - now); continue; }
    wr32(VSYNCS, (uint32_t)n + 1); wr64(LAST_VSYNC, time_now());
    const uint32_t since = rd32(SINCE_FLIP) + 1;
    wr32(SINCE_FLIP, since);
    if (rd32(READY) && rd32(ASKED) != rd32(SHOWN) && since >= rd32(INTERVAL)) {
      wr32(SHOWN, rd32(SHOWN) + 1); wr64(LAST_FLIP, time_now()); wr32(SINCE_FLIP, 0);
      sched::wake(FLIP_KEY); tell(c, 3);
    }
    sched::wake(VSYNC_KEY);
    if (rd32(READY)) tell(c, 2);
  }
}
static void submitted() { wr64(STAMP, rd64(STAMP) + 1); }
OS(GX2Init) { (void)c; if (rd32(READY)) return; wr32(READY, 1); wr32(ASKED, 0); wr32(SHOWN, 0); wr32(INTERVAL, 1); }
OS(GX2Shutdown) { (void)c; wr32(READY, 0); }
OS(GX2Flush) { put(c, FLUSH); submitted(); }
OS(GX2DrawDone) { put(c, FLUSH); submitted(); ret(c, 1); }
OS(GX2WaitTimeStamp) { ret(c, 1); }
OS(GX2GetLastSubmittedTimeStamp) { ret64(c, rd64(STAMP)); }
OS(GX2SubmitUserTimeStamp) {                             // where, value (r5 and r6), when, tell the game
  const uint32_t at = arg(c, 0), bottom = arg(c, 4) != 0;
  if (rd32(LISTS + c.core * 16)) { put(c, TIME_STAMP, at, arg(c, 2), arg(c, 3), arg(c, 4), arg(c, 5)); return; }
  wr64(at, arg64(c, 2));
  if (arg(c, 5)) { wr32(PENDING + bottom * 4, rd32(PENDING + bottom * 4) + 1); sched::wake(SCREEN_THREAD + 1); }
}
OS(GX2WaitForVsync) { (void)c; sched::wait(VSYNC_KEY); }
OS(GX2SwapScanBuffers) {                                 // the console also stops the game when it is 5 frames ahead
  put(c, SWAP); submitted();
  wr32(ASKED, rd32(ASKED) + 1);
  while (rd32(ASKED) - rd32(SHOWN) > 5) sched::wait(FLIP_KEY);
}
static uint32_t screen(Context& c, uint32_t target) { return SCREENS + (target & 3 ? 0 : target & 12 ? 32 : (stop(c, "an unknown screen"), 0)); }
OS(GX2WaitForFreeScanBuffer) {                           // free: not on the screen and not waiting for it
  const uint32_t n = std::max(rd32(screen(c, arg(c, 0)) + 20), 2u);
  while (rd32(ASKED) - rd32(SHOWN) > n - 2) sched::wait(FLIP_KEY);
}
OS(GX2GetSwapStatus) {
  const uint32_t a = arg(c, 0), b = arg(c, 1), f = arg(c, 2), v = arg(c, 3);
  if (a) wr32(a, rd32(ASKED)); if (b) wr32(b, rd32(SHOWN)); if (f) wr64(f, rd64(LAST_FLIP)); if (v) wr64(v, rd64(LAST_VSYNC));
}
OS(GX2SetSwapInterval) { if (arg(c, 0) < 20) wr32(INTERVAL, arg(c, 0)); }
OS(GX2GetSwapInterval) { ret(c, rd32(INTERVAL)); }
OS(GX2SetEventCallback) { if (arg(c, 0) < 5) { const uint32_t at = CALLBACKS + arg(c, 0) * 8; wr32(at, arg(c, 1)); wr32(at + 4, arg(c, 2)); } }
OS(GX2GetGPUTimeout) { ret(c, 1000); }
OS(GX2SampleBottomGPUCycle) { wr64(arg(c, 0), ~0ull); }  // "no time measured": the game then does not lower its resolution
OS(GX2GPUTimeToCPUTime) { ret64(c, 0); }
OS(GX2TempGetGPUVersion) { ret(c, 2); }
OS(GX2GetSystemTVScanMode) { ret(c, 7); }                // 1080p
OS(GX2CopyColorBufferToScanBuffer) {
  const uint32_t b = arg(c, 0);
  put(c, TO_SCREEN, rd32(b + S_IMAGE), rd32(b + S_WIDTH), rd32(b + S_HEIGHT), rd32(b + S_PITCH), rd32(b + S_MODE), rd32(b + S_SWIZZLE), rd32(b + 0x78), rd32(b + S_FORMAT), arg(c, 1));
}
static surface::Layout screen_layout(uint32_t wide, uint32_t high, uint32_t format) { return surface::layout({surface::D2, wide, high, 1, format, 0, 0, false, false}, 1, 3, 0); }
static void tv_size(uint32_t mode, uint32_t& wide, uint32_t& high) {
  static const uint16_t size[6][2] = {{0, 0}, {640, 480}, {854, 480}, {1280, 720}, {1280, 720}, {1920, 1080}};
  wide = mode < 6 ? size[mode][0] : 0; high = mode < 6 ? size[mode][1] : 0;
}
static uint32_t screen_bytes(uint32_t wide, uint32_t high, uint32_t format, uint32_t buffers) {
  const surface::Layout l = screen_layout(wide, high, format);
  const uint32_t one = l.align ? (l.image_size + l.align - 1) / l.align * l.align : l.image_size;
  return one * buffers - (one - l.image_size);
}
OS(GX2CalcTVSize) {
  uint32_t w, h; const uint32_t mode = arg(c, 0); tv_size(mode, w, h);
  wr32(arg(c, 3), screen_bytes(w, h, arg(c, 1), (mode < 3 ? 4 : arg(c, 2)) * (mode == 4 ? 2 : 1))); wr32(arg(c, 4), 0);
}
OS(GX2CalcDRCSize) { const bool on = arg(c, 0) != 0; wr32(arg(c, 3), screen_bytes(on ? 854 : 0, on ? 480 : 0, arg(c, 1), arg(c, 2))); wr32(arg(c, 4), 0); }
static void set_screen(Context& c, uint32_t s, uint32_t w, uint32_t h) { const uint32_t v[6] = {arg(c, 0), arg(c, 1), w, h, arg(c, 3), arg(c, 4)}; for (int i = 0; i < 6; ++i) wr32(s + i * 4, v[i]); }
OS(GX2SetTVBuffer) { uint32_t w, h; tv_size(arg(c, 2), w, h); set_screen(c, SCREENS, w, h); }
OS(GX2SetDRCBuffer) { set_screen(c, SCREENS + 32, arg(c, 2) ? 854 : 0, arg(c, 2) ? 480 : 0); }
static uint64_t scan_offset(uint32_t s, uint32_t size, uint32_t align) {
  align = std::max(align, 1u);
  const uint64_t stride = (uint64_t(size) + align - 1) / align * align;
  return rd32(ASKED) % std::max(rd32(s + 20), 1u) * stride;
}
bool active_scan(uint32_t target, uint32_t (&fields)[9]) {
  if (!(target & 15)) return false;
  const uint32_t s = SCREENS + (target & 3 ? 0 : 32);
  const uint32_t width = rd32(s + 8), height = rd32(s + 12), format = rd32(s + 16);
  if (!width || !height || !rd32(s) || !surface::bits(format)) return false;
  const auto l = screen_layout(width, height, format);
  const uint64_t offset = scan_offset(s, l.image_size, l.align);
  if (!l.image_size || offset + l.image_size > rd32(s + 4) || rd32(s) + offset > UINT32_MAX) return false;
  const uint32_t words[9] = {rd32(s) + (uint32_t)offset, width, height, l.pitch, l.mode, l.swizzle, 0, format, target};
  std::copy_n(words, 9, fields);
  return true;
}
OS(GX2GetCurrentScanBuffer) {                            // the one the next swap will show, as a color buffer to draw in
  const uint32_t s = screen(c, arg(c, 0)), b = arg(c, 1), w = rd32(s + 8), h = rd32(s + 12), f = rd32(s + 16);
  fill(c, b, 0, 0x9C);
  wr32(b, surface::D2); wr32(b + S_WIDTH, w); wr32(b + S_HEIGHT, h); wr32(b + S_DEPTH, 1); wr32(b + S_MIPS, 1); wr32(b + S_FORMAT, f); wr32(b + S_USE, 3); wr32(b + 0x7C, 1);
  calc_surface(b);
  wr32(b + S_USE, 11); wr32(b + S_IMAGE, rd32(s) + (uint32_t)scan_offset(s, rd32(b + S_SIZE), rd32(b + S_ALIGN)));
  color_regs(b);
}
OS(GX2MarkScanBufferCopied) { put(c, TO_SCREEN, 0, 0, 0, 0, 0, 0, 0, 0, arg(c, 0)); }     // all zero: the buffer above, already drawn
OS(GX2SetDRCConnectCallback) { const uint32_t f = arg(c, 1), slot = arg(c, 0); if (f) call_guest(c, f, slot, slot == 0); ret(c, 0); }
OS(nothing) { (void)c; }

void init_gx2(Context& c) {
  fill(c, GX2_STATE, 0, views::END - GX2_STATE);
  if (!make_thread(c, SCREEN_THREAD, native(screen_loop), 0, 0, STACKS + 8 * STACK_STEP, 0x10000, -1, 2)) stop(c, "no room for the screen's thread");
  sched::resume(SCREEN_THREAD);
}

#define E(n) {#n, n}
#define E3(n) E(GX2Init##n##Reg), E(GX2Set##n##Reg), E(GX2Set##n)
static const Entry list[] = {E3(AlphaTest), E3(AlphaToMask), E3(BlendConstantColor), E3(BlendControl), E3(ColorControl), E3(DepthStencilControl), E3(StencilMask), E3(LineWidth), E3(PointSize),
  E3(PointLimits), E3(PolygonControl), E3(PolygonOffset), E3(Scissor), E3(Viewport), E(GX2SetDepthOnlyControl), E(GX2SetCullOnlyControl), E(GX2SetTargetChannelMasks), E(GX2SetRasterizerClipControl),
  E(GX2SetRasterizerClipControlEx), E(GX2SetPrimitiveRestartIndex), E(GX2SetSpecialState), E(GX2SetTessellation), E(GX2SetMinTessellationLevel), E(GX2SetMaxTessellationLevel),
  E(GX2CalcSurfaceSizeAndAlignment), E(GX2GetSurfaceFormatBits), E(GX2SurfaceIsCompressed), E(GX2GetSurfaceMipPitch), E(GX2GetSurfaceMipSliceSize), E(GX2GetSurfaceSwizzleOffset), E(GX2GetSurfaceSwizzle),
  E(GX2AllocateTilingApertureEx), E(GX2FreeTilingAperture),
  E(GX2SetSurfaceSwizzle), {"GX2CalcDepthBufferHiZInfo", small_helper}, {"GX2CalcColorBufferAuxInfo", small_helper}, E(GX2InitColorBufferRegs), E(GX2InitDepthBufferRegs), E(GX2InitDepthBufferHiZEnable),
  E(GX2SetColorBuffer), E(GX2SetDepthBuffer), E(GX2InitTextureRegs), E(GX2SetVertexTexture), E(GX2SetPixelTexture), E(GX2InitSampler), E(GX2InitSamplerBorderType), E(GX2InitSamplerClamping),
  E(GX2InitSamplerXYFilter), E(GX2InitSamplerZMFilter), E(GX2InitSamplerLOD), E(GX2SetVertexSampler), E(GX2SetPixelSampler), E(GX2SetVertexSamplerBorderColor), E(GX2SetPixelSamplerBorderColor),
  E(GX2SetGeometrySamplerBorderColor), E(GX2CalcFetchShaderSizeEx), E(GX2InitFetchShaderEx), E(GX2SetFetchShader), E(GX2SetVertexShader), E(GX2SetPixelShader), E(GX2SetGeometryShader), E(GX2SetShaderModeEx),
  E(GX2SetVertexUniformReg), E(GX2SetPixelUniformReg), E(GX2SetVertexUniformBlock), E(GX2SetPixelUniformBlock), E(GX2SetGeometryUniformBlock), {"GX2CalcGeometryShaderInputRingBufferSize", ring_size},
  {"GX2CalcGeometryShaderOutputRingBufferSize", ring_size}, E(GX2SetGeometryShaderInputRingBuffer), E(GX2SetGeometryShaderOutputRingBuffer), E(GX2SetStreamOutBuffer), E(GX2SetStreamOutContext),
  E(GX2SaveStreamOutContext), E(GX2SetStreamOutEnable), E(GX2SetAttribBuffer), E(GX2DrawEx), E(GX2DrawIndexedEx), E(GX2ClearColor), E(GX2ClearDepthStencilEx), E(GX2ClearBuffersEx), E(GX2CopySurface),
  E(GX2ResolveAAColorBuffer), E(GX2ExpandAAColorBuffer), E(GX2ExpandDepthBuffer), E(GX2ConvertDepthBufferToTextureSurface), E(GX2Invalidate), E(GX2SetDefaultState), E(GX2SetContextState),
  E(GX2SetupContextStateEx), E(GX2BeginDisplayListEx), E(GX2EndDisplayList), E(GX2CallDisplayList), {"GX2DirectCallDisplayList", GX2CallDisplayList}, E(GX2RGetBufferAlignment), E(GX2RGetBufferAllocationSize),
  E(GX2RCreateBuffer), E(GX2RCreateBufferUserMemory), E(GX2RDestroyBufferEx), E(GX2RLockBufferEx), E(GX2RUnlockBufferEx), {"GX2RInvalidateBuffer", GX2RUnlockBufferEx}, E(GX2RSetAttributeBuffer), E(GX2RDrawIndexed),
  E(GX2Init), E(GX2Shutdown), E(GX2Flush), E(GX2DrawDone), E(GX2WaitTimeStamp), E(GX2GetLastSubmittedTimeStamp), E(GX2SubmitUserTimeStamp), E(GX2WaitForVsync), E(GX2SwapScanBuffers), E(GX2WaitForFreeScanBuffer),
  E(GX2GetSwapStatus), E(GX2SetSwapInterval), E(GX2GetSwapInterval), E(GX2SetEventCallback), E(GX2GetGPUTimeout), E(GX2SampleBottomGPUCycle), E(GX2GPUTimeToCPUTime), E(GX2TempGetGPUVersion),
  E(GX2GetSystemTVScanMode), E(GX2CopyColorBufferToScanBuffer), E(GX2CalcTVSize), E(GX2CalcDRCSize), E(GX2SetTVBuffer), E(GX2SetDRCBuffer), E(GX2GetCurrentScanBuffer), E(GX2MarkScanBufferCopied),
  E(GX2SetDRCConnectCallback), {"GX2SetTVEnable", nothing}, {"GX2SetDRCEnable", nothing}, {"GX2SetTVScale", nothing}, {"GX2SetDRCScale", nothing}, {"GX2DebugTagUserString", nothing}, {"GX2DebugTagUserStringVA", nothing}};
const Module gx2_module = {"gx2", list, sizeof list / sizeof *list};
}  // namespace os
