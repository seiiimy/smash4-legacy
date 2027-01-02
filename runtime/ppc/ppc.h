// Espresso (Wii U) CPU state and helpers for the generated C++.
//
// From Melee Unlocked port/runtime/ppc/ppc.h, with Appendix C of the plan for memory. Changed here:
//  - the memory map is the Wii U's, and stores mark 4 KB pages so a save state copies only what changed
//  - float results follow the processor for NaN, tiny numbers and single-precision multiply-add, after
//    Dolphin's interpreter. Nothing depends on host CPU flags, so x86 and ARM should agree
//  - overflow forms, trap checks and lwarx/stwcx. reservations are real
// Build with -ffp-contract=off and never with fast-math.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace ppc {

union FPR {
  struct { double ps0, ps1; };
  struct { uint64_t u0, u1; };
};

// Everything here is plain data: copying it saves a CPU.
struct Context {
  uint32_t r[32];
  FPR f[32];
  uint8_t cr[8];          // per field: LT=8 GT=4 EQ=2 SO=1
  uint32_t lr, ctr;
  uint32_t ca, so, ov;    // XER pieces
  uint32_t string_bytes;  // XER byte count for lswx and stswx
  uint32_t fpscr;         // control bits only: the sticky status bits are not tracked
  uint32_t gqr[8];
  uint32_t reserve, reserve_addr;
  uint32_t core;          // which of the three cores this thread runs on
  uint32_t entry;         // address inside a function to start at, 0 = its beginning
  uint32_t backedges;     // loops taken: the scheduler counts these instead of using a clock
};

using Fn = void (*)(Context&, uint8_t*);

// ---- services in ppc_runtime.cpp ----
[[noreturn]] void fatal(Context& c, const char* what, uint32_t a);
void set_function(uint32_t addr, Fn fn);              // the dispatch table: also how a function is replaced
Fn lookup(uint32_t addr);
// Host address of guest bytes in one piece, or nullptr. For writing, it marks the pages as changed.
uint8_t* span(uint32_t ea, uint32_t bytes, bool write);
extern uint8_t* g_memory;                             // the host block that holds guest memory
void loop_poll(Context& c);
uint32_t spr_read(Context& c, uint32_t n);
void spr_write(Context& c, uint32_t n, uint32_t v);
void set_fpscr(Context& c, uint32_t v);
void lswi(Context& c, uint8_t* m, uint32_t ea, uint32_t rd, uint32_t n);
void stswi(Context& c, uint8_t* m, uint32_t ea, uint32_t rs, uint32_t n);
void psq_load(Context& c, uint8_t* m, uint32_t ea, uint32_t rd, uint32_t w, uint32_t i);
void psq_store(Context& c, uint8_t* m, uint32_t ea, uint32_t rs, uint32_t w, uint32_t i);
double fres(double v);
double frsqrte(double v);

// The game's longjmp runs as it is: it puts every register back, then throws this instead of returning.
// The function that called setjmp catches it, checks that the stack is its own, and goes on from there.
struct LongJump {};

// A guest loop that waits for another thread must let it run.
inline void backedge(Context& c) { if ((++c.backedges & 0x3FFu) == 0) loop_poll(c); }

// After a call the callee must have put LR back. Off in normal builds; it finds hand-made returns.
#ifdef S4_CHECK_RETURNS
inline void returned(Context& c, uint32_t at) { if (c.lr != at) fatal(c, "a call returned to another address", at); }
#else
inline void returned(Context&, uint32_t) {}
#endif

