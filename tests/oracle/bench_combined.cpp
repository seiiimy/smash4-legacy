// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic guest code only. See bench_combined.py for separate compilation.
#include "ppc.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cfenv>
#include <chrono>
#include <cstdio>
#include <cstdlib>

#if !defined(__AVX2__) || !defined(__FMA__) || defined(__FAST_MATH__)
#error "The combined comparison requires x86-64-v3 and precise arithmetic"
#endif

void control0(ppc::Context&,uint8_t*);
void control1(ppc::Context&,uint8_t*);
void control2(ppc::Context&,uint8_t*);
void candidate0(ppc::Context&,uint8_t*);
void candidate1(ppc::Context&,uint8_t*);
void candidate2(ppc::Context&,uint8_t*);

namespace {
using namespace ppc;
constexpr Fn programs[][2]={{control0,candidate0},{control1,candidate1},{control2,candidate2}};
constexpr unsigned pages=13, page=1u<<PAGE_SHIFT, loops=1031, steps=7;
constexpr unsigned input=3, coefficient=5*page+9, output=7*page-3;
// Both placements use the same descriptor store. The first overlaps
// the coefficients and can feed NaNs back into subsequent iterations.
constexpr unsigned separate=5*page+64;
static unsigned table=coefficient;
static_assert(input+16*loops < coefficient && output+16*loops < (pages-1)*page);
using Memory=std::array<uint8_t,pages*page>;
struct Image {
    Context cpu{};
    Memory ram{};
    std::array<uint8_t,pages> marks{};
};
static bool same(const Image& a,const Image& b) {
    return !std::memcmp(&a.cpu,&b.cpu,sizeof(Context)) && a.ram==b.ram && a.marks==b.marks;
}
static void verify(bool ok,const char* message) {
    if (!ok) { std::fprintf(stderr,"FAIL %s\n",message); std::abort(); }
}
static std::array<Image,16> boundaries;
static Image* active=nullptr;
static bool checking=false, change_type=false;
static unsigned points=0,polls=0;
static void observe() {
    verify(points<boundaries.size(),"extra boundary");
    std::copy_n(g_dirty,pages,active->marks.begin());
    if (checking) verify(same(*active,boundaries[points]),"boundary context, RAM or dirty pages");
    else boundaries[points]=*active;
    ++points;
}
} // namespace

namespace ppc {
uint8_t* region(uint32_t,uint32_t,bool) { std::abort(); }
[[noreturn]] void fatal(Context&,const char*,uint32_t) { std::abort(); }
void loop_poll(Context& c) {
    if (active) {
        verify(&c==&active->cpu,"poll CPU identity");
        observe();
        // A successful poll is a call boundary. Force generated code to
        // re-read quantizer values and a coefficient after the resume.
        if (change_type) c.gqr[0]=(polls&1) ? 0u : 0x00070007u;
        active->ram[table+2]^=0x04;
        g_dirty[coefficient>>PAGE_SHIFT]=1;
    }
    ++polls;
    c.r[31]+=17;
}
} // namespace ppc

