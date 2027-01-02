// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic only. Compile separately from ppc_runtime.cpp, without LTO.
#include <algorithm>
#include <array>
#include <atomic>
#include <cfenv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include "local_packed_calls.h"

namespace ppc {
constexpr unsigned page = 1u << PAGE_SHIFT;
struct Touch {
  uint32_t address, bytes;
  bool write;
  bool operator==(const Touch&) const = default;
};
static std::array<Touch,2> trace;
static unsigned count, available;
static std::array<uint8_t,16> aux;
uint8_t* region(uint32_t ea, uint32_t bytes, bool write) {
  if (count == trace.size()) std::abort();
  trace[count++] = {ea,bytes,write};
  const uint32_t offset = ea - MEM1_BASE;
  if (offset >= available || bytes > available-offset) return nullptr;
  if (write) g_dirty[RAM_SIZE >> PAGE_SHIFT] = 1;
  return aux.data()+offset;
}
[[noreturn]] void fatal(Context&, const char*, uint32_t address) { throw address; }
void loop_poll(Context&) {}
}

namespace {
using namespace ppc;
static void check(bool ok) { if (!ok) std::abort(); }
using Transfer = void (*)(Context&,uint8_t*,uint32_t,uint32_t,uint32_t,uint32_t);
static_assert(&psq_load != &local_pair_load && &psq_store != &local_pair_store);
struct Observed {
  std::array<uint8_t,3*page> ram{};
  std::array<uint8_t,sizeof(Context)> regs{};
  decltype(aux) mapped{};
  decltype(trace) accesses{};
  std::array<uint8_t,4> dirty{};
  unsigned touched{}, fault_address{};
  bool fault{};
  bool operator==(const Observed&) const = default;
};
struct Input {
  uint32_t ea, width, i, q, reg, limit;
  uint64_t first, second;
};

static Observed observe(const Input& x, bool store, bool local) {
  Observed result;
  Context c{};
  for (unsigned j=0; j<32; ++j) {
    c.r[j] = j*17u;
    c.f[j].u0 = j;
    c.f[j].u1 = ~uint64_t(j);
  }
  c.f[x.reg].u0=x.first;
  c.f[x.reg].u1=x.second;
  for (auto& q:c.gqr) q=0x00030003;
  c.gqr[x.i]=x.q;
  auto m=result.ram.data();
  result.ram.fill(0x5a);
  aux.fill(0xa5);
  const auto pair=swapped(x.first);
  if (x.ea<=result.ram.size()-8) std::memcpy(m+x.ea,&pair,8);
  else std::memcpy(aux.data(),&pair,8);
  available=x.limit;
  trace={};
  count=0;
  g_dirty[0]=g_dirty[1]=g_dirty[RAM_SIZE>>PAGE_SHIFT]=0;
  g_dirty[2]=0x73;
  try {
    if (local) {
      if (store) ppc::local_pair_store(c,m,x.ea,x.reg,x.width,x.i);
      else ppc::local_pair_load(c,m,x.ea,x.reg,x.width,x.i);
    } else {
      Transfer op=store ? &ppc::psq_store : &ppc::psq_load;
      op(c,m,x.ea,x.reg,x.width,x.i);
    }
  } catch (uint32_t address) {
    result.fault=true;
    result.fault_address=address;
  }
  result.touched=count;
  result.accesses=trace;
  result.mapped=aux;
  std::memcpy(result.regs.data(),&c,sizeof c);
  result.dirty={g_dirty[0],g_dirty[1],g_dirty[2],g_dirty[RAM_SIZE>>PAGE_SHIFT]};
  return result;
}

static void differential() {
  std::mt19937_64 rand(451);
  constexpr uint64_t special[]={
    0,0x8000000000000000ull,1,0x8000000000000001ull,0x380fffffffffffffull,
    0x3810000000000000ull,0xb80fffffffffffffull,0xb810000000000000ull,
    0x3ff000001fffffffull,0x7ff0000000000000ull,0x7ff0000000000001ull,0xfff8000000000001ull,
    0x7f800001ff800001ull,0x8000000100000001ull,0x008000007f7fffffull,0xff8000007f800000ull};
  unsigned comparisons=0;
  auto compare=[&](Input x) {
    for (bool store:{false,true}) {
      const auto ref=observe(x,store,false);
      const auto trial=observe(x,store,true);
      check(ref==trial);
      ++comparisons;
    }
  };
  for (auto mode:{FE_TONEAREST,FE_TOWARDZERO,FE_UPWARD,FE_DOWNWARD}) {
    check(std::fesetround(mode)==0);
    for (uint32_t j=0;j<1024;++j) {
      const auto a=j<256 ? special[j%16] : rand();
      const auto b=j<256 ? special[j/16] : rand();
      compare({page-8+(j&15),0,j&7,uint32_t(rand())&~0x70007u,j&31,16,a,b});
    }
    for (unsigned type=0;type<8;++type)
      for (unsigned w=0;w<2;++w)
        for (unsigned scale:{0u,31u,32u,63u})
          for (unsigned limit:{0u,1u,2u,4u,8u}) {
            const uint32_t q=(type<<16)|(scale<<24)|(7-type)|((63-scale)<<8);
            for (auto ea:{page-3,MEM1_BASE,0xfffffffcu})
              compare({ea,w,type,q,31,limit,rand(),rand()});
          }
  }
  check(std::fesetround(FE_TONEAREST)==0);
  std::printf("PASS %u transfer comparisons\n",comparisons);
}

struct Work {
  Context c{};
  std::array<uint8_t,3*page> ram{};
  std::array<uint8_t,3> dirty{};
};
template<bool Local,bool Math>
[[gnu::noinline]] void run(Context& __restrict c,uint8_t* __restrict m,unsigned n) {
  for (unsigned j=0;j<n;++j) {
    const uint32_t x=(j&511)*8;
    const uint32_t y=page+((j*37)&511)*8;
    if constexpr (Local) {
      ppc::local_pair_load(c,m,x,5,0,0);
      ppc::local_pair_load(c,m,y,7,0,0);
    } else {
      (ppc::psq_load)(c,m,x,5,0,0);
      (ppc::psq_load)(c,m,y,7,0,0);
    }
    if constexpr (Math) {
      const double a=fs(c,madds(c.f[5].ps0,c.f[9].ps0,c.f[7].ps0));
      const double b=fs(c,madds(c.f[5].ps1,c.f[9].ps1,c.f[7].ps1));
      c.f[7].ps0=a;
      c.f[7].ps1=b;
    }
    if constexpr (Local) {
      ppc::local_pair_store(c,m,x,7,0,0);
      ppc::local_pair_store(c,m,Math ? 2*page+x : y,5,0,0);
    } else {
      (ppc::psq_store)(c,m,x,7,0,0);
      (ppc::psq_store)(c,m,Math ? 2*page+x : y,5,0,0);
    }
    backedge(c);
  }
}

template<bool Math> void bench() {
  constexpr unsigned n=131072;
  Work seed{};
  seed.c.f[9].ps0=0.625; seed.c.f[9].ps1=-0.375;
  for (unsigned i=0;i<seed.ram.size();i+=4) {
    const float f=float((i*73u)%541+1)/1024.0f;
    const auto v=swapped(std::bit_cast<uint32_t>(f));
    std::memcpy(seed.ram.data()+i,&v,4);
  }
  Work reference{};
  std::array<double,9> base{},trial{},ratio{};
  for (int r=-1;r<9;++r) {
    double times[2]={};
    for (int turn=0; turn<4; ++turn) {
      const bool local=turn==1 || turn==2;
      auto work=seed;
      std::fill_n(g_dirty,3,0);
      std::atomic_signal_fence(std::memory_order_seq_cst);
      const auto start=std::chrono::steady_clock::now();
      if (local) run<true,Math>(work.c,work.ram.data(),n);
      else run<false,Math>(work.c,work.ram.data(),n);
      const auto stop=std::chrono::steady_clock::now();
      std::atomic_signal_fence(std::memory_order_seq_cst);
      times[local]+=std::chrono::duration<double,std::nano>(stop-start).count();
      std::copy_n(g_dirty,3,work.dirty.begin());
      if (r==-1 && turn==0) reference=work;
      else check(!std::memcmp(&reference.c,&work.c,sizeof(Context)) &&
                 reference.ram==work.ram && reference.dirty==work.dirty);
    }
    if (r>=0) {
      base[r]=times[0]/(2*n);
      trial[r]=times[1]/(2*n);
      ratio[r]=times[1]/times[0];
    }
  }
  const auto median=[](auto v) { std::sort(v.begin(),v.end()); return v[v.size()/2]; };
  std::printf("%s ns/iteration baseline=%.3f caller=%.3f median_ratio=%.4f\n",
              Math ? "paired-math" : "transfer",median(base),median(trial),median(ratio));
}
}  // namespace

int main(int argc,char** argv) {
  differential();
  if (argc==1) return 0;
  if (argc!=2 || std::strcmp(argv[1],"--bench")) return 2;
#if defined(__AVX2__) && !defined(__FAST_MATH__)
  bench<false>();
  bench<true>();
#else
  std::puts("Timing requires AVX2 without fast math");
  return 2;
#endif
}
