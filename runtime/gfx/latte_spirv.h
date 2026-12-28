// Turns the game's Latte shader programs into SPIR-V, the form a Vulkan driver takes. It accepts what the interpreter in
// latte_shader.h accepts and gives the same results: tests/gfx runs both on the same drawings.
//
// Everything the shader reads besides textures comes from one storage buffer of 32-bit words. The push constant is the
// word where this draw's table starts; Table says what is in it.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "latte_shader.h"
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

namespace gfx::latte {
enum Table : unsigned {                         // word offsets in the table
  VERTEX_BUFFERS = 0,                           // 16: where each buffer starts, in bytes from the start of the storage buffer
  VERTEX_BLOCKS = 16, PIXEL_BLOCKS = 32,        // 16 each: where each uniform block starts, in words
  VERTEX_REGISTERS = 48, PIXEL_REGISTERS = 49,  // where the 1024 uniform registers start, in words
  ALPHA_REFERENCE = 50,
  // For streamed vertices: the corners in order as words (or 0 when they simply count up), the first one, how many in an
  // instance and in all, and where each stream buffer starts, in words
  STREAM_CORNERS = 51, STREAM_FIRST = 52, STREAM_COUNT = 53, STREAM_TOTAL = 54, STREAM_BUFFERS = 55,
  POINT_SIZE = 60, TABLE_WORDS = 61
};
constexpr unsigned STREAM_GROUP = 64;           // vertices a compute group works out
struct PixelInputs {                            // how the two shaders are joined
  unsigned count = 0;
  std::array<uint8_t, 16> parameter{}, how{};    // which vertex output; 1: from the first corner only, 2: without perspective
};
struct Translation {
  std::vector<uint32_t> code;
  const char* fault = nullptr;
  // How much of each uniform block it reads for certain. Two words come before the block: zero, and how many it has.
  std::array<uint32_t, 16> block_words{};
  std::bitset<16> blocks, buffers, indexed;     // indexed: blocks read at places only the shader knows
  std::bitset<1024> registers;
  // The ways it reads textures, each with a binding of its own, from 1 on. The same texture through two samplers, with a
  // comparison and without, or by FETCH4, which takes the channels as they are stored, is there more than once.
  // sampled: the sampler matters. screen: what is added to a level that would come from the screen, in a vertex program.
  struct Use { uint8_t image = 0, sampler = 0; bool compared = false, four = false, sampled = false; float screen = -INFINITY; };
  static constexpr unsigned most_uses = 18;
  std::vector<Use> uses;
  unsigned exported = 0;                        // pixel colors it writes
  unsigned streams = 0;                         // stream buffers it writes
  std::array<std::bitset<256>, 4> stream_words; // which words of a vertex's part it always writes
};

class Translator {
public:
  bool assume = false;                           // see Shader::assume
  unsigned coarse = 0;                           // targets with signs in 10, 10, 10 and 2 bits that are drawn in a wider format
  bool points = false;                           // for a vertex shader: it draws points
  explicit Translator(const DrawPacket& packet, unsigned stage)
      : packet_(packet), stage_(stage), program_(packet.draw.shaders[stage].program) {}
  Translation vertex(bool half_depth) { half_ = half_depth; return finish(); }
  // The same program as a compute shader that writes the vertices it streams out and draws nothing. Strides are in bytes.
  Translation stream(const std::array<uint32_t, 4>& strides) { streaming_ = true; strides_ = strides; return finish(); }
  // Not a program of the game: corners that are ready, one after another from VERTEX_BUFFERS, there in words. Each is a
  // place and then as many inputs of the pixel shader, four words each.
  Translation ready(unsigned inputs) {
    ready_ = half_ = true; inputs_.count = inputs;
    for (unsigned i = 0; i < inputs; ++i) inputs_.parameter[i] = uint8_t(i);
    return finish();
  }
  // wanted: color targets that must be written. alpha: comparison for the alpha test, or 8 for none.
  Translation pixel(const PixelInputs& inputs, unsigned wanted, unsigned alpha) { inputs_ = inputs; wanted_ = wanted; alpha_ = alpha; return finish(); }

private:
  using Id = uint32_t;
  using Words = std::vector<uint32_t>;
  const DrawPacket& packet_;
  unsigned stage_;
  Program program_;
  bool half_ = false, streaming_ = false, ready_ = false;
  std::array<uint32_t, 4> strides_{};
  Id stream_index_ = 0, stream_end_ = 0;
  PixelInputs inputs_;
  unsigned wanted_ = 0, alpha_ = 8;
  Translation out_;
  Id next_ = 1;
  Words marks_, types_, locals_, body_, interface_;
  std::map<Words, Id> known_;

  // ---- SPIR-V words ----
  static void put(Words& to, unsigned op, std::initializer_list<uint32_t> w) { to.push_back(uint32_t(w.size() + 1) << 16 | op); to.insert(to.end(), w); }
  Id declare(unsigned op, std::initializer_list<uint32_t> w) {       // a type: the result comes first
    Words key{op}; key.insert(key.end(), w);
    auto& id = known_[key];
    if (id) return id;
    id = next_++;
    types_.push_back(uint32_t(w.size() + 2) << 16 | op); types_.push_back(id); types_.insert(types_.end(), w);
    return id;
  }
  Id literal(Id type, uint32_t v) {
    auto& id = known_[Words{43, type, v}];
    if (!id) { id = next_++; put(types_, 43, {type, id, v}); }
    return id;
  }
  Id void_() { return declare(19, {}); }
  Id bool_() { return declare(20, {}); }
  Id uint_() { return declare(21, {32, 0}); }
  Id float_() { return declare(22, {32}); }
  Id vector_(unsigned n) { return declare(23, {float_(), n}); }
  Id pointer(unsigned storage, Id type) { return declare(32, {storage, type}); }
  Id u(uint32_t v) { return literal(uint_(), v); }
  Id f(float v) { return literal(float_(), std::bit_cast<uint32_t>(v)); }
  Id truth(bool v) {
    auto& id = known_[Words{v ? 41u : 42u}];
    if (!id) { id = next_++; put(types_, v ? 41 : 42, {bool_(), id}); }
    return id;
  }
  Id make(unsigned op, Id type, std::initializer_list<uint32_t> w) {
    const Id id = next_++;
    body_.push_back(uint32_t(w.size() + 3) << 16 | op); body_.push_back(type); body_.push_back(id); body_.insert(body_.end(), w);
    return id;
  }
  Id make_from(unsigned op, Id type, const Words& w) {
    const Id id = next_++;
    body_.push_back(uint32_t(w.size() + 3) << 16 | op); body_.push_back(type); body_.push_back(id); body_.insert(body_.end(), w.begin(), w.end());
    return id;
  }
  Id math_ = 0;
  Id extra(unsigned op, Id type, std::initializer_list<uint32_t> w) {
    const Id id = next_++;
    body_.push_back(uint32_t(w.size() + 5) << 16 | 12); body_.insert(body_.end(), {type, id, math_, op}); body_.insert(body_.end(), w);
    return id;
  }
  Id global(unsigned storage, Id type, Id start = 0) {
    const Id p = pointer(storage, type), id = next_++;
    if (start) put(types_, 59, {p, id, storage, start}); else put(types_, 59, {p, id, storage});
    if (storage == 1 || storage == 3) interface_.push_back(id);
    return id;
  }
  Id local(Id type, Id start) { const Id p = pointer(7, type), id = next_++; put(locals_, 59, {p, id, 7, start}); return id; }
  Id load(Id type, Id from) { return make(61, type, {from}); }
  void store(Id to, Id v) { put(body_, 62, {to, v}); }
  void decorate(Id id, std::initializer_list<uint32_t> w) { marks_.push_back(uint32_t(w.size() + 2) << 16 | 71); marks_.push_back(id); marks_.insert(marks_.end(), w); }
  Id label() { return next_++; }
  void open(Id l) { put(body_, 248, {l}); }
  void go(Id l) { put(body_, 249, {l}); }

