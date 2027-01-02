// SPDX-License-Identifier: GPL-3.0-or-later
// Two real allocator implementations in separate namespaces. No guest assets.
// clang++ -std=c++20 -O3 -fno-lto -Iruntime/ppc tests/os/heap_walk.cpp -o heap_walk
#include <array>
#include <cstdio>
#include <chrono>
#include <random>
#include <vector>
#ifdef S4_LOCAL_HEAP_WALK
#error "Compile this comparison without global allocator switches"
#endif
#include "../../runtime/os/memory.cpp"
#undef E
#undef OS
namespace experimental { using namespace ::os; }
#define os experimental
#define S4_LOCAL_HEAP_WALK 1
#include "../../runtime/os/memory.cpp"
#undef S4_LOCAL_HEAP_WALK
#undef os
#undef E
#undef OS

namespace {
constexpr uint32_t base=4096, bytes=8u<<20, count=8192;
using Ram=std::vector<uint8_t>;
using Dirty=std::array<uint8_t,(bytes>>ppc::PAGE_SHIFT)>;
ppc::Context cpu{};
uint32_t failed_read=0;
static void check(bool ok, int line) {
    if (!ok) { std::fprintf(stderr,"heap divergence line %d\n",line); std::abort(); }
}
#define REQUIRE(x) check(bool(x),__LINE__)
}

namespace ppc {
uint8_t* g_memory;
alignas(64) uint8_t g_dirty[PAGE_COUNT];
uint8_t* span(uint32_t at,uint32_t n,bool write) {
    REQUIRE(n && at<bytes && n<=bytes-at);
    if (write) std::fill(g_dirty+(at>>PAGE_SHIFT),g_dirty+((at+n-1)>>PAGE_SHIFT)+1,1);
    return g_memory+at;
}
uint8_t* region(uint32_t,uint32_t,bool) { std::abort(); }
void call(Context&,uint8_t*,uint32_t) { std::abort(); }
[[noreturn]] void fatal(Context&,const char*,uint32_t at) { throw at; }
}
namespace os {
uint32_t game_data_end() { std::abort(); }
[[gnu::noinline]] uint32_t rd32(uint32_t at) {
    if (at>ppc::RAM_SIZE-4) { failed_read=at; throw at; }
    REQUIRE(at<=bytes-4);
    return ppc::ld32(cpu,ppc::g_memory,at);
}
[[gnu::noinline]] void wr32(uint32_t at,uint32_t value) {
    REQUIRE(at<=bytes-4);
    ppc::st32(cpu,ppc::g_memory,at,value);
}
}

