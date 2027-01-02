// SPDX-License-Identifier: GPL-3.0-or-later
// Build via test_single_copy.py. Both variants use the actual emitter.
#include "copy_cases.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
using namespace ppc;
constexpr uint32_t page = 1u << PAGE_SHIFT;
void check(bool ok) { if (!ok) std::abort(); }
struct Fault { uint32_t at; };
struct Memory {
  std::array<uint8_t, 4*page> ram;
  std::array<uint8_t, 3*LC_SIZE> cache;
  std::array<uint8_t, 2*page> mapped;
  unsigned generations = 0;
  bool operator==(const Memory&) const = default;
};
struct State {
  Memory mem;
  Context cpu;
  std::array<uint8_t, PAGE_COUNT> dirty;
  uint32_t fault;
  unsigned polls;
  uint64_t observed;
  bool same(const State& rhs) const {
    return mem == rhs.mem && dirty == rhs.dirty && fault == rhs.fault &&
           polls == rhs.polls && observed == rhs.observed &&
           !std::memcmp(&cpu, &rhs.cpu, sizeof cpu);
  }
};
State initial{}, reference{}, candidate{};
State* active;
void use(State& s) {
  active = &s;
  g_memory = s.mem.ram.data();
  std::copy(s.dirty.begin(),s.dirty.end(),g_dirty);
}
void finish() { std::copy_n(g_dirty,PAGE_COUNT,active->dirty.begin()); }
uint64_t hash(uint64_t h, const void* data, size_t n) {
  const auto* input = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < n; ++i) h = (h ^ input[i]) * 1099511628211ull;
  return h;
}
} // namespace

namespace ppc {
alignas(64) uint8_t g_dirty[PAGE_COUNT]{};
uint8_t* g_memory;
[[noreturn]] void fatal(Context&, const char*, uint32_t at) { throw Fault{at}; }
uint8_t* region(uint32_t ea, uint32_t bytes, bool write) {
  uint32_t off = ea - LC_BASE;
  uint32_t backing;
  uint8_t* p;
  if (off < 3*LC_STEP && off%LC_STEP < LC_SIZE && bytes <= LC_SIZE - off%LC_STEP) {
    uint32_t index = off/LC_STEP*LC_SIZE + off%LC_STEP;
    p = active->mem.cache.data()+index;
    backing = RAM_SIZE+MEM1_SIZE+BUCKET_SIZE+index;
  } else if (ea-MEM1_BASE < 2*page && bytes <= 2*page - (ea-MEM1_BASE)) {
    p = active->mem.mapped.data()+(ea-MEM1_BASE);
    backing = RAM_SIZE+(ea-MEM1_BASE);
    if (write) ++active->mem.generations;
  } else return nullptr;
  if (write) g_dirty[backing >> PAGE_SHIFT] = g_dirty[(backing+bytes-1) >> PAGE_SHIFT] = 1;
  return p;
}
void loop_poll(Context& c) {
  ++active->polls;
  auto h = hash(459,&c,sizeof c);
  h = hash(h,active->mem.ram.data(),active->mem.ram.size());
  h = hash(h,active->mem.cache.data(),active->mem.cache.size());
  active->observed = hash(h,g_dirty,PAGE_COUNT);
  c.so ^= 1;
  c.f[9].u0 ^= 1;
  if (c.r[1] < active->mem.ram.size()-8) g_memory[c.r[1]+4] ^= 1;
}
} // namespace ppc