  // ---- values: every register is a plain word ----
  Id as_float(Id v) { return make(124, float_(), {v}); }
  Id as_word(Id v) { return make(124, uint_(), {v}); }
  Id add(Id a, Id b) { return make(128, uint_(), {a, b}); }
  Id sub(Id a, Id b) { return make(130, uint_(), {a, b}); }
  Id choose(Id type, Id when, Id a, Id b) { return make(169, type, {when, a, b}); }
  Id exact(unsigned op, Id a, Id b) { const Id r = make(op, float_(), {a, b}); decorate(r, {42}); return r; }   // never fused with another
  Id memory_ = 0, base_ = 0;
  Id word_at(Id index) { return load(uint_(), make(65, pointer(12, uint_()), {memory_, u(0), index})); }
  Id table(unsigned at) { return word_at(add(base_, u(at))); }
  std::map<unsigned, Id> starts_;                // table entries, read once at the start of the program
  Id start_of(unsigned entry) { return load(uint_(), starts_[entry] ? starts_[entry] : (starts_[entry] = local(uint_(), u(0)))); }
  std::array<Id, 512> registers_{};
  Id reg(unsigned gpr, unsigned part) { auto& r = registers_[gpr * 4 + part]; if (!r) r = local(uint_(), u(0)); return r; }
  Id read(unsigned gpr, unsigned part) { return load(uint_(), reg(gpr, part)); }

  bool fail(const char* why) { if (!out_.fault) out_.fault = why; return false; }

  // ---- branches: the same states as the interpreter ----
  Id state_ = 0, predicate_ = 0, killed_ = 0;
  std::array<Id, 32> stack_{};
  std::array<Id, 4> address_{};
  unsigned depth_ = 0, deciding_ = 0;             // deciding: a branch at the outermost level changed the state
  enum { ACTIVE, INACTIVE, LEFT_TURN, LEFT_LOOP };
  struct Loop { uint32_t start; unsigned depth; Id head, next, done; };
  std::vector<Loop> loops_;
  Id is(unsigned what) { return make(170, bool_(), {load(uint_(), state_), u(what)}); }
  template <typename F> bool guarded(F make_code) {
    if (!depth_ && loops_.empty() && !deciding_) return make_code();
    const Id yes = label(), after = label(), when = is(ACTIVE);
    put(body_, 247, {after, 0}); put(body_, 250, {when, yes, after});
    open(yes);
    if (!make_code()) return false;
    go(after); open(after);
    return true;
  }
  bool push() {
    if (depth_ == stack_.size()) return fail("branch stack is full");
    if (!stack_[depth_]) stack_[depth_] = local(uint_(), u(ACTIVE));
    store(stack_[depth_++], load(uint_(), state_));
    return true;
  }
  bool pop(unsigned count) {
    if (count > depth_) return fail("branch stack is empty");
    if (!count) return true;
    depth_ -= count;
    const Id now = load(uint_(), state_), left = make(172, bool_(), {now, u(INACTIVE)});
    store(state_, choose(uint_(), left, now, load(uint_(), stack_[depth_])));
    return true;
  }
  bool other_side() {
    if (!depth_) return fail("ELSE without a branch");
    const Id now = load(uint_(), state_), outer = make(170, bool_(), {load(uint_(), stack_[depth_ - 1]), u(ACTIVE)});
    const Id either = make(167, bool_(), {outer, make(176, bool_(), {now, u(LEFT_TURN)})});     // active or inactive
    store(state_, choose(uint_(), either, make(198, uint_(), {now, u(1)}), now));
    return true;
  }

