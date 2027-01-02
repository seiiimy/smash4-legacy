// Synthetic cross-unit differential and timing fixture.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "ppc.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

void stock0(ppc::Context&, uint8_t*);
void trial0(ppc::Context&, uint8_t*);
void stock1(ppc::Context&, uint8_t*);
void trial1(ppc::Context&, uint8_t*);

using Memory = std::array<uint8_t, 8192>;
using Extra = std::array<uint8_t, 8>;
static Extra extra;
static bool check;
static unsigned polls;
static uint32_t fault;
struct Snapshot {
  std::array<uint8_t, sizeof(ppc::Context)> cpu;
  Memory ram;
  Extra rare;
  std::array<uint8_t, ppc::PAGE_COUNT> dirty;
  unsigned switches;
  uint32_t failure;
  bool operator==(const Snapshot&) const = default;
};
static std::vector<Snapshot> snapshots;
static void observe(const ppc::Context& c, const Memory& m) {
  auto& s = snapshots.emplace_back();
  std::memcpy(s.cpu.data(), &c, sizeof c);
  s.ram = m;
  s.rare = extra;
  std::memcpy(s.dirty.data(), ppc::g_dirty, s.dirty.size());
  s.switches = polls;
  s.failure = fault;
}

namespace ppc {
alignas(64) uint8_t g_dirty[PAGE_COUNT];
uint8_t* region(uint32_t ea, uint32_t n, bool write) {
  if (ea != MEM1_BASE || n != 4) return nullptr;
  if (write) g_dirty[RAM_SIZE >> PAGE_SHIFT] = 1;
  return extra.data();
}
[[noreturn]] void fatal(Context&, const char*, uint32_t ea) {
  fault = ea;
  throw ea;
}
void loop_poll(Context& c) {
  ++polls;
  // Observe registers on the scheduler boundary and change the next input.
  if (check) {
    if (!c.ctr || (c.backedges & 1023)) std::abort();
    // The context includes the live address. Avoid accessing restricted main
    // memory through a second pointer while the generated function is active.
    observe(c, Memory{});
  }
  c.r[4] += 0x1234567u;
}
}  // namespace ppc

struct Sample {
  double ns;
  uint32_t sum;
};
static Sample run(ppc::Fn fn, uint32_t iterations, uint32_t ea, uint32_t phase,
                  uint32_t seed, bool equal) {
  ppc::Context c;
  std::memset(&c, 0, sizeof c);
  Memory m;
  m.fill(uint8_t(seed));
  extra.fill(uint8_t(seed + 13));
  std::memset(ppc::g_dirty, 0, sizeof ppc::g_dirty);
  c.ctr = iterations;
  c.cr[0] = equal ? 2 : 4;
  c.r[15] = ea;
  c.r[4] = seed;
  c.backedges = phase;
  polls = 0;
  fault = 0;
  using Clock = std::chrono::steady_clock;
  const auto start = Clock::now();
  try {
    fn(c, m.data());
  } catch (uint32_t at) {
    if (at != ea || at != ~0u) std::abort();
  }
  const auto end = Clock::now();
  if (ea == ~0u) {
    if (fault != ea || polls || c.lr != 8 || c.ctr != iterations) std::abort();
  } else if (fault || c.ctr || c.lr != 16 || c.backedges != phase + iterations - 1 ||
             polls != ((phase & 1023) + iterations - 1) / 1024) {
    std::abort();
  }
  if (check) observe(c, m);
  uint32_t sum = c.r[3] ^ c.r[4] ^ polls;
  for (auto v : m) sum = (sum * 33u) ^ v;
  return {std::chrono::duration<double, std::nano>(end - start).count(), sum};
}

int main(int argc, char** argv) {
  check = true;
  unsigned cases = 0;
  for (bool conditional : {false, true}) for (bool equal : {false, true})
    for (uint32_t ea : {0u, 7u, 4094u, 8188u, ppc::MEM1_BASE, ~0u})
      for (uint32_t phase : {0u, 1022u, 1023u, ~0u})
        for (uint32_t steps : {1u, 2u, 1025u, 2049u}) {
          snapshots.clear();
          const auto a = run(conditional ? stock1 : stock0, steps, ea, phase, cases, equal);
          auto reference = std::move(snapshots);
          snapshots.clear();
          const auto b = run(conditional ? trial1 : trial0, steps, ea, phase, cases, equal);
          if (a.sum != b.sum || reference != snapshots) std::abort();
          ++cases;
        }
  std::printf("%u synthetic cases agree at poll and exit boundaries\n", cases);
  if (argc == 1) return 0;
  if (argc != 2 || std::strcmp(argv[1], "--bench")) return 2;
  check = false;
  constexpr uint32_t steps = 1u << 21;
  std::array<double, 9> ratios{};
  for (unsigned i = 0; i <= ratios.size(); ++i) {
    const auto time = [i](ppc::Fn fn) { return run(fn, steps, 64, i, 137u + 19u * i, false); };
    const auto a = time(stock0), b = time(trial0), c = time(trial0), d = time(stock0);
    if (a.sum != b.sum || a.sum != c.sum || a.sum != d.sum) std::abort();
    if (!i) continue;
    ratios[i-1] = (b.ns + c.ns) / (a.ns + d.ns);
    std::printf("ABBA %u ns/iteration %.3f %.3f %.3f %.3f ratio %.4f checksum %08X\n",
                i, a.ns / steps, b.ns / steps, c.ns / steps, d.ns / steps, ratios[i-1], a.sum);
  }
  std::sort(ratios.begin(), ratios.end());
  std::printf("synthetic cross-unit trial/stock median %.4f\n", ratios[ratios.size() / 2]);
}