namespace {
static Image seed(unsigned variant,unsigned ni,unsigned mode) {
    Image image{};
    auto& c=image.cpu;
    c.fpscr=mode|(ni ? FPSCR_NI : 0u);
    c.backedges=0xfffffffdu; // first poll crosses the counter wrap
    c.so=ni;
    c.lr=12;
    auto put=[&](unsigned ea,uint32_t value) {
        const auto x=swapped(value);
        std::memcpy(image.ram.data()+ea,&x,sizeof x);
    };
    constexpr uint32_t special[]={0,0x80000000,1,0x80000001,0x007fffff,0x00800000,
        0x7f800000,0xff800000,0x7f800001,0xffc00001,0x7f7fffff,0x3f800001};
    for (unsigned j=0;j<4*loops;++j) {
        float f=static_cast<float>(int((j*127u+31u)%991u)-495)/1024.0f;
        put(input+4*j,variant==1 ? special[j%12] : std::bit_cast<uint32_t>(f));
    }
    for (unsigned j=0;j<4;++j) {
        put(table+4*j,std::bit_cast<uint32_t>(float(j+1)/16.0f));
        put(output+4*j,std::bit_cast<uint32_t>(float(j+1)/8.0f));
    }
    return image;
}

static void seven(Image& work, Fn body, unsigned kind) {
    auto& c=work.cpu;
    for (unsigned step=0;step<steps;++step) {
        std::fill_n(g_dirty,pages,0);
        g_dirty[pages-1]=0x62;
        c.r[9]=input;
        c.r[10]=table;
        c.r[11]=output;
        c.r[12]=5*page-5;
        c.ctr=loops;
        body(c,work.ram.data());
        if (active) {
            verify(c.ctr==0 && c.r[9]==input+16*loops,"iteration count");
            verify(c.r[11]==output+(kind ? 0 : 16*loops),"result address");
            verify(g_dirty[6]==1 && g_dirty[7]==1 && g_dirty[pages-1]==0x62,"cross-page store");
            if (kind) verify(g_dirty[4]==1 && g_dirty[5]==1,"descriptor pages");
            if (!kind) verify(g_dirty[11]==1,"end of streaming output");
            observe();
        }
    }
}

static void differential(bool strict) {
    constexpr int rounds[]={FE_TONEAREST,FE_TOWARDZERO,FE_UPWARD,FE_DOWNWARD};
    unsigned cases=0;
    for (unsigned mode=0;mode<(strict ? 4u : 1u);++mode) {
        verify(std::fesetround(rounds[mode])==0,"rounding mode");
        for (unsigned ni=0;ni<2;++ni) for (unsigned kind=0;kind<4;++kind) {
            for (unsigned variant=0;variant<3;++variant) {
                table=kind==3 ? separate : coefficient;
                const auto start=seed(variant,ni,mode);
                for (unsigned arm=0;arm<2;++arm) {
                    auto work=start;
                    active=&work;
                    checking=arm!=0;
                    change_type=variant==2;
                    points=polls=0;
                    seven(work,programs[std::min(kind,2u)][arm],kind);
                    active=nullptr;
                    verify(points==15 && polls==8 && work.cpu.r[31]==136,"poll and step count");
                    verify(work.cpu.backedges==uint32_t(0xfffffffdu+steps*(loops-1)),"edge count");
                }
                ++cases;
            }
        }
    }
    verify(std::fesetround(FE_TONEAREST)==0,"restore rounding");
    std::printf("PASS cases=%u steps=%u polls=%u boundaries=%u\n",cases,cases*7,cases*8,cases*15);
}

static void benchmark(unsigned kind) {
    using Clock=std::chrono::steady_clock;
    constexpr unsigned batches=16;
    constexpr const char* names[]={"stream","feedback","overlap","broadcast"};
    table=kind==3 ? separate : coefficient;
    const auto start=seed(0,0,0);
    std::array<double,9> a{},b{},ratios{};
    Image ref{};
    for (int r=-1;r<9;++r) {
        double times[2]={};
        for (int turn=0;turn<4;++turn) {
            const unsigned arm=(turn==1 || turn==2);
            auto work=start;
            polls=0;
            std::atomic_signal_fence(std::memory_order_seq_cst);
            const auto begin=Clock::now();
            for (unsigned n=0;n<batches;++n) seven(work,programs[std::min(kind,2u)][arm],kind);
            const auto end=Clock::now();
            std::atomic_signal_fence(std::memory_order_seq_cst);
            times[arm]+=std::chrono::duration<double,std::nano>(end-begin).count();
            std::copy_n(g_dirty,pages,work.marks.begin());
            verify(polls==1+steps*batches*(loops-1)/1024,"benchmark poll count");
            if (r==-1 && turn==0) ref=work;
            else verify(same(work,ref),"timing workload divergence");
        }
        if (r>=0) {
            verify(times[0]>0 && times[1]>0,"positive timing");
            a[r]=times[0]/(2*batches);
            b[r]=times[1]/(2*batches);
            ratios[r]=times[1]/times[0];
        }
    }
    const auto median=[](auto v){std::sort(v.begin(),v.end()); return v[v.size()/2];};
    std::printf("%s ns/seven control=%.1f candidate=%.1f paired_ratio=%.4f\n",
                names[kind],median(a),median(b),median(ratios));
}
} // namespace

int main(int argc,char** argv) {
    if (argc!=2) return 2;
    const bool strict=!std::strcmp(argv[1],"--strict");
    if (!strict && std::strcmp(argv[1],"--bench")) return 2;
    differential(strict);
    if (!strict) for (unsigned kind=0;kind<4;++kind) benchmark(kind);
}