  // ---- operands and ALU, in the order of latte_shader.h ----
  Id block_word(unsigned block, Id row, unsigned part, uint32_t certain, bool indexed) {
    out_.blocks.set(block);
    if (indexed) out_.indexed.set(block);
    out_.block_words[block] = std::max(out_.block_words[block], certain);
    const Id start = start_of((stage_ ? PIXEL_BLOCKS : VERTEX_BLOCKS) + block), at = add(make(196, uint_(), {row, u(2)}), u(part));
    if (!indexed) return word_at(add(start, at));
    // Before the block: a zero, which is what a place outside of it reads, and its size
    const Id inside = make(176, bool_(), {at, word_at(sub(start, u(1)))});
    return word_at(choose(uint_(), inside, add(start, at), sub(start, u(2))));
  }
  // A register whose number is worked out, as for a table of constants: whichever of the program's own has it. The rest is
  // zero here, and refused by the interpreter.
  Id moved_register(unsigned gpr, Id by, unsigned part) {
    const auto* d = ppc::span(packet_.bindings.stages[stage_].descriptor, 4, false);
    const unsigned given = d ? guest(d) & 255 : 0, all = given ? std::min(given, 128u) : 128;      // SQ_PGM_RESOURCES.NUM_GPRS
    const Id number = add(u(gpr), by);
    Id v = u(0);
    for (unsigned i = 0; i < all; ++i) v = choose(uint_(), make(170, bool_(), {number, u(i)}), read(i, part), v);
    return v;
  }
  std::array<Id, 5> previous_{};
  Id operand(Pair clause, Pair op, uint32_t input, bool absolute, unsigned words, unsigned end) {
    const unsigned src = input & 511, part = input >> 10 & 3;
    const bool moved = input & 512;
    Id by = 0, v = 0;
    if (moved) {
      const unsigned which = op.a >> 26 & 7;
      if (which > 3 || !address_[which] || (src >= 192 && src < 256)) { fail("unsupported relative operand"); return 0; }
      by = load(uint_(), address_[which]);
    }
    if (src < 128) {
      v = moved ? moved_register(src, by, part) : read(src, part);
    } else if (src < 192) {
      const bool bank = src >= 160;
      const unsigned block = clause.a >> (bank ? 26 : 22) & 15, mode = bank ? clause.b & 3 : clause.a >> 30, start = clause.b >> (bank ? 10 : 2) & 255;
      if (!mode || mode == 3 || (src & 31) >= mode * 16) { fail("uniform block line not locked"); return 0; }
      const unsigned row = start * 16 + (src & 31);
      v = block_word(block, moved ? add(u(row), by) : u(row), part, moved ? 1 : row * 4 + part + 1, moved);
    } else if (src >= 256) {
      const unsigned row = src - 256;
      if (moved) out_.registers.set(); else out_.registers.set(row * 4 + part);
      const Id at = moved ? add(make(196, uint_(), {by, u(2)}), u(row * 4 + part)) : u(row * 4 + part);
      v = word_at(add(start_of(stage_ ? PIXEL_REGISTERS : VERTEX_REGISTERS), at));
    } else if (src == 248) v = u(0);
    else if (src == 249) v = u(0x3F800000);
    else if (src == 250) v = u(1);
    else if (src == 251) v = u(~0u);
    else if (src == 252) v = u(0x3F000000);
    else if (src == 253 && words + part / 2 < end) { const auto pair = program_.read(words + part / 2); v = u(part & 1 ? pair.b : pair.a); }
    else if (src == 254) v = previous_[part];
    else if (src == 255) v = previous_[4];
    if (!v) { fail("invalid ALU input or unbound uniform"); return 0; }
    if (absolute) v = as_word(extra(4, float_(), {as_float(v)}));
    if (input & 4096) v = as_word(make(127, float_(), {as_float(v)}));
    return v;
  }
  // The chip's old multiplication: zero times anything is zero, infinity included.
  Id times(Id a, Id b) {
    const Id zero = make(166, bool_(), {make(180, bool_(), {a, f(0)}), make(180, bool_(), {b, f(0)})});
    return choose(float_(), zero, f(0), exact(133, a, b));
  }
  static bool scalar_only(Pair p) { const unsigned op = p.op2(); return !p.op3() && ((op >= 97 && op <= 111) || (op >= 115 && op <= 121)); }
  static bool one_input(unsigned op) { return op == 25 || (op >= 16 && op <= 22) || op == 24 || op == 51 || (op >= 97 && op <= 111) || op == 121; }
  Id compare(unsigned rule, unsigned kind, Id a, Id b) {             // rule: equal, greater, not less, different. kind: float, signed, unsigned
    static constexpr unsigned ops[3][4] = {{180, 186, 190, 183}, {170, 173, 175, 171}, {170, 172, 174, 171}};
    return make(ops[kind][rule], bool_(), {a, b});
  }
  bool alu(Pair clause, bool& decides) {
    if (clause.alu_type() == 12 || (clause.b & (1u << 25)) || !program_.contains(clause)) return fail("unsupported or truncated ALU clause");
    previous_ = {};
    const unsigned end = clause.clause() + clause.units();
    for (unsigned i = clause.clause(); i < end;) {
      if (decides) return fail("ALU group after a branch decision");
      std::array<Pair, 5> ops;
      std::array<unsigned, 5> unit{};
      std::array<Id, 5> value{}, chosen{};                            // chosen: write only when this holds
      unsigned count = 0, words = 0, used = 0, reduce = 0, reduction = 0, nothing = 0;
      for (;;) {
        if (i == end || count == ops.size()) return fail("unterminated ALU group");
        const auto p = ops[count++] = program_.read(i++);
        words = std::max(words, p.literals());
        if (p.last()) break;
      }
      if (words > end - i) return fail("truncated ALU literals");
      Id next_state = 0, next_predicate = 0;
      std::array<Id, 4> next_address{};
      for (unsigned j = 0; j < count; ++j) {
        const auto p = ops[j];
        const bool three = p.op3();
        const unsigned lane = p.b >> 29 & 3, op = three ? p.op3() : p.op2(), selected = p.a >> 29 & 3;
        const bool decision = !three && ((op >= 30 && op <= 35) || (op >= 66 && op <= 69));
        if ((p.b & (1u << 28)) || selected == 1 || (!three && (p.b & 12) && !decision)) return fail("relative ALU write or unsupported predicate use");
        if (!three && op == 26) { nothing |= 1u << j; continue; }
        unit[j] = scalar_only(p) || (used >> lane & 1) ? 4 : lane;
        if (used >> unit[j] & 1) return fail("two operations for one ALU unit");
        used |= 1u << unit[j];
        if (selected) {
          if (!predicate_) return fail("predicate never set");
          const Id holds = load(bool_(), predicate_);
          chosen[j] = selected == 3 ? holds : make(168, bool_(), {holds});
          if (!three && (decision || op == 21 || op == 22 || op == 24 || (op >= 44 && op <= 47) || (op >= 64 && op <= 73))) return fail("unsupported operation under a predicate");
        }
        const bool alone = !three && one_input(op);
        const Id ua = operand(clause, p, p.a, !three && (p.b & 1), i, end);
        const Id ub = alone ? u(0) : operand(clause, p, p.a >> 13, !three && (p.b & 2), i, end);
        if (!ua || !ub) return false;
        Id r = 0;                                                    // the result as a word
        auto fa = [&] { return as_float(ua); };
        auto fb = [&] { return as_float(ub); };
        auto real = [&](Id v) { r = as_word(v); };
        auto flag = [&](Id when) { real(choose(float_(), when, f(1), f(0))); };
        auto mask = [&](Id when) { r = choose(uint_(), when, u(~0u), u(0)); };
        if (three) {
          const Id uc = operand(clause, p, p.b, false, i, end);
          if (!uc) return false;
          if (op >= 16 && op <= 23) {
            const Id product = op < 20 ? times(fa(), fb()) : exact(133, fa(), fb());
            Id sum = exact(129, product, as_float(uc));
            constexpr float after[] = {1, 2, 4, .5f};
            if (op & 3) sum = exact(133, sum, f(after[op & 3]));
            real(sum);
          } else if (op >= 24 && op <= 26) r = choose(uint_(), compare(op - 24, 0, fa(), f(0)), ub, uc);
          else if (op >= 28 && op <= 30) r = choose(uint_(), compare(op - 28, 1, ua, u(0)), ub, uc);
          else return fail(unsupported_op(true, op));
        } else if (decision) {
          const Id when = op < 32 ? compare(op - 29, 2, ua, ub) : op < 36 ? compare(op - 32, 0, fa(), fb()) : compare(op - 66, 1, ua, ub);
          if (p.b & 16) return fail("register result of a predicate");
          r = u(0);
          if (p.b & 8) next_predicate = when;
          if (p.b & 4) {
            if (decides) return fail("two branch decisions in a group");
            decides = true;
            next_state = choose(uint_(), when, u(ACTIVE), u(INACTIVE));
          }
        } else switch (op) {
          case 0: real(exact(129, fa(), fb())); break;
          case 1: real(times(fa(), fb())); break;
          case 2: real(exact(133, fa(), fb())); break;
          case 3: case 5: real(extra(40, float_(), {fa(), fb()})); break;
          case 4: case 6: real(extra(37, float_(), {fa(), fb()})); break;
          case 8: case 9: case 10: case 11: flag(compare(op - 8, 0, fa(), fb())); break;
          case 12: case 13: case 14: case 15: mask(compare(op - 12, 0, fa(), fb())); break;
          case 16: { const Id a = fa(); real(exact(131, a, extra(8, float_(), {a}))); break; }
          case 17: real(extra(3, float_(), {fa()})); break;
          case 18: real(extra(9, float_(), {fa()})); break;
          case 19: real(extra(2, float_(), {fa()})); break;
          case 20: real(extra(8, float_(), {fa()})); break;
          case 21: case 22: case 24: {
            if ((p.b & 16) || unit[j] == 4) return fail("general result of an address operation");
            Id v = ua;
            if (op == 24) v = extra(45, uint_(), {v, u(uint32_t(-256)), u(255)});
            else v = make(110, uint_(), {extra(43, float_(), {extra(op == 22 ? 8 : 2, float_(), {fa()}), f(-256), f(255)})});
            next_address[lane] = v;
            r = u(0);
            break;
          }
          case 25: r = ua; break;
          case 44: case 45: case 46: case 47: case 64: case 65: case 70: case 71: case 72: case 73: {
            if (!stage_) return fail("pixel kill outside a pixel shader");
            const Id when = op < 48 ? compare(op - 44, 0, fa(), fb()) : op < 66 ? compare(op - 63, 2, ua, ub) : compare(op - 70, 1, ua, ub);
            store(killed_, make(166, bool_(), {load(bool_(), killed_), when}));
            flag(when);
            break;
          }
          case 48: r = make(199, uint_(), {ua, ub}); break;
          case 49: r = make(197, uint_(), {ua, ub}); break;
          case 50: r = make(198, uint_(), {ua, ub}); break;
          case 51: r = make(200, uint_(), {ua}); break;
          case 52: r = add(ua, ub); break;
          case 53: r = make(130, uint_(), {ua, ub}); break;
          case 54: r = extra(42, uint_(), {ua, ub}); break;
          case 55: r = extra(39, uint_(), {ua, ub}); break;
          case 56: r = extra(41, uint_(), {ua, ub}); break;
          case 57: r = extra(38, uint_(), {ua, ub}); break;
          case 58: case 59: case 60: case 61: mask(compare(op - 58, 1, ua, ub)); break;
          case 62: case 63: mask(compare(op - 61, 2, ua, ub)); break;
          case 80: case 81: case 82: case 83:
            if (unit[j] == 4 || (reduce && reduction != op)) return fail("mixed four-part ALU operation");
            real(op == 80 ? times(fa(), fb()) : op == 81 ? exact(133, fa(), fb()) : fa());
            reduction = op; ++reduce;
            break;
          case 97: real(extra(29, float_(), {fa()})); break;
          case 98: real(limited(extra(30, float_(), {fa()}), false)); break;
          case 99: real(extra(30, float_(), {fa()})); break;
          case 100: case 101: case 102: { const Id v = make(136, float_(), {f(1), fa()}); real(op == 102 ? v : limited(v, op == 101)); break; }
          case 103: case 104: case 105: { const Id v = make(136, float_(), {f(1), extra(31, float_(), {fa()})}); real(op == 105 ? v : limited(v, op == 104)); break; }
          case 106: real(extra(31, float_(), {fa()})); break;
          case 107: {
            const Id a = fa(), inside = extra(81, float_(), {a, f(-2147483648.f), f(2147483520.f)});
            r = choose(uint_(), make(190, bool_(), {a, f(2147483648.f)}), u(0x7FFFFFFF), make(110, uint_(), {inside}));
            break;
          }
          case 108: {
            // Some drivers turn a comparison mask converted with OpConvertSToF
            // into +1. Convert the unsigned magnitude, then restore the sign.
            // Unsigned subtraction also handles INT_MIN without overflow.
            const Id sign = make(195, uint_(), {ua, u(31)});
            const Id magnitude = make(130, uint_(), {make(198, uint_(), {ua, sign}), sign});
            const Id bits = as_word(make(112, float_(), {magnitude}));
            r = make(197, uint_(), {bits, make(199, uint_(), {ua, u(0x80000000u)})});
            break;
          }
          case 109: real(make(112, float_(), {ua})); break;
          case 110: case 111: {                                      // whole turns do not matter: take them away before the multiplication
            const Id a = fa(), part = exact(131, a, extra(2, float_(), {a}));
            real(sine(op == 110 ? part : exact(131, f(.25f), extra(4, float_(), {part}))));
            break;
          }
          case 112: r = make(195, uint_(), {ua, make(199, uint_(), {ub, u(31)})}); break;
          case 113: r = make(194, uint_(), {ua, make(199, uint_(), {ub, u(31)})}); break;
          case 114: r = make(196, uint_(), {ua, make(199, uint_(), {ub, u(31)})}); break;
          case 115: case 117: r = make(132, uint_(), {ua, ub}); break;
          case 116: case 118: r = high_word(ua, ub, op == 116); break;
          case 121: {
            const Id a = fa(), inside = extra(81, float_(), {a, f(0), f(4294967040.f)});
            r = choose(uint_(), make(190, bool_(), {a, f(4294967296.f)}), u(~0u), make(109, uint_(), {inside}));
            break;
          }
          default: return fail(unsupported_op(false, op));
        }
        value[unit[j]] = r;
      }
      if (reduce && reduction == 82) {
        if (reduce != 4) return fail("incomplete four-part ALU operation");
        project(value);
      } else if (reduce) {
        if (reduce != 4) return fail("incomplete four-part ALU operation");
        auto join = [&](Id a, Id b) { return reduction == 83 ? extra(40, float_(), {a, b}) : exact(129, a, b); };
        const Id low = join(as_float(value[0]), as_float(value[1])), high = join(as_float(value[2]), as_float(value[3]));
        const Id total = as_word(join(low, high));
        for (unsigned k = 0; k < 4; ++k) value[k] = total;
      }
      for (unsigned j = 0; j < count; ++j) {
        const auto p = ops[j];
        if (nothing >> j & 1) continue;
        Id& v = value[unit[j]];
        const unsigned scale = p.op3() ? 0 : p.b >> 5 & 3;
        constexpr float by[] = {1, 2, 4, .5f};
        if (scale) v = as_word(exact(133, as_float(v), f(by[scale])));
        if (p.b >> 31) v = as_word(extra(81, float_(), {as_float(v), f(0), f(1)}));
        if (p.op3() || (p.b & 16)) {
          const Id to = reg(p.b >> 21 & 127, p.b >> 29 & 3);
          store(to, chosen[j] ? choose(uint_(), chosen[j], v, load(uint_(), to)) : v);
        }
      }
      previous_ = value;
      if (next_predicate) { if (!predicate_) predicate_ = local(bool_(), truth(false)); store(predicate_, next_predicate); }
      if (next_state) store(state_, next_state);
      for (unsigned k = 0; k < 4; ++k) if (next_address[k]) { if (!address_[k]) address_[k] = local(uint_(), u(0)); store(address_[k], next_address[k]); }
      i += words;
    }
    return true;
  }
  // The CUBE instruction: see Sampler::project. In: z, z, x, y. Out: t, s, twice the longest part, face.
  void project(std::array<Id, 5>& value) {
    const Id x = as_float(value[2]), y = as_float(value[3]), z = as_float(value[0]);
    auto size = [&](Id v) { return extra(4, float_(), {v}); };
    auto less = [&](Id v) { return make(184, bool_(), {v, f(0)}); };
    auto minus = [&](Id v) { return make(127, float_(), {v}); };
    auto pick = [&](Id when, Id a, Id b) { return choose(float_(), when, a, b); };
    const Id ax = size(x), ay = size(y), az = size(z);
    const Id on_z = make(167, bool_(), {make(190, bool_(), {az, ax}), make(190, bool_(), {az, ay})}), on_y = make(190, bool_(), {ay, ax});
    const Id nx = less(x), ny = less(y), nz = less(z);
    const Id t = pick(on_z, minus(y), pick(on_y, pick(ny, minus(z), z), minus(y)));
    const Id s = pick(on_z, pick(nz, minus(x), x), pick(on_y, x, pick(nx, z, minus(z))));
    const Id major = pick(on_z, z, pick(on_y, y, x));
    const Id face = pick(on_z, pick(nz, f(5), f(4)), pick(on_y, pick(ny, f(3), f(2)), pick(nx, f(1), f(0))));
    value[0] = as_word(t); value[1] = as_word(s); value[2] = as_word(make(133, float_(), {major, f(2)})); value[3] = as_word(face);
  }
  // From a place on a face, as shaders make it, to a direction: see Sampler::direction.
  Id direction(Id across, Id down, Id side) {
    const Id a = exact(131, exact(133, across, f(2)), f(3)), b = exact(131, exact(133, down, f(2)), f(3));
    const Id face = make(109, uint_(), {extra(81, float_(), {extra(8, float_(), {exact(129, side, f(.5f))}), f(0), f(5)})});
    const Id m = choose(float_(), make(170, bool_(), {make(199, uint_(), {face, u(1)}), u(0)}), f(1), f(-1));
    const Id minus_b = make(127, float_(), {b}), along = exact(133, m, a);
    const Id on_x = make(176, bool_(), {face, u(2)}), on_y = make(176, bool_(), {face, u(4)});
    const Id x = choose(float_(), on_x, m, choose(float_(), on_y, a, along));
    const Id y = choose(float_(), on_x, minus_b, choose(float_(), on_y, m, minus_b));
    const Id z = choose(float_(), on_x, make(127, float_(), {along}), choose(float_(), on_y, exact(133, m, b), m));
    return make(80, vector_(3), {x, y, z});
  }
  // The upper half of a product, from products that fit in a word. SPIR-V has an instruction for it, but on Windows an
  // Intel UHD 630 disagreed in the three programs of tests/gfx/shaders.cpp whose results went through it.
  Id high_word(Id a, Id b, bool sign) {
    auto low = [&](Id v) { return make(199, uint_(), {v, u(0xFFFF)}); };
    auto high = [&](Id v) { return make(194, uint_(), {v, u(16)}); };
    auto product = [&](Id x, Id y) { return make(132, uint_(), {x, y}); };
    const Id al = low(a), ah = high(a), bl = low(b), bh = high(b);
    const Id one = add(product(ah, bl), high(product(al, bl))), two = add(product(al, bh), low(one));
    Id r = add(add(product(ah, bh), high(one)), high(two));
    if (sign) for (const auto& [x, y] : {std::pair{a, b}, std::pair{b, a}})
      r = make(130, uint_(), {r, make(199, uint_(), {make(195, uint_(), {x, u(31)}), y})});       // a negative one counts 2^32 too much
    return r;
  }
  // Sine of an angle in turns. Worked out here: drivers may be off by 2^-11, and each in its own way.
  // Take away half turns, then the usual series for up to a quarter turn. The rest of it is below 1e-7.
  Id sine(Id turns) {
    const Id half = extra(2, float_(), {exact(133, turns, f(2))}), rest = exact(131, turns, exact(133, half, f(.5f)));
    const Id x = exact(133, rest, f(6.28318530718f)), xx = exact(133, x, x);
    constexpr float series[] = {-2.5052108385e-8f, 2.7557319224e-6f, -1.9841269841e-4f, 8.3333333333e-3f, -1.6666666667e-1f};
    Id sum = f(series[0]);
    for (unsigned i = 1; i < 5; ++i) sum = exact(129, exact(133, sum, xx), f(series[i]));
    const Id s = exact(129, exact(133, exact(133, sum, xx), x), x);
    return choose(float_(), make(180, bool_(), {half, f(0)}), s, make(127, float_(), {s}));
  }
  Id limited(Id v, bool to_zero) {
    if (!to_zero) return extra(43, float_(), {v, f(-3.402823466e38f), f(3.402823466e38f)});
    return choose(float_(), make(157, bool_(), {v}), f(0), v);
  }
  static const char* unsupported_op(bool three, unsigned op) { return unsupported(three, op); }