// ---- memory ----
// One block from address 0 holds code (0x02000000) and the game's main memory (0x10000000 up).
// MEM1 and the foreground bucket sit far above it on the console. Here they follow it in the same host
// block, and region() translates their addresses.
constexpr uint32_t RAM_SIZE = 0x50000000u;
constexpr uint32_t MEM1_BASE = 0xF4000000u, MEM1_SIZE = 0x02000000u;
constexpr uint32_t BUCKET_BASE = 0xE0000000u, BUCKET_SIZE = 0x04000000u;
constexpr uint32_t LC_BASE = 0xFFC00000u, LC_STEP = 0x40000u, LC_SIZE = 0x8000u;   // one small fast memory per core
constexpr uint32_t BACKING_SIZE = RAM_SIZE + MEM1_SIZE + BUCKET_SIZE + 3 * LC_SIZE;
constexpr uint32_t PAGE_SHIFT = 12;
constexpr uint32_t PAGE_COUNT = BACKING_SIZE >> PAGE_SHIFT;
// A vectorized page scan can assume aligned loads. Keep every definition aligned.
alignas(64) extern uint8_t g_dirty[PAGE_COUNT];                   // 1 = written since the last save
uint8_t* region(uint32_t ea, uint32_t bytes, bool write);   // nullptr: no memory there

#if defined(_MSC_VER) && !defined(__clang__)
#error "Build with Clang"
#endif
#if defined(__clang__) && defined(__x86_64__)
#define S4_RARE __attribute__((noinline, cold, preserve_most))
#else
#define S4_RARE __attribute__((noinline, cold))
#endif
#define S4_HOT inline __attribute__((always_inline))
#define S4_LIKELY(x) __builtin_expect(!!(x), 1)

// Normally all indirect guest calls share one host branch in dispatch.cpp.
// In a comparison build give each caller its own branch. Keep one mutable
// table and re-read the current mapping on every call, including recursion.
namespace dispatch_detail {
extern Fn* pages[65536];
S4_HOT Fn find(uint32_t addr) {
  const Fn* page = pages[addr >> 16];
  return page && !(addr & 3) ? page[(addr & 0xFFFF) >> 2] : nullptr;
}
S4_HOT void invoke(Context& c, uint8_t* m, uint32_t addr) {
  const Fn fn = find(addr);
  if (!fn) fatal(c, "call to an address with no function", addr);
  fn(c, m);
}
}  // namespace dispatch_detail

#if defined(S4_LOCAL_CALL_SITES) && S4_LOCAL_CALL_SITES
S4_HOT void call(Context& c, uint8_t* m, uint32_t addr) {
  dispatch_detail::invoke(c, m, addr);
}
#else
void call(Context& c, uint8_t* m, uint32_t addr);
#endif

template <typename T> inline T swapped(T v) {
  if constexpr (sizeof(T) == 1) return v;
  else if constexpr (sizeof(T) == 2) return __builtin_bswap16(v);
  else if constexpr (sizeof(T) == 4) return __builtin_bswap32(v);
  else return __builtin_bswap64(v);
}
template <typename T> S4_RARE T load_rare(Context& c, uint32_t ea) {
  uint8_t* p = region(ea, sizeof(T), false);
  if (!p) fatal(c, "read outside memory", ea);
  T v; std::memcpy(&v, p, sizeof v); return swapped(v);
}
template <typename T> S4_RARE void store_rare(Context& c, uint32_t ea, T v) {
  uint8_t* p = region(ea, sizeof(T), true);
  if (!p) fatal(c, "write outside memory", ea);
  v = swapped(v); std::memcpy(p, &v, sizeof v);
}
template <typename T> S4_HOT T load(Context& c, uint8_t* m, uint32_t ea) {
  if (S4_LIKELY(ea <= RAM_SIZE - sizeof(T))) { T v; std::memcpy(&v, m + ea, sizeof v); return swapped(v); }
  return load_rare<T>(c, ea);
}
template <typename T> S4_HOT void store(Context& c, uint8_t* m, uint32_t ea, T v) {
  if (S4_LIKELY(ea <= RAM_SIZE - sizeof(T))) {
    const T s = swapped(v);
    std::memcpy(m + ea, &s, sizeof s);
    g_dirty[ea >> PAGE_SHIFT] = 1;
    if constexpr (sizeof(T) > 1) g_dirty[(ea + sizeof(T) - 1) >> PAGE_SHIFT] = 1;   // may cross into the next page
    return;
  }
  store_rare<T>(c, ea, v);
}
S4_HOT uint32_t ld8(Context& c, uint8_t* m, uint32_t ea) { return load<uint8_t>(c, m, ea); }
S4_HOT uint32_t ld16(Context& c, uint8_t* m, uint32_t ea) { return load<uint16_t>(c, m, ea); }
S4_HOT uint32_t ld32(Context& c, uint8_t* m, uint32_t ea) { return load<uint32_t>(c, m, ea); }
S4_HOT uint64_t ld64(Context& c, uint8_t* m, uint32_t ea) { return load<uint64_t>(c, m, ea); }
S4_HOT void st8(Context& c, uint8_t* m, uint32_t ea, uint32_t v) { store<uint8_t>(c, m, ea, (uint8_t)v); }
S4_HOT void st16(Context& c, uint8_t* m, uint32_t ea, uint32_t v) { store<uint16_t>(c, m, ea, (uint16_t)v); }
S4_HOT void st32(Context& c, uint8_t* m, uint32_t ea, uint32_t v) { store<uint32_t>(c, m, ea, v); }
S4_HOT void st64(Context& c, uint8_t* m, uint32_t ea, uint64_t v) { store<uint64_t>(c, m, ea, v); }

