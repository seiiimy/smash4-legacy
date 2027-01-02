// SPDX-License-Identifier: GPL-2.0-or-later
// Standalone synthetic test and optional benchmark. No PPC runtime linkage.
#include "store_group.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
void check(bool ok) { if (!ok) std::abort(); }
constexpr uint32_t page = 1u << ppc::PAGE_SHIFT;
struct Fault { uint32_t at; };
struct Mapped {
  std::array<uint8_t, 256> data{};
  std::array<uint32_t, 8> addresses{}, sizes{};
  unsigned n = 0;
  uint32_t fault = 0;
  bool operator==(const Mapped&) const = default;
} mapped;
}

namespace ppc {
alignas(64) uint8_t g_dirty[PAGE_COUNT]{};
uint8_t* region(uint32_t at, uint32_t bytes, bool write) {
  check(write && mapped.n < mapped.addresses.size());
  mapped.addresses[mapped.n] = at;
  mapped.sizes[mapped.n++] = bytes;
  if (at == mapped.fault) return nullptr;
  check((at & 255) + bytes <= mapped.data.size());
  return mapped.data.data() + (at & 255);
}
[[noreturn]] void fatal(Context&, const char*, uint32_t at) { throw Fault{at}; }
}

namespace {
using namespace ppc;
using Ram = std::array<uint8_t, 32*page>;
struct Job { uint32_t at, a, b, d, e; };
enum Shape { Pair, Four, Mixed, Sparse, Overlap };

template<Shape S, bool grouped>
inline void write(Context& c, uint8_t* m, const Job& j, uint32_t change) {
  uint32_t at = j.at, a = j.a + change, b = j.b ^ change, d = j.d - change, e = j.e + change;
  uint64_t pair = (uint64_t(b) << 32) | a;
  if constexpr (S == Pair) {
    if constexpr (grouped) store_group(c, m, at, store_field<0>(a), store_field<4>(b));
    else { st32(c,m,at,a); st32(c,m,at+4,b); }
  } else if constexpr (S == Four) {
    if constexpr (grouped)
      store_group(c, m, at, store_field<12>(e), store_field<8>(d), store_field<4>(b), store_field<0>(a));
    else { st32(c,m,at+12,e); st32(c,m,at+8,d); st32(c,m,at+4,b); st32(c,m,at,a); }
  } else if constexpr (S == Mixed) {
    if constexpr (grouped)
      store_group(c, m, at, store_field<0>(uint8_t(e)), store_field<2>(uint16_t(d)),
                  store_field<4>(a), store_field<8>(pair), store_field<21>(b));
    else { st8(c,m,at,e); st16(c,m,at+2,d); st32(c,m,at+4,a); st64(c,m,at+8,pair); st32(c,m,at+21,b); }
  } else if constexpr (S == Sparse) {
    if constexpr (grouped)
      store_group(c, m, at, store_field<page-1>(uint8_t(b)), store_field<0>(a), store_field<17>(pair));
    else { st8(c,m,at+page-1,b); st32(c,m,at,a); st64(c,m,at+17,pair); }
  } else {
    uint32_t value = to_single(std::bit_cast<double>(pair));
    if constexpr (grouped)
      store_group(c, m, at, store_field<0>(pair), store_field<3>(uint16_t(b)), store_field<2>(value),
                  store_field<1>(uint8_t(a)), store_field<6>(uint16_t(d)), store_field<6>(uint8_t(e)),
                  store_field<6>(a), store_field<2>(uint8_t(d)));
    else {
      st64(c,m,at,pair); st16(c,m,at+3,b); st32(c,m,at+2,value); st8(c,m,at+1,a);
      st16(c,m,at+6,d); st8(c,m,at+6,e); st32(c,m,at+6,a); st8(c,m,at+2,d);
    }
  }
}

struct State {
  Ram ram;
  std::array<uint8_t, 32> dirty;
  Mapped writes;
  uint32_t fault;
  bool operator==(const State&) const = default;
};

template<Shape S, bool grouped>
void capture(State& state, uint32_t at, uint32_t fault) {
  Context c{};
  mapped = {};
  mapped.fault = fault;
  state.ram.fill(193);
  state.fault = 0;
  std::fill_n(g_dirty, state.dirty.size(), 0);
  g_dirty[13] = 1;
  try {
    write<S,grouped>(c, state.ram.data(), {at, 55119, 239047, 58311, 312}, 77);
  } catch (const Fault& ex) { state.fault = ex.at; }
  std::copy_n(g_dirty, state.dirty.size(), state.dirty.begin());
  state.writes = mapped;
}

template<Shape S>
void verify() {
  static State ref, got;
  auto compare = [&](uint32_t at, uint32_t fault = 0) {
    capture<S,false>(ref, at, fault);
    capture<S,true>(got, at, fault);
    check(ref == got && got.fault == fault && got.dirty[13]);
  };
  for (uint32_t at = page-32; at <= page+32; ++at) compare(at);
  const uint32_t other = RAM_SIZE + 32;
  compare(other);
  const auto log = ref.writes;
  check(log.n >= 2);
  for (unsigned i = 0; i < log.n; ++i) compare(other, log.addresses[i]);
  // The first 16 bytes are mapped, the rest wrap into ordinary RAM.
  compare(uint32_t(-16));
  if constexpr (S == Mixed) {
    check(got.dirty[0] && got.writes.n == 4);
    compare(other, other+8);
    check(got.writes.n == 4 && got.writes.data[32] != 0 && !got.writes.data[40]);
    compare(page-24);
    check(got.dirty[0] && got.dirty[1] && !got.dirty[2]);
  }
}

constexpr unsigned rounds = 256, jobs = 2048;
using Inputs = std::array<Job, jobs>;
template<Shape S, bool grouped>
[[gnu::noinline]] void kernel(Ram& ram, const Inputs& input) {
  Context c{};
  for (uint32_t r = 0; r < rounds; ++r)
    for (auto& j : input) write<S,grouped>(c, ram.data(), j, r);
}

struct Digest {
  uint64_t ram, pages;
  bool operator==(const Digest&) const = default;
};
template<class Bytes> uint64_t checksum(const Bytes& bytes) {
  uint64_t h = 14695981039346656037ull;
  for (uint8_t x : bytes) h = (h ^ x) * 1099511628211ull;
  return h;
}
template<Shape S> void bench(const char* name, const Inputs& inputs) {
  using Clock = std::chrono::steady_clock;
  static Ram original, current;
  static std::array<uint8_t, PAGE_COUNT> expected_pages;
  auto sample = [&](bool grouped, bool first) {
    current.fill(193);
    std::fill_n(g_dirty, PAGE_COUNT, 0);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    auto start = Clock::now();
    if (grouped) kernel<S,true>(current, inputs);
    else kernel<S,false>(current, inputs);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    auto stop = Clock::now();
    const Digest result{checksum(current), checksum(g_dirty)};
    static Digest expected{};
    if (first) {
      original = current;
      std::copy_n(g_dirty, PAGE_COUNT, expected_pages.begin());
      expected = result;
    }
    check(current == original && std::equal(expected_pages.begin(), expected_pages.end(), g_dirty));
    check(result == expected && stop > start);
    return std::chrono::duration<double,std::nano>(stop - start).count() / (rounds * jobs);
  };
  sample(false, true);
  sample(true, false);
  std::array<double,8> a{}, b{};
  unsigned ia = 0, ib = 0;
  std::printf("%s ns/group, %u groups per run\n", name, rounds*jobs);
  for (unsigned repeat = 0; repeat != 2; ++repeat) {
    for (char mode : std::string_view("ABBABAAB")) {
      const double ns = sample(mode == 'B', false);
      if (mode == 'A') a[ia++] = ns;
      else b[ib++] = ns;
      std::printf("%c %.4f ", mode, ns);
    }
    std::puts("");
  }
  auto median = [](auto x) { std::sort(x.begin(), x.end()); return (x[3]+x[4])/2; };
  std::printf("median scalar %.4f grouped %.4f ratio B/A %.4f RAM %016llx dirty %016llx\n",
              median(a),median(b),median(b)/median(a),
              (unsigned long long)checksum(original), (unsigned long long)checksum(expected_pages));
}
} // namespace

int main(int argc, char** argv) {
  verify<Pair>(); verify<Four>(); verify<Mixed>(); verify<Sparse>(); verify<Overlap>();
  std::puts("PASS store group synthetic ordering, faults, wrap and dirty pages");
  if (argc == 1) return 0;
  if (argc != 2 || std::string_view(argv[1]) != "--bench") return 2;
  Inputs jobs_in{};
  uint32_t seed = 452;
  auto next = [&] { seed ^= seed << 13; seed ^= seed >> 17; return seed ^= seed << 5; };
  for (unsigned i = 0; i < jobs; ++i) {
    uint32_t base = (next() % 30u) * page;
    uint32_t offset = i % 16 == 0 ? page - 1 : next() % (page / 4) * 4;
    jobs_in[i] = {base + offset, next(), next(), next(), next()};
  }
  bench<Pair>("two adjacent words", jobs_in);
  bench<Four>("four descending words", jobs_in);
  bench<Mixed>("mixed widths", jobs_in);
  bench<Sparse>("sparse full-page span", jobs_in);
}