  // ---- vertex inputs ----
  // Four bytes from any address, first byte lowest.
  Id bytes_at(Id at, bool aligned) {
    const Id index = make(194, uint_(), {at, u(2)}), low = word_at(index);
    if (aligned) return low;
    const Id shift = make(196, uint_(), {make(199, uint_(), {at, u(3)}), u(3)}), high = word_at(add(index, u(1)));
    const Id rest = make(196, uint_(), {make(196, uint_(), {high, u(1)}), make(130, uint_(), {u(31), shift})});       // two steps: a shift by 32 is not allowed
    return make(197, uint_(), {make(194, uint_(), {low, shift}), rest});
  }
  Id reversed(Id v) {
    auto part = [&](unsigned right, uint32_t keep, unsigned left) {
      Id x = right ? make(194, uint_(), {v, u(right)}) : v;
      x = make(199, uint_(), {x, u(keep)});
      return left ? make(196, uint_(), {x, u(left)}) : x;
    };
    const Id a = make(197, uint_(), {part(24, 255, 0), part(8, 0xFF00, 0)}), b = make(197, uint_(), {part(0, 0xFF00, 8), part(0, 255, 24)});
    return make(197, uint_(), {a, b});
  }
  Id vertex_index_ = 0, instance_index_ = 0;
  bool fetch() {
    const auto* d = ppc::span(packet_.bindings.stages[0].descriptor, 0x134, false);
    if (!d) return fail("unmapped vertex shader descriptor");
    auto guest = [](const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return ppc::swapped(v); };
    const unsigned n = guest(d + 0x40);
    if (!n || n > 32) return fail("unsupported vertex semantic count");
    for (unsigned semantic = 0; semantic < n; ++semantic) {
      const uint32_t location = guest(d + 0x44 + 4 * semantic) & 255;
      if (location == 255) continue;
      const DrawPacket::Attribute* src = nullptr;
      for (const auto& in : packet_.draw.inputs) if (in.bytes && in.location == location) {
        if (src) return fail("ambiguous vertex semantic");
        src = &in;
      }
      if (!src && assume) { for (unsigned k = 0; k < 4; ++k) store(reg(semantic + 1, k), u(0)); continue; }
      if (!src || src->slot >= DrawPacket::slots) return fail("unbound vertex semantic");
      const auto format = VertexFormat::of(src->format);
      if (!format.supports(src->endian)) return fail("unsupported vertex input format or byte order");
      const uint32_t stride = packet_.bindings.buffers[src->slot].stride;
      out_.buffers.set(src->slot);
      Id element = vertex_index_;
      if (src->divisor) element = src->divisor == 1 ? instance_index_ : make(134, uint_(), {instance_index_, u(src->divisor)});
      const Id at = add(add(start_of(VERTEX_BUFFERS + src->slot), make(132, uint_(), {element, u(stride)})), u(src->offset));
      const bool aligned = !(stride & 3) && !(src->offset & 3);
      std::array<Id, 4> raw{};
      std::array<Id, 4> words{};
      auto word = [&](unsigned k) { if (!words[k]) words[k] = bytes_at(k ? add(at, u(k * 4)) : at, aligned); return words[k]; };
      for (unsigned k = 0; k < format.parts; ++k) {
        Id v;
        unsigned width = format.bits;
        if (format.bits == 32) { v = word(k); if (format.swapped(src->endian)) v = reversed(v); }
        else if (format.bits == 8) v = field(word(0), (k ^ VertexFormat::flip(src->endian)) * 8, 8);
        else if (format.bits == 16) {
          v = word(k / 2);
          const Id low = field(v, k % 2 * 16, 8), high = field(v, k % 2 * 16 + 8, 8);
          v = format.swapped(src->endian) ? join16(high, low) : join16(low, high);
        } else { width = k == 3 ? 2 : 10; v = format.swapped(src->endian) ? reversed(word(0)) : word(0); v = field(v, k * 10, width); }
        if (format.real) { if (format.bits == 16) v = as_word(make(81, float_(), {extra(62, vector_(2), {v}), 0})); }
        else {
          if (format.sign && width < 32) v = make(195, uint_(), {make(196, uint_(), {v, u(32 - width)}), u(32 - width)});
          if (!format.integer) {
            Id real = make(format.sign ? 111 : 112, float_(), {v});
            if (!format.scaled) real = make(136, float_(), {real, f(float((1u << (width - format.sign)) - 1))});
            if (format.sign && !format.scaled) real = extra(40, float_(), {real, f(-1)});
            v = as_word(real);
          }
        }
        raw[k] = v;
      }
      for (unsigned k = 0; k < 4; ++k) {
        const unsigned channel = src->channels >> (24 - k * 8) & 7;
        const Id v = channel < 4 ? raw[channel] : channel == 5 ? u(0x3F800000) : u(0);
        if (v) store(reg(semantic + 1, k), v);
      }
    }
    return true;
  }
  Id field(Id v, unsigned at, unsigned width) {
    if (at) v = make(194, uint_(), {v, u(at)});
    return at + width == 32 ? v : make(199, uint_(), {v, u((1u << width) - 1)});
  }
  Id join16(Id low, Id high) { return make(197, uint_(), {low, make(196, uint_(), {high, u(8)})}); }

