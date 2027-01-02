// Synthetic dispatch comparison. Link the real dispatch.cpp separately without LTO.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "ppc.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace ppc {
alignas(64) uint8_t g_dirty[PAGE_COUNT];
struct Fault { uint32_t address; };
[[noreturn]] void fatal(Context&, const char* reason, uint32_t address) {
  if (std::strcmp(reason, "call to an address with no function")) std::abort();
  throw Fault{address};
}
}  // namespace ppc

namespace {
using ppc::Context;
using ppc::Fn;
using ppc::set_function;
using ppc::lookup;
constexpr uint32_t address(unsigned i) { return i * 65536u + 4u * i; }
struct State {
  Context cpu;
  uint8_t ram[256];
};

template<unsigned Index>
void target(Context& c, uint8_t* m) {
  c.r[3] = std::rotl(c.r[3] + (Index + 1) * 37u, Index + 1) ^ c.lr;
  m[c.r[3] & 255] ^= uint8_t(c.r[3] >> 11);
  c.cr[0] = uint8_t(2u << (Index % 3));
  ++c.r[31];
}
constexpr Fn targets[] = {target<0>, target<1>, target<2>, target<3>,
                          target<4>, target<5>, target<6>, target<7>};

template<bool local>
S4_HOT void dispatch(Context& c, uint8_t* m, uint32_t a) {
  if constexpr (local) ppc::dispatch_detail::invoke(c, m, a);
  else ppc::call(c, m, a);
}

template<bool local>
void replace_and_reenter(Context& c, uint8_t* m) {
  set_function(address(3), target<7>);
  dispatch<local>(c, m, address(3));
}

template<bool local>
void validate() {
  State s;
  std::memset(&s, 0, sizeof s);
  for (uint32_t ea : {0u, 4u, 65532u, 65536u, 0xFFFFFFFCu}) {
    for (Fn f : {targets[0], targets[1]}) {
      set_function(ea, f);
      if (lookup(ea) != f) std::abort();
      State expected;
      std::memcpy(&expected, &s, sizeof s);
      f(expected.cpu, expected.ram);
      dispatch<local>(s.cpu, s.ram, ea);
      if (std::memcmp(&expected, &s, sizeof s)) std::abort();
      for (unsigned low = 1; low <= 3; ++low) {
        if (lookup(ea + low)) std::abort();
        try { dispatch<local>(s.cpu, s.ram, ea + low); std::abort(); }
        catch (const ppc::Fault& fault) { if (fault.address != ea + low) std::abort(); }
      }
    }
    set_function(ea, nullptr);
    try { dispatch<local>(s.cpu, s.ram, ea); std::abort(); }
    catch (const ppc::Fault& fault) { if (fault.address != ea) std::abort(); }
  }
  // A page that has never had a function.
  try { dispatch<local>(s.cpu, s.ram, address(19)); std::abort(); }
  catch (const ppc::Fault& fault) { if (fault.address != address(19)) std::abort(); }
  set_function(address(3), replace_and_reenter<local>);
  State expected;
  std::memcpy(&expected, &s, sizeof s);
  for (int k = 0; k < 2; ++k) {
    target<7>(expected.cpu, expected.ram);
    dispatch<local>(s.cpu, s.ram, address(3));
    if (lookup(address(3)) != target<7> || std::memcmp(&expected, &s, sizeof s)) std::abort();
  }
}

// Eight static sites. Each resolves a guest address at execution time. Use
// separate targets per site, one shared target, and a changing-target control.
template<bool local, unsigned site>
S4_HOT void invoke(State& s) {
  auto& c = s.cpu;
  c.ctr = c.r[4 + site];
  c.lr = 4u * (1u + site);
  dispatch<local>(c, s.ram, c.ctr & ~3u);
  ppc::returned(c, 4u * (1u + site));
}

template<bool local>
__attribute__((noinline)) void exercise(State& s, unsigned groups, unsigned mode) {
  for (unsigned i = 0; i < groups; ++i) {
    if (mode == 2) {
      const unsigned which = i & 7u;
      s.cpu.r[4 + which] = address((s.cpu.r[3] >> 20) & 7);
    }
    invoke<local, 0>(s); invoke<local, 1>(s);
    invoke<local, 2>(s); invoke<local, 3>(s);
    invoke<local, 4>(s); invoke<local, 5>(s);
    invoke<local, 6>(s); invoke<local, 7>(s);
  }
}

void reset(State& s, unsigned mode, unsigned seed) {
  std::memset(&s, 0, sizeof s);
  s.cpu.r[3] = seed;
  for (unsigned i = 0; i < 8; ++i) s.cpu.r[4 + i] = address(mode == 1 ? 1 : i);
}

template<bool local>
double timed(State& s, unsigned mode, unsigned seed) {
  constexpr unsigned groups = 1u << 18;
  reset(s, mode, seed);
  using Clock = std::chrono::steady_clock;
  const auto before = Clock::now();
  exercise<local>(s, groups, mode);
  const auto elapsed = Clock::now() - before;
  if (s.cpu.r[31] != 8 * groups) std::abort();
  return std::chrono::duration<double, std::nano>(elapsed).count() / (8 * groups);
}

void benchmark(unsigned mode) {
  std::array<double, 9> ratios{};
  for (unsigned i = 0; i <= ratios.size(); ++i) {
    const auto seed = 83 + 17 * i;
    State a, b, c, d;
    const double aa = timed<false>(a, mode, seed);
    const double bb = timed<true>(b, mode, seed);
    const double cc = timed<true>(c, mode, seed);
    const double dd = timed<false>(d, mode, seed);
    if (std::memcmp(&a, &b, sizeof a) || std::memcmp(&a, &c, sizeof a) ||
        std::memcmp(&a, &d, sizeof a)) std::abort();
    if (i == 0) continue;
    ratios[i-1] = (bb + cc) / (aa + dd);
    std::printf("mode %u ABBA %u ns/call %.3f %.3f %.3f %.3f sum %08X\n",
                mode, i, aa, bb, cc, dd, a.cpu.r[3]);
  }
  std::sort(ratios.begin(), ratios.end());
  std::printf("mode %u median trial/stock %.4f\n", mode, ratios[ratios.size()/2]);
}
}  // namespace

int main(int argc, char** argv) {
  validate<false>();
  validate<true>();
  for (unsigned i = 0; i < 8; ++i) set_function(address(i), targets[i]);
  for (unsigned mode = 0; mode < 3; ++mode) {
    State a, b;
    reset(a, mode, 94);
    reset(b, mode, 94);
    for (unsigned k = 1; k <= 64; ++k) {
      exercise<false>(a, k, mode);
      exercise<true>(b, k, mode);
      if (std::memcmp(&a, &b, sizeof a) || a.cpu.r[31] != 4 * k * (k + 1)) std::abort();
    }
  }
  std::puts("dispatch replacement, fault, reentry and state checks passed");
  if (argc == 1) return 0;
  if (argc != 2 || std::strcmp(argv[1], "--bench")) return 2;
#if defined(S4_LOCAL_CALL_SITES) && S4_LOCAL_CALL_SITES
  std::puts("Use the stock build for the in-process stock vs local timing comparison");
  return 2;
#else
  for (unsigned mode = 0; mode < 3; ++mode) benchmark(mode);
  return 0;
#endif
}
