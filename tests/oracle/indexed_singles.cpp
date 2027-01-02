// SPDX-License-Identifier: GPL-3.0-or-later
// Generated inputs are all synthetic. Build with test_indexed_singles.py.
#include "indexed_cases.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
using namespace ppc;
void check(bool ok) { if (!ok) std::abort(); }
constexpr uint32_t invalid = RAM_SIZE - 3;
struct Fault { uint32_t address; };
struct State {
  std::array<uint8_t, 16384> ram{};
  Context cpu{};
  std::array<uint8_t, PAGE_COUNT> dirty{};
  uint32_t fault{}, polls{}, mapped{};
  uint64_t observed{};
  bool same(const State& rhs) const {
    return !std::memcmp(&cpu, &rhs.cpu, sizeof cpu) && ram == rhs.ram && dirty == rhs.dirty &&
           fault == rhs.fault && polls == rhs.polls && mapped == rhs.mapped && observed == rhs.observed;
  }
};
State initial, a, b;
State* active;
void put(uint32_t address, uint32_t bits) {
  check(address <= initial.ram.size()-4);
  bits = swapped(bits);
  std::memcpy(initial.ram.data()+address, &bits, 4);
}
void prepare(uint32_t x, uint32_t y, uint32_t dest, unsigned edges, unsigned ni) {
  initial = {};
  auto& c = initial.cpu;
  c.r[3] = x; c.r[5] = y; c.r[10] = dest;
  c.r[0] = 31; c.r[11] = 499;
  c.f[6].ps0 = 12; c.f[6].ps1 = 13;
  c.f[7].ps0 = 14; c.f[7].ps1 = 15;
  c.f[9].ps0 = -0.375;
  c.backedges = edges;
  c.fpscr = ni ? FPSCR_NI : 0;
  for (uint32_t i=0;i<initial.ram.size();i+=4)
    put(i, 0x3e000000u | ((i*234193u) & 0x00ffffffu));
}
} // namespace

namespace ppc {
alignas(64) uint8_t g_dirty[PAGE_COUNT]{};
uint8_t* g_memory;
[[noreturn]] void fatal(Context&, const char*, uint32_t addr) { throw Fault{addr}; }
uint8_t* region(uint32_t address, uint32_t bytes, bool write) {
  if (write || bytes != 4 || address-MEM1_BASE > 4096-4) return nullptr;
  ++active->mapped;
  const auto& c = active->cpu;
  active->observed = active->observed*37 + c.f[6].u1 + c.r[0] + c.r[11];
  return active->ram.data() + (address-MEM1_BASE);
}
void loop_poll(Context& c) {
  ++active->polls;
  active->observed = active->observed*31 + c.f[6].u0 + c.f[7].u1 + c.r[4] +
                     g_dirty[0] + 2*g_dirty[1];
  c.f[9].ps0 = -c.f[9].ps0;
  active->ram[68] ^= 2;
}
} // namespace ppc

