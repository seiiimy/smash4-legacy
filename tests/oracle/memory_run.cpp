// SPDX-License-Identifier: GPL-3.0-or-later
// Generated synthetic cases only, built by test_memory_runs.py.
#include "memory_cases.h"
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
constexpr uint32_t page = 1u << PAGE_SHIFT;
struct Fault { uint32_t at; };
struct Event {
    uint32_t at, size;
    bool write;
    bool operator==(const Event&) const = default;
};
struct Snapshot {
    std::array<uint8_t, 4*page> ram;
    std::array<uint8_t, 2*page> mapped;
    std::array<Event,8> events;
    std::array<uint8_t, PAGE_COUNT> dirty;
    Context cpu;
    unsigned accesses, fail_at;
    uint32_t fault;
    bool equal(const Snapshot& other) const {
        return ram==other.ram && mapped==other.mapped && events==other.events &&
               dirty==other.dirty && accesses==other.accesses && fault==other.fault &&
               !std::memcmp(&cpu,&other.cpu,sizeof cpu);
    }
};
Snapshot seed{}, left{}, right{};
Snapshot* current;
struct Case { Fn stock, trial; const char* label; };
constexpr Case cases[] = {
    {stock0,trial0,"pair"}, {stock1,trial1,"four floats"}, {stock2,trial2,"dependent mixed"},
    {stock3,trial3,"floating overlap"}, {stock4,trial4,"sparse"}, {stock5,trial5,"base alias"}
};
} // namespace

namespace ppc {
alignas(64) uint8_t g_dirty[PAGE_COUNT]{};
[[noreturn]] void fatal(Context&, const char*, uint32_t at) { throw Fault{at}; }
uint8_t* region(uint32_t at, uint32_t size, bool write) {
    auto& s=*current;
    check(s.accesses < s.events.size());
    s.events[s.accesses++]={at,size,write};
    if (s.accesses == s.fail_at) return nullptr;
    const uint32_t off = at - MEM1_BASE;
    if (off <= s.mapped.size()-size) {
        if (write) g_dirty[RAM_SIZE >> PAGE_SHIFT] = 1;
        return s.mapped.data()+off;
    }
    // Fabricated top-of-address-space mapping. A following access can wrap
    // into ordinary RAM without a fault on the first operation.
    if (at >= uint32_t(-256) && at <= UINT32_MAX-(size-1)) {
        if (write) g_dirty[PAGE_COUNT-1] = 1;
        return s.mapped.data()+(at-uint32_t(-256));
    }
    return nullptr;
}
} // namespace ppc

namespace {
void setup(Snapshot& s, uint32_t base, unsigned fail_at) {
    current=&s;
    s=seed;
    s.cpu.r[1]=base;
    s.fail_at=fail_at;
    std::copy(s.dirty.begin(),s.dirty.end(),g_dirty);
}
void finish(Snapshot& s) {
    std::copy_n(g_dirty,PAGE_COUNT,s.dirty.begin());
}

void verify() {
    unsigned count=0, faults=0;
    auto exercise=[&](Case ex,uint32_t base,unsigned fail_at=0) {
        auto run=[&](Snapshot& s,Fn fn) {
            setup(s,base,fail_at);
            try { fn(s.cpu,s.ram.data()); }
            catch (const Fault& err) { s.fault=err.at; }
            finish(s);
        };
        run(left,ex.stock);
        run(right,ex.trial);
        check(left.equal(right) && left.dirty[3]);
        check(!fail_at || (left.fault && left.accesses==fail_at));
        ++count;
        faults+=left.fault!=0;
    };
    for (auto ex:cases) {
        for (unsigned at=page-19; at<=page+1; ++at) exercise(ex,at);
        exercise(ex,uint32_t(-4));
        exercise(ex,MEM1_BASE+16);
        const unsigned calls=left.accesses;
        check(calls >= 2);
        for (unsigned i=1;i<=calls;++i) exercise(ex,MEM1_BASE+16,i);
    }
    exercise(cases[4],page);
    check(!left.dirty[0] && left.dirty[1] && !left.dirty[2]);
    exercise(cases[4],page+4);
    check(!left.dirty[0] && left.dirty[1] && left.dirty[2]);
    exercise(cases[2],page-2);
    check(left.dirty[0] && left.dirty[1] && !left.dirty[2]);
    for (uint32_t value : {0u,0x80000000u,1u,0x807fffffu,0x7f800000u,
                           0xff800000u,0x7fc12345u,0xff800001u}) {
        uint32_t raw=swapped(value);
        std::memcpy(seed.ram.data()+32,&raw,4);
        exercise(cases[1],32);
    }
    check(faults>0);
    std::printf("PASS %u comparisons, %u faults, full RAM/context/dirty and mapped events\n",count,faults);
}

void bench(Case ex) {
    constexpr unsigned executions=500000;
    using Clock=std::chrono::steady_clock;
    auto sample=[&](Fn fn,bool first) {
        Snapshot& s=first ? left : right;
        setup(s,64,0);
        Fn volatile dispatch=fn;
        uint64_t hash=459;
        std::atomic_signal_fence(std::memory_order_seq_cst);
        auto start=Clock::now();
        for (unsigned i=0;i<executions;++i) {
            s.cpu.r[1]=64+((i*113u)&8191u);
            dispatch(s.cpu,s.ram.data());
            hash=(hash^s.cpu.r[2]^s.cpu.r[3]^s.cpu.r[7]^s.cpu.f[2].u0)*1099511628211ull;
        }
        std::atomic_signal_fence(std::memory_order_seq_cst);
        auto end=Clock::now();
        finish(s);
        static uint64_t expected=0;
        if (first) expected=hash;
        check(end>start && hash==expected && left.equal(s) && !s.accesses);
        return std::chrono::duration<double,std::nano>(end-start).count()/executions;
    };
    sample(ex.stock,true);
    sample(ex.trial,false);
    std::array<double,4> a{},b{};
    unsigned ia=0, ib=0;
    std::printf("%s ns/run ",ex.label);
    for (char mode:std::string_view("ABBABAAB")) {
        const double ns=sample(mode=='A'?ex.stock:ex.trial,false);
        if (mode=='A') a[ia++]=ns;
        else b[ib++]=ns;
        std::printf("%c %.4f ",mode,ns);
    }
    auto median=[](auto v){std::sort(v.begin(),v.end());return (v[1]+v[2])/2;};
    std::printf(" median A %.4f B %.4f B/A %.4f\n",median(a),median(b),median(b)/median(a));
}
}

int main(int argc,char** argv) {
    for (size_t i=0;i<seed.ram.size();++i) seed.ram[i]=uint8_t(43 + (i*37)%179);
    for (size_t i=0;i<seed.mapped.size();++i) seed.mapped[i]=uint8_t(i*73);
    seed.dirty[3]=1;
    seed.cpu.fpscr=FPSCR_NI;
    seed.cpu.ca=1;
    seed.cpu.cr[1]=7;
    seed.cpu.f[3].u1=1234;
    verify();
    if (argc==1) return 0;
    if (argc!=2 || std::string_view(argv[1])!="--bench") return 2;
    for (auto ex:cases) bench(ex);
}
