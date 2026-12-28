// Small, fail-closed interpreter for Latte programs, one vertex or pixel at a time.
// A branch does not jump: instructions on the side not taken are read and skipped. Only a loop goes back.
// It only reads guest memory. Missing inputs are tracked per component.
// Opcode numbers: r600_opcodes_def.inl in https://gist.github.com/exjam/d4b596605f56ea1bc075
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "latte.h"
#include "latte_sampler.h"
#include "vertex_format.h"
#include <cmath>
#include <cstdio>
#include <deque>
#include <limits>
#include <optional>

namespace gfx::latte {
using Vec = std::array<float, 4>;
constexpr float missing = std::numeric_limits<float>::quiet_NaN();
// Registers also carry integers, and many of those look like NaN. Only this one word means "nobody wrote here".
inline bool absent(float v) { return std::bit_cast<uint32_t>(v) == std::bit_cast<uint32_t>(missing); }
constexpr Vec unbound{missing, missing, missing, missing};
inline float select(const Vec& v, unsigned channel) {
  if (channel <= 3) return v[channel];
  return channel == 4 ? 0.f : channel == 5 ? 1.f : missing;
}
inline uint32_t guest(const uint8_t* data) {
  uint32_t value;
  std::memcpy(&value, data, 4);
  return ppc::swapped(value);
}

// Names the operation, so a report says what to write next. The text outlives every shader.
inline const char* unsupported(bool three, unsigned op) {
  using Text = std::array<char, 28>;
  static const auto names = [] {
    std::array<std::array<Text, 128>, 2> t{};
    for (unsigned k = 0; k < 2; ++k) for (unsigned i = 0; i < 128; ++i)
      std::snprintf(t[k][i].data(), t[k][i].size(), "unsupported OP%u %u", k + 2, i);
    return t;
  }();
  return op < 128 ? names[three][op].data() : "unsupported ALU operation";
}

struct Output {
  Vec position = unbound;
  std::array<Vec, 16> parameters;
  Output() { parameters.fill(unbound); }
};
// Words a vertex shader sends to a stream buffer instead of the screen.
struct StreamWord { uint8_t buffer; uint32_t offset, value; };

class Shader {
public:
  Shader(const DrawPacket& p, unsigned stage)
      : packet_(p), stage_(stage), resources_(p.bindings.stages[stage < 2 ? stage : 0]),
        program_(p.draw.shaders[stage < 2 ? stage : 0].program) {}
  const char* fault = nullptr;
  Sampler::Targets render_targets{};
  const GpuMemory* memory = nullptr;            // what the chip wrote, for vertices and textures
  // Inputs that nothing is bound to and what lies outside of a uniform block read as zero. What the chip has there is not known.
  bool assume = false;
  // Pixel shader results. Bit i of exported: color i was written.
  std::array<Vec, 8> colors;
  unsigned exported = 0;
  std::optional<float> own_depth;               // instead of the triangle's
  std::vector<StreamWord> stream;
  // Texture coordinates in the order they were used, and the same from the pixels beside and above or below this one.
  // They give the size of a texel on the screen. Without neighbours the first level is used.
  struct Coordinates { std::array<std::array<float, 3>, 32> at; unsigned count = 0; std::array<Vec, 16> asked; unsigned asks = 0; } coordinates;
  const Coordinates *beside = nullptr, *below = nullptr;
  float across = 1, down = 1;                   // -1: the pixel beside is to the left, or the other one above
  bool wants_neighbours = false, approximate = false;
  bool allow_sampling = true;
  uint32_t instruction = 0;
  bool vertex(uint32_t id, uint32_t instance, Output& out) {
    live_.reset(); fault = nullptr; out = Output{}; stream.clear(); address_set_ = 0;
    if (stage_ || id > packet_.draw.max_vertex || instance >= packet_.draw.instances)
      return fail("vertex or instance index outside draw");
    id_ = id;
    instance_ = instance;
    reg(0)[0] = std::bit_cast<float>(id); reg(0)[3] = std::bit_cast<float>(instance);
    if (!run(out)) return false;
    if (streams_only) return true;
    for (float v : out.position) if (!std::isfinite(v)) return fail("missing position export");
    return true;
  }
  bool streams_only = false;                    // nothing goes to the screen, so a position is not needed
  // True with killed set: the shader dropped this pixel and there is no color.
  bool killed = false;
  bool pixel(const std::array<Vec, 16>& inputs, Vec& color, unsigned wanted = 1) {
    if (stage_ != 1) return fail("wrong pixel shader stage");
    Output out;
    live_.reset(); fault = nullptr; killed = false; address_set_ = 0; exported = 0; own_depth.reset(); coordinates.count = coordinates.asks = 0; slopes_ = {};
    for (unsigned i = 0; i < inputs.size(); ++i) reg(i) = inputs[i];
    if (!run(out)) return false;
    if (killed) return true;
    for (unsigned i = 0; i < 8; ++i) if (wanted & exported & 1u << i) for (float v : colors[i]) if (!std::isfinite(v)) return fail("pixel color that is no number");
    if (wanted & 1) color = colors[0];
    return true;
  }

private:
  const DrawPacket& packet_;
  unsigned stage_;
  const DrawPacket::Stage& resources_;
  Program program_;
  uint32_t id_ = 0, instance_ = 0;
  // Avoid clearing 128 vector registers for each fragment. Initialize
  // registers lazily so reads of absent components can fail explicitly.
  std::array<Vec, 128> regs_;
  std::bitset<128> live_;
  Vec previous_ = unbound;
  float previous_scalar_ = missing;
  // Left: this pixel has left the loop, or this turn of it, and no POP or ELSE brings it back.
  enum class State : uint8_t { Active, Inactive, LeftTurn, LeftLoop };
  State state_ = State::Active;
  std::array<State, 32> stack_;
  unsigned depth_ = 0;
  enum : uint8_t { Unset, False, True } predicate_ = Unset;
  std::array<int, 4> address_{};                 // set by MOVA, for relative operands
  unsigned address_set_ = 0;
  std::array<Sampler, DrawPacket::sampler_slots> samplers_;
  std::deque<Sampler> more_;                     // textures read through a second sampler: see texture_of
  std::deque<unsigned> images_;                  // and which ones those are
  std::array<Vec, 2> slopes_{};                  // given by the program, across and down
  std::vector<uint8_t> scratch_;
  Vec& reg(unsigned i) {
    if (!live_[i]) { live_.set(i); regs_[i] = unbound; }
    return regs_[i];
  }
  bool fail(const char* message) {
    if (!fault) fault = message;
    return false;
  }
  bool fetch() {
    const auto* d = ppc::span(resources_.descriptor, 0x134, false);
    if (!d) return fail("unmapped vertex shader descriptor");
    const unsigned n = guest(d + 0x40);
    if (!n || n > 32) return fail("unsupported vertex semantic count");
    for (unsigned semantic = 0; semantic < n; ++semantic) {
      const uint32_t location = guest(d + 0x44 + 4 * semantic) & 255;
      if (location == 255) continue;
      const DrawPacket::Attribute* src = nullptr;
      for (const auto& in : packet_.draw.inputs) {
        if (in.bytes && in.location == location) {
          if (src) return fail("ambiguous vertex semantic");
          src = &in;
        }
      }
      if (!src && assume) { reg(semantic + 1) = {0, 0, 0, 0}; continue; }
      if (!src || src->slot >= DrawPacket::slots) return fail("unbound vertex semantic");
      const auto& buf = packet_.bindings.buffers[src->slot];
      const uint32_t element = src->divisor ? instance_ / src->divisor : id_;
      const uint64_t offset = uint64_t(element) * buf.stride + src->offset;
      // Past the end of the buffer the chip reads zero. An element that does not fit is past the end as a whole.
      static constexpr uint8_t nothing[16]{};
      const auto* ptr = offset + src->bytes > buf.bytes ? nothing : chip_bytes(memory, buf.address + (uint32_t)offset, src->bytes, scratch_);
      if (!ptr) return fail("unmapped vertex element");
      Vec raw = unbound;
      const auto format = VertexFormat::of(src->format);
      if (!format.supports(src->endian)) return fail("unsupported vertex input format or byte order");
      for (unsigned k = 0; k < format.parts; ++k) {
        raw[k] = format.read(ptr, k, src->endian);
        if (format.real && !std::isfinite(raw[k])) return fail("nonfinite vertex input");
      }
      for (unsigned k = 0; k < 4; ++k)
        reg(semantic + 1)[k] = select(raw, (src->channels >> (24 - k * 8)) & 7);
    }
    return true;
  }
  // One word of a uniform block. They are in the chip's byte order. Explicit register
  // writes, below, already hold numeric values from the command sink.
  float block_word(unsigned block, int64_t word) {
    const auto& buf = resources_.blocks[block];
    if (word < 0 || uint64_t(word) * 4 + 4 > buf.bytes || uint64_t(word) * 4 > UINT32_MAX - buf.address) return assume ? 0 : missing;
    const auto* bytes = chip_bytes(memory, buf.address + uint32_t(word) * 4, 4, scratch_);
    return bytes ? std::bit_cast<float>(ppc::swapped(guest(bytes))) : missing;
  }
  float operand(Pair clause, Pair op, uint32_t input, bool absolute, unsigned literal, unsigned end) {
    const unsigned src = input & 511, component = (input >> 10) & 3;
    float value = missing;
    // Relative: add an address register. Which one is in the instruction, not in the operand.
    int moved = 0;
    if (input & 512) {
      const unsigned which = op.a >> 26 & 7;
      if (which > 3 || !(address_set_ >> which & 1) || (src >= 192 && src < 256)) return missing;
      moved = address_[which];
    }
    if (src < 128) { if (int(src) + moved >= 0 && int(src) + moved < 128) value = reg(unsigned(int(src) + moved))[component]; }
    else if (src < 192) {
      const bool bank = src >= 160;
      const unsigned block = (clause.a >> (bank ? 26 : 22)) & 15;
      const unsigned mode = bank ? clause.b & 3 : clause.a >> 30;
      const unsigned start = (clause.b >> (bank ? 10 : 2)) & 255;
      if (!mode || mode == 3 || (src & 31) >= mode * 16) return missing;
      value = block_word(block, (int64_t(start * 16 + (src & 31)) + moved) * 4 + component);
    } else if (src >= 256) {
      const int64_t index = (int64_t(src - 256) + moved) * 4 + component;
      if (index >= 0 && index < 1024 && resources_.register_set[index]) value = std::bit_cast<float>(resources_.registers[index]);
    } else if (src == 248) value = 0;
    else if (src == 249) value = 1;
    else if (src == 250) value = std::bit_cast<float>(1u);
    else if (src == 251) value = std::bit_cast<float>(~0u);
    else if (src == 252) value = 0.5f;
    else if (src == 253 && literal + component / 2 < end) {
      auto pair = program_.read(literal + component / 2);
      value = std::bit_cast<float>(component & 1 ? pair.b : pair.a);
    } else if (src == 254) value = previous_[component];
    else if (src == 255) value = previous_scalar_;
    if (absent(value)) return missing;
    if (absolute) value = std::abs(value);
    if (input & 4096) value = -value;
    return value;
  }
  // Operations only the fifth, scalar unit has.
  static bool scalar_only(Pair p) {
    const unsigned op = p.op2();
    return !p.op3() && ((op >= 97 && op <= 111) || (op >= 115 && op <= 121));
  }
  static bool one_input(unsigned op) { return op == 25 || (op >= 16 && op <= 22) || op == 24 || op == 51 || (op >= 97 && op <= 111) || op == 121; }
  static bool integer_input(unsigned op) {
    return (op >= 48 && op <= 73) || op == 24 || op == 30 || op == 31 || op == 108 || op == 109 || (op >= 112 && op <= 118);
  }
  static bool integer_output(unsigned op) {
    return (op >= 12 && op <= 15) || (op >= 48 && op <= 63) || op == 107 || op == 121 || (op >= 112 && op <= 118);
  }
  static float limited(float v, float at_infinity) { return std::isinf(v) ? std::copysign(at_infinity, v) : v; }
  static float word(uint32_t v) { return std::bit_cast<float>(v); }
  static float truth(bool v) { return word(v ? ~0u : 0u); }
  // The comparisons come in groups with the same four rules in the same order.
  template <typename T> static bool compare(unsigned rule, T a, T b) {
    return rule == 0 ? a == b : rule == 1 ? a > b : rule == 2 ? a >= b : a != b;
  }
  bool alu(Pair clause) {
    if (clause.alu_type() < 8 || clause.alu_type() == 12 || (clause.b & (1u << 25)) || !program_.contains(clause))
      return fail("unsupported or truncated ALU clause");
    previous_ = unbound; previous_scalar_ = missing;
    const unsigned end = clause.clause() + clause.units();
    bool decided = false;
    for (unsigned i = clause.clause(); i < end;) {
      if (decided) return fail("ALU group after a branch decision");
      std::array<Pair, 5> ops;
      std::array<unsigned, 5> unit{};
      unsigned count = 0, literals = 0;
      for (;;) {
        if (i == end || count == ops.size()) return fail("unterminated ALU group");
        const auto p = ops[count++] = program_.read(i++);
        literals = std::max(literals, p.literals());
        if (p.last()) break;
      }
      if (literals > end - i) return fail("truncated ALU literals");
      // Units 0 to 3 are x, y, z, w. Unit 4 is the scalar one: it takes its own operations, and a second
      // operation for a component whose unit is taken.
      std::array<float, 5> result;
      result.fill(missing);
      unsigned used = 0, reduce = 0, reduction = 0, skipped = 0;
      // The predicate and the branch decision change after the group.
      auto next_predicate = predicate_;
      auto next_state = state_;
      auto next_address = address_;
      auto next_address_set = address_set_;
      // All operations in a VLIW group read the old register file.
      for (unsigned j = 0; j < count; ++j) {
        const auto p = ops[j];
        const bool three = p.op3();
        const unsigned lane = (p.b >> 29) & 3, op = three ? p.op3() : p.op2(), selected = (p.a >> 29) & 3;
        const bool decides = !three && ((op >= 30 && op <= 35) || (op >= 66 && op <= 69));
        if ((p.b & (1u << 28)) || selected == 1 || (!three && (p.b & 12) && !decides))
          return fail("relative ALU write or unsupported predicate use");
        if (!three && op == 26) { skipped |= 1u << j; continue; }
        unit[j] = scalar_only(p) || (used >> lane & 1) ? 4 : lane;
        if (used >> unit[j] & 1) return fail("two operations for one ALU unit");
        used |= 1u << unit[j];
        if (selected) {
          if (predicate_ == Unset) return fail("predicate never set");
          if ((predicate_ == True) != (selected == 3)) { skipped |= 1u << j; continue; }
        }
        const float a = operand(clause, p, p.a, !three && (p.b & 1), i, end);
        const float b = !three && one_input(op) ? 0.f : operand(clause, p, p.a >> 13, !three && (p.b & 2), i, end);
        // Which inputs are plain words: all of an integer operation's, and those a move or a choice passes on.
        const bool integers = three ? op >= 28 : integer_input(op);
        const bool passes_a = integers || (!three && op == 25), passes_b = integers || (three && op >= 24);
        if (absent(a) || absent(b) || (!passes_a && !std::isfinite(a)) || (!passes_b && !std::isfinite(b)))
          return fail("invalid ALU input or unbound uniform");
        const bool alone = !three && one_input(op);
        const unsigned changed = (p.a & (1u << 12)) | (alone ? 0 : p.a & (1u << 25)) |
                                 (three ? p.b & (1u << 12) : p.b & (alone ? 1 : 3));
        // CNDE_INT and its siblings test only the first operand as an integer.
        // The two alternatives pass through, including their float sign bits.
        if (integers && (three ? (p.a & (1u << 12)) : changed)) return fail("sign change on an integer");
        if (!three && op == 25 && (changed || (p.b & 0x60) || p.b >> 31) && !std::isfinite(a)) return fail("float change on an integer");
        const uint32_t ua = std::bit_cast<uint32_t>(a), ub = std::bit_cast<uint32_t>(b);
        const int32_t ia = int32_t(ua), ib = int32_t(ub);
        constexpr float most = std::numeric_limits<float>::max();
        float& value = result[unit[j]];
        if (three) {
          const float c = operand(clause, p, p.b, false, i, end);
          constexpr float after[] = {1, 2, 4, 0.5f};
          if (absent(c) || (op < 24 && !std::isfinite(c))) return fail("invalid ALU input or unbound uniform");
          switch (op) {
            case 16: case 17: case 18: case 19: case 20: case 21: case 22: case 23: value = (a * b + c) * after[op & 3]; break;
            case 24: value = a == 0 ? b : c; break;
            case 25: value = a > 0 ? b : c; break;
            case 26: value = a >= 0 ? b : c; break;
            case 28: value = ia == 0 ? b : c; break;
            case 29: value = ia > 0 ? b : c; break;
            case 30: value = ia >= 0 ? b : c; break;
            default: return fail(unsupported(true, op));
          }
          if (p.b >> 31 && !std::isfinite(value)) return fail("float change on an integer");
          if (op < 24 && !std::isfinite(value)) return fail("nonfinite ALU result");
          continue;
        }
        bool decision = false;
        switch (op) {
          case 0: value = a + b; break;
          case 1: case 2: value = a * b; break;
          case 3: case 5: value = std::max(a, b); break;
          case 4: case 6: value = std::min(a, b); break;
          case 8: case 9: case 10: case 11: value = compare(op - 8, a, b); break;
          case 12: case 13: case 14: case 15: value = truth(compare(op - 12, a, b)); break;
          case 16: value = a - std::floor(a); break;
          case 17: value = std::trunc(a); break;
          case 18: value = std::ceil(a); break;
          case 19: value = std::nearbyint(a); break;
          case 20: value = std::floor(a); break;
          case 21: case 22: case 24: {
            // An address is an integer from -256 to 255 in its own register, not in a general one.
            if ((p.b & 16) || unit[j] == 4) return fail("general result of an address operation");
            const double to = op == 24 ? double(ia) : op == 22 ? std::floor(double(a)) : std::nearbyint(double(a));
            next_address[lane] = int(std::clamp(to, -256., 255.));
            next_address_set |= 1u << lane;
            value = 0;
            break;
          }
          case 25: value = a; break;
          case 30: case 31: decision = compare(op - 29, ua, ub); break;
          case 32: case 33: case 34: case 35: decision = compare(op - 32, a, b); break;
          case 66: case 67: case 68: case 69: decision = compare(op - 66, ia, ib); break;
          case 44: case 45: case 46: case 47: case 64: case 65: case 70: case 71: case 72: case 73: {
            if (stage_ != 1) return fail("pixel kill outside a pixel shader");
            const bool kill = op < 48 ? compare(op - 44, a, b) : op < 66 ? compare(op - 63, ua, ub) : compare(op - 70, ia, ib);
            value = kill;
            killed |= kill;
            break;
          }
          case 48: value = word(ua & ub); break;
          case 49: value = word(ua | ub); break;
          case 50: value = word(ua ^ ub); break;
          case 51: value = word(~ua); break;
          case 52: value = word(ua + ub); break;
          case 53: value = word(ua - ub); break;
          case 54: value = word(uint32_t(std::max(ia, ib))); break;
          case 55: value = word(uint32_t(std::min(ia, ib))); break;
          case 56: value = word(std::max(ua, ub)); break;
          case 57: value = word(std::min(ua, ub)); break;
          case 58: case 59: case 60: case 61: value = truth(compare(op - 58, ia, ib)); break;
          case 62: case 63: value = truth(compare(op - 61, ua, ub)); break;
          case 80: case 81: case 82: case 83:
            if (unit[j] == 4 || (reduce && reduction != op)) return fail("mixed four-part ALU operation");
            value = op >= 82 ? a : a * b; reduction = op; ++reduce; break;
          case 97: value = std::exp2(a); break;
          case 98: value = limited(std::log2(a), most); break;
          case 99: value = std::log2(a); break;
          case 100: value = limited(1 / a, most); break;
          case 101: value = limited(1 / a, 0); break;
          case 102: value = 1 / a; break;
          case 103: value = limited(1 / std::sqrt(a), most); break;
          case 104: value = limited(1 / std::sqrt(a), 0); break;
          case 105: value = 1 / std::sqrt(a); break;
          case 106: value = std::sqrt(a); break;
          case 107: value = word(a >= 2147483648.f ? 0x7FFFFFFFu : a < -2147483648.f ? 0x80000000u : uint32_t(int32_t(a))); break;
          case 108: value = float(ia); break;
          case 109: value = float(ua); break;
          // The angle is in turns: decaf-emu, src/libgpu/src/spirv/spirv_alu_op2.cpp.
          case 110: value = float(std::sin(double(a) * 6.283185307179586)); break;
          case 111: value = float(std::cos(double(a) * 6.283185307179586)); break;
          case 112: value = word(uint32_t(ia >> (ub & 31))); break;
          case 113: value = word(ua >> (ub & 31)); break;
          case 114: value = word(ua << (ub & 31)); break;
          case 115: value = word(ua * ub); break;
          case 116: value = word(uint32_t(uint64_t(int64_t(ia) * ib) >> 32)); break;
          case 117: value = word(ua * ub); break;
          case 118: value = word(uint32_t(uint64_t(ua) * ub >> 32)); break;
          case 121: value = word(a >= 4294967296.f ? ~0u : a <= 0 ? 0u : uint32_t(a)); break;
          default: return fail(unsupported(false, op));
        }
        if (decides) {
          // The register gets the opposite of the decision: 0 when it holds.
          if (p.b & 16) return fail("register result of a predicate");
          value = 0;
          if (p.b & 8) next_predicate = decision ? True : False;
          if (p.b & 4) {
            if (decided) return fail("two branch decisions in a group");
            decided = true;
            next_state = decision ? State::Active : State::Inactive;
          }
        }
        if (integer_output(op) ? (p.b & 0x60) || p.b >> 31 : op != 25 && !std::isfinite(value))
          return fail(integer_output(op) ? "float change on an integer" : "nonfinite ALU result");
      }
      if (reduce && reduction == 82) {
        // The operands are the direction as zzxy and yxzz. Results: t, s, twice the longest part, face.
        if (reduce != 4) return fail("incomplete four-part ALU operation");
        const float x = result[2], y = result[3], z = result[0];
        unsigned face;
        Sampler::project(x, y, z, result[1], result[0], result[2], face);
        result[3] = float(face);
        if (!std::isfinite(result[2])) return fail("nonfinite ALU result");
      } else if (reduce) {
        if (reduce != 4) return fail("incomplete four-part ALU operation");
        const float total = reduction == 83 ? std::max(std::max(result[0], result[1]), std::max(result[2], result[3]))
                                            : (result[0] + result[1]) + (result[2] + result[3]);
        std::fill_n(result.begin(), 4, total);
      }
      for (unsigned j = 0; j < count; ++j) {
        const auto p = ops[j];
        if (skipped >> j & 1) continue;
        float& value = result[unit[j]];
        constexpr float scale[] = {1, 2, 4, 0.5f};
        if (!p.op3() && (p.b & 0x60)) value *= scale[(p.b >> 5) & 3];
        if (p.b >> 31) value = std::clamp(value, 0.f, 1.f);
        if (p.op3() || (p.b & 16)) reg((p.b >> 21) & 127)[(p.b >> 29) & 3] = value;
      }
      std::copy_n(result.begin(), 4, previous_.begin());
      previous_scalar_ = result[4];
      predicate_ = next_predicate;
      state_ = next_state;
      address_ = next_address; address_set_ = next_address_set;
      i += literals;
    }
    return true;
  }
  bool export_value(Pair p, Output& out) {
    if (p.a & (1u << 22)) return fail("relative export");
    const unsigned type = (p.a >> 13) & 3, base = p.a & 8191, source = (p.a >> 15) & 127;
    const unsigned burst = (p.b >> 17) & 15;
    for (unsigned i = 0; i <= burst; ++i) {
      Vec* dst = nullptr;
      if (!stage_ && type == 1 && base + i == 60) dst = &out.position;
      if (!stage_ && type == 2 && base + i < out.parameters.size()) dst = &out.parameters[base + i];
      if (!stage_ && type == 1 && base + i > 60 && base + i < 64) { if (const char* why = more_positions(packet_)) return fail(why); continue; }
      if (stage_ && !type && base + i == 61) {
        const char* why = nullptr;
        if (sets_depth(packet_, why) && (p.b & 7) < 7) own_depth = select(reg(source + i), p.b & 7);
        if (why) return fail(why);
        continue;
      }
      if (stage_ && !type && base + i < 8) {
        dst = &colors[base + i];
        if (!(exported >> (base + i) & 1)) *dst = {0, 0, 0, 1};        // CB_SHADER_MASK: parts the shader leaves out
        exported |= 1u << (base + i);
      }
      if (!dst || source + i >= 128) return fail("unsupported export target");
      for (unsigned k = 0; k < 4; ++k) {
        const unsigned channel = (p.b >> (k * 3)) & 7;
        if (channel != 7) (*dst)[k] = select(reg(source + i), channel);
      }
    }
    return true;
  }
  // Vertex fetches in the program itself read uniform blocks with an index from a register: matrix palettes, mostly.
  bool fetch_block(Pair clause) {
    if (!program_.contains(clause)) return fail("truncated vertex fetch clause");
    for (unsigned i = 0; i < clause.units(); i += 2) if (!fetch_one(program_.read(clause.a + i), program_.read(clause.a + i + 1).a)) return false;
    return true;
  }
  bool fetch_one(Pair op, uint32_t last) {
      const unsigned block = (op.a >> 8 & 255) - 0x80;
      if ((op.a & 31) || (op.a >> 5 & 3) != 2 || (op.a >> 23 & 1) || (op.b & 0x80) || !(op.b >> 21 & 1) || block >= DrawPacket::slots || last & 0x130000)
        return fail("unsupported vertex fetch in a shader");
      const float index = reg(op.a >> 16 & 127)[op.a >> 24 & 3];
      if (absent(index)) return fail("vertex fetch with an unset index");
      const int64_t at = int64_t(std::bit_cast<uint32_t>(index)) * 4 + (last & 65535) / 4;
      if (last & 3) return fail("unaligned vertex fetch");
      Vec raw;
      for (unsigned k = 0; k < 4; ++k) raw[k] = block_word(block, at + k);
      auto& dst = reg(op.b & 127);
      for (unsigned k = 0; k < 4; ++k) {
        const unsigned component = op.b >> (9 + k * 3) & 7;
        if (component == 7) continue;
        dst[k] = select(raw, component);
        if (absent(dst[k])) return fail("vertex fetch outside its uniform block");
      }
    return true;
  }
  // MEM_STREAM0 to 3: registers, or some of their components, to fixed places in the vertex's part of a buffer.
  bool stream_out(Pair p) {
    if (stage_) return fail("stream output from a pixel shader");
    const unsigned type = (p.a >> 13) & 3, base = p.a & 8191, source = (p.a >> 15) & 127, step = (p.a >> 30) + 1;
    const unsigned mask = p.b >> 12 & 15, burst = p.b >> 17 & 15;
    if (type || (p.a & (1u << 22))) return fail("indexed stream output");
    if (source + burst >= 128) return fail("unsupported stream output");
    // The step separates burst entries. The component mask selects all
    // four lanes independently, including XYZW when the step is one.
    for (unsigned i = 0; i <= burst; ++i) for (unsigned k = 0; k < 4; ++k) if (mask >> k & 1) {
      const float v = reg(source + i)[k];
      if (absent(v)) return fail("stream output of an unset register");
      stream.push_back({uint8_t(p.cf() - 32), (base + i * step + k) * 4, std::bit_cast<uint32_t>(v)});
    }
    return true;
  }
  // A texture through the sampler this instruction names. A program can read one texture through two of them, as soft
  // shadows do: with a comparison and without. Texels by number and sizes take whichever is there.
  Sampler& texture_of(const TextureOp& op) {
    auto& first = samplers_[op.image];
    if (!first.ready() || first.sampler() == op.sampler || op.opcode == TextureOp::LOAD || op.opcode == TextureOp::SIZE) return first;
    for (size_t i = 0; i < more_.size(); ++i) if (images_[i] == op.image && (!more_[i].ready() || more_[i].sampler() == op.sampler)) return more_[i];
    images_.push_back(op.image);
    return more_.emplace_back();
  }
  bool texture(Pair clause) {
    if (stage_ > 1 || !program_.contains(clause)) return fail("unsupported or truncated texture clause");
    for (unsigned i = 0; i < clause.units(); i += 2) {
      const auto head = program_.read(clause.a + i);
      const uint32_t last = program_.read(clause.a + i + 1).a;
      // Vertex programs can issue indexed uniform fetches in a TEX clause.
      if (!stage_ && (head.a & 31) < 2) { if (!fetch_one(head, last)) return false; continue; }
      if (!allow_sampling) return fail("sampling disabled in isolated fragment probe");
      const TextureOp op(head, last);
      if (op.fault) return fail(op.fault);
      const auto& src = reg(op.from);
      auto give = [&](const Vec& v) { auto& dst = reg(op.to); for (unsigned k = 0; k < 4; ++k) if (const unsigned part = op.order >> (3 * k) & 7; part != 7) dst[k] = select(v, part); };
      if (op.opcode == TextureOp::SET_ACROSS || op.opcode == TextureOp::SET_DOWN) {
        for (unsigned k = 0; k < 4; ++k) slopes_[op.opcode == TextureOp::SET_DOWN][k] = select(src, op.part(k));
        continue;
      }
      if (op.opcode == TextureOp::SLOPES_ACROSS || op.opcode == TextureOp::SLOPES_DOWN) {
        if (!stage_) return fail("slopes on the screen in a vertex program");
        const unsigned n = coordinates.asks;
        if (n == coordinates.asked.size()) return fail("too many slopes");
        Vec here, slope{};
        for (unsigned k = 0; k < 4; ++k) here[k] = select(src, op.part(k));
        coordinates.asked[n] = here; ++coordinates.asks;
        wants_neighbours = true;
        const bool level = op.opcode == TextureOp::SLOPES_ACROSS;
        if (const auto* other = level ? beside : below; other && n < other->asks) for (unsigned k = 0; k < 4; ++k) slope[k] = (other->asked[n][k] - here[k]) * (level ? across : down);
        give(slope);
        continue;
      }
      if (op.image >= samplers_.size()) return fail("texture number");
      auto& texture = texture_of(op);
      if (!texture.ready() && !texture.prepare(resources_, op.image, op.sampler, render_targets, memory)) return fail(texture.fault);
      if (const char* why = op.against(texture.kind(), texture.line())) return fail(why);
      if (op.opcode == TextureOp::LOAD || op.opcode == TextureOp::SIZE) {
        auto whole = [&](unsigned k) { return std::bit_cast<uint32_t>(select(src, op.part(k))); };
        Vec v;
        if (op.opcode == TextureOp::LOAD) { if (!texture.load(whole(0) + op.moved[0] / 2, whole(1) + op.moved[1] / 2, whole(2), whole(3), v)) return fail("texel outside the texture"); }
        else { std::array<uint32_t, 4> size; if (!texture.size(whole(0), size)) return fail("size of a part of a texture with slices"); for (unsigned k = 0; k < 4; ++k) v[k] = std::bit_cast<float>(size[k]); }
        give(v);
        continue;
      }
      if (op.opcode == TextureOp::FOUR) {
        auto place = [&](unsigned k, unsigned size) { const float v = select(src, op.part(k)); return op.in_texels ? v : v * float(size); };
        approximate |= texture.exchanged();
        texture.shift = {float(op.moved[0]) / 2, float(op.moved[1]) / 2};
        Vec v;
        if (!texture.four(place(0, texture.width()), place(1, texture.height()), texture.kind() == Sampler::STACK ? select(src, op.part(2)) : 0.f, v)) return fail("invalid texture coordinates");
        give(v);
        continue;
      }
      const auto how = op.how;
      const bool compare = op.compared;
      approximate |= texture.approximate;
      const float part_u = op.in_texels ? 1.f / float(texture.width()) : 1.f, part_v = op.in_texels ? 1.f / float(texture.height()) : 1.f;
      const bool volume = texture.kind() == Sampler::VOLUME;
      const float part_w = op.in_texels ? 1.f / float(texture.depth()) : 1.f;
      const float u = select(src, op.part(0)) * part_u, v = texture.line() ? .5f : select(src, op.part(1)) * part_v;
      const float third = texture.kind() == Sampler::FLAT ? 0.f : volume ? select(src, op.part(2)) * part_w : select(src, op.part(2));
      const float extra = select(src, op.part(3));
      float lod = 0;
      if (how == TextureOp::LEVEL) lod = extra;
      else if (how == TextureOp::SLOPES) {
        auto size = [&](const Vec& s) { return std::hypot(s[0] * part_u * float(texture.width()), texture.line() ? 0.f : s[1] * part_v * float(texture.height()), volume ? s[2] * part_w * float(texture.depth()) : 0.f); };
        lod = std::log2(std::max(std::max(size(slopes_[0]), size(slopes_[1])), 1e-8f));
      } else if (!stage_) {
        if (how != TextureOp::FIRST && texture.needs_screen(how == TextureOp::ADDED ? INFINITY : op.added)) return fail("a level from the screen in a vertex program");
      } else if (how != TextureOp::FIRST) {
        const unsigned n = coordinates.count;
        if (n < coordinates.at.size()) { coordinates.at[n] = {u, v, volume ? third : 0.f}; ++coordinates.count; }
        wants_neighbours |= texture.wants_lod();
        if (beside && below && n < beside->count && n < below->count && n < coordinates.count) {
          auto size = [&](const std::array<float, 3>& other) {
            return std::hypot((other[0] - u) * float(texture.width()), (other[1] - v) * float(texture.height()), volume ? (other[2] - third) * float(texture.depth()) : 0.f);
          };
          lod = std::log2(std::max(std::max(size(beside->at[n]), size(below->at[n])), 1e-8f));
        }
        if (how == TextureOp::ADDED) lod += extra;
      }
      lod += op.added;
      texture.shift = {float(op.moved[0]) / 2, float(op.moved[1]) / 2};
      Vec rgba;
      if (!std::isfinite(lod) || (compare && !std::isfinite(extra)) || !texture.sample(u, v, lod, rgba, compare ? &extra : nullptr, third))
        return fail("invalid texture coordinates");
      give(rgba);
    }
    return true;
  }
  bool push() {
    if (depth_ == stack_.size()) return fail("branch stack is full");
    stack_[depth_++] = state_;
    return true;
  }
  bool pop(unsigned count) {
    if (count > depth_) return fail("branch stack is empty");
    if (!count) return true;
    depth_ -= count;
    if (state_ != State::LeftTurn && state_ != State::LeftLoop) state_ = stack_[depth_];
    return true;
  }
  bool other_side() {
    if (!depth_) return fail("ELSE without a branch");
    if (stack_[depth_ - 1] == State::Active) {
      if (state_ == State::Active) state_ = State::Inactive;
      else if (state_ == State::Inactive) state_ = State::Active;
    }
    return true;
  }
  void leave(State how) { if (state_ == State::Inactive) state_ = how; }
  bool run(Output& out) {
    struct Loop { uint32_t start; unsigned depth; };
    std::array<Loop, 4> loops;
    unsigned nested = 0, budget = 4096;
    state_ = State::Active; depth_ = 0; predicate_ = Unset;
    const unsigned limit = (unsigned)std::min<size_t>(program_.size(), 1024);
    for (instruction = 0; instruction < limit; ++instruction) {
      if (!budget--) return fail("shader ran too long");
      const auto p = program_.read(instruction);
      if (p.alu()) {
        const auto type = p.alu_type();
        if (type == 9 && !push()) return false;
        const bool entered = state_ == State::Active;
        if (entered && !alu(p)) return false;
        if (type == 10 && !pop(1)) return false;
        if (type == 11 && !pop(2)) return false;
        if (type == 13 || type == 14) {
          if (!nested) return fail("loop exit outside a loop");
          if (entered) leave(type == 13 ? State::LeftTurn : State::LeftLoop);
        }
        if (type == 15 && !other_side()) return false;
        continue;
      }
      if (p.cf() < 32 && (p.b & (3u << 8))) return fail("conditional control flow");
      const bool active = state_ == State::Active;
      switch (p.cf()) {
        case 0: break;
        case 10: break;                          // JUMP over code that is skipped anyway
        case 11: if (!push()) return false; break;
        case 13: if (!other_side()) return false; break;
        case 14: if (!pop(p.b & 7)) return false; break;
        case 6:
          if (nested == loops.size()) return fail("loops nested too deep");
          if (!push()) return false;
          loops[nested++] = {instruction, depth_};
          if (!active) state_ = State::LeftLoop;
          break;
        case 5: {
          if (!nested || loops[nested - 1].depth != depth_) return fail("unmatched loop end");
          if (p.a != loops[nested - 1].start + 1) return fail("loop end goes somewhere else");
          if (state_ == State::LeftTurn) state_ = State::Active;
          if (state_ == State::Active) { instruction = loops[nested - 1].start; break; }
          --nested;
          state_ = stack_[--depth_];
          break;
        }
        case 8: case 9:
          if (!nested) return fail("loop exit outside a loop");
          if (active) state_ = p.cf() == 8 ? State::LeftTurn : State::LeftLoop;
          break;
        case 19:
          if (stage_) return fail("pixel shader fetch call");
          if (active && !fetch()) return false;
          break;
        case 32: case 33: case 34: case 35:
          if (active && !stream_out(p)) return false;
          break;
        case 39: case 40:
          if (active && !export_value(p, out)) return false;
          break;
        case 1: if (active && !texture(p)) return false; break;
        case 2: case 3: if (active && !fetch_block(p)) return false; break;
        default: return fail("unsupported control flow");
      }
      if (p.end()) return depth_ || nested ? fail("program ends inside a branch") : true;
    }
    return fail("unterminated or oversized program");
  }
};
}  // namespace gfx::latte