namespace {
using Clock = std::chrono::steady_clock;
double run(Fn fn, State& s, int count) {
  s = initial;
  active = &s;
  g_memory = s.ram.data();
  std::copy(s.dirty.begin(), s.dirty.end(), g_dirty);
  const auto start = Clock::now();
  try {
    for (int i=0;i<count;++i) {
      s.cpu.r[4] = 0;
      fn(s.cpu, s.ram.data());
      std::atomic_signal_fence(std::memory_order_seq_cst);
    }
  } catch (Fault f) {
    s.fault = f.address;
  }
  const auto end = Clock::now();
  std::copy_n(g_dirty, PAGE_COUNT, s.dirty.begin());
  return std::chrono::duration<double, std::nano>(end-start).count();
}
unsigned verify(Fn plain, Fn packed) {
  constexpr uint32_t data[] = {0, 0x80000000, 1, 0x807fffff, 0x00800000, 0x80800000, 0x3f800000,
    0x7f7fffff, 0x7f800000, 0xff800000, 0x7fc12345, 0xff812345};
  unsigned cases = 0;
  const auto original = _mm_getcsr();
  for (unsigned mode=0;mode<4;++mode) for (unsigned flush=0;flush<2;++flush)
    for (unsigned ni=0;ni<2;++ni) {
      _mm_setcsr((original & ~0xe040u) | (mode << 13) | (flush ? 0x8040u : 0u));
      for (uint32_t x : data) for (uint32_t y : data) {
        prepare(4, 4096, 8192, 1023, ni);
        put(4,x); put(4096,y);
        run(plain,a,1); run(packed,b,1);
        check(a.same(b) && a.polls == 1 && a.fault == 0);
        ++cases;
      }
      constexpr uint32_t layouts[][3] = {
        {0,0,0}, {3,4095,8191}, {4,4096,4096}, {5,5,9},
        {MEM1_BASE,256,4094}, {37,MEM1_BASE,4094}, {MEM1_BASE,MEM1_BASE,8192},
        {invalid, 4096, 8192}, {37, invalid, 8192}, {MEM1_BASE, invalid, 8192},
        {12, 256, invalid}, {MEM1_BASE+4092, 4096, 8192},
      };
      for (auto& t : layouts) {
        prepare(t[0],t[1],t[2],1007,ni);
        run(plain,a,1); run(packed,b,1);
        check(a.same(b));
        if (t[0]==invalid || t[1]==invalid || t[2]==invalid) check(a.fault==invalid);
        ++cases;
      }
    }
  _mm_setcsr(original);
  return cases;
}
void timing(Fn plain, Fn packed, unsigned gap, bool zeros) {
  prepare(0,4096,8192,0,0);
  if (zeros) initial.ram.fill(0);
  constexpr int n = 7*2000;
  std::array<double,9> x{},y{};
  run(plain,a,64); run(packed,b,64); check(a.same(b));
  for (unsigned i=0;i<x.size();++i) {
    if (i&1) { y[i]=run(packed,b,n); x[i]=run(plain,a,n); }
    else { x[i]=run(plain,a,n); y[i]=run(packed,b,n); }
    check(a.same(b) && !a.fault && a.polls && a.cpu.backedges == 127u*n);
  }
  std::sort(x.begin(),x.end()); std::sort(y.begin(),y.end());
  std::printf("synthetic rotates=%u zeros=%u ns/row scalar=%.3f pair=%.3f ratio=%.3f\n",
              gap, unsigned(zeros), x[4]/(128*n), y[4]/(128*n), y[4]/x[4]);
}
} // namespace

int main(int argc, char** argv) {
  prepare(0,4096,8192,0,0);
  Context c{};
  check(ppc::indexed_singles(c, initial.ram.data(), 0, 4096, 1, 2));
  check(c.f[1].ps0 == 0.125 && c.f[1].u0 == c.f[1].u1);
  put(0, 0x7f800001);
  check(!ppc::indexed_singles(c, initial.ram.data(), 0, 4096, 1, 2));
  for (uint32_t e=0;e<256;++e) for (uint32_t sign : {0u,0x80000000u})
    for (uint32_t tail : {0u,1u,0x00400000u,0x007fffffu}) {
      const uint32_t v = sign | (e << 23) | tail;
      for (unsigned lane : {0u,1u}) {
        put(lane ? 0 : 4096,0x3f800000);
        put(lane ? 4096 : 0,v);
        bool used = ppc::indexed_singles(c,initial.ram.data(),0,4096,1,2);
        check(used == (!tail || (e != 0 && e != 255)));
        if (used) check(c.f[1+lane].u0 == bits(ppc::from_single(v)));
      }
    }
  std::puts("PASS 4096 lane, sign, exponent and fraction checks");
  const auto cases = verify(plain0, packed0) + verify(plain1, packed1);
  std::printf("synthetic indexed equivalence cases=%u\n", cases);
  if (argc == 2 && std::string_view(argv[1]) == "--bench")
    for (bool zeros : {false,true}) {
      timing(plain0,packed0,0,zeros);
      timing(plain1,packed1,2,zeros);
    }
}