namespace {
void fill(uint8_t* bytes, size_t len) {
  for (size_t i=0;i<len;++i) bytes[i]=uint8_t(34 + (37*i)%46);
}
void prepare(uint32_t source, uint32_t dest, uint32_t edges, uint32_t index) {
  fill(initial.mem.ram.data(), initial.mem.ram.size());
  fill(initial.mem.cache.data(), initial.mem.cache.size());
  fill(initial.mem.mapped.data(), initial.mem.mapped.size());
  auto& c = initial.cpu;
  c.r[1]=source-4; c.r[2]=dest-4; c.r[5]=index; c.backedges=edges;
  c.cr[0]=8; c.cr[5]=6; c.fpscr=FPSCR_NI; c.so=edges&1; c.ca=1;
  c.f[9].u1=7;
  initial.dirty[3]=1;
}
unsigned comparisons=0, accepted=0, faults=0, polls=0;

template<unsigned N, Fn A, Fn B>
void verify() {
  auto test = [&](bool want, bool fault=false, bool poll=false) {
    candidate = initial;
    use(candidate);
    auto& c=candidate.cpu;
    const bool hit = single_copy<N>(c,g_memory,c.r[1],c.r[2],c.r[5],c.f[9]);
    finish();
    check(hit==want);
    if (!hit) check(candidate.same(initial));
    auto run = [](State& s, Fn fn) {
      s=initial;
      use(s);
      try { fn(s.cpu,g_memory); }
      catch (const Fault& ex) { s.fault = ex.at; }
      finish();
    };
    run(reference,A);
    if (hit) check(candidate.same(reference));
    run(candidate,B);
    check(candidate.same(reference));
    check((reference.fault != 0) == fault && (reference.polls != 0) == poll);
    ++comparisons; accepted+=hit; faults+=fault; polls+=poll;
  };
  constexpr uint32_t n=4*N;
  for (uint32_t i=0;i<8;++i) {
    prepare(64+i,page-1-i,1024-N,0);
    test(true);
    check(reference.dirty[0] && reference.dirty[1] && !reference.dirty[2]);
    prepare(64+i,page-1-i,1025-N,0);
    test(false,false,true);
  }
  for (uint32_t edges : {0u,1023u,UINT32_MAX}) {
    prepare(128,128,edges,0); test(false,false,edges!=0);
    prepare(128,129,edges,0); test(false,false,edges!=0);
    prepare(129,128,edges,0); test(false,false,edges!=0);
    prepare(128,128+n,edges,0); test(!edges,false,edges!=0);
  }
  prepare(128,2*page+1,0,1); test(false);
  prepare(0,2*page+1,0,0); test(false);
  prepare(128,0,0,0); test(false);
  prepare(128,MEM1_BASE+8,0,0); test(false);
  check(reference.mem.generations == N);
  prepare(MEM1_BASE+8,256,0,0); test(false);
  for (uint32_t bank=0;bank<3;++bank) {
    uint32_t base=LC_BASE+bank*LC_STEP;
    prepare(base+LC_SIZE-n,256,0,0); test(true);
    prepare(256,base+page-1,0,0); test(true);
    prepare(base+8,base+8+n,0,0); test(true);
    prepare(base+LC_SIZE-n+4,256,0,0); test(false,true);
    prepare(256,base+LC_SIZE-n+4,0,0); test(false,true);
    prepare(base+LC_SIZE,256,0,0); test(false,true);
  }
  for (uint32_t x : {0u,0x80000000u,0x00800000u,0xff7fffffu,1u,0x807fffffu,
                     0x7f800000u,0xff800000u,0x7fc12345u,0xff800001u}) {
    for (uint32_t at : {0u,N/2,N-1}) {
      prepare(128,2*page,0,0);
      auto raw=swapped(x);
      std::memcpy(initial.mem.ram.data()+128+4*at,&raw,4);
#if defined(__SSE2__)
      test(true);
      const auto csr=_mm_getcsr();
      _mm_setcsr(csr | (1u << 6));
      test(false);
      _mm_setcsr(csr);
#else
      const uint32_t mag=x&0x7fffffffu;
      test(!mag || (mag>=0x00800000u && mag<0x7f800000u));
#endif
    }
  }
}

template<unsigned N>
void bench(Fn plain, Fn fast) {
  constexpr unsigned blocks=200000;
  prepare(128,2*page,0,0);
  auto measure = [&](Fn fn, bool baseline) {
    using Clock=std::chrono::steady_clock;
    auto& s = baseline ? reference : candidate;
    s=initial;
    use(s);
    auto& c=s.cpu;
    uint64_t accum=0;
    std::atomic_signal_fence(std::memory_order_seq_cst);
    const auto start=Clock::now();
    for (unsigned i=0;i<blocks;++i) {
      c.r[1]=124+4*(i&127);
      c.r[2]=2*page-4+4*((i>>1)&127);
      c.r[5]=0;
      c.backedges=i&511;
      g_memory[c.r[1]+4*N+3]=uint8_t(i);
      fn(c,g_memory);
      accum=(accum^c.f[9].u0)*1099511628211ull;
    }
    std::atomic_signal_fence(std::memory_order_seq_cst);
    const auto stop=Clock::now();
    s.observed=accum;
    finish();
    check(stop>start && !s.polls && (baseline || s.same(reference)));
    return std::chrono::duration<double,std::nano>(stop-start).count()/blocks;
  };
  measure(plain,true);
  measure(fast,false);
  std::array<double,4> a{}, b{};
  unsigned ai=0,bi=0;
  std::printf("%u words, ns/copy ",N);
  for (char arm : std::string_view("ABBABAAB")) {
    const double ns=measure(arm=='A' ? plain : fast,false);
    if (arm=='A') a[ai++]=ns;
    else b[bi++]=ns;
    std::printf("%c %.3f ",arm,ns);
  }
  auto median=[](auto v){std::sort(v.begin(),v.end());return (v[1]+v[2])/2;};
  std::printf(" median A %.3f B %.3f B/A %.3f checksum %016llx\n",
              median(a),median(b),median(b)/median(a),(unsigned long long)reference.observed);
}
} // namespace

int main(int argc, char** argv) {
#if defined(__SSE2__)
  for (uint32_t base : {0u,0x80000000u,0x7f800000u,0xff800000u}) {
    for (uint32_t i=0;i<0x800000u;++i) {
      const auto bits=base+i;
      check(ppc::to_single(ppc::from_single(bits))==bits);
    }
  }
  std::puts("PASS 33554432 binary32 exceptional and signed-zero round trips");
#endif
  verify<4,plain4,fast4>();
  verify<16,plain16,fast16>();
  verify<64,plain64,fast64>();
  std::printf("PASS %u loop comparisons, %u fast, %u faults, %u polls\n",comparisons,accepted,faults,polls);
  if (argc==1) return 0;
  if (argc!=2 || std::string_view(argv[1])!="--bench") return 2;
  bench<4>(plain4,fast4);
  bench<16>(plain16,fast16);
  bench<64>(plain64,fast64);
}