// Opt-in generated lmw/stmw. The effective address is evaluated before
// touching any register. Keep the original word order and partial effects
// for a transfer crossing the end of main RAM or entering another region.
template <unsigned First> constexpr bool multi_in_ram(uint32_t ea) {
  static_assert(First < 32);
  return ea <= RAM_SIZE - (32 - First) * 4;
}
template <unsigned First> S4_HOT void lmw(Context& c, uint8_t* m, uint32_t ea) {
  if (S4_LIKELY(multi_in_ram<First>(ea))) {
    for (unsigned i = First; i < 32; ++i, ea += 4) {
      uint32_t v;
      std::memcpy(&v, m + ea, sizeof v);
      c.r[i] = swapped(v);
    }
  } else {
    for (unsigned i = First; i < 32; ++i, ea += 4) c.r[i] = ld32(c, m, ea);
  }
}
template <unsigned First> S4_HOT void stmw(Context& c, uint8_t* m, uint32_t ea) {
  if (S4_LIKELY(multi_in_ram<First>(ea))) {
    // At most 128 consecutive bytes can touch at most two 4 KiB pages.
    constexpr unsigned bytes = (32 - First) * 4;
    static_assert(bytes <= (1u << PAGE_SHIFT));
    const uint32_t first = ea >> PAGE_SHIFT, last = (ea + bytes - 1) >> PAGE_SHIFT;
    for (unsigned i = First; i < 32; ++i, ea += 4) {
      const uint32_t v = swapped(c.r[i]);
      std::memcpy(m + ea, &v, sizeof v);
    }
    g_dirty[first] = g_dirty[last] = 1;
  } else {
    for (unsigned i = First; i < 32; ++i, ea += 4) st32(c, m, ea, c.r[i]);
  }
}

inline uint32_t ld32r(Context& c, uint8_t* m, uint32_t ea) { return __builtin_bswap32(ld32(c, m, ea)); }
inline uint32_t ld16r(Context& c, uint8_t* m, uint32_t ea) { return __builtin_bswap16((uint16_t)ld16(c, m, ea)); }
inline void st32r(Context& c, uint8_t* m, uint32_t ea, uint32_t v) { st32(c, m, ea, __builtin_bswap32(v)); }
inline void st16r(Context& c, uint8_t* m, uint32_t ea, uint32_t v) { st16(c, m, ea, __builtin_bswap16((uint16_t)v)); }
inline void dcbz(Context& c, uint8_t* m, uint32_t ea) {
  ea &= ~31u;
  for (int i = 0; i < 32; i += 8) st64(c, m, ea + i, 0);
}
inline uint32_t lwarx(Context& c, uint8_t* m, uint32_t ea) {
  const uint32_t v = ld32(c, m, ea);
  c.reserve = 1; c.reserve_addr = ea;
  return v;
}
// The scheduler clears `reserve` when it switches threads, so a store in between makes this fail.
inline void stwcx(Context& c, uint8_t* m, uint32_t ea, uint32_t v) {
  const bool ok = c.reserve && c.reserve_addr == ea;
  if (ok) { st32(c, m, ea, v); c.reserve = 0; }
  c.cr[0] = (uint8_t)((ok ? 2 : 0) | c.so);
}

