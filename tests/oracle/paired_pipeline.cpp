// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic two-channel recurrence. Two rounded products per output,
// then a rounded sum, a paired store, and a possibly aliased read.
#include "paired_store.h"
#include <array>
#include <cfenv>
#include <cstdio>
#include <cstdlib>
#include <immintrin.h>
#include <iterator>
#include <random>

namespace ppc {
uint8_t* region(uint32_t, uint32_t, bool) { std::abort(); }
[[noreturn]] void fatal(Context&, const char*, uint32_t) { std::abort(); }
}

namespace {
constexpr unsigned page = 1u << ppc::PAGE_SHIFT;
using Memory = std::array<uint8_t, 3 * page>;
using Pair = std::array<double, 2>;
struct Output {
    Pair direct, feedback, sum, readback;
};
static_assert(sizeof(Output) == 8 * sizeof(double));
struct Input {
    unsigned mode, quant, dst, table;
    Pair signal;
};
unsigned trial;
[[noreturn]] void fail(const char* msg) {
    std::fprintf(stderr, "FAIL %u %s\n", trial, msg);
    std::exit(1);
}

// Use the ordinary scalar bit encoder and independent word stores, never
// the wide pair encoder. This checks dirty endpoints as well as the bytes.
[[gnu::noinline]] bool reference(const Input& in, Memory& mem, Output& out) {
    ppc::Context cpu{};
    cpu.fpscr = in.mode;
    auto read = [&](unsigned at) {
        return ppc::from_single(ppc::ld32(cpu, mem.data(), at));
    };
    for (unsigned i = 0; i != 2; ++i) {
        auto product = [&](double a, unsigned offset) {
            return ppc::fs(cpu, ppc::mul(a, ppc::f25(read(in.table + offset + 4*i))));
        };
        out.feedback[i] = product(read(in.dst + 4*i), 0);
        out.direct[i] = product(in.signal[i], 8);
        out.sum[i] = ppc::fs(cpu, ppc::add(out.direct[i], out.feedback[i]));
        if (std::isnan(out.sum[i])) return false;
    }
    for (unsigned i = 0; i != 2; ++i)
        ppc::st32(cpu, mem.data(), in.dst + 4*i, ppc::to_single(out.sum[i], true));
    for (unsigned i = 0; i != 2; ++i) out.readback[i] = read(in.table + 16 + 4*i);
    return true;
}

#ifdef OTHER_PAIR_KERNEL
#include OTHER_PAIR_KERNEL
#else
// A standalone vector model. No guest program, register allocation or
// generated instruction stream is needed to check the arithmetic contract.
bool candidate(const Input& in, Memory& mem, Output& out) {
    if ((in.quant & 0x70007u) || in.dst > ppc::RAM_SIZE - 8 ||
        in.table > ppc::RAM_SIZE - 24 || (_mm_getcsr() & 0x9fc0u) != 0x1f80u)
        return false;
    ppc::Context cpu{};
    auto load = [&](unsigned offset) {
        ppc::psq_load(cpu, mem.data(), offset, 0, 0, 0);
        return _mm_set_pd(cpu.f[0].ps1, cpu.f[0].ps0);
    };
    auto args = _mm256_set_m128d(_mm_loadu_pd(in.signal.data()), load(in.dst));
    const auto base = load(in.table);
    auto weights = _mm256_set_m128d(load(in.table + 8), base);
    auto round = [&](const __m256d value) {
        auto v = value;
        if (in.mode & ppc::FPSCR_NI) {
            const auto sign = _mm256_set1_pd(-0.);
            const auto normal = _mm256_cmp_pd(_mm256_andnot_pd(sign,v),
                                              _mm256_set1_pd(0x1p-126), _CMP_NLT_UQ);
            v = _mm256_and_pd(v, _mm256_or_pd(normal,sign));
        }
        return _mm256_cvtps_pd(_mm256_cvtpd_ps(v));
    };
    const auto products = round(_mm256_mul_pd(args,weights));
    const auto reversed = _mm256_permute2f128_pd(products,products,1);
    const auto sum = _mm256_add_pd(products,reversed);
    if (_mm256_movemask_pd(_mm256_cmp_pd(sum,sum,_CMP_UNORD_Q))) return false;
    const auto total = _mm256_castpd256_pd128(round(sum));
    _mm_storeu_pd(out.sum.data(),total);
    _mm_storeu_pd(out.feedback.data(),_mm256_castpd256_pd128(products));
    _mm_storeu_pd(out.direct.data(),_mm256_extractf128_pd(products,1));
    cpu.f[0].ps0 = out.sum[0];
    cpu.f[0].ps1 = out.sum[1];
    ppc::detail::store_ram_pair(cpu,mem.data(),in.dst,0);
    _mm_storeu_pd(out.readback.data(),load(in.table + 16));
    return true;
}
#endif

using Marks = std::array<uint8_t,4>;
constexpr Marks sentinel{11,12,13,14};
void reset() { std::memcpy(ppc::g_dirty, sentinel.data(), sentinel.size()); }
Marks marks() {
    Marks m;
    std::memcpy(m.data(), ppc::g_dirty, m.size());
    return m;
}
unsigned accepted, declined;
void compare(const Input& in, const Memory& start, bool guard = false) {
    ++trial;
    auto control = start, actual = start;
    Output want{}, got{}, zero{};
    reset();
    const bool expected = !guard && reference(in,control,want);
    const auto dirt = marks();
    reset();
    const bool ok = candidate(in,actual,got);
    if (ok != expected) fail("acceptance");
    if (std::memcmp(&got, expected ? &want : &zero, sizeof got)) fail("lanes");
    if (actual != control || dirt != marks()) fail("memory or dirty markers");
    if (ok) ++accepted;
    else ++declined;
}
void exercise(unsigned mode) {
    std::mt19937_64 gen(6109);
    const auto before = accepted, rejected = declined;
    constexpr uint32_t edges[] = {0,0x80000000u,1,0x80000001u,0x7fffff,0x800000,
        0x80800000u,0x3f000000,0x3f800000,0xbf800000u,0x7f7fffff,0x7f800000,
        0xff800000u,0x7f800001,0xffc00201u};
    Memory mem;
    for (unsigned n = 0; n < 2048; ++n) {
        const auto t = page - 20 + n % 9;
        const unsigned positions[] = {2*page-3,t-1,t,t+7,t+12,t+16,t+17,t+23};
        Input in{mode, (n & 1) ? 0x3f003f00u : 0u, positions[(n/4)%8], t, {}};
        auto word = [&]() -> uint32_t {
            if (n%4 == 0) return edges[gen()%std::size(edges)];
            if (n%4 == 1) return uint32_t(gen());
            return std::bit_cast<uint32_t>(float(int(gen()%513)-256)/256.f);
        };
        for (auto& x : in.signal)
            x = n%4 == 1 ? std::bit_cast<double>(uint64_t(gen())) : ppc::from_single(word());
        mem.fill(0x6b);
        auto write = [&](unsigned p, uint32_t value) {
            value = ppc::swapped(value);
            std::memcpy(mem.data()+p,&value,4);
        };
        for (unsigned i=0; i<24; i+=4) write(t+i,word());
        for (unsigned i=0; i<8; i+=4) write(in.dst+i,word());
        compare(in,mem);
    }
    if (accepted == before || declined == rejected) fail("coverage");
    mem.fill(0);
    Input ordinary{mode,0,page-5,128,{.25,-.5}};
    // Host rounding can affect both the intermediate products and the sum.
    // This midpoint forces a different result in upward mode.
    auto one = ppc::swapped(0x3f800000u);
    std::memcpy(mem.data()+136,&one,4);
    ordinary.signal = {1.+0x1p-24, -1.};
    compare(ordinary,mem);
    Output v{};
    if (!candidate(ordinary,mem,v) || v.direct[0] != ((mode&3)==2 ? 1.+0x1p-23 : 1.))
        fail("rounding midpoint");
    for (unsigned q : {1u,4u,7u,1u<<16,4u<<16,7u<<16}) {
        auto bad = ordinary; bad.quant = q; compare(bad,mem,true);
    }
    for (unsigned addr : {ppc::RAM_SIZE-7,ppc::MEM1_BASE,0xffffffffu}) {
        auto bad = ordinary; bad.dst = addr; compare(bad,mem,true);
    }
    for (unsigned addr : {ppc::RAM_SIZE-23,ppc::MEM1_BASE,0xfffffffeu}) {
        auto bad = ordinary; bad.table = addr; compare(bad,mem,true);
    }
    const auto csr = _mm_getcsr();
    for (unsigned flag : {0x40u,0x8000u,0x8040u}) {
        _mm_setcsr(csr | flag);
        compare(ordinary,mem,true);
        _mm_setcsr(csr);
    }
}
} // namespace

int main() {
    const int saved = std::fegetround();
    const int modes[] = {FE_TONEAREST,FE_TOWARDZERO,FE_UPWARD,FE_DOWNWARD};
    for (unsigned m=0; m<8; ++m) {
        if (std::fesetround(modes[m&3]) || std::fegetround()!=modes[m&3]) fail("mode");
        exercise(m);
    }
    if (std::fesetround(saved) || trial != 16512 || accepted+declined != trial) return 2;
    std::printf("PASS %u synthetic rows, %u accepted, %u declined\n",trial,accepted,declined);
}