namespace {
using Alloc=uint32_t (*)(ppc::Context&,uint32_t,uint32_t,int32_t);
using Free=void (*)(ppc::Context&,uint32_t,uint32_t);
constexpr Alloc allocate[]={os::heap_alloc,experimental::heap_alloc};
constexpr Free release[]={os::heap_free,experimental::heap_free};
struct Outcome {
    uint32_t address=0,trap=0,mapped=0;
    Dirty dirty{};
    bool operator==(const Outcome&) const = default;
};
void select_ram(Ram& ram) {
    ppc::g_memory=ram.data();
    std::fill_n(ppc::g_dirty,Dirty{}.size(),0);
    ++state::memory_epoch;
    failed_read=0;
}
Outcome step(Ram& ram,unsigned arm,uint32_t n,int alignment,uint32_t free_at=0) {
    select_ram(ram);
    Outcome result{};
    try {
        if (free_at) release[arm](cpu,base,free_at);
        else result.address=allocate[arm](cpu,base,n,alignment);
    } catch (uint32_t at) { result.trap=at; }
    result.mapped=failed_read;
    std::copy_n(ppc::g_dirty,result.dirty.size(),result.dirty.begin());
    return result;
}
struct Case {
    const char* name;
    unsigned holes, big;
    uint32_t request;
    int alignment;
    bool nearest;
    bool tail = false;
};
Ram layout(Case spec, std::vector<uint32_t>& nodes) {
    Ram ram(bytes,0xa5);
    select_ram(ram);
    REQUIRE(os::heap_create(cpu,base,bytes-base,0)==base);
    std::mt19937 rng(465);
    nodes.clear();
    uint32_t used=base+0x54;
    for (unsigned i=0;i<spec.holes;++i) {
        uint32_t room=(i==spec.big || ((spec.nearest || spec.tail) && i+1==spec.holes)) ? 768 : 16+4*(rng()%16);
        const uint32_t gap=60+4*(rng()%192);
        uint32_t hole=os::heap_alloc(cpu,base,room,4);
        REQUIRE(hole==used+20);
        nodes.push_back(hole-20);
        used+=20+room;
        REQUIRE(os::heap_alloc(cpu,base,gap,4)==used+20);
        used+=20+gap;
    }
    REQUIRE(os::heap_alloc(cpu,base,bytes-used-20,4)==used+20);
    for (auto it=nodes.rbegin();it!=nodes.rend();++it) os::heap_free(cpu,base,*it+20);
    ppc::st16(cpu,ram.data(),base+0x52,spec.nearest);
    return ram;
}

unsigned checks=0;
void compare(const Ram& saved,uint32_t n,int align,bool allow_free) {
    auto a=saved,b=saved;
    auto ref=step(a,0,n,align),trial=step(b,1,n,align);
    REQUIRE(ref==trial && a==b);
    if (allow_free && ref.address) {
        ref=step(a,0,0,0,ref.address);
        trial=step(b,1,0,0,trial.address);
        REQUIRE(ref==trial && a==b && !ref.trap);
    }
    ++checks;
}
void differential() {
    std::vector<uint32_t> nodes;
    auto saved=layout({"test",1537,1291,0,4,true},nodes);
    for (bool nearest:{false,true}) {
        ppc::st16(cpu,saved.data(),base+0x52,nearest);
        for (int align:{4,-4,32,-32,256,-256,1024,-1024})
            for (uint32_t n:{0u,64u,200u,768u,769u,0xffffffffu})
                compare(saved,n,align,true);
    }
    // Revisit the exact same restored image after changing guest links, size,
    // endpoint and direction. Invalid reciprocal links must never hide a fit.
    for (int direction:{1,-1}) {
        const bool back=direction<0;
        const unsigned next=back?8:12,prev=back?12:8;
        auto node=[&](size_t n){return nodes[back?nodes.size()-1-n:n];};
        for (auto invalid:{0u,ppc::MEM1_BASE,ppc::RAM_SIZE-5,node(10),node(1510),node(1100)+1}) {
            auto ram=saved;
            select_ram(ram);
            os::wr32(node(1510)+prev,invalid);
            compare(ram,128,4*direction,false);
            compare(ram,4096,4*direction,false);
            select_ram(ram);  // comparison used two temporary RAM images
            os::wr32(base+os::H_FREE+(back?0:4),invalid);
            compare(ram,4096,4*direction,false);
        }
        for (auto address:{ppc::MEM1_BASE,ppc::RAM_SIZE-5}) {
            auto ram=saved;
            select_ram(ram);
            os::wr32(node(50)+next,address);
            compare(ram,4096,4*direction,false);
            const auto trap=step(ram,1,4096,4*direction);
            REQUIRE(trap.mapped==address+4 && trap.trap==trap.mapped);
        }
        auto ram=saved;
        select_ram(ram);
        os::wr32(nodes[1291]+4,128);
        compare(ram,256,64*direction,true);
        compare(saved,256,64*direction,true);
    }
    std::printf("PASS %u ordered allocation comparisons including restores and corrupt links\n",checks);
}

using Clock=std::chrono::steady_clock;
void measure(Case spec) {
    std::vector<uint32_t> nodes;
    const Ram saved=layout(spec,nodes);
    std::array<double,9> a{},b{},ratio{},free_ratio{};
    Ram control,ram;
    Dirty marks{};
    uint32_t expected=0;
    constexpr unsigned reps=48;
    for (int round=-1;round<9;++round) {
        double alloc[2]={},freed[2]={};
        for (int turn=0;turn<4;++turn) {
            unsigned arm=turn==1 || turn==2;
            ram=saved;
            select_ram(ram);
            uint32_t address=0;
            for (unsigned n=0;n<reps;++n) {
                auto t=Clock::now();
                const auto p=allocate[arm](cpu,base,spec.request,spec.alignment);
                auto u=Clock::now();
                if (p) release[arm](cpu,base,p);
                auto v=Clock::now();
                if (n) REQUIRE(address==p);
                address=p;
                alloc[arm]+=std::chrono::duration<double,std::nano>(u-t).count();
                if (p) freed[arm]+=std::chrono::duration<double,std::nano>(v-u).count();
            }
            if (round==-1 && turn==0) {
                expected=address;
                control=ram;
                std::copy_n(ppc::g_dirty,marks.size(),marks.begin());
            } else REQUIRE(address==expected && control==ram &&
                           std::equal(marks.begin(),marks.end(),ppc::g_dirty));
        }
        if(round>=0) {
            a[round]=alloc[0]/(2*reps);
            b[round]=alloc[1]/(2*reps);
            ratio[round]=alloc[1]/alloc[0];
            free_ratio[round]=expected ? freed[1]/freed[0] : 0;
        }
    }
    auto median=[](auto v){std::sort(v.begin(),v.end());return v[v.size()/2];};
    std::printf("%s ns/alloc control=%.1f trial=%.1f paired=%.4f",spec.name,median(a),median(b),median(ratio));
    if (expected) std::printf(" free_ratio=%.4f",median(free_ratio));
    std::puts("");
}
} // namespace

int main(int argc,char** argv) {
    if (std::getenv("S4_HEAP_INDEX")) return 2;
    differential();
    if (argc==1) return 0;
    if (argc!=2 || std::strcmp(argv[1],"--bench")) return 2;
    for (Case x:std::array<Case,15>{{
        {"early",count,0,128,4,false},{"short",96,80,128,4,false},
        {"no-fit",count,count,4096,4,false},{"reverse-no-fit",count,count,4096,-4,false},
        {"late",count,count-1,128,32,false},{"reverse-late",count,0,128,-32,false},
        {"quarter",count,count/4,128,4,false},{"three-quarter",count,3*count/4,128,4,false},
        {"upper",count,count*7/8,128,4,false},{"low",count,count/16,128,4,false},
        {"mid-end",count,count/2,128,4,false,true},{"late-end",count,3*count/4,128,4,false,true},
        {"upper-end",count,count*7/8,128,4,false,true},
        {"middle",count,count/2,128,4,false},{"nearest",count,count/3,4,4,true}
    }}) measure(x);
}