// ---- integer ----
inline void cr_set_s(Context& c, int field, int32_t a, int32_t b) {
  c.cr[field] = (uint8_t)((a < b ? 8 : a > b ? 4 : 2) | c.so);
}
inline void cr_set_u(Context& c, int field, uint32_t a, uint32_t b) {
  c.cr[field] = (uint8_t)((a < b ? 8 : a > b ? 4 : 2) | c.so);
}
inline void cr0(Context& c, uint32_t v) { cr_set_s(c, 0, (int32_t)v, 0); }
inline void set_ov(Context& c, bool v) { c.ov = v; c.so |= c.ov; }
inline uint32_t mfcr(const Context& c) {
  uint32_t v = 0;
  for (int i = 0; i < 8; ++i) v |= (uint32_t)(c.cr[i] & 15) << (28 - 4 * i);
  return v;
}
inline void mtcrf(Context& c, uint32_t crm, uint32_t v) {
  for (int i = 0; i < 8; ++i)
    if (crm & (0x80 >> i)) c.cr[i] = (uint8_t)((v >> (28 - 4 * i)) & 15);
}
inline uint32_t crbit(const Context& c, int bit) { return (c.cr[bit >> 2] >> (3 - (bit & 3))) & 1; }
inline void crbit_set(Context& c, int bit, uint32_t v) {
  const uint8_t mask = (uint8_t)(8 >> (bit & 3));
  c.cr[bit >> 2] = (uint8_t)(v ? (c.cr[bit >> 2] | mask) : (c.cr[bit >> 2] & ~mask));
}
// a + b + k with the carry out. Subtraction is ~a + b + 1, as in the processor manual.
inline uint32_t addc(Context& c, uint32_t a, uint32_t b, uint32_t k) {
  const uint64_t t = (uint64_t)a + b + k;
  c.ca = (uint32_t)(t >> 32);
  return (uint32_t)t;
}
inline bool add_overflows(uint32_t a, uint32_t b, uint32_t k) {
  const int64_t t = (int64_t)(int32_t)a + (int32_t)b + k;
  return t != (int32_t)t;
}
inline bool mul_overflows(uint32_t a, uint32_t b) {
  const int64_t t = (int64_t)(int32_t)a * (int32_t)b;
  return t != (int32_t)t;
}
inline uint32_t cntlzw(uint32_t v) { return (uint32_t)std::countl_zero(v); }
inline bool divw_overflows(uint32_t a, uint32_t b) { return b == 0 || (a == 0x80000000u && b == 0xFFFFFFFFu); }
inline uint32_t divw(uint32_t a, uint32_t b) {
  if (divw_overflows(a, b)) return (int32_t)a < 0 ? 0xFFFFFFFFu : 0;
  return (uint32_t)((int32_t)a / (int32_t)b);
}
inline uint32_t divwu(uint32_t a, uint32_t b) { return b ? a / b : 0; }
inline uint32_t srawi(Context& c, uint32_t rs, uint32_t n) {
  const int32_t s = (int32_t)rs;
  c.ca = s < 0 && n && (rs << (32 - n)) ? 1 : 0;
  return (uint32_t)(s >> n);
}
inline uint32_t sraw(Context& c, uint32_t rs, uint32_t rb) {
  if (rb & 0x20) { c.ca = rs >> 31; return c.ca ? 0xFFFFFFFFu : 0; }
  return srawi(c, rs, rb & 31);
}
inline bool traps(uint32_t to, uint32_t a, uint32_t b) {
  return ((to & 16) && (int32_t)a < (int32_t)b) || ((to & 8) && (int32_t)a > (int32_t)b) ||
         ((to & 4) && a == b) || ((to & 2) && a < b) || ((to & 1) && a > b);
}

