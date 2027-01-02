// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic only. Compile alone with the public ppc.h and block14.h on the include path.
// No title, generated code, dispatch, audio device, scheduler or thread timing.
#include "ppc.h"
#include "block14.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace ppc {
alignas(64) uint8_t g_dirty[PAGE_COUNT]{};
uint8_t* region(uint32_t, uint32_t, bool) { return nullptr; }
[[noreturn]] void fatal(Context&, const char*, uint32_t) { std::abort(); }
}

namespace {
using block14::Layout;
using block14::Tail;
constexpr uint32_t page = 1u << ppc::PAGE_SHIFT, bytes = 12 * page;
constexpr unsigned count = 1024, repeats = 256;
using Ram = std::array<uint8_t, bytes>;
static_assert(bytes < ppc::RAM_SIZE);
static void check(bool ok) { if (!ok) std::abort(); }

struct Access {
    ppc::Context cpu{};
    Ram ram{};
    uint32_t byte(uint32_t p) { return ppc::ld8(cpu, ram.data(), p); }
    uint32_t signed_word(uint32_t p) {
        return uint32_t(int32_t(int16_t(ppc::ld16(cpu, ram.data(), p))));
    }
    void put(uint32_t p, uint32_t v) { ppc::st16(cpu, ram.data(), p, v); }
};
struct Block { Layout v; uint32_t gain, edges; };
using Stream = std::array<Block, count>;

// A: source-level explicit memory, 7 + 14 + 14*5 loads. Reuse the old first
// history word in its shift. No volatile accesses or artificial per-load barriers.
// The compiler can combine accesses. There is no admissibility cost on this side.
[[gnu::noinline]] Tail scalar(Access& m, const Block& block) {
    const Layout v = block.v;
    for (unsigned i = 0; i != 7; ++i) {
        uint32_t pair = m.byte(v.input + i);
        m.put(v.scratch + 4*i, pair >> 4);
        m.put(v.scratch + 4*i + 2, pair & 15);
    }
    for (unsigned i = 0; i != 28; i += 2) {
        uint32_t nibble = m.signed_word(v.scratch + i);
        if (nibble >= 8) m.put(v.scratch + i, nibble - 16);
    }
    Tail result{};
    for (unsigned i = 0; i != 28; i += 2) {
        uint32_t old = m.signed_word(v.history);
        uint32_t p = old * m.signed_word(v.coefficients);
        uint32_t q = m.signed_word(v.history + 2) * m.signed_word(v.coefficients + 2);
        uint32_t z = block.gain * m.signed_word(v.scratch + i);
        uint32_t bits = p + q + (z << 11) + 1024u;
        int32_t shifted = int32_t(bits) >> 11;
        uint32_t sample = uint32_t(std::clamp<int32_t>(shifted, -32768, 32767));
        m.put(v.output + i, sample);
        m.put(v.history, sample);
        m.put(v.history + 2, old);
        result = {p, z, sample, old, uint32_t(shifted < 0 && (bits & 2047u))};
    }
    return result;
}

// B: real layout and polling guards plus the 11-load helper, same stores.
[[gnu::noinline]] Tail fast(Access& m, const Block& block) {
    Tail t{};
    check(block14::run(m, block.v, bytes, block.edges, block.gain, t));
    return t;
}

void prepare(bool mixed, Ram& seed, Stream& stream) {
    uint32_t state = 440;
    auto next = [&]() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    };
    for (auto& x : seed) x = uint8_t(next());
    // Stable signed predictor pairs for the low-gain stream. Mixed input
    // alternates these with wide arbitrary coefficients and large signed gains.
    constexpr int pairs[][2] = {{0,0}, {1024,-256}, {1792,-512}, {2496,-768},
                               {3008,-1152}, {1440,128}, {2080,-480}, {2560,-896}};
    for (unsigned i = 0; i != 8; ++i) {
        for (unsigned j = 0; j != 2; ++j) {
            uint32_t at = 9*page + 4*i + 2*j;
            uint16_t v = uint16_t(pairs[i][j]);
            seed[at] = uint8_t(v >> 8);
            seed[at + 1] = uint8_t(v);
        }
    }
    for (unsigned i = 0; i != count; ++i) {
        // A straddling last store is solely responsible for the second dirty
        // page. All offsets refer to this small test array.
        bool cross = (i % 16 == 0);
        uint32_t input = next() % (page - 6);
        uint32_t coeff = (mixed && (i & 1)) ? 9*page + 65 + (next() % 16)*4
                                            : 9*page + (next() % 8)*4;
        Layout v{input, 2*page - (cross ? 27u : 64u), coeff,
                 5*page - (cross ? 3u : 32u), 8*page - (cross ? 27u : 64u)};
        unsigned exponent = mixed ? 8 + next()%8 : next()%7;
        uint32_t gain = uint32_t(int32_t(int16_t(1u << exponent)));
        stream[i] = {v, gain, next() % 992};
        check(block14::admissible(v, bytes, stream[i].edges));
    }
}

