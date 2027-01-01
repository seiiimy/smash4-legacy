// SPDX-License-Identifier: GPL-2.0-or-later
// Appended to synthetic functions by test_paired_products.py.
#include <cfenv>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <random>

namespace {
using namespace ppc;
unsigned checked, fast;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL line %d row %u\n",__LINE__,checked); std::exit(1); } } while (0)

// Compare every register, not just the sum. A skipped fast path must still
// execute all three instructions in the original order.
void compare(const Context& input, unsigned index, bool ordinary = false) {
    Context a, b;
    std::memcpy(&a,&input,sizeof a);
    std::memcpy(&b,&input,sizeof b);
    const auto before = paired_product_counts;
    runs[index][0](a,nullptr);
    runs[index][1](b,nullptr);
    const auto hits = paired_product_counts.fast - before.fast;
    CHECK(hits + paired_product_counts.fallback - before.fallback == 1);
    CHECK(!std::memcmp(&a,&b,sizeof a));
#ifdef __AVX__
    if (ordinary) CHECK(hits == 1);
#else
    (void)ordinary;
    CHECK(hits == 0);
#endif
    fast += unsigned(hits);
    ++checked;
}

void declined(const Context& input) {
    Context c;
    std::memcpy(&c,&input,sizeof c);
    CHECK(!try_paired_products<false>(c,18,19,20,1,2,3,4));
    CHECK(!std::memcmp(&c,&input,sizeof c));
    compare(input,0);
    compare(input,1);
}

void targeted(unsigned mode) {
    Context c{};
    c.fpscr = mode;
    for (auto& f : c.f) { f.ps0 = 1.; f.ps1 = -0.5; }
    for (unsigned i=0; i<std::size(runs); ++i) compare(c,i,true);
    // Cancellation distinguishes separately rounded products from a
    // multiply-add. Tiny results exercise both NI settings and signed zero.
    volatile double midpoint = 1.+0x1p-24;
    c.f[1].ps0 = midpoint;
    c.f[3].ps0 = -1.;
    c.f[1].ps1 = 0x1p-126;
    c.f[3].ps1 = 0.;
    compare(c,0,true);
    compare(c,1,true);
    Context out = c;
    runs[0][1](out,nullptr);
    CHECK(out.f[18].ps0 == ((mode&3)==2 ? 1.+0x1p-23 : 1.));
    CHECK(out.f[18].u1 == bits((mode&FPSCR_NI) ? -0. : -0x1p-127));
    c.f[1].ps0 = 0x1.000002p-126;
    c.f[3].ps0 = -0x1p-126;
    compare(c,0,true); // normal products with a subnormal sum
    for (unsigned k : {2u,4u}) {
        auto off_grid = c;
        off_grid.f[k].u0 |= 1;
        declined(off_grid);
        off_grid = c;
        off_grid.f[k].u1 |= 0x8000000ull;
        declined(off_grid);
    }
    auto nan = c;
    nan.f[1].u0 = 0x7ff0000000000081ull;
    nan.f[3].u0 = 0xfff8000000000042ull;
    declined(nan);  // payload priority depends on guest addition order
    auto invalid = c;
    invalid.f[1].u1 = 0x7ff0000000000000ull;
    invalid.f[2].ps1 = 0.;
    declined(invalid);
#ifdef __AVX__
    const auto saved = _mm_getcsr();
    for (unsigned flag : {0x8000u,0x40u,0x8040u}) {
        _mm_setcsr(saved|flag);
        declined(c);
        _mm_setcsr(saved);
    }
#endif
}
} // namespace

int main() {
    const int original = std::fegetround();
    const int directions[] = {FE_TONEAREST,FE_TOWARDZERO,FE_UPWARD,FE_DOWNWARD};
    std::mt19937_64 rng(501);
    for (unsigned mode=0; mode<8; ++mode) {
        CHECK(std::fesetround(directions[mode&3])==0);
        CHECK(std::fegetround()==directions[mode&3]);
        targeted(mode);
        for (unsigned n=0; n<4096; ++n) {
            Context c{};
            c.fpscr = mode;
            c.backedges = 1023;
            c.ctr = uint32_t(rng());
            for (auto& r : c.r) r = uint32_t(rng());
            for (auto& f : c.f) {
                auto lane = [&]() {
                    if (n%4==0) return std::bit_cast<double>(uint64_t(rng()));
                    if (n%4==1) return from_single(uint32_t(rng()));
                    if (n%4==2) return std::bit_cast<double>(uint64_t(rng()) & ~uint64_t(0xfffffff));
                    return double(int(rng()%8193)-4096) / 4096.;
                };
                f.ps0 = lane();
                f.ps1 = lane();
            }
            for (unsigned i=0; i<std::size(runs); ++i) compare(c,i,n%4==3);
        }
    }
    CHECK(std::fesetround(original)==0);
    CHECK(fast < checked);
#ifdef __AVX__
    CHECK(fast > 0);
#endif
    std::printf("PASS %u paired product comparisons (%u fast)\n",checked,fast);
}