// ---- floating point ----
constexpr uint32_t FPSCR_NI = 4;   // "non-IEEE": results too small to be normal become zero
inline uint64_t bits(double d) { return std::bit_cast<uint64_t>(d); }
inline double quiet(double d) { return std::bit_cast<double>(bits(d) | 0x0008000000000000ull); }
constexpr double DEFAULT_NAN = std::bit_cast<double>(0x7FF8000000000000ull);   // x86 would make it negative

S4_RARE inline double nan_result(double a, double b) {
  return a != a ? quiet(a) : b != b ? quiet(b) : DEFAULT_NAN;
}
S4_RARE inline double nan_result(double a, double b, double c) {
  return a != a ? quiet(a) : b != b ? quiet(b) : c != c ? quiet(c) : DEFAULT_NAN;
}
S4_RARE inline double tiny_single(uint32_t fpscr, double x) {
  return (fpscr & FPSCR_NI) ? std::copysign(0.0, x) : (double)(float)x;
}
S4_RARE inline double tiny_double(uint32_t fpscr, double x) {
  return (fpscr & FPSCR_NI) ? std::copysign(0.0, x) : x;
}
// Rounds a result to single. The processor looks at the size before rounding, not after.
S4_HOT double fs(const Context& c, double x) {
  if (S4_LIKELY(!(std::fabs(x) < 0x1p-126) || x == 0.0)) return (double)(float)x;
  return tiny_single(c.fpscr, x);
}
S4_HOT double fd(const Context& c, double x) {
  if (S4_LIKELY(!(std::fabs(x) < 0x1p-1022) || x == 0.0)) return x;
  return tiny_double(c.fpscr, x);
}
S4_HOT double add(double a, double b) { const double r = a + b; return S4_LIKELY(r == r) ? r : nan_result(a, b); }
S4_HOT double sub(double a, double b) { const double r = a - b; return S4_LIKELY(r == r) ? r : nan_result(a, b); }
S4_HOT double mul(double a, double b) { const double r = a * b; return S4_LIKELY(r == r) ? r : nan_result(a, b); }
S4_HOT double div(double a, double b) { const double r = a / b; return S4_LIKELY(r == r) ? r : nan_result(a, b); }

