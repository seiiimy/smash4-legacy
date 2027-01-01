// SPDX-License-Identifier: GPL-2.0-or-later
// Hosted microbenchmark driver. Both functions are separate emitter TUs.
#include "paired_products.h"
#include <array>
#include <atomic>
#include <bit>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>

void stock(ppc::Context&, uint8_t*);
void packed(ppc::Context&, uint8_t*);

namespace {
using namespace ppc;
constexpr unsigned channels = 6, steps = 131072, rounds = 9;
constexpr uint64_t groups = uint64_t(steps)*channels;
using Frame = std::array<FPR,channels>;
alignas(64) std::array<Frame,2048> signal;
static_assert(sizeof(Frame)==channels*sizeof(FPR));

[[noreturn]] void fail(const char* reason, unsigned index) {
    std::fprintf(stderr,"FAIL %s at %u\n",reason,index);
    std::exit(1);
}

void initialize(Context& c, unsigned profile) {
    std::memset(&c,0,sizeof c);
    c.fpscr = profile == 1 ? FPSCR_NI : 0;
    std::mt19937 rng(271828);
    auto unit = [&]() { return double((rng() & 0xffffffu) + 1u) * 0x1p-24; };
    for (auto& frame : signal) {
        for (auto& f : frame) {
            f.ps0 = 2.*unit()-1.;
            f.ps1 = 2.*unit()-1.;
        }
    }
    for (unsigned i=0; i<channels; ++i) {
        c.f[i] = signal.back()[i];
        auto& k = c.f[24+i];
        k.ps0 = float(.25 + .5*unit());
        k.ps1 = float(.25 + .5*unit());
        if (profile==3 || (profile==2 && i==1))
            k.ps0 = std::nextafter(k.ps0,1.);  // off the f25 grid
    }
    for (unsigned i : {30u,31u}) {
        c.f[i].ps0 = float(.0625 + .5*unit());
        c.f[i].ps1 = float(.0625 + .5*unit());
    }
}

inline void drive(Context& c, unsigned t) {
    const auto& frame = signal[t % signal.size()];
    std::memcpy(c.f+18,frame.data(),sizeof frame);
}

uint64_t validate(const Context& start, Context& expected, unsigned profile) {
    Context b;
    std::memcpy(&expected,&start,sizeof start);
    std::memcpy(&b,&start,sizeof start);
    uint64_t changes=0;
#ifdef S4_COUNT_PAIRED_PRODUCTS
    paired_product_counts = {};
#endif
    for (unsigned t=0; t<steps; ++t) {
        const auto before = bits(expected.f[0].ps0);
        drive(expected,t);
        drive(b,t);
        stock(expected,nullptr);
        packed(b,nullptr);
        if (std::memcmp(&expected,&b,sizeof b)) fail("step state",t);
        changes += before != bits(expected.f[0].ps0);
    }
    if (changes < steps*99/100) fail("stationary input",profile);
#ifdef S4_COUNT_PAIRED_PRODUCTS
    uint64_t want=0;
#ifdef __AVX__
    want = profile==3 ? 0 : groups - (profile==2 ? steps : 0);
#endif
    if (paired_product_counts.fast != want || paired_product_counts.fallback != groups-want)
        fail("dispatch count",profile);
#endif
    // Display fingerprint only. All acceptance comparisons use full bytes.
    uint64_t value = 0;
    for (const auto& f : expected.f) {
        value = std::rotl(value,13) ^ bits(f.ps0);
        value = std::rotl(value,17) ^ bits(f.ps1);
    }
    return value;
}

#ifndef S4_COUNT_PAIRED_PRODUCTS
// Compile without LTO. Both arms use this same out-of-line loop, the same
// Context address and the same signal. No counters, hashing or I/O in time.
[[gnu::noinline]] long long measure(Fn fn, Context& c, const Context& start,
                                    const Context& expected) {
    using Clock = std::chrono::steady_clock;
    std::memcpy(&c,&start,sizeof c);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    const auto began = Clock::now();
    for (unsigned t=0; t<steps; ++t) {
        drive(c,t);
        fn(c,nullptr);
    }
    const auto ended = Clock::now();
    std::atomic_signal_fence(std::memory_order_seq_cst);
    if (std::memcmp(&c,&expected,sizeof c)) fail("timed state",0);
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(ended-began).count();
    if (ns<=0) fail("clock",0);
    return ns;
}
#endif
} // namespace

int main() {
    using ppc::Context;
    using ppc::Fn;
    if (std::fesetround(FE_TONEAREST) || std::fegetround()!=FE_TONEAREST) fail("mode",0);
    std::printf("avx %d\n",__builtin_cpu_supports("avx") ? 1 : 0);
    for (unsigned p=0; p<4; ++p) {
        alignas(64) Context start, expected;
        initialize(start,p);
        const auto value = validate(start,expected,p);
        std::printf("state %u %016llx\n",p,static_cast<unsigned long long>(value));
#ifdef S4_COUNT_PAIRED_PRODUCTS
        std::printf("counts %u %llu %llu\n",p,
                    static_cast<unsigned long long>(paired_product_counts.fast),
                    static_cast<unsigned long long>(paired_product_counts.fallback));
#else
        alignas(64) Context work;
        const Fn order[] = {stock,packed,packed,stock};
        for (unsigned r=0; r<=rounds; ++r) {
            long long ns[4];
            for (unsigned i=0; i<4; ++i) ns[i] = measure(order[i],work,start,expected);
            if (r) std::printf("abba %u %u %lld %lld %lld %lld\n",p,r,ns[0],ns[1],ns[2],ns[3]);
        }
#endif
    }
}