  // ---- everything else ----
  bool fetch_block(Pair clause) {
    if (!program_.contains(clause)) return fail("truncated vertex fetch clause");
    for (unsigned i = 0; i < clause.units(); i += 2) if (!fetch_one(program_.read(clause.a + i), program_.read(clause.a + i + 1).a)) return false;
    return true;
  }
  bool fetch_one(Pair op, uint32_t last) {
      const unsigned block = (op.a >> 8 & 255) - 0x80;
      if ((op.a & 31) || (op.a >> 5 & 3) != 2 || (op.a >> 23 & 1) || (op.b & 0x80) || !(op.b >> 21 & 1) || block >= DrawPacket::slots || last & 0x130000 || last & 3)
        return fail("unsupported vertex fetch in a shader");
      const Id row = read(op.a >> 16 & 127, op.a >> 24 & 3);
      const unsigned first = (last & 65535) / 4;
      std::array<Id, 4> v;
      for (unsigned k = 0; k < 4; ++k) v[k] = block_word(block, row, first + k, 1, true);
      assign(op.b & 127, op.b >> 9, v);
    return true;
  }
  void assign(unsigned gpr, uint32_t swizzle, const std::array<Id, 4>& v) {
    for (unsigned k = 0; k < 4; ++k) {
      const unsigned channel = swizzle >> (3 * k) & 7;
      if (channel < 6) store(reg(gpr, k), channel < 4 ? v[channel] : channel == 5 ? u(0x3F800000) : u(0));
    }
  }
  std::array<Id, Translation::most_uses> images_{};
  // Which of the bindings an instruction takes. Texels by number and sizes do not need a sampler, so they go with any other.
  Translation::Use* use_of(const TextureOp& op) {
    const bool size = op.opcode == TextureOp::SIZE, plain = size || op.opcode == TextureOp::LOAD, four = op.opcode == TextureOp::FOUR;
    for (auto& u : out_.uses) if (u.image == op.image) {
      if (plain ? size || (!u.compared && !u.four) : u.compared == op.compared && u.four == four && (u.sampler == op.sampler || !u.sampled)) {
        if (!plain) { u.sampler = uint8_t(op.sampler); u.sampled = true; }
        return &u;
      }
    }
    if (out_.uses.size() == Translation::most_uses) { fail("more textures and samplers together than bindings"); return nullptr; }
    return &out_.uses.emplace_back(Translation::Use{uint8_t(op.image), uint8_t(op.sampler), op.compared, four, !plain});
  }
  bool asks_size_ = false;
  std::array<std::array<Id, 4>, 2> slopes_{};    // variables: what the program gave, across and down
  bool texture(Pair clause) {
    if (!program_.contains(clause)) return fail("unsupported or truncated texture clause");
    for (unsigned i = 0; i < clause.units(); i += 2) {
      const auto head = program_.read(clause.a + i);
      const uint32_t tail = program_.read(clause.a + i + 1).a;
      // Vertex programs can issue indexed uniform fetches in a TEX clause.
      if (!stage_ && (head.a & 31) < 2) { if (!fetch_one(head, tail)) return false; continue; }
      const TextureOp op(head, tail);
      if (op.fault) return fail(op.fault);
      auto word = [&](unsigned k) { const unsigned part = op.part(k); return part < 4 ? read(op.from, part) : u(part == 5 ? 0x3F800000 : 0); };
      auto source = [&](unsigned k) { return as_float(word(k)); };
      std::array<Id, 4> v{u(0), u(0), u(0), u(0)};
      auto spread = [&](Id r) { for (unsigned k = 0; k < 4; ++k) v[k] = as_word(make(81, float_(), {r, k})); };
      if (op.opcode == TextureOp::SET_ACROSS || op.opcode == TextureOp::SET_DOWN) {
        for (unsigned k = 0; k < 4; ++k) store(slope(op.opcode == TextureOp::SET_DOWN, k), word(k));
        continue;
      }
      if (op.opcode == TextureOp::SLOPES_ACROSS || op.opcode == TextureOp::SLOPES_DOWN) {
        if (!stage_) return fail("slopes on the screen in a vertex program");
        for (unsigned k = 0; k < 4; ++k) v[k] = as_word(make(op.opcode == TextureOp::SLOPES_ACROSS ? 207 : 208, float_(), {source(k)}));
        assign(op.to, op.order, v);
        continue;
      }
      const unsigned image = op.image;
      if (image >= DrawPacket::sampler_slots || op.sampler >= DrawPacket::sampler_slots) return fail("texture number");
      const auto& about = packet_.bindings.stages[stage_];
      const auto kind = Sampler::kind_of(about.textures[image]);
      const bool cube = kind == Sampler::CUBE, plain = op.opcode == TextureOp::LOAD || op.opcode == TextureOp::SIZE, line = Sampler::is_line(about.textures[image]);
      const bool stack = kind == Sampler::STACK, volume = kind == Sampler::VOLUME;
      const uint32_t parts = stack || volume ? 3 : 2;                  // of its size and of a place in it
      if (const char* why = op.against(kind, line)) return fail(why);
      auto* const use = use_of(op);
      if (!use) return false;
      const bool compared = use->compared;
      auto& bound = images_[size_t(use - out_.uses.data())];
      const Id picture = declare(25, {float_(), cube ? 3u : volume ? 2u : 1u, compared, stack, 0, 1, 0}), type = declare(27, {picture});     // sampled
      if (!bound) {                                                    // a vertex program's are a set of their own
        bound = global(0, type);
        decorate(bound, {34, stage_ ? 0u : 1u}); decorate(bound, {33, uint32_t(use - out_.uses.data()) + 1});
      }
      const Id from = load(type, bound), sizes = declare(23, {uint_(), parts});
      if (op.opcode == TextureOp::LOAD) {
        auto moved = [&](unsigned k) { return op.moved[k] ? add(word(k), u(uint32_t(op.moved[k] / 2))) : word(k); };
        Words texel{moved(0), line ? u(0) : moved(1)};
        if (parts == 3) texel.push_back(word(2));
        spread(make(95, vector_(4), {make(100, picture, {from}), make_from(80, sizes, texel), 2, word(3)}));
        assign(op.to, op.order, v);
        continue;
      }
      if (op.opcode == TextureOp::SIZE) {
        asks_size_ = true;
        if (stack && ((about.textures[image][5] >> 4 & 0x1FFF) || (about.textures[image][5] >> 17 & 0x1FFF) != (about.textures[image][1] >> 13 & 0x1FFF))) return fail("size of a part of a texture with slices");
        const Id size = make(103, sizes, {make(100, picture, {from}), word(0)});
        v = {make(81, uint_(), {size, 0}), make(81, uint_(), {size, 1}), parts == 3 ? make(81, uint_(), {size, 2}) : u(1), make(106, uint_(), {make(100, picture, {from})})};
        assign(op.to, op.order, v);
        continue;
      }
      if (op.opcode == TextureOp::FOUR) {
        // See Sampler::four. The place goes to the point where the four texels meet, so that no card's rounding can choose others.
        asks_size_ = true;
        const Id size = make(112, vector_(parts), {make(103, sizes, {make(100, picture, {from}), u(0)})});
        Words at;
        for (unsigned k = 0; k < 2; ++k) {
          const Id most = make(81, float_(), {size, k}), x = op.in_texels ? source(k) : exact(133, source(k), most);
          const Id first = extra(8, float_(), {exact(129, x, f(float(op.moved[k]) / 2 + Sampler::four_from))});
          at.push_back(exact(136, exact(129, first, f(1)), most));
        }
        if (stack) at.push_back(source(2));
        const Id r = make(96, vector_(4), {from, make_from(80, vector_(parts), at), u(0)});
        constexpr unsigned order[] = {2, 0, 1, 3};                    // Vulkan's: below, across, right, the first one
        for (unsigned k = 0; k < 4; ++k) v[k] = as_word(make(81, float_(), {r, order[k]}));
        assign(op.to, op.order, v);
        continue;
      }
      const int down = line ? 0 : op.moved[1];
      if ((op.moved[0] | down) & 1) return fail("texture offset by half a texel");
      // The filter takes texels of one slice, which Vulkan cannot say: the place moves to the middle of that slice.
      const auto& filter = about.samplers[op.sampler];
      const bool whole_slice = volume && Sampler::one_slice(filter);
      Id size = 0;
      if (op.in_texels || whole_slice) {
        asks_size_ = true;
        size = make(112, vector_(parts), {make(103, sizes, {make(100, picture, {from}), u(0)})});
      }
      auto part = [&](Id of, unsigned k) { return make(81, float_(), {of, k}); };
      auto share = [&](Id v, unsigned k) { return op.in_texels && !(stack && k == 2) ? make(136, float_(), {v, part(size, k)}) : v; };
      Id place;
      if (cube) place = direction(source(0), source(1), source(2));
      else {
        Words at{share(source(0), 0), line ? f(.5f) : share(source(1), 1)};
        if (parts == 3) at.push_back(share(source(2), 2));
        if (whole_slice) at[2] = make(136, float_(), {make(129, float_(), {extra(8, float_(), {make(133, float_(), {at[2], part(size, 2)})}), f(.5f)}), part(size, 2)});
        place = make_from(80, vector_(parts), at);
      }
      // Image operands, in the order of their bits: added to the level, the level, slopes, offset
      uint32_t which = 0;
      Words more;
      const bool wants = op.how == TextureOp::SCREEN || op.how == TextureOp::ADDED, screen = stage_ && wants;
      if (wants && !screen) { use->screen = std::max(use->screen, op.how == TextureOp::ADDED ? INFINITY : op.added); which |= 2; more.push_back(f(op.added)); }
      if (screen && (op.added != 0 || op.how == TextureOp::ADDED)) {
        which |= 1;
        more.push_back(op.how == TextureOp::ADDED ? make(129, float_(), {source(3), f(op.added)}) : f(op.added));
      }
      if (op.how == TextureOp::LEVEL) { which |= 2; more.push_back(op.added != 0 ? make(129, float_(), {source(3), f(op.added)}) : source(3)); }
      if (op.how == TextureOp::FIRST) { which |= 2; more.push_back(f(op.added)); }
      if (op.how == TextureOp::SLOPES) {
        if (op.added != 0) return fail("texture slopes with a level offset");
        which |= 4;
        for (unsigned way = 0; way < 2; ++way) {
          Words s;
          for (unsigned k = 0; k < (volume ? 3 : 2); ++k) s.push_back(k == 1 && line ? f(0) : share(as_float(load(uint_(), slope(way, k))), k));
          more.push_back(make_from(80, vector_(volume ? 3 : 2), s));
        }
      }
      if (op.moved[0] || down) {
        const Id whole = declare(21, {32, 1}), all = declare(23, {whole, volume ? 3u : 2u}), at = next_++, x = literal(whole, uint32_t(op.moved[0] / 2)), y = literal(whole, uint32_t(down / 2));
        if (volume) put(types_, 44, {all, at, x, y, literal(whole, 0)}); else put(types_, 44, {all, at, x, y});
        which |= 8; more.push_back(at);
      }
      Words all{from, place};
      if (compared) all.push_back(source(3));
      if (which) { all.push_back(which); all.insert(all.end(), more.begin(), more.end()); }
      const Id r = make_from((compared ? 89 : 87) + !screen, compared ? float_() : vector_(4), all);
      if (compared) v = {as_word(r), u(0), u(0), u(0x3F800000)}; else spread(r);
      assign(op.to, op.order, v);
    }
    return true;
  }
  Id slope(unsigned down, unsigned k) { auto& s = slopes_[down][k]; if (!s) s = local(uint_(), u(0)); return s; }
  Id position_ = 0, own_depth_ = 0;
  std::array<Id, 16> parameters_{};
  std::array<Id, 8> colors_{};
  bool export_value(Pair p) {
    if (p.a & (1u << 22)) return fail("relative export");
    const unsigned type = p.a >> 13 & 3, base = p.a & 8191, source = p.a >> 15 & 127, burst = p.b >> 17 & 15;
    for (unsigned i = 0; i <= burst; ++i) {
      Id to = 0;
      if (!stage_ && type == 1 && base + i == 60) to = position_;
      if (!stage_ && type == 2 && base + i < parameters_.size()) to = parameters_[base + i];
      if (!stage_ && type == 1 && base + i > 60 && base + i < 64) { if (const char* why = more_positions(packet_)) return fail(why); continue; }
      if (stage_ && !type && base + i == 61) {
        const char* why = nullptr;
        const unsigned channel = p.b & 7;
        if (sets_depth(packet_, why) && channel < 7) {
          if (!own_depth_) own_depth_ = local(float_(), f(0));
          store(own_depth_, channel < 4 ? as_float(read(source + i, channel)) : f(channel == 5 ? 1.f : 0.f));
        }
        if (why) return fail(why);
        continue;
      }
      if (stage_ && !type && base + i < 8) {
        auto& c = colors_[base + i];
        if (!c) { const Id t = vector_(4), z = f(0), one = f(1), start = next_++; put(types_, 44, {t, start, z, z, z, one}); c = local(t, start); }
        out_.exported |= 1u << (base + i);
        to = c;
      }
      if (!to || source + i >= 128) return fail("unsupported export target");
      std::array<Id, 4> parts;
      Id old = 0;
      for (unsigned k = 0; k < 4; ++k) {
        const unsigned channel = p.b >> (k * 3) & 7;
        if (channel < 4) parts[k] = as_float(read(source + i, channel));
        else if (channel < 6) parts[k] = f(channel == 5 ? 1.f : 0.f);
        else { if (!old) old = load(vector_(4), to); parts[k] = make(81, float_(), {old, k}); }
      }
      store(to, make(80, vector_(4), {parts[0], parts[1], parts[2], parts[3]}));
    }
    return true;
  }
  // MEM_STREAM0 to 3, as the interpreter does it.
  bool stream_out(Pair p) {
    const unsigned type = p.a >> 13 & 3, base = p.a & 8191, source = p.a >> 15 & 127, step = (p.a >> 30) + 1, buffer = p.cf() - 32;
    const unsigned mask = p.b >> 12 & 15, burst = p.b >> 17 & 15;
    if (stage_) return fail("stream output from a pixel shader");
    if (type || (p.a & (1u << 22))) return fail("indexed stream output");
    if (source + burst >= 128) return fail("unsupported stream output");
    if (!streaming_) return true;                                      // the drawing half of a draw that does both
    const uint32_t stride = strides_[buffer];
    if (!stride || stride % 4 || stride > 1024) return fail("stream output outside its vertex");
    const Id start = add(start_of(STREAM_BUFFERS + buffer), make(132, uint_(), {stream_index_, u(stride / 4)}));
    out_.streams |= 1u << buffer;
    const bool always = !depth_ && loops_.empty() && !deciding_;
    for (unsigned i = 0; i <= burst; ++i) for (unsigned k = 0; k < 4; ++k) if (mask >> k & 1) {
      const unsigned at = base + i * step + k;
      if (at >= stride / 4) return fail("stream output outside its vertex");
      if (always) out_.stream_words[buffer].set(at);
      store(make(65, pointer(12, uint_()), {memory_, u(0), add(start, u(at))}), read(source + i, k));
    }
    return true;
  }
  // What 10, 10, 10 and 2 bits with a sign can hold: to the nearest step, halves away from zero, as color::fixed does it.
  Id stepped(Id v) {
    std::array<Id, 4> parts;
    for (unsigned k = 0; k < 4; ++k) {
      const Id limited = extra(43, float_(), {make(81, float_(), {v, k}), f(-1), f(1)}), most = f(k == 3 ? 1.f : 511.f), n = make(133, float_(), {limited, most});
      const Id near = make(129, float_(), {n, choose(float_(), make(184, bool_(), {n, f(0)}), f(-.5f), f(.5f))});
      parts[k] = make(136, float_(), {extra(3, float_(), {near}), most});
    }
    return make(80, vector_(4), {parts[0], parts[1], parts[2], parts[3]});
  }
  Id zero4_ = 0;
  Id zero4() { if (!zero4_) { const Id t = vector_(4), z = f(0); zero4_ = next_++; put(types_, 44, {t, zero4_, z, z, z, z}); } return zero4_; }

