// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone arithmetic comparisons, only synthetic inputs.
#include "ppc.h"
#include <array>
#include <algorithm>
#include <cfenv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <random>
#include "helper.inc"
template<bool subtract>
static inline double old_mac(double a, double k, double b) {
  const double addend = subtract ? -b : b;
  const double r = std::fma(a, k, addend);
  if (S4_LIKELY(r == r && (ppc::bits(r) & 0x1FFFFFFFull) != 0x10000000ull)) return r;
  return r == r ? ppc::fix_tie(r, a, k, addend) : ppc::nan_result(a, b, k);
}
using namespace ppc;
template<bool sub>
[[gnu::noinline,gnu::cold]] static double cold(const Context& c,double a,double k,double b) {
    return fs(c,sub?msubs(a,k,b):madds(a,k,b));
}
template<int version,bool sub>
inline double step(const Context& c,double a,double k,double b) {
    if constexpr (version==0) return fs(c,sub?msubs(a,k,b):madds(a,k,b));
    if constexpr (version==1) return fs(c,old_mac<sub>(a,k,b));
    double r=std::fma(a,k,sub?-b:b);
    const auto mag=bits(r)<<1;
    constexpr auto tiny=uint64_t(897)<<53, inf=uint64_t(2047)<<53;
    const bool tie=(bits(r)&0x1fffffff)==0x10000000;
    if constexpr (version==2) {
        if (S4_LIKELY(mag-tiny<inf-tiny && !tie)) return (double)(float)r;
    }
    if constexpr (version==3) return wide_mac<sub>(c,a,k,b);
    if constexpr (version==4) {
        if (S4_LIKELY((mag-tiny<inf-tiny && !tie) || mag==0)) return (double)(float)r;
    }
    if constexpr (version==5) {
        if (S4_LIKELY(mag<inf && (mag-1>=tiny-1) && !tie)) return (double)(float)r;
    }
    return cold<sub>(c,a,k,b);
}
template<int v>
void check(const Context& c,double a,double k,double b) {
    if (bits(step<v,false>(c,a,k,b))!=bits(step<0,false>(c,a,k,b)) ||
        bits(step<v,true>(c,a,k,b))!=bits(step<0,true>(c,a,k,b))) {
        std::fprintf(stderr,"difference in version %d\n",v); std::exit(2);
    }
    if constexpr(v>1) check<v-1>(c,a,k,b);
}
void verify() {
    std::mt19937_64 rng(1971);
    Context c{};
    uint64_t count=0;
    double edges[]={0.,-0.,0x1p-149,-0x1p-126,0x1p-126,0x1p-1074,1.,-2.,1.+0x1p-24,0x1p-60,-0x1p-60,
                   std::bit_cast<double>(uint64_t(0x7ff0000000000021)),NAN,INFINITY,-INFINITY};
    for (int mode:{FE_TONEAREST,FE_TOWARDZERO,FE_DOWNWARD,FE_UPWARD}) {
        if(std::fesetround(mode))std::exit(3);
        for(unsigned ni:{0u,4u}) {
            c.fpscr=ni;
            for(double a:edges) for(double b:edges) for(double f:edges) {
                check<5>(c,a,from_single(std::bit_cast<uint32_t>(float(f))),b);
                ++count;
            }
            for(int i=0;i<100000;++i) {
                const double a=std::bit_cast<double>(uint64_t(rng())), b=std::bit_cast<double>(uint64_t(rng()));
                check<5>(c,a,from_single(uint32_t(rng())),b);
                ++count;
            }
        }
    }
    if(std::fesetround(FE_TONEAREST))std::exit(3);
    std::printf("verified %llu triples per path in both signs\n",(unsigned long long)count);
}
struct Inputs { double a,k,b; };
using Data=std::array<Inputs,256>;
template<int v, bool chain>
[[gnu::noinline]] uint64_t sample(const Context& c,const Data& data,int rounds,double seed) {
    double x=seed,y=-seed;
    for(int n=0;n<rounds;++n) {
        for(const auto& row:data) {
            double p=step<v,false>(c,chain?x:row.a,row.k,row.b);
            double q=step<v,true>(c,chain?y:row.b,row.k,row.a);
            if constexpr(chain) {x=p;y=q;}
            else {x+=p;y+=q;}
        }
        asm volatile("" : "+x"(x),"+x"(y) : : "memory");
    }
    return bits(x)^(bits(y)<<1);
}
template<bool chain>
void measure(const Context& c, const Data& data, const char* mode) {
    using Clock=std::chrono::steady_clock;
    using Fn=uint64_t(*)(const Context&,const Data&,int,double);
    Fn functions[]={sample<0,chain>,sample<1,chain>,sample<2,chain>,sample<3,chain>,sample<4,chain>,sample<5,chain>};
    constexpr int rounds=2500;
    std::array<std::array<double,12>,6> times{};
    for(int trial=0;trial<12;++trial) {
        uint64_t reference=0;
        for(int i=0;i<6;++i) {
            int v=(trial+(trial<6?i:5-i))%6;
            auto start=Clock::now();
            auto value=functions[v](c,data,rounds,1.+trial/128.);
            double ns=std::chrono::duration<double,std::nano>(Clock::now()-start).count();
            if(i==0)reference=value;
            else if(value!=reference)std::exit(4);
            times[v][trial]=ns/(rounds*2*data.size());
        }
    }
    std::printf("cost %s NI=%u chain=%d ",mode,unsigned(c.fpscr),int(chain));
    for(auto& series:times) {
        std::sort(series.begin(),series.end());
        std::printf("%.3f ",(series[5]+series[6])/2);
    }
    std::puts("");
}
int main(int argc,char**) {
    verify();
    if(argc>1)return 0;
    std::mt19937_64 rng(61);
    Data data;
    for(bool zero:{false,true}) {
        auto draw=[&](){return (zero && (rng()&3)==1)?0.0:double(float(int(rng()%8193)-4096)/8192.f);};
        for(auto& r:data)r={draw(),draw(),draw()};
        for(unsigned ni:{0u,4u}){
            Context c{}; c.fpscr=ni;
            measure<true>(c,data,zero?"zeros":"finite");
            measure<false>(c,data,zero?"zeros":"finite");
        }
    }
}
