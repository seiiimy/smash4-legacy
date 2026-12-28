// Which corners belong together: points, lines and triangles out of a draw's list of vertices.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "draw_packet.h"
#include <utility>

namespace gfx {
// GX2PrimitiveMode without adjacency and tessellation
enum Shape : uint32_t { POINTS = 1, LINES, LINE_STRIP, TRIANGLES, FAN, STRIP, RECTANGLES = 17, LINE_LOOP, QUADS, QUAD_STRIP, POLYGON_SHAPE };
struct Primitives {
  uint32_t shape;
  const char* fault = nullptr;
  explicit Primitives(uint32_t s) : shape(s) {}
  // How many corners each has: 0 for a shape we do not know
  static constexpr unsigned corners(uint32_t s) {
    return s == POINTS ? 1 : s == LINES || s == LINE_STRIP || s == LINE_LOOP ? 2 : s == TRIANGLES || s == FAN || s == STRIP || s == QUADS || s == QUAD_STRIP || s == POLYGON_SHAPE || s == RECTANGLES ? 3 : 0;
  }
  // What the chip calls parallelograms: they have no back and a polygon offset of their own.
  static constexpr bool upright(uint32_t s) { return s == RECTANGLES || corners(s) == 1 || corners(s) == 2; }
  // Lists have no order between their parts, so a restart in the middle of one says nothing.
  static constexpr unsigned group(uint32_t s) { return s == POINTS ? 1 : s == LINES ? 2 : s == TRIANGLES || s == RECTANGLES ? 3 : s == QUADS ? 4 : 0; }
  static constexpr uint32_t least(uint32_t s) { return s == POINTS ? 1 : corners(s) == 2 ? 2 : s == QUADS || s == QUAD_STRIP ? 4 : 3; }
  // Whether the first corner that `out` gets is the one with the flat color. Line i of a loop has that of vertex i, the last
  // one too, and triangle i of a fan that of i + 1, never the middle's: ARB_provoking_vertex and Direct3D 9, whose rule the
  // chip follows when PROVOKING_VTX_LAST is 0. Neither says it for four corners.
  static constexpr bool flat(uint32_t s) { return (s >= POINTS && s <= STRIP) || s == LINE_LOOP; }
  // Takes one vertex after another and gives `out` what they make, `corners` at a time. The rest of the three is the same again.
  template <typename F> bool add(uint32_t v, F out) {
    at_[used_++] = v;
    switch (shape) {
      case POINTS: used_ = 0; return out(v, v, v);
      case LINES: if (used_ == 2) { used_ = 0; return out(at_[0], at_[1], at_[1]); } return true;
      case LINE_STRIP: case LINE_LOOP:
        if (used_ == 1) { start_ = v; return true; }
        used_ = 1; ++made_;
        { const uint32_t from = std::exchange(at_[0], v); return out(from, v, v); }
      case TRIANGLES: case RECTANGLES: if (used_ == 3) { used_ = 0; return out(at_[0], at_[1], at_[2]); } return true;
      case STRIP: {
        if (used_ < 3) return true;
        const uint32_t a = at_[0], b = at_[1];
        used_ = 2; at_[0] = b; at_[1] = v;
        // Every second triangle has its corners the other way round.
        return std::exchange(odd_, !odd_) ? out(a, v, b) : out(a, b, v);
      }
      case FAN: case POLYGON_SHAPE: if (used_ < 3) return true; { used_ = 2; const uint32_t b = std::exchange(at_[1], v); return shape == FAN ? out(b, v, at_[0]) : out(at_[0], b, v); }
      case QUADS: if (used_ == 4) { used_ = 0; return out(at_[0], at_[1], at_[2]) && out(at_[0], at_[2], at_[3]); } return true;
      case QUAD_STRIP: {                                               // the corners of one quad are 0, 1, 3 and 2
        if (used_ < 4) return true;
        const uint32_t a = at_[0], b = at_[1], c = at_[2];
        used_ = 2; at_[0] = c; at_[1] = v;
        return out(a, b, v) && out(a, v, c);
      }
    }
    return false;
  }
  // A restart, or the end of the draw
  template <typename F> bool end(F out) {
    bool ok = true;
    if (shape == LINE_LOOP && made_ > 1) ok = out(at_[0], start_, start_);
    used_ = 0; made_ = 0; odd_ = false;
    return ok;
  }

private:
  uint32_t at_[4]{}, start_ = 0, made_ = 0;
  unsigned used_ = 0;
  bool odd_ = false;
};
// Points, lines and rectangles move by the front's offset, and only with POLY_OFFSET_PARA_ENABLE (R6xx 3D registers).
inline bool moves(const DrawPacket::Bindings& b) { return b.polygon >> 13 & 1 && b.depth_control & 2; }
// How wide points or lines are, in pixels, and how high points. PA_SU_POINT_SIZE and PA_SU_LINE_CNTL hold one half in
// sixteenths of a pixel.
inline const char* thickness(const DrawPacket& packet, unsigned corners, float& size, float& height) {
  const auto& b = packet.bindings;
  if (corners == 1) {
    const auto* d = ppc::span(b.stages[0].descriptor, 0x134, false);
    uint32_t control = 0;
    if (d) std::memcpy(&control, d + 0x38, 4);
    if (ppc::swapped(control) >> 16 & 1) return "points whose size the vertex program gives";
  }
  size = float(corners == 1 ? b.point_size >> 16 : b.line_width & 0xFFFF) / 8;
  height = corners == 1 ? float(b.point_size & 0xFFFF) / 8 : size;
  return size && height ? nullptr : corners == 1 ? "size of points never set" : "width of lines never set";
}
}  // namespace gfx