  bool program() {
    const unsigned limit = (unsigned)std::min<size_t>(program_.size(), 1024);
    for (uint32_t pc = 0; pc < limit; ++pc) {
      const auto p = program_.read(pc);
      if (p.alu()) {
        const auto type = p.alu_type();
        if (type == 9 && !push()) return false;
        bool decides = false;
        Id before = 0;
        if (type == 13 || type == 14) { if (loops_.empty()) return fail("loop exit outside a loop"); before = is(ACTIVE); }
        if (!guarded([&] { return alu(p, decides); })) return false;
        if (decides && !depth_ && loops_.empty()) ++deciding_;
        if (type == 10 && !pop(1)) return false;
        if (type == 11 && !pop(2)) return false;
        if (type == 13 || type == 14) {
          const Id leaves = make(167, bool_(), {before, is(INACTIVE)});
          store(state_, choose(uint_(), leaves, u(type == 13 ? LEFT_TURN : LEFT_LOOP), load(uint_(), state_)));
        }
        if (type == 15 && !other_side()) return false;
        continue;
      }
      if (p.cf() < 32 && (p.b & (3u << 8))) return fail("conditional control flow");
      switch (p.cf()) {
        case 0: case 10: break;
        case 11: if (!push()) return false; break;
        case 13: if (!other_side()) return false; break;
        case 14: if (!pop(p.b & 7)) return false; break;
        case 6: {
          if (loops_.size() == 4) return fail("loops nested too deep");
          if (!push()) return false;
          store(state_, choose(uint_(), is(ACTIVE), u(ACTIVE), u(LEFT_LOOP)));
          Loop l{pc, depth_, label(), label(), label()};
          const Id inside = label();
          go(l.head); open(l.head);
          put(body_, 246, {l.done, l.next, 0}); go(inside); open(inside);
          loops_.push_back(l);
          break;
        }
        case 5: {
          if (loops_.empty() || loops_.back().depth != depth_) return fail("unmatched loop end");
          const auto l = loops_.back();
          if (p.a != l.start + 1) return fail("loop end goes somewhere else");
          loops_.pop_back();
          go(l.next); open(l.next);
          // Active (0) and LeftTurn (2) go round again; Inactive (1) and LeftLoop (3) are done.
          const Id now = load(uint_(), state_), round = make(170, bool_(), {make(199, uint_(), {now, u(1)}), u(0)});
          store(state_, choose(uint_(), round, u(ACTIVE), now));
          put(body_, 250, {round, l.head, l.done});
          open(l.done);
          store(state_, load(uint_(), stack_[--depth_]));
          break;
        }
        case 8: case 9:
          if (loops_.empty()) return fail("loop exit outside a loop");
          store(state_, choose(uint_(), is(ACTIVE), u(p.cf() == 8 ? LEFT_TURN : LEFT_LOOP), load(uint_(), state_)));
          break;
        case 19:
          if (stage_) return fail("pixel shader fetch call");
          if (!guarded([&] { return fetch(); })) return false;
          break;
        case 32: case 33: case 34: case 35: if (!guarded([&] { return stream_out(p); })) return false; break;
        case 39: case 40: if (!guarded([&] { return export_value(p); })) return false; break;
        case 1: if (!guarded([&] { return texture(p); })) return false; break;
        case 2: case 3: if (!guarded([&] { return fetch_block(p); })) return false; break;
        default: return fail("unsupported control flow");
      }
      if (p.end()) return depth_ || !loops_.empty() ? fail("program ends inside a branch") : true;
    }
    return fail("unterminated or oversized program");
  }

