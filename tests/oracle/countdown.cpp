// SPDX-License-Identifier: GPL-3.0-or-later
// Appended to original synthetic functions by test_countdown.py.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iterator>

namespace {
using namespace ppc;
struct Trace {
    Context end, polls[5];
    unsigned count;
};
Trace states[2];
Trace* active;
unsigned checked, events, regno, stride, timed_polls;
bool reset_phase;
#define REQUIRE(x) do { if (!(x)) { std::fprintf(stderr,"FAIL line %d case %u\n",__LINE__,checked); std::exit(1); } } while (0)

void verify(const Case& ex, uint32_t initial, uint32_t edges, uint32_t sticky, bool reset) {
    stride = ex.step;
    regno = ex.reg;
    reset_phase = reset;
    for (unsigned arm = 0; arm < 2; ++arm) {
        active = &states[arm];
        std::memset(active,0,sizeof *active);
        auto& c = active->end;
        c.r[regno] = initial;
        c.backedges = edges;
        c.so = sticky;
        c.ca = 1;
        c.cr[0] = 15;
        c.lr = 0x31415920;
        c.ctr = 0x12345678;
        c.cr[3] = 7;
        ex.functions[arm](c,nullptr);
    }
    REQUIRE(states[0].count == states[1].count);
    REQUIRE(!std::memcmp(&states[0].end,&states[1].end,sizeof(Context)));
    REQUIRE(!std::memcmp(states[0].polls,states[1].polls,sizeof states[0].polls));
    if (initial == 0 && sticky < 2) REQUIRE(states[1].count == 0);
    events += states[1].count;
    ++checked;
}

void bench(const Case& ex, unsigned length) {
    // Alternate order. Compare every run's final registers and callback count.
    active = nullptr;
    constexpr unsigned reps = 10, calls = 20000;
    double ns[2][reps]{};
    for (unsigned rep = 0; rep < reps+2; ++rep) {
        unsigned counts[2]{};
        Context result[2]{};
        for (unsigned k = 0; k < 2; ++k) {
            const unsigned arm = k ^ (rep & 1);
            auto& c = result[arm];
            Fn volatile run = ex.functions[arm];
            timed_polls = 0;
            const auto start = std::chrono::steady_clock::now();
            for (unsigned j = 0; j < calls; ++j) {
                c.r[ex.reg] = ex.step*length + (j%ex.step);
                run(c, nullptr);
            }
            const auto stop = std::chrono::steady_clock::now();
            counts[arm] = timed_polls;
            if (rep >= 2) ns[arm][rep-2] = std::chrono::duration<double,std::nano>(stop-start).count()/calls;
        }
        REQUIRE(counts[0] == counts[1] && counts[1] == calls*length/1024);
        REQUIRE(result[0].backedges == calls*length);
        REQUIRE(!std::memcmp(&result[0],&result[1],sizeof(Context)));
    }
    for (unsigned order = 0; order < 2; ++order) {
        double mid[2]{};
        for (unsigned arm = 0; arm < 2; ++arm) {
            double rows[reps/2]{};
            for (unsigned j = 0; j < reps/2; ++j) rows[j] = ns[arm][j*2+order];
            std::sort(std::begin(rows),std::end(rows));
            mid[arm] = rows[reps/4];
        }
        std::printf("synthetic step %u length %u %s median ns/call scalar %.3f prefix %.3f\n",
                    ex.step, length, order ? "BA" : "AB", mid[0], mid[1]);
    }
}
}

namespace ppc {
void loop_poll(Context& c) {
    if (!active) { ++timed_polls; return; }
    REQUIRE(!(c.backedges & 1023u) && active->count < std::size(active->polls));
    std::memcpy(&active->polls[active->count++],&c,sizeof c);
    if (active->count == 1) {
        // Continue with a different counter, sticky overflow and optional phase.
        c.r[regno] = stride*1025u + 1;
        c.so ^= 1;
        c.ca = 0;
        c.cr[0] = 15;
        if (reset_phase) c.backedges = UINT32_MAX;
    }
}
}

int main() {
    for (const auto& ex : cases) {
        const uint32_t k = ex.step;
        for (auto val : {0u,1u,k-1,k,k+1,2*k,1023*k,1024*k,4097*k,
                         0x7fffffffu,0x80000000u,0x80000000u+k-1,0x80000000u+k,0xffffffffu})
            for (auto start : {0u,1u,1022u,1023u,0xfffffff0u,0xffffffffu})
                for (auto so : {0u,1u,8u})
                    for (bool reset : {false,true}) verify(ex,val,start,so,reset);
    }
    REQUIRE(checked == 3024 && events);
    std::printf("PASS %u complete register comparisons, %u matched poll snapshots\n",checked,events);
    for (auto n : {0u,1u,4u,64u,127u,1025u}) bench(cases[3],n);
}
