// What happens to a pixel after its shader: tests, blending, masks, and targets used again as textures.
// Real GX2 entry points, synthetic shaders and pictures. Every expected color is worked out by hand.
// With --card everything is drawn on the graphics card through Vulkan instead, and must come out the same. One step of
// 255 is allowed there: cards may round either way.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../../runtime/gfx/draw_bridge.h"
#include "../../runtime/gfx/lines.h"
#include "../../runtime/gfx/vulkan_draw.h"
#include "../../runtime/gfx/retile_spirv.h"
#include <cmath>
#include "../../runtime/driver/pictures.h"
#include "../../runtime/os/os.h"
#include "../../runtime/state/save.h"
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <memory>
#include <random>
#include <string>
#include <tuple>
#include <vector>

// pictures.h now reaches the Windows SDK through movement_files.h.
// Leave the SDK annotations out of the synthetic shader fixtures.
#ifdef _WIN32
#undef near
#undef far
#undef small
#undef OUT
#endif

namespace {
using gfx::DrawIssue;
using os::wr32;
constexpr uint32_t BASE = 0x10020000, COLOR = BASE, SECOND = BASE + 0x100, DEPTH = BASE + 0x200, TEX = BASE + 0x300,
                   VS = BASE + 0x400, PS = BASE + 0x600, PROG = BASE + 0x800, ATTRS = BASE + 0xA00, STREAM = BASE + 0xB00,
                   FETCH = BASE + 0xC00, VERTS = BASE + 0xD00, VIEW = BASE + 0xE00, SAMP = BASE + 0xE80, TABLE = BASE + 0xEC0,
                   IMAGE = 0x19000000, IMAGE2 = 0x19010000, ZIMAGE = 0x19020000;
unsigned checks = 0, failures = 0;
gfx::Card* card = nullptr;
int steps = 0;                                           // how far off a channel may be, for formats whose own steps are coarse
bool same(uint32_t a, uint32_t b) {
  for (int i = 0; i < 32; i += 8) if (std::abs(int(a >> i & 255) - int(b >> i & 255)) > std::max(steps, card ? 1 : 0)) return false;
  return true;
}
void check(bool ok, const std::string& what) {
  ++checks;
  if (!ok) { ++failures; std::fprintf(stderr, "FAIL %s\n", what.c_str()); }
}
uint32_t call(const char* name, std::initializer_list<uint32_t> args = {}, std::initializer_list<double> floats = {}) {
  const auto fn = os::function("gx2", name);
  if (!fn) { std::fprintf(stderr, "no %s\n", name); std::exit(2); }
  ppc::Context c{};
  c.r[1] = 0x10080000;                                   // room for the arguments that do not fit in registers
  unsigned r = 3, f = 1, extra = 0;
  for (auto a : args) { if (r <= 10) c.r[r++] = a; else wr32(c.r[1] + 8 + 4 * extra++, a); }
  for (auto v : floats) c.f[f++].ps0 = v;
  fn(c, ppc::g_memory);
  return c.r[3];
}
void set(uint32_t at, std::initializer_list<uint32_t> words) { for (auto w : words) { wr32(at, w); at += 4; } }
void floats(uint32_t at, std::initializer_list<float> v) { for (auto f : v) { wr32(at, std::bit_cast<uint32_t>(f)); at += 4; } }
void code(uint32_t at, uint32_t a, uint32_t b) { set(PROG + at * 8, {ppc::swapped(a), ppc::swapped(b)}); }

constexpr uint32_t SIDE = 8;
constexpr uint32_t DONE = 40u << 23, END = 1u << 21, XYZW = 0 | 1u << 3 | 2u << 6 | 3u << 9;
struct Color { float r, g, b, a; };
struct Corner { float x, y, z, w; };

void surface_at(uint32_t at, uint32_t format, uint32_t mode, uint32_t image, uint32_t use) {
  for (uint32_t i = 0; i < 0x100; i += 4) wr32(at + i, 0);
  set(at, {surface::D2, SIDE, SIDE, 1, 1, format, 0, use, 0, image, 0, 0, mode});
  set(at + 0x74, {0, 0, 1});
  call("GX2CalcSurfaceSizeAndAlignment", {at});
}
void color_at(uint32_t at, uint32_t image, uint32_t format = 0x1A, uint32_t mode = 2) {
  surface_at(at, format, mode, image, 2);
  call("GX2InitColorBufferRegs", {at});
}

// One bridge with a cleared 8x8 target, a passthrough vertex shader and a pixel shader that returns the vertex color.
struct Stage {
  gfx::DrawBridge bridge;
  explicit Stage(Color back = {0, 0, 0, 1}, uint32_t format = 0x1A) {
    bridge.use(card);
    if (!bridge.attach()) { std::fputs("a bridge is still attached\n", stderr); std::exit(2); }
    color_at(COLOR, IMAGE, format);
    color_at(SECOND, IMAGE2);
    call("GX2ClearColor", {COLOR}, {back.r, back.g, back.b, back.a});
    call("GX2SetColorBuffer", {COLOR, 0});
    floats(VIEW, {4, 4, -4, 4, .5f, .5f});
    call("GX2SetViewportReg", {VIEW});
    call("GX2SetScissor", {0, 0, SIDE, SIDE});
    call("GX2SetColorControl", {0xCC, 0, 0, 1});
    call("GX2SetTargetChannelMasks", {15, 0, 0, 0, 0, 0, 0, 0});
    call("GX2SetVertexShader", {VS});
    call("GX2SetPixelShader", {PS});
    call("GX2SetFetchShader", {FETCH});
    call("GX2SetAttribBuffer", {0, 32 * 6, 32, VERTS});
    plain();
  }
  static void plain() {
    set(PS + 0x10, {1, 5}); set(PS + 0xA4, {8, PROG + 64 * 8, 0}); set(PS + 0xD0, {0, 0});
    code(64, 0, DONE | END | XYZW);
  }
  // Draws a triangle strip over these corners in one color.
  void strip(std::initializer_list<Corner> corners, Color c) {
    uint32_t at = VERTS;
    for (const auto& p : corners) { floats(at, {p.x, p.y, p.z, p.w, c.r, c.g, c.b, c.a}); at += 32; }
    call("GX2DrawEx", {6, (uint32_t)corners.size(), 0, 1});
  }
  // The whole target at one depth: 0 is near, 1 is far.
  void full(Color c, float depth = .5f) {
    const float z = depth * 2 - 1;
    strip({{-1, 1, z, 1}, {-1, -1, z, 1}, {1, 1, z, 1}, {1, -1, z, 1}}, c);
  }
  void left(Color c, float depth = .5f) {
    const float z = depth * 2 - 1;
    strip({{-1, 1, z, 1}, {-1, -1, z, 1}, {0, 1, z, 1}, {0, -1, z, 1}}, c);
  }
  const std::vector<uint32_t>* screen(uint32_t from = COLOR) {
    call("GX2CopyColorBufferToScanBuffer", {from, 1});
    const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)};               // the real call would wait for a screen nobody runs here
    bridge.submit(swap, 1);
    const auto* i = bridge.presented(1);
    return i ? &i->rgba : nullptr;
  }
  void expect(uint32_t left_color, uint32_t right_color, const std::string& what, uint32_t from = COLOR) {
    const auto* p = screen(from);
    if (!p) { check(false, what + ": no picture, " + (bridge.render_error() ? bridge.render_error() : "no reason")); return; }
    bool ok = p->size() == SIDE * SIDE;
    for (uint32_t i = 0; ok && i < p->size(); ++i) ok = same((*p)[i], i % SIDE < SIDE / 2 ? left_color : right_color);
    if (!ok) std::fprintf(stderr, "  got %08X and %08X\n", (*p)[0], (*p)[SIDE - 1]);
    check(ok, what);
  }
  void refused(const std::string& reason) {
    check(!screen() && bridge.render_error() && reason == bridge.render_error(),
          "refused by name: " + reason + (bridge.render_error() ? std::string(", got ") + bridge.render_error() : ""));
  }
};
void depth_buffer(uint32_t format, uint32_t stencil = 0, uint32_t which = 3, double z = 1) {
  surface_at(DEPTH, format, 4, ZIMAGE, 4);
  call("GX2InitDepthBufferRegs", {DEPTH});
  call("GX2ClearDepthStencilEx", {DEPTH, stencil, which}, {z});
  call("GX2SetDepthBuffer", {DEPTH});
}

constexpr Color RED{1, 0, 0, 1}, GREEN{0, 1, 0, 1}, BLUE{0, 0, 1, 1};
constexpr uint32_t R = 0xFF0000FF, G = 0x00FF00FF, B = 0x0000FFFF, K = 0x000000FF;

void depth() {
  for (uint32_t format : {5u, 0x11u, 0x811u, 0x80Eu, 0x81Cu}) {
    const auto name = "depth format " + std::to_string(format);
    Stage s;
    depth_buffer(format);
    call("GX2SetDepthOnlyControl", {1, 1, 1});                       // less
    s.left(RED, .25f); s.full(GREEN, .5f);
    s.expect(R, G, name + ": farther pixels stay hidden");
    s.full(BLUE, .25f);
    s.expect(R, B, name + ": equal is not less");
    call("GX2SetDepthOnlyControl", {1, 0, 3});                       // less or equal, without writing
    s.full(GREEN, .25f); s.full(RED, .25f);
    s.expect(R, R, name + ": test without write");
    call("GX2SetDepthOnlyControl", {1, 0, 1}); s.full(BLUE, .1f);    // nearer, but leaves no depth behind
    call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(GREEN, .2f);
    s.expect(G, G, name + ": nothing was written");
    call("GX2SetDepthOnlyControl", {1, 1, 4});                       // greater
    s.full(BLUE, .75f);
    s.expect(B, B, name + ": greater");
  }
  { Stage s; depth_buffer(0x11, 0, 3, .5); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(RED, .75f); s.left(GREEN, .25f);
    s.expect(G, K, "cleared to a middle depth"); }
  { Stage s; depth_buffer(0x11); call("GX2SetDepthOnlyControl", {1, 1, 1}); call("GX2SetColorControl", {0xCC, 0, 0, 0});
    s.left(RED, .25f); call("GX2SetColorControl", {0xCC, 0, 0, 1}); s.full(GREEN, .5f);
    s.expect(K, G, "depth is written with color writes off"); }
  { Stage s; call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(RED); s.refused(gfx::explain(DrawIssue::DepthTarget)); }
  { Stage s; depth_buffer(0x11); wr32(DEPTH + 0x7C, 2); call("GX2SetDepthBuffer", {DEPTH});                // two slices at once
    call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(RED); s.refused("depth target with several slices"); }
  { Stage s; depth_buffer(0x11, 0, 2); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(RED); s.refused("no matching depth target"); }
}
void stencil() {
  // test, write, how, stencil, both sides, function, pass, depth fail, fail, then the same four for the back
  auto rules = [](uint32_t how, uint32_t pass, uint32_t fail) {
    call("GX2SetDepthStencilControl", {0, 0, 7, 1, 0, how, pass, 0, fail, 7, 0, 0, 0});
  };
  { Stage s; depth_buffer(0x11, 0);
    call("GX2SetStencilMask", {0xFF, 0xFF, 5, 0xFF, 0xFF, 5});
    rules(7, 2, 0); s.left(RED);                                     // always, replace with 5
    rules(2, 0, 0); s.full(GREEN);                                   // only where it is 5
    s.expect(G, K, "stencil replace, then equal");
    call("GX2SetStencilMask", {0xFF, 0xFF, 0, 0xFF, 0xFF, 0});
    rules(2, 3, 5); s.full(BLUE);                                    // equal 0: right. Left is inverted to 250
    s.expect(G, B, "stencil keeps the other half");
    call("GX2SetStencilMask", {0xF0, 0xFF, 0xF7, 0xFF, 0xFF, 0});
    rules(2, 0, 0); s.full(RED);                                     // 0xF7 and 0xFA are equal under 0xF0
    s.expect(R, B, "stencil test mask and inverted value"); }
  { Stage s; depth_buffer(0x11, 255);
    call("GX2SetStencilMask", {0xFF, 0x0F, 0, 0xFF, 0xFF, 0});
    rules(7, 6, 0); s.left(RED);                                     // 255 + 1 wraps to 0, only the low half is written
    call("GX2SetStencilMask", {0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0});
    rules(2, 0, 0); s.full(GREEN);
    s.expect(G, K, "stencil wrap and write mask"); }
  { Stage s; depth_buffer(5);
    call("GX2SetStencilMask", {0xFF, 0xFF, 0, 0xFF, 0xFF, 0});
    rules(7, 0, 0); s.full(RED); s.refused("no stencil in the depth target"); }
}
void blending() {
  // target, color source, color dest, how, separate alpha, alpha source, alpha dest, how
  auto rule = [](uint32_t src, uint32_t dst, uint32_t how, uint32_t separate = 0, uint32_t as = 0, uint32_t ad = 0, uint32_t ah = 0) {
    call("GX2SetColorControl", {0xCC, 1, 0, 1});
    call("GX2SetBlendControl", {0, src, dst, how, separate, as, ad, ah});
  };
  const Color gray{100 / 255.f, 200 / 255.f, 0, 1};
  { Stage s(gray); rule(4, 5, 0); s.left({1, 0, 0, .6f});            // 0.6 red over (100, 200, 0): 193, 80, 0; alpha .36 + .4
    s.expect(0xC15000C2, 0x64C800FF, "source alpha over"); }
  { Stage s(gray); rule(1, 1, 0); s.left({.8f, .1f, .2f, 0});        // 204 + 100 stops at 255; 25.5 + 200; 51
    s.expect(0xFFE233FF, 0x64C800FF, "additive, limited to one"); }
  { Stage s(gray); rule(1, 1, 4); s.left({.2f, 1, 0, 0});            // old minus new: 100 - 51, 200 - 255
    s.expect(0x310000FF, 0x64C800FF, "reverse subtract, limited to zero"); }
  { Stage s(gray); rule(1, 1, 1); s.left({1, 1, 1, 1});              // new minus old
    s.expect(0x9B37FF00, 0x64C800FF, "subtract"); }
  { Stage s(gray); rule(8, 0, 0); s.left({.5f, .5f, .5f, 1});        // multiply: 50, 100, 0
    s.expect(0x326400FF, 0x64C800FF, "multiply by the old color"); }
  { Stage s(gray); rule(1, 1, 3); s.left({.2f, 1, .4f, .5f}); s.expect(0x64FF66FF, 0x64C800FF, "maximum"); }
  { Stage s(gray); rule(1, 1, 2); s.left({.2f, 1, .4f, .2f}); s.expect(0x33C80033, 0x64C800FF, "minimum"); }
  { Stage s(gray); rule(1, 0, 0, 1, 0, 1, 0); s.left({.2f, .4f, .6f, 0});
    s.expect(0x336699FF, 0x64C800FF, "separate alpha rule"); }
  { Stage s(gray); rule(13, 14, 0); call("GX2SetBlendConstantColor", {}, {.5, .25, 1, 1}); s.left({1, 1, 1, 1});
    s.expect(0xB2D6FFFF, 0x64C800FF, "blend with a fixed color"); }   // 177.5, 213.75, 255
  {
    Stage s;
    rule(13, 0, 0);
    const Color white{1, 1, 1, 1};
    call("GX2SetScissor", {0, 0, 4, 8});
    call("GX2SetBlendConstantColor", {}, {1, 0, 0, 1});
    s.full(white);
    s.full(white);
    call("GX2SetScissor", {4, 0, 4, 8});
    call("GX2SetBlendConstantColor", {}, {0, 1, 0, 1});
    s.full(white);
    s.expect(R, G, "scissor and constant changes after repeated draws");
    // Reading the result submits the previous commands. The following
    // draw must set the same scissor and constants on a fresh buffer.
    s.full({1, .5f, 1, 1});
    s.expect(R, 0x008000FFu, "dynamic state on a fresh command buffer");
    call("GX2SetScissor", {0, 0, 4, 8});
    call("GX2SetBlendConstantColor", {}, {0, 0, 1, 1});
    s.full(white);
    s.expect(0x0000FFFFu, 0x008000FFu, "dynamic state after submission and rebinding");
  }
  { Stage s(gray); rule(13, 14, 0); s.full(RED); s.refused("blend color never set"); }
  { Stage s(gray); rule(15, 0, 0); s.full(RED); s.refused("unsupported blend equation"); }
  { Stage s(gray); rule(4, 5, 3); s.full(RED); s.refused("minimum or maximum blend with factors"); }
  { Stage s(gray); call("GX2SetTargetChannelMasks", {2, 0, 0, 0, 0, 0, 0, 0}); s.left({1, 1, 1, 0});
    s.expect(0x64FF00FF, 0x64C800FF, "green channel only"); }
  { Stage s(gray); call("GX2SetColorControl", {0x66, 0, 0, 1}); s.full(RED); s.refused("unsupported logic operation"); }
  { Stage s; call("GX2SetAlphaTest", {1, 4}, {.5}); s.full({1, 0, 0, .5f}); s.left({0, 1, 0, .6f});
    s.expect(0x00FF0099, K, "alpha test, greater"); }
  if (const char* mode = std::getenv("S4_FIXED_COVERAGE"); mode && !std::strcmp(mode, "1")) {
    Stage s;
    call("GX2SetAlphaToMask", {1, 0});
    s.full({1, 0, 0, .49f});
    s.left({0, 1, 0, .5f});
    s.expect(0x00FF0080, K, "single sample threshold includes one half");
    call("GX2SetAlphaTest", {1, 4}, {.75});
    s.full({1, 0, 0, .6f});
    s.expect(0x00FF0080, K, "coverage also requires the guest alpha test");
    call("GX2SetAlphaToMask", {0, 0});
    call("GX2SetAlphaTest", {0, 7}, {0});
    s.full({1, 0, 0, .25f});
    s.expect(0xFF000040, 0xFF000040, "disabling coverage restores normal output");
  }
}
void sides() {
  auto cull = [](uint32_t face, uint32_t front, uint32_t back) { call("GX2SetCullOnlyControl", {face, front, back}); };
  // full() goes top left, bottom left, top right: counterclockwise as seen on the screen.
  { Stage s; cull(0, 0, 1); s.full(RED); s.expect(R, R, "both halves of a front strip, back culled"); }
  { Stage s; cull(0, 1, 0); s.full(RED); s.expect(K, K, "front culled"); }
  { Stage s; cull(1, 0, 1); s.full(RED); s.expect(K, K, "clockwise is front: this strip is the back"); }
  { Stage s; cull(1, 1, 0); s.full(RED); s.expect(R, R, "clockwise is front, front culled"); }
  { Stage s; call("GX2SetPolygonControl", {0, 0, 0, 1, 1, 1, 0, 0, 0}); s.full(RED); s.refused("polygons drawn as points or lines"); }
}
void limits() {
  // A floor that goes from in front of the viewer to behind. With w = depth, the part in front covers the lower half.
  { Stage s; s.strip({{-1, -1, 1, 2}, {1, -1, 1, 2}, {-1, -1, -3, -2}, {1, -1, -3, -2}}, RED);
    const auto* p = s.screen();
    check(p != nullptr, std::string("floor behind the viewer is cut: ") + (s.bridge.render_error() ? s.bridge.render_error() : "drawn"));
    if (p) {
      unsigned top = 0, bottom = 0;
      for (uint32_t i = 0; i < p->size(); ++i) ((i / SIDE < SIDE / 2) ? top : bottom) += (*p)[i] == R;
      check(!top && bottom, "nothing from behind shows up above the horizon");
    } }
  // A direct triangle list starts after one unrelated vertex. A
  // converted strip on either side must not leak its indices into the list.
  { Stage s; s.full(RED);
    call("GX2SetAttribBuffer", {0, 7 * 32, 32, VERTS});
    uint32_t where = VERTS + 32;
    for (const Corner& c : {Corner{-1, 1, 0, 1}, {-1, -1, 0, 1}, {1, 1, 0, 1},
                            {1, 1, 0, 1}, {-1, -1, 0, 1}, {1, -1, 0, 1}}) {
      floats(where, {c.x, c.y, 0, 1, 0, 1, 0, 1});
      where += 32;
    }
    call("GX2DrawEx", {4, 6, 1, 1});
    s.left(RED);
    s.expect(R, G, "direct list with nonzero first vertex between strips"); }
  // Only four vertices are read, even when the binding exceeds a ring segment.
  { Stage s; call("GX2SetAttribBuffer", {0, 128u << 20, 32, VERTS});
    s.full(GREEN); s.expect(G, G, "small draw from a large vertex allocation"); }
  // On signed targets, 1 - (-1) must not double the background.
  { Stage s; color_at(SECOND, 0x19050000, 0x219); call("GX2SetColorBuffer", {SECOND, 0});
    s.full({.25f, 0, 0, 1});
    call("GX2SetColorControl", {0xCC, 1, 0, 1});
    call("GX2SetBlendControl", {0, 1, 5, 0, 0, 0, 0, 0});
    call("GX2SetTargetChannelMasks", {7, 0, 0, 0, 0, 0, 0, 0});
    s.full({0, 0, 0, -1});
    s.left({0, 0, 0, .5f});
    std::vector<uint64_t> pixels;
    bool ok = s.bridge.surfaces().inspect(SECOND, pixels) && pixels.size() == SIDE * SIDE;
    for (size_t k = 0; ok && k < pixels.size(); ++k) {
      const int red = int(pixels[k] & 1023);
      ok = std::abs(red - (k % SIDE < SIDE / 2 ? 64 : 128)) <= 1 && (pixels[k] >> 30) == 1;
    }
    check(ok, "signed inverse source alpha preserves background and masked alpha"); }
  // A distant projected corner must not discard the visible part of the draw.
  { Stage s; s.strip({{-65536, 1, 0, 1}, {-65536, -1, 0, 1}, {0, 1, 0, 1}, {0, -1, 0, 1}}, RED);
    s.expect(R, K, "left edge beyond the raster guard band"); }
  { Stage s; s.strip({{-1, 65536, 0, 1}, {-1, -65536, 0, 1}, {1, 65536, 0, 1}, {1, -65536, 0, 1}}, GREEN);
    s.expect(G, G, "both vertical edges beyond the raster guard band"); }
  { Stage s; call("GX2SetRasterizerClipControl", {1, 1}); s.left(RED, -.5f); s.full(GREEN, 1.5f); s.expect(K, K, "outside the depth range"); }
  { Stage s; call("GX2SetRasterizerClipControl", {1, 0}); s.left(RED, -.5f); s.expect(R, K, "depth limits off"); }
  { Stage s; call("GX2SetRasterizerClipControlEx", {1, 1, 1});        // depth 0 to w
    s.strip({{-1, 1, .1f, 1}, {-1, -1, .1f, 1}, {0, 1, .1f, 1}, {0, -1, .1f, 1}}, RED);
    s.strip({{0, 1, -.1f, 1}, {0, -1, -.1f, 1}, {1, 1, -.1f, 1}, {1, -1, -.1f, 1}}, GREEN);
    s.expect(R, K, "half depth range"); }
}
// The pixel shader samples TEX at the vertex color's x and y.
void sampling(uint32_t image, uint32_t format = 0x1A, uint32_t mode = 2, uint32_t height = SIDE, uint32_t use = 1, uint32_t mips = 1, uint32_t mip_image = 0) {
  surface_at(TEX, format, mode, image, use);
  wr32(TEX + 8, height); wr32(TEX + 16, mips); wr32(TEX + 44, mip_image);
  call("GX2CalcSurfaceSizeAndAlignment", {TEX});
  set(TEX + 0x74, {0, mips, 0, 1, 0x00010203});
  call("GX2InitTextureRegs", {TEX});
  call("GX2SetPixelTexture", {TEX, 0});
  call("GX2InitSampler", {SAMP, 2, 0});
  call("GX2SetPixelSampler", {SAMP, 0});
  set(PS + 0xA4, {32, PROG + 64 * 8, 0}); set(PS + 0xD0, {1, TABLE}); set(TABLE, {0, 1, 0});
  code(64, 2, 1u << 23);
  code(65, 0, DONE | END | XYZW);
  code(66, 16, XYZW << 9 | 3u << 28);
  code(67, 1u << 23, 0);
}
void textured_full(Stage& s, float times = 1) {                      // corners carry their own coordinates
  const float t = times, v[4][8] = {{-1, 1, 0, 1, 0, 0, 0, 1}, {-1, -1, 0, 1, 0, t, 0, 1}, {1, 1, 0, 1, t, 0, 0, 1}, {1, -1, 0, 1, t, t, 0, 1}};
  for (int i = 0; i < 4; ++i) for (int k = 0; k < 8; ++k) wr32(VERTS + i * 32 + k * 4, std::bit_cast<uint32_t>(v[i][k]));
  call("GX2DrawEx", {6, 4, 0, 1});
  (void)s;
}
// One texel anywhere in a texture changes, and the game says so.
void one_texel() {
  constexpr uint32_t PAPER = 0x19070000;
  Stage s;
  for (uint32_t i = 0; i < 64; ++i) wr32(PAPER + i * 4, ppc::swapped(R));
  sampling(PAPER, 0x1A, 2); textured_full(s); s.expect(R, R, "a texture of one color");
  // Unrelated writes on the same page must not hide a subsequent texel
  // write. Keep all three draws before the next swap.
  auto probe = [&](uint32_t color, unsigned expected) {
    for (uint32_t i = 0; i < 2; ++i) {
      wr32(PAPER + 512 + i * 4, color + i);
      textured_full(s);
    }
    wr32(PAPER + 5 * 4, ppc::swapped(color));
    textured_full(s);
    unsigned green = 0;
    const auto* pixels = s.screen();
    if (pixels) for (auto x : *pixels) green += same(x, ppc::swapped(G));
    check(pixels && green == expected, "unannounced small texture change after two same-page writes");
  };
  state::forget();
  state::save(13);
  const auto red = s.bridge.moment();
  probe(G, 1);
  check(state::load(13), "restore before unannounced texture change");
  s.bridge.back_to(red);
  textured_full(s);
  s.expect(R, R, "restored small texture is red on the first draw");
  state::forget();
  probe(G, 1);
  probe(R, 0);
  for (const uint32_t at : {0u, 5u, 18u, 40u, 63u}) {
    wr32(PAPER + at * 4, ppc::swapped(G)); call("GX2Invalidate", {0x42, PAPER, 256}); textured_full(s);
    unsigned green = 0;
    if (const auto* p = s.screen()) for (const auto x : *p) green += same(x, ppc::swapped(G));
    check(green == 1, "one changed texel is seen, wherever it is");
    wr32(PAPER + at * 4, ppc::swapped(R)); call("GX2Invalidate", {0x42, PAPER, 256});
  }
}
// Lists of indices in all four forms, against the same triangles without indices
void index_lists() {
  std::mt19937 random(5);
  auto corner = [&](uint32_t at, const std::array<float, 8>& v) { floats(at, {v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]}); };
  for (unsigned round = 0; round < 40; ++round) {
    const uint32_t type = std::array{0u, 1u, 4u, 9u}[round & 3], corners = 3 * (1 + random() % 12), base = round % 3 ? 0 : 2;
    std::vector<std::array<float, 8>> v(24);
    for (auto& c : v) c = {float(random() % 17) / 8 - 1, float(random() % 17) / 8 - 1, 0, 1, float(random() % 2), float(random() % 2), float(random() % 2), 1};
    std::vector<uint32_t> index(corners);
    uint32_t most = 0;
    for (auto& i : index) { i = random() % (24 - base); most = std::max(most, i + base); }
    std::vector<uint32_t> want;
    { Stage s; for (uint32_t i = 0; i < corners; ++i) corner(VERTS + i * 32, v[index[i] + base]);
      call("GX2SetAttribBuffer", {0, 32 * corners, 32, VERTS}); call("GX2DrawEx", {4, corners, 0, 1}); if (const auto* p = s.screen()) want = *p; }
    Stage s;
    for (uint32_t i = 0; i < 24; ++i) corner(VERTS + i * 32, v[i]);
    call("GX2SetAttribBuffer", {0, 32 * 24, 32, VERTS});
    for (uint32_t i = 0; i < corners; ++i) for (uint32_t k = 0, n = type & 1 ? 4 : 2; k < n; ++k) *ppc::span(STREAM + 0x40 + i * n + k, 1, true) = uint8_t(index[i] >> 8 * (type < 2 ? k : n - 1 - k));
    call("GX2SetPrimitiveRestartIndex", {round & 4 ? 0xFFFFFFFF : 0xFFFF}); call("GX2DrawIndexedEx", {4, corners, type, STREAM + 0x40, base, 1});
    const auto* p = s.screen();
    check(p && !want.empty() && *p == want && s.bridge.last() && s.bridge.last()->draw.max_vertex == most, "a list of indices, form " + std::to_string(type));
    const uint32_t bad = random() % corners;                         // and a restart inside of it is refused wherever it is
    for (uint32_t k = 0, n = type & 1 ? 4 : 2; k < n; ++k) *ppc::span(STREAM + 0x40 + bad * n + k, 1, true) = 0xFF;
    call("GX2SetPrimitiveRestartIndex", {type & 1 ? 0xFFFFFFFF : 0xFFFF}); call("GX2DrawIndexedEx", {4, corners, type, STREAM + 0x40, base, 1}); s.refused("restart inside primitive list");
  }
}
// A texture that the game writes in every frame, while another one keeps its bytes and a third goes back and forth
void written_every_frame() {
  gfx::Card* const other = card;
  std::string why;
  const std::unique_ptr<gfx::Card> mine(card ? gfx::open_vulkan(why, true) : nullptr);     // its report is about these frames alone
  card = mine.get();
  constexpr uint32_t PAPER = 0x19080000, STILL = 0x19081000, TWO = 0x19082000;
  Stage s;
  auto paint = [](uint32_t at, uint32_t c) { for (uint32_t i = 0; i < 64; ++i) wr32(at + i * 4, ppc::swapped(c)); call("GX2Invalidate", {0x42, at, 256}); };
  paint(STILL, B);
  for (uint32_t frame = 0; frame < 40; ++frame) {
    const uint32_t c = 0xFF0000FF | (frame * 6 + 3) << 16 | (255 - frame * 5) << 8, both = frame & 1 ? R : G;
    paint(PAPER, c); paint(TWO, both);
    for (const auto& [at, seen] : {std::pair{PAPER, c}, std::pair{STILL, uint32_t(B)}, std::pair{TWO, both}}) {
      sampling(at, 0x1A, 2); textured_full(s);
      const auto* p = s.screen();
      check(p && std::all_of(p->begin(), p->end(), [&, want = seen](uint32_t x) { return x == ppc::swapped(want); }), "a texture written in every frame, frame " + std::to_string(frame));
    }
  }
  if (card) check(card->report().find(", 0.00 textures sent into an old one") == std::string::npos, "old textures are used again");
  card = other;
}
void reuse() {
  { for (uint32_t i = 0; i < 64; ++i) wr32(IMAGE + i * 4, B);
    Stage s; s.full(RED);
    call("GX2Invalidate", {0x40, IMAGE, 16});
    for (uint32_t i : {0u, 32u}) wr32(IMAGE + i * 4, G);
    call("GX2Invalidate", {0x40, IMAGE, 16});
    call("GX2Invalidate", {0x40, IMAGE + 128, 32});
    call("GX2SetColorBuffer", {SECOND, 0});
    sampling(IMAGE); textured_full(s);
    const auto* p = s.screen(SECOND);
    check(p && p->size() == 64 && std::count(p->begin(), p->end(), G) == 2 &&
          std::count(p->begin(), p->end(), B) == 14 && std::count(p->begin(), p->end(), R) == 48,
          "CPU edits replace two cache lines and leave the rendered texture intact"); }
  { Stage s; s.left(RED);                                            // draw into the first, then use it as a texture
    call("GX2Invalidate", {0x12, IMAGE, 256});                       // color and texture caches, not the CPU
    call("GX2ClearColor", {SECOND}, {0, 0, 1, 1});
    call("GX2SetColorBuffer", {SECOND, 0});
    sampling(IMAGE); textured_full(s);
    s.expect(R, K, "a finished target used as a texture", SECOND); }
  { Stage s; color_at(TEX, 0x19050000, 0x1A, 4);                      // rows with padding: textures get a copy without it
    for (const auto& [tint, seen] : {std::pair{RED, R}, std::pair{GREEN, G}, std::pair{BLUE, B}}) {
      color_at(TEX, 0x19050000, 0x1A, 4); call("GX2SetColorBuffer", {TEX, 0}); Stage::plain(); s.full(tint);
      call("GX2SetColorBuffer", {COLOR, 0}); sampling(0x19050000, 0x1A, 4, SIDE, 2); textured_full(s);
      s.expect(seen, seen, "a target drawn again between two uses as a texture"); } }
  { Stage s; sampling(IMAGE); textured_full(s); s.refused("texture overlaps a target being drawn"); }
  { Stage s; s.left(RED); call("GX2ClearColor", {SECOND}, {0, 0, 1, 1}); call("GX2SetColorBuffer", {SECOND, 0});
    // The same bytes as plain rows. The first eight of a tile are x 0 to 3 of rows 0 and 1: all in the red half.
    sampling(IMAGE, 0x1A, 1, 1); textured_full(s);
    s.expect(R, R, "one surface seen with another layout", SECOND); }
  { Stage s; depth_buffer(0x80E); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(RED, .5f);
    call("GX2SetDepthOnlyControl", {0, 0, 0});
    call("GX2ClearColor", {SECOND}, {0, 0, 1, 1}); call("GX2SetColorBuffer", {SECOND, 0});
    sampling(ZIMAGE, 0x1A, 4); textured_full(s);                     // 0.5 is 0x3F000000, lowest byte first
    s.expect(0x0000003F, 0x0000003F, "the bytes of a depth buffer", SECOND); }
  { Stage s; depth_buffer(0x80E); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.left(RED, .25f);
    call("GX2SetDepthOnlyControl", {0, 0, 0});
    call("GX2ClearColor", {SECOND}, {0, 0, 1, 1}); call("GX2SetColorBuffer", {SECOND, 0});
    sampling(ZIMAGE, 0x80E, 4, SIDE, 4); textured_full(s);
    s.expect(0x400000FF, R, "a depth buffer as a texture", SECOND);
    wr32(SAMP, os::rd32(SAMP) | 1u << 26);                           // compare: reference less than depth
    call("GX2SetPixelSampler", {SAMP, 0});
    code(66, 24, XYZW << 9 | 3u << 28); code(67, 1u << 23 | 1u << 29, 0);   // reference is the coordinate y, 1/16 to 15/16
    textured_full(s);
    const auto* p = s.screen(SECOND);
    bool ok = p;
    for (uint32_t i = 0; ok && i < 64; ++i) ok = (*p)[i] == ((i / 8 + .5f) / 8 < (i % 8 < 4 ? .25f : 1.f) ? R : K);
    check(ok, "depth comparison in the sampler"); }
  { Stage s; s.left(RED); surface_at(SECOND, 0x1A, 1, IMAGE2, 2); call("GX2InitColorBufferRegs", {SECOND});
    call("GX2CopySurface", {COLOR, 0, 0, SECOND, 0, 0});
    s.full(GREEN);                                                   // later drawing must not reach the copy
    s.expect(R, K, "copy to another tile layout, kept apart", SECOND); s.expect(G, G, "source after the copy"); }
  { Stage s; surface_at(SECOND, 0x1A, 1, IMAGE2, 2); call("GX2InitColorBufferRegs", {SECOND});
    const uint32_t pitch = os::rd32(SECOND + 60);                    // wider than the picture in this layout
    for (uint32_t i = 0; i < 64; ++i) wr32(IMAGE2 + (i / 8 * pitch + i % 8) * 4, i % 8 < 4 ? 0x11223344 : 0x55667788);
    color_at(TEX, 0x19040000);
    call("GX2CopySurface", {SECOND, 0, 0, TEX, 0, 0});
    for (uint32_t i = 0; i < pitch * 8; ++i) wr32(IMAGE2 + i * 4, 0);  // the guest uses its memory again
    s.expect(0x11223344, 0x55667788, "copy of a picture from guest memory", TEX);
    for (uint32_t i = 0; i < 64; ++i) check(!os::rd32(0x19040000 + i * 4), "the copy is not written to guest memory"); }
  { Stage s; call("GX2CopySurface", {COLOR, 1, 0, SECOND, 0, 0}); check(!s.screen(), "copy of a mipmap is refused"); }
  { Stage s; s.left(RED); call("GX2ResolveAAColorBuffer", {COLOR, SECOND, 0, 0}); s.full(GREEN);
    s.expect(R, K, "resolve without antialiasing is a copy", SECOND); }
  { Stage s; depth_buffer(0x80E); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.left(RED, .25f); call("GX2ExpandDepthBuffer", {DEPTH});
    surface_at(SECOND, 0x80E, 1, 0x19050000, 1); call("GX2ConvertDepthBufferToTextureSurface", {DEPTH, SECOND, 0, 0});
    s.full(GREEN, .1f); call("GX2SetDepthOnlyControl", {0, 0, 0});
    sampling(0x19050000, 0x80E, 1); textured_full(s);
    s.expect(0x400000FF, R, "depth buffer copied to a texture"); }
}
void ten_bits() {
  {
  Stage s({0, 0, 0, 1}, 0x19);
  s.left({600 / 1023.f, 1, 1 / 1023.f, 1 / 3.f});                    // values 8 bits cannot hold
  call("GX2SetColorControl", {0xCC, 1, 0, 1}); call("GX2SetBlendControl", {0, 1, 1, 0, 0, 0, 0, 0});
  s.left({1 / 1023.f, 0, 1 / 1023.f, 1 / 3.f});                      // 601, 1023, 2, 2
  call("GX2SetColorControl", {0xCC, 0, 0, 1});
  const auto* d = s.bridge.last();
  check(d && ((d->bindings.color[0].info >> 2) & 63) == 0x19, "ten-bit target bound");
  call("GX2ClearColor", {SECOND}, {0, 0, 1, 1});
  call("GX2SetColorBuffer", {SECOND, 0});
  sampling(IMAGE, 0x19); textured_full(s);
  s.expect(0x96FF00AA, K, "ten-bit target, blended, then a texture", SECOND);   // 601/1023 is 149.8
  }
  { Stage s; surface_at(TEX, 0x19, 1, 0x19040000, 2);               // red 1023, blue 1 as the chip stores them
    const uint32_t pitch = os::rd32(TEX + 60);
    for (uint32_t i = 0; i < 64; ++i) wr32(0x19040000 + (i / 8 * pitch + i % 8) * 4, i % 8 < 4 ? 0xFF0310C0 : 0x000000C0);
    color_at(DEPTH, ZIMAGE, 0x19);
    call("GX2CopySurface", {TEX, 0, 0, DEPTH, 0, 0});
    sampling(ZIMAGE, 0x19); textured_full(s);
    s.expect(R, K, "ten-bit copy from guest memory, then a texture"); }
  Stage t({0, 0, 0, 1}, 0x19);
  call("GX2CopyColorBufferToScanBuffer", {COLOR, 1});
  check(!t.bridge.presented(1), "a ten-bit screen copy is still refused");
}
// The game rarely clears: it draws over what is there.
void without_clear() {
  { Stage s; color_at(TEX, 0x19050000);
    for (uint32_t i = 0; i < 64; ++i) wr32(0x19050000 + i * 4, 0x11223344);
    call("GX2SetColorBuffer", {TEX, 0}); s.left(RED);
    s.expect(R, 0x11223344, "first draw to memory nobody cleared", TEX);
    check(os::rd32(0x19050000) == 0x11223344, "and that memory stays as it was"); }
  { Stage s; surface_at(DEPTH, 0x80E, 4, ZIMAGE, 4); call("GX2InitDepthBufferRegs", {DEPTH});
    for (uint32_t i = 0; i < 0x2000; i += 4) wr32(ZIMAGE + i, 0x0000003F);                    // 0.5 in the chip's byte order
    call("GX2SetDepthBuffer", {DEPTH}); call("GX2SetDepthOnlyControl", {1, 1, 1});
    s.full(RED, .75f); s.left(GREEN, .25f);
    for (uint32_t i = 0; i < 0x2000; i += 4) wr32(ZIMAGE + i, 0);
    s.expect(G, K, "depth from memory nobody cleared"); }
  // The same for 24 bits with a stencil: 0x800000 is half way, and as a small float 0xE00000 is. Stencil 5.
  for (const auto& [format, bytes] : std::initializer_list<std::pair<uint32_t, uint32_t>>{{0x11, 0x00008005}, {0x811, 0x0000E005}}) {
    Stage s; surface_at(DEPTH, format, 4, ZIMAGE, 4); call("GX2InitDepthBufferRegs", {DEPTH});
    for (uint32_t i = 0; i < 0x2000; i += 4) wr32(ZIMAGE + i, bytes);
    call("GX2SetDepthBuffer", {DEPTH}); call("GX2SetDepthOnlyControl", {1, 1, 1});
    s.full(RED, .51f); s.left(GREEN, .49f);
    call("GX2SetStencilMask", {0xFF, 0, 5, 0xFF, 0, 5}); call("GX2SetDepthStencilControl", {0, 0, 7, 1, 0, 2, 0, 0, 0, 7, 0, 0, 0});
    s.strip({{0, 1, 0, 1}, {0, -1, 0, 1}, {1, 1, 0, 1}, {1, -1, 0, 1}}, BLUE);
    for (uint32_t i = 0; i < 0x2000; i += 4) wr32(ZIMAGE + i, 0);
    s.expect(G, B, "depth and stencil from memory nobody cleared, format " + std::to_string(format)); }
  { Stage s; s.full(RED);                                            // the same memory as a ten-bit target, and back
    color_at(TEX, IMAGE, 0x19); call("GX2SetColorBuffer", {TEX, 0}); s.left({1, 1, 1, 1});
    call("GX2SetColorBuffer", {COLOR, 0}); call("GX2SetTargetChannelMasks", {1, 0, 0, 0, 0, 0, 0, 0}); s.left(BLUE);
    s.expect(0x00FFFFFF, R, "one memory under two formats in turn"); }
  { Stage s; color_at(TEX, IMAGE + 0x80); call("GX2SetColorBuffer", {TEX, 0}); s.full(RED);
    call("GX2SetColorBuffer", {COLOR, 0}); s.left(GREEN);            // the lower half of the first was drawn over
    const auto* p = s.screen();
    bool ok = p;
    for (uint32_t i = 0; ok && i < 64; ++i) ok = (*p)[i] == (i % 8 < 4 ? G : i / 8 < 4 ? K : R);
    check(ok, "surfaces that share part of their memory"); }
}
void formats() {
  { Stage s; color_at(TEX, 0x19050000, 0x820);                       // half floats hold more than one
    call("GX2ClearColor", {TEX}, {2, .5, 0, 1}); call("GX2SetColorBuffer", {TEX, 0});
    call("GX2SetColorControl", {0xCC, 1, 0, 1}); call("GX2SetBlendControl", {0, 1, 1, 0, 0, 0, 0, 0});
    s.left({-1.5f, .25f, 0, 0});                                     // 0.5, 0.75
    call("GX2SetColorControl", {0xCC, 0, 0, 1});
    call("GX2SetColorBuffer", {COLOR, 0}); sampling(0x19050000, 0x820); textured_full(s);
    s.expect(0x80BF00FF, 0xFF8000FF, "half-float target, unlimited blending, then a texture"); }
  { Stage s; color_at(TEX, 0x19050000, 0x816); call("GX2SetColorBuffer", {TEX, 0}); s.left({.5f, 1, .25f, 0}); s.strip({{0, 1, 0, 1}, {0, -1, 0, 1}, {1, 1, 0, 1}, {1, -1, 0, 1}}, {-1, 0, 1, 0});
    call("GX2SetColorBuffer", {COLOR, 0}); sampling(0x19050000, 0x816); textured_full(s);
    s.expect(0x80FF40FF, B, "11, 11 and 10 bit floats, no sign, alpha one"); }
  { Stage s; color_at(TEX, 0x19050000, 7); call("GX2ClearColor", {TEX}, {0, 0, 0, 0}); call("GX2SetColorBuffer", {TEX, 0}); s.left({.2f, .4f, 1, 1});
    call("GX2SetColorBuffer", {COLOR, 0}); sampling(0x19050000, 7); textured_full(s);
    s.expect(0x336600FF, K, "two channels"); }
  { Stage s; color_at(TEX, 0x19050000, 0x41A); call("GX2ClearColor", {TEX}, {0, 0, 0, 1}); call("GX2SetColorBuffer", {TEX, 0});
    s.left({.5f, 1, .0031308f, .5f});                                // linear 0.5 is stored as 188
    call("GX2SetColorBuffer", {COLOR, 0}); sampling(0x19050000); textured_full(s);
    s.expect(0xBCFF0A80, K, "sRGB target seen as plain bytes"); }
  { Stage s; color_at(TEX, 0x19050000, 0x41A); call("GX2ClearColor", {TEX}, {0, 0, 0, 1}); call("GX2SetColorBuffer", {TEX, 0});
    s.left({.5f, 1, 0, 1});
    call("GX2SetColorControl", {0xCC, 1, 0, 1}); call("GX2SetBlendControl", {0, 1, 1, 0, 0, 0, 0, 0}); s.full({.25f, 0, .5f, 0});
    call("GX2SetColorControl", {0xCC, 0, 0, 1});
    call("GX2SetColorBuffer", {COLOR, 0}); sampling(0x19050000, 0x41A); textured_full(s);
    const auto* p = s.screen();                                      // 188 back is .5029: sums come from the linear values
    auto near = [](uint32_t a, uint32_t b) { for (int i = 0; i < 32; i += 8) if (std::abs(int(a >> i & 255) - int(b >> i & 255)) > 1) return false; return true; };
    check(p && near((*p)[0], 0xBFFF80FF) && near((*p)[7], 0x400080FF), "sRGB target blends linear colors, and its texture is linear"); }
  { Stage s; color_at(TEX, 0x19050000, 0x41A); call("GX2ClearColor", {TEX}, {.5, 0, 0, 1}); s.refused("sRGB clear to a color other than black or white"); }
}
// ALU words: result = register * 0.5 + 0.5, so numbers from -1 to 1 can be seen on a screen.
void show_signs() {
  set(PS + 0xA4, {80, PROG + 64 * 8, 0});
  code(64, 4, 1u << 23); code(65, 6, 8u << 26 | 3u << 18); code(66, 0, DONE | END | XYZW);
  code(68, 16, XYZW << 9 | 3u << 28); code(69, 1u << 23, 0);
  for (uint32_t k = 0; k < 4; ++k) code(70 + k, k << 10 | 252u << 13 | (k == 3) << 31, 252 | 16u << 13 | k << 29);
}
// Numbers from -1 to 1. Shown as v/2 + 1/2: -1 is 0, 0 is 128, 1 is 255.
void scene_history() {
  for (unsigned scenario = 0; scenario < 4; ++scenario) {
    Stage s;
    s.bridge.keep_going();
    auto& scan = s.bridge.surfaces();
    scan.prevent_light_feedback = scenario != 0;
    constexpr uint32_t scene = 0x19050000;
    color_at(SECOND, scene, 0x219);
    call("GX2SetColorBuffer", {SECOND, 0});
    s.full(RED);
    sampling(IMAGE, 0x21A);
    call("GX2SetColorControl", {0xCC, 1, 0, 1});
    call("GX2SetBlendControl", {0, 1, 5, 0, 0, 0, 0, 0});
    call("GX2SetTargetChannelMasks", {scenario == 2 ? 15u : 7u, 0, 0, 0, 0, 0, 0, 0});
    s.strip({{-1,1,0,1}, {-1,-3,0,1}, {3,1,0,1}}, GREEN);
    Stage::plain();
    call("GX2SetTargetChannelMasks", {15, 0, 0, 0, 0, 0, 0, 0});
    call("GX2SetColorControl", {0xCC, 0, 0, 1});
    s.left(RED);
    const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)};
    s.bridge.submit(swap, 1);
    if (scenario == 3) call("GX2ClearColor", {SECOND}, {0, 1, 0, 1});
    s.left(GREEN);
    s.left(BLUE);
    check(scan.scene_clears == unsigned(scenario == 1) && !s.bridge.draws_left_out(),
          "only the preview resets an uncleared signed RGB composite, once per swap");
  }
  if (!card) return;
  for (bool enabled : {false, true}) {
    Stage s;
    s.bridge.keep_going();
    auto& scan = s.bridge.surfaces();
    scan.clear_signed_scene = enabled;
    color_at(TEX, 0x19050000, 0x219);
    call("GX2SetColorBuffer", {TEX, 0});
    s.full(RED);
    const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)};
    s.bridge.submit(swap, 1);
    s.left(GREEN);
    s.left(BLUE);
    std::vector<uint64_t> pixels;
    auto right_is = [&](unsigned channel, float expected) {
      return s.bridge.inspect(TEX, pixels) && pixels.size() >= SIDE &&
             gfx::color::unpack(gfx::color::RGB10A2, pixels[SIDE - 1], true)[channel] == expected;
    };
    check(right_is(0, enabled ? 0.f : 1.f), "only the diagnostic drops signed scene history");
    check(scan.scene_clears == unsigned(enabled), "only one signed scene clear per swap");
    s.bridge.submit(swap, 1);
    call("GX2ClearColor", {TEX}, {0, 1, 0, 1});
    s.left(RED);
    check(right_is(1, 1.f) && scan.scene_clears == unsigned(enabled), "preserve the game's explicit clear");
    call("GX2SetColorBuffer", {COLOR, 0});
    s.full(RED);
    s.bridge.submit(swap, 1);
    s.left(GREEN);
    s.expect(G, R, "the diagnostic preserves unsigned surfaces");
  }
}
void signs() {
  steps = 2;                                                         // a step of 1/127, seen at half its size, twice in a row
  for (uint32_t format : {0x21Au, 0x219u, 0x21Fu}) {
    const auto name = " with signs, format " + std::to_string(format);
    auto start = [&](Stage& s, double r, double g, double b) {
      color_at(TEX, 0x19050000, format); call("GX2ClearColor", {TEX}, {r, g, b, 1}); call("GX2SetColorBuffer", {TEX, 0}); (void)s; };
    auto finish = [&](Stage& s, uint32_t l, uint32_t r, const std::string& what) {
      call("GX2SetColorControl", {0xCC, 0, 0, 1}); call("GX2SetColorBuffer", {COLOR, 0}); sampling(0x19050000, format); show_signs(); textured_full(s);
      s.expect(l, r, what + name); };
    if (format == 0x219) {
      Stage s;
      start(s, -1, .5, 0);
      s.full({-1, .5f, 0, 1});
      // Evict the signed target, then restore it for a partial draw.
      // Both the untouched half and the overwritten half must survive.
      for (uint32_t i = 0; i < gfx::color_surfaces + 1; ++i) {
        color_at(SECOND, 0x19060000 + 0x1000 * i);
        call("GX2ClearColor", {SECOND}, {0, 0, 0, 1});
      }
      call("GX2SetColorBuffer", {TEX, 0});
      s.left({-.5f, 1, -3, 1});
      finish(s, 0x40FF00FF, 0x00BF80FF, "signed RGB10A2 restored before partial draw");
    }
    { Stage s; start(s, -1, .5, 0); s.left({-.5f, 1, -3, 1}); finish(s, 0x40FF00FF, 0x00BF80FF, "clear and draw"); }
    { Stage s; start(s, -1, .5, 0); call("GX2SetColorControl", {0xCC, 1, 0, 1}); call("GX2SetBlendControl", {0, 1, 1, 0, 0, 0, 0, 0});
      s.left({.5f, -1, -.5f, 0}); s.left({.25f, -1, 1, 0});            // -0.25; -1 where it stops; 0.5
      finish(s, 0x6000BFFF, 0x00BF80FF, "add"); }
    { Stage s; start(s, -1, .5, 0); call("GX2SetColorControl", {0xCC, 1, 0, 1}); call("GX2SetBlendControl", {0, 1, 5, 0, 0, 0, 0, 0});
      s.left({.25f, 0, -.25f, .5f}); s.left({.25f, 0, -.25f, .5f});    // over, twice: -0.25 then 0.125; 0.25, 0.125; -0.25, -0.375
      finish(s, 0x8F8F50FF, 0x00BF80FF, "blend over twice"); }
  }
  { Stage s; color_at(TEX, 0x19050000, 0x21A); call("GX2ClearColor", {TEX}, {-1, 1, 0, 1}); call("GX2SetColorBuffer", {TEX, 0}); s.left({-.5f, 0, .5f, 1});
    call("GX2SetColorBuffer", {COLOR, 0}); sampling(0x19050000); textured_full(s);
    s.expect(0xC000407F, 0x817F007F, "a target with signs seen as plain bytes"); }
  { Stage s; color_at(TEX, 0x19050000); call("GX2ClearColor", {TEX}, {1, 0, 0, 1}); call("GX2SetColorBuffer", {TEX, 0}); s.left({.25f, .5f, 0, 1});    // 0x40, 0x80
    color_at(TEX, 0x19050000, 0x21A); call("GX2SetColorBuffer", {TEX, 0}); call("GX2SetTargetChannelMasks", {4, 0, 0, 0, 0, 0, 0, 0}); s.left({0, 0, -1, 0});
    call("GX2SetTargetChannelMasks", {15, 0, 0, 0, 0, 0, 0, 0}); call("GX2SetColorBuffer", {COLOR, 0}); sampling(0x19050000); textured_full(s);
    s.expect(0x408081FF, R, "plain bytes, then one channel drawn with signs"); }
  { Stage s; sampling(0x19050000, 0x235, 1);                          // BC5 with signs: red -1 and 1, green 0.5
    for (uint32_t i = 0; i < 0x1000; i += 16) set(0x19050000 + i, {0x817F0000, 0, 0x40400000, 0});
    show_signs(); textured_full(s);
    s.expect(0x00C080FF, 0x00C080FF, "a compressed texture with signs");
    for (uint32_t i = 0; i < 0x1000; i += 4) wr32(0x19050000 + i, 0); }
  steps = 0;
}
// Ten bits with signs have an alpha of -1, 0 or 1. A card draws them in a wider format, which must not show.
void coarse_alpha() {
  bool exact = true;
  for (int n = -32768; n <= 32767; ++n) {
    auto reference = [&](int scale) -> uint32_t {
      if (n == -32768) return 0x8000;
      const long narrow = std::lround(double(n) * scale / 32767);
      return uint16_t(std::lround(double(narrow) * 32767 / scale));
    };
    const auto pair = gfx::retile::rounded_snorm(uint16_t(n));
    if ((pair & 65535) != reference(511) || (pair >> 16) != reference(1)) exact = false;
  }
  check(exact, "all signed 16-bit codes round through both RGB10 and A2, including both negative endpoints");
  constexpr uint32_t GLOW = 0x19050000, SCENE = 0x19058000;
  constexpr uint32_t ALPHA = (3u | 3u << 3 | 3u << 6 | 5u << 9) << 9 | 3u << 28;                 // the texture's alpha as a gray
  for (const auto& [alpha, seen] : {std::pair{.6f, 0xFFFFFFFFu}, std::pair{.4f, 0x000000FFu}}) {
    const auto name = ", drawn with " + std::to_string(alpha);
    // What a texture says about it
    { Stage s; color_at(TEX, GLOW, 0x219); call("GX2SetColorBuffer", {TEX, 0}); s.full({0, 0, 0, alpha});
      call("GX2SetColorBuffer", {COLOR, 0}); sampling(GLOW, 0x219); code(66, 16, ALPHA); textured_full(s);
      s.expect(seen, seen, "an alpha of one bit and a sign" + name); }
    // The same when it is blended in
    { Stage s; color_at(TEX, GLOW, 0x219); call("GX2ClearColor", {TEX}, {0, 0, 0, 0}); call("GX2SetColorBuffer", {TEX, 0});
      call("GX2SetColorControl", {0xCC, 1, 0, 1}); call("GX2SetBlendControl", {0, 1, 1, 0, 0, 0, 0, 0}); s.full({0, 0, 0, alpha});
      call("GX2SetColorControl", {0xCC, 0, 0, 1}); call("GX2SetColorBuffer", {COLOR, 0}); sampling(GLOW, 0x219);
      code(66, 16, ALPHA); textured_full(s);
      s.expect(seen, seen, "also when it was blended" + name); }
    // A light laid over a scene that nobody clears: with an alpha between the two it would pile up from frame to frame
    { Stage s; color_at(TEX, GLOW, 0x219); call("GX2SetColorBuffer", {TEX, 0}); s.full({.25f, .125f, 0, alpha});
      color_at(SECOND, SCENE, 0x219); call("GX2ClearColor", {SECOND}, {0, 0, 0, 1}); call("GX2SetColorBuffer", {SECOND, 0}); sampling(GLOW, 0x219);
      call("GX2SetColorControl", {0xCC, 1, 0, 1}); call("GX2SetBlendControl", {0, 1, 5, 0, 0, 0, 0, 0}); call("GX2SetTargetChannelMasks", {7, 0, 0, 0, 0, 0, 0, 0});
      for (int i = 0; i < 3; ++i) textured_full(s);
      call("GX2SetColorControl", {0xCC, 0, 0, 1}); call("GX2SetTargetChannelMasks", {15, 0, 0, 0, 0, 0, 0, 0}); call("GX2SetColorBuffer", {COLOR, 0});
      sampling(SCENE, 0x219); textured_full(s);
      const uint32_t want = alpha > .5f ? 0x402000FF : 0xC06000FF;
      s.expect(want, want, "three times the same light" + name); }
  }
}
void small_formats() {
  struct Case { uint32_t format, bytes, texel, want; const char* what; };
  for (const auto& c : {Case{0x0B, 2, 0xA05F, 0xFF5500AA, "four bits each"}, Case{0x08, 2, 0x041F, 0xFF8200FF, "5, 6 and 5 bits"},
                        Case{0x0A, 2, 0x83F0, 0x84FF00FF, "5 bits and one of alpha"}, Case{0x02, 1, 0x3F, 0xFF3300FF, "two of four bits"}}) {
    Stage s; sampling(0x19050000, c.format, 1);
    for (uint32_t i = 0; i < 0x1000; i += 4) wr32(0x19050000 + i, ppc::swapped(c.bytes == 1 ? c.texel * 0x01010101 : c.texel * 0x10001));
    textured_full(s); s.expect(c.want, c.want, c.what);
    for (uint32_t i = 0; i < 0x1000; i += 4) wr32(0x19050000 + i, 0); }
  // Depth buffers of every kind as textures: seen as they are, while they go on being tested, and compared.
  for (const auto& [format, texture] : std::initializer_list<std::pair<uint32_t, uint32_t>>{{5, 5}, {0x11, 0x11}, {0x811, 0x811}, {0x80E, 0x80E}, {0x81C, 0x81C}}) {
    const auto name = ", depth format " + std::to_string(format);
    Stage s; depth_buffer(format); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.left(RED, .25f);
    call("GX2SetDepthOnlyControl", {1, 0, 7});                       // still in use, but not written
    sampling(ZIMAGE, texture, 4, SIDE, 4); textured_full(s);
    s.expect(0x400000FF, R, "the depth buffer in use as a texture" + name);
    call("GX2SetDepthOnlyControl", {0, 0, 0});
    wr32(SAMP, os::rd32(SAMP) | 1u << 26); call("GX2SetPixelSampler", {SAMP, 0});
    code(66, 24, XYZW << 9 | 3u << 28); code(67, 1u << 23 | 1u << 29, 0);
    textured_full(s);
    const auto* p = s.screen();
    bool ok = p;
    for (uint32_t i = 0; ok && i < 64; ++i) ok = (*p)[i] == ((i / 8 + .5f) / 8 < (i % 8 < 4 ? .25f : 1.f) ? R : K);
    check(ok, "and compared" + name + (s.bridge.render_error() ? std::string(": ") + s.bridge.render_error() : "")); }
  { Stage s; depth_buffer(5); call("GX2SetDepthOnlyControl", {1, 1, 1}); sampling(ZIMAGE, 5, 4, SIDE, 4); textured_full(s);
    s.refused("texture overlaps a target being drawn"); }
}
// A cube of 8x8 sides, looked up the way shaders do: the CUBE instruction, a division, and a sample.
void cubes() {
  auto cube = [](uint32_t image, uint32_t mode, bool linear) {
    for (uint32_t i = 0; i < 0x100; i += 4) wr32(TEX + i, 0);
    set(TEX, {surface::CUBE, SIDE, SIDE, 6, 1, 0x1A, 0, 3, 0, image, 0, 0, mode});
    call("GX2CalcSurfaceSizeAndAlignment", {TEX});
    set(TEX + 0x74, {0, 1, 0, 6, 0x00010203});
    call("GX2InitTextureRegs", {TEX}); call("GX2SetPixelTexture", {TEX, 0});
    call("GX2InitSampler", {SAMP, 2, linear ? 1u : 0u}); call("GX2SetPixelSampler", {SAMP, 0});
    set(PS + 0xA4, {112, PROG + 64 * 8, 0}); set(PS + 0xD0, {1, TABLE}); set(TABLE, {3, 1, 0});
    code(64, 6, 8u << 26 | 7u << 18); code(65, 4, 1u << 23); code(66, 1u << 15, DONE | END | XYZW);
    code(68, 16 | 1u << 16, 1 | XYZW << 9 | 3u << 28 | 15u << 28);
    code(69, 1u << 20 | 0u << 23 | 3u << 26, 0);                       // y, x, w: across, down, side
    constexpr uint32_t first[] = {2, 2, 0, 1}, second[] = {1, 0, 2, 2};
    for (uint32_t k = 0; k < 4; ++k) code(70 + k, first[k] << 10 | second[k] << 23 | (k == 3) << 31, 1u << 4 | 82u << 7 | 1u << 21 | k << 29);
    code(74, 1 | 2u << 10 | 1u << 31, 1u | 1u << 4 | 102u << 7 | 2u << 21);        // 1 / |major|, in the fifth unit
    for (uint32_t k = 0; k < 2; ++k) code(75 + k, 1 | k << 10 | 255u << 13 | (k == 1) << 31, 253 | 16u << 13 | 1u << 21 | k << 29);
    code(77, 0x3FC00000, 0);
  };
  auto towards = [](Stage& s, float x, float y, float z) { s.full({x, y, z, 1}); };
  { Stage s; cube(0x19090000, 1, false);
    const uint32_t pitch = os::rd32(TEX + 60), side = pitch * SIDE * 4;
    for (uint32_t f = 0; f < 6; ++f) for (uint32_t y = 0; y < SIDE; ++y) for (uint32_t x = 0; x < SIDE; ++x)
      wr32(0x19090000 + f * side + (y * pitch + x) * 4, (x * 32) << 24 | (y * 32) << 16 | (f * 40) << 8 | 255);
    struct Look { float x, y, z; uint32_t want; const char* what; };
    for (const auto& l : {Look{1, .5f, -.25f, 0xA04000FF, "+x"}, Look{-1, .5f, -.25f, 0x604028FF, "-x"}, Look{.25f, 1, .5f, 0xA0C050FF, "+y"},
                          Look{.25f, -1, .5f, 0xA04078FF, "-y"}, Look{.25f, .5f, 1, 0xA040A0FF, "+z"}, Look{.25f, .5f, -1, 0x6040C8FF, "-z"},
                          Look{4, 2, -1, 0xA04000FF, "+x, from farther"}}) {
      towards(s, l.x, l.y, l.z); s.expect(l.want, l.want, std::string("side ") + l.what + " of a cube"); }
    for (uint32_t f = 0; f < 6; ++f) for (uint32_t i = 0; i < pitch * SIDE; ++i) wr32(0x19090000 + f * side + i * 4, f ? 0xFF : 0xFFFFFFFF); }
  { Stage s; cube(0x19090000, 1, true);                               // +x is white, the others black
    towards(s, 1, 0, -1); s.expect(0x808080FF, 0x808080FF, "filtering across the edge of a cube");
    towards(s, 1, 1, 0); s.expect(0x808080FF, 0x808080FF, "and across the one above");
    towards(s, 1, 0, .2f); s.expect(0xFFFFFFFF, 0xFFFFFFFF, "but not inside a side"); }
  // Each side drawn on its own, as for reflections, with the bank rotation of tiled slices
  for (uint32_t mode : {2u, 4u}) {
    Stage s; const uint32_t tint[] = {R, G, B, 0xFFFF00FF, 0x00FFFFFF, 0xFFFFFFFF};
    for (uint32_t f = 0; f < 6; ++f) {
      for (uint32_t i = 0; i < 0x100; i += 4) wr32(SECOND + i, 0);
      set(SECOND, {surface::CUBE, SIDE, SIDE, 6, 1, 0x1A, 0, 3, 0, 0x190A0000, 0, 0, mode});
      set(SECOND + 0x74, {0, f, 1});
      call("GX2CalcSurfaceSizeAndAlignment", {SECOND}); call("GX2InitColorBufferRegs", {SECOND}); call("GX2SetColorBuffer", {SECOND, 0});
      const auto c = tint[f]; Stage::plain();
      s.full({float(c >> 24) / 255, float(c >> 16 & 255) / 255, float(c >> 8 & 255) / 255, 1}); }
    call("GX2SetColorBuffer", {COLOR, 0}); cube(0x190A0000, mode, false);
    const float d[6][3] = {{1, .1f, .1f}, {-1, .1f, .1f}, {.1f, 1, .1f}, {.1f, -1, .1f}, {.1f, .1f, 1}, {.1f, .1f, -1}};
    for (uint32_t f = 0; f < 6; ++f) { towards(s, d[f][0], d[f][1], d[f][2]); s.expect(tint[f], tint[f], "drawn side " + std::to_string(f) + " of a cube, tile mode " + std::to_string(mode)); } }
}
// Everything a texture clause can ask for besides the usual sample. The coordinates are the red and green of a corner.
void texture_instructions() {
  constexpr uint32_t IMG = 0x190B0000, ALU = 8u << 26, WRITE = 1u << 4, LAST = 1u << 31, ZERO = 4, ONE = 5;
  auto parts = [](uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x << 20 | y << 23 | z << 26 | w << 29; };
  auto fetch = [](uint32_t at, uint32_t opcode, uint32_t from, uint32_t to, uint32_t last, uint32_t more = 3u << 28) { code(at, opcode | from << 16, to | XYZW << 9 | more); code(at + 1, last, 0); };
  auto pictures = [&](uint32_t mips) {                                // eight by eight texels that say where they are, then one color for each smaller level
    sampling(IMG, 0x1A, 1, SIDE, 1, mips, IMG + 0x8000);
    const uint32_t pitch = os::rd32(TEX + 60), offsets[] = {0, os::rd32(TEX + 68), os::rd32(TEX + 72)}, tint[] = {G, B, 0xFFFFFFFF};
    for (uint32_t i = 0; i < 64; ++i) wr32(IMG + (i / 8 * pitch + i % 8) * 4, (i % 8 * 32) << 24 | (i / 8 * 32) << 16 | 0xFF);
    for (uint32_t m = 0; m + 1 < mips; ++m) for (uint32_t i = 0; i < 64u * (4u >> m); ++i) wr32(IMG + 0x8000 + offsets[m] + i * 4, tint[m]);
    if (mips > 1) { call("GX2InitSamplerZMFilter", {SAMP, 1, 1}); wr32(SAMP + 4, 0x3FFu << 10); call("GX2SetPixelSampler", {SAMP, 0}); }
    set(PS + 0xA4, {40 * 8, PROG + 64 * 8, 0});
  };
  auto each = [](Stage& s, const std::string& what, auto want) {
    const auto* p = s.screen();
    bool ok = p;
    for (uint32_t i = 0; ok && i < 64; ++i) if (!same((*p)[i], want(i % 8, i / 8))) { std::fprintf(stderr, "  %u, %u: %08X instead of %08X\n", i % 8, i / 8, (*p)[i], want(i % 8, i / 8)); ok = false; }
    check(ok, what + (s.bridge.render_error() ? std::string(": ") + s.bridge.render_error() : ""));
  };
  auto place = [](uint32_t x, uint32_t y) { return (std::min(x, 7u) * 32) << 24 | (std::min(y, 7u) * 32) << 16 | 0xFF; };
  { Stage s; pictures(1); fetch(66, 16, 0, 0, parts(0, 1, 0, 0) | 2 | 30u << 5); textured_full(s);               // one texel right, one up
    each(s, "a sample some texels away", [&](uint32_t x, uint32_t y) { return place(x + 1, y ? y - 1 : 0); }); }
  { Stage s; pictures(1); fetch(66, 16, 0, 0, parts(0, 1, 0, 0), 0); textured_full(s, 8);
    each(s, "coordinates in texels", place); }
  { Stage s; pictures(1); textured_full(s, 8);                        // that draw is only for the corners: the next one uses the program below
    code(64, 4, ALU | 1u << 18); code(65, 6, 1u << 23); code(66, 1u << 15, DONE | END | XYZW);
    for (uint32_t k = 0; k < 2; ++k) code(68 + k, k << 10 | LAST, WRITE | 107u << 7 | 1u << 21 | k << 29);       // to whole numbers
    fetch(70, 3, 1, 1, parts(1, 0, 0, ZERO));
    call("GX2DrawEx", {6, 4, 0, 1});
    each(s, "texels by their number, turned", [&](uint32_t x, uint32_t y) { return place(y, x); }); }
  for (const uint32_t mips : {1u, 4u}) {
    Stage s; pictures(mips); textured_full(s);
    code(64, 6, 1u << 23); code(65, 8, ALU | 8u << 18); code(66, 1u << 15, DONE | END | XYZW);
    fetch(70, 4, 0, 1, parts(ZERO, ZERO, ZERO, ZERO));
    for (uint32_t k = 0; k < 4; ++k) code(72 + k, 1 | k << 10 | LAST, WRITE | 108u << 7 | 1u << 21 | k << 29);  // from whole numbers
    for (uint32_t k = 0; k < 4; ++k) code(76 + k, 1 | k << 10 | 253u << 13 | (k == 3) * LAST, WRITE | 1u << 7 | 1u << 21 | k << 29);
    code(80, std::bit_cast<uint32_t>(1 / 255.f), 0);
    call("GX2DrawEx", {6, 4, 0, 1});
    each(s, "the size of a texture with " + std::to_string(mips) + " levels", [&](uint32_t, uint32_t) { return 0x08080100u | mips; }); }
  for (const bool down : {false, true}) {
    Stage s; pictures(1);
    const float v[4][8] = {{-1, 1, 0, 1, 0, 0, 0, 1}, {-1, -1, 0, 1, 0, 2, 0, 1}, {1, 1, 0, 1, 4, 0, 0, 1}, {1, -1, 0, 1, 4, 2, 0, 1}};
    for (int i = 0; i < 4; ++i) for (int k = 0; k < 8; ++k) wr32(VERTS + i * 32 + k * 4, std::bit_cast<uint32_t>(v[i][k]));
    fetch(66, down ? 8 : 7, 0, 0, parts(0, 1, ZERO, ONE)); call("GX2DrawEx", {6, 4, 0, 1});
    each(s, down ? "how much changes from one pixel to the one below" : "how much changes from one pixel to the next", [&](uint32_t, uint32_t) { return down ? 0x00400000u : 0x80000000u; }); }
  for (const auto& [slope, tint] : {std::pair{2 / 8.f, G}, std::pair{4 / 8.f, B}}) {
    Stage s; pictures(4); textured_full(s);
    code(64, 4, ALU | 2u << 18); code(65, 8, 1u << 23 | 2u << 10); code(66, 0, DONE | END | XYZW);
    code(68, 253u, WRITE | 25u << 7 | 1u << 21); code(69, 248u | LAST, WRITE | 25u << 7 | 1u << 21 | 1u << 29); code(70, std::bit_cast<uint32_t>(slope), 0);
    fetch(72, 11, 1, 0, parts(0, 1, 1, 1)); fetch(74, 12, 1, 0, parts(1, 0, 1, 1)); fetch(76, 20, 0, 0, parts(0, 1, 0, 0));
    call("GX2DrawEx", {6, 4, 0, 1});
    s.expect(tint, tint, "a level from slopes of " + std::to_string(slope)); }
  { Stage s; pictures(4); fetch(66, 16, 0, 0, parts(0, 1, 0, 0), 3u << 28 | 32u << 21); textured_full(s); s.expect(B, B, "two levels up, by the instruction"); }
  { Stage s; pictures(4); fetch(66, 16, 0, 0, parts(0, 1, 0, 0), 3u << 28 | 112u << 21); textured_full(s, 4); s.expect(G, G, "one level down from the third"); }
  { Stage s; pictures(4); fetch(66, 18, 0, 0, parts(0, 1, 0, 3)); textured_full(s); s.expect(G, G, "one level up, by the fourth coordinate"); }
  for (const uint32_t unknown : {5u, 6u, 9u, 10u, 13u, 14u, 21u, 28u}) { Stage s; pictures(1); fetch(66, unknown, 0, 0, parts(0, 1, 0, 0)); textured_full(s); s.refused("unsupported texture instruction " + std::to_string(unknown)); }
  { Stage s; pictures(1); fetch(66, 16, 0, 0, parts(0, 1, 0, 0) | 1); textured_full(s); if (card) s.refused("texture offset by half a texel"); }
  for (uint32_t i = 0; i < 0x10000; i += 4) wr32(IMG + i, 0);
}
void several_targets() {
  Stage s; call("GX2ClearColor", {SECOND}, {0, 0, 0, 1}); call("GX2SetColorBuffer", {SECOND, 1});
  call("GX2SetTargetChannelMasks", {15, 15, 0, 0, 0, 0, 0, 0});
  set(PS + 0xA4, {16, PROG + 64 * 8, 0});
  code(64, 0, 39u << 23 | XYZW);
  code(65, 1, DONE | END | 1 | 0 << 3 | 2u << 6 | 3u << 9);           // the second gets red and green exchanged
  s.left({1, .4f, 0, 1});
  s.expect(0xFF6600FF, K, "first of two targets"); s.expect(0x66FF00FF, K, "second of two targets", SECOND);
  code(65, 0, DONE | END | XYZW);                                     // now only a color for the first
  s.left(BLUE);
  s.expect(B, K, "a program with one color, first of two targets"); s.expect(0x66FF00FF, K, "the target it has no color for stays as it was", SECOND);
}
// Draws whose vertices are not all there.
void missing_vertices() {
  // One triangle over everything. The third corner is a column to the right of the target, twice as far as its edge.
  auto corners = [] { uint32_t at = VERTS; for (const auto& p : {Corner{-1, 1, 0, 1}, Corner{-1, -3, 0, 1}, Corner{3, 1, 0, 1}}) { floats(at, {p.x, p.y, p.z, p.w, 1, 1, 0, 1}); at += 32; } };
  for (const uint32_t bytes : {32u * 2 + 16, 32u * 2 + 28}) {        // the third corner has a place, but no color or only some of it
    Stage s; corners(); call("GX2SetAttribBuffer", {0, bytes, 32, VERTS}); call("GX2DrawEx", {4, 3, 0, 1});
    const auto* p = s.screen();
    check(p && same((*p)[0], 0xF7F700F7) && same((*p)[7], 0x87870087) && same((*p)[56], 0xF7F700F7), "what a vertex lacks at the end of its buffer is zero, " + std::to_string(bytes) + " bytes");
  }
  { Stage s; corners(); call("GX2SetAttribBuffer", {0, 32 * 3, 32, VERTS}); set(STREAM + 0x40, {0x00000001, 0x0002FFFF}); // 0, 1, 2, FFFF
    call("GX2SetPrimitiveRestartIndex", {5}); call("GX2DrawIndexedEx", {6, 4, 4, STREAM + 0x40, 0, 1});
    check(s.screen(), "a vertex 65535 that is far from the others is drawn as the chip would: " + std::string(s.bridge.render_error() ? s.bridge.render_error() : "")); }
  { Stage s;                                                         // two strips with FFFF between them, and FFFFFFFF as the number for that
    uint32_t at = VERTS; for (const float x : {-1.f, -.5f, .5f, 1.f}) for (const float y : {1.f, -1.f}) { floats(at, {x, y, 0, 1, 1, 0, 0, 1}); at += 32; }
    call("GX2SetAttribBuffer", {0, 32 * 8, 32, VERTS}); call("GX2SetPrimitiveRestartIndex", {0xFFFFFFFF});
    set(STREAM + 0x40, {0x00000001, 0x00020003, 0xFFFF0004, 0x00050006, 0x00070000}); call("GX2DrawIndexedEx", {6, 9, 4, STREAM + 0x40, 0, 1});
    const auto* p = s.screen();
    bool ok = p;
    for (uint32_t i = 0; ok && i < 64; ++i) ok = same((*p)[i], i % 8 < 2 || i % 8 > 5 ? R : K);
    check(ok, "index FFFF of 16 bits starts a new strip");
    check(s.bridge.last() && s.bridge.last()->draw.short_restart && s.bridge.last()->draw.max_vertex == 7, "and is no vertex"); }
  { Stage s; call("GX2SetAttribBuffer", {0, 32 * 6, 32, VERTS}); wr32(VS + 0x48, 9);       // the color comes from an input nobody binds
    s.full(RED); s.refused("unbound vertex semantic"); }
  { Stage s; s.bridge.keep_going(); s.full(RED); call("GX2SetTargetChannelMasks", {7, 0, 0, 0, 0, 0, 0, 0}); s.left(GREEN);
    s.expect(0, 0, "with pictures that may be wrong it counts as zero");
    const auto& taken = s.bridge.scan().assumed();
    check(taken.size() == 1 && taken.begin()->second == 2, "and that is written down"); }
  wr32(VS + 0x48, 1);
}
// With S4_LINES=none all lines are refused on a card, and by this name.
constexpr const char* OTHER_LINES = "lines on this graphics card differ from the console's";
void level_line(float y, Color c) {
  call("GX2SetLineWidth", {}, {1});
  floats(VERTS, {-.6875f, 1 - y / 4, 0, 1, c.r, c.g, c.b, c.a, .5625f, 1 - y / 4, 0, 1, c.r, c.g, c.b, c.a});       // from 1.25 to 6.25
  call("GX2DrawEx", {2, 2, 0, 1});
}
bool has_lines() {
  if (!card) return true;
  Stage s; level_line(2.5f, RED);
  if (s.screen()) return true;
  s.refused(OTHER_LINES);
  return false;
}
// Every way to put vertices together. Places are in pixels from the upper left corner.
void shapes() {
  struct Place { float x, y; Color c; };
  auto put = [](std::initializer_list<Place> places, float z = 0) { uint32_t at = VERTS; for (const auto& p : places) { floats(at, {p.x / 4 - 1, 1 - p.y / 4, z, 1, p.c.r, p.c.g, p.c.b, p.c.a}); at += 32; } };
  auto shown = [](Stage& s, const std::string& what, std::initializer_list<const char*> rows, uint32_t tint = R) {
    const auto* p = s.screen();
    if (!p) return check(false, what + ": " + (s.bridge.render_error() ? s.bridge.render_error() : "no picture"));
    bool ok = true;
    uint32_t y = 0;
    for (const char* row : rows) { for (uint32_t x = 0; x < SIDE; ++x) ok &= same((*p)[y * SIDE + x], row[x] == '#' ? tint : K); ++y; }
    if (!ok) for (uint32_t i = 0; i < SIDE; ++i) { for (uint32_t x = 0; x < SIDE; ++x) std::fprintf(stderr, "%08X ", (*p)[i * SIDE + x]); std::fputc('\n', stderr); }
    check(ok, what);
  };
  constexpr const char *none = "........", *all = "########", *half = "####....";
  auto draw = [](uint32_t shape, uint32_t count) { call("GX2DrawEx", {shape, count, 0, 1}); };
  // Four corners one after another around the left half, and from side to side
  for (const uint32_t shape : {5u, 19u, 21u}) { Stage s; put({{0, 0, RED}, {0, 8, RED}, {4, 8, RED}, {4, 0, RED}}); draw(shape, 4); shown(s, "corners in a circle, shape " + std::to_string(shape), {half, half, half, half, half, half, half, half}); }
  for (const uint32_t shape : {6u, 20u}) { Stage s; put({{0, 0, RED}, {0, 8, RED}, {4, 0, RED}, {4, 8, RED}}); draw(shape, 4); shown(s, "corners from side to side, shape " + std::to_string(shape), {half, half, half, half, half, half, half, half}); }
  for (const bool front : {false, true}) {                           // all of a strip of squares looks the same way
    Stage s; put({{0, 0, RED}, {0, 8, RED}, {3, 0, RED}, {3, 8, RED}, {8, 0, RED}, {8, 8, RED}, {8, 0, GREEN}});
    call("GX2SetPolygonControl", {0, front, !front, 0, 0, 0, 0, 0, 0}); draw(20, 7);
    const char* row = front ? none : all;
    shown(s, front ? "a strip of squares without its front" : "a strip of squares without its back", {row, row, row, row, row, row, row, row}); }
  { Stage s; put({{0, 0, RED}, {0, 8, RED}, {2, 0, RED}, {2, 8, RED}, {6, 0, RED}, {6, 8, RED}, {8, 0, RED}, {8, 8, RED}});
    call("GX2SetAttribBuffer", {0, 32 * 8, 32, VERTS}); call("GX2SetPrimitiveRestartIndex", {0xFFFF});
    set(STREAM + 0x40, {0x00000001, 0x00020003, 0xFFFF0004, 0x00050006, 0x00070000}); call("GX2DrawIndexedEx", {20, 9, 4, STREAM + 0x40, 0, 1});
    const char* row = "##....##"; shown(s, "two strips of squares", {row, row, row, row, row, row, row, row}); }
  // Indices of two and four bytes in both byte orders, as a list and as a strip
  for (const uint32_t format : {0u, 1u, 4u, 9u}) for (const uint32_t shape : {4u, 6u}) {
    Stage s; put({{8, 8, GREEN}, {0, 0, RED}, {0, 8, RED}, {4, 0, RED}, {4, 8, RED}});
    const uint32_t list[] = {1, 2, 3, 3, 2, 4}, strip[] = {1, 2, 3, 4}, count = shape == 4 ? 6 : 4;
    for (uint32_t i = 0; i < 8; ++i) wr32(STREAM + 0x40 + 4 * i, 0);
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t v = shape == 4 ? list[i] : strip[i], at = STREAM + 0x40;
      if (format & 1) wr32(at + 4 * i, format == 9 ? v : ppc::swapped(v));
      else wr32(at + i / 2 * 4, os::rd32(at + i / 2 * 4) | (format == 4 ? v : v << 8) << (i & 1 ? 0 : 16));
    }
    call("GX2DrawIndexedEx", {shape, count, format, STREAM + 0x40, 0, 1});
    shown(s, "indices of format " + std::to_string(format) + ", shape " + std::to_string(shape), {half, half, half, half, half, half, half, half}); }
  { Stage s; put({{0, 0, RED}, {0, 8, RED}, {4, 0, RED}}); set(STREAM + 0x40, {0x00000001, 0x0002FFFF, 0x00000001});
    call("GX2SetPrimitiveRestartIndex", {0xFFFF}); call("GX2DrawIndexedEx", {4, 6, 4, STREAM + 0x40, 0, 1}); s.refused("restart inside primitive list"); }
  // Points
  { Stage s; call("GX2SetPointSize", {}, {1, 1}); put({{1.5f, 2.5f, RED}, {6.4f, 5.6f, RED}, {9, 1, RED}}); draw(1, 3); shown(s, "points of one pixel", {none, none, ".#......", none, none, "......#.", none, none}); }
  { Stage s; call("GX2SetPointSize", {}, {3, 3}); put({{2.5f, 2.5f, RED}, {7.5f, 7.5f, RED}}); draw(1, 2); shown(s, "points of three pixels", {none, ".###....", ".###....", ".###....", none, none, "......##", "......##"}); }
  { Stage s; call("GX2SetPointSize", {}, {2, 2}); put({{4, 4, RED}}); draw(1, 1); shown(s, "a point of two pixels", {none, none, none, "...##...", "...##...", none, none, none}); }
  { Stage s; depth_buffer(0x80E, 0, 3, .5); call("GX2SetDepthStencilControlReg", {0}); call("GX2SetDepthOnlyControl", {1, 1, 1}); call("GX2SetPointSize", {}, {1, 1});
    put({{1.5f, 2.5f, RED}}, .5f); draw(1, 1); put({{3.5f, 2.5f, RED}}, -.5f); draw(1, 1); put({{5.5f, 2.5f, RED}}, -1.5f); draw(1, 1);
    shown(s, "points behind, before and too near", {none, none, "...#....", none, none, none, none, none}); }
  // Lines. A line has a pixel in each column, or in each row when it is steep.
  auto lines = [&](Stage& s, float width) { call("GX2SetLineWidth", {}, {width}); (void)s; };
  if (has_lines()) {
  { Stage s; lines(s, 1); put({{1.25f, 2.5f, RED}, {6.25f, 2.5f, RED}, {3.5f, 4.25f, RED}, {3.5f, 7.25f, RED}}); draw(2, 4); shown(s, "separate lines", {none, none, ".#####..", none, "...#....", "...#....", "...#....", none}); }
  { Stage s; lines(s, 1); put({{1.25f, 1.25f, RED}, {6.25f, 6.25f, RED}}); draw(3, 2); shown(s, "a slanted line", {none, ".#......", "..#.....", "...#....", "....#...", ".....#..", none, none}); }
  { Stage s; lines(s, 3); put({{1.25f, 3.5f, RED}, {6.25f, 3.5f, RED}}); draw(3, 2);
    shown(s, "a line of three pixels", {none, none, ".#####..", ".#####..", ".#####..", none, none, none}); }
  for (const bool closed : {false, true}) {
    Stage s; lines(s, 1); put({{1.25f, 1.5f, RED}, {6.25f, 1.5f, RED}, {6.25f, 1.5f, RED}, {1.25f, 1.5f, RED}});
    put({{1.5f, 1.25f, RED}, {1.5f, 6.25f, RED}, {5.75f, 6.5f, RED}}); draw(closed ? 18 : 3, 3);
    const auto* p = s.screen();
    unsigned upper = 0;                                              // the way back goes through the middle of the picture
    for (uint32_t y = 0; p && y < SIDE; ++y) for (uint32_t x = 2; x < SIDE; ++x) upper += y < 6 && same((*p)[y * SIDE + x], R);
    check(p && same((*p)[1 * SIDE + 1], R) && same((*p)[4 * SIDE + 1], R) && same((*p)[6 * SIDE + 3], R) && (closed ? upper >= 3 : !upper), closed ? "a loop of lines goes back to its start" : "a strip of lines does not"); }
  { Stage s; lines(s, 1); put({{0, 3.5f, {0, 0, 0, 1}}, {8, 3.5f, {1, 0, 0, 1}}}); draw(2, 2);
    const auto* p = s.screen(); bool ok = p;
    for (uint32_t x = 1; ok && x < 7; ++x) ok = std::abs(int((*p)[3 * SIDE + x] >> 24) - int((x + .5f) / 8 * 255 + .5f)) <= 2;
    check(ok, "colors along a line"); }
  { Stage s; lines(s, 1); uint32_t at = VERTS; for (const float z : {-3.f, 1.f}) { floats(at, {z < 0 ? -1.f : 1.f, .125f, z, 1, 1, 0, 0, 1}); at += 32; }           // visible from z = -1: the right half
    draw(2, 2); shown(s, "a line that comes from before the near limit", {none, none, none, "....####", none, none, none, none}); }
  // The console's rule for the ends: a pixel belongs to the line that leaves the diamond around its centre.
  for (const auto& [ax, ay, bx, by, row, there, back] : std::initializer_list<std::tuple<float, float, float, float, int, const char*, const char*>>{
           {1.5f, 2.5f, 6.5f, 2.5f, 2, ".#####..", "..#####."}, {1.75f, 2.5f, 6.75f, 2.5f, 2, ".#####..", "..#####."}, {1.25f, 4.5f, 6.25f, 4.5f, 4, ".#####..", "..#####."},
           {1.25f, 4.5f, 6.75f, 4.5f, 4, ".#####..", "..#####."}, {1.875f, 2.25f, 6.875f, 2.75f, 2, "..#####.", "..#####."}, {1.125f, 2.25f, 6.125f, 2.75f, 2, ".#####..", ".#####.."}}) for (const bool turned : {false, true}) {
    Stage s; lines(s, 1); if (turned) put({{bx, by, RED}, {ax, ay, RED}}); else put({{ax, ay, RED}, {bx, by, RED}}); draw(2, 2);
    std::vector<const char*> rows(8, none); rows[row] = turned ? back : there;
    shown(s, "a line from " + std::to_string(turned ? bx : ax) + " to " + std::to_string(turned ? ax : bx), {rows[0], rows[1], rows[2], rows[3], rows[4], rows[5], rows[6], rows[7]}); }
  { Stage s; lines(s, 1); call("GX2SetBlendControl", {0, 1, 1, 0, 0, 0, 0, 0}); call("GX2SetColorControl", {0xCC, 1, 0, 1});
    const Color some{.25f, 0, 0, 1}; put({{1.5f, 1.5f, some}, {6.5f, 1.5f, some}, {6.5f, 6.5f, some}, {1.5f, 6.5f, some}}); draw(18, 4);
    shown(s, "the lines of a loop share no pixel", {none, ".######.", ".#....#.", ".#....#.", ".#....#.", ".#....#.", ".######.", none}, 0x400000FF); }
  { Stage s; lines(s, 1); put({{1, 1, RED}, {5, 1, RED}, {5, 1, RED}}); draw(2, 3); s.refused("invalid or oversized primitive batch"); }
  }
  { Stage s; put({{1, 1, RED}}); draw(1, 1); s.refused("size of points never set"); }
  { Stage s; put({{1, 1, RED}, {5, 1, RED}}); draw(2, 2); s.refused("width of lines never set"); }
  { Stage s; call("GX2SetPointSize", {}, {1, 1}); wr32(VS + 0x38, 1u << 16); put({{1, 1, RED}}); draw(1, 1); s.refused("points whose size the vertex program gives"); wr32(VS + 0x38, 0); }
}
// How far a line is from everything that is not known of the console: between two pixels, or an end on a diamond's border.
double known_by(const gfx::lines::Line& l, double width) {
  double ax = l.ax, ay = l.ay, bx = l.bx, by = l.by, least = std::abs(std::abs(bx - ax) - std::abs(by - ay));
  if (std::abs(by - ay) > std::abs(bx - ax)) { std::swap(ax, ay); std::swap(bx, by); }
  if (ax == bx) return 0;
  for (double u = std::floor(std::min(ax, bx)) + .5; u <= std::ceil(std::max(ax, bx)); ++u) {
    const double up = (width - 1) / 2, at = ay + (by - ay) * (u - ax) / (bx - ax) - up, middle = std::ceil(at) - .5;
    least = std::min({least, std::abs(at - std::round(at)), std::abs(std::abs(ax - u) + std::abs(ay - up - middle) - .5), std::abs(std::abs(bx - u) + std::abs(by - up - middle) - .5)});
  }
  return least;
}
// Separate lines, strips and loops between random places, some of them outside. Every line adds a little, so a pixel drawn
// twice shows. The processor has to follow the rule, and the card the processor.
void random_lines() {
  if (!has_lines()) return void(std::puts("lines are refused on this graphics card"));
  constexpr uint32_t WIDE = 64, PLACE = 0x1A000000;
  const char* more = std::getenv("S4_SEEDS");
  const uint32_t first = more ? uint32_t(std::atoi(more)) : 1, seeds = more ? 6000 : 600;
  unsigned wrong = 0, unlike = 0, lines = 0;
  const auto known = gfx::lines::known();
  for (const double width : {1., 3.}) check(gfx::lines::picture(known, width, gfx::lines::SIDE) != gfx::lines::picture(known, width, gfx::lines::SIDE, true), "the lines that a card is asked for show whether it draws the pixel they end in");
  for (const auto& l : known) check(known_by(l, 1) > .03 || std::abs(l.bx - l.ax) == std::abs(l.by - l.ay), "no line that a card is asked for depends on what is not known");
  for (uint32_t seed = first; seed < first + seeds; ++seed) {
    uint64_t state = seed * 0x9E3779B97F4A7C15ull | 1;
    auto roll = [&](uint32_t n) { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return uint32_t(state >> 33) % n; };
    const uint32_t shape = seed % 3 == 0 ? 2 : seed % 3 == 1 ? 3 : 18, chosen = 1u << roll(3) * 4, count = shape == 2 ? 12 : 3 + roll(6);
    const double width = seed % 5 ? 1 : (const double[]){3, 2, 1.5, 7.25}[seed / 5 % 4];
    const uint32_t parts = width == 2 ? 256 : chosen;                // of a pixel, 1, 16 or 256: two pixels around a centre depend on what is not known
    struct Point { double x, y; };
    std::vector<Point> at;
    std::vector<gfx::lines::Line> all;
    auto line = [&](const Point& a, const Point& b) { return gfx::lines::Line{a.x, a.y, b.x, b.y}; };
    auto good = [&](const Point& a, const Point& b) { return known_by(line(a, b), width) > .01; };
    for (unsigned tries = 0; at.size() < count; ++tries) {
      // Whole numbers are the centres of pixels here. Most lines are short, so that some long ones are found as well.
      const uint32_t reach = roll(2) ? 8 : 72;
      auto place = [&](double near) { const double v = (reach == 8 ? std::floor(near) - 4 : -4) + roll(reach) + roll(parts) / double(parts); return parts == 1 ? v + .5 : v; };
      const Point p{place(at.empty() ? 32 : at.back().x), place(at.empty() ? 32 : at.back().y)};
      const bool joins = !at.empty() && (shape != 2 || at.size() % 2);
      if ((joins && !good(at.back(), p)) || (shape == 18 && at.size() + 1 == count && !good(p, at.front()))) {
        if (tries > 2000) { at.clear(); all.clear(); tries = 0; }      // from some places no line is good
        continue;
      }
      if (joins) all.push_back(line(at.back(), p));
      at.push_back(p);
    }
    if (shape == 18) all.push_back(line(at.back(), at.front()));
    lines += unsigned(all.size());
    std::vector<uint32_t> rule(WIDE * WIDE, K);
    for (const auto& l : all) { const auto one = gfx::lines::picture({l}, width, WIDE); for (size_t i = 0; i < one.size(); ++i) rule[i] += one[i] * 0x10000000u; }
    auto draw = [&](std::string& why) {
      Stage s;
      for (uint32_t i = 0; i < 0x100; i += 4) wr32(COLOR + i, 0);
      set(COLOR, {surface::D2, WIDE, WIDE, 1, 1, 0x1A, 0, 2, 0, IMAGE, 0, 0, 2}); set(COLOR + 0x74, {0, 0, 1});
      call("GX2CalcSurfaceSizeAndAlignment", {COLOR}); call("GX2InitColorBufferRegs", {COLOR}); call("GX2ClearColor", {COLOR}, {0, 0, 0, 1}); call("GX2SetColorBuffer", {COLOR, 0});
      floats(VIEW, {WIDE / 2, WIDE / 2, -float(WIDE / 2), WIDE / 2, .5f, .5f}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, WIDE, WIDE});
      call("GX2SetBlendControl", {0, 1, 1, 0, 0, 0, 0, 0}); call("GX2SetColorControl", {0xCC, 1, 0, 1}); call("GX2SetLineWidth", {}, {width});
      for (uint32_t i = 0; i < at.size(); ++i) floats(PLACE + 32 * i, {float(at[i].x / (WIDE / 2) - 1), float(1 - at[i].y / (WIDE / 2)), 0, 1, 16 / 255.f, 0, 0, 1});
      call("GX2SetAttribBuffer", {0, 32 * count, 32, PLACE}); call("GX2DrawEx", {shape, count, 0, 1});
      const auto* p = s.screen();
      why = s.bridge.render_error() ? s.bridge.render_error() : "";
      return p ? *p : std::vector<uint32_t>{};
    };
    auto told = [&](const std::vector<uint32_t>& got, const std::string& why) {
      std::fprintf(stderr, "  seed %u: shape %u, %g wide, %s\n", seed, shape, width, why.c_str());
      for (const auto& l : all) std::fprintf(stderr, "    %.9g %.9g to %.9g %.9g\n", l.ax, l.ay, l.bx, l.by);
      for (size_t i = 0, shown = 0; i < got.size() && shown < 6; ++i) if (!same(got[i], rule[i])) { std::fprintf(stderr, "    (%zu, %zu) has %u lines and not %u\n", i % WIDE, i / WIDE, got[i] >> 28, rule[i] >> 28); ++shown; }
    };
    auto equal = [&](const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) { bool ok = a.size() == b.size(); for (size_t i = 0; ok && i < a.size(); ++i) ok = same(a[i], b[i]); return ok; };
    std::string why;
    auto* const real = std::exchange(card, nullptr);
    const auto want = draw(why);
    if (!equal(want, rule) && ++wrong < 4) told(want, "on the processor: " + why);
    card = real;
    if (!card) continue;
    const auto got = draw(why);
    if (!equal(got, want) && ++unlike < 4) told(got, "on the card: " + why);
  }
  check(!wrong, "random lines on the processor: " + std::to_string(wrong) + " of " + std::to_string(seeds) + " pictures wrong");
  check(!unlike, "random lines on the card: " + std::to_string(unlike) + " of " + std::to_string(seeds) + " pictures wrong");
  std::printf("%u random lines in %u pictures\n", lines, seeds);
  for (uint32_t i = 0; i < 0x400; i += 4) wr32(PLACE + i, 0);
}
// Lines with everything else that a draw can have, between two draws of triangles. Compared with the processor, all of it
// has to come out the same: the pixels of two targets, and the depths, which the last triangles make visible.
struct Scene { std::vector<uint32_t> pixels; std::string what; bool waited = false; };
// others: points and rectangles instead, and lines whose depth is moved.
Scene line_scene(uint32_t seed, bool others = false) {
  constexpr uint32_t WIDE = 64, PLACE = 0x1A000000, ALU = 8u << 26, LAST = 1u << 31;
  uint64_t state = seed * 0x9E3779B97F4A7C15ull | 1;
  auto roll = [&](uint32_t n) { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return uint32_t(state >> 33) % n; };
  auto real = [&](float low, float high) { return low + (high - low) * roll(4096) / 4095; };
  Scene out;
  Stage s;
  const uint32_t deep = (const uint32_t[]){0x11, 5, 0x80E, 0x81C}[roll(4)], shape = others ? (const uint32_t[]){1, 17, 17, 2, 18}[roll(5)] : (const uint32_t[]){2, 3, 18}[roll(3)], count = shape == 17 ? 3 * (1 + roll(4)) : 2 * (2 + roll(6));
  const float width = (const float[]){1, 1, 1.5f, 2, 3, 5, 8.25f}[roll(7)];
  // One line over another is rounded each time, and a card may do that its own way. Half floats hide that.
  const uint32_t blend = roll(3), format = blend ? 0x820 : 0x1A;
  auto big = [&](uint32_t at, uint32_t format, uint32_t mode, uint32_t image, uint32_t use) {
    surface_at(at, format, mode, image, use); set(at + 4, {WIDE, WIDE}); call("GX2CalcSurfaceSizeAndAlignment", {at}); };
  for (const auto& [at, image] : {std::pair{COLOR, IMAGE}, std::pair{SECOND, IMAGE2}}) {
    big(at, format, 2, image, 2); call("GX2InitColorBufferRegs", {at}); call("GX2ClearColor", {at}, {.1, .2, .3, 1}); call("GX2SetColorBuffer", {at, at == SECOND}); }
  big(DEPTH, deep, 4, ZIMAGE, 4); call("GX2InitDepthBufferRegs", {DEPTH}); call("GX2ClearDepthStencilEx", {DEPTH, 0, deep == 0x11 ? 3u : 1u}, {1}); call("GX2SetDepthBuffer", {DEPTH});
  call("GX2SetTargetChannelMasks", {15, 15, 0, 0, 0, 0, 0, 0});
  // Three inputs, all of them the color: as usual, from the first corner only, and without perspective
  uint32_t first = 0, second = 0;
  auto program = [&](bool drops) {
    set(PS + 0x10, {3, 5, shape == 17 ? 5 : 5 | 1u << 10, 5 | 1u << 12}); set(PS + 0xA4, {40, PROG + 64 * 8, 0});
    code(64, 4, ALU); code(65, first << 15, 39u << 23 | XYZW); code(66, 1 | second << 15, DONE | END | XYZW);
    code(68, 0 | 252u << 13 | LAST, drops ? 45u << 7 : 25u << 7);    // without those whose red is more than a half, or nothing
  };
  auto whole = [&](float x0, float x1, float z0, float z1, Color c) {
    floats(VIEW, {WIDE / 2, WIDE / 2, -float(WIDE / 2), WIDE / 2, .5f, .5f}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, WIDE, WIDE});
    call("GX2SetColorControl", {0xCC, 0, 0, 1}); call("GX2SetAlphaTest", {0, 7}, {0}); call("GX2SetAttribBuffer", {0, 32 * 6, 32, VERTS}); program(false);
    s.strip({{x0, 1, z0, 1}, {x0, -1, z1, 1}, {x1, 1, z0, 1}, {x1, -1, z1, 1}}, c);
  };
  call("GX2SetDepthOnlyControl", {1, 1, 1});
  whole(-1, 1, -.7f, .9f, {.2f, .3f, .4f, .5f});
  const uint32_t test = (const uint32_t[]){1, 3, 4, 6, 7}[roll(5)], writes = roll(4) != 0, drops = roll(3) == 0, masks = roll(6) ? 15 : 0;
  const float alpha = roll(3) ? 0 : .5f, scale = real(8, 40), tall = roll(2) ? -scale : scale, eye = roll(2) ? 1.f : (const float[]){2, 20, 4000}[roll(3)];
  call("GX2SetDepthOnlyControl", {1, writes, test});
  call("GX2SetTargetChannelMasks", {masks, masks, 0, 0, 0, 0, 0, 0});
  call("GX2SetColorControl", {0xCC, blend ? 3u : 0u, 0, 1});
  for (const uint32_t to : {0u, 1u}) call("GX2SetBlendControl", {to, blend == 1 ? 1u : 4u, blend == 1 ? 1u : 5u, 0, 0, 0, 0, 0});
  if (alpha > 0) call("GX2SetAlphaTest", {1, 6}, {alpha});            // greater or equal
  floats(VIEW, {scale, real(20, 44), tall, real(20, 44), .4f, .5f}); call("GX2SetViewportReg", {VIEW});
  const uint32_t left = roll(3) ? 0 : roll(30), top = roll(3) ? 0 : roll(30);
  call("GX2SetScissor", {left, top, WIDE - left - roll(20), WIDE - top - roll(20)});
  const uint32_t limits = roll(4), half = roll(3) == 0, times = 1 + !roll(4);
  call("GX2SetRasterizerClipControlEx", {1, limits != 0, half});
  first = roll(3); second = roll(3); program(drops);
  call("GX2SetLineWidth", {}, {width});
  if (others) {
    call("GX2SetPointSize", {}, {width * real(1, 3), roll(3) ? width * real(1, 3) : width});
    call("GX2SetPolygonControl", {0, 0, 0, 0, 2, 2, roll(2), roll(2), roll(3) != 0}); call("GX2SetPolygonOffset", {}, {real(-3e6f, 3e6f) / (deep == 5 ? 256 : 1), shape == 1 || shape == 17 ? 4.0 : 0.0, 7e6, 3, roll(3) ? 0 : real(-.05f, .05f)});
  }
  uint32_t at = PLACE;
  for (uint32_t i = 0; i < count; ++i) {                             // farther than one is behind the limits, and past the sides
    const float w = eye == 1 ? 1 : i % 2 ? real(1, eye) : real(1 / eye, 1);
    floats(at, {real(-1.6f, 1.6f) * (eye > 20 ? 1 : w), real(-1.6f, 1.6f) * (eye > 20 ? 1 : w), real(-1.3f, 1.3f) * w, w, real(0, 1), real(0, 1), real(0, 1), real(0, 1)}); at += 32; }
  if (shape == 17) for (uint32_t i = 0; i < count; i += 3) {           // the middle corner anywhere among the three
    const float w = eye > 20 ? 1 : real(1 / eye, eye), z = real(half ? .01f : -.99f, .99f) * w, x[] = {real(-1.6f, 1.6f) * w, real(-1.6f, 1.6f) * w}, y[] = {real(-1.6f, 1.6f) * w, real(-1.6f, 1.6f) * w};
    const uint32_t turn = roll(3);
    for (uint32_t k = 0; k < 3; ++k) floats(PLACE + 32 * (i + (k + turn) % 3), {x[k == 1], y[k == 2], z, w}); }
  auto back = [&] { uint64_t n = s.bridge.scan().vertices_back(); for (const auto& [why, k] : s.bridge.scan().read_back()) n += k; return n; };
  const uint64_t before = back();
  call("GX2SetAttribBuffer", {0, 32 * count, 32, PLACE}); call("GX2DrawEx", {shape, count, 0, times});
  call("GX2SetRasterizerClipControl", {1, 1}); if (others) call("GX2SetPolygonControl", {0, 0, 0, 0, 2, 2, 0, 0, 0});
  // Half of it once more, between the depths that are there, then colors for what is nearer than the middle
  call("GX2SetTargetChannelMasks", {15, 15, 0, 0, 0, 0, 0, 0}); call("GX2SetDepthOnlyControl", {1, 1, 1});
  whole(-1, 0, .5f, -.6f, {.9f, .1f, .5f, .7f});
  call("GX2SetDepthOnlyControl", {1, 0, 4}); call("GX2SetTargetChannelMasks", {4, 4, 0, 0, 0, 0, 0, 0});
  whole(-1, 1, .1f, -.1f, {0, 0, 1, 1});
  out.waited = back() != before;
  for (const uint32_t from : {COLOR, SECOND}) {
    std::vector<uint64_t> raw;
    if (!s.bridge.inspect(from, raw)) { out.pixels.clear(); break; }
    for (const uint64_t p : raw) { uint32_t all = 0; for (const float v : gfx::color::unpack(format & 63, p, false)) all = all << 8 | uint32_t(std::clamp(v, 0.f, 1.f) * 255 + .5f); out.pixels.push_back(all); }
  }
  out.what = "seed " + std::to_string(seed) + ": shape " + std::to_string(shape) + ", " + std::to_string(width) + " wide, depth " + std::to_string(deep) + ", test " + std::to_string(test) + ", blend " + std::to_string(blend) +
             ", inputs " + std::to_string(first) + " and " + std::to_string(second) + ", w up to " + std::to_string(eye) + (drops ? ", drops some" : "") + (alpha > 0 ? ", alpha test" : "") + (s.bridge.render_error() ? std::string(": ") + s.bridge.render_error() : "");
  return out;
}
void line_scenes() {
  const char* more = std::getenv("S4_SEEDS");
  const uint32_t first = more ? uint32_t(std::atoi(more)) : 1, seeds = more ? 4000 : 400;
  unsigned wrong = 0, waited = 0;
  for (const bool others : {false, true}) for (uint32_t seed = first; seed < first + seeds; ++seed) {
    auto* const real = std::exchange(card, nullptr);
    const auto want = line_scene(seed, others);
    card = real;
    if (want.pixels.empty() && ++wrong < 6) std::fprintf(stderr, "  on the processor: %s\n", want.what.c_str());
    const auto got = line_scene(seed, others);
    waited += got.waited;
    size_t bad = got.pixels.size() == want.pixels.size() ? 0 : 1, where = 0;
    for (size_t i = 0; i < got.pixels.size() && i < want.pixels.size(); ++i) if (!same(got.pixels[i], want.pixels[i])) { if (!bad++) where = i; }
    if (bad && ++wrong < 6) std::fprintf(stderr, "  %s: %zu pixels, first (%zu, %zu) of target %zu: %08X and not %08X\n", got.what.c_str(), bad, where % 64, where / 64 % 64, where / 4096, got.pixels.empty() ? 0 : got.pixels[where], want.pixels[where]);
  }
  check(!wrong, "lines, points and rectangles with depth, blending and tests: " + std::to_string(wrong) + " of " + std::to_string(2 * seeds) + " pictures wrong");
  check(!waited, "and nothing comes back from the card for them: " + std::to_string(waited) + " did");
  for (uint32_t i = 0; i < 0x400; i += 4) wr32(0x1A000000 + i, 0);
}
// A texture along a line gets the level that fits the steps between its pixels.
void lines_with_textures() {
  if (!has_lines()) return;
  constexpr uint32_t IMG = 0x190B0000;
  for (const bool steep : {false, true}) for (const float width : {1.f, 3.f}) for (const auto& [times, tint] : {std::pair{1.f, 0u}, std::pair{2.f, G}, std::pair{4.f, B}, std::pair{8.f, 0xFFFFFFFFu}}) {
    Stage s; s.full({0, 0, 0, 1});
    sampling(IMG, 0x1A, 1, SIDE, 1, 4, IMG + 0x8000);
    const uint32_t pitch = os::rd32(TEX + 60), offsets[] = {0, os::rd32(TEX + 68), os::rd32(TEX + 72)}, tints[] = {G, B, 0xFFFFFFFF};
    for (uint32_t i = 0; i < 64; ++i) wr32(IMG + (i / 8 * pitch + i % 8) * 4, (i % 8 * 32) << 24 | (i / 8 * 32) << 16 | 0xFF);
    for (uint32_t m = 0; m < 3; ++m) for (uint32_t i = 0; i < 64u * (4u >> m); ++i) wr32(IMG + 0x8000 + offsets[m] + i * 4, tints[m]);
    call("GX2InitSamplerZMFilter", {SAMP, 1, 1}); wr32(SAMP + 4, 0x3FFu << 10); call("GX2SetPixelSampler", {SAMP, 0});
    for (uint32_t end = 0; end < 2; ++end) { const float on = end ? 1.f : -1.f; floats(VERTS + 32 * end, {steep ? .125f : on, steep ? -on : .125f, 0, 1, end * times, .3125f, 0, 1}); }     // through the middle of a row
    call("GX2SetLineWidth", {}, {width}); call("GX2DrawEx", {2, 2, 0, 1});
    const auto* p = s.screen();
    bool ok = p;
    for (uint32_t i = 0; ok && i < 64; ++i) {
      const uint32_t along = steep ? i / 8 : i % 8, across = steep ? i % 8 : i / 8, middle = steep ? 4 : 3, reach = width == 3;
      const bool on = across + reach >= middle && across <= middle + reach;
      if (!same((*p)[i], !on ? K : tint ? tint : along * 32 << 24 | 0x4000FF)) { std::fprintf(stderr, "  (%u, %u): %08X\n", i % 8, i / 8, (*p)[i]); ok = false; }
    }
    check(ok, std::string("a texture along ") + (steep ? "a steep" : "a level") + " line " + std::to_string(int(width)) + " wide, " + std::to_string(int(times)) + " times" + (s.bridge.render_error() ? std::string(": ") + s.bridge.render_error() : ""));
  }
  for (uint32_t i = 0; i < 0x10000; i += 4) wr32(IMG + i, 0);
  // Limits that GX2 itself never sets apart
  for (const uint32_t off : {26u, 27u}) {
    Stage s; const uint32_t one[] = {gfx::head(gfx::CLIP, 1), 1u << 24 | 1u << off}; s.bridge.submit(one, 2);
    floats(VERTS, {-1, .125f, -3, 1, 1, 0, 0, 1, 1, .125f, 3, 1, 1, 0, 0, 1}); call("GX2SetLineWidth", {}, {1}); call("GX2DrawEx", {2, 2, 0, 1});
    const auto* p = s.screen();
    bool ok = p;                                                     // z is from -1 to 1 between a third and two thirds of the way, both inside of a diamond
    for (uint32_t i = 0; ok && i < 64; ++i) ok = same((*p)[i], i / 8 == 3 && (off == 26 ? i % 8 < 5 : i % 8 > 1) ? R : K);
    check(ok, std::string("a line with only its ") + (off == 26 ? "far" : "near") + " limit" + (s.bridge.render_error() ? std::string(": ") + s.bridge.render_error() : "")); }
  if (card) {
    // More pixels than the card's buffer holds in one go, one over the other
    constexpr uint32_t WIDE = 64, COUNT = 1600, PLACE = 0x1A000000;
    auto many = [&] {
      Stage s; surface_at(COLOR, 0x1A, 2, IMAGE, 2); set(COLOR + 4, {WIDE, WIDE}); call("GX2CalcSurfaceSizeAndAlignment", {COLOR}); call("GX2InitColorBufferRegs", {COLOR});
      call("GX2ClearColor", {COLOR}, {0, 0, 0, 1}); call("GX2SetColorBuffer", {COLOR, 0});
      floats(VIEW, {WIDE / 2, WIDE / 2, -float(WIDE / 2), WIDE / 2, .5f, .5f}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, WIDE, WIDE});
      call("GX2SetBlendControl", {0, 1, 1, 0, 0, 0, 0, 0}); call("GX2SetColorControl", {0xCC, 1, 0, 1}); call("GX2SetLineWidth", {}, {8});
      set(PS + 0x10, {3, 5, 5, 5});
      for (uint32_t i = 0; i < COUNT; ++i) floats(PLACE + 32 * i, {i % 2 ? 1.f : -1.f, float(i / 2 % 61) / 32 - .95f, 0, 1, 1 / 255.f, i % 2 / 255.f, 0, 1});
      call("GX2SetAttribBuffer", {0, 32 * COUNT, 32, PLACE}); call("GX2DrawEx", {2, COUNT, 0, 1});
      const auto* p = s.screen();
      return p ? *p : std::vector<uint32_t>(1);
    };
    auto* const real = std::exchange(card, nullptr);
    const auto want = many();
    card = real;
    const auto got = many();
    bool ok = got.size() == want.size() && want.size() == WIDE * WIDE;
    for (size_t i = 0; ok && i < want.size(); ++i) ok = got[i] >> 24 == want[i] >> 24;                // whole steps of red. The green ones are rounded each time
    check(ok, "more pixels of lines than the card takes in one go");
    for (uint32_t i = 0; i < COUNT * 32; i += 4) wr32(PLACE + i, 0);
  }
  // Both ways a line has only a front.
  for (const bool turned : {false, true}) {
    Stage s; depth_buffer(0x11, 0); call("GX2SetStencilMask", {0xFF, 0xFF, 5, 0xFF, 0xFF, 5});
    call("GX2SetDepthStencilControl", {0, 0, 7, 1, 1, 7, 2, 0, 0, 7, 1, 0, 0});        // the front puts 5 there, the back 0
    call("GX2SetLineWidth", {}, {1}); const float x = turned ? .5625f : -.6875f;
    floats(VERTS, {x, .375f, 0, 1, 1, 0, 0, 1, -.125f - x, .375f, 0, 1, 1, 0, 0, 1}); call("GX2DrawEx", {2, 2, 0, 1});
    call("GX2SetDepthStencilControl", {0, 0, 7, 1, 0, 2, 0, 0, 0, 7, 0, 0, 0}); s.full(GREEN);
    const auto* p = s.screen();
    bool ok = p;
    for (uint32_t i = 0; ok && i < 64; ++i) ok = same((*p)[i], i / 8 == 2 && (turned ? i % 8 > 1 && i % 8 < 7 : i % 8 > 0 && i % 8 < 6) ? G : K);
    check(ok, std::string("a line has a front and no back") + (turned ? ", turned" : "")); }
}
// Which way of drawing lines a card gets. S4_LINES says what its own test of them sees.
void setting(const char* name, const char* value) {
#ifdef _WIN32
  _putenv_s(name, value);
#else
  setenv(name, value, 1);
#endif
}
void streams();
void vertex_textures();
void three_corners();
void rectangle_sources();
void line_modes() {
  if (!card) return;
  const std::string before = std::getenv("S4_LINES") ? std::getenv("S4_LINES") : "";
  gfx::Card* const other = card;
  for (const std::string only : {"", "bresenham", "default", "exact", "none"}) {
    setting("S4_LINES", only.c_str());
    std::string why;
    std::unique_ptr<gfx::Card> mine(gfx::open_vulkan(why, true));
    card = mine.get();
    auto told = [&](const char* what) { return mine->report().find(what) != std::string::npos; };
    const std::string name = only.empty() ? "the card's own lines" : "S4_LINES=" + only;
    { Stage s; s.bridge.keep_going();                                // the first line comes in the middle of a picture
      depth_buffer(0x11); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.left(BLUE, .75f);
      check(!told("LINES"), name + ": nothing is asked before the first line");
      level_line(2.5f, RED); s.strip({{0, 1, .5f, 1}, {0, -1, .5f, 1}, {1, 1, .5f, 1}, {1, -1, .5f, 1}}, GREEN); level_line(5.5f, RED);
      const bool none = told("LINES 1 wide: refused");
      const auto* p = s.screen();
      bool ok = p;
      for (uint32_t i = 0; ok && i < 64; ++i) ok = same((*p)[i], !none && (i / 8 == 2 || i / 8 == 5) && i % 8 > 0 && i % 8 < 6 ? R : i % 8 < 4 ? B : G);
      check(ok, name + ": two lines between triangles" + (none ? ", which are left out" : ""));
      check(s.bridge.left_out().size() == none && s.bridge.left_out().count(OTHER_LINES) == none, name + ": and nothing else is left out");
      const std::string report = mine->report();
      check(report.find("LINES") == report.rfind("LINES"), name + ": it is asked once");
      if (only.empty()) std::printf("%s\n", report.substr(report.find("LINES")).c_str());
      check(only == "" || told(only == "bresenham" ? "LINES 1 wide: Bresenham mode" : only == "default" ? "LINES 1 wide: default mode" : only == "exact" ? "LINES 1 wide: pixel by pixel" : "LINES 1 wide: refused"), name + " decides: " + report.substr(report.find("LINES"))); }
    if (only == "none") { Stage s; level_line(2.5f, RED); s.refused(OTHER_LINES); }
    if (only == "bresenham" || only == "exact") for (const bool seen : {false, true}) {              // Vulkan has no alpha to mask for Bresenham lines
      Stage s; call("GX2SetAlphaToMask", {1, 0}); level_line(2.5f, {1, 0, 0, seen ? 1.f : 0.f}); const auto* p = s.screen();
      bool ok = p;
      for (uint32_t i = 0; ok && i < 64; ++i) ok = same((*p)[i], seen && i / 8 == 2 && i % 8 > 0 && i % 8 < 6 ? R : K);
      check(ok, name + ": a line with alpha to mask, " + (seen ? "all of it" : "nothing of it")); }
    if (only == "exact") { shapes(); random_lines(); line_scenes(); lines_with_textures(); streams(); vertex_textures(); three_corners(); rectangle_sources(); }
    card = other;
  }
  setting("S4_LINES", before.c_str());
}
// Uniform blocks and vertex buffers that the programs name and the game did not bind, or not in full. Without all
// their bytes a draw is refused. With pictures that may be wrong what they lack is zero, never what lies behind them.
void missing_buffers() {
  constexpr uint32_t WRITE = 1u << 4, LAST = 1u << 31, BLOCK = PROG + 400 * 8, NEW = FETCH + 0x80, ELEMENTS = BASE + 0x1600;
  auto block = [&](uint32_t bytes) {
    for (uint32_t i = 0; i < 8; ++i) wr32(BLOCK + 4 * i, ppc::swapped(0x3F800000));
    set(PS + 0xA4, {48, PROG + 64 * 8, 0}); set(PS + 0xB0, {1, TABLE + 16}); set(TABLE + 16, {0, 3, 32});
    code(64, 2 | 3u << 22 | 1u << 30, 8u << 26 | 3u << 18); code(65, 0, DONE | END | XYZW);
    for (uint32_t k = 0; k < 4; ++k) code(66 + k, (k == 1 || k == 2 ? 129u : 128u) | k << 10 | (k == 3) * LAST, WRITE | 25u << 7 | k << 29);
    call("GX2SetPixelUniformBlock", {3, bytes, bytes ? BLOCK : 0});
  };
  for (const uint32_t row : {0u, 19u, 255u}) {
    Stage s;
    set(PS + 0xA4, {48, PROG + 64 * 8, 0});
    code(64, 2, 8u << 26 | 3u << 18); code(65, 0, DONE | END | XYZW);
    for (uint32_t k = 0; k < 4; ++k)
      code(66 + k, (256u + row) | k << 10 | (k == 3) * LAST, WRITE | 25u << 7 | k << 29);
    floats(BLOCK, {1, 0, 0, 1}); call("GX2SetPixelUniformReg", {row * 4, 4, BLOCK}); s.full(GREEN);
    floats(BLOCK, {0, 0, 1, 1}); call("GX2SetPixelUniformReg", {row * 4, 4, BLOCK}); s.left(GREEN);
    s.expect(B, R, "uniform register range at row " + std::to_string(row));
  }
  { Stage s; block(32); s.full(GREEN); s.full(GREEN);
    for (uint32_t i = 0; i < 8; ++i) wr32(BLOCK + 4 * i, 0);
    s.left(GREEN);
    s.expect(0, 0xFFFFFFFFu, "in-place uniform edit after two identical submissions"); }
  { Stage s; s.bridge.keep_going(); block(32); s.full(GREEN);
    call("GX2SetPixelUniformBlock", {3, 16, BLOCK}); s.left(GREEN);
    s.expect(R, 0xFFFFFFFFu, "shorter uniform binding must zero the missing tail"); }
  const char* note = "a uniform block that is missing or too short goes on with zeros";
  for (const auto& [bytes, tint] : {std::pair{32u, 0xFFFFFFFFu}, std::pair{16u, R}, std::pair{20u, R}, std::pair{0u, 0u}}) {
    { Stage s; block(bytes); s.full(GREEN);
      if (bytes == 32) s.expect(tint, tint, "a whole uniform block"); else s.refused(gfx::explain(DrawIssue::UniformBlock)); }
    Stage s; s.bridge.keep_going(); block(bytes); s.full(GREEN); s.expect(tint, tint, "a uniform block with " + std::to_string(bytes) + " of 32 bytes");
    check(s.bridge.scan().assumed().count(note) == (bytes != 32), "which is written down"); }
  set(PS + 0xB0, {0, 0});
  for (const bool there : {true, false}) {                           // positions from one buffer, colors from another
    Stage s; s.bridge.keep_going();
    set(ELEMENTS, {3, 0, 0, 0x813, 0, 0, 0x00010203, 3, 1, 1, 16, 0x813, 0, 0, 0x00010203, 3});
    call("GX2InitFetchShaderEx", {NEW, ELEMENTS + 0x80, 2, ELEMENTS, 0, 0}); call("GX2SetFetchShader", {NEW});
    call("GX2SetAttribBuffer", {1, there ? 128u : 0u, 32, there ? VERTS : 0}); s.full(RED);
    s.expect(there ? R : 0, there ? R : 0, there ? "two vertex buffers" : "a vertex buffer that is not there");
    check(s.bridge.scan().assumed().count("a vertex buffer that nothing is bound to is zero") == !there && !s.bridge.scan().assumed().count("vertices past the end of their buffer are zero"), "is written down"); }
  { Stage s; call("GX2SetFetchShader", {NEW}); call("GX2SetAttribBuffer", {1, 0, 32, 0}); s.full(RED); s.refused(gfx::explain(DrawIssue::AttributeBuffer)); }
  // Something else is wrong too: that decides
  { Stage s; s.bridge.keep_going(); block(16); wr32(PS + 0xA8, 0); s.full(GREEN); check(s.bridge.left_out().count(gfx::explain(DrawIssue::PixelShader)) == 1, "a missing program still counts"); }
  set(PS + 0xB0, {0, 0});
  // Rows by an index from the vertex: two of them lie past the end. The pixel's own block, all ones, comes after that one.
  for (const bool full : {true, false}) {
    Stage s; s.bridge.keep_going();
    constexpr uint32_t ONES = PROG + 440 * 8;
    set(PS + 0xA4, {48, PROG + 64 * 8, 0}); code(64, 2 | 3u << 22 | 1u << 30, 8u << 26 | 3u << 18); code(65, 0, DONE | END | XYZW);
    for (uint32_t k = 0; k < 4; ++k) code(66 + k, k << 10 | (129u | k << 10) << 13 | (k == 3) * LAST, WRITE | 1u << 7 | k << 29);
    for (uint32_t i = 0; i < 16; ++i) wr32(ONES + 4 * i, ppc::swapped(0x3F800000));
    call("GX2SetPixelUniformBlock", {3, 64, ONES});
    for (unsigned i = 0; i < 4; ++i) set(BLOCK + 16 * i, {0, ppc::swapped(0x3F800000u), 0, ppc::swapped(0x3F800000u)});
    call("GX2SetVertexUniformBlock", {2, full ? 64u : 32u, BLOCK});
    constexpr uint32_t OWN = BASE + 0x1000;
    for (uint32_t i = 0; i < 0x134; i += 4) wr32(OWN + i, os::rd32(VS + i));
    set(OWN + 0xD0, {64, PROG + 384 * 8, 0});
    code(384, 0, 19u << 23); code(385, 6, 1u << 23);
    code(386, 1u << 15 | 60 | 1u << 13, 39u << 23 | XYZW); code(387, 2u << 15 | 0 | 2u << 13, DONE | END | XYZW);
    code(390, 2u << 5 | 0x82u << 8, 2 | XYZW << 9 | 1u << 21); code(391, 0, 0);
    call("GX2SetVertexShader", {OWN}); s.full(RED);
    const auto* p = s.screen();
    check(p && same((*p)[0], full ? G : 0x00EF00EF) && same((*p)[7], full ? G : 0x00100010) && same((*p)[63], full ? G : 0x00100010), full ? "rows of a uniform block by an index" : "a row past the end of its block is zero"); }
}
// Depth that the game wrote itself, of which a draw only changes the stencil. Every bit of the depth has to survive the
// way to the card and back, also on a card without a format of 24 bits (S4_D24=0).
void depth_from_memory() {
  constexpr uint32_t PLACE = 0x1A000000, WORDS = 32 * 16;
  const uint32_t some[] = {0, 1, 2, 3, 0x7FFFFF, 0x800000, 0x800001, 0xFFFFFF, 0xFFFFFE, 0x400000, 0x3FFFFF, 0x555555, 0x2AAAAB, 0x10001, 0xFFFF, 0xABCDEF};
  for (const bool drawn : {false, true}) {                           // true: the card has it as a color picture before
  Stage s;
  std::vector<uint32_t> old(WORDS);
  const uint32_t from = drawn ? PLACE + 0x20000 : PLACE;
  for (uint32_t i = 0; i < WORDS; ++i) wr32(from + 4 * i, ppc::swapped(old[i] = (i < 256 ? some[i % 16] ^ (i >= 128 ? i * 0x10204u & 0xFFFFFF : 0) : i * 0x9E3779B1u >> 8) | (i & 255) << 24));
  if (drawn) {
    auto rows = [](uint32_t at, uint32_t place) { surface_at(at, 0x1A, 4, place, 2); set(at + 4, {32, 16}); call("GX2CalcSurfaceSizeAndAlignment", {at}); call("GX2InitColorBufferRegs", {at}); };
    rows(TEX, from); rows(SECOND, PLACE + 0x10000); call("GX2CopySurface", {TEX, 0, 0, SECOND, 0, 0});
    rows(TEX, PLACE); call("GX2CopySurface", {SECOND, 0, 0, TEX, 0, 0});
  }
  surface_at(DEPTH, 0x11, 4, PLACE, 4); call("GX2InitDepthBufferRegs", {DEPTH}); call("GX2SetDepthBuffer", {DEPTH});
  call("GX2SetStencilMask", {255, 255, 0x5A, 255, 255, 0x5A});
  call("GX2SetDepthStencilControlReg", {0}); call("GX2SetDepthStencilControl", {0, 0, 7, 1, 0, 7, 2, 2, 2, 7, 2, 2, 2});   // always, and write the reference
  s.full(RED); s.expect(R, R, "a draw that writes stencil into a depth buffer from memory");
  surface_at(TEX, 0x1A, 1, PLACE, 1); set(TEX + 4, {64, 8}); call("GX2CalcSurfaceSizeAndAlignment", {TEX});                    // the same bytes as rows
  std::vector<uint64_t> now;
  check(s.bridge.inspect(TEX, now) && now.size() >= WORDS, "the depth buffer in memory");
  now.resize(WORDS);
  const gfx::aperture::Addressing layout({32, 16, 4, 4, 0, 0, 1, 0});
  unsigned wrong = 0, marked = 0;
  for (uint32_t y = 0; y < 16; ++y) for (uint32_t x = 0; x < 32; ++x) {
    const uint32_t at = layout.offset(x, y) / 4, got = uint32_t(now[at]);
    const bool in = x < SIDE && y < SIDE;
    wrong += (got & 0xFFFFFF) != (old[at] & 0xFFFFFF) || got >> 24 != (in ? 0x5A : old[at] >> 24); marked += in && got >> 24 == 0x5A;
  }
  check(!wrong && marked == SIDE * SIDE, "24 bits of depth stay as they were, " + std::to_string(wrong) + " wrong" + (drawn ? ", drawn as a color before" : ""));
  for (uint32_t i = 0; i < WORDS; ++i) { wr32(PLACE + 4 * i, 0); wr32(from + 4 * i, 0); }
  }
}
// A pixel program that gives its own depth: red, whatever the triangle says.
void own_depth() {
  auto program = [](uint32_t control) {
    set(PS + 0xA4, {16, PROG + 64 * 8, 0}); wr32(PS + 0x9C, control);
    code(64, 0, 39u << 23 | XYZW); code(65, 61, DONE | END | 0 | 7u << 3 | 7u << 6 | 7u << 9);
  };
  for (const uint32_t control : {1u, 0u}) {
    Stage s; depth_buffer(0x80E); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(BLUE, .5f); program(control);
    s.left({.25f, 1, 0, 1}, .75f); s.full({.75f, 0, 0, 1}, .25f);
    s.expect(control ? 0x40FF00FF : 0xBF0000FF, control ? B : 0xBF0000FF, control ? "depth from the program" : "a depth that is switched off"); }
  { Stage s; depth_buffer(0x80E); call("GX2SetDepthOnlyControl", {1, 1, 1}); program(3); s.full(RED); s.refused("a pixel that sets its stencil or coverage"); }
  wr32(PS + 0x9C, 0);
  // A second position is the size of points, which triangles do not have
  code(1, 60 | 1u << 13 | 1u << 15 | 0u << 17, 39u << 23 | XYZW); code(2, 61 | 1u << 13 | 2u << 15, 39u << 23 | XYZW); code(3, 2u << 13 | 2u << 15, DONE | END | XYZW);
  wr32(VS + 0xD0, 32);
  { Stage s; s.left(RED); s.expect(R, K, "the size of a point says nothing about a triangle"); }
  wr32(VS + 0x38, 1u << 22 | 1); { Stage s; s.left(RED); s.refused("clip or cull distances"); }
  wr32(VS + 0x38, 0); wr32(VS + 0xD0, 24);
  code(1, 60 | 1u << 13 | 1u << 15, DONE | XYZW); code(2, 2u << 13 | 2u << 15, DONE | END | XYZW);
}
void depth_offset() {
  auto control = [](uint32_t front, uint32_t back) { call("GX2SetPolygonControl", {0, 0, 0, 0, 2, 2, front, back, 0}); };
  auto offset = [](double constant, double slope, double limit = 0) { call("GX2SetPolygonOffset", {}, {constant, slope, constant, slope, limit}); };
  for (const auto& [format, step] : {std::pair{5u, 1 / 65536.f}, std::pair{0x11u, 1 / 16777216.f}, std::pair{0x80Eu, 1 / 16777216.f}}) {
    const auto name = ", format " + std::to_string(format);
    Stage s; depth_buffer(format); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(RED, .5f);
    control(1, 1); offset(-8, 0); s.left(GREEN, .5f + 12 * step); s.expect(R, R, "too little to be nearer" + name);
    offset(-16, 0); s.left(GREEN, .5f + 12 * step); s.expect(G, R, "enough to be nearer" + name);
    control(0, 0); s.full(BLUE, .5f + 12 * step); s.expect(G, R, "switched off" + name);
  }
  for (const auto& [slope, limit, tint] : {std::tuple{-.5, 0., R}, std::tuple{-1., 0., G}, std::tuple{-1., -.03, R}}) {
    Stage s; depth_buffer(0x11); call("GX2SetDepthOnlyControl", {1, 1, 1});                  // from a quarter to three quarters away, a sixteenth for each pixel
    s.strip({{-1, 1, -.5f, 1}, {-1, -1, -.5f, 1}, {1, 1, .5f, 1}, {1, -1, .5f, 1}}, RED);
    control(1, 1); offset(0, slope, limit);
    s.strip({{-1, 1, -.4f, 1}, {-1, -1, -.4f, 1}, {1, 1, .6f, 1}, {1, -1, .6f, 1}}, GREEN);  // a twentieth farther
    s.expect(tint, tint, "a slope of " + std::to_string(slope) + ", not more than " + std::to_string(limit));
  }
  { Stage s; depth_buffer(0x11); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(RED, .5f); control(1, 0); offset(-16, 0); s.left(GREEN, .5f);
    s.expect(G, R, "only the front moves"); }
  for (const bool turned : {false, true}) {                          // a front and a back at the same place, both a little farther than the red
    Stage s; depth_buffer(0x11); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(RED, .5f); call("GX2SetPolygonControl", {turned, 0, 0, 0, 2, 2, 1, 1, 0});
    call("GX2SetPolygonOffset", {}, {-32, 0, -8, 0, 0});              // only the front moves enough
    const float z = 24 / 16777216.f;                                 // 12 steps
    s.strip({{-1, 1, z, 1}, {-1, -1, z, 1}, {0, 1, z, 1}, {0, -1, z, 1}}, GREEN); s.strip({{0, -1, z, 1}, {0, 1, z, 1}, {1, -1, z, 1}, {1, 1, z, 1}}, BLUE);
    s.expect(turned ? R : G, turned ? B : R, turned ? "each side moves by its own numbers, clockwise in front" : "each side moves by its own numbers"); }
  { Stage s; depth_buffer(0x11); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(RED, .5f); control(1, 0); offset(-16, 0);
    call("GX2SetBlendControl", {0, 4, 5, 0, 0, 0, 0, 0}); call("GX2SetColorControl", {0xCC, 1, 0, 1}); s.left(GREEN, .5f);
    if (card) s.refused("polygon offset that is not the same on both sides"); else s.expect(G, R, "with blending the order counts"); }
  { Stage s; depth_buffer(0x11); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(RED, .5f); call("GX2SetPolygonControl", {0, 0, 1, 0, 2, 2, 1, 0, 0}); offset(-16, 0); s.left(GREEN, .5f);
    s.expect(G, R, "the front moves and the back is not drawn"); }
}
void mipmaps() {
  // 8x8 red, 4x4 green, 2x2 blue, 1x1 white, in plain rows. A target of 8 pixels shows the texture 1, 2, 4 and 8 times.
  auto picture = [](Stage& s, uint32_t mip_filter, uint32_t bias = 0) {
    sampling(0x19060000, 0x1A, 1, SIDE, 1, 4, 0x19070000);
    const uint32_t offsets[] = {0, os::rd32(TEX + 68), os::rd32(TEX + 72)}, tint[] = {G, B, 0xFFFFFFFF};
    for (uint32_t i = 0; i < 64 * 8; ++i) wr32(0x19060000 + i * 4, R);
    for (uint32_t m = 0; m < 3; ++m) for (uint32_t i = 0; i < 64u * (4u >> m); ++i) wr32(0x19070000 + offsets[m] + i * 4, tint[m]);
    call("GX2InitSamplerZMFilter", {SAMP, 1, mip_filter}); wr32(SAMP + 4, 0x3FFu << 10 | bias << 20);
    call("GX2SetPixelSampler", {SAMP, 0});
    (void)s;
  };
  for (const auto& [times, tint] : std::initializer_list<std::pair<float, uint32_t>>{{.5f, R}, {1, R}, {2, G}, {4, B}, {8, 0xFFFFFFFF}, {16, 0xFFFFFFFF}}) {
    Stage s; picture(s, 1); textured_full(s, times); s.expect(tint, tint, "mipmap for " + std::to_string(times)); }
  { Stage s; picture(s, 1); textured_full(s, 1);                     // four times across, once down, and the other way
    for (int axis = 0; axis < 2; ++axis) {
      for (int i = 0; i < 4; ++i) { floats(VERTS + i * 32 + 16, {(i >= 2) * (axis ? 1.f : 4.f), (i % 2) * (axis ? 4.f : 1.f)}); }
      call("GX2DrawEx", {6, 4, 0, 1}); s.expect(B, B, axis ? "mipmap by height" : "mipmap by width"); } }
  { Stage s; picture(s, 0); textured_full(s, 4); s.expect(R, R, "mipmaps off"); }
  { Stage s; picture(s, 2, 32); textured_full(s, 2); s.expect(0x008080FF, 0x008080FF, "half way between two mipmaps, by the level offset"); }
}
// A vertex shader that writes to memory, then a draw that reads what it wrote: how the game bends its characters.
void streams() {
  constexpr uint32_t WRITER = BASE + 0x1000, STREAM_INFO = BASE + 0x1200, OUT = 0x19080000;
  auto start = [&](uint32_t bytes) {
    for (uint32_t i = 0; i < 0x134; i += 4) wr32(WRITER + i, os::rd32(VS + i));
    set(WRITER + 0xD0, {32, PROG + 384 * 8, 0}); set(WRITER + 0x110, {1, 32, 0, 0, 0});
    code(384, 0, 19u << 23);
    code(385, 1u << 15 | 3u << 30, 32u << 23 | 1u << 17 | 15u << 12 | 7);   // two registers of four words
    code(386, 60 | 1u << 13 | 1u << 15, DONE | END | XYZW);
    set(STREAM_INFO, {bytes, OUT, 32, 0, 0, 0, 0, BASE + 0x1300});
    call("GX2SetVertexShader", {WRITER});
    call("GX2SetStreamOutBuffer", {0, STREAM_INFO}); call("GX2SetStreamOutContext", {0, STREAM_INFO, 1});
    call("GX2SetStreamOutEnable", {1}); call("GX2SetRasterizerClipControl", {0, 1});
  };
  auto corners = [](float x0, float x1, Color c) {
    uint32_t at = VERTS;
    for (const auto& [x, y] : std::initializer_list<std::pair<float, float>>{{x0, 1}, {x0, -1}, {x1, 1}, {x1, -1}}) { floats(at, {x, y, 0, 1, c.r, c.g, c.b, c.a}); at += 32; }
  };
  auto show = [](uint32_t vertices) {
    call("GX2SetStreamOutEnable", {0}); call("GX2SetRasterizerClipControl", {1, 1}); call("GX2SetVertexShader", {VS});
    call("GX2SetFetchShader", {FETCH + 0x40});                       // the same attributes without a byte swap
    call("GX2SetAttribBuffer", {0, 32 * vertices, 32, OUT});
  };
  // Reading one strip across two distinct held ranges forces both
  // streams back to the CPU. Exercise active, submitted and retired
  // producers, including reuse of a command batch after its fence.
  for (unsigned advance : {0u, 1u, 4u}) {
    Stage s;
    start(256);
    corners(-1, 0, RED);
    call("GX2DrawEx", {1, 4, 0, 1});
    call("GX2SaveStreamOutContext", {0, STREAM_INFO});
    if (card) for (unsigned i = 0; i < advance; ++i) card->next_frame();
    corners(0, 1, GREEN);
    call("GX2SetStreamOutContext", {0, STREAM_INFO, 0});
    call("GX2DrawEx", {1, 4, 0, 1});
    show(8);
    call("GX2DrawEx", {6, 8, 0, 1});
    s.expect(R, G, "a single strip spanning two stream outputs");
    check(!card || s.bridge.scan().vertices_back() == 2, "both parts of the strip came back");
  }
  { Stage s; start(256);
    const auto memory = state::hash_memory();
    corners(-1, 0, RED); const auto drawn = state::hash_memory();
    call("GX2DrawEx", {1, 4, 0, 1});
    check(state::hash_memory() == drawn && memory != drawn && !os::rd32(OUT), "stream output leaves guest memory alone");
    check(s.bridge.streamed() == 4 && !s.bridge.render_error(), "four vertices streamed");
    call("GX2SaveStreamOutContext", {0, STREAM_INFO});
    corners(0, 1, GREEN); call("GX2SetStreamOutContext", {0, STREAM_INFO, 0});               // go on after them
    call("GX2DrawEx", {1, 4, 0, 1});
    show(8); call("GX2DrawEx", {6, 4, 0, 1}); call("GX2DrawEx", {6, 4, 4, 1});
    s.expect(R, G, "drawn from streamed vertices, twice");
    check(s.bridge.scan().streams_here().empty() && !s.bridge.scan().vertices_back(), "and the card kept them for itself"); }
  { Stage s; start(0x400000);                                        // more than the card keeps: the oldest come back as bytes
    corners(-1, 0, RED); call("GX2DrawEx", {1, 4, 0, 1});
    set(STREAM_INFO + 0x20, {0x400000, OUT + 0x10000, 32, 0, 0, 0, 0, BASE + 0x1300}); corners(0, 1, GREEN);
    for (int i = 0; i < 24; ++i) {
      call("GX2SetStreamOutBuffer", {0, STREAM_INFO + 0x20}); call("GX2SetStreamOutContext", {0, STREAM_INFO + 0x20, 1}); call("GX2DrawEx", {1, 4, 0, 25000}); }
    show(4); call("GX2DrawEx", {6, 4, 0, 1});
    call("GX2SetAttribBuffer", {0, 32 * 100000, 32, OUT + 0x10000}); call("GX2DrawEx", {6, 4, 99996, 1});
    s.expect(R, G, "streams that outlive the card's own room");
    check(!card || s.bridge.scan().vertices_back() == 1, "only the oldest had to come back"); }
  { Stage s; start(256);                                             // indexed, and with part of each vertex left alone
    code(385, 1u << 15 | 3u << 30, 32u << 23 | 3u << 12 | 7);        // only x and y of the position
    for (uint32_t i = 0; i < 4; ++i) { set(OUT + 32 * i, {0, 0, 0, ppc::swapped(0x3F800000u), 0, 0, ppc::swapped(0x3F800000u), ppc::swapped(0x3F800000u)}); wr32(BASE + 0x1600 + i * 4, 3 - i); }
    set(WRITER + 0xD0, {24, PROG + 384 * 8, 0});
    corners(-1, 1, GREEN); call("GX2DrawIndexedEx", {1, 4, 9, BASE + 0x1600, 0, 1});
    show(4); call("GX2DrawEx", {6, 4, 0, 1});
    s.expect(B, B, "a stream in the order of its indices, over what memory has");
    check(s.bridge.scan().streams_here().empty(), "also on the card");
    for (uint32_t i = 0; i < 128; i += 4) wr32(OUT + i, 0); }
  { Stage s; start(128);
    // Two separate exports with step one and all four lanes enabled.
    code(385, 1u << 15, 32u << 23 | 15u << 12 | 3);
    code(386, 4 | 2u << 15, 32u << 23 | END | 15u << 12 | 3);
    corners(-1, 1, GREEN); call("GX2DrawEx", {1, 4, 0, 1});
    show(4); call("GX2DrawEx", {6, 4, 0, 1});
    s.expect(G, G, "component mask writes xyzw independently of stream burst step"); }
  { Stage s; start(128);
    // Fetch a color using the vertex ID in a vertex-stage TEX clause.
    constexpr uint32_t palette = PROG + 400 * 8;
    for (unsigned i = 0; i < 4; ++i) set(palette + 16 * i, {0, ppc::swapped(0x3f800000u), 0, ppc::swapped(0x3f800000u)});
    call("GX2SetVertexUniformBlock", {2, 64, palette});
    set(WRITER + 0xD0, {48, PROG + 384 * 8, 0});
    code(385, 4, 1u << 23);
    code(386, 1u << 15 | 3u << 30, 32u << 23 | END | 1u << 17 | 15u << 12 | 7);
    code(388, 2u << 5 | 0x82u << 8, 2 | XYZW << 9 | 1u << 21);
    code(389, 0, 0);
    corners(-1, 1, RED); call("GX2DrawEx", {1, 4, 0, 1});
    show(4); call("GX2DrawEx", {6, 4, 0, 1});
    s.expect(G, G, "vertex TEX clause reads palette rows into a stream"); }
  if (has_lines()) { Stage s; start(256);
    floats(VERTS, {-.6875f, .375f, 0, 1, 1, 0, 0, 1, .5625f, .375f, 0, 1, 1, 0, 0, 1}); call("GX2DrawEx", {1, 2, 0, 1});
    show(2); call("GX2SetLineWidth", {}, {1}); call("GX2DrawEx", {2, 2, 0, 1});
    const auto* p = s.screen();
    bool ok = p;
    for (uint32_t i = 0; ok && i < 64; ++i) ok = same((*p)[i], i / 8 == 2 && i % 8 > 0 && i % 8 < 6 ? R : K);
    check(ok, "a line between streamed vertices");
    const std::string report = card ? card->report() : "", way = report.substr(std::min(report.size(), report.find("LINES 1 wide")));
    const bool pixel_by_pixel = way.substr(0, way.find('\n')).find("pixel by pixel") != std::string::npos;
    check(s.bridge.scan().vertices_back() == pixel_by_pixel, "which only come back when the processor has to find the pixels"); }
  { Stage s; start(256); corners(-1, 0, RED); call("GX2DrawEx", {1, 4, 0, 1});
    for (uint32_t i = 0; i < 4 * 32; i += 4) wr32(OUT + i, ppc::swapped(os::rd32(VERTS + i)) ^ (i % 32 == 16 || i % 32 == 20 ? ppc::swapped(0x3F800000) : 0));
    show(4); call("GX2DrawEx", {6, 4, 0, 1});                        // the game wrote the same places itself, in green
    for (uint32_t i = 0; i < 4 * 32; i += 4) wr32(OUT + i, 0);
    s.expect(G, K, "what the game writes later counts"); }
  { Stage s; start(96); call("GX2DrawEx", {1, 4, 0, 1}); s.refused("stream buffer is full"); }
  { Stage s; start(256); call("GX2SetStreamOutContext", {0, STREAM_INFO + 4, 0}); call("GX2DrawEx", {1, 4, 0, 1}); s.refused("stream buffer or its position never set"); }
  { Stage s; start(256); call("GX2DrawEx", {6, 4, 0, 1}); s.refused("stream output of this primitive type"); }
}
void conditional_signs() {
  // CNDE_INT tests an integer, but either selected value can be a float.
  constexpr uint32_t negate = 1u << 12, last = 1u << 31, select = 28u << 13;
  for (bool first : {true, false}) {
    Stage s;
    set(PS + 0xA4, {24, PROG + 64 * 8, 0});
    code(64, 2, 8u << 26);
    code(65, 0, DONE | END | XYZW);
    code(66, (first ? 248u : 250u) | (first ? negate : 248u) << 13 | last,
         select | (first ? 248u : negate));
    s.full({-1, 0, 0, 1});
    s.expect(R, R, first ? "signed float in first choice" : "signed float in second choice");
  }
}
void extended_inputs() {
  if (!card) return;
  // Pass the vertex color through parameter nine into pixel register nine.
  Stage s;
  set(VS + 0x0C, {3, 0x03020100, 0x07060504, 0xFFFF0908});
  set(PS + 0x10, {10, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9});
  code(2, 9 | 2u << 13 | 2u << 15, DONE | END | XYZW);
  code(64, 9u << 15, DONE | END | XYZW);
  s.full(GREEN);
  s.expect(G, G, "ten pixel inputs use the tenth parameter");
  set(PS + 0x10, {17});
  s.full(RED);
  s.refused("unsupported pixel input configuration");
  set(VS + 0x0C, {1, 0xFFFFFF05});
  code(2, 2u << 13 | 2u << 15, DONE | END | XYZW);
  Stage::plain();
}
void mem1_tracking() {
  gfx::GuestPages guest;
  constexpr uint32_t at = ppc::MEM1_BASE + 0x8000, page = at >> 12;
  auto* bytes = ppc::span(at, 8192, true);
  std::memset(bytes, 0, 8192);
  state::save(13);
  const auto zero = guest.of(page), next = guest.of(page + 1);
  const auto reads = guest.looked;
  guest.touched(at, 8192, true);
  guest.touched(0, ~0u, true);
  check(guest.of(page) == zero && guest.of(page + 1) == next && guest.looked == reads,
        "texture flush preserves unchanged MEM1 pages");
  std::memset(ppc::span(at + 4095, 2, true), 7, 2);
  check(guest.of(page) != zero && guest.of(page + 1) != next, "a write across MEM1 pages refreshes both");
  check(state::load(13) && guest.of(page) == zero && guest.of(page + 1) == next, "restoring MEM1 refreshes both pages");
  const auto before = guest.looked;
  guest.touched(at, 1);
  check(guest.of(page) == zero && guest.looked == before + 4096, "CPU invalidation still forces a complete read");
  // Change a different part through an already writable pointer on each
  // frame. Only the page that changed should need a second, full read.
  bytes = ppc::span(at, 8192, true);
  uint64_t sums[2] = {guest.of(page), guest.of(page + 1)};
  for (unsigned frame = 2; frame <= 17; ++frame) {
    const auto prior = guest.looked;
    guest.next_frame();
    const unsigned changed = frame & 1;
    bytes[4096 * changed + 256 * (frame & 15)] = uint8_t(frame);
    const auto now = guest.of(page + changed);
    check(now != sums[changed] && guest.of(page + (1 - changed)) == sums[1 - changed] &&
          guest.looked == prior + 2 * 256 + 4096, "rolling check isolates a changed page");
    sums[changed] = now;
  }
  std::memset(ppc::span(at, 8192, true), 0, 8192);
  state::forget();
}

void chip_memory() {
  gfx::GpuMemory memory;
  std::vector<uint8_t> copy;
  constexpr uint32_t at = 0x19090FF0;                                // across two pages
  auto byte = [&](uint32_t i) { const auto* p = memory.read(at + i, 1, copy); return p ? int(*p) : -1; };
  uint8_t data[64];
  for (int i = 0; i < 64; ++i) data[i] = uint8_t(100 + i);
  for (uint32_t i = 0; i < 128; i += 4) wr32(at - 16 + i, 0x01010101);
  check(memory.read(at, 64, copy) == ppc::span(at, 64, false), "guest-only span across pages");
  memory.fetch = [](void*, uint32_t offset, uint32_t n, uint8_t* out) {
    if (offset != 128 || n != 32) return false;
    std::memset(out, 42, n);
    return true;
  };
  check(memory.hold(at + 16, 32, 128) && byte(0) == 1 && memory.settled() == 0,
        "unrelated guest read leaves stream on card");
  const auto* mixed = memory.read(at, 64, copy);
  check(mixed && mixed[15] == 1 && mixed[16] == 42 && mixed[47] == 42 && mixed[48] == 1 &&
        memory.settled() == 1, "stream creates the first page during a mixed read");
  memory.fetch = nullptr;
  for (uint32_t offset = 0; offset < 32; ++offset) {
    memory.clear();
    bool ok = memory.write(at + offset, data, 64);
    const auto* bytes = memory.read(at, 96, copy);
    for (uint32_t j = 0; j < 96; ++j)
      ok &= bytes && bytes[j] == (offset <= j && j < offset + 64 ? data[j - offset] : 1);
    ok &= memory.lose(at + offset + 1, 62);
    ok &= byte(offset) == 100 && byte(offset + 63) == 163 && !memory.read(at + offset, 64, copy);
    ok &= memory.write(at + offset + 1, data + 1, 62);
    bytes = memory.read(at + offset, 64, copy);
    check(ok && bytes && !std::memcmp(data, bytes, 64), "partial line ownership at offset " + std::to_string(offset));
  }
  memory.clear();
  check(memory.write(at, data, 64) && byte(0) == 100 && byte(63) == 163 && byte(64) == 1 && os::rd32(at) == 0x01010101, "two pages, and the guest's own bytes");
  wr32(at + 20, 0x02020202);                                         // the line from +16 to +47 is the game's again
  check(byte(15) == 115 && byte(16) == 1 && byte(20) == 2 && byte(47) == 1 && byte(48) == 148, "whole lines go back to the game");
  memory.write(at + 40, data, 1);                                    // the chip writes one byte of that line again
  check(byte(40) == 100 && byte(41) == 1 && byte(20) == 2, "old bytes of a line do not come back");
  memory.lose(at + 48, 4);
  check(byte(47) == 1 && byte(48) == -1 && byte(52) == 152 && !memory.read(at, 64, copy), "lost bytes are refused");
  memory.write(at + 48, data, 4);
  check(byte(48) == 100 && !memory.write(0x02, data, 0xFFFFFFFF), "written again");
  for (uint32_t i = 0; i < 128; i += 4) wr32(at - 16 + i, 0);
}
// Whole pictures in the card's own copy of memory. Here the card is an array.
void shared_memory() {
  static std::vector<uint8_t> there(0x10000);
  constexpr uint32_t at = 0x190A0000;
  unsigned fetched = 0;
  gfx::GpuMemory memory;
  memory.card = &fetched;
  memory.fetch_copy = [](void* n, uint32_t from, uint32_t bytes, uint8_t* to) { ++*static_cast<unsigned*>(n); std::copy_n(&there[from - at], bytes, to); return true; };
  std::vector<uint8_t> copy;
  auto byte = [&](uint32_t i) { const auto* p = memory.read(at + i, 1, copy); return p ? int(*p) : -1; };
  std::vector<std::pair<uint32_t, uint32_t>> sent;
  auto complete = [&](uint32_t from, uint32_t bytes) { sent.clear(); return memory.complete(at + from, bytes, [&](uint32_t a, const uint8_t* p, uint32_t n) { sent.push_back({a - at, n}); std::copy_n(p, n, &there[a - at]); return true; }); };
  for (uint32_t i = 0; i < 0x10000; i += 4) wr32(at + i, 0x07070707);
  std::fill(there.begin(), there.end(), 50);
  check(memory.own(at + 0x800, 0x2000) && memory.owns(at + 0x27FF, 1) && !memory.owns(at + 0x2800, 0x100) && !memory.owns(at, 0x800) && !fetched, "a picture that only the card has");
  check(!memory.own(at + 0x10, 0x100) && !memory.own(at, 0x90), "only whole pieces of 256 bytes");
  const uint64_t first = memory.stamp(at, 0x3000);
  check(first == memory.stamp(at, 0x3000), "nothing changed");
  check(complete(0x800, 0x2000) && sent.empty() && !fetched, "resident range across partial and full pages stays on the card");
  check(complete(0, 0x3000) && sent == std::vector<std::pair<uint32_t, uint32_t>>{{0, 0x800}, {0x2800, 0x800}} && there[0] == 7 && there[0x800] == 50 && !fetched, "the card gets what it lacks, and nothing else");
  check(byte(0x7FF) == 7 && !fetched && byte(0x800) == 50 && fetched == 1 && byte(0x801) == 50 && fetched == 1 && !memory.owns(at + 0x800, 0x100) && memory.owns(at + 0x900, 0x100), "one piece comes back, once");
  check(memory.stamp(at, 0x3000) != first, "and that counts as a change, to be safe");
  // The game writes a line inside of it and says so
  wr32(at + 0x1010, 0x02020202); memory.guest.touched(at + 0x1010, 4);
  const uint64_t second = memory.stamp(at, 0x3000);
  fetched = 0;
  check(complete(0x1000, 0x1000) && fetched == 1 && sent == std::vector<std::pair<uint32_t, uint32_t>>{{0x1000, 0x100}} && there[0x1010] == 2 && there[0x1000] == 7 && there[0x1020] == 50, "a line that the game wrote is the game's, for the card too");
  check(memory.stamp(at, 0x3000) != second && memory.owns(at + 0x1100, 0x100), "the rest stays there");
  // Without saying so it is noticed too, a little later
  check(complete(0x2000, 0x800), "a page nobody has touched yet");
  wr32(at + 0x2400, 0x03030303);
  bool seen = false;
  for (int i = 0; i < 16; ++i) { memory.guest.next_frame(); check(complete(0x2000, 0x800), "complete"); seen |= there[0x2400] == 3; }
  check(seen, "what the game wrote in silence is found within sixteen frames");
  // Memory nobody asked about for a while is read as a whole
  wr32(at + 0x8004, 0x04040404);
  check(memory.own(at + 0x8000, 0x1000) && byte(0x8004) == 50, "the card's picture is newer than what was there");
  wr32(at + 0x8004, 0x05050505);
  for (int i = 0; i < 5; ++i) memory.guest.next_frame();
  check(memory.own(at + 0x8000, 0x1000) && byte(0x8004) == 50, "also when the game had used the place in between");
  // Ordinary writes and lost bytes take pieces over. What they cover in part comes back first.
  std::fill(there.begin(), there.end(), 60);
  check(memory.own(at + 0x4000, 0x1000), "another picture");
  const uint8_t some[4] = {1, 2, 3, 4};
  check(memory.write(at + 0x4080, some, 4) && byte(0x407F) == 60 && byte(0x4080) == 1 && byte(0x4084) == 60 && memory.owns(at + 0x4100, 0x100), "a few bytes written into it");
  check(!memory.holes(at + 0x4000, 0x1000) && memory.lose(at + 0x4200, 0x100) && memory.holes(at + 0x4000, 0x1000) && byte(0x4200) == -1 && byte(0x4300) == 60, "a piece of it lost");
  check(memory.own(at + 0x4200, 0x100) && !memory.holes(at + 0x4000, 0x1000) && byte(0x4200) == 60, "and drawn again");
  check(memory.write(at + 0x7000, some, 4) && memory.lose(at + 0x7020, 32) &&
        memory.lose(at + 0x8000, 4096), "seed partial and full pages before upload");
  const auto before_page = memory.stamp(at + 0x8000, 4096);
  wr32(at + 0x7020, 0x09090909);
  memory.guest.touched(at + 0x7020, 4);
  check(memory.own(at + 0x7100, 0x2000) && byte(0x7000) == 1 && byte(0x7020) == 9 &&
        !memory.holes(at + 0x7000, 0x2000) && memory.stamp(at + 0x8000, 4096) != before_page,
        "upload retains clean edge bytes and replaces lost lines across pages");
  const auto left = memory.stamp(at + 0x7000, 4096), right = memory.stamp(at + 0x9000, 4096);
  check(memory.own(at + 0x7100, 0x2000) && memory.stamp(at + 0x7000, 4096) != left &&
        memory.stamp(at + 0x9000, 4096) != right, "repeat upload changes both edge versions");
  // A whole-page replacement can discard an older stream and old card
  // contents even after a guest edit. Neither requires a readback.
  check(memory.own(at + 0xA000, 0x4000) && memory.hold(at + 0xB100, 256, 128),
        "seed a stream inside resident pages");
  fetched = 0;
  const auto previous = memory.stamp(at + 0xC000, 4096);
  check(memory.own(at + 0xA000, 0x4000) && !memory.holds(at + 0xB100, 256) &&
        memory.stamp(at + 0xC000, 4096) != previous && !fetched, "fully covered stream is discarded");
  wr32(at + 0xA000, 0x11111111);
  wr32(at + 0xDFFC, 0x22222222);
  memory.guest.touched(at + 0xA000, 0x4000);
  check(memory.own(at + 0xA000, 0x4000) && !fetched && complete(0xA000, 0x4000) && sent.empty() &&
        byte(0xA000) == 60 && byte(0xDFFC) == 60, "full pages supersede guest changes at both ends");
  check(memory.own(at + 0xA100, 0x100) && memory.owns(at + 0xA200, 0x100),
        "single partial page retains the next piece");
  memory.fetch_copy = [](void*, uint32_t, uint32_t, uint8_t*) { return false; };
  check(memory.own(at + 0x6000, 0x100) && byte(0x6000) == -1, "nothing is made up when the card does not answer");
  for (uint32_t i = 0; i < 0x10000; i += 4) wr32(at + i, 0);
}

// Memory that is one picture after another, in every form and in random order. Each step copies pixels exactly, so the
// processor and the card have to agree about every bit.
struct Form { uint32_t at, width, height, format, mode, swizzle; };
struct Seen { std::string what; std::vector<uint64_t> pixels; };
constexpr uint32_t REGION = 0x1A000000, REGION_BYTES = 0x100000;
uint32_t image_bytes(uint32_t at) { return os::rd32(at + 32); }
void form_at(uint32_t at, Form& f, uint32_t use, uint32_t view = 0) {
  for (uint32_t i = 0; i < 0x100; i += 4) wr32(at + i, 0);
  set(at, {surface::D2, f.width, f.height, 1, 1, f.format, 0, use, 0, 0, 0, 0, f.mode});
  set(at + 0x74, {0, view, 1});
  call("GX2CalcSurfaceSizeAndAlignment", {at});
  f.at = f.at / os::rd32(at + 56) * os::rd32(at + 56);
  wr32(at + 36, f.at);
  if (surface::macro_tiled(os::rd32(at + 48))) wr32(at + 52, (os::rd32(at + 52) & ~0x700u) | f.swizzle << 8);
}
std::vector<Seen> random_scene(uint32_t seed, unsigned length) {
  std::vector<Seen> out;
  uint64_t state = seed * 0x9E3779B97F4A7C15ull + 1;
  auto roll = [&](uint32_t n) { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return uint32_t(state >> 33) % n; };
  // Two codes mean -1, and a card that draws signs in half floats keeps only one of them. With S4_SIGNED=1 it keeps both.
  // Otherwise no byte may be part of the other one.
  const char* signs = std::getenv("S4_SIGNED");
  const bool any_byte = signs && *signs == '1';
  auto word = [&] {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) { uint32_t b = roll(256); if (!any_byte && (b < 16 || (b >= 128 && b < 192))) b = (b & 15) | 64; v = v << 8 | b; }
    return v;
  };
  for (uint32_t i = 0; i < REGION_BYTES; i += 4) wr32(REGION + i, word());
  // Few places and few sizes, so that they meet
  std::vector<Form> forms;
  const uint32_t formats[] = {0x1A, 0x19, 0x219, 0x1A, 0x219, 0x0F, 0x07, 0x01, 0x1F, 0x05}, widths[] = {24, 64, 128, 200}, heights[] = {16, 40, 64, 96}, modes[] = {1, 2, 4, 4, 4};
  auto usual = [&](uint32_t format) { return any_byte ? format : format == 0x07 || format == 0x01 || format == 0x05 ? 0x0Fu : format; };       // halves of two words can be that code too
  for (int i = 0; i < 9; ++i) forms.push_back({REGION + roll(6) * 0x8000 + roll(2) * 0x3800, widths[roll(4)], heights[roll(4)], usual(formats[roll(10)]), modes[roll(5)], roll(2) * roll(8)});
  const uint32_t depth_formats[] = {0x11, 0x5, 0x80E, 0x11, 0x81C};
  for (int i = 0; i < 3; ++i) forms.push_back({REGION + roll(6) * 0x8000, widths[roll(4)], heights[roll(4)], depth_formats[any_byte ? roll(5) : 0], 4, 0});
  struct Held { uint32_t at, bytes, format; };
  std::vector<Held> held;                                            // what the renderer still has as a surface: the game must not write there
  auto takes = [&](uint32_t at, uint32_t bytes, uint32_t format = 0) { std::erase_if(held, [&](const Held& h) { return h.at < at + bytes && at < h.at + h.bytes; }); held.push_back({at, bytes, format}); };
  Stage s;
  auto look = [&](uint32_t structure, const std::string& what) {
    Seen now{what, {}};
    if (!s.bridge.inspect(structure, now.pixels)) now.what += std::string(": ") + (s.bridge.render_error() ? s.bridge.render_error() : "cannot be read");
    out.push_back(std::move(now));
  };
  auto target = [&](const Form& f) {
    floats(VIEW, {f.width * .5f, f.width * .5f, f.height * -.5f, f.height * .5f, .5f, .5f});
    call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, f.width, f.height});
  };
  auto number = [&] { return double(int(roll(3)) - 1); };
  for (unsigned step = 0; step < length && !s.bridge.render_error(); ++step) {
    const std::string name = "seed " + std::to_string(seed) + " step " + std::to_string(step);
    Form f = forms[roll(9)], g = forms[roll(9)], d = forms[9 + roll(3)];
    const bool sign = f.format == 0x219;
    switch (roll(9)) {
      case 0: {
        form_at(SECOND, f, 2); call("GX2InitColorBufferRegs", {SECOND});
        const double r = number(), green = number(), b = number(), a = number();
        call("GX2ClearColor", {SECOND}, {sign ? r : r * r, sign ? green : green * green, sign ? b : b * b, sign ? a : a * a});
        takes(f.at, image_bytes(SECOND));
        break;
      }
      case 1: case 2: case 3: case 4: {                              // some memory as a picture, copied into this one or a part of it
        form_at(SECOND, f, 2); call("GX2InitColorBufferRegs", {SECOND});
        g.format = f.format;
        if (roll(4) == 0) g.at = f.at + image_bytes(SECOND) / 0x800 * 0x800;            // right behind it
        form_at(TEX, g, 1);
        const uint32_t bytes = image_bytes(TEX), own = image_bytes(SECOND);
        if (g.at < f.at + own && f.at < g.at + bytes) break;         // not from a picture into itself
        if (g.at + bytes > REGION + REGION_BYTES) break;
        target(f);
        if (roll(2)) { const uint32_t x = roll(f.width) * roll(2), y = roll(f.height) * roll(2); call("GX2SetScissor", {x, y, 1 + roll(f.width - x), 1 + roll(f.height - y)}); }
        call("GX2SetColorBuffer", {SECOND, 0}); call("GX2SetDepthOnlyControl", {0, 0, 0});
        set(TEX + 0x74, {0, 1, 0, 1, 0x00010203}); call("GX2InitTextureRegs", {TEX}); call("GX2SetPixelTexture", {TEX, 0});
        call("GX2InitSampler", {SAMP, 0, 0}); call("GX2SetPixelSampler", {SAMP, 0});
        set(PS + 0xA4, {32, PROG + 64 * 8, 0}); set(PS + 0xD0, {1, TABLE}); set(TABLE, {0, 1, 0});
        code(64, 2, 1u << 23); code(65, 0, DONE | END | XYZW); code(66, 16, XYZW << 9 | 3u << 28); code(67, 1u << 23, 0);
        const float u = float(f.width) / float(g.width), v = float(f.height) / float(g.height);
        const float corners[4][8] = {{-1, 1, 0, 1, 0, 0, 0, 1}, {-1, -1, 0, 1, 0, v, 0, 1}, {1, 1, 0, 1, u, 0, 0, 1}, {1, -1, 0, 1, u, v, 0, 1}};
        const uint32_t how = roll(3);                                // a strip, a list or one large triangle
        const float large[3][8] = {{-1, 1, 0, 1, 0, 0, 0, 1}, {-1, -3, 0, 1, 0, 2 * v, 0, 1}, {3, 1, 0, 1, 2 * u, 0, 0, 1}};
        const int order[] = {0, 1, 2, 2, 1, 3};
        for (int i = 0; i < 6; ++i) for (int k = 0; k < 8; ++k) wr32(VERTS + i * 32 + k * 4, std::bit_cast<uint32_t>(how == 2 ? large[i % 3][k] : corners[how == 1 ? order[i] : i % 4][k]));
        call("GX2DrawEx", {how ? 4u : 6u, how == 1 ? 6u : how ? 3u : 4u, 0, 1});
        takes(f.at, own);
        break;
      }
      case 5: {                                                      // depth and stencil, whole or only one of them
        form_at(DEPTH, d, 4); call("GX2InitDepthBufferRegs", {DEPTH});
        // What a clear leaves alone is only known in a buffer that is still there
        const bool there = std::any_of(held.begin(), held.end(), [&](const Held& h) { return h.at == d.at && h.bytes == image_bytes(DEPTH) && h.format == d.format; });
        call("GX2ClearDepthStencilEx", {DEPTH, any_byte ? roll(256) : 0x41 + roll(63), there ? 1 + roll(3) : 3}, {roll(5) * .25});
        takes(d.at, image_bytes(DEPTH), d.format);
        break;
      }
      case 6: {                                                      // the game writes where no surface is
        const uint32_t at = REGION + roll(REGION_BYTES / 0x400 / 4) * 0x400 + roll(3) * 36, bytes = 4 + roll(0x1800) * 4;
        if (std::any_of(held.begin(), held.end(), [&](const Held& h) { return h.at < at + bytes && at < h.at + h.bytes; })) break;
        for (uint32_t i = 0; i < bytes; i += 4) wr32(at + i, word());
        call("GX2Invalidate", {0x42, at, bytes});
        break;
      }
      case 7: { const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)}; s.bridge.submit(swap, 1); break; }
      case 8: {
        form_at(SECOND, g, 2); g.format = f.format; g.width = f.width; g.height = f.height;
        form_at(SECOND, g, 2); form_at(TEX, f, 2);
        if (f.at < g.at + image_bytes(SECOND) && g.at < f.at + image_bytes(TEX)) break;
        if (g.at + image_bytes(SECOND) > REGION + REGION_BYTES) break;
        call("GX2CopySurface", {TEX, 0, 0, SECOND, 0, 0});
        takes(g.at, image_bytes(SECOND));
        break;
      }
    }
    if (roll(4) == 0) { Form any = forms[roll(9)]; form_at(TEX, any, 2); look(TEX, name + ", a picture of format " + std::to_string(any.format)); }
  }
  if (s.bridge.render_error()) out.push_back({"seed " + std::to_string(seed) + ": " + s.bridge.render_error(), {}});
  for (auto f : forms) { if (f.format == 0x81C || f.format == 0x80E || f.format == 0x11 || f.format == 0x5) f.format = f.format == 0x5 ? 0x5 : 0x1A; form_at(TEX, f, 2); look(TEX, "seed " + std::to_string(seed) + " at the end, format " + std::to_string(f.format)); }
  return out;
}
// Copies and clears of one mipmap or one slice. What must be where is worked out from the layout alone.
struct Whole { uint32_t dim, side, depth, mips, mode, swizzle, image, mipmaps; };
void whole_at(uint32_t at, Whole& w, uint32_t use, uint32_t view_mip = 0, uint32_t view_slice = 0, uint32_t view_slices = 1) {
  for (uint32_t i = 0; i < 0x100; i += 4) wr32(at + i, 0);
  set(at, {w.dim, w.side, w.side, w.depth, w.mips, 0x1A, 0, use, 0, 0, 0, 0, w.mode, w.swizzle << 8});
  set(at + 0x74, {view_mip, view_slice, view_slices});
  call("GX2CalcSurfaceSizeAndAlignment", {at});
  wr32(at + 36, w.image); wr32(at + 44, w.mipmaps);
}
uint32_t slices_of(const Whole& w, uint32_t mip) { return w.dim == surface::D3 ? std::max(w.depth >> mip, 1u) : w.depth; }
uint32_t spot(uint32_t structure, const Whole& w, uint32_t mip, uint32_t slice, uint32_t x, uint32_t y) {
  const auto l = surface::level({w.dim, w.side, w.side, w.depth, 0x1A, 0, os::rd32(structure + 48), false, false}, mip);
  const uint32_t swizzle = os::rd32(structure + 52), start = !mip ? os::rd32(structure + 36) : os::rd32(structure + 44) + (mip > 1 ? os::rd32(structure + 60 + 4 * mip) : 0);
  const gfx::aperture::Slice plane{l.pitch, l.height, 4, l.mode, slice, surface::macro_tiled(l.mode) && mip < (swizzle >> 16 & 255) ? swizzle >> 8 & 7 : 0, 0, 0};
  const uint32_t thick = plane.thickness();                          // that many slices share their tiles
  return start + slice / thick * thick * uint32_t(plane.size()) + gfx::aperture::Addressing(plane).offset(x, y);
}
void pieces() {
  constexpr uint32_t FROM = BASE + 0x1400, TO = BASE + 0x1500, HERE = 0x1A000000, THERE = 0x1A080000, ROOM = 0x80000;
  auto fill = [](uint32_t at, uint32_t salt) { for (uint32_t i = 0; i < ROOM; i += 4) wr32(at + i, (i * 0x9E3779B1u ^ salt) & 0x7F7F7F7F); };
  // What memory holds, with everything that is still in pictures
  auto bytes = [](Stage& s, uint32_t at) {
    surface_at(TEX, 0x1A, 1, at, 1); set(TEX + 4, {512, ROOM / 2048}); call("GX2CalcSurfaceSizeAndAlignment", {TEX});
    std::vector<uint64_t> now;
    if (!s.bridge.inspect(TEX, now)) now.clear();
    now.resize(ROOM / 4);
    return now;
  };
  const Whole kinds[] = {{surface::D2, 128, 1, 6, 4, 3, 0, 0}, {surface::D2, 64, 1, 4, 2, 0, 0, 0}, {surface::D2_ARRAY, 64, 5, 3, 4, 5, 0, 0}, {surface::CUBE, 64, 6, 4, 4, 0, 0, 0}, {surface::D3, 64, 4, 3, 2, 0, 0, 0}, {surface::D2_ARRAY, 64, 3, 1, 1, 0, 0, 0}, {surface::D2_ARRAY, 128, 4, 2, 8, 6, 0, 0}};
  for (size_t k = 0; k < std::size(kinds); ++k) for (size_t j = 0; j < std::size(kinds); ++j) {
    Whole a = kinds[k], b = kinds[j];
    a.image = HERE; a.mipmaps = HERE + 0x60000; b.image = THERE; b.mipmaps = THERE + 0x60000;
    fill(HERE, 0x12345678); fill(THERE, 0x5A5A5A5A);
    Stage s;
    whole_at(FROM, a, 1); whole_at(TO, b, 2);
    auto want = std::vector<uint64_t>(ROOM / 4);
    for (uint32_t i = 0; i < ROOM / 4; ++i) want[i] = ppc::swapped(os::rd32(THERE + i * 4));
    unsigned done = 0;
    std::vector<bool> loose(ROOM / 4);                               // padding: nobody looks
    for (uint32_t m = 0; m < a.mips; ++m) for (uint32_t n = 0; n < b.mips; ++n) if (a.side >> m == b.side >> n)
      for (uint32_t t = 0; t < slices_of(b, n); t += 1 + t) {
        const uint32_t f = (t + 1) % slices_of(a, m), side = a.side >> m;
        call("GX2CopySurface", {FROM, m, f, TO, n, t});
        const auto l = surface::level({b.dim, b.side, b.side, b.depth, 0x1A, 0, os::rd32(TO + 48), false, false}, n);
        for (uint32_t y = 0; y < l.height; ++y) for (uint32_t x = 0; x < l.pitch; ++x) {
          const uint32_t at = (spot(TO, b, n, t, x, y) - THERE) / 4;
          if (x < side && y < side) want[at] = ppc::swapped(os::rd32(spot(FROM, a, m, f, x, y))), loose[at] = false; else loose[at] = true;
        }
        ++done;
      }
    const auto name = "copies of pieces, surface " + std::to_string(k) + " into " + std::to_string(j);
    if (s.bridge.render_error()) { check(false, name + ": " + s.bridge.render_error()); continue; }
    const auto now = bytes(s, THERE);
    size_t wrong = 0, first = 0;
    for (size_t i = 0; i < now.size(); ++i) if (now[i] != want[i] && !loose[i] && !wrong++) first = i;
    check(done && !wrong, name + " (" + std::to_string(done) + " copies, " + std::to_string(wrong) + " wrong, first at " + std::to_string(first * 4) + ")");
  }
  for (size_t k = 0; k < std::size(kinds); ++k) {                    // clears: some slices of one level
    Whole b = kinds[k];
    b.image = THERE; b.mipmaps = THERE + 0x60000;
    fill(THERE, 0x5A5A5A5A);
    Stage s;
    const uint32_t mip = b.mips - 1, all = slices_of(b, mip), first = all > 1 ? 1 : 0, count = all > 2 ? all - 2 : 1;
    whole_at(TO, b, 2, mip, first, count);
    auto want = std::vector<uint64_t>(ROOM / 4);
    for (uint32_t i = 0; i < ROOM / 4; ++i) want[i] = ppc::swapped(os::rd32(THERE + i * 4));
    call("GX2ClearColor", {TO}, {1, 0, 1, 1});
    const auto l = surface::level({b.dim, b.side, b.side, b.depth, 0x1A, 0, os::rd32(TO + 48), false, false}, mip);
    for (uint32_t t = first; t < first + count; ++t) for (uint32_t y = 0; y < l.height; ++y) for (uint32_t x = 0; x < l.pitch; ++x) want[(spot(TO, b, mip, t, x, y) - THERE) / 4] = 0xFFFF00FF;
    check(bytes(s, THERE) == want && !s.bridge.render_error(), "clear of pieces, surface " + std::to_string(k));
  }
  // Blocks from and into surfaces whose newest pixels are in a picture
  { Stage s; Whole thick{surface::D3, 8, 4, 1, 3, 0, THERE, 0}, flat{surface::D2, 8, 1, 1, 2, 0, HERE, 0};
    fill(HERE, 1); fill(THERE, 2); whole_at(FROM, flat, 2); whole_at(TO, thick, 2);
    call("GX2InitColorBufferRegs", {FROM}); call("GX2SetColorBuffer", {FROM, 0}); s.full(RED); s.left(BLUE);
    call("GX2CopySurface", {FROM, 0, 0, TO, 0, 2}); call("GX2SetColorBuffer", {COLOR, 0}); s.full(GREEN);
    call("GX2CopySurface", {TO, 0, 2, COLOR, 0, 0}); s.expect(B, R, "a drawn picture into thick tiles, and those into a picture that is drawn"); }
  // A clear and a draw into the same slice and mipmap are the same picture
  { Stage s; Whole b{surface::CUBE, 32, 6, 3, 4, 3, THERE, THERE + 0x60000};
    whole_at(TO, b, 2, 2, 4); call("GX2InitColorBufferRegs", {TO}); call("GX2ClearColor", {TO}, {0, 0, 1, 1}); call("GX2SetColorBuffer", {TO, 0}); s.left(RED);
    whole_at(FROM, b, 1); call("GX2CopySurface", {FROM, 2, 4, COLOR, 0, 0}); s.expect(R, B, "clear and draw into one side of a small mipmap"); }
  auto bad = [&](Whole w, uint32_t mip, uint32_t slice, const char* reason) {
    Stage s; w.image = HERE; w.mipmaps = HERE + 0x60000; whole_at(FROM, w, 1);
    call("GX2CopySurface", {FROM, mip, slice, COLOR, 0, 0}); s.refused(reason);
  };
  bad({surface::D2, 16, 1, 2, 2, 0, 0, 0}, 2, 0, "copy of a surface without this mipmap or slice");
  bad({surface::D2, 16, 1, 2, 2, 0, 0, 0}, 1, 1, "copy of a surface without this mipmap or slice");
  bad({surface::D2, 32, 1, 2, 2, 0, 0, 0}, 1, 0, "copy between two sizes");
  { Stage s; Whole b{surface::D3, 8, 4, 1, 3, 0, THERE, 0}; whole_at(TO, b, 2, 0, 1); call("GX2ClearColor", {TO}, {1, 0, 0, 1}); s.refused("clear of a surface with thick tiles"); }
  // Blocks: compressed pictures, formats that nobody draws into, thick tiles. Each block has bytes of its own.
  struct Blocks { uint32_t format, bytes, block; };
  struct Form { uint32_t dim, depth, mode, swizzle; };
  const Blocks formats[] = {{0x31, 8, 4}, {0x33, 16, 4}, {0x35, 16, 4}, {8, 2, 1}, {0x1A, 4, 1}, {0x20, 8, 1}};
  const Form forms[] = {{surface::D2, 1, 4, 3}, {surface::D3, 8, 3, 0}, {surface::D3, 8, 7, 2}, {surface::D2_ARRAY, 6, 2, 0}, {surface::D2_ARRAY, 8, 13, 1}, {surface::D2, 1, 1, 0}};
  for (const auto& f : formats) for (const auto& one : forms) for (const auto& two : forms) {
    if (f.bytes == 16 && (one.mode == 3 || one.mode == 7 || one.mode == 13 || two.mode == 3 || two.mode == 7 || two.mode == 13)) continue;       // GX2 has none
    constexpr uint32_t WIDE = 60, HIGH = 36, LEVELS = 3;
    auto make = [&](uint32_t at, const Form& form, uint32_t image, uint32_t use) {
      for (uint32_t i = 0; i < 0x100; i += 4) wr32(at + i, 0);
      set(at, {form.dim, WIDE, HIGH, form.depth, LEVELS, f.format, 0, use, 0, 0, 0, 0, form.mode, form.swizzle << 8});
      call("GX2CalcSurfaceSizeAndAlignment", {at}); wr32(at + 36, image); wr32(at + 44, image + 0x60000);
      check(os::rd32(at + 32) <= 0x60000 && os::rd32(at + 40) <= 0x20000, "room for blocks");
    };
    auto place = [&](uint32_t at, const Form& form, uint32_t mip, uint32_t slice, uint32_t x, uint32_t y) {
      const auto l = surface::level({form.dim, WIDE, HIGH, form.depth, f.format, 0, os::rd32(at + 48), false, false}, mip);
      const uint32_t swizzle = os::rd32(at + 52), start = !mip ? os::rd32(at + 36) : os::rd32(at + 44) + (mip > 1 ? os::rd32(at + 60 + 4 * mip) : 0);
      const gfx::aperture::Slice plane{l.pitch, l.height, f.bytes, l.mode, slice, surface::macro_tiled(l.mode) && mip < (swizzle >> 16 & 255) ? swizzle >> 8 & 7 : 0, 0, 0};
      const uint32_t thick = plane.thickness();
      return start + slice / thick * thick * uint32_t(plane.size()) + gfx::aperture::Addressing(plane).offset(x, y);
    };
    make(FROM, one, HERE, 1); make(TO, two, THERE, 1); fill(HERE, 0x12345678); fill(THERE, 0x5A5A5A5A);
    std::vector<uint32_t> want(ROOM / 4);
    std::vector<bool> written(ROOM / 4);
    for (uint32_t i = 0; i < ROOM / 4; ++i) want[i] = os::rd32(THERE + i * 4);
    auto byte = [&](uint32_t at) { return os::rd32(at & ~3u) >> (24 - 8 * (at & 3)) & 255; };
    Stage s;
    for (uint32_t m = 0; m < LEVELS; ++m) {
      const uint32_t from = one.dim == surface::D3 ? std::max(one.depth >> m, 1u) - 1 : one.depth - 1, to = two.dim == surface::D3 ? std::max(two.depth >> m, 1u) / 2 : two.depth / 2;
      call("GX2CopySurface", {FROM, m, from, TO, m, to});
      for (uint32_t y = 0; y < ((HIGH >> m) + f.block - 1) / f.block; ++y) for (uint32_t x = 0; x < ((WIDE >> m) + f.block - 1) / f.block; ++x) {
        const uint32_t a = place(FROM, one, m, from, x, y), b = place(TO, two, m, to, x, y);
        for (uint32_t i = 0; i < f.bytes; ++i) { auto& w = want[(b + i - THERE) / 4]; const uint32_t at = 24 - 8 * ((b + i) & 3); w = (w & ~(255u << at)) | byte(a + i) << at; written[(b + i - THERE) / 4] = true; }
      }
    }
    const auto name = "blocks of format " + std::to_string(f.format) + ", tiles " + std::to_string(one.mode) + " into " + std::to_string(two.mode);
    if (s.bridge.render_error()) { check(false, name + ": " + s.bridge.render_error()); continue; }
    const auto now = bytes(s, THERE);
    size_t wrong = 0;
    // Formats that can be drawn into go through a picture where no tile is thick, and that takes the padding along.
    const bool loose = f.format == 0x1A || f.format == 0x20;
    for (size_t i = 0; i < now.size(); ++i) wrong += now[i] != ppc::swapped(want[i]) && (!loose || written[i]);
    check(!wrong, name + ", " + std::to_string(wrong) + " wrong");
  }
  { Stage s; Whole b{surface::D2_ARRAY, 8, 3, 1, 2, 0, THERE, 0}; whole_at(TO, b, 2, 0, 2, 2); call("GX2ClearColor", {TO}, {1, 0, 0, 1}); s.refused("clear of a surface without this mipmap or slice"); }
  { Stage s; Whole b{surface::D2, 16, 1, 2, 2, 0, THERE, 0}; whole_at(TO, b, 2); call("GX2CopySurface", {COLOR, 0, 0, TO, 1, 0}); s.refused("copy into a surface without memory"); }
  for (uint32_t i = 0; i < 2 * ROOM; i += 4) wr32(HERE + i, 0);
}
// Textures with several slices, with three dimensions, and with one. Red is the column of a texel, green its row, blue
// its slice and level.
void slices() {
  constexpr uint32_t PLACE = 0x1A000000, MIPS = PLACE + 0x80000, SPAN = 0x100000, LEVEL = 17, SCREEN = 16, LOAD = 3, SIZE = 4;
  auto texel = [](uint32_t x, uint32_t y, uint32_t z, uint32_t m) { return x << 27 | y << 19 | z << 12 | m << 8 | 0xFF; };
  auto bind = [](Whole& w, uint32_t mips, uint32_t first, uint32_t count) {
    whole_at(TEX, w, 1);
    set(TEX + 0x74, {0, mips, first, count, 0x00010203}); call("GX2InitTextureRegs", {TEX}); call("GX2SetPixelTexture", {TEX, 0});
    call("GX2InitSampler", {SAMP, 2, 0}); call("GX2InitSamplerZMFilter", {SAMP, 1, 1}); wr32(SAMP + 4, 0x3FFu << 10); call("GX2SetPixelSampler", {SAMP, 0});
  };
  auto fill = [&](const Whole& w) {
    for (uint32_t i = 0; i < SPAN; i += 4) wr32(PLACE + i, 0x123456FF);
    for (uint32_t m = 0; m < w.mips; ++m) for (uint32_t z = 0; z < slices_of(w, m); ++z) for (uint32_t y = 0; y < std::max(w.side >> m, 1u); ++y) for (uint32_t x = 0; x < std::max(w.side >> m, 1u); ++x)
      if (y == 0 || (w.dim != surface::D1 && w.dim != surface::D1_ARRAY)) wr32(spot(TEX, w, m, z, x, y), texel(x, y, z, m));
  };
  // Across and down the target the first two coordinates go from 0 to `times`, the others stay.
  auto look = [](uint32_t opcode, uint32_t kinds, float z, float w, float times = 1, float z2 = -9) {
    set(PS + 0xA4, {32, PROG + 64 * 8, 0}); set(PS + 0xD0, {1, TABLE}); set(TABLE, {2, 1, 0});
    code(64, 2, 1u << 23); code(65, 0, DONE | END | XYZW);
    code(66, opcode, XYZW << 9 | kinds << 28); code(67, 0u << 20 | 1u << 23 | 2u << 26 | 3u << 29, 0);
    if (z2 == -9) z2 = z;
    const float v[4][8] = {{-1, 1, 0, 1, 0, 0, z, w}, {-1, -1, 0, 1, 0, times, z, w}, {1, 1, 0, 1, times, 0, z2, w}, {1, -1, 0, 1, times, times, z2, w}};
    for (int i = 0; i < 4; ++i) for (int k = 0; k < 8; ++k) wr32(VERTS + i * 32 + k * 4, std::bit_cast<uint32_t>(v[i][k]));
    call("GX2DrawEx", {6, 4, 0, 1});
  };
  auto each = [](Stage& s, const std::string& what, auto want) {
    const auto* p = s.screen();
    bool ok = p;
    for (uint32_t i = 0; ok && i < 64; ++i) if (!same((*p)[i], want(i % 8, i / 8))) { std::fprintf(stderr, "  %u, %u: %08X instead of %08X\n", i % 8, i / 8, (*p)[i], want(i % 8, i / 8)); ok = false; }
    check(ok, what + (s.bridge.render_error() ? std::string(": ") + s.bridge.render_error() : ""));
  };
  // Whole numbers as coordinates. The size comes as numbers too, so the program divides it by 255.
  auto numbers = [](uint32_t opcode, uint32_t x, uint32_t y, uint32_t z, uint32_t level, uint32_t moved = 0) {
    for (int i = 0; i < 4; ++i) { const float v[] = {i & 2 ? 1.f : -1.f, i & 1 ? -1.f : 1.f, 0, 1, 0, 0, 0, 0}; for (int k = 0; k < 8; ++k) wr32(VERTS + i * 32 + k * 4, std::bit_cast<uint32_t>(v[k])); }
    constexpr uint32_t LAST = 1u << 31, WRITE = 1u << 4, ALU = 8u << 26;
    set(PS + 0xA4, {24 * 8, PROG + 64 * 8, 0}); set(PS + 0xD0, {1, TABLE}); set(TABLE, {2, 1, 0});
    code(64, 4, ALU | 5u << 18); code(65, 10, 1u << 23);
    if (opcode == SIZE) { code(66, 12, ALU | 8u << 18); code(67, 0, DONE | END | XYZW); }
    else code(66, 0, DONE | END | XYZW);
    for (uint32_t k = 0; k < 4; ++k) code(68 + k, 253 | k << 10 | (k == 3) * LAST, WRITE | 25u << 7 | k << 29);
    code(72, x, y); code(73, z, level);
    code(74, opcode, XYZW << 9 | 3u << 28); code(75, 0u << 20 | 1u << 23 | 2u << 26 | 3u << 29 | moved, 0);
    for (uint32_t k = 0; k < 4; ++k) code(76 + k, k << 10 | LAST, WRITE | 108u << 7 | k << 29);
    for (uint32_t k = 0; k < 4; ++k) code(80 + k, k << 10 | 253u << 13 | (k == 3) * LAST, WRITE | 1u << 7 | k << 29);
    code(84, std::bit_cast<uint32_t>(1 / 255.f), 0);
    call("GX2DrawEx", {6, 4, 0, 1});
  };
  constexpr uint32_t ALL = 15, FLAT = 11;                              // whether the third coordinate goes from 0 to 1 too
  const Whole kinds[] = {{surface::D3, 16, 8, 4, 1, 0, 0, 0}, {surface::D3, 16, 8, 3, 2, 0, 0, 0}, {surface::D3, 16, 8, 4, 3, 0, 0, 0}, {surface::D3, 64, 16, 5, 7, 5, 0, 0}, {surface::D3, 64, 9, 3, 4, 2, 0, 0}, {surface::D3, 64, 12, 2, 13, 3, 0, 0},
                         {surface::D2_ARRAY, 16, 5, 3, 1, 0, 0, 0}, {surface::D2_ARRAY, 16, 7, 3, 2, 0, 0, 0}, {surface::D2_ARRAY, 64, 7, 5, 4, 3, 0, 0}, {surface::D2_ARRAY, 64, 6, 3, 8, 6, 0, 0}, {surface::D2_ARRAY, 32, 9, 2, 7, 1, 0, 0}, {surface::D2_ARRAY, 16, 6, 2, 3, 0, 0, 0}, {surface::D2_ARRAY, 16, 2, 3, 3, 0, 0, 0},
                         {surface::D1, 16, 1, 1, 1, 0, 0, 0}, {surface::D1_ARRAY, 16, 3, 1, 1, 0, 0, 0}};
  for (size_t k = 0; k < std::size(kinds); ++k) {
    Whole w = kinds[k];
    w.image = PLACE; w.mipmaps = w.mips > 1 ? MIPS : 0;
    const bool volume = w.dim == surface::D3, line = w.dim == surface::D1 || w.dim == surface::D1_ARRAY, stack = w.dim == surface::D2_ARRAY || w.dim == surface::D1_ARRAY;
    const uint32_t first = !stack ? 0 : w.depth > 3 ? 2 : w.depth == 2;     // two: thick tiles only in the first level
    { Stage s; bind(w, w.mips, 0, w.depth); fill(w); }
    for (uint32_t m = 0; m < w.mips; ++m) for (uint32_t z = first; z < slices_of(w, m); z += 1 + z / 2) {
      Stage s; bind(w, w.mips, first, volume ? 1 : w.depth - first);
      look(LEVEL, volume ? ALL : FLAT, volume ? (float(z) + .5f) / float(slices_of(w, m)) : float(z - first) + .25f, float(m));
      const uint32_t side = std::max(w.side >> m, 1u);
      each(s, "slice " + std::to_string(z) + " of level " + std::to_string(m) + ", texture " + std::to_string(k), [&](uint32_t x, uint32_t y) { return texel((2 * x + 1) * side / 16, line ? 0 : (2 * y + 1) * side / 16, z, m); });
    }
    if (stack && w.depth != 2) for (const float far : {-4.f, 99.f}) {                 // a number that is not there: the nearest one
      Stage s; bind(w, w.mips, first, w.depth - first - 1 + (w.depth == 1)); look(LEVEL, FLAT, far, 0);
      const uint32_t z = far < 0 ? first : w.depth - 2;
      each(s, "slice " + std::to_string(far) + " of texture " + std::to_string(k), [&](uint32_t x, uint32_t y) { return texel((2 * x + 1) * w.side / 16, line ? 0 : (2 * y + 1) * w.side / 16, z, 0); }); }
    { const uint32_t z = slices_of(w, 0) - 1;                         // by number, and the size
      Stage s; bind(w, w.mips, first, volume ? 1 : w.depth - first); numbers(LOAD, 2, line ? 0 : 3, z - first, 0, 2);
      s.expect(texel(3, line ? 0 : 3, z, 0), texel(3, line ? 0 : 3, z, 0), "one texel of texture " + std::to_string(k)); }
    { const uint32_t m = w.mips - 1;
      Stage s; bind(w, w.mips, 0, w.depth); numbers(SIZE, m, 0, 0, 0);
      const uint32_t side = w.side >> m, size = side << 24 | (line ? 1 : side) << 16 | (line && !stack ? 1 : slices_of(w, m)) << 8 | w.mips;
      s.expect(size, size, "size of texture " + std::to_string(k)); }
    if (stack && first) { Stage s; bind(w, w.mips, first, w.depth - first); numbers(SIZE, 0, 0, 0, 0); s.refused("size of a part of a texture with slices"); }
  }
  // Between slices. Four slices of one color each: 0, 64, 128 and 192 in blue, and columns 0, 64, 128, 192 in red.
  Whole small{surface::D3, 4, 4, 1, 1, 0, PLACE, 0};
  auto plain = [&](Stage&, uint32_t wrap, uint32_t in, uint32_t between, uint32_t border = 0) {
    bind(small, 1, 0, 1);
    for (uint32_t z = 0; z < 4; ++z) for (uint32_t y = 0; y < 4; ++y) for (uint32_t x = 0; x < 4; ++x) wr32(spot(TEX, small, 0, z, x, y), x << 30 | z << 14 | 0xFF);
    call("GX2InitSampler", {SAMP, 2, in}); call("GX2InitSamplerClamping", {SAMP, 2, 2, wrap}); call("GX2InitSamplerZMFilter", {SAMP, between, 1}); call("GX2InitSamplerBorderType", {SAMP, border}); call("GX2SetPixelSampler", {SAMP, 0});
  };
  auto blue = [](float z) { return uint32_t(std::lround(z * 64)) << 8; };
  for (const uint32_t between : {0u, 1u, 2u}) for (const uint32_t in : {0u, 1u}) {
    const bool mixed = between ? between == 2 : in;
    const auto name = "slices mixed by " + std::to_string(between) + " and texels by " + std::to_string(in);
    if (card && between == 2 && !in) { Stage s; plain(s, 2, in, between); look(SCREEN, ALL, .5f, 0); s.refused("a filter between slices unlike the one within them"); continue; }
    for (const auto& [at, place] : {std::pair{.5f, 1.5f}, std::pair{.4375f, 1.25f}, std::pair{.0625f, 0.f}, std::pair{.96875f, 3.f}}) {
      Stage s; plain(s, 2, in, between); look(SCREEN, ALL, at, 0);
      each(s, name + ", " + std::to_string(at), [&, at = at, place = place](uint32_t x, uint32_t) {
        const float across = std::clamp((float(x) + .5f) / 2 - .5f, 0.f, 3.f);
        return uint32_t(std::lround((in ? across : float(x / 2)) * 64)) << 24 | blue(mixed ? place : std::floor(at * 4)) | 0xFF; }); }
  }
  for (const auto& [wrap, border, at, place] : {std::tuple{0u, 0u, 1.375f, 1.f}, {0u, 0u, -.125f, 3.f}, {1u, 0u, 1.125f, 3.f}, {1u, 0u, -.375f, 1.f}, {2u, 0u, 7.f, 3.f}, {3u, 0u, -.625f, 2.f}, {6u, 1u, 1.125f, 0.f}, {6u, 1u, .625f, 2.f}}) {
    Stage s; plain(s, wrap, 0, 1, border); look(SCREEN, ALL, at, 0);
    const bool out = wrap == 6 && at > 1;
    each(s, "slices past the end, mode " + std::to_string(wrap) + ", " + std::to_string(at), [&, place = place](uint32_t x, uint32_t) { return (out ? 0 : x / 2 << 30) | blue(place) | 0xFF; }); }
  // The level from how fast the third coordinate changes: 32 slices in eight pixels are four in one.
  { Whole deep{surface::D3, 32, 32, 4, 2, 0, PLACE, MIPS}; Stage s; bind(deep, 4, 0, 1);
    for (uint32_t i = 0; i < SPAN; i += 4) wr32(PLACE + i, 0xFF0000FF);
    for (uint32_t m = 1; m < 4; ++m) for (uint32_t z = 0; z < 32u >> m; ++z) for (uint32_t y = 0; y < 32u >> m; ++y) for (uint32_t x = 0; x < 32u >> m; ++x) wr32(spot(TEX, deep, m, z, x, y), m == 2 ? G : B);
    look(SCREEN, ALL, 0, 0, 0, 1); s.expect(G, G, "a level from the third coordinate"); }
  // Slices drawn one by one and then read together, and one being drawn while others are read
  for (const uint32_t mode : {2u, 4u, 8u}) {
    Whole w{surface::D2_ARRAY, 64, 6, 1, mode, 0, PLACE, 0};
    const uint32_t tint[] = {R, G, B, 0xFFFF00FF, 0x00FFFFFF, 0xFFFFFFFF};
    Stage s; floats(VIEW, {32, 32, -32, 32, .5f, .5f}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, 64, 64});
    for (uint32_t z = 0; z < 6; ++z) {
      whole_at(SECOND, w, 3, 0, z); call("GX2InitColorBufferRegs", {SECOND}); call("GX2SetColorBuffer", {SECOND, 0}); Stage::plain();
      const auto c = tint[z]; s.full({float(c >> 24) / 255, float(c >> 16 & 255) / 255, float(c >> 8 & 255) / 255, 1}); }
    const auto name = ", tile mode " + std::to_string(mode);
    call("GX2SetColorBuffer", {COLOR, 0}); floats(VIEW, {4, 4, -4, 4, .5f, .5f}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, SIDE, SIDE});
    for (uint32_t z = 0; z < 5; ++z) { bind(w, 1, 1, 5); look(SCREEN, FLAT, float(z), 0); s.expect(tint[z + 1], tint[z + 1], "drawn slice " + std::to_string(z) + name); }
    whole_at(SECOND, w, 3, 0, 0); call("GX2InitColorBufferRegs", {SECOND}); call("GX2SetColorBuffer", {SECOND, 0}); bind(w, 1, 1, 5); look(SCREEN, FLAT, 2, 0);
    call("GX2SetColorBuffer", {COLOR, 0}); bind(w, 1, 0, 6); look(SCREEN, FLAT, 0, 0);
    each(s, "slice 3 was read while slice 0 was drawn" + name, [&](uint32_t x, uint32_t y) { return x || y ? tint[0] : tint[3]; });      // that draw only covered a corner
    whole_at(SECOND, w, 3, 0, 3); call("GX2InitColorBufferRegs", {SECOND}); call("GX2SetColorBuffer", {SECOND, 0}); bind(w, 1, 1, 5); look(SCREEN, FLAT, 2, 0); s.refused("texture overlaps a target being drawn"); }
  // Depth in slices, compared: 1 where the reference is less than what is stored
  { Stage s; Whole w{surface::D2_ARRAY, 32, 3, 1, 4, 0, PLACE, 0};
    for (uint32_t i = 0; i < 0x100; i += 4) wr32(TEX + i, 0);
    set(TEX, {w.dim, 32, 32, 3, 1, 0x80E, 0, 5, 0, 0, 0, 0, 4, 0}); set(TEX + 0x74, {0, 1, 0, 3, 0x00010203}); call("GX2CalcSurfaceSizeAndAlignment", {TEX}); wr32(TEX + 36, PLACE);
    for (uint32_t z = 0; z < 3; ++z) for (uint32_t i = 0; i < 32 * 32; ++i) {
      const gfx::aperture::Slice plane{32, 32, 4, 4, z, 0, 1, 0};
      wr32(PLACE + z * 32 * 32 * 4 + gfx::aperture::Addressing(plane).offset(i % 32, i / 32), ppc::swapped(std::bit_cast<uint32_t>(i % 32 < 16 ? .25f * float(z + 1) : 1.f))); }
    call("GX2InitTextureRegs", {TEX}); call("GX2SetPixelTexture", {TEX, 0}); call("GX2InitSampler", {SAMP, 2, 0}); wr32(SAMP, (os::rd32(SAMP) & ~(7u << 26)) | 1u << 26); call("GX2SetPixelSampler", {SAMP, 0});
    for (uint32_t z = 0; z < 3; ++z) { look(24, FLAT, float(z), .6f); const uint32_t near = .6f < .25f * float(z + 1) ? R : K; s.expect(near, R, "depth compared in slice " + std::to_string(z)); } }
  auto bad = [&](Whole w, uint32_t first, uint32_t count, uint32_t opcode, uint32_t kinds, const char* why) { w.image = PLACE; Stage s; bind(w, 1, first, count); look(opcode, kinds, 0, 0); s.refused(why); };
  bad({surface::D2_ARRAY, 16, 4, 1, 2, 0, 0, 0}, 2, 3, SCREEN, FLAT, "texture slices that are not there");
  bad({surface::D2_ARRAY, 16, 4, 1, 2, 0, 0, 0}, 0, 4, SCREEN, ALL, "slice chosen by a fraction");
  bad({surface::D3, 16, 4, 1, 2, 0, 0, 0}, 0, 1, SCREEN, FLAT, "texture coordinates of two kinds");
  bad({surface::D3, 16, 4, 1, 2, 0, 0, 0}, 0, 1, 24, ALL, "depth comparison in three dimensions");
  for (uint32_t i = 0; i < SPAN; i += 4) wr32(PLACE + i, 0);
}
// Textures of any kind, format, layout, filter and view over the same random bytes. The card has to agree with the CPU.
// four: FETCH4, with an offset and the channels in any order.
Seen random_texture(uint32_t seed, bool four = false) {
  constexpr uint32_t PLACE = 0x1A000000, SPAN = 0x100000;
  uint64_t state = seed * 0x9E3779B97F4A7C15ull | 1;
  auto roll = [&](uint32_t n) { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return uint32_t(state >> 33) % n; };
  constexpr uint32_t formats[] = {0x1A, 0x1A, 0x19, 0x07, 0x01, 0x08, 0x31, 0x33, 0x34, 0x35, 0x0B}, dims[] = {surface::D3, surface::D3, surface::D2_ARRAY, surface::D2_ARRAY, surface::CUBE, surface::D2, surface::D1, surface::D1_ARRAY};
  const uint32_t format = formats[roll(11)], block = format > 0x30 ? 4 : 1, wide = 8u << roll(4);
  uint32_t high = 8u << roll(4), dim = dims[roll(8)];
  if (four) dim = roll(2) ? surface::D2 : surface::D2_ARRAY;
  if (dim == surface::CUBE) high = wide;
  if (block == 4 && (dim == surface::D1 || dim == surface::D1_ARRAY)) dim = surface::D2;
  const bool line = dim == surface::D1 || dim == surface::D1_ARRAY, stack = dim == surface::D2_ARRAY || dim == surface::D1_ARRAY, volume = dim == surface::D3;
  const uint32_t depth = dim == surface::CUBE ? 6 : stack || volume ? 1 + roll(12) : 1, most = std::bit_width(std::max({wide, line ? 1 : high, volume ? depth : 1})), mips = line ? 1 : 1 + roll(std::min(most, 5u));
  constexpr uint32_t modes[] = {1, 2, 3, 4, 7, 8, 11, 13};
  uint32_t mode = line ? 1 : modes[roll(8)];
  if (format == 0x33 || format == 0x35) mode = mode == 3 ? 2 : mode == 7 || mode == 13 ? 4 : mode == 11 ? 8 : mode;     // GX2 has no thick tiles for 16 bytes
  if (!stack && !volume && (mode == 3 || mode == 7 || mode == 11 || mode == 13)) mode = 4;
  const uint32_t first = stack ? roll(depth) : 0, count = stack ? 1 + roll(depth - first) : dim == surface::CUBE ? 6 : 1;
  for (uint32_t i = 0; i < SPAN; i += 4) { uint64_t v = (i + 1) * 0x9E3779B97F4A7C15ull ^ seed; v ^= v >> 29; wr32(PLACE + i, uint32_t(v * 0xBF58476D1CE4E5B9ull >> 32)); }
  Stage s;
  for (uint32_t i = 0; i < 0x100; i += 4) wr32(TEX + i, 0);
  set(TEX, {dim, wide, line ? 1 : high, depth, mips, format, 0, 1, 0, 0, 0, 0, mode, roll(8) << 8});
  call("GX2CalcSurfaceSizeAndAlignment", {TEX});
  wr32(TEX + 36, PLACE); wr32(TEX + 44, mips > 1 ? PLACE + SPAN / 2 : 0);
  Seen out{"seed " + std::to_string(seed) + ": kind " + std::to_string(dim) + ", format " + std::to_string(format) + ", " + std::to_string(wide) + " x " + std::to_string(high) + " x " + std::to_string(depth) + ", " + std::to_string(mips) + " levels, tiles " + std::to_string(mode), {}};
  if (os::rd32(TEX + 32) > SPAN / 2 || os::rd32(TEX + 40) > SPAN / 2) return out;
  set(TEX + 0x74, {0, mips, first, count, four ? roll(4) << 24 | roll(4) << 16 | roll(6) << 8 | roll(6) : 0x00010203}); call("GX2InitTextureRegs", {TEX}); call("GX2SetPixelTexture", {TEX, 0});
  const uint32_t in = roll(2), wraps[] = {0, 1, 2, 3, 6}, wrap[] = {wraps[roll(5)], wraps[roll(5)], wraps[roll(5)]};
  call("GX2InitSampler", {SAMP, 2, in}); call("GX2InitSamplerClamping", {SAMP, wrap[0], wrap[1], wrap[2]});
  call("GX2InitSamplerZMFilter", {SAMP, in ? (mips > 1 ? 2 * roll(2) : roll(3)) : roll(2), roll(3)}); call("GX2InitSamplerBorderType", {SAMP, roll(3)});
  wr32(SAMP + 4, 0x3FFu << 10); call("GX2SetPixelSampler", {SAMP, 0});
  out.what += ", filters " + std::to_string(os::rd32(SAMP));
  set(PS + 0xA4, {32, PROG + 64 * 8, 0}); set(PS + 0xD0, {1, TABLE}); set(TABLE, {2, 1, 0});
  code(64, 2, 1u << 23); code(65, 0, DONE | END | XYZW);
  code(66, four ? 15 : 17, XYZW << 9 | (volume ? 15u : 11u) << 28); code(67, 0u << 20 | 1u << 23 | 2u << 26 | 3u << 29 | (four ? roll(32) | roll(32) << 5 : 0), 0);
  // Places a quarter of a texel or more from where another one begins, so that rounding does not choose
  const bool cube = dim == surface::CUBE;
  const float u = (cube ? 1 : float(roll(3)) - 1) + 1 / 256.f, v = (cube ? 1 : float(roll(3)) - 1) + 1 / 256.f, more = cube ? 15 / 16.f : roll(2) ? 1.f : 2.f;
  const float w = volume ? (float(roll(3 * depth)) - float(depth) + .21f) / float(depth) : cube ? float(roll(6)) : float(roll(count + 2)) - 1, level = float(roll(mips + 1)) + float(int(roll(3)) - 1) / 4;
  const float at[4][8] = {{-1, 1, 0, 1, u, v, w, level}, {-1, -1, 0, 1, u, v + more, w, level}, {1, 1, 0, 1, u + more, v, w, level}, {1, -1, 0, 1, u + more, v + more, w, level}};
  for (int i = 0; i < 4; ++i) for (int k = 0; k < 8; ++k) wr32(VERTS + i * 32 + k * 4, std::bit_cast<uint32_t>(at[i][k]));
  call("GX2DrawEx", {6, 4, 0, 1});
  if (const auto* p = s.screen()) out.pixels.assign(p->begin(), p->end());
  else out.what += std::string(": ") + (s.bridge.render_error() ? s.bridge.render_error() : "no picture");
  return out;
}
void random_textures() {
  const char* more = std::getenv("S4_SEEDS");
  const uint32_t first = more ? uint32_t(std::atoi(more)) : 1, seeds = more ? 3000 : 400;
  unsigned seen = 0, wrong = 0;
  for (const bool four : {false, true}) for (uint32_t seed = first; seed < first + seeds; ++seed) {
    auto* const real = std::exchange(card, nullptr);
    const auto want = random_texture(seed, four);
    card = real;
    seen += !want.pixels.empty();
    if (want.pixels.empty() && want.what.find(": ", 10) != std::string::npos && want.what.rfind(": ") > want.what.find("filters")) { ++wrong; if (wrong < 6) std::fprintf(stderr, "  %s\n", want.what.c_str()); }
    if (!card || want.pixels.empty()) continue;
    const auto got = random_texture(seed, four);
    unsigned most = 0;
    for (size_t i = 0; i < want.pixels.size(); ++i) for (int k = 0; k < 32; k += 8) most = std::max(most, got.pixels.empty() ? 255u : unsigned(std::abs(int(got.pixels[i] >> k & 255) - int(want.pixels[i] >> k & 255))));
    if (most > 3 && ++wrong < 6) std::fprintf(stderr, "  %s, off by %u%s\n", want.what.c_str(), most, got.pixels.empty() ? got.what.c_str() : "");
  }
  check(!wrong && seen > seeds * 3 / 2, "random textures: " + std::to_string(wrong) + " of " + std::to_string(seen) + " wrong");
  for (uint32_t i = 0; i < 0x100000; i += 4) wr32(0x1A000000 + i, 0);
}
// FETCH4. Red says which texel it is: four for each column and 32 for each row. The other channels never show up.
void four_texels() {
  constexpr uint32_t IMG = 0x190B0000, FOUR = 15, NORMAL = 3u << 28, PLACE = 1u << 23;
  auto id = [](int x, int y) { return x < 0 || y < 0 ? 0u : uint32_t(x * 4 + y * 32); };
  auto other = [](uint32_t red) { return red << 24 | (red ^ 0x92) << 16 | (red ^ 0x55) << 8 | (red ^ 0xEB); };
  auto paper = [&](uint32_t linear = 0) {
    sampling(IMG, 0x1A, 1);
    for (int i = 0; i < 64; ++i) wr32(IMG + (i / 8 * os::rd32(TEX + 60) + i % 8) * 4, other(id(i % 8, i / 8)));
    call("GX2InitSampler", {SAMP, 2, linear}); call("GX2SetPixelSampler", {SAMP, 0});
  };
  auto fetch = [](uint32_t last = PLACE, uint32_t kinds = NORMAL, uint32_t order = XYZW, uint32_t opcode = FOUR) { code(66, opcode, order << 9 | kinds); code(67, last, 0); };
  auto over = [](float from, float to, float third = 0) {             // both coordinates over the eight pixels
    for (int i = 0; i < 4; ++i) floats(VERTS + i * 32, {i & 2 ? 1.f : -1.f, i & 1 ? -1.f : 1.f, 0, 1, i & 2 ? to : from, i & 1 ? to : from, third, 1});
    call("GX2DrawEx", {6, 4, 0, 1});
  };
  auto each = [](Stage& s, const std::string& what, auto want) {
    const auto* p = s.screen();
    bool ok = p;
    for (uint32_t i = 0; ok && i < 64; ++i) if (!same((*p)[i], want(i % 8, i / 8))) { std::fprintf(stderr, "  %u, %u: %08X instead of %08X\n", i % 8, i / 8, (*p)[i], want(i % 8, i / 8)); ok = false; }
    check(ok, what + (s.bridge.render_error() ? std::string(": ") + s.bridge.render_error() : ""));
  };
  // The columns and rows of the first texel and of the one after it, for each pixel
  using Row = std::array<int, 8>;
  auto among = [&](const Row& a, const Row& b, const Row& c, const Row& d) {
    return [=](uint32_t x, uint32_t y) { return id(b[x], c[y]) << 24 | id(a[x], d[y]) << 16 | id(b[x], d[y]) << 8 | id(a[x], c[y]); };
  };
  constexpr Row here{0, 1, 2, 3, 4, 5, 6, 7}, after{1, 2, 3, 4, 5, 6, 7, 7};
  for (uint32_t linear : {0u, 1u}) {
    { Stage s; paper(linear); fetch(); over(0, 1);
      const auto* p = s.screen();
      check(p && same((*p)[0], 0x04202400) && same((*p)[3 * 8 + 2], 0x6C888C68) && same((*p)[7], 0x1C3C3C1C) && same((*p)[7 * 8], 0xE4E0E4E0) && same((*p)[63], 0xFCFCFCFC),
            "four texels: right of the first, below it, across, the first" + (s.bridge.render_error() ? std::string(": ") + s.bridge.render_error() : ""));
      check(!s.bridge.approximate_draws(), "and that is certain"); }
    { Stage s; paper(linear); fetch(); over(0, .5f);
      const Row a{0, 0, 0, 1, 1, 2, 2, 3}, b{0, 1, 1, 2, 2, 3, 3, 4}; each(s, "four texels around places between their middles", among(a, b, a, b)); }
  }
  // Edges. -1: the border
  struct Edge { uint32_t mode; float from, to; Row a, b; };
  for (const auto& e : {Edge{0, 0, 3, {1, 4, 7, 2, 5, 0, 3, 6}, {2, 5, 0, 3, 6, 1, 4, 7}}, {1, 0, 3, {1, 4, 7, 5, 2, 0, 3, 6}, {2, 5, 7, 4, 1, 1, 4, 7}}, {2, 0, 3, {1, 4, 7, 7, 7, 7, 7, 7}, {2, 5, 7, 7, 7, 7, 7, 7}},
                        {3, -3, 0, {7, 7, 7, 7, 7, 7, 4, 1}, {7, 7, 7, 7, 7, 6, 3, 0}}, {6, 0, 3, {1, 4, 7, -1, -1, -1, -1, -1}, {2, 5, -1, -1, -1, -1, -1, -1}}, {0, -3, 0, {1, 4, 7, 2, 5, 0, 3, 6}, {2, 5, 0, 3, 6, 1, 4, 7}}}) {
    const auto name = "four texels at the edges, mode " + std::to_string(e.mode);
    for (uint32_t both : {0u, 1u}) { Stage s; paper(); call("GX2InitSamplerClamping", {SAMP, e.mode, both ? e.mode : 2, 2}); call("GX2SetPixelSampler", {SAMP, 0}); fetch(); over(e.from, e.to);
      const Row low = e.from < 0 ? Row{} : Row{1, 4, 7, 7, 7, 7, 7, 7}, high = e.from < 0 ? Row{} : Row{2, 5, 7, 7, 7, 7, 7, 7};
      each(s, name, among(e.a, e.b, both ? e.a : low, both ? e.b : high)); }
  }
  { Stage s; paper(); call("GX2InitSamplerClamping", {SAMP, 6, 6, 2}); call("GX2InitSamplerBorderType", {SAMP, 2}); call("GX2SetPixelSampler", {SAMP, 0}); fetch(); over(1, 2);
    each(s, "a white border around four texels", [](uint32_t, uint32_t) { return 0xFFFFFFFF; }); }
  { Stage s; paper(); fetch(PLACE | 2 | 30u << 5); over(0, 1); each(s, "four texels some texels away", among(after, {2, 3, 4, 5, 6, 7, 7, 7}, {0, 0, 1, 2, 3, 4, 5, 6}, here)); }
  { Stage s; paper(); fetch(PLACE | 1 | 1u << 5); over(0, .5f); const Row a{0, 0, 1, 1, 2, 2, 3, 3}, b{1, 1, 2, 2, 3, 3, 4, 4}; each(s, "four texels half a texel away", among(a, b, a, b)); }
  { Stage s; paper(); fetch(PLACE, 0); over(0, 8); each(s, "four texels by coordinates in texels", among(here, after, here, after)); }
  { Stage s; paper(); fetch(PLACE, 0); over(-1 / 1024.f, 8 - 1 / 1024.f); each(s, "the last thousandth before a texel belongs to it", among(here, after, here, after)); }
  { Stage s; paper(); fetch(PLACE, 0); over(-1 / 256.f, 8 - 1 / 256.f); const Row a{0, 0, 1, 2, 3, 4, 5, 6}; each(s, "a 256th before it does not", among(a, here, a, here)); }
  { Stage s; paper(); fetch(PLACE, NORMAL, 3 | 5u << 3 | 4u << 6 | 0u << 9); over(0, 1);
    each(s, "the instruction puts four texels in order", [&](uint32_t x, uint32_t y) { return id(here[x], here[y]) << 24 | 0xFF0000 | id(after[x], here[y]); }); }
  for (const uint32_t order : {0x03020100u, 0x02030001u, 0x04050003u, 0x00040505u}) {   // of the texture: the first channel stored is what counts
    Stage s; paper(); wr32(TEX + 0x84, order); call("GX2InitTextureRegs", {TEX}); call("GX2SetPixelTexture", {TEX, 0}); fetch(); over(0, 1);
    each(s, "four texels, whatever order the channels of the texture have", among(here, after, here, after));
    check(s.bridge.approximate_draws() == (order >> 24 != 0), "which is counted as not proven");
    if (order != 0x03020100) continue;
    fetch(PLACE, NORMAL, XYZW, 16); over(0, 1); each(s, "a sample after that has its own order", [&](uint32_t x, uint32_t y) { return ppc::swapped(other(id(x, y))); });
    check(s.bridge.approximate_draws() == 1, "and is certain"); }
  for (const bool turned : {false, true}) {                            // a sample and four texels in one program
    Stage s; paper(); if (turned) { wr32(TEX + 0x84, 0x03020100); call("GX2InitTextureRegs", {TEX}); call("GX2SetPixelTexture", {TEX, 0}); }
    set(PS + 0xA4, {48, PROG + 64 * 8, 0});
    code(64, 2, 1u << 23 | 1u << 10); code(65, 1u << 15, DONE | END | XYZW);
    code(66, FOUR, 1 | (0 | 1u << 3 | 7u << 6 | 7u << 9) << 9 | NORMAL); code(67, PLACE, 0);
    code(68, 16, 1 | (7 | 7u << 3 | 0u << 6 | 1u << 9) << 9 | NORMAL); code(69, PLACE, 0); over(0, 1);
    each(s, "four texels and a sample", [&](uint32_t x, uint32_t y) { const uint32_t v = other(id(x, y)); return id(after[x], here[y]) << 24 | id(here[x], after[y]) << 16 | (turned ? (v & 255) << 8 | (v >> 8 & 255) : v >> 16); }); }
  // Pictures that were just drawn: a color target, then depth buffers, with a comparison in the sampler that does not count
  for (const uint32_t format : {0x1Au, 0x21Au, 0x19u, 0x219u, 0x80Eu, 0x820u}) {
    Stage s; steps = format == 0x21A ? 2 : 0; color_at(TEX, 0x19050000, format); call("GX2SetColorBuffer", {TEX, 0});
    for (int i = 0; i < 4; ++i) { const float red = (float(i & 2 ? 32 : 0) + float(i & 1 ? 256 : 0) - 18) / 255; floats(VERTS + i * 32, {i & 2 ? 1.f : -1.f, i & 1 ? -1.f : 1.f, 0, 1, red, 0, 1, 0}); }
    call("GX2DrawEx", {6, 4, 0, 1}); call("GX2SetColorBuffer", {COLOR, 0}); sampling(0x19050000, format, 2, SIDE, 2); fetch(); over(0, 1);
    each(s, "four texels of a finished target, format " + std::to_string(format), among(here, after, here, after)); steps = 0; }
  for (const uint32_t format : {0x80Eu, 0x11u, 0x5u}) {
    Stage s; depth_buffer(format); call("GX2SetDepthOnlyControl", {1, 1, 1});
    for (int i = 0; i < 4; ++i) floats(VERTS + i * 32, {i & 2 ? 1.f : -1.f, i & 1 ? -1.f : 1.f, (float(i & 2 ? 32 : 0) + float(i & 1 ? 256 : 0)) / 160 - 1, 1, 0, 0, 0, 1});
    call("GX2DrawEx", {6, 4, 0, 1}); call("GX2SetDepthOnlyControl", {0, 0, 0});
    call("GX2ClearColor", {SECOND}, {0, 0, 1, 1}); call("GX2SetColorBuffer", {SECOND, 0});
    sampling(ZIMAGE, format, 4, SIDE, 4); wr32(SAMP, os::rd32(SAMP) | 1u << 26); call("GX2SetPixelSampler", {SAMP, 0}); fetch(); over(0, 1);
    const auto* p = s.screen(SECOND);
    auto deep = [](int x, int y) { return uint32_t((float(x * 4 + y * 32) + 18) / 320 * 255 + .5f); };
    bool ok = p;
    for (int i = 0; ok && i < 64; ++i) { const int x = i % 8, y = i / 8; ok = same((*p)[i], deep(after[x], y) << 24 | deep(x, after[y]) << 16 | deep(after[x], after[y]) << 8 | deep(x, y)); }
    if (p && !ok) std::fprintf(stderr, "  %08X %08X\n", (*p)[0], (*p)[26]);
    check(ok, "four depths of format " + std::to_string(format) + (s.bridge.render_error() ? std::string(": ") + s.bridge.render_error() : "")); }
  { Stage s; sampling(IMG, 0x1A, 1, SIDE, 1, 4, IMG + 0x8000);          // the first level, whatever the sampler says about levels
    for (int i = 0; i < 64; ++i) wr32(IMG + (i / 8 * os::rd32(TEX + 60) + i % 8) * 4, other(id(i % 8, i / 8)));
    for (uint32_t i = 0; i < 0x1000; i += 4) wr32(IMG + 0x8000 + i, 0xFFFFFFFF);
    call("GX2InitSamplerZMFilter", {SAMP, 1, 1}); wr32(SAMP + 4, 2 * 64 | 0x3FFu << 10); call("GX2SetPixelSampler", {SAMP, 0});
    fetch(PLACE, NORMAL | 32u << 21); over(0, 1); each(s, "four texels of a texture with mipmaps", among(here, after, here, after)); }
  { Stage s; paper(); wr32(TEX + 20, 0x41A); call("GX2InitTextureRegs", {TEX}); call("GX2SetPixelTexture", {TEX, 0}); fetch(); over(0, 1);
    auto linear = [&](int x, int y) { const float v = float(id(x, y)) / 255; return uint32_t((v <= .04045f ? v / 12.92f : std::pow((v + .055f) / 1.055f, 2.4f)) * 255 + .5f); };
    each(s, "four texels in sRGB are linear", [&](uint32_t x, uint32_t y) { return linear(after[x], y) << 24 | linear(x, after[y]) << 16 | linear(after[x], after[y]) << 8 | linear(x, y); }); }
  auto bind = [](Whole w, uint32_t slices) { w.image = IMG; whole_at(TEX, w, 1); set(TEX + 0x74, {0, 1, 0, slices, 0x00010203}); call("GX2InitTextureRegs", {TEX}); call("GX2SetPixelTexture", {TEX, 0}); return w; };
  auto third = [&](uint32_t more = 0, uint32_t kinds = NORMAL) { fetch(PLACE | 2u << 26 | more, kinds); set(TABLE, {2, 1, 0}); };
  { Stage s; sampling(IMG, 0x1A, 1); const Whole w = bind({surface::D2_ARRAY, 8, 3, 1, 2, 0, IMG, 0}, 3); third();
    for (uint32_t z = 0; z < 3; ++z) for (int i = 0; i < 64; ++i) wr32(spot(TEX, w, 0, z, i % 8, i / 8), z == 1 ? other(id(i % 8, i / 8)) : 0xFFFFFFFF);
    over(0, 1, 1.25f); each(s, "four texels of one slice", among(here, after, here, after)); }
  struct Kind { uint32_t dim, depth, slices, kinds, more; const char* why; };
  for (const auto& k : {Kind{surface::CUBE, 6, 6, 3, 0, "four texels of a cube"}, {surface::D3, 4, 1, 7, 0, "four texels in three dimensions"}, {surface::D1, 1, 1, 3, 0, "four texels of a texture with one row"},
                        {surface::D1_ARRAY, 2, 2, 3, 0, "four texels of a texture with one row"}, {surface::D2_ARRAY, 3, 3, 3, 1u << 10, "texture offset between slices"}, {surface::D2_ARRAY, 3, 3, 7, 0, "slice chosen by a fraction"}}) {
    Stage s; sampling(IMG, 0x1A, 1); bind({k.dim, 8, k.depth, 1, 1, 0, IMG, 0}, k.slices); third(k.more, k.kinds << 28); over(0, 1); s.refused(k.why); }
  for (uint32_t i = 0; i < 0x10000; i += 4) wr32(IMG + i, 0);
}
// ---- one texture in several ways, and textures in vertex programs ----
constexpr uint32_t ROOM = BASE + 0x4000, PIXEL_CODE = (ROOM - PROG) / 8, VERTEX_CODE = PIXEL_CODE + 128, OWN_VS = ROOM + 0x800, OWN_TABLE = ROOM + 0xA00, OWN_TEX = ROOM + 0xB00, OWN_SAMP = ROOM + 0xC00;
constexpr uint32_t NOWHERE = 7 | 7u << 3 | 7u << 6 | 7u << 9;
constexpr uint32_t only(uint32_t to, uint32_t from) { return (NOWHERE & ~(7u << 3 * to)) | from << 3 * to; }      // one channel of a register from one of the result
constexpr uint32_t parts_of(uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x << 20 | y << 23 | z << 26 | w << 29; }
struct Fetch { uint32_t opcode, sampler = 0, order = XYZW, select = parts_of(0, 1, 2, 3), more = 3u << 28, image = 0; };
// Texture instructions after one another, all from one register into another. `at`: control flow words follow, then they come.
uint32_t fetches(uint32_t start, uint32_t at, const std::vector<Fetch>& all, uint32_t from, uint32_t to, uint32_t after) {
  const uint32_t n = uint32_t(all.size()), clauses = (n + 7) / 8, first = at + clauses + after;
  for (uint32_t i = 0; i < clauses; ++i) code(at + i, first - start + 16 * i, 1u << 23 | (std::min(n - 8 * i, 8u) - 1) << 10);
  for (uint32_t i = 0; i < n; ++i) { const auto& f = all[i]; code(first + 2 * i, f.opcode | f.image << 8 | from << 16, to | f.order << 9 | f.more); code(first + 2 * i + 1, f.select | f.sampler << 15, 0); }
  return first + 2 * n - start;
}
void pixel_fetches(const std::vector<Fetch>& all) {
  const uint32_t n = uint32_t(all.size() + 7) / 8, words = fetches(PIXEL_CODE, PIXEL_CODE, all, 0, 1, 1);
  code(PIXEL_CODE + n, 1u << 15, DONE | END | XYZW);
  set(PS + 0xA4, {words * 8, PROG + PIXEL_CODE * 8, 0}); set(PS + 0xD0, {1, TABLE}); set(TABLE, {0, 1, 0});
}
// Vertices come in registers 1 and 2, and the textures' results go to 3. Which of them are the place and the color?
void vertex_fetches(const std::vector<Fetch>& all, uint32_t place = 1, uint32_t color = 3, uint32_t from = 2) {
  const uint32_t n = uint32_t(all.size() + 7) / 8, words = fetches(VERTEX_CODE, VERTEX_CODE + 1, all, from, 3, 2);
  code(VERTEX_CODE, 0, 19u << 23); code(VERTEX_CODE + 1 + n, 60 | 1u << 13 | place << 15, DONE | XYZW); code(VERTEX_CODE + 2 + n, 2u << 13 | color << 15, DONE | END | XYZW);
  for (uint32_t i = 0; i < 0x134; i += 4) wr32(OWN_VS + i, os::rd32(VS + i));
  set(OWN_VS + 0xD0, {(words + 1) * 8, PROG + VERTEX_CODE * 8, 0}); set(OWN_VS + 0xFC, {1, OWN_TABLE}); set(OWN_TABLE, {0, 1, 0});
  call("GX2SetVertexShader", {OWN_VS});
}
void picture_at(const char* bind, uint32_t structure, uint32_t image, uint32_t format, uint32_t mode, uint32_t side, uint32_t use = 1, uint32_t order = 0x00010203, uint32_t mips = 1, uint32_t mip_image = 0) {
  for (uint32_t i = 0; i < 0x100; i += 4) wr32(structure + i, 0);
  set(structure, {surface::D2, side, side, 1, mips, format, 0, use, 0, image, 0, mip_image, mode}); call("GX2CalcSurfaceSizeAndAlignment", {structure});
  set(structure + 0x74, {0, mips, 0, 1, order}); call("GX2InitTextureRegs", {structure}); call(bind, {structure, 0});
}
void sampler_at(const char* bind, uint32_t slot, uint32_t linear, uint32_t wrap, uint32_t compare = 0, uint32_t border = 0) {
  const uint32_t at = OWN_SAMP + 16 * slot;
  call("GX2InitSampler", {at, wrap, linear}); call("GX2InitSamplerBorderType", {at, border}); wr32(at, os::rd32(at) | compare << 26); call(bind, {at, slot});
}
void each_pixel(Stage& s, const std::string& what, const std::function<uint32_t(uint32_t, uint32_t)>& want) {
  const auto* p = s.screen();
  bool ok = p;
  for (uint32_t i = 0; ok && i < 64; ++i) if (!same((*p)[i], want(i % 8, i / 8))) { std::fprintf(stderr, "  %u, %u: %08X instead of %08X\n", i % 8, i / 8, (*p)[i], want(i % 8, i / 8)); ok = false; }
  check(ok, what + (s.bridge.render_error() ? std::string(": ") + s.bridge.render_error() : ""));
}
void quad(float from, float to, float z, float w) {                    // coordinates over the whole target
  for (int i = 0; i < 4; ++i) floats(VERTS + i * 32, {i & 2 ? 1.f : -1.f, i & 1 ? -1.f : 1.f, 0, 1, i & 2 ? to : from, i & 1 ? to : from, z, w});
  call("GX2DrawEx", {6, 4, 0, 1});
}
constexpr uint32_t LOADS = 3, FOUR_TEXELS = 15, BY_SCREEN = 16, BY_LEVEL = 17, FIRST_LEVEL = 19, COMPARES = 24, COMPARES_FIRST = 27;
void several_samplers() {
  constexpr uint32_t IMG = 0x190B0000;
  auto value = [](uint32_t x, uint32_t y) { return std::min(x, 7u) * 4 + std::min(y, 7u) * 24 + 16; };              // of 255
  auto shadow = [&](uint32_t format) { picture_at("GX2SetPixelTexture", TEX, IMG, format, 1, SIDE);
    for (uint32_t i = 0; i < 64; ++i) wr32(IMG + (i / 8 * os::rd32(TEX + 60) + i % 8) * 4, ppc::swapped(std::bit_cast<uint32_t>(float(value(i % 8, i / 8)) / 255))); };
  const float reference = 100.5f / 255;
  // What soft shadows do: the depth itself, a comparison with it and four neighbours, all from one texture
  for (const uint32_t second : {0u, 1u}) for (const bool first : {false, true}) {
    Stage s; shadow(0x80E); sampler_at("GX2SetPixelSampler", 0, 0, 2, 1); sampler_at("GX2SetPixelSampler", 1, 0, 2, 1);
    std::vector<Fetch> all{{BY_SCREEN, 0, only(0, 0)}, {COMPARES, second, only(1, 0)}, {FOUR_TEXELS, 0, only(2, 0) & only(3, 1)}};
    all[2].order = 7 | 7u << 3 | 0u << 6 | 1u << 9;
    if (first) std::swap(all[0], all[1]);
    pixel_fetches(all); quad(0, 1, 0, reference);
    each_pixel(s, "a depth, a comparison and four texels through sampler 0 and " + std::to_string(second), [&](uint32_t x, uint32_t y) { return value(x, y) << 24 | (value(x, y) > 100 ? 255u : 0u) << 16 | value(x + 1, y) << 8 | value(x, y + 1); }); }
  { Stage s; shadow(0x80E); sampler_at("GX2SetPixelSampler", 0, 0, 2, 1); sampler_at("GX2SetPixelSampler", 1, 0, 2, 4); sampler_at("GX2SetPixelSampler", 2, 0, 2, 2);      // less, greater, equal
    pixel_fetches({{COMPARES, 0, only(0, 0)}, {COMPARES_FIRST, 1, only(1, 0)}, {COMPARES, 2, only(2, 0)}, {LOADS, 1, only(3, 0), parts_of(4, 4, 4, 4)}}); quad(0, 1, 0, reference);
    each_pixel(s, "three comparisons and a texel by its number", [&](uint32_t x, uint32_t y) { return (value(x, y) > 100 ? 0xFF000000u : 0x00FF0000u) | value(0, 0); }); }
  { Stage s; picture_at("GX2SetPixelTexture", TEX, IMG, 0x1A, 1, SIDE); for (uint32_t i = 0; i < 64; ++i) wr32(IMG + (i / 8 * os::rd32(TEX + 60) + i % 8) * 4, (i % 8 * 32) << 24 | (i / 8 * 32) << 16 | 0x55AA);
    for (const uint32_t slot : {0u, 7u}) sampler_at("GX2SetPixelSampler", slot, 0, 2);
    sampler_at("GX2SetPixelSampler", 3, 0, 0);
    pixel_fetches({{BY_SCREEN, 3, 0 | 1u << 3 | 7u << 6 | 7u << 9}, {BY_SCREEN, 7, 7 | 7u << 3 | 0u << 6 | 1u << 9}}); quad(1 / 32.f, 2 + 1 / 32.f, 0, 0);
    each_pixel(s, "one picture that repeats and stops at its edge", [](uint32_t x, uint32_t y) { const uint32_t a = 2 * x + 1, b = 2 * y + 1; return a % 8 * 32 << 24 | b % 8 * 32 << 16 | std::min(a, 7u) * 32 << 8 | std::min(b, 7u) * 32; }); }
  for (const uint32_t format : {0x80Eu, 0x11u, 0x5u}) {               // the depth buffer that was just drawn
    Stage s; depth_buffer(format); call("GX2SetDepthOnlyControl", {1, 1, 1});
    for (int i = 0; i < 4; ++i) floats(VERTS + i * 32, {i & 2 ? 1.f : -1.f, i & 1 ? -1.f : 1.f, (float(i & 2 ? 32 : 0) + float(i & 1 ? 256 : 0)) / 160 - 1, 1, 0, 0, 0, 1});
    call("GX2DrawEx", {6, 4, 0, 1}); call("GX2SetDepthOnlyControl", {0, 0, 0}); call("GX2ClearColor", {SECOND}, {0, 0, 1, 1}); call("GX2SetColorBuffer", {SECOND, 0});
    picture_at("GX2SetPixelTexture", TEX, ZIMAGE, format, 4, SIDE, 4); sampler_at("GX2SetPixelSampler", 0, 0, 2); sampler_at("GX2SetPixelSampler", 1, 0, 2, 1);
    auto deep = [](uint32_t x, uint32_t y) { return (float(x * 4 + y * 32) + 18) / 320; };
    pixel_fetches({{BY_SCREEN, 0, 0 | 7u << 3 | 7u << 6 | 5u << 9}, {COMPARES, 1, only(1, 0)}, {FOUR_TEXELS, 1, only(2, 1)}}); quad(0, 1, 0, 100.f / 320);
    const auto* p = s.screen(SECOND);
    bool ok = p;
    for (uint32_t i = 0; ok && i < 64; ++i) { const uint32_t x = i % 8, y = i / 8; ok = same((*p)[i], uint32_t(deep(x, y) * 255 + .5f) << 24 | (100.f / 320 < deep(x, y) ? 0xFF0000u : 0) | uint32_t(deep(x, std::min(y + 1, 7u)) * 255 + .5f) << 8 | 0xFF); }
    check(ok, "a finished depth buffer of format " + std::to_string(format) + ", compared and read" + (s.bridge.render_error() ? std::string(": ") + s.bridge.render_error() : "")); }
  { Stage s; shadow(0x80E); for (uint32_t i = 0; i < 18; ++i) sampler_at("GX2SetPixelSampler", i, 0, 2, 7);                   // every sampler and a comparison are 19
    std::vector<Fetch> all; for (uint32_t i = 0; i < 18; ++i) all.push_back({BY_SCREEN, i, only(0, 0)});
    for (const bool more : {false, true}) {
      if (more) all.push_back({COMPARES, 0, only(1, 0)});
      pixel_fetches(all); code(PIXEL_CODE + (all.size() + 7) / 8, 1u << 15, DONE | END | (0 | 4u << 3 | 4u << 6 | 5u << 9)); quad(0, 1, 0, 0);
      if (card && more) s.refused("more textures and samplers together than bindings"); else each_pixel(s, "one texture through " + std::to_string(all.size()) + " samplers", [&](uint32_t x, uint32_t y) { return value(x, y) << 24 | 0xFF; }); } }
  for (uint32_t i = 0; i < 0x1000; i += 4) wr32(IMG + i, 0);
}
// A table of constants in registers, read by a number that was worked out.
void tables_in_registers() {
  constexpr uint32_t LAST = 1u << 31, WRITE = 1u << 4, MOVE = 25u << 7, TO_ADDRESS = 22u << 7, MOVED = 512;
  for (const uint32_t registers : {0u, 6u}) for (const bool twice : {false, true}) {
    Stage s;
    uint32_t at = PIXEL_CODE + 4;
    for (const auto& [to, v] : {std::pair{1u, .25f}, std::pair{2u, .5f}, std::pair{3u, 1.f}}) { code(at++, 253 | LAST, WRITE | MOVE | to << 21); code(at++, std::bit_cast<uint32_t>(v), 0); }
    code(at++, 0 | LAST, TO_ADDRESS); code(at++, 1 | MOVED | LAST, WRITE | MOVE | 5u << 21);
    if (twice) code(at++, 2 | MOVED | 5u << 13 | 1u << 25 | LAST, WRITE | 5u << 21);              // the one after it, less the first
    code(PIXEL_CODE, 4, 8u << 26 | (at - PIXEL_CODE - 5) << 18); code(PIXEL_CODE + 1, 5u << 15, DONE | END | (0 | 4u << 3 | 4u << 6 | 5u << 9));
    set(PS, {registers}); set(PS + 0xA4, {(at - PIXEL_CODE) * 8, PROG + PIXEL_CODE * 8, 0}); set(PS + 0xD0, {0, 0});
    quad(0, twice ? 2 : 3, 0, 0);
    each_pixel(s, "a table in registers", [&](uint32_t x, uint32_t) { const uint32_t one[] = {64, 128, 255}; return (twice ? one[x / 4] : one[(2 * x + 1) * 3 / 16]) << 24 | 0xFF; }); }
  set(PS, {0});
}
// Loops that count by a constant, their index, and results whose register is worked out.
void counted_loops() {
  constexpr uint32_t LAST = 1u << 31, WRITE = 1u << 4, MOVE = 25u << 7, ADD = 0, TO_ADDRESS = 22u << 7, MOVED = 512, INDEX = 4u << 26, TO_MOVED = 1u << 28, VARS = 0x19081000;
  constexpr uint32_t WITH_INDEX = 4u << 23, WITHOUT = 7u << 23, BREAKS = 6u << 23, CLOSE = 5u << 23, RED = 0 | 4u << 3 | 4u << 6 | 5u << 9;
  auto loop = [](uint32_t turns, uint32_t first, uint32_t step) { return turns | first << 12 | step << 24; };
  auto place = [](uint32_t x) { return float(2 * x + 1) / 16; };
  auto half = [](float v) { return std::bit_cast<uint32_t>(v); };
  // The program: a clause before the loops, the flow given here, and a color from r5.x
  uint32_t flow = 0, at = 0;
  auto begin = [&] { flow = PIXEL_CODE; at = PIXEL_CODE + 16; };
  auto clause = [&](std::initializer_list<std::pair<uint32_t, uint32_t>> words, uint32_t type = 8) {
    code(flow++, at - PIXEL_CODE, type << 26 | uint32_t(words.size() - 1) << 18); for (const auto& [a, b] : words) code(at++, a, b); };
  auto open = [&](uint32_t kind, uint32_t constant) { code(flow++, 0, kind | constant << 3); return flow - PIXEL_CODE; };
  auto close = [&](uint32_t start) { code(flow++, start, CLOSE); };
  auto finish = [&](uint32_t registers = 12) { code(flow++, 5u << 15, DONE | END | RED); set(PS, {registers}); set(PS + 0xA4, {(at - PIXEL_CODE) * 8, PROG + PIXEL_CODE * 8, 0}); set(PS + 0xD0, {0, 0}); };
  auto constants = [&](std::initializer_list<uint32_t> words) { set(VARS, words); set(PS + 0xC8, {uint32_t(words.size() / 2), VARS}); };
  auto all = [](uint32_t red) { return [red](uint32_t, uint32_t) { return red << 24 | 0xFF; }; };
  const std::pair<uint32_t, uint32_t> clear{248 | LAST, WRITE | MOVE | 5u << 21}, literal_eighth{half(.125f), 0}, one_more{5 | 253u << 13 | LAST, WRITE | ADD | 5u << 21};
  // Turns: none, some, and a pixel that leaves early. The same program with another constant is another result.
  for (const uint32_t kind : {WITH_INDEX, WITHOUT}) for (const uint32_t turns : {0u, 1u, 5u, 8u}) {
    Stage s; begin(); constants({4, loop(1, 0, 1), 12, loop(turns, 0, 1)});
    clause({clear}); const uint32_t start = open(kind, 3); clause({one_more, literal_eighth}); close(start); finish(); quad(0, 1, 0, 0);
    each_pixel(s, "a loop of " + std::to_string(turns) + " turns", all(uint32_t(float(turns) / 8 * 255 + .5f))); }
  { Stage s; begin(); constants({0, loop(8, 0, 1)});                   // stay while x > sum
    clause({clear}); const uint32_t start = open(WITH_INDEX, 0); clause({{0 | 5u << 13 | LAST, 33u << 7 | 4}}, 14); clause({one_more, literal_eighth}); close(start); finish(); quad(0, 1, 0, 0);
    each_pixel(s, "a loop that counts and is left early", [&](uint32_t x, uint32_t) { return uint32_t(float(x + 1) / 8 * 255 + .5f) << 24 | 0xFF; }); }
  { Stage s; begin(); constants({0, loop(2, 0, 1), 4, loop(3, 0, 1)}); // 2 * 3 turns of the inner one, which starts again each time
    clause({clear}); const uint32_t outer = open(WITH_INDEX, 0), inner = open(WITH_INDEX, 1); clause({one_more, literal_eighth}); close(inner); close(outer); finish(); quad(0, 1, 0, 0);
    each_pixel(s, "a loop in a loop", all(191)); }
  // r6 to r8 get 1/8, 2/8, 3/8 by the index 0, 1, 2 or 2, 4 (r6 + index), and are read again by it
  { Stage s; begin(); constants({0, loop(3, 1, 2)});                   // index 1, 3, 5: r7, r9, r11
    clause({clear, {248 | LAST, WRITE | MOVE | 4u << 21}, {249 | LAST, WRITE | MOVE | 6u << 21}, {249 | LAST, WRITE | MOVE | 8u << 21}, {249 | LAST, WRITE | MOVE | 10u << 21}});
    const uint32_t start = open(WITH_INDEX, 0);
    clause({{4 | 253u << 13 | LAST, WRITE | ADD | 4u << 21}, literal_eighth, {4 | INDEX | LAST, WRITE | MOVE | 6u << 21 | TO_MOVED}, {5 | (6 | MOVED) << 13 | INDEX | LAST, WRITE | ADD | 5u << 21}});
    close(start); clause({{5 | 11u << 13 | 1u << 25 | LAST, WRITE | ADD | 5u << 21}}); finish(); quad(0, 1, 0, 0);      // 1 + 2 + 3 less r11 = 3
    each_pixel(s, "registers by the index of a loop", all(uint32_t(3.f / 8 * 255 + .5f))); }
  // By an address register: x * 3 says which of r1 to r3 becomes 1. The rest stay 0.25 and r5 is r2.
  for (const uint32_t registers : {0u, 6u}) { Stage s; begin();
    clause({{253 | LAST, WRITE | MOVE | 1u << 21}, {half(.25f), 0}, {1 | LAST, WRITE | MOVE | 2u << 21}, {1 | LAST, WRITE | MOVE | 3u << 21}, {0 | LAST, TO_ADDRESS}, {249 | LAST, WRITE | MOVE | 1u << 21 | TO_MOVED}, {2 | LAST, WRITE | MOVE | 5u << 21}});
    finish(registers); quad(0, 3, 0, 0);
    each_pixel(s, "a register written by a number", [&](uint32_t x, uint32_t) { return (uint32_t(place(x) * 3) == 1 ? 255u : 64u) << 24 | 0xFF; }); }
  // The same under a predicate: only where x > 0.5
  { Stage s; begin();
    clause({{248 | LAST, WRITE | MOVE | 1u << 21}, {248 | LAST, WRITE | MOVE | 2u << 21}, {249 | LAST, TO_ADDRESS}, {0 | 252u << 13 | LAST, 33u << 7 | 8}, {249 | 3u << 29 | LAST, WRITE | MOVE | 1u << 21 | TO_MOVED}, {2 | LAST, WRITE | MOVE | 5u << 21}});
    finish(6); quad(0, 1, 0, 0); each_pixel(s, "a register written by a number under a predicate", [](uint32_t x, uint32_t) { return x > 3 ? R : K; }); }
  // What stays refused
  auto refused = [&](const std::string& why, uint32_t kind, uint32_t constant, std::initializer_list<uint32_t> given, bool uses) {
    Stage s; begin(); constants(given); clause({clear}); const uint32_t start = open(kind, constant);
    if (uses) clause({{249 | INDEX | LAST, WRITE | MOVE | 5u << 21 | TO_MOVED}}); else clause({one_more, literal_eighth});
    close(start); finish(); quad(0, 1, 0, 0); s.refused(why); };
  refused("loop constant that the shader does not give", WITH_INDEX, 2, {4, loop(1, 0, 1)}, false);
  refused("loop index outside a loop that has one", WITHOUT, 1, {4, loop(1, 0, 1)}, true);
  refused("loop index that may be negative", WITH_INDEX, 1, {4, loop(1, 0, 255)}, true);
  { Stage s; begin(); constants({0, loop(100, 0, 1)}); clause({clear}); const uint32_t outer = open(WITH_INDEX, 0), inner = open(WITH_INDEX, 0); clause({one_more, literal_eighth}); close(inner); close(outer); finish(); quad(0, 1, 0, 0); s.refused("loops with too many turns"); }
  set(PS, {0}); set(PS + 0xC8, {0, 0});
}
void vertex_textures() {
  constexpr uint32_t IMG = 0x190B0000, PAPER = 0x190C0000, LEVELS = 0x190D0000;
  constexpr auto SET = "GX2SetVertexTexture"; constexpr auto SAMPLER = "GX2SetVertexSampler";
  auto place = [](uint32_t x, uint32_t y) { return x * 32 << 24 | y * 32 << 16 | (x * 8 + y) << 8 | 0xFF; };
  auto map = [&](uint32_t mips = 1) {
    picture_at(SET, TEX, IMG, 0x1A, 1, SIDE, 1, 0x00010203, mips, mips > 1 ? LEVELS : 0); sampler_at(SAMPLER, 0, 0, 2);
    for (uint32_t i = 0; i < 64; ++i) wr32(IMG + (i / 8 * os::rd32(TEX + 60) + i % 8) * 4, place(i % 8, i / 8));
    const uint32_t offsets[] = {0, os::rd32(TEX + 68), os::rd32(TEX + 72)}, tint[] = {G, B, 0xFFFFFFFF};
    for (uint32_t m = 0; m + 1 < mips; ++m) for (uint32_t i = 0; i < 64u * (4u >> m); ++i) wr32(LEVELS + offsets[m] + i * 4, tint[m]);
    if (mips > 1) { call("GX2InitSamplerZMFilter", {OWN_SAMP, 1, 1}); call(SAMPLER, {OWN_SAMP, 0}); } };
  auto at = [](float x, float y, float z = 0, float w = 0) { for (int i = 0; i < 4; ++i) floats(VERTS + i * 32, {i & 2 ? 1.f : -1.f, i & 1 ? -1.f : 1.f, 0, 1, (x + .5f) / 8, (y + .5f) / 8, z, w}); call("GX2DrawEx", {6, 4, 0, 1}); };
  for (const uint32_t how : {BY_SCREEN, BY_LEVEL, FIRST_LEVEL}) for (const uint32_t mips : {1u, 4u}) {
    Stage s; map(mips); vertex_fetches({{how}}); at(3, 5); const uint32_t want = place(3, 5); s.expect(want, want, "a color from a texture in the vertex program, instruction " + std::to_string(how) + ", " + std::to_string(mips) + " levels"); }
  { Stage s; map(4); vertex_fetches({{BY_LEVEL}}); at(3, 5, 0, 2); s.expect(B, B, "the level that a vertex program names"); }
  { Stage s; map(4); vertex_fetches({{BY_LEVEL, 0, XYZW, parts_of(0, 1, 2, 3), 3u << 28 | 16u << 21}}); at(3, 5, 0, 0); s.expect(G, G, "and one more by the instruction"); }
  { Stage s; map(4); vertex_fetches({{BY_SCREEN, 0, XYZW, parts_of(0, 1, 2, 3), 3u << 28 | 112u << 21}}); at(3, 5); const uint32_t want = place(3, 5); s.expect(want, want, "nothing on the screen and one level less: the first"); }
  { Stage s; map(1); vertex_fetches({{BY_SCREEN + 2, 0, XYZW, parts_of(0, 1, 2, 3), 3u << 28 | 16u << 21}}); at(3, 5, 0, 9); const uint32_t want = place(3, 5); s.expect(want, want, "a texture with one level has no other"); }
  { Stage s; map(4); vertex_fetches({{BY_SCREEN, 0, XYZW, parts_of(0, 1, 2, 3), 3u << 28 | 16u << 21}}); at(3, 5); s.refused("a level from the screen in a vertex program"); }
  { Stage s; map(4); vertex_fetches({{BY_SCREEN + 2}}); at(3, 5); s.refused("a level from the screen in a vertex program"); }
  { Stage s; map(4); wr32(OWN_SAMP + 4, os::rd32(OWN_SAMP + 4) | 32u << 20); call(SAMPLER, {OWN_SAMP, 0}); vertex_fetches({{BY_SCREEN}}); at(3, 5); s.refused("a level from the screen in a vertex program"); }
  for (const uint32_t slopes : {7u, 8u}) { Stage s; map(1); vertex_fetches({{slopes}}); at(3, 5); s.refused("slopes on the screen in a vertex program"); }
  // Corners by the number of the vertex, as games keep skinning and height maps in textures. Both programs have a texture 0.
  auto corners = [&](uint32_t low, uint32_t high) {
    picture_at(SET, OWN_TEX, PAPER, 0x1A, 1, SIDE); sampler_at(SAMPLER, 0, 0, 2);
    for (uint32_t i = 0; i < 4; ++i) wr32(PAPER + i * 4, (i & 2 ? high : low) << 24 | (i & 1 ? high : low) << 16 | 0xFF); };
  { Stage s; corners(0, 255); vertex_fetches({{LOADS, 0, XYZW, parts_of(0, 4, 4, 4)}}, 3, 2, 0); at(0, 0);
    for (int i = 0; i < 4; ++i) floats(VERTS + i * 32 + 16, {1, 0, 0, 1}); call("GX2DrawEx", {6, 4, 0, 1});
    each_pixel(s, "places from a texture, by the number of the vertex", [](uint32_t x, uint32_t y) { return x > 3 && y < 4 ? R : K; }); }
  { Stage s; picture_at("GX2SetPixelTexture", TEX, IMG, 0x1A, 1, SIDE); sampler_at("GX2SetPixelSampler", 0, 0, 2); for (uint32_t i = 0; i < 64; ++i) wr32(IMG + (i / 8 * os::rd32(TEX + 60) + i % 8) * 4, place(i % 8, i / 8));
    corners(0, 255); vertex_fetches({{LOADS, 0, XYZW, parts_of(0, 4, 4, 4)}}, 1, 3, 0); pixel_fetches({{BY_SCREEN}}); at(0, 0); each_pixel(s, "texture 0 of the vertex program gives the place in texture 0 of the pixel program", place); }
  // Pictures that were just drawn, twice, and a depth buffer
  { Stage s; color_at(OWN_TEX, 0x19050000, 0x1A, 4); const uint32_t tint[] = {G, B};
    for (const uint32_t c : tint) {
      call("GX2ClearColor", {OWN_TEX}, {0, double(c == G), double(c == B), 1}); call("GX2SetVertexShader", {VS}); Stage::plain();
      picture_at(SET, TEX, 0x19050000, 0x1A, 4, SIDE, 3); sampler_at(SAMPLER, 0, 1, 2); vertex_fetches({{FIRST_LEVEL}}); at(3, 5); s.expect(c, c, "a finished picture in a vertex program"); } }
  { Stage s; color_at(OWN_TEX, 0x19050000, 0x1A, 4); call("GX2ClearColor", {OWN_TEX}, {0, 1, 0, 1}); call("GX2SetColorBuffer", {OWN_TEX, 0});
    picture_at(SET, TEX, 0x19050000, 0x1A, 4, SIDE, 3); sampler_at(SAMPLER, 0, 0, 2); vertex_fetches({{FIRST_LEVEL}}); at(3, 5); s.refused("texture overlaps a target being drawn"); }
  for (const uint32_t format : {0x80Eu, 0x11u}) { Stage s; depth_buffer(format, 0, 1, .5); picture_at(SET, TEX, ZIMAGE, format, 4, SIDE, 4); sampler_at(SAMPLER, 0, 0, 2, 1); sampler_at(SAMPLER, 1, 0, 2, 4);
    vertex_fetches({{FIRST_LEVEL, 0, 0 | 7u << 3 | 7u << 6 | 5u << 9}, {COMPARES, 0, only(1, 0)}, {COMPARES_FIRST, 1, only(2, 0)}}); at(3, 5, 0, .25f); s.expect(0x80FF00FF, 0x80FF00FF, "a depth buffer in a vertex program, format " + std::to_string(format)); }
  { Stage s; map(); vertex_fetches({{FOUR_TEXELS}}); at(3, 5); const uint32_t want = 128u << 24 | 96u << 16 | 128u << 8 | 96; s.expect(want, want, "four texels in a vertex program"); }
  if (has_lines()) { Stage s; corners(0, 255); vertex_fetches({{LOADS, 0, XYZW, parts_of(0, 4, 4, 4)}}, 3, 2, 0); wr32(PAPER, 0x007F00FF); wr32(PAPER + 4, 0xFF7F00FF); call("GX2SetLineWidth", {}, {1});
    for (int i = 0; i < 2; ++i) floats(VERTS + i * 32 + 16, {1, 0, 0, 1}); call("GX2DrawEx", {2, 2, 0, 1}); each_pixel(s, "a line between places from a texture", [](uint32_t x, uint32_t y) { return x > 3 && y == 2 ? R : K; }); }
  // Streamed: the processor does it, and the report says so
  { constexpr uint32_t OUT = 0x19080000, INFO = ROOM + 0xD00;
    Stage s; map(); vertex_fetches({{FIRST_LEVEL}}); code(VERTEX_CODE + 2, 1u << 15 | 3u << 30, 32u << 23 | 15u << 12); code(VERTEX_CODE + 3, 4 | 3u << 15 | 3u << 30, 32u << 23 | END | 15u << 12);
    set(OWN_VS + 0x110, {1, 32, 0, 0, 0}); set(INFO, {128, OUT, 32, 0, 0, 0, 0, ROOM + 0xD40});
    call("GX2SetStreamOutBuffer", {0, INFO}); call("GX2SetStreamOutContext", {0, INFO, 1}); call("GX2SetStreamOutEnable", {1}); call("GX2SetRasterizerClipControl", {0, 1});
    for (int i = 0; i < 4; ++i) floats(VERTS + i * 32, {i & 2 ? 1.f : -1.f, i & 1 ? -1.f : 1.f, 0, 1, 3.5f / 8, 5.5f / 8, 0, 0});
    call("GX2DrawEx", {1, 4, 0, 1}); call("GX2SetStreamOutEnable", {0}); call("GX2SetRasterizerClipControl", {1, 1}); call("GX2SetVertexShader", {VS}); call("GX2SetFetchShader", {FETCH + 0x40}); call("GX2SetAttribBuffer", {0, 128, 32, OUT});
    call("GX2DrawEx", {6, 4, 0, 1}); const uint32_t want = place(3, 5); s.expect(want, want, "a texture in a program that streams vertices");
    check(!card || s.bridge.scan().streams_here().count("textures in a program that streams vertices"), "which the report names"); }
  for (const uint32_t from : {IMG, PAPER, LEVELS, 0x19050000u}) for (uint32_t i = 0; i < 0x1000; i += 4) wr32(from + i, 0);
}
// Several instructions on one texture, each through any of three samplers, with and without a comparison, four texels and
// texels by number, in the pixel program or in the vertex program. The card has to agree with the processor.
Seen random_use(uint32_t seed, bool vertex) {
  constexpr uint32_t PLACE = 0x1A000000;
  uint64_t state = seed * 0x9E3779B97F4A7C15ull | 1;
  auto roll = [&](uint32_t n) { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return uint32_t(state >> 33) % n; };
  const auto set_texture = vertex ? "GX2SetVertexTexture" : "GX2SetPixelTexture", set_sampler = vertex ? "GX2SetVertexSampler" : "GX2SetPixelSampler";
  const uint32_t format = (const uint32_t[]){0x80E, 0x80E, 0x5, 0x11, 0x1A, 0x7, 0x35}[roll(7)], side = 8u << roll(3), mode = (const uint32_t[]){1, 2, 4}[roll(3)];
  const bool compares = format == 0x80E || format == 0x5 || format == 0x11;
  Stage s;
  for (uint32_t i = 0; i < 0x4000; i += 4) { uint64_t v = (i + 1) * 0x9E3779B97F4A7C15ull ^ seed; v ^= v >> 29; v = v * 0xBF58476D1CE4E5B9ull >> 32; wr32(PLACE + i, format == 0x80E ? ppc::swapped(std::bit_cast<uint32_t>(float(v % 17) / 16)) : uint32_t(v)); }
  picture_at(set_texture, TEX, PLACE, format, mode, side, 1, roll(2) ? 0x00010203 : roll(4) << 24 | roll(4) << 16 | roll(6) << 8 | roll(6));
  for (uint32_t i = 0; i < 3; ++i) sampler_at(set_sampler, i, roll(2), (const uint32_t[]){0, 1, 2, 3, 6}[roll(5)], roll(8), roll(3));
  std::vector<Fetch> all;
  Seen out{"seed " + std::to_string(seed) + (vertex ? ", vertices" : ", pixels") + ", format " + std::to_string(format) + ", side " + std::to_string(side) + ":", {}};
  for (uint32_t i = 0, n = 4 + roll(4); i < n; ++i) {
    const uint32_t opcode = (const uint32_t[]){BY_LEVEL, FIRST_LEVEL, FOUR_TEXELS, LOADS, COMPARES + 1, COMPARES_FIRST, COMPARES, BY_SCREEN}[roll(compares ? 8 : 4)];
    all.push_back({opcode, roll(3), only(i % 4, opcode >= COMPARES ? 0 : roll(4)), opcode == LOADS ? parts_of(4, 4, 4, 4) : opcode == BY_LEVEL || opcode == COMPARES + 1 ? parts_of(0, 1, 2, 3) : parts_of(0, 1, 2, 3)});
    out.what += " " + std::to_string(opcode) + "/" + std::to_string(all.back().sampler); }
  const float at = float(roll(3)) - 1 + 1 / 256.f, more = roll(2) ? 1 : 2, reference = (float(roll(16)) + .5f) / 16;
  if (vertex) vertex_fetches(all); else pixel_fetches(all);
  if (!vertex) quad(at, at + more, 0, reference);
  else { for (int i = 0; i < 4; ++i) floats(VERTS + i * 32, {i & 2 ? 1.f : -1.f, i & 1 ? -1.f : 1.f, 0, 1, at + (float(roll(side)) + .25f) / float(side), at + (float(roll(side)) + .25f) / float(side), 0, reference}); call("GX2DrawEx", {6, 4, 0, 1}); }
  if (const auto* p = s.screen()) out.pixels.assign(p->begin(), p->end()); else out.what += std::string(": ") + (s.bridge.render_error() ? s.bridge.render_error() : "no picture");
  return out;
}
void random_uses() {
  const char* more = std::getenv("S4_SEEDS");
  const uint32_t first = more ? uint32_t(std::atoi(more)) : 1, seeds = more ? 3000 : 400;
  unsigned wrong = 0;
  for (const bool vertex : {false, true}) for (uint32_t seed = first; seed < first + seeds; ++seed) {
    auto* const real = std::exchange(card, nullptr);
    const auto want = random_use(seed, vertex);
    card = real;
    if (want.pixels.empty()) { if (++wrong < 6) std::fprintf(stderr, "  %s\n", want.what.c_str()); continue; }
    if (!card) continue;
    const auto got = random_use(seed, vertex);
    unsigned most = 0;
    for (size_t i = 0; i < want.pixels.size(); ++i) for (int k = 0; k < 32; k += 8) most = std::max(most, got.pixels.empty() ? 255u : unsigned(std::abs(int(got.pixels[i] >> k & 255) - int(want.pixels[i] >> k & 255))));
    if (most > 3 && ++wrong < 6) std::fprintf(stderr, "  %s, off by %u%s\n", want.what.c_str(), most, got.pixels.empty() ? got.what.c_str() : "");
  }
  check(!wrong, "random ways to read one texture: " + std::to_string(wrong) + " of " + std::to_string(2 * seeds) + " wrong");
  for (uint32_t i = 0; i < 0x4000; i += 4) wr32(0x1A000000 + i, 0);
}
// Rectangles by three corners, flat colors and the offset of what has no back.
void three_corners() {
  struct At { float x, y; };
  constexpr uint32_t MORE = 0x1A000000;
  auto put = [](std::initializer_list<At> places, float z = 0, float w = 1, const std::function<Color(const At&)>& tint = [](const At& p) { return Color{p.x / 8, p.y / 8, 0, 1}; }) {
    uint32_t at = VERTS; for (const auto& p : places) { const Color c = tint(p); floats(at, {(p.x / 4 - 1) * w, (1 - p.y / 4) * w, z * w, w, c.r, c.g, c.b, c.a}); at += 32; } };
  auto draw = [](uint32_t shape, uint32_t count) { call("GX2DrawEx", {shape, count, 0, 1}); };
  auto red = [](const At&) { return RED; };
  auto level = [](uint32_t i) { return uint32_t((float(i) + .5f) / 8 * 255 + .5f); };
  // The corner that both others have a side with can be any of the three, and any way round
  const At a{2, 1}, b{2, 5}, c{6, 1}, d{6, 5};
  for (const auto& all : {std::array{a, b, c}, std::array{b, a, c}, std::array{b, c, a}, std::array{a, b, d}, std::array{d, c, a}, std::array{c, d, b}, std::array{a, c, b}}) for (const float w : {1.f, 3.f}) {
    Stage s; put({all[0], all[1], all[2]}, 0, w); draw(17, 3);
    each_pixel(s, "a rectangle by three corners", [&](uint32_t x, uint32_t y) { return x > 1 && x < 6 && y > 0 && y < 5 ? level(x) << 24 | level(y) << 16 | 0xFF : K; }); }
  { Stage s; put({{0, 0}, {0, 8}, {4, 0}, {4, 0}, {4, 8}, {8, 8}}, 0, 1, [](const At& p) { return p.x < 4 ? RED : GREEN; });
    for (int i = 0; i < 3; ++i) floats(VERTS + 32 * i + 16, {1, 0, 0, 1}); for (int i = 3; i < 6; ++i) floats(VERTS + 32 * i + 16, {0, 1, 0, 1}); draw(17, 6); s.expect(R, G, "two rectangles"); }
  { Stage s; call("GX2SetBlendControl", {0, 1, 1, 0, 0, 0, 0, 0}); call("GX2SetColorControl", {0xCC, 1, 0, 1}); put({{.5f, .5f}, {.5f, 7.5f}, {7.5f, .5f}}, 0, 1, [](const At&) { return Color{.25f, 0, 0, 1}; }); draw(17, 3);
    each_pixel(s, "every pixel of a rectangle once, with the upper and left edge", [](uint32_t x, uint32_t y) { return x < 7 && y < 7 ? 0x400000FFu : K; }); }
  { Stage s; put({{0, 0}, {0, 8}, {4, 0}}, 0, 1, red); for (uint32_t i = 0; i < 6; ++i) wr32(STREAM + 0x40 + 4 * i, i % 3); call("GX2DrawIndexedEx", {17, 3, 9, STREAM + 0x40, 0, 1}); s.expect(R, K, "a rectangle by its indices"); }
  { Stage s; const float v[4][8] = {{-1, 1, 0, 1, 0, 0, 0, 1}, {-1, -1, 0, 1, 0, 1, 0, 1}, {1, 1, 0, 1, 1, 0, 0, 1}, {}};
    sampling(MORE, 0x1A, 1, SIDE, 1, 4, MORE + 0x8000); const uint32_t pitch = os::rd32(TEX + 60);
    for (uint32_t i = 0; i < 64; ++i) wr32(MORE + (i / 8 * pitch + i % 8) * 4, (i % 8 * 32) << 24 | (i / 8 * 32) << 16 | 0xFF);
    call("GX2InitSamplerZMFilter", {SAMP, 1, 1}); call("GX2SetPixelSampler", {SAMP, 0});
    for (int i = 0; i < 4; ++i) for (int k = 0; k < 8; ++k) wr32(VERTS + i * 32 + k * 4, std::bit_cast<uint32_t>(v[i][k])); draw(17, 3);
    each_pixel(s, "a picture copied by a rectangle", [](uint32_t x, uint32_t y) { return x * 32 << 24 | y * 32 << 16 | 0xFF; }); }
  { Stage s; depth_buffer(0x11, 0); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(GREEN, .5f); put({{0, 0}, {0, 8}, {4, 0}}, .25f, 1, red); draw(17, 3); s.expect(G, G, "a rectangle behind"); put({{0, 0}, {0, 8}, {4, 0}}, -.25f, 1, red); draw(17, 3); s.expect(R, G, "a rectangle before"); }
  auto refused = [&](const char* why, auto change) { Stage s; put({{0, 0}, {0, 8}, {4, 0}}, 0, 1, red); change(); draw(17, 3); s.refused(why); };
  refused("a rectangle that does not lie along the screen", [] { floats(VERTS + 32, {-.9f, -1}); });
  refused("a rectangle that is not flat to the screen", [] { floats(VERTS + 32 + 8, {.5f}); });
  refused("a rectangle that is not flat to the screen", [] { floats(VERTS + 32 + 12, {2}); });
  refused("a rectangle while a side is not drawn", [] { call("GX2SetPolygonControl", {0, 0, 1, 0, 2, 2, 0, 0, 0}); });
  refused("a rectangle past the depth limits", [] { for (int i = 0; i < 3; ++i) floats(VERTS + 32 * i + 8, {1.5f}); });
  { Stage s; put({{0, 0}, {0, 8}, {4, 0}}, 1.5f, 1, red); call("GX2SetRasterizerClipControl", {1, 0}); draw(17, 3); s.expect(R, K, "a rectangle without depth limits"); }
  { Stage s; put({{0, 0}, {0, 8}, {4, 0}, {4, 8}}); draw(17, 4); s.refused("invalid or oversized primitive batch"); }
  { Stage s; draw(12, 6); s.refused("unsupported primitive type 12"); }
  // Flat colors: line i of a loop has that of vertex i, also the last one, and triangle i of a fan that of vertex i + 1
  const Color four[] = {RED, GREEN, BLUE, {1, 1, 1, 1}};
  auto flat = [&](std::initializer_list<At> places) { put(places); for (int i = 0; i < 4; ++i) floats(VERTS + 32 * i + 16, {four[i].r, four[i].g, four[i].b, four[i].a}); wr32(PS + 0x14, 5 | 1u << 10); };
  if (has_lines()) for (const bool closed : {false, true}) { Stage s; flat({{1.5f, 1.5f}, {1.5f, 6.5f}, {6.5f, 6.5f}, {6.5f, 1.5f}}); call("GX2SetLineWidth", {}, {1}); draw(closed ? 18 : 3, 4);
    each_pixel(s, closed ? "flat colors around a loop" : "flat colors along a strip", [&](uint32_t x, uint32_t y) { return x == 1 && y > 0 && y < 6 ? R : y == 6 && x > 0 && x < 6 ? G : x == 6 && y > 1 && y < 7 ? B : closed && y == 1 && x > 1 && x < 7 ? 0xFFFFFFFF : K; }); }
  { Stage s; flat({{4, 0}, {0, 0}, {0, 8}, {4, 8}}); draw(5, 4);        // red in the middle never shows. The first triangle is above the line from (0, 8) to (4, 0)
    each_pixel(s, "flat colors in a fan", [](uint32_t x, uint32_t y) { return x > 3 ? K : 2 * (x + .5f) + (y + .5f) < 8 ? G : 2 * (x + .5f) + (y + .5f) > 8 ? B : B; }); }
  { Stage s; flat({{4, 0}, {4, 4}, {0, 4}, {0, 0}}); call("GX2SetPrimitiveRestartIndex", {0xFFFF}); set(STREAM + 0x40, {0x00000001, 0x0002FFFF, 0x00010003, 0x00020000});
    call("GX2SetPolygonControl", {0, 0, 0, 0, 2, 2, 0, 0, 0}); call("GX2DrawIndexedEx", {5, 7, 4, STREAM + 0x40, 0, 1});
    const auto* p = s.screen(); check(p && same((*p)[1 * 8 + 3], G) && same((*p)[2 * 8], 0xFFFFFFFF), "two fans with flat colors"); }
  for (const uint32_t shape : {17u, 19u, 20u, 21u}) { Stage s; flat({{0, 0}, {0, 8}, {4, 0}, {4, 8}}); draw(shape, shape == 17 ? 3 : 4); s.refused("flat color of four corners or more"); }
  Stage::plain();
  // POLY_OFFSET_PARA_ENABLE: 16 steps nearer, or not
  for (const uint32_t shape : {1u, 2u, 17u}) if (shape != 2 || has_lines()) for (const uint32_t on : {0u, 1u}) for (const uint32_t format : {5u, 0x11u, 0x80Eu}) {
    const float step = format == 5 ? 1 / 65536.f : 1 / 16777216.f;
    Stage s; depth_buffer(format); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(GREEN, .5f);
    call("GX2SetPolygonControl", {0, 0, 0, 0, 2, 2, !on, 1, on}); call("GX2SetPolygonOffset", {}, {-16, shape == 1 ? 5.0 : 0.0, 100, 0, 0}); call("GX2SetPointSize", {}, {8, 1}); call("GX2SetLineWidth", {}, {1});
    if (shape == 17) put({{0, 2}, {0, 3}, {8, 2}}, 24 * step, 1, red); else if (shape == 1) put({{4, 2.5f}}, 24 * step, 1, red); else put({{-.75f, 2.5f}, {8.75f, 2.5f}}, 24 * step, 1, red);
    draw(shape, shape == 17 ? 3 : shape); each_pixel(s, "an offset for shape " + std::to_string(shape) + (on ? "" : ", only for polygons") + ", format " + std::to_string(format), [&](uint32_t, uint32_t y) { return on && y == 2 ? R : G; }); }
  if (has_lines()) { Stage s; depth_buffer(0x11); call("GX2SetDepthOnlyControl", {1, 1, 1}); call("GX2SetPolygonControl", {0, 0, 0, 0, 2, 2, 0, 0, 1}); call("GX2SetPolygonOffset", {}, {0, 1, 0, 0, 0}); call("GX2SetLineWidth", {}, {1});
    put({{0, 2.5f}, {8, 2.5f}}, 0, 1, red); floats(VERTS + 8, {.5f}); draw(2, 2); s.refused("polygon offset by the slope of a line"); }
  { Stage s; depth_buffer(0x11); call("GX2SetDepthOnlyControl", {1, 1, 1}); call("GX2SetPolygonControl", {0, 0, 0, 0, 2, 2, 0, 0, 1}); put({{0, 0}, {0, 8}, {4, 0}}, 0, 1, red); draw(17, 3); s.refused("polygon offset never set"); }
  // Points with another height than width, and larger than a card may have them
  { Stage s; call("GX2SetPointSize", {}, {4, 2}); put({{4, 4}}, 0, 1, red); draw(1, 1); each_pixel(s, "a point of four by two pixels", [](uint32_t x, uint32_t y) { return x > 1 && x < 6 && y > 2 && y < 5 ? R : K; }); }
  { Stage s; call("GX2SetPointSize", {}, {4000, 4000}); put({{0, 0}}, 0, 1, red); draw(1, 1); s.expect(R, R, "a point of 4000 pixels"); }
  for (uint32_t i = 0; i < 0x10000; i += 4) wr32(MORE + i, 0);
}
// What the card gets from the processor: rectangles always show their front, whichever way their corners go, and a vertex
// program for them reads its textures from guest memory, so what was just drawn has to be there.
void rectangle_sources() {
  for (int way = 0; way < 4; ++way) {
    Stage s; depth_buffer(0x11, 0); call("GX2SetStencilMask", {0xFF, 0xFF, 5, 0xFF, 0xFF, 5}); call("GX2SetDepthStencilControl", {0, 0, 7, 1, 1, 7, 2, 2, 2, 0, 0, 0, 0});     // always in front, never behind
    const float x = way & 1 ? 1.f : -1.f, y = way & 2 ? -1.f : 1.f; const float at[3][2] = {{x, y}, {x, -y}, {-x, y}};
    for (int i = 0; i < 3; ++i) floats(VERTS + i * 32, {at[i][0], at[i][1], 0, 1, 1, 0, 0, 1});
    call("GX2DrawEx", {17, 3, 0, 1}); s.expect(R, R, "a rectangle shows its front, way " + std::to_string(way)); }
  auto draw = [](float w) { for (int i = 0; i < 3; ++i) floats(VERTS + i * 32, {i & 2 ? 1.f : -1.f, i & 1 ? -1.f : 1.f, 0, 1, 3.5f / 8, 5.5f / 8, 0, w}); call("GX2DrawEx", {17, 3, 0, 1}); };
  { Stage s; color_at(OWN_TEX, 0x19050000, 0x1A, 4); call("GX2ClearColor", {OWN_TEX}, {0, 1, 0, 1}); call("GX2SetVertexShader", {VS}); Stage::plain();
    picture_at("GX2SetVertexTexture", TEX, 0x19050000, 0x1A, 4, SIDE, 3); sampler_at("GX2SetVertexSampler", 0, 0, 2); vertex_fetches({{FIRST_LEVEL}}); draw(0); s.expect(G, G, "a finished picture in a vertex program for a rectangle"); }
  { Stage s; depth_buffer(0x80E, 0, 1, .5); picture_at("GX2SetVertexTexture", TEX, ZIMAGE, 0x80E, 4, SIDE, 4); sampler_at("GX2SetVertexSampler", 0, 0, 2);
    vertex_fetches({{FIRST_LEVEL, 0, 0 | 7u << 3 | 7u << 6 | 5u << 9}}); draw(0); s.expect(0x800000FF, 0x800000FF, "a depth buffer in a vertex program for a rectangle"); }
  for (uint32_t i = 0; i < 0x1000; i += 4) wr32(0x19050000 + i, 0);
}
// A row of depth buffers, as shadows of several distances use them: cleared and drawn one by one, then compared in one texture.
void depth_slices() {
  constexpr uint32_t PLACE = 0x1A000000, SPAN = 0x20000, FLAT = 11;
  auto bind = [&](uint32_t dim, uint32_t format, uint32_t mode, uint32_t swizzle, uint32_t first, uint32_t slices) {
    for (uint32_t i = 0; i < 0x100; i += 4) wr32(DEPTH + i, 0);
    set(DEPTH, {dim, 32, 32, dim == surface::CUBE ? 6u : dim == surface::D2 ? 1u : 5u, 1, format, 0, 4, 0, 0, 0, 0, mode, swizzle << 8}); call("GX2CalcSurfaceSizeAndAlignment", {DEPTH}); wr32(DEPTH + 36, PLACE);
    set(DEPTH + 0x74, {0, first, slices}); call("GX2InitDepthBufferRegs", {DEPTH}); };
  auto look = [&](uint32_t dim, uint32_t format, uint32_t mode, uint32_t swizzle, float slice, float reference) {
    for (uint32_t i = 0; i < 0x100; i += 4) wr32(TEX + i, 0);
    set(TEX, {dim, 32, 32, dim == surface::CUBE ? 6u : 5u, 1, format, 0, 5, 0, 0, 0, 0, mode, swizzle << 8 | (swizzle ? 0x10000u : 0)}); set(TEX + 0x74, {0, 1, 0, dim == surface::CUBE ? 6u : 5u, 0x00010203}); call("GX2CalcSurfaceSizeAndAlignment", {TEX}); wr32(TEX + 36, PLACE);
    call("GX2InitTextureRegs", {TEX}); call("GX2SetPixelTexture", {TEX, 0}); sampler_at("GX2SetPixelSampler", 0, 0, 2, 1); sampler_at("GX2SetPixelSampler", 1, 0, 2);
    pixel_fetches({{BY_LEVEL, 1, 0 | 7u << 3 | 7u << 6 | 7u << 9, parts_of(0, 1, 2, 4), FLAT << 28}, {COMPARES_FIRST, 0, only(1, 0), parts_of(0, 1, 2, 3), FLAT << 28}});
    code(PIXEL_CODE + 1, 1u << 15, DONE | END | (0 | 1u << 3 | 4u << 6 | 5u << 9)); set(TABLE, {2, 1, 0});
    call("GX2SetDepthOnlyControl", {0, 0, 0}); call("GX2SetColorBuffer", {COLOR, 0}); floats(VIEW, {4, 4, -4, 4, .5f, .5f}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, SIDE, SIDE});
    quad(0, 1, slice, reference); };
  // A clear would hide the layout used on first binding, and sampling the array can teach the bridge its swizzle.
  // Seed slice 1 in memory instead. Its top left 8x8 tile occupies channel 2 in mode 4 and channel 1 in mode 12.
  // Only that 256-byte channel passes the first depth test. Neither the renderer nor a texture view writes it.
  for (const auto& [mode, channel] : {std::pair{4u, 2u}, std::pair{12u, 1u}}) {
    constexpr uint32_t BYTES = 32 * 32 * 4;
    for (uint32_t i = 0; i < 5 * BYTES; i += 4) wr32(PLACE + i, 0);
    for (uint32_t i = 0; i < 256; i += 4) wr32(PLACE + BYTES + channel * 256 + i, ppc::swapped(std::bit_cast<uint32_t>(.75f)));
    Stage s;
    bind(surface::D2_ARRAY, 0x80E, mode, 0, 1, 1);
    call("GX2SetDepthBuffer", {DEPTH}); call("GX2SetDepthOnlyControl", {1, 0, 1});
    s.full(RED, .5f); s.full(GREEN, .875f);
    s.expect(R, R, "first use of depth slice 1 from memory, tile mode " + std::to_string(mode));
    for (uint32_t i = 0; i < 256; i += 4) wr32(PLACE + BYTES + channel * 256 + i, 0);
  }
  struct Kind { uint32_t format, mode, swizzle; };
  for (const auto& k : {Kind{0x80E, 4, 0}, {0x80E, 2, 0}, {0x5, 4, 0}, {0x11, 4, 0}, {0x80E, 4, 3}, {0x80E, 8, 0}, {0x80E, 12, 0}}) {
    const std::string name = ", format " + std::to_string(k.format) + ", tile mode " + std::to_string(k.mode) + ", turned by " + std::to_string(k.swizzle);
    Stage s;
    if (k.swizzle) { bind(surface::D2_ARRAY, k.format, k.mode, k.swizzle, 0, 1); }
    bind(surface::D2_ARRAY, k.format, k.mode, k.swizzle, 0, 5); call("GX2ClearDepthStencilEx", {DEPTH, 0, k.format == 0x11 ? 3u : 1u}, {1});       // all five at once
    for (uint32_t z = 0; z < 5; ++z) {
      bind(surface::D2_ARRAY, k.format, k.mode, k.swizzle, z, 1); if (z == 3) call("GX2ClearDepthStencilEx", {DEPTH, 0, k.format == 0x11 ? 3u : 1u}, {.75}); call("GX2SetDepthBuffer", {DEPTH}); call("GX2SetDepthOnlyControl", {1, 1, 1});
      floats(VIEW, {16, 16, -16, 16, .5f, .5f}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, 32, 32}); Stage::plain();
      surface_at(SECOND, 0x1A, 4, IMAGE2, 2); set(SECOND + 4, {32, 32}); call("GX2CalcSurfaceSizeAndAlignment", {SECOND}); call("GX2InitColorBufferRegs", {SECOND}); call("GX2SetColorBuffer", {SECOND, 0});
      s.left(RED, .1f * float(z + 1) + .01f); s.full(GREEN, .8f); }           // the second one only where nothing is nearer, and not in slice 3
    for (uint32_t z = 0; z < 5; ++z) for (const bool nearer : {false, true}) {
      const float far = z == 3 ? .75f : .8f, near = .1f * float(z + 1) + .01f;
      look(surface::D2_ARRAY, k.format, k.mode, k.swizzle, float(z), nearer ? near - .05f : near + .05f);
      auto red = [](float v) { return uint32_t(v * 255 + .5f) << 24; };
      s.expect(red(near) | (nearer ? 0xFF0000u : 0) | 0xFF, red(far) | 0xFF00FF, "depth slice " + std::to_string(z) + name); } }
  for (uint32_t i = 0; i < SPAN; i += 4) wr32(PLACE + i, 0);
  { Stage s; bind(surface::CUBE, 0x80E, 4, 0, 0, 6); call("GX2ClearDepthStencilEx", {DEPTH, 0, 1}, {.5}); bind(surface::CUBE, 0x80E, 4, 0, 4, 1); call("GX2SetDepthBuffer", {DEPTH}); call("GX2SetDepthOnlyControl", {1, 1, 1});
    s.left(RED, .4f); s.full(GREEN, .6f); s.expect(R, K, "one side of a cube as a depth buffer"); }
  { Stage s; bind(surface::D2_ARRAY, 0x80E, 4, 0, 1, 2); call("GX2SetDepthBuffer", {DEPTH}); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.full(RED); s.refused("depth target with several slices"); }
  for (const auto& [dim, first, slices] : {std::tuple{surface::D2, 1u, 1u}, std::tuple{surface::D2_ARRAY, 4u, 2u}, std::tuple{surface::D2_ARRAY, 0u, 0u}}) { Stage s; bind(dim, 0x80E, 4, 0, first, slices); call("GX2ClearDepthStencilEx", {DEPTH, 0, 1}, {1}); s.refused("clear of a depth buffer without this slice"); }
  { Stage s; bind(surface::D3, 0x80E, 4, 0, 0, 1); call("GX2ClearDepthStencilEx", {DEPTH, 0, 1}, {1}); s.refused("clear of a depth buffer that is not flat"); }
}
// The same for what random pictures cannot show: shapes with their own rules for turning bytes into colors.
void memory_as_textures() {
  auto draw_at = [](Stage& s, Form f, Color c) {
    form_at(SECOND, f, 2); call("GX2InitColorBufferRegs", {SECOND}); call("GX2SetColorBuffer", {SECOND, 0});
    floats(VIEW, {f.width * .5f, f.width * .5f, f.height * -.5f, f.height * .5f, .5f, .5f});
    call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, f.width, f.height}); Stage::plain(); s.full(c);
    floats(VIEW, {4, 4, -4, 4, .5f, .5f});
    call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, SIDE, SIDE}); call("GX2SetColorBuffer", {COLOR, 0});
  };
  for (uint32_t mode : {1u, 2u, 4u}) {
    const auto name = ", tile mode " + std::to_string(mode);
    { Stage s;
      // Reinterpret packed 10:10:10:2 words as four bytes. Rewriting
      // the same address must refresh the texture, including its alpha.
      for (const auto& [color, expected] : {std::pair{RED, 0xFF0300C0u}, std::pair{GREEN, 0x00FC0FC0u}}) {
        draw_at(s, {0x19060000, SIDE, SIDE, 0x19, mode, 0}, color);
        sampling(0x19060000, 0x1A, mode);
        textured_full(s);
        s.expect(expected, expected, "packed words as RGBA8 after rewrite" + name);
      }
    }
    { Stage s; const float red = 0xF800 / 65535.f;                   // every pixel of 64 bits is a block of BC1: both ends red, all pixels at the first
      draw_at(s, {0x19060000, SIDE, SIDE, 0x1F, mode, 0}, {red, red, 0, 0});
      sampling(0x19060000, 0x31, mode); textured_full(s); s.expect(R, R, "a drawn picture as compressed blocks" + name); }
    { Stage s; draw_at(s, {0x19060000, SIDE, SIDE, 0x1A, mode, 0}, RED); draw_at(s, {0x19070000, SIDE / 2, SIDE / 2, 0x1A, mode, 0}, GREEN);
      for (const auto& [times, tint] : {std::pair{1.f, R}, std::pair{2.f, G}}) {
        sampling(0x19060000, 0x1A, mode, SIDE, 1, 2, 0x19070000);
        call("GX2InitSamplerZMFilter", {SAMP, 1, 1}); wr32(SAMP + 4, 0x3FFu << 10); call("GX2SetPixelSampler", {SAMP, 0});
        textured_full(s, times); s.expect(tint, tint, "drawn pictures as mipmaps, " + std::to_string(times) + name); } }
    { Stage s; draw_at(s, {0x19060000, SIDE, SIDE, 0x1A, mode, 0}, {-0.f, 1, 0, 1});          // 0xFF00FF00: alpha and green
      sampling(0x19060000, 0x19, mode); textured_full(s);            // red 768, green 63 and blue 1008 of 1023, alpha 3 of 3
      s.expect(0xBF10FBFF, 0xBF10FBFF, "bytes as ten bits" + name); }
  }
  // The same commands for one renderer after another on the same card, and only the color is another one
  for (const auto& [tint, seen] : {std::pair{RED, 0xFFFF0000u}, std::pair{GREEN, 0xFFFFu}, std::pair{BLUE, 0xFFu}}) {
    Stage s; draw_at(s, {0x19060000, SIDE, SIDE, 0x1A, 2, 0}, tint); sampling(0x19060000, 0x1A, 1); textured_full(s);
    const auto* p = s.screen();
    check(p && same((*p)[0], seen >> 16 ? 0xFF0000FF : seen >> 8 ? 0x00FF00FF : 0x0000FFFF), "nothing is left of an earlier renderer"); }
  { Stage s; draw_at(s, {0x19060000, SIDE, SIDE, 0x1A, 2, 0}, GREEN); sampling(0x19060000, 0x1A, 1); textured_full(s); const auto* p = s.screen(); check(p && same((*p)[0], G), "bytes that only one renderer has"); }
  for (uint32_t i = 0; i < 0x400; i += 4) wr32(0x19060000 + i, 0xFF0000FF);
  { Stage s; sampling(0x19060000, 0x1A, 1); textured_full(s); const auto* p = s.screen(); check(p && same((*p)[0], R), "are not there for the next one"); }
  // A depth buffer in memory: seen by a texture that is taller, so that it cannot be the buffer itself
  for (uint32_t format : {5u, 0x11u, 0x80Eu, 0x81Cu}) {
    const auto name = ", format " + std::to_string(format);
    Stage s; depth_buffer(format, 0x5A); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.left(RED, .25f); call("GX2SetDepthOnlyControl", {0, 0, 0});
    call("GX2ClearColor", {SECOND}, {0, 0, 1, 1}); call("GX2SetColorBuffer", {SECOND, 0});
    sampling(ZIMAGE, format, 4, SIDE * 16, 4);
    auto top = [&](bool reference) {
      const float v = reference ? 1.f : 1 / 16.f, corners[4][8] = {{-1, 1, 0, 1, 0, 0, 0, 1}, {-1, -1, 0, 1, 0, v, 0, 1}, {1, 1, 0, 1, 1, 0, 0, 1}, {1, -1, 0, 1, 1, v, 0, 1}};
      for (int i = 0; i < 4; ++i) for (int k = 0; k < 8; ++k) wr32(VERTS + i * 32 + k * 4, std::bit_cast<uint32_t>(corners[i][k]));
      call("GX2DrawEx", {6, 4, 0, 1});
    };
    top(false);
    s.expect(0x400000FF, R, "a depth buffer that is only in memory" + name, SECOND);
    wr32(SAMP, os::rd32(SAMP) | 1u << 26); call("GX2SetPixelSampler", {SAMP, 0});            // compare: reference less than depth
    set(TABLE, {0, 1, 0});
    code(66, 24, XYZW << 9 | 3u << 28); code(67, 1u << 23 | 1u << 29, 0);                    // reference is the coordinate y
    top(false);
    const auto* p = s.screen(SECOND);
    check(p && (*p)[0] == R && (*p)[7] == R, "compared with what it holds: nearer" + name);
    const float high[4] = {.5f, .5625f, .5f, .5625f};                // rows 64 to 71 are nothing the depth buffer wrote: 0
    for (int i = 0; i < 4; ++i) wr32(VERTS + i * 32 + 20, std::bit_cast<uint32_t>(high[i]));
    call("GX2DrawEx", {6, 4, 0, 1});
    p = s.screen(SECOND);
    check(p && (*p)[0] == K && (*p)[7] == K, "and below it nothing" + name);
  }
  const char* tiles = std::getenv("S4_TILES");
  // The texture knows how the tiles of a depth buffer are turned around, and it stays so
  { Stage s; depth_buffer(0x11, 0x5A); call("GX2SetDepthOnlyControl", {1, 1, 1}); s.left(RED, .25f); call("GX2SetDepthOnlyControl", {0, 0, 0});
    call("GX2ClearColor", {SECOND}, {0, 0, 1, 1}); call("GX2SetColorBuffer", {SECOND, 0});
    for (const uint32_t height : {SIDE, SIDE * 16}) {
      sampling(ZIMAGE | 3u << 8, 0x11, 4, height, 4);
      const float v = float(SIDE) / float(height), corners[4][8] = {{-1, 1, 0, 1, 0, 0, 0, 1}, {-1, -1, 0, 1, 0, v, 0, 1}, {1, 1, 0, 1, 1, 0, 0, 1}, {1, -1, 0, 1, 1, v, 0, 1}};
      for (int i = 0; i < 4; ++i) for (int k = 0; k < 8; ++k) wr32(VERTS + i * 32 + k * 4, std::bit_cast<uint32_t>(corners[i][k]));
      call("GX2DrawEx", {6, 4, 0, 1});
      s.expect(0x400000FF, R, "a depth buffer with its tiles turned around, height " + std::to_string(height), SECOND); } }
  // More depth buffers than fit: the first goes to memory, stencil and all, and comes back
  auto evict_depth = [](uint32_t format) {
    for (uint32_t i = 0; i < 10; ++i) { surface_at(DEPTH, format, 4, 0x19060000 + i * 0x4000, 4); call("GX2InitDepthBufferRegs", {DEPTH}); call("GX2ClearDepthStencilEx", {DEPTH, 1, 3}, {.125}); }
    surface_at(DEPTH, format, 4, ZIMAGE, 4); call("GX2InitDepthBufferRegs", {DEPTH}); call("GX2SetDepthBuffer", {DEPTH});
  };
  {
    Stage s;
    depth_buffer(0x11);
    auto column = [](uint32_t x) {
      call("GX2SetScissor", {x, 0, 1, SIDE});
      call("GX2SetStencilMask", {255, 255, x + 1, 255, 255, x + 1});
    };
    call("GX2SetDepthStencilControl", {1, 1, 7, 1, 0, 7, 2, 0, 0, 7, 0, 0, 0});
    for (uint32_t x = 0; x < SIDE; ++x) {
      column(x);
      s.full(RED, (x + 1) / 16.f);
    }
    evict_depth(0x11);
    // A swapped byte or a depth word from another lane leaves a red column.
    call("GX2SetDepthStencilControl", {1, 0, 2, 1, 0, 2, 0, 0, 0, 7, 0, 0, 0});
    for (uint32_t x = 0; x < SIDE; ++x) {
      column(x);
      s.full(GREEN, (x + 1) / 16.f);
    }
    s.expect(G, G, "D24S8 preserves every packed stencil byte and its depth");
  }
  {
    Stage s;
    depth_buffer(0x11, 5, 3, .5);
    evict_depth(0x11);
    // A read-only ALWAYS draw can leave depth parked. The next draw
    // still needs both the original depth and the original stencil.
    call("GX2SetDepthOnlyControl", {1, 0, 7});
    s.full(RED, .75f);
    call("GX2SetStencilMask", {255, 255, 5, 255, 255, 5});
    call("GX2SetDepthStencilControl", {1, 0, 1, 1, 0, 2, 0, 0, 0, 7, 0, 0, 0});
    s.full(BLUE, .625f);
    s.left(GREEN, .25f);
    s.expect(G, R, "read-only ALWAYS preserves evicted depth and stencil for later testing");
  }
  for (const uint32_t format : {0x11u, 0x81Cu}) {
    Stage s; depth_buffer(format, 5); call("GX2SetStencilMask", {0xFF, 0xFF, 9, 0xFF, 0xFF, 9});
    call("GX2SetDepthStencilControl", {1, 1, 7, 1, 0, 7, 2, 0, 0, 7, 0, 0, 0}); s.left(RED, .25f);
    evict_depth(format);
    call("GX2SetDepthStencilControl", {1, 0, 1, 1, 0, 2, 0, 0, 0, 7, 0, 0, 0}); s.full(GREEN, .2f);
    s.expect(G, K, "a stencil that was put aside, format " + std::to_string(format));
    call("GX2SetStencilMask", {0xFF, 0xFF, 5, 0xFF, 0xFF, 5}); s.full(BLUE, .5f);
    s.expect(G, B, "and the depth with it, format " + std::to_string(format)); }
  if (card && !(tiles && *tiles == '0')) { const auto text = card->report(); check(text.find(" 0.00 out of it") == std::string::npos, "the card did this itself: " + text); }
  for (uint32_t i = 0; i < 0x20000; i += 4) wr32(0x19060000 + i, 0);
}
// Which draws replace a whole surface, so that nobody has to look at what was there.
void whole_surfaces() {
  constexpr uint32_t PLACE = 0x19060000;
  struct Try { const char* what; bool whole; void (*set)(); std::initializer_list<Corner> corners; uint32_t shape; };
  const std::initializer_list<Corner> strip{{-1, 1, 0, 1}, {-1, -1, 0, 1}, {1, 1, 0, 1}, {1, -1, 0, 1}}, large{{-1, 1, 0, 1}, {-1, -3, 0, 1}, {3, 1, 0, 1}}, half{{-1, 1, 0, 1}, {-1, -1, 0, 1}, {1, 1, 0, 1}},
      quad{{-1, 1, 0, 1}, {-1, -1, 0, 1}, {1, -1, 0, 1}, {1, 1, 0, 1}}, bow{{-1, 1, 0, 1}, {1, -1, 0, 1}, {-1, -1, 0, 1}, {1, 1, 0, 1}}, far{{-2, 2, 0, 2}, {-2, -2, 0, 2}, {2, 2, 0, 2}, {2, -2, 0, 2}},
      narrow{{-1, 1, 0, 1}, {-1, -1, 0, 1}, {.5f, 1, 0, 1}, {.5f, -1, 0, 1}}, behind{{-1, 1, 2, 1}, {-1, -1, 2, 1}, {1, 1, 2, 1}, {1, -1, 2, 1}};
  for (const auto& t : std::initializer_list<Try>{
           {"a strip", true, [] {}, strip, 6}, {"one large triangle", true, [] {}, large, 4}, {"a quad", true, [] {}, quad, 19}, {"a fan", true, [] {}, quad, 5}, {"a strip farther away", true, [] {}, far, 6},
           {"half of it", false, [] {}, half, 4}, {"two halves on the same side", false, [] {}, bow, 6}, {"not all columns", false, [] {}, narrow, 6}, {"behind the last depth", false, [] {}, behind, 6},
           {"behind it, but not cut there", true, [] { call("GX2SetRasterizerClipControl", {1, 0}); }, behind, 6},
           {"a small scissor", true, [] { call("GX2SetScissor", {0, 0, 4, SIDE}); }, strip, 6}, {"a scissor that starts later", false, [] { call("GX2SetScissor", {1, 0, SIDE - 1, SIDE}); }, strip, 6},
           {"one channel less", false, [] { call("GX2SetTargetChannelMasks", {7, 0, 0, 0, 0, 0, 0, 0}); }, strip, 6},
           {"blending", false, [] { call("GX2SetColorControl", {0xCC, 1, 0, 1}); call("GX2SetBlendControl", {0, 1, 1, 0, 0, 0, 0, 0}); }, strip, 6},
           {"an alpha test", false, [] { call("GX2SetAlphaTest", {1, 4}, {.5}); }, strip, 6}, {"a depth test", false, [] { depth_buffer(0x11); call("GX2SetDepthOnlyControl", {1, 0, 1}); }, strip, 6},
           {"a depth test that all pass", true, [] { depth_buffer(0x11); call("GX2SetDepthOnlyControl", {1, 1, 7}); }, strip, 6},
           {"the front that is not drawn", false, [] { call("GX2SetCullOnlyControl", {0, 1, 0}); }, strip, 6}, {"only the front", true, [] { call("GX2SetCullOnlyControl", {0, 0, 1}); }, strip, 6},
           {"a program that drops pixels", false, [] { code(64, 4, 8u << 26); code(65, 0, DONE | END | XYZW); code(68, 0 | 249u << 13 | 1u << 31, 45u << 7); set(PS + 0xA4, {40, PROG + 64 * 8, 0}); }, strip, 6}}) {
    Stage s; for (uint32_t i = 0; i < 0x1000; i += 4) wr32(PLACE + i, 0x0000FFFF);           // blue
    color_at(TEX, PLACE); call("GX2SetColorBuffer", {TEX, 0}); t.set();
    const uint64_t before = s.bridge.scan().covered();
    uint32_t at = VERTS; for (const auto& p : t.corners) { floats(at, {p.x, p.y, p.z, p.w, 1, 0, 0, 1}); at += 32; }
    call("GX2SetAttribBuffer", {0, 32 * 6, 32, VERTS}); call("GX2DrawEx", {t.shape, (uint32_t)t.corners.size(), 0, 1});
    check(!s.bridge.render_error() && (s.bridge.scan().covered() > before) == t.whole, std::string("covers a surface: ") + t.what + (s.bridge.render_error() ? std::string(", ") + s.bridge.render_error() : ""));
    std::vector<uint64_t> pixels;
    const uint32_t pitch = os::rd32(TEX + 60);
    bool ok = s.bridge.inspect(TEX, pixels);
    const bool narrow_scissor = std::string(t.what) == "a small scissor";                     // what is beyond comes from memory when somebody looks
    for (uint32_t i = 0; ok && t.whole && i < 64; ++i) ok = pixels[i / 8 * pitch + i % 8] == (narrow_scissor && i % 8 > 3 ? 0xFFFF0000 : 0xFF0000FF);
    check(ok, std::string("and nothing else is left: ") + t.what);
  }
  // What cannot be drawn leaves memory as it was
  { Stage s; s.bridge.keep_going(); for (uint32_t i = 0; i < 0x1000; i += 4) wr32(PLACE + i, 0x0000FFFF);
    color_at(SECOND, PLACE); call("GX2SetColorBuffer", {SECOND, 0}); sampling(IMAGE2); code(66, 13, XYZW << 9 | 3u << 28); textured_full(s); call("GX2SetColorBuffer", {COLOR, 0});
    s.expect(B, B, "a draw that is left out changes nothing", SECOND); check(s.bridge.scan().covered() == 1 && !s.bridge.left_out().empty(), "although it would have covered everything"); }
  // Four of eight columns, then the memory in another form. Nobody used the picture as one of four columns, so the others count
  for (const bool used : {false, true}) {
    Stage s; for (uint32_t i = 0; i < 0x1000; i += 4) wr32(PLACE + i, 0x0000FFFF);
    color_at(SECOND, PLACE, 0x1A, 1); const uint32_t pitch = os::rd32(SECOND + 60);
    call("GX2SetColorBuffer", {SECOND, 0}); call("GX2SetScissor", {0, 0, 4, SIDE}); s.full(RED); call("GX2SetScissor", {0, 0, SIDE, SIDE}); call("GX2SetColorBuffer", {COLOR, 0});
    if (used) { sampling(PLACE, 0x1A, 1); wr32(TEX + 4, 4); set(TEX + 0x74, {0, 1, 0, 1, 0x00010203}); call("GX2InitTextureRegs", {TEX}); call("GX2SetPixelTexture", {TEX, 0}); textured_full(s); s.expect(R, R, "a narrow picture used as one"); }
    sampling(PLACE + 0x100, 0x1A, 1, SIDE - 1); (void)pitch; textured_full(s);                 // one row further down: another picture for us
    s.expect(R, used ? 0 : B, used ? "what is beyond its size is no picture" : "what was not drawn is still what the game wrote"); }
  // Memory that is one picture after another, each covered by the next: only the last one is ever laid out
  if (const char* tiles = std::getenv("S4_TILES"); card && !(tiles && *tiles == '0')) {
    Stage s;
    for (uint32_t i = 0; i < 40; ++i) { color_at(TEX, PLACE, i % 2 ? 0x1A : 0x19, i % 3 ? 4 : 2); call("GX2SetColorBuffer", {TEX, 0}); s.full(i % 2 ? GREEN : RED); }
    s.expect(G, G, "the last of forty pictures in one place", TEX);
    check(s.bridge.scan().covered() == 40, "all of them were covered"); }
  for (uint32_t i = 0; i < 0x1000; i += 4) wr32(PLACE + i, 0);
}
void memory_in_other_forms() {
  const char* more = std::getenv("S4_SEEDS");                        // for a long search: S4_SEEDS=1000 draws 400 other scenes
  const uint32_t first = more ? uint32_t(std::atoi(more)) : 1, seeds = more ? 400 : 40;
  unsigned pictures = 0, refused = 0;
  for (uint32_t seed = first; seed < first + seeds; ++seed) {
    auto* const real = std::exchange(card, nullptr);
    const auto want = random_scene(seed, 60);
    card = real;
    for (const auto& w : want) { pictures += !w.pixels.empty(); if (w.pixels.empty()) { ++refused; if (refused < 4) std::fprintf(stderr, "  %s\n", w.what.c_str()); } }
    if (!card) continue;
    const auto got = random_scene(seed, 60);
    bool ok = got.size() == want.size();
    if (!ok) std::fprintf(stderr, "  %zu pictures instead of %zu, the last is %s\n", got.size(), want.size(), got.empty() ? "none" : got.back().what.c_str());
    for (size_t i = 0; ok && i < got.size(); ++i) if (got[i].what != want[i].what || got[i].pixels != want[i].pixels) {
      ok = false;
      size_t n = 0, wrong = 0;
      for (size_t k = got[i].pixels.size(); k--;) if (k < want[i].pixels.size() && got[i].pixels[k] != want[i].pixels[k]) { n = k; ++wrong; }
      std::fprintf(stderr, "  %s: %s, %zu of %zu pixels differ, the first is %zu: %llX instead of %llX\n", want[i].what.c_str(), got[i].what.c_str(), wrong, want[i].pixels.size(), n,
                   (unsigned long long)(got[i].pixels.empty() ? 0 : got[i].pixels[n]), (unsigned long long)(want[i].pixels.empty() ? 0 : want[i].pixels[n]));
    }
    check(ok, "memory in other forms, seed " + std::to_string(seed));
  }
  check((more || !refused) && pictures > seeds * 12, "enough pictures to compare: " + std::to_string(pictures) + ", and " + std::to_string(refused) + " that could not be read");
  for (uint32_t i = 0; i < REGION_BYTES; i += 4) wr32(REGION + i, 0);
}
void keep_going() {
  Stage s; s.bridge.keep_going();
  s.left(RED);
  call("GX2SetColorControl", {0x66, 0, 0, 1}); s.full(GREEN); s.full(GREEN);
  call("GX2SetColorControl", {0xCC, 0, 0, 1}); s.strip({{0, 1, 0, 1}, {0, -1, 0, 1}, {1, 1, 0, 1}, {1, -1, 0, 1}}, BLUE);
  s.expect(R, B, "what cannot be drawn is left out");
  const auto& out = s.bridge.left_out();
  check(out.size() == 1 && out.begin()->first == "unsupported logic operation" && out.begin()->second == 2, "and counted by name");
  call("GX2SetPixelUniformReg", {~0u, 4, VERTS});                    // a uniform the shader does not have
  s.expect(R, B, "a uniform without a place is no command");
}
// What headless --draw does with a frame, up to the file on disk.
driver::Pictures* listening = nullptr;
// Two frames are drawn, one is only looked at, and so on. The texel that the game changes meanwhile is there in the next picture.
void drawn_windows() {
  constexpr uint32_t PAPER = 0x19090000;
  constexpr unsigned rounds = 16;
  std::string why, windows = "0-1", wanted;
  for (unsigned r = 1; r <= rounds; ++r) { const auto first = std::to_string(r * 3); windows += "," + first + "-" + std::to_string(r * 3 + 1); wanted += (r > 1 ? "," : "") + first; }
  std::filesystem::remove_all("pictures");
  driver::Pictures p;
  p.windows.warm_up = 0;
  check(p.windows.read(windows, rounds * 3 + 2, why) && p.open(card ? "card" : "cpu", wanted, why) && !p.outside(), "windows " + why);
  listening = &p;
  const auto before = gfx::sink;
  gfx::sink = [](const uint32_t* w, size_t n) { listening->command(w, n); };
  unsigned old = 0;
  { Stage s;
    for (uint32_t i = 0; i < 64; ++i) wr32(PAPER + i * 4, ppc::swapped(R));
    sampling(PAPER, 0x1A, 2);
    for (uint64_t f = 0; f < rounds * 3 + 2; ++f) {
      p.drawing = p.windows.drawn(f);
      if (p.drawing) p.before(f);
      const uint32_t at = PAPER + uint32_t(f / 3 * 37 % 64) * 4;
      if (f % 3 == 2) { wr32(at, G); call("GX2Invalidate", {0x42, PAPER, 256}); }
      textured_full(s);
      call("GX2CopyColorBufferToScanBuffer", {COLOR, 1});
      const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)};
      p.command(swap, 1);
      if (p.drawing) p.after(f); else p.skipped();
      if (f % 3 || !f) continue;
      std::vector<uint8_t> file(54 + SIDE * SIDE * 4);
      if (FILE* in = std::fopen(("pictures/" + std::to_string(f) + "-tv.bmp").c_str(), "rb")) { if (std::fread(file.data(), 1, file.size(), in) != file.size()) file.assign(file.size(), 0); std::fclose(in); }
      unsigned green = 0;
      for (size_t i = 54; i < file.size(); i += 4) green += file[i + 1] == 255 && !file[i + 2];
      old += green != f / 3;                                         // one more in each round
    } }
  gfx::sink = before; listening = nullptr;
  check(!old && p.saved == rounds, "what changed while nothing was drawn is seen when drawing goes on: " + std::to_string(old) + " old pictures");
  check(std::all_of(p.windows.all.begin(), p.windows.all.end(), [](const auto& w) { return w.frames == 2; }), "each window counts its frames");
}
void picture_files() {
  namespace fs = std::filesystem;
  const fs::path back = fs::current_path(), folder = fs::temp_directory_path() / ("s4-pictures-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directory(folder); fs::current_path(folder);
  std::string why;
  { driver::Pictures wrong; check(!wrong.open("cpu", "5,x", why) && !wrong.open("cpu", "-1", why) && !wrong.open("window", "", why), "wrong arguments are refused"); }
  driver::Pictures p;
  check(p.open(card ? "card" : "cpu", "7,9", why), "opened " + why);
  check(!p.near_sample(4) && p.near_sample(5) && p.near_sample(7) &&
        p.near_sample(8) && p.near_sample(9) && !p.near_sample(10),
        "sampled rendering includes two preceding frames and stops after the last sample");
  listening = &p;
  const auto before = gfx::sink;
  gfx::sink = [](const uint32_t* w, size_t n) { listening->command(w, n); };
  { Stage s;
    s.left(RED); s.strip({{0, 1, 0, 1}, {0, -1, 0, 1}, {1, 1, 0, 1}, {1, 0, 0, 1}}, BLUE);
    call("GX2SetColorControl", {0x66, 0, 0, 1}); s.full(GREEN);
    call("GX2CopyColorBufferToScanBuffer", {COLOR, 1});
    const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)};
    p.command(swap, 1); }
  gfx::sink = before; listening = nullptr;
  p.after(6); p.after(7);
  check(p.saved == 1 && !p.unwritten && fs::exists("pictures/7-tv.bmp") && !fs::exists("pictures/7-gamepad.bmp") && !fs::exists("pictures/6-tv.bmp"), "only the frame asked for, and only the screen that shows something");
  std::vector<uint8_t> file(54 + SIDE * SIDE * 4 + 1);
  FILE* f = std::fopen("pictures/7-tv.bmp", "rb");
  const size_t got = f ? std::fread(file.data(), 1, file.size(), f) : 0;
  if (f) std::fclose(f);
  auto word = [&](size_t at) { return file[at] | file[at + 1] << 8 | file[at + 2] << 16 | (uint32_t)file[at + 3] << 24; };
  auto pixel = [&](uint32_t x, uint32_t y) { return word(54 + (y * SIDE + x) * 4) & 0xFFFFFF; };   // rows start at the top
  check(got == file.size() - 1 && file[0] == 'B' && file[1] == 'M' && word(2) == got && word(10) == 54 && word(18) == SIDE && int(word(22)) == -int(SIDE) && word(26) == 0x200001, "a picture other programs can open");
  check(pixel(0, 0) == 0xFF0000 && pixel(0, SIDE - 1) == 0xFF0000 && pixel(SIDE - 1, 0) == 0xFF && !pixel(SIDE - 1, SIDE - 1), "red on the left, blue at the top right, black under it");
  check(p.drawn() == 2 && p.left_out() == 1, "two draws done and one left out");
  fs::remove_all("pictures"); fs::create_directory("pictures/"); fs::create_directory("pictures/9-tv.bmp");
  p.after(9);
  check(p.saved == 1 && p.unwritten == 1, "a file that cannot be written is noticed");
  drawn_windows();
  fs::current_path(back); fs::remove_all(folder);
}
// The picture on its way to a window. Here nobody sees it, but the card goes through every step.
// What the driver compiled goes into a file and comes back in another run.
void compiled_programs() {
  if (!card) return;
  std::string why;
  std::vector<uint8_t> kept;
  gfx::Card* const other = card;
  for (int run = 0; run < 7; ++run) {
    std::unique_ptr<gfx::Card> mine(gfx::open_vulkan(why, true));
    auto bytes = kept;
    if (run == 2) bytes[bytes.size() / 2] ^= 1;                      // damaged, cut off, too short, or from another card
    if (run == 3) bytes.resize(bytes.size() - 1);
    if (run == 4) bytes.resize(9);
    if (run == 6) { bytes.resize(bytes.size() + 8); const uint64_t n = bytes.size() - 24; std::memcpy(&bytes[8], &n, 8); }      // the sum is the old one
    const bool taken = run && mine->use_compiled(bytes.data(), bytes.size());
    check(taken == (run == 1 || run == 5), "compiled programs are taken over only when they are whole, " + std::to_string(run));
    card = mine.get();
    { Stage s; s.left(RED); s.expect(R, K, "drawn with programs from before, " + std::to_string(run)); check(!mine->use_compiled(kept.data(), kept.size()), "not after the first draw"); }
    if (kept = mine->compiled(); true) check(kept.size() >= 56, "there is something to keep, " + std::to_string(kept.size()));
    card = other;
  }
}
void in_a_window() {
  if (!card) return;
  constexpr int LOST_PICTURE = -1000001004, FITS_BADLY = 1000001003, TOO_LATE = 2, LOST_WINDOW = -1000000000;   // VkResult
  std::string why;
  std::unique_ptr<gfx::Card> shown(gfx::open_vulkan(why, true, true));
  if (!shown) { std::printf("no window on this card: %s\n", why.c_str()); return; }
#ifndef _WIN32
  gfx::Card* const other = card;
  card = shown.get();
  check(!shown->present(1, 1), "nothing to show without a window");
  check(shown->presents().report().find("not measured") != std::string::npos, "no numbers without a window");
  check(shown->window(nullptr, nullptr, 640, 480), std::string("a window: ") + shown->fault());
  check(!shown->window(nullptr, nullptr, 640, 480), "one window at a time");
  { Stage s;
    for (int i = 0; i < 9; ++i) {                                    // more than the card has pictures and batches
      s.left(i % 2 ? RED : GREEN); call("GX2CopyColorBufferToScanBuffer", {COLOR, 1});
      const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)};
      s.bridge.submit(swap, 1);
      const uint64_t id = s.bridge.scan().on_card(1);
      check(id && shown->present(id, 10 + i), std::string("picture ") + std::to_string(i) + " in the window: " + shown->fault());
      if (i == 4) check(shown->resize(320, 700), "the window changes its size");
    }
    using Log = gfx::PresentLog;
    const auto& log = shown->presents();
    check(log.shown() == 9 && log.last() == 18 && !log.skipped(), "nine pictures shown");
    const uint64_t id = s.bridge.scan().on_card(1);
    auto next = [&](uint64_t number, bool good, Log::Outcome o, uint64_t times, const char* what) {
      check(shown->present(id, number) == good && log.count(o) == times, std::string(what) + ": " + log.report());
    };
    next(18, true, Log::Again, 1, "the same picture again is not a new one");
    next(12, true, Log::Backwards, 1, "an older picture is not shown");
    shown->pretend(LOST_PICTURE, 0); next(19, true, Log::Out_of_date, 1, "lost before it was drawn, because the window changed");
    shown->pretend(0, LOST_PICTURE); next(20, true, Log::Out_of_date, 2, "lost when it was handed over");
    shown->pretend(TOO_LATE, 0); next(21, true, Log::Busy, 1, "no room for it in time");
    shown->pretend(0, FITS_BADLY); next(22, true, Log::Shown, 10, "shown, although the window would like others");
    check(log.skipped() == 3, "three lost ones in between");
    check(shown->resize(0, 0), "minimized"); next(23, true, Log::Hidden, 1, "nothing shown while hidden"); next(24, true, Log::Hidden, 2, "still hidden");
    check(shown->resize(500, 400), "back again"); next(25, true, Log::Shown, 11, "shown again");
    shown->pretend(0, LOST_WINDOW); next(26, false, Log::Failed, 1, "a window that is gone is a failure");
    check(shown->presented() == log.shown() + 1 && shown->present(id) && log.count(Log::Backwards) == 2, "the host may leave the counting to the card, but not mix both");
    shown->close_window(); check(!shown->present(id, 27), "closed");
    check(shown->window(nullptr, nullptr, 200, 200), std::string("a new window for the same card: ") + shown->fault());
    next(28, true, Log::Shown, 12, "and pictures in it");
    s.full(BLUE); check(!s.bridge.render_error(), "drawing goes on");
    check(!shown->card_times().empty() && shown->spent().waited >= 0, "the card's own times");
    s.left(GREEN); call("GX2CopyColorBufferToScanBuffer", {COLOR, 1}); { const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)}; s.bridge.submit(swap, 1); }
    const auto* p = s.bridge.presented(1);
    check(p && same(p->rgba[0], G) && same(p->rgba[7], B), "and the last one can still be read here"); }
  card = other;
#endif
}
// A long match in small: play, a pause much longer than anything unused is kept, play again, a black transition, new pictures
// for the next match. Every screen is looked at the way tools/card_check.py does on the real game.
void a_long_match() {
  Stage s;
  constexpr uint32_t FROZEN = 0x19060000, PAPER = 0x19070000, LAST_FRAME = 2400;
  const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)};
  std::map<uint64_t, gfx::Look> looks;
  auto take = [&](bool all) { if (card) for (const auto& l : card->watched(all)) { check(!looks.count(l.tag), "one look at each screen"); looks[l.tag] = l; } };
  for (uint32_t f = 0; f < LAST_FRAME; ++f) {
    const bool paused = f >= 600 && f < 1400, black = f >= 2000 && f < 2030, moving = !paused && !black;
    const Color hero = f % 2 ? RED : GREEN;
    uint32_t shown = COLOR;
    if (moving) {                                                    // into a surface of its own, with a texture that changes now and then
      if (f % 50 == 0) { for (uint32_t i = 0; i < 64; ++i) wr32(PAPER + f / 50 * 0x1000 + i * 4, ppc::swapped(0xFFFF0000u + f)); call("GX2Invalidate", {0x42, PAPER + f / 50 * 0x1000, 256}); }
      color_at(TEX, FROZEN); call("GX2SetColorBuffer", {TEX, 0}); Stage::plain(); s.full(BLUE); s.left(hero);
      call("GX2SetColorBuffer", {COLOR, 0}); sampling(PAPER + f / 50 * 0x1000); textured_full(s);
    }
    if (!black) { call("GX2SetColorBuffer", {COLOR, 0}); sampling(FROZEN); textured_full(s); }   // the pause shows the last picture
    else call("GX2ClearColor", {COLOR}, {0, 0, 0, 1});
    if (paused && f % 100 >= 50) shown = SECOND, call("GX2CopySurface", {COLOR, 0, 0, SECOND, 0, 0});
    call("GX2CopyColorBufferToScanBuffer", {shown, 1});
    s.bridge.submit(swap, 1);
    if (s.bridge.render_error()) { check(false, "frame " + std::to_string(f) + " of a long match: " + s.bridge.render_error()); return; }
    if (card) { const uint64_t id = s.bridge.scan().on_card(1); check(id && card->watch(id, f), "a look at frame " + std::to_string(f)); }
    else if (const auto* p = s.bridge.presented(1)) looks[f] = gfx::Look::of(f, p->rgba.data(), p->rgba.size());
    take(false);
    if (f == 599 || f == 650 || f == 1399 || f == 1401 || f == LAST_FRAME - 1) {
      const auto* p = s.bridge.presented(1);
      const uint32_t left = (paused ? 599 : f) % 2 ? R : G;
      check(p && same(p->rgba[0], left) && same(p->rgba[7], B), "the picture of frame " + std::to_string(f));
    }
  }
  take(true);
  check(looks.size() == LAST_FRAME, "every screen was looked at: " + std::to_string(looks.size()));
  unsigned wrong = 0, moved = 0;
  for (const auto& [f, l] : looks) { wrong += l.dark() != (f >= 2000 && f < 2030); if (f > 600 && f < 1400) moved += l.sum != looks[600].sum; }
  check(!wrong, "the black screens are the transition, and none of the pause: " + std::to_string(wrong) + " wrong");
  check(!moved, "the picture stands still during the pause: " + std::to_string(moved) + " differ");
  if (card) check(card->texture_bytes() <= 20 * 256, "pictures nobody uses leave the card: " + std::to_string(card->texture_bytes()) + " bytes left");
}
// What run_watch.h writes down about the frames of a run, and side_by_side.h about two ways of drawing.
void accounts() {
  const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)};
  using Watch = driver::RunWatch;
  { Stage s; Watch watch;
    uint64_t f = 0;
    auto tv = [] { call("GX2CopyColorBufferToScanBuffer", {COLOR, 1}); };
    auto pad = [] { call("GX2CopyColorBufferToScanBuffer", {COLOR, 4}); };
    auto end = [&] { watch.after(f++, s.bridge, card, {}); };
    s.full(RED); tv(); pad(); s.bridge.submit(swap, 1); end();        // 0: both
    const auto* tv_source = s.bridge.surfaces().screen_source(1);
    const auto* pad_source = s.bridge.surfaces().screen_source(4);
    check(tv_source && pad_source && tv_source->base() == IMAGE && *tv_source == *pad_source,
          "both screen sources survive readback");
    check(!s.bridge.surfaces().screen_source(2), "unknown screen has no source");
    end();                                                            // 1: the game shows nothing new
    tv(); s.bridge.submit(swap, 1); end();                            // 2: the same picture, and only for the TV
    check(s.bridge.surfaces().screen_source(1) && !s.bridge.surfaces().screen_source(4),
          "a TV-only swap drops the previous GamePad source");
    s.full(GREEN); tv(); s.bridge.submit(swap, 1); s.full(BLUE); tv(); pad(); s.bridge.submit(swap, 1); end();   // 3: two, one is lost
    s.bridge.submit(swap, 1); end();                                  // 4: a swap without a picture
    s.full({0, 0, 0, 1}); tv(); pad(); s.bridge.submit(swap, 1); end();                                         // 5: black
    const auto times = std::filesystem::temp_directory_path() / ("s4-times-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    watch.report(card, nullptr, times.string().c_str());
    unsigned rows = 0;
    if (FILE* t = std::fopen(times.string().c_str(), "rb")) {
      char line[128] = "";
      bool good = std::fgets(line, sizeof line, t) && !std::strcmp(line, "frame ms game drawing waiting\n");
      for (unsigned long long n; std::fgets(line, sizeof line, t); ++rows) { double v[4]; good = good && std::sscanf(line, "%llu %lf %lf %lf %lf", &n, v, v + 1, v + 2, v + 3) == 5 && n == rows + 1 && v[0] > 0 && v[0] < 1e5; }
      check(good, "each frame has its own times, the first one none"); std::fclose(t);
    }
    std::filesystem::remove(times);
    watch.skipped(); watch.report(card, nullptr, times.string().c_str());
    check(rows == 5 && !std::filesystem::exists(times), "no times when frames were left out: " + std::to_string(rows));
    const auto& r = watch.rows();
    auto is = [&](uint64_t n, unsigned swaps, Watch::State a, Watch::State b) { return r.at(n).swaps == swaps && r.at(n).screen[0].state == a && r.at(n).screen[1].state == b; };
    check(r.size() == 6 && is(0, 1, Watch::New, Watch::New) && is(1, 0, Watch::Old, Watch::Old) && is(2, 1, Watch::New, Watch::Empty) &&
          is(3, 2, Watch::New, Watch::New) && is(4, 1, Watch::Empty, Watch::Empty) && is(5, 1, Watch::New, Watch::New), "what each screen got in each frame");
    check(r.at(0).screen[0].look.sum == r.at(2).screen[0].look.sum && r.at(0).screen[0].look.sum != r.at(3).screen[0].look.sum && r.at(3).screen[0].look.sum == r.at(3).screen[1].look.sum, "the same picture is known again");
    check(!r.at(3).screen[0].look.dark() && r.at(5).screen[0].look.dark() && r.at(5).screen[1].look.dark(), "and a black one"); }
  // A queued TV/GamePad pair alone cannot satisfy a missing swap. Keep
  // the pair pending across two held frames, then consume it exactly once.
  { Stage s; Watch watch;
    auto queue = [&] {
      call("GX2CopyColorBufferToScanBuffer", {COLOR, 1});
      call("GX2CopyColorBufferToScanBuffer", {COLOR, 4});
    };
    s.full(RED); queue(); s.bridge.submit(swap, 1);
    watch.after(0, s.bridge, card, {});
    s.full(BLUE); queue();
    watch.after(1, s.bridge, card, {});
    watch.after(2, s.bridge, card, {});
    s.bridge.submit(swap, 1);
    watch.after(3, s.bridge, card, {});
    // The card returns screen signatures asynchronously. Drain the
    // outstanding reads before inspecting the last pair.
    watch.report(card, nullptr);
    const auto& rows = watch.rows();
    for (unsigned frame : {1u, 2u})
      check(rows.at(frame).swaps == 0 && rows.at(frame).screen[0].state == Watch::Old &&
            rows.at(frame).screen[1].state == Watch::Old, "pending copies without a swap stay old on both displays");
    check(rows.at(3).swaps == 1, "only one swap after a two-frame hold");
    for (unsigned display : {0u, 1u})
      check(rows.at(3).screen[display].state == Watch::New &&
            rows.at(3).screen[display].look.sum != rows.at(0).screen[display].look.sum,
            "the queued replacement reaches each display after the hold"); }
  gfx::DrawBridge other;                                              // the CPU, next to whatever this test runs on
  { Stage s; driver::SideBySide sides(s.bridge, other, "one", "the other");
    color_at(COLOR, IMAGE); call("GX2ClearColor", {COLOR}, {0, 0, 0, 1});
    call("GX2SetColorBuffer", {COLOR, 0}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, SIDE, SIDE}); call("GX2SetColorControl", {0xCC, 0, 0, 1});
    call("GX2SetTargetChannelMasks", {15, 0, 0, 0, 0, 0, 0, 0}); call("GX2SetVertexShader", {VS}); call("GX2SetPixelShader", {PS}); call("GX2SetFetchShader", {FETCH}); call("GX2SetAttribBuffer", {0, 32 * 6, 32, VERTS});
    sides.begin(7, true);
    s.full(RED); s.left(GREEN);
    call("GX2SetColorBuffer", {SECOND, 0}); sampling(IMAGE); textured_full(s); Stage::plain();
    check(sides.compared == 3 && !sides.found, "the same draws give the same pictures: " + sides.first);
    const uint32_t kill[] = {gfx::head(gfx::ALPHA_TEST, 2), 8, 0};    // only the other one lets nothing through
    other.submit(kill, 3);
    s.left(BLUE);
    check(sides.found == 1 && sides.first.find("target 0 at 19010000") == 0 && sides.first.find("50.00% of it differs") != std::string::npos, "the first draw that does not: " + sides.first);
    check(sides.first.find("RGBA counts 0/32/32/0") != std::string::npos &&
          sides.first.find("worst at (0, 0) raw") != std::string::npos, "green versus blue channel diagnostics: " + sides.first);
    s.full(RED);
    check(sides.found == 1, "one for each frame");
    sides.begin(8, true); call("GX2SetColorBuffer", {COLOR, 0}); sampling(IMAGE2); textured_full(s); Stage::plain();
    check(sides.found == 2, "a difference that comes from a texture"); }
}
// The numbers of presentation.h with made-up times.
void presentation() {
  using Log = gfx::PresentLog;
  Log log;
  const auto zero = Log::Clock::time_point{} + std::chrono::hours(1);
  {
    Log accepted;
    accepted.add(0, Log::Shown, zero);
    check(!accepted.accepted_hz(), "one accepted picture has no rate");
    accepted.add(0, Log::Again, zero + std::chrono::milliseconds(1));
    accepted.add(1, Log::Busy, zero + std::chrono::milliseconds(2));
    accepted.add(2, Log::Shown, zero + std::chrono::milliseconds(5));
    accepted.add(3, Log::Shown, zero + std::chrono::milliseconds(20));
    check(accepted.accepted_hz() == 100 && accepted.report().find("100.000 Hz across 2 intervals") != std::string::npos,
          "rate uses elapsed time, excluding repeats, skips and retries");
    accepted.add(3, Log::Shown, zero + std::chrono::milliseconds(30));
    check(!accepted.accepted_hz() && accepted.skipped() == 1, "duplicate picture misclassified as shown invalidates rate");
    Log reversed;
    reversed.add(1, Log::Shown, zero);
    reversed.add(2, Log::Shown, zero - std::chrono::milliseconds(1));
    reversed.add(3, Log::Shown, zero + std::chrono::milliseconds(3));
    check(!reversed.accepted_hz(), "reversed timestamps invalidate the entire rate");
  }
  double now = 0;
  auto at = [&](double ms) { now += ms; return zero + std::chrono::duration_cast<Log::Clock::duration>(std::chrono::duration<double, std::milli>(now)); };
  uint64_t n = 1;
  log.add(n++, Log::Shown, at(0), 1, .1);
  for (int i = 0; i < 100; ++i) log.add(n++, Log::Shown, at(Log::tick), 1, .1);
  check(log.shown() == 101 && !log.missed() && !log.skipped() && std::abs(log.apart().p99 - Log::tick) < .01, "an even run");
  log.add(n++, Log::Shown, at(2 * Log::tick)); log.add(n++, Log::Shown, at(3 * Log::tick)); log.add(n++, Log::Shown, at(Log::tick));
  check(log.missed() == 3 && log.longest_streak() == 2, "two late ones in a row, three ticks without a picture");
  log.add(n++, Log::Out_of_date, {}); log.add(n++, Log::Busy, {}); log.add(n++, Log::Shown, at(3 * Log::tick));
  check(log.shown() == 105 && log.skipped() == 2 && log.missed() == 5 && log.longest_streak() == 2, "lost pictures are not shown ones");
  log.add(n - 1, Log::Again, at(1)); log.add(3, Log::Backwards, {});
  check(log.shown() == 105 && log.last() == n - 1 && log.count(Log::Again) == 1 && log.count(Log::Backwards) == 1, "nor is the same one again");
  std::vector<float> v; for (int i = 100; i; --i) v.push_back(float(i));
  const auto s = gfx::Spread::of(v);
  check(s.p50 == 50 && s.p95 == 95 && s.p99 == 99 && s.max == 100 && gfx::Spread::of({}).text() == "not measured", "percentiles");
}
// A small game that goes back seven frames when an input was guessed wrong, the way online play does. The pictures after
// that must be the ones of a run that never guessed wrong.
struct SmallGame {
  static constexpr uint32_t WRITER = BASE + 0x1000, STREAM_INFO = BASE + 0x1200, OUT = 0x19080000, PAPER = 0x19090000, SCENE = 0x190A0000, KEPT = BASE + 0x1700, LAST_FRAME = 90;
  enum { Dim = 1, Paper = 2, Paused = 4 };                           // the input
  Stage s;
  inline static Stage* follower = nullptr;
  static uint32_t input(uint32_t n) { return (n / 9 % 2 ? Dim : 0) | (n / 13 % 2 ? Paper : 0) | (n >= 45 && n < 70 ? Paused : 0); }
  SmallGame() {
    for (uint32_t i = 0; i < 0x134; i += 4) wr32(WRITER + i, os::rd32(VS + i));
    set(WRITER + 0xD0, {32, PROG + 384 * 8, 0}); set(WRITER + 0x110, {1, 32, 0, 0, 0});
    code(384, 0, 19u << 23); code(385, 1u << 15 | 3u << 30, 32u << 23 | 1u << 17 | 15u << 12 | 7); code(386, 60 | 1u << 13 | 1u << 15, DONE | END | XYZW);
    wr32(KEPT, 0); wr32(KEPT + 4, 0); wr32(KEPT + 8, 0); paper(0); call("GX2Invalidate", {0x42, PAPER, 256});
  }
  void paper(uint32_t which) { for (uint32_t i = 0; i < 64; ++i) wr32(PAPER + i * 4, ppc::swapped(which ? 0xFFFF0000u : 0xFF0000FFu)); }
  // Draws into a scene of its own, then shows it. Some state is only set when it changes. Characters are bent one frame
  // ahead, each time a bit further on in the same buffer. A pause shows the last scene without drawing it again.
  void frame(uint32_t n, uint32_t pad) {
    if ((pad & Dim) != os::rd32(KEPT)) { wr32(KEPT, pad & Dim); call("GX2SetTargetChannelMasks", {pad & Dim ? 9u : 15u, 0, 0, 0, 0, 0, 0, 0}); }
    if ((pad & Paper) != os::rd32(KEPT + 4)) { wr32(KEPT + 4, pad & Paper); paper(pad & Paper); call("GX2Invalidate", {0x42, PAPER, 256}); }
    if (!(pad & Paused)) {
      const uint32_t count = os::rd32(KEPT + 8);                     // of the frames that were played
      wr32(KEPT + 8, count + 1);
      const float edge = float((count + (pad & Dim)) % 4) / 2 - 1;   // this frame's character, for the next one
      uint32_t at = VERTS;
      for (const auto& [x, y] : std::initializer_list<std::pair<float, float>>{{edge, 1}, {edge, -1}, {edge + .5f, 1}, {edge + .5f, -1}}) { floats(at, {x, y, 0, 1, 1, 1, float(count % 3) / 2, 1}); at += 32; }
      call("GX2SetVertexShader", {WRITER}); call("GX2SetFetchShader", {FETCH}); call("GX2SetAttribBuffer", {0, 128, 32, VERTS});
      if (count % 16 == 0) { set(STREAM_INFO, {128 * 16, OUT, 32, 0, 0, 0, 0, BASE + 0x1300}); call("GX2SetStreamOutBuffer", {0, STREAM_INFO}); call("GX2SetStreamOutContext", {0, STREAM_INFO, 1}); }
      call("GX2SetStreamOutEnable", {1}); call("GX2SetRasterizerClipControl", {0, 1});
      call("GX2DrawEx", {1, 4, 0, 1});
      call("GX2SetStreamOutEnable", {0}); call("GX2SetRasterizerClipControl", {1, 1}); call("GX2SetVertexShader", {VS});
      color_at(SECOND, SCENE); call("GX2ClearColor", {SECOND}, {0, 0, 0, 1}); call("GX2SetColorBuffer", {SECOND, 0});
      sampling(PAPER); textured_full(s); Stage::plain();
      if (count) { call("GX2SetFetchShader", {FETCH + 0x40}); call("GX2SetAttribBuffer", {0, 128, 32, OUT + (count - 1) % 16 * 128}); call("GX2DrawEx", {6, 4, 0, 1}); }
      call("GX2SetFetchShader", {FETCH}); call("GX2SetAttribBuffer", {0, 32 * 6, 32, VERTS});
    }
    call("GX2SetColorBuffer", {COLOR, 0}); call("GX2ClearColor", {COLOR}, {0, 0, 0, 1}); sampling(SCENE); textured_full(s);
    call("GX2CopyColorBufferToScanBuffer", {COLOR, 1});
    const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)};
    gfx::sink(swap, 1);
  }
  std::vector<uint32_t> picture() { const auto* p = s.bridge.presented(1); return p ? p->rgba : std::vector<uint32_t>{}; }
};
void going_back() {
  constexpr uint32_t LAST = SmallGame::LAST_FRAME;
  std::vector<std::vector<uint32_t>> straight;
  { SmallGame g; for (uint32_t n = 0; n < LAST; ++n) { g.frame(n, SmallGame::input(n)); straight.push_back(g.picture()); }
    check(!g.s.bridge.render_error() && !g.s.bridge.scan().carried(), std::string("a straight run: ") + (g.s.bridge.render_error() ? g.s.bridge.render_error() : "")); }
  unsigned kinds = 0; for (uint32_t n = 1; n < LAST; ++n) kinds += straight[n] != straight[n - 1];
  check(kinds > 30, "whose pictures move: " + std::to_string(kinds));
  // wrong: what was guessed instead. phase: which frames the guesses begin in. A careful host looks whether an outdated
  // picture was used and then goes back once more, one frame further, and draws everything.
  enum Host { Careful, Careless, Silent };                            // Silent: does not tell the bridge anything
  struct Result { uint32_t bad = 0, first = 0, again = 0; uint64_t carried = 0; std::string error; };
  auto corrected = [&](auto wrong, uint32_t phase, Host host) {
    SmallGame g;
    auto& bridge = g.s.bridge;
    state::forget();
    std::array<gfx::DrawBridge::Moment, 8> moments;
    Result r;
    auto start = [&](uint32_t n) { state::save(n); moments[n % 8] = bridge.moment(); };
    auto back = [&](uint32_t n) { check(state::load(n), "the game goes back"); if (host != Silent) bridge.back_to(moments[n % 8]); };
    for (uint32_t n = 0; n < LAST; ++n) {
      if (n >= 5 && n + 7 < LAST && n % 9 == phase) {
        for (uint32_t k = 0; k < 7; ++k) { start(n + k); g.frame(n + k, wrong(n + k)); }
        back(n);
        SmallGame::follower = &g.s;
        const auto drawing = gfx::sink;
        const uint64_t before = bridge.scan().carried();
        if (host != Silent) gfx::sink = [](const uint32_t* w, size_t c) { SmallGame::follower->bridge.follow(w, c); };
        else gfx::sink = [](const uint32_t*, size_t) {};
        const uint32_t from = n;
        for (uint32_t k = 0; k < 6; ++k, ++n) { start(n); g.frame(n, SmallGame::input(n)); }
        gfx::sink = drawing;
        start(n); g.frame(n, SmallGame::input(n));
        if (host == Careful && bridge.scan().carried() != before) {
          ++r.again;
          back(from - 1);
          for (uint32_t k = from - 1; k <= n; ++k) { start(k); g.frame(k, SmallGame::input(k)); }
        }
      } else { start(n); g.frame(n, SmallGame::input(n)); }
      const auto p = g.picture();
      if (p.size() != straight[n].size() || !std::equal(p.begin(), p.end(), straight[n].begin(), same)) { if (!r.bad++) r.first = n; }
    }
    r.carried = bridge.scan().carried();
    if (bridge.render_error()) r.error = bridge.render_error();
    state::forget();
    return r;
  };
  auto buttons = [](uint32_t n) { return SmallGame::input(n) ^ (SmallGame::Dim | SmallGame::Paper); };
  auto no_pause = [](uint32_t n) { return SmallGame::input(n) & ~SmallGame::Paused; };
  auto pause = [](uint32_t n) { return SmallGame::input(n) | SmallGame::Paused; };
  auto all = [](uint32_t n) { return SmallGame::input(n) ^ 7; };
  uint32_t again = 0, silent = 0, careless = 0;
  for (uint32_t phase = 0; phase < 9; ++phase) {
    unsigned which = 0;
    auto good = [&](auto wrong) {
      const auto r = corrected(wrong, phase, Careful);
      again += r.again; ++which;
      check(!r.bad && r.error.empty(), "guess " + std::to_string(which) + " from " + std::to_string(phase) + ": every picture is the one of a straight run. " + std::to_string(r.bad) + " differ, first " + std::to_string(r.first) + " " + r.error);
    };
    good(buttons); good(no_pause); good(pause); good(all);
    const auto r = corrected(no_pause, phase, Careless);
    careless += r.bad; if (r.bad) check(r.carried > 0, "an outdated picture is counted when it is used");
    silent += corrected(buttons, phase, Silent).bad || !corrected(buttons, phase, Silent).error.empty();
  }
  check(again && again < 40, "only a pause needs to go back twice: " + std::to_string(again) + " times in 36 runs");
  check(careless, "and it does need it");
  check(silent == 9, "without telling the bridge the pictures are wrong");
}
gfx::DrawBridge* learner = nullptr;
void starting_state() {
  { Stage s; call("GX2SetDefaultState");
    call("GX2SetColorBuffer", {COLOR, 0}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, SIDE, SIDE});
    call("GX2SetVertexShader", {VS}); call("GX2SetPixelShader", {PS}); call("GX2SetFetchShader", {FETCH});
    call("GX2SetAttribBuffer", {0, 32 * 6, 32, VERTS});
    depth_buffer(0x11); s.left(RED, .25f); s.full(GREEN, .5f);       // starts with depth test and write on, less
    s.expect(R, G, "the console's starting state tests depth"); }
  { Stage s; call("GX2SetContextState", {BASE + 0x4000});
    call("GX2SetColorBuffer", {COLOR, 0}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, SIDE, SIDE});
    call("GX2SetColorControl", {0xCC, 0, 0, 1}); call("GX2SetTargetChannelMasks", {15, 0, 0, 0, 0, 0, 0, 0});
    call("GX2SetVertexShader", {VS}); call("GX2SetPixelShader", {PS}); call("GX2SetFetchShader", {FETCH});
    call("GX2SetAttribBuffer", {0, 32 * 6, 32, VERTS});
    s.full(RED); s.refused("state left from another context"); }
  { Stage s; const auto drawn = s.bridge.draws();                    // some frames are not drawn, but their state counts for the next one
    const auto before = std::exchange(gfx::sink, [](const uint32_t* w, size_t n) { learner->learn(w, n); });
    learner = &s.bridge;
    call("GX2SetContextState", {BASE + 0x4000}); call("GX2SetDefaultState", {}); call("GX2ClearColor", {COLOR}, {0, 1, 0, 1}); call("GX2SetColorBuffer", {SECOND, 0}); s.full(GREEN);
    gfx::sink = before;
    call("GX2SetColorBuffer", {COLOR, 0}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, SIDE, SIDE});
    call("GX2SetVertexShader", {VS}); call("GX2SetPixelShader", {PS}); call("GX2SetFetchShader", {FETCH}); call("GX2SetAttribBuffer", {0, 32 * 6, 32, VERTS});
    call("GX2SetDepthOnlyControl", {0, 0, 7}); s.left(RED);
    s.expect(R, K, "frames that were only looked at leave their state and no picture"); check(s.bridge.draws() == drawn + 1, "and count no draws"); }
}
// Each context keeps its own state, also what only one of them ever set.
void contexts() {
  constexpr uint32_t ONE = BASE + 0x8000, TWO = BASE + 0x18000, THREE = BASE + 0x28000;
  auto bound = [](uint32_t target) {
    call("GX2SetColorBuffer", {target, 0}); call("GX2SetViewportReg", {VIEW}); call("GX2SetScissor", {0, 0, SIDE, SIDE});
    call("GX2SetVertexShader", {VS}); call("GX2SetPixelShader", {PS}); call("GX2SetFetchShader", {FETCH}); call("GX2SetAttribBuffer", {0, 32 * 6, 32, VERTS});
    call("GX2SetDepthOnlyControl", {0, 0, 7});
  };
  auto into = [](uint32_t context) { call("GX2SetContextState", {context}); };
  auto two = [&] {                                                   // one draws red parts only and the left half, two everything and anywhere
    call("GX2SetupContextStateEx", {ONE, 1}); bound(COLOR); call("GX2SetTargetChannelMasks", {1, 0, 0, 0, 0, 0, 0, 0}); call("GX2SetScissor", {0, 0, SIDE / 2, SIDE});
    call("GX2SetupContextStateEx", {TWO, 1}); call("GX2ClearColor", {SECOND}, {0, 0, 0, 1}); bound(SECOND);
  };
  { Stage s; two();
    s.full(GREEN); into(ONE); s.full({1, 1, 1, 1}); into(TWO); s.left(BLUE); into(ONE);
    s.expect(R, K, "a context is as it was left"); s.expect(B, G, "and so is the other one", SECOND); }
  for (unsigned missing = 0; missing < 12; ++missing) {              // in one never seen before, nothing that counts may be left to chance
    Stage s; two(); into(THREE); call("GX2SetColorBuffer", {COLOR, 0});
    call("GX2SetVertexShader", {VS}); call("GX2SetPixelShader", {PS}); call("GX2SetFetchShader", {FETCH}); call("GX2SetAttribBuffer", {0, 32 * 6, 32, VERTS});
    unsigned k = 0; auto unless = [&](const char* name, std::initializer_list<uint32_t> a) { if (++k != missing) call(name, a); };
    unless("GX2SetViewportReg", {VIEW}); unless("GX2SetScissor", {0, 0, SIDE, SIDE}); unless("GX2SetDepthOnlyControl", {0, 0, 7}); unless("GX2SetTargetChannelMasks", {15, 0, 0, 0, 0, 0, 0, 0});
    unless("GX2SetColorControl", {0xCC, missing != 11, 0, 1}); if (missing == 11) ++k; else unless("GX2SetBlendControl", {0, 1, 0, 0, 1, 1, 0, 0}); unless("GX2SetRasterizerClipControl", {1, 1});
    if (++k != missing) call("GX2SetAlphaTest", {0, 1}, {0}); unless("GX2SetAlphaToMask", {0, 0}); unless("GX2SetPolygonControl", {0, 0, 0, 0, 2, 2, 0, 0, 0});
    s.full(GREEN);
    if (missing % 11) s.refused("state left from another context");
    else s.expect(G, G, missing ? "without blending its factors do not count" : "a context can be filled in by hand");
  }
  { Stage s; two(); into(ONE); into(0); s.full({1, 1, 1, 1}); s.expect(R, K, "without a context the state stays"); }
  { Stage s; two(); into(ONE); into(0); call("GX2SetTargetChannelMasks", {15, 0, 0, 0, 0, 0, 0, 0}); into(ONE);
    s.full({1, 1, 1, 1}); s.expect(R, K, "and what changes then is not written down"); }
  { Stage s; two(); call("GX2SetupContextStateEx", {ONE, 1}); bound(COLOR); s.full({1, 1, 1, 1});
    s.expect(0xFFFFFFFF, 0xFFFFFFFF, "a context set up again starts over"); }
  { Stage s; two(); const auto before = s.bridge.moment();           // going back also gives back what is in the other contexts
    into(ONE); call("GX2SetTargetChannelMasks", {15, 0, 0, 0, 0, 0, 0, 0}); into(TWO);
    s.bridge.back_to(before); into(ONE); s.full({1, 1, 1, 1}); s.expect(R, K, "going back brings the other contexts back"); }
  { Stage s; call("GX2SetSpecialState", {0, 1}); s.full(RED); s.refused("unsupported raster state"); }
  { Stage s; call("GX2SetRasterizerClipControl", {0, 1}); call("GX2SetSpecialState", {0, 1}); call("GX2SetSpecialState", {0, 0}); s.full(RED);
    s.expect(R, R, "the state for clearing ends, and drawing is on"); }
  { Stage s; call("GX2SetSpecialState", {1, 1}); s.full(RED); s.expect(R, R, "special state 1 sets no register"); }
  { Stage s; call("GX2SetSpecialState", {5, 1}); s.full(RED); s.refused("unsupported raster state"); }
}
}  // namespace

// Exercise the same nonzero screen handle the player consumes without
// needing a device, a window or an actual movie.
struct MovieScreen final : gfx::Card {
  unsigned copies = 0, dropped = 0;
  bool refuse = false;
  bool draw(const gfx::DrawPacket&, const gfx::CardDraw&) override { return false; }
  const char* fault() const override { return "synthetic movie screen"; }
  bool read(gfx::ColorSurface&) override { return false; }
  bool read(gfx::DepthSurface&) override { return false; }
  void drop(uint64_t) override {}
  uint64_t keep_screen(gfx::ColorSurface& c, uint32_t width, uint32_t height) override {
    ++copies;
    if (width != 1920 || height != 1080 || c.pixels.size() != c.size() ||
        c.pixels.front() != (copies == 1 ? 0xff000000u : 0xffffffffu) ||
        c.pixels[width * height - 1] != (copies == 1 ? 0xffffffffu : 0xff000000u)) return 0;
    if (refuse) return 0;
    c.card.stale = false;
    return 16 + copies;
  }
  void drop_screen(uint64_t id) override { if (id == 17 || id == 18) ++dropped; }
};

static void movie_planes(gfx::Card* device = nullptr) {
  gfx::MoviePlanes movie;
  uint32_t y[8] = {~0u, 0x27F89F09, 0x040002CF, 0x19000000};
  uint32_t uv[8] = {~0u, 0x13F84F09, 0x1C000167, y[3] + movie.bytes};
  movie.texture(uv);
  check(!movie.uv, "chroma alone cannot identify a movie");
  movie.texture(y); movie.texture(uv);
  check(movie.y == y[3] && movie.uv == uv[3], "paired linear movie planes");
  {
    MovieScreen stub;
    auto scan = std::make_unique<gfx::Scanout>();
    scan->card = device;
    scan->keep_going = true;
    auto packet = std::make_unique<gfx::DrawPacket>();
    auto& d = packet->draw;
    d.shape = 6; d.count = 4; d.instances = 1;
    d.issue = d.firm = gfx::DrawIssue::VertexShader;
    packet->bindings.scissor = {0x80000000, 0x04380780};
    packet->bindings.color[0] = {0x1A000000, 0x01FDFCEF, 0, 0x08100468};
    auto* data = ppc::span(movie.y, movie.bytes * 3 / 2, true);
    const std::vector<uint8_t> original(data, data + movie.bytes * 3 / 2);
    std::fill_n(data, movie.bytes, 16);
    std::fill_n(data + movie.bytes, movie.bytes / 2, 128);
    data[movie.bytes - 1] = 235;
    check(scan->draw(*packet, movie) && scan->movie_draws() == 1 && scan->approximate_draws() == 1,
          "movie conversion recorded separately");
    const uint32_t copy[] = {gfx::head(gfx::TO_SCREEN, 9), 0x1A000000, 1920, 1080, 1920, 4, 851968, 0, 0x1A, 1};
    const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)};
    check(scan->submit(copy, 10) && !scan->on_card(1), "movie waits for the guest swap");
    check(scan->submit(swap, 1), "movie passes through the normal scanout");
    check(bool(scan->on_card(1)) == bool(device), "converted movie reaches the player card path");
    const auto* image = scan->presented(1);
    check(image && image->rgba.size() == 1920 * 1080 && image->rgba.front() == 255 &&
          image->rgba.back() == 0xFFFFFFFF, "movie samples first and last pixels without padding");
    if (!device) scan->card = &stub;
    check(scan->submit(copy, 10) && !scan->on_card(1) && scan->submit(swap, 1) &&
          scan->on_card(1), "repeated movie copy supplies a presentable screen");
    const auto active = scan->on_card(1);
    data[0] = 235;
    data[movie.bytes - 1] = 16;
    check(scan->draw(*packet, movie) && scan->movie_draws() == 2 && scan->approximate_draws() == 2,
          "reuse the target for a different movie frame");
    check(scan->submit(copy, 10) && scan->on_card(1) == active, "the prior screen remains live until swap");
    check(scan->submit(swap, 1) && scan->on_card(1) && scan->on_card(1) != active,
          "a fresh movie frame replaces the live screen ID");
    if (!device) {
      check(stub.copies == 2 && stub.dropped == 1, "release exactly the previous movie screen");
      stub.refuse = true;
      check(scan->submit(copy, 10) && scan->submit(swap, 1) && !scan->on_card(1) &&
            stub.copies == 3 && stub.dropped == 2, "failed movie upload releases the prior screen");
    }
    const auto* next = scan->presented(1);
    check(next && next->rgba.size() == 1920 * 1080 && next->rgba.front() == 0xffffffff &&
          next->rgba.back() == 255, "fresh movie pixels survive readback or upload refusal");
    d.indexed = true;
    check(scan->draw(*packet, movie) && scan->movie_draws() == 2 && scan->draws_left_out() == 1,
          "unrelated indexed draw stays unsupported");
    std::copy(original.begin(), original.end(), data);
  }
  movie.texture(y); ++uv[3]; movie.texture(uv); --uv[3];
  check(!movie.uv, "reject misaligned chroma");
  movie.texture(y); uv[0] = 0; movie.texture(uv); uv[0] = ~0u;
  check(!movie.uv, "valid shader binding takes precedence");
  movie.texture(y); uv[1] ^= 256; movie.texture(uv);
  check(!movie.uv, "reject mismatched chroma pitch");
  check(movie.rgba(16, 128, 128) == 0xFF000000 && movie.rgba(235, 128, 128) == 0xFFFFFFFF,
        "limited range video endpoints");
  check((movie.rgba(63, 102, 240) & 255) == 255 && (movie.rgba(32, 240, 118) >> 16 & 255) == 255,
        "NV12 red and blue channels");
}

#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
namespace gfx::attachment_trace {
void begin(uint64_t);
void finish(uint64_t, uint64_t);
}
#endif
int main(int argc, char** argv) {
  if (!state::init()) return 2;
  movie_planes();
  mem1_tracking();
  if (argc > 1 && std::string(argv[1]) == "--card") {
    std::string why;
    card = gfx::open_vulkan(why, true);
    if (!card) { std::printf("SKIPPED: %s\n", why.c_str()); return 3; }
    std::printf("drawing on %s\n", card->fault());
    movie_planes(card);
  }
  set(VS + 0x0C, {1, 0xFFFFFF05}); set(VS + 0x40, {2, 3, 1}); set(VS + 0xD0, {24, PROG, 0});
  code(0, 0, 19u << 23);
  code(1, 60 | 1u << 13 | 1u << 15, DONE | XYZW);
  code(2, 2u << 13 | 2u << 15, DONE | END | XYZW);
  set(ATTRS, {3, 0, 0, 0x813, 0, 0, 0x00010203, 3, 1, 0, 16, 0x813, 0, 0, 0x00010203, 3});
  call("GX2InitFetchShaderEx", {FETCH, STREAM, 2, ATTRS, 0, 0});
  set(ATTRS + 28, {0}); set(ATTRS + 60, {0});
  call("GX2InitFetchShaderEx", {FETCH + 0x40, STREAM + 0x80, 2, ATTRS, 0, 0});
#if defined(S4_PRIVATE_ATTACHMENT_TRACE) && S4_PRIVATE_ATTACHMENT_TRACE
  if (card && argc == 3) {
    gfx::attachment_trace::begin(17);
    Stage s;
    s.full(RED);
    call("GX2CopyColorBufferToScanBuffer", {COLOR, 1});
    s.full(std::string(argv[2]) == "change" ? RED : GREEN);
    call("GX2CopyColorBufferToScanBuffer", {COLOR, 4});
    const uint32_t swap[] = {gfx::head(gfx::SWAP, 0)};
    s.bridge.submit(swap, 1);
    const auto tv = s.bridge.scan().on_card(1), pad = s.bridge.scan().on_card(4);
    gfx::attachment_trace::finish(tv, pad);
    return tv && pad && tv != pad ? 0 : 1;
  }
#endif
  for (const auto& [name, run] : std::initializer_list<std::pair<const char*, void (*)()>>{
           {"depth", depth}, {"stencil", stencil}, {"blending", blending}, {"sides", sides}, {"limits", limits},
           {"conditional signs", conditional_signs}, {"extended inputs", extended_inputs}, {"scene history", scene_history},
           {"reuse", reuse}, {"without a clear", without_clear}, {"formats", formats}, {"signs", signs}, {"coarse alpha", coarse_alpha}, {"small formats", small_formats}, {"cubes", cubes}, {"texture instructions", texture_instructions}, {"several targets", several_targets}, {"missing vertices", missing_vertices}, {"depth offset", depth_offset}, {"own depth", own_depth}, {"depth from memory", depth_from_memory}, {"shapes", shapes}, {"random lines", random_lines}, {"line modes", line_modes}, {"missing buffers", missing_buffers}, {"pieces", pieces}, {"slices", slices}, {"random textures", random_textures}, {"four texels", four_texels}, {"several samplers", several_samplers}, {"vertex textures", vertex_textures}, {"tables in registers", tables_in_registers}, {"counted loops", counted_loops}, {"random uses", random_uses}, {"three corners", three_corners}, {"depth slices", depth_slices},
           {"mipmaps", mipmaps}, {"streams", streams}, {"chip memory", chip_memory}, {"shared memory", shared_memory}, {"whole surfaces", whole_surfaces}, {"memory in other forms", memory_in_other_forms}, {"memory as textures", memory_as_textures}, {"keep going", keep_going}, {"picture files", picture_files}, {"compiled programs", compiled_programs}, {"in a window", in_a_window}, {"a long match", a_long_match}, {"accounts", accounts}, {"presentation", presentation}, {"going back", going_back}, {"ten bits", ten_bits}, {"starting state", starting_state}, {"contexts", contexts}, {"one texel", one_texel}, {"index lists", index_lists}, {"written every frame", written_every_frame}, {"lines and textures", lines_with_textures}}) {
    const unsigned before = failures;
    run();
    if (failures != before) std::fprintf(stderr, "%s: %u failed\n", name, failures - before);
  }
  delete card;
  std::printf("%s %u output checks, %u failed\n", failures ? "BAD" : "PASS", checks, failures);
  return failures ? 1 : 0;
}