  bool corner() {
    const Id at = add(start_of(VERTEX_BUFFERS), make(132, uint_(), {vertex_index_, u(4 + 4 * inputs_.count)}));
    for (unsigned i = 0; i <= inputs_.count; ++i) {
      std::array<Id, 4> v;
      for (unsigned k = 0; k < 4; ++k) v[k] = as_float(word_at(add(at, u(4 * i + k))));
      store(i ? parameters_[i - 1] : position_, make(80, vector_(4), {v[0], v[1], v[2], v[3]}));
    }
    return true;
  }
  Translation finish() {
    math_ = next_++;
    const Id main = next_++, begin = next_++;
    // The storage buffer and the push constant
    const Id words = next_++;
    put(types_, 29, {words, uint_()}); decorate(words, {6, 4});
    const Id block = declare(30, {words}), push = [&] { const Id t = next_++; put(types_, 30, {t, uint_()}); return t; }();
    for (const Id s : {block, push}) { decorate(s, {2}); put(marks_, 72, {s, 0, 35, 0}); }
    if (!streaming_) put(marks_, 72, {block, 0, 24});
    memory_ = global(12, block);
    decorate(memory_, {34, 0}); decorate(memory_, {33, 0});
    const Id constants = global(9, push);
    state_ = local(uint_(), u(ACTIVE));
    Words prologue;
    std::swap(prologue, body_);
    base_ = load(uint_(), make(65, pointer(9, uint_()), {constants, u(0)}));
    if (stage_) {
      killed_ = local(bool_(), truth(false));
      for (unsigned i = 0; i < inputs_.count; ++i) {
        const Id in = global(1, vector_(4));
        decorate(in, {30, i});
        if (inputs_.how[i] == 1) decorate(in, {14});
        if (inputs_.how[i] == 2) decorate(in, {13});
        const Id v = load(vector_(4), in);
        for (unsigned k = 0; k < 4; ++k) store(reg(i, k), as_word(make(81, float_(), {v, k})));
      }
    } else if (streaming_) {
      const Id type = declare(23, {uint_(), 3}), global_id = global(1, type);
      decorate(global_id, {11, 28});
      stream_index_ = make(81, uint_(), {load(type, global_id), 0});
      const Id inside = label();
      stream_end_ = label();
      const Id some = make(176, bool_(), {stream_index_, table(STREAM_TOTAL)});       // the last group is not full
      put(body_, 247, {stream_end_, 0}); put(body_, 250, {some, inside, stream_end_});
      open(inside);
      const Id count = table(STREAM_COUNT), nth = make(137, uint_(), {stream_index_, count}), corners = table(STREAM_CORNERS);
      instance_index_ = make(134, uint_(), {stream_index_, count});
      const Id named = make(171, bool_(), {corners, u(0)});
      vertex_index_ = choose(uint_(), named, word_at(add(corners, nth)), add(table(STREAM_FIRST), nth));
      store(reg(0, 0), vertex_index_); store(reg(0, 3), instance_index_);
      position_ = local(vector_(4), zero4());
      for (auto& p : parameters_) p = local(vector_(4), zero4());
    } else {
      const Id vertex = global(1, uint_()), instance = global(1, uint_());
      decorate(vertex, {11, 42}); decorate(instance, {11, 43});
      vertex_index_ = load(uint_(), vertex); instance_index_ = load(uint_(), instance);
      store(reg(0, 0), vertex_index_); store(reg(0, 3), instance_index_);
      position_ = local(vector_(4), zero4());
      for (auto& p : parameters_) p = local(vector_(4), zero4());
    }
    std::swap(prologue, body_);
    if (!(ready_ ? corner() : program())) return std::move(out_);
    if (streaming_) {
      if (!out_.streams) { fail("stream output without a stream shader"); return std::move(out_); }
      go(stream_end_); open(stream_end_);
    } else if (stage_) {
      Id drop = load(bool_(), killed_);
      if (alpha_ < 8) {
        if (!(out_.exported & 1)) { fail("alpha test without a color"); return std::move(out_); }
        const Id a = make(81, float_(), {load(vector_(4), colors_[0]), 3}), r = as_float(start_of(ALPHA_REFERENCE));
        static constexpr unsigned ops[] = {0, 184, 180, 188, 186, 183, 190, 0};
        const Id passes = alpha_ == 0 ? truth(false) : alpha_ == 7 ? truth(true) : make(ops[alpha_], bool_(), {a, r});
        drop = make(166, bool_(), {drop, make(168, bool_(), {passes})});
      }
      const Id gone = label(), stay = label();
      put(body_, 247, {stay, 0}); put(body_, 250, {drop, gone, stay});
      open(gone); put(body_, 252, {}); open(stay);
      for (unsigned i = 0; i < 8; ++i) if (wanted_ & out_.exported & 1u << i) {
        const Id to = global(3, vector_(4));
        decorate(to, {30, i});
        store(to, coarse >> i & 1 ? stepped(load(vector_(4), colors_[i])) : load(vector_(4), colors_[i]));
      }
      if (own_depth_) {
        const Id to = global(3, float_());
        decorate(to, {11, 22});
        store(to, load(float_(), own_depth_));
      }
    } else {
      const Id to = global(3, vector_(4));
      decorate(to, {11, 0});
      Id v = load(vector_(4), position_);
      if (!half_) {                                                  // depth from -w..w to 0..w
        const Id z = make(81, float_(), {v, 2}), w = make(81, float_(), {v, 3});
        v = make(82, vector_(4), {make(133, float_(), {make(129, float_(), {z, w}), f(.5f)}), v, 2});
      }
      store(to, v);
      if (points) {
        const Id size = global(3, float_());
        decorate(size, {11, 1});
        store(size, as_float(start_of(latte::POINT_SIZE)));
      }
      for (unsigned j = 0; j < parameters_.size(); ++j) for (unsigned i = 0; i < inputs_.count; ++i) if (inputs_.parameter[i] == j) {
        const Id p = global(3, vector_(4));
        decorate(p, {30, i});
        store(p, load(vector_(4), parameters_[j]));
      }
    }
    put(body_, 253, {}); put(body_, 56, {});
    // Table entries are read right after the prologue
    std::swap(prologue, body_);
    for (const auto& [entry, id] : starts_) store(id, table(entry));
    std::swap(prologue, body_);
    const Id nothing = declare(33, {void_()});
    Words& code = out_.code;
    code = {0x07230203, 0x00010300, 0, 0, 0};
    put(code, 17, {1});
    if (asks_size_) put(code, 17, {50});
    put(code, 11, {math_, 0x4C534C47, 0x6474732E, 0x3035342E, 0});    // "GLSL.std.450"
    put(code, 14, {0, 1});
    code.push_back(uint32_t(interface_.size() + 5) << 16 | 15); code.insert(code.end(), {streaming_ ? 5u : stage_ ? 4u : 0u, main, 0x6E69616D, 0});
    code.insert(code.end(), interface_.begin(), interface_.end());
    if (stage_) put(code, 16, {main, 7});
    if (own_depth_) put(code, 16, {main, 12});
    if (streaming_) put(code, 16, {main, 17, STREAM_GROUP, 1, 1});
    code.insert(code.end(), marks_.begin(), marks_.end());
    code.insert(code.end(), types_.begin(), types_.end());
    put(code, 54, {void_(), main, 0, nothing}); put(code, 248, {begin});
    code.insert(code.end(), locals_.begin(), locals_.end());
    code.insert(code.end(), prologue.begin(), prologue.end());
    code.insert(code.end(), body_.begin(), body_.end());
    code[3] = next_;
    return std::move(out_);
  }
public:
  void join(const PixelInputs& inputs) { inputs_ = inputs; }          // for a vertex shader: which outputs the pixel shader takes
};
}  // namespace gfx::latte