// Single-precision multiplies use only 25 bits of the second factor.
S4_RARE inline double f25_subnormal(uint64_t i) {
  const uint64_t frac = i & 0x000FFFFFFFFFFFFFull;
  const int shift = std::countl_zero(frac) - 11;
  return std::bit_cast<double>((i & (uint64_t)((int64_t)0xFFFFFFFFF8000000ll >> shift)) + (i & (0x8000000ull >> shift)));
}
S4_HOT double f25(double d) {
  const uint64_t i = bits(d);
  if (S4_LIKELY((i & 0x7FF0000000000000ull) || !(i << 1)))
    return std::bit_cast<double>((i & 0xFFFFFFFFF8000000ull) + (i & 0x8000000ull));
  return f25_subnormal(i);
}
// a*c + b, one rounding. Order of NaNs is a, b, c.
S4_HOT double madd(double a, double c, double b) {
  const double r = std::fma(a, c, b);
  return S4_LIKELY(r == r) ? r : nan_result(a, b, c);
}
// A double result exactly halfway between two singles would be rounded twice. The error of the first
// rounding says which side the true result was on (Dolphin, NI_madd_msub).
S4_RARE inline double fix_tie(double r, double a, double c, double b) {
  const double a1 = b - r, b1 = r + a1;
  const double error = std::fma(a, c, a1) + (b - b1);
  if (error == 0.0) return r;
  return std::bit_cast<double>((error > 0.0) == (r > 0.0) ? bits(r) + 1 : bits(r) - 1);
}
S4_HOT double madds(double a, double c, double b) {
  const double k = f25(c);
  const double r = std::fma(a, k, b);
  if (S4_LIKELY(r == r && (bits(r) & 0x1FFFFFFFull) != 0x10000000ull)) return r;
  return r == r ? fix_tie(r, a, k, b) : nan_result(a, b, c);   // a NaN in c is not cut to 25 bits
}
// msub flips the sign of b, but a NaN in b keeps its own sign.
S4_HOT double msub(double a, double c, double b) {
  const double r = std::fma(a, c, -b);
  return S4_LIKELY(r == r) ? r : nan_result(a, b, c);
}
S4_HOT double msubs(double a, double c, double b) {
  const double k = f25(c);
  const double r = std::fma(a, k, -b);
  if (S4_LIKELY(r == r && (bits(r) & 0x1FFFFFFFull) != 0x10000000ull)) return r;
  return r == r ? fix_tie(r, a, k, -b) : nan_result(a, b, c);
}
S4_HOT double negated(double r) { return S4_LIKELY(r == r) ? -r : r; }   // a NaN is not negated

inline uint64_t fctiw(double b, bool truncate) {
  uint32_t v;
  if (b != b) v = 0x80000000u;
  else {
    const double r = truncate ? std::trunc(b) : std::nearbyint(b);
    v = r >= 2147483648.0 ? 0x7FFFFFFFu : r < -2147483648.0 ? 0x80000000u : (uint32_t)(int32_t)r;
  }
  return 0xFFF8000000000000ull | v | (v == 0 && std::signbit(b) ? 0x100000000ull : 0);
}
inline void fcmp(Context& c, int field, double a, double b) {
  c.cr[field] = (uint8_t)((a != a || b != b) ? 1 : a < b ? 8 : a > b ? 4 : 2);
}
// lfs and stfs move bits, they do no arithmetic: a signalling NaN stays one.
S4_RARE inline double lfs_rare(uint32_t v) {
  if ((v & 0x7F800000u) == 0) return (double)std::bit_cast<float>(v);   // subnormal, exact as a double
  return std::bit_cast<double>(((uint64_t)(v & 0xC0000000u) << 32) | 0x3800000000000000ull | ((uint64_t)(v & 0x3FFFFFFFu) << 29));
}
S4_HOT double from_single(uint32_t v) {
  const uint32_t e = v & 0x7F800000u;
  if (S4_LIKELY((e && e != 0x7F800000u) || !(v << 1))) return (double)std::bit_cast<float>(v);
  return lfs_rare(v);
}
S4_RARE inline uint32_t stfs_rare(uint64_t x, bool flush) {
  const uint32_t e = (uint32_t)(x >> 52) & 0x7FF;
  if (flush) return (uint32_t)(x >> 32) & 0x80000000u;
  if (e >= 874) return ((0x80000000u | (uint32_t)((x & 0x000FFFFFFFFFFFFFull) >> 21)) >> (905 - e)) | ((uint32_t)(x >> 32) & 0x80000000u);
  return ((uint32_t)(x >> 32) & 0xC0000000u) | ((uint32_t)(x >> 29) & 0x3FFFFFFFu);
}
S4_HOT uint32_t to_single(double d, bool flush = false) {
  const uint64_t x = bits(d);
  if (S4_LIKELY((x & 0x7FF0000000000000ull) > (896ull << 52) || !(x << 1)))
    return ((uint32_t)(x >> 32) & 0xC0000000u) | ((uint32_t)(x >> 29) & 0x3FFFFFFFu);
  return stfs_rare(x, flush);
}

}  // namespace ppc
