// SPDX-License-Identifier: GPL-3.0-or-later
// Appended to original synthetic programs by test_reuse_words.py.
#include <algorithm>
#include <array>
#include <cfenv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iterator>

namespace {
using namespace ppc;
constexpr uint32_t remote = 0xf0000000, bytes = 16384;
struct Fault { uint32_t ea; const char* reason; };
struct Trace {
    Context end, boundary;
    uint8_t ram[bytes], mapped[64], dirty[PAGE_COUNT];
    uint8_t poll_ram[bytes], poll_dirty[PAGE_COUNT];
    unsigned polls, mapped_reads, mapped_writes;
    Fault fault;
};
Trace results[2];
Trace* current;
unsigned checked, faults, polls, partial, mapped;
#define REQUIRE(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d case %u\n", __LINE__, checked); std::exit(1); } } while (0)

void init(Trace& t, uint32_t from, uint32_t to, uint32_t gqr, uint32_t value) {
    std::memset(&t, 0, sizeof t);
    std::memset(g_dirty, 0, sizeof g_dirty);
    g_dirty[3] = 1;
    auto& c = t.end;
    c.r[0] = from;
    c.r[6] = from;
    c.r[7] = 0;
    c.r[8] = 0;
    c.r[9] = to;
    c.r[13] = 1024;
    c.r[18] = 0x82af3519;
    c.f[3].ps0 = 1.75;
    c.f[3].ps1 = -2.5;
    c.f[7].ps0 = 12.25;
    c.backedges = 1023;
    c.ctr = 3;
    c.gqr[0] = c.gqr[1] = gqr;
    c.fpscr = (value & 1) ? FPSCR_NI : 0;
    std::memset(t.ram, 0x46, bytes);
    std::memset(t.mapped, 0x5a, sizeof t.mapped);
    if (from >= 4 && from <= bytes-4) {
        st32(c, t.ram, from-4, value);
        st32(c, t.ram, from, value);
    }
    for (unsigned j = 0; j < 4; ++j)
        st32(c, t.ram, c.r[13]+4*j, std::bit_cast<uint32_t>(float(j+1)));
    g_dirty[0] = g_dirty[1] = g_dirty[2] = 0;
}

void same(const Trace& a, const Trace& b) {
    REQUIRE(!std::memcmp(&a.end, &b.end, sizeof(Context)));
    REQUIRE(!std::memcmp(&a.boundary, &b.boundary, sizeof(Context)));
    REQUIRE(!std::memcmp(a.ram, b.ram, bytes));
    REQUIRE(!std::memcmp(a.mapped, b.mapped, sizeof a.mapped));
    REQUIRE(!std::memcmp(a.dirty, b.dirty, PAGE_COUNT));
    REQUIRE(!std::memcmp(a.poll_ram, b.poll_ram, bytes));
    REQUIRE(!std::memcmp(a.poll_dirty, b.poll_dirty, PAGE_COUNT));
    REQUIRE(a.polls == b.polls && a.mapped_reads == b.mapped_reads && a.mapped_writes == b.mapped_writes);
    REQUIRE(a.fault.ea == b.fault.ea && bool(a.fault.reason) == bool(b.fault.reason));
    if (a.fault.reason) REQUIRE(!std::strcmp(a.fault.reason, b.fault.reason));
}

void compare(unsigned i, uint32_t from, uint32_t to, uint32_t q, uint32_t sample) {
    for (unsigned arm = 0; arm < 2; ++arm) {
        auto& t = results[arm];
        current = &t;
        init(t, from, to, q, sample);
        try { arms[i][arm](t.end, t.ram); }
        catch (Fault f) { t.fault = f; }
        std::memcpy(t.dirty, g_dirty, PAGE_COUNT);
    }
    auto& a = results[0];
    same(a, results[1]);
    ++checked;
    faults += !!a.fault.reason;
    polls += a.polls;
    mapped += a.mapped_reads;
    partial += a.fault.reason && a.mapped_writes && a.fault.ea == remote+64;
    if (i == 5 && !a.fault.reason) REQUIRE(a.polls == 1);
}

// Measure both orders. Calls through a volatile function pointer forbid
// folding the synthetic loop into one result. State is checked after timing.
void bench(unsigned i, int delta) {
    constexpr int trials = 10, count = 100000;
    double ns[2][trials]{};
    for (int rep = -2; rep < trials; ++rep) {
        for (int k = 0; k < 2; ++k) {
            unsigned arm = unsigned(rep & 1) ^ unsigned(k);
            auto& t = results[arm];
            current = &t;
            init(t, 4096, 4096+delta, 0, 0x40400000);
            Fn volatile fn = arms[i][arm];
            const auto start = std::chrono::steady_clock::now();
            for (int j = 0; j < count; ++j) {
                t.end.r[6] = 4096 + 32*(j & 15);
                t.end.r[9] = t.end.r[6]+delta;
                fn(t.end,t.ram);
            }
            const auto stop = std::chrono::steady_clock::now();
            if (rep >= 0) ns[arm][rep] = std::chrono::duration<double,std::nano>(stop-start).count()/count;
            std::memcpy(t.dirty, g_dirty, PAGE_COUNT);
        }
        same(results[0],results[1]);
    }
    for (unsigned order = 0; order < 2; ++order) {
        double medians[2]{};
        for (unsigned arm = 0; arm < 2; ++arm) {
            std::array<double,trials/2> samples{};
            for (unsigned j = 0; j < samples.size(); ++j) samples[j] = ns[arm][2*j+order];
            std::sort(samples.begin(),samples.end());
            medians[arm] = samples[samples.size()/2];
        }
        std::printf("synthetic case %u offset %d %s ns/call plain %.3f reuse %.3f\n",
                    i, delta, order ? "BA" : "AB", medians[0], medians[1]);
    }
}
}

