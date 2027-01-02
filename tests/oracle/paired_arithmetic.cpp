// SPDX-License-Identifier: GPL-2.0-or-later
// Appended to the synthetic recompiler output by test_paired_arithmetic.py.
#include <algorithm>
#include <array>
#include <cfenv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>

static void equal(const ppc::Context& a, const ppc::Context& b, size_t row, size_t variant) {
    if (!std::memcmp(&a,&b,sizeof a)) return;
    std::fprintf(stderr, "Different CPU state row %zu program %zu\n", row, variant);
    for (int i = 0; i < 32; ++i) if (std::memcmp(&a.f[i], &b.f[i], sizeof a.f[i]))
        std::fprintf(stderr, "f%d %016llx/%016llx vs %016llx/%016llx\n", i,
            (unsigned long long)a.f[i].u0, (unsigned long long)a.f[i].u1,
            (unsigned long long)b.f[i].u0, (unsigned long long)b.f[i].u1);
    std::exit(1);
}

static void verify() {
    std::mt19937_64 random(413);
    const uint64_t edge[] = {0,1,0x8000000000000000ull,0x8000000000000001ull,0xfffffffffffff,
        0x7ff0000000000000ull,0xfff0000000000000ull,0x7ff0000000000123ull,0xfff8123456789000ull,
        0xffffffffffffffffull,0x7fffffffffffffffull,ppc::bits(0x1p-127),ppc::bits(-0x1p-126),
        ppc::bits(1.0+0x1p-24),ppc::bits(1.0-0x1p-25),ppc::bits(1.),ppc::bits(-1.),ppc::bits(0x1p128)};
    size_t checked = 0;
    for (int rounding : {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO}) {
        if (std::fesetround(rounding)) std::abort();
        for (int ni = 0; ni < 2; ++ni) {
            for (int i = 0; i < 2048; ++i) {
                ppc::Context seed{};
                seed.fpscr = 0x90000000u | (ni ? ppc::FPSCR_NI : 0u);
                auto value = [&]() -> uint64_t {
                    if (i < 512) return edge[random()%std::size(edge)];
                    if (i < 1024) return ppc::bits(static_cast<double>(static_cast<float>(int32_t(random()))) * 0x1p-31);
                    return random();
                };
                for (auto& f : seed.f) { f.u0 = value(); f.u1 = value(); }
                if (i == 0) {
                    seed.f[1].ps0 = 1.0; seed.f[3].ps0 = 1.0; seed.f[2].ps0 = 0x1p-24;
                    seed.f[1].ps1 = 0x1p-120; seed.f[3].ps1 = 0x1p-7; seed.f[2].ps1 = 0;
                }
                for (size_t j = 0; j < std::size(pairs); ++j) {
                    ppc::Context a, b;
                    std::memcpy(&a,&seed,sizeof a);
                    std::memcpy(&b,&seed,sizeof b);
                    pairs[j][0](a,nullptr);
                    pairs[j][1](b,nullptr);
                    equal(a,b,checked,j);
                    ++checked;
                }
            }
        }
    }
    if (std::fesetround(FE_TONEAREST)) std::abort();
    std::printf("PASS %zu complete register comparisons across %zu programs\n",checked,std::size(pairs));
}
static void measure(size_t j) {
    using Clock = std::chrono::steady_clock;
    using Batch = std::array<ppc::Context,16>;
    Batch seed{};
    std::mt19937 random(18);
    for (auto& c : seed) {
        for (auto& f : c.f) { f.ps0 = int(random()%900+10)/1024.; f.ps1 = int(random()%900+10)/1024.; }
        c.f[2].ps0 = c.f[2].ps1 = 0.625;
        c.f[3].ps0 = c.f[3].ps1 = 0.375;
    }
    auto run = [&](int mode, Batch& out) {
        const auto fn = pairs[j][mode];
        constexpr int cycles = 16384;
        out = seed;
        auto start = Clock::now();
        for (int rep=0; rep<cycles; ++rep) {
            for (auto& c : out) {
                // Keep inputs changing and all channels in the ordinary range.
                c.f[10].ps0 = seed[rep % seed.size()].f[11].ps1;
                if ((rep&7) == 0) std::memcpy(&c.f[10], &seed[rep % seed.size()].f[10], 8*sizeof(ppc::FPR));
                fn(c,nullptr);
            }
        }
        return std::chrono::duration<double,std::nano>(Clock::now()-start).count()/(cycles*out.size());
    };
    Batch control{}, trial{};
    run(0,control); run(1,trial);
    double samples[2][12];
    int n[2]{};
    for (int rep=0;rep<6;++rep) for (int arm : {0,1,1,0}) {
        Batch& result = arm ? trial : control;
        samples[arm][n[arm]++] = run(arm,result);
        for (size_t i = 0; i < control.size(); ++i) equal(control[i], trial[i], i, j);
    }
    for (auto& side : samples) std::sort(std::begin(side),std::end(side));
    std::printf("workload %zu median ns per block %.3f -> %.3f\n", j,
        (samples[0][5]+samples[0][6])/2, (samples[1][5]+samples[1][6])/2);
}
int main(int argc, char**) {
    verify();
    if (argc == 2) for (size_t k=0;k<3;++k) measure(k);
}