void reset() {
    std::fill_n(ppc::g_dirty, ppc::PAGE_COUNT, uint8_t{0});
    ppc::g_dirty[11] = 1; // an unrelated dirty page must survive
}
void preflight(const Ram& seed, const Stream& stream, bool mixed) {
    Access a{{},seed}, b{{},seed};
    unsigned signs = 0, carry = 0, clipped = 0;
    for (unsigned i = 0; i != count; ++i) {
        const Block& op = stream[i];
        std::array<uint8_t,12> expected{};
        expected[11] = 1;
        auto mark = [&](uint32_t at, unsigned n) {
            expected[at / page] = expected[(at + n - 1) / page] = 1;
        };
        mark(op.v.scratch,28);
        mark(op.v.history,4);
        mark(op.v.output,28);
        check(expected[2] == (i%16 == 0) && expected[5] == expected[2] && expected[8] == expected[2]);
        auto init = [] {
            std::fill_n(ppc::g_dirty, 12, uint8_t{0});
            ppc::g_dirty[11] = 1;
        };
        init();
        const Tail ref = scalar(a,op);
        check(std::equal(expected.begin(),expected.end(),ppc::g_dirty));
        init();
        const Tail t = fast(b,op);
        check(std::equal(expected.begin(),expected.end(),ppc::g_dirty));
        check(a.ram == b.ram && ref == t);
        check(b.signed_word(op.v.history) == t.last && b.signed_word(op.v.history+2) == t.previous);
        check(b.signed_word(op.v.output+26) == t.last && b.signed_word(op.v.output+24) == t.previous);
        signs |= int32_t(t.last) < 0 ? 1u : 2u;
        carry |= 1u << t.carry;
        clipped += t.last == 32767u || t.last == uint32_t(-32768);
    }
    check(signs == 3 && carry == 3 && (!mixed || clipped > 0));
    std::printf("preflight %u blocks, %u straddling, %u saturated tails\n", count, count/16, clipped);
}

struct Result {
    Access m;
    std::vector<Tail> tails = std::vector<Tail>(count * repeats);
    uint64_t memory = 0, dirty = 0, history = 0;
};
uint64_t mix(uint64_t hash, uint32_t x) { return (hash ^ x) * 1099511628211ull; }
template<auto decode>
double run(Result& out, const Ram& seed, const Stream& stream, unsigned rounds) {
    out.m.ram = seed;
    reset();
    auto* dest = out.tails.data();
    using Clock = std::chrono::steady_clock;
    std::atomic_signal_fence(std::memory_order_seq_cst);
    auto start = Clock::now();
    for (unsigned r = 0; r != rounds; ++r)
        for (const auto& op : stream) *dest++ = decode(out.m, op);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    auto stop = Clock::now();
    out.memory = out.dirty = out.history = 14695981039346656037ull;
    for (auto x : out.m.ram) out.memory = mix(out.memory,x);
    for (auto x : ppc::g_dirty) out.dirty = mix(out.dirty,x);
    for (auto* p = out.tails.data(); p != dest; ++p) {
        for (auto x : {p->first_product, p->scaled, p->last, p->previous, p->carry})
            out.history = mix(out.history,x);
    }
    return std::chrono::duration<double,std::nano>(stop - start).count() / (rounds * count);
}

void bench(bool mixed) {
    std::printf("%s\n", mixed ? "mixed high gain" : "low gain");
    Ram seed{};
    Stream stream{};
    prepare(mixed, seed, stream);
    preflight(seed, stream, mixed);
    Result ref, out;
    for (unsigned i = 0; i < 2; ++i) {
        (void)run<scalar>(ref, seed, stream, repeats);
        (void)run<fast>(out, seed, stream, repeats);
        check(out.memory == ref.memory && out.dirty == ref.dirty && out.history == ref.history &&
              out.m.ram == ref.m.ram && out.tails == ref.tails);
    }
    std::array<double,4> a{}, b{};
    unsigned ai = 0, bi = 0;
    for (char mode : {'A','B','B','A','B','A','A','B'}) {
        const double ns = mode == 'A' ? run<scalar>(out,seed,stream,repeats)
                                      : run<fast>(out,seed,stream,repeats);
        check(ns > 0 && out.memory == ref.memory && out.dirty == ref.dirty &&
              out.history == ref.history && out.m.ram == ref.m.ram && out.tails == ref.tails);
        if (mode == 'A') a[ai++] = ns;
        else b[bi++] = ns;
        std::printf("%c %.3f ns/block  ram=%016llx dirty=%016llx tails=%016llx\n", mode, ns,
                    (unsigned long long)out.memory, (unsigned long long)out.dirty,
                    (unsigned long long)out.history);
    }
    auto median = [](auto x) { std::sort(x.begin(),x.end()); return (x[1] + x[2]) / 2; };
    std::printf("median A %.3f B %.3f ns/block A/B %.3fx\n",median(a),median(b),median(a)/median(b));
}
} // namespace

int main() {
    std::printf("Synthetic explicit scalar A and guarded B, %u blocks per measurement\n", count*repeats);
    bench(true);
    bench(false);
    std::puts("PASS synthetic block equivalence only");
}