namespace ppc {
uint8_t* region(uint32_t ea, uint32_t n, bool write) {
    if (ea-remote >= 64 || n > 64-(ea-remote)) return nullptr;
    if (write) ++current->mapped_writes;
    else ++current->mapped_reads;
    return current->mapped+(ea-remote);
}
[[noreturn]] void fatal(Context&, const char* why, uint32_t ea) { throw Fault{ea,why}; }
void loop_poll(Context& c) {
    REQUIRE(!current->polls++);
    std::memcpy(&current->boundary, &c, sizeof c);
    std::memcpy(current->poll_ram, current->ram, bytes);
    std::memcpy(current->poll_dirty, g_dirty, PAGE_COUNT);
    c.r[6] = 2048;
    st32(c, current->ram, 2048, 0xf0e1d2c3);
}
}

int main() {
    constexpr unsigned samples[] = {0,0x80000000,1,0x7fa41234,0xffc00001,0x7f800000,0x3fc00000};
    for (int mode : {FE_TONEAREST,FE_DOWNWARD,FE_UPWARD,FE_TOWARDZERO}) {
        REQUIRE(!std::fesetround(mode) && std::fegetround() == mode);
        for (unsigned i = 0; i < std::size(arms); ++i) {
            for (int delta = -9; delta <= 25; ++delta)
                compare(i,4094,4094+delta,0,samples[(delta+9)%std::size(samples)]);
            for (unsigned q : {0u,1u,4u,5u,6u,7u,0x00010000u,0x00050004u,0x00070006u}) {
                compare(i,4094,remote+60,q,1);
                compare(i,remote+8,remote+9,q,0);
            }
            compare(i,remote+63,128,0,0);
            compare(i,4096,0xfffffffc,0,0);
        }
    }
    REQUIRE(faults && mapped && partial && polls);
    REQUIRE(!std::fesetround(FE_TONEAREST));
    std::printf("PASS %u comparisons, %u faults, %u partial writes, %u polls\n",checked,faults,partial,polls);
    for (unsigned i : {0u,1u,7u}) for (int delta : {2048,1}) bench(i,delta);
}
