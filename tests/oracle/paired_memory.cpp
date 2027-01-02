// SPDX-License-Identifier: GPL-2.0-or-later
// clang++ -O3 -std=c++20 -DS4_LOCAL_STEP_MATH -ffp-contract=off -fno-strict-aliasing -Iruntime/ppc
//   tests/oracle/paired_memory.cpp runtime/ppc/ppc_runtime.cpp -o paired_memory
#include "ppc.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace ppc {
// Confirm the fallback still reaches the mapping one word at a time.
uint8_t mapped[8];
unsigned accesses;
uint8_t* region(uint32_t ea, uint32_t bytes, bool) {
  if (ea != MEM1_BASE + (accesses % 2)*4 || bytes != 4) std::exit(2);
  ++accesses;
  return mapped + (ea - MEM1_BASE);
}
[[noreturn]] void fatal(Context&, const char*, uint32_t) { std::exit(3); }
}

namespace {
using namespace ppc;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"failure at %d\n",__LINE__); std::exit(1); } } while (0)
constexpr unsigned page = 1 << PAGE_SHIFT;
using Memory = std::array<uint8_t, 4*page>;

void test() {
  constexpr uint32_t words[] = {0,0x80000000,1,0x807fffff,0x00800000,0x3f800000,0xc0f00000,
                                0x7f7fffff,0x7f800000,0xff800000,0x7f800001,0xffc12345};
  Context c{};
  Memory m{}, expected{};
  unsigned cases = 0;
  for (unsigned w : {0,1}) for (unsigned ea = page-8; ea <= page+7; ++ea)
    for (auto a : words) for (auto b : words) {
      st32(c,m.data(),ea,a);
      st32(c,m.data(),ea+4,b);
      c.gqr[6] = 0x3f003f00; // nonzero scales do not affect float lanes
      psq_load(c,m.data(),ea,31,w,6);
      CHECK(c.f[31].u0 == bits(from_single(a)));
      CHECK(c.f[31].u1 == bits(w ? 1.0 : from_single(b)));
      m.fill(0xa5);
      expected = m;
      st32(c,expected.data(),ea,to_single(c.f[31].ps0,true));
      if (!w) st32(c,expected.data(),ea+4,to_single(c.f[31].ps1,true));
      std::fill_n(g_dirty,4,0);
      psq_store(c,m.data(),ea,31,w,6);
      CHECK(m == expected);
      for (unsigned p = 0; p < 4; ++p)
        CHECK(g_dirty[p] == (p >= ea/page && p <= (ea+(w ? 3 : 7))/page));
      ++cases;
    }
  c.f[0].ps0 = 1.0;
  c.f[0].ps1 = 2.0;
  psq_store(c,m.data(),MEM1_BASE,0,0,0);
  psq_load(c,m.data(),MEM1_BASE,1,0,0);
  CHECK(accesses == 4 && c.f[1].ps0 == 1.0 && c.f[1].ps1 == 2.0);
  std::printf("PASS %u scalar comparisons and mapped lane order\n",cases);
}

void bench(unsigned loads, unsigned stores, bool zeros = false) {
  Context c{};
  Memory m{};
  for (unsigned i=0; i<m.size(); i+=4) {
    const bool zero = zeros && ((i*2654435761u) & (1u<<31));
    st32(c,m.data(),i,zero ? (i&4u ? 0x80000000u : 0u) : 0x3f000000u+i);
  }
  using Clock = std::chrono::steady_clock;
  double samples[11];
  for (auto& ns : samples) {
    auto start = Clock::now();
    for (unsigned i=0; i<100000; ++i) {
      const unsigned at = (i*12) & 8191;
      for (unsigned n=0; n<loads; ++n) psq_load(c,m.data(),at+8*n,n,0,0);
      for (unsigned n=0; n<stores; ++n) psq_store(c,m.data(),at+4096+8*n,n,0,0);
    }
    ns = std::chrono::duration<double,std::nano>(Clock::now()-start).count() / (100000*(loads+stores));
  }
  std::sort(samples,samples+11);
  std::printf("%u/%u median %.3f ns/op (synthetic RAM)\n",loads,stores,samples[5]);
}
}

int main(int argc, char** argv) {
  test();
  if (argc == 2 && !std::strcmp(argv[1],"--bench")) {
    bench(10,1);
    bench(3,2);
    bench(8,8);
    std::puts("Signed-zero mix");
    bench(10,1,true);
    bench(3,2,true);
    bench(8,8,true);
  }
}
