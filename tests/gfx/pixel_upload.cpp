// Standalone CPU staging comparison. No Vulkan device, movie or game data.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "../../runtime/gfx/pixel_upload.h"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

namespace {
using Bytes = std::vector<uint8_t>;
using Slots = std::vector<uint64_t>;
constexpr std::size_t pitch = 1920, visible = pitch * 1080, full = pitch * 1088;
constexpr uint8_t guard = 0xA7;

// The old width came from runtime format selection. Load it once per frame
// for both variants, so a constant benchmark argument cannot specialize it.
volatile unsigned width = 4;
#ifdef _MSC_VER
#define NOINLINE __declspec(noinline)
#else
#define NOINLINE __attribute__((noinline))
#endif
NOINLINE void stock(uint8_t* dst, const uint64_t* src, std::size_t n) {
  const unsigned each = width;
  for (std::size_t i = 0; i < n; ++i) std::memcpy(dst + i * each, src + i, each);
}
NOINLINE void trial(uint8_t* dst, const uint64_t* src, std::size_t n) {
  const unsigned each = width;
  gfx::pack_color_upload(dst, src, n, each);
}
#undef NOINLINE

std::size_t offset(const Bytes& out, unsigned mod32) {
  const auto base = reinterpret_cast<std::uintptr_t>(out.data());
  return 32 + ((mod32 - base) & 31u);
}

void reference(Bytes& expected, std::size_t at, const uint64_t* src, std::size_t n, unsigned each) {
  for (std::size_t i = 0; i < n; ++i) {
    const auto bytes = std::bit_cast<std::array<uint8_t, 8>>(src[i]);
    for (unsigned j = 0; j < each; ++j) expected[at++] = bytes[j];
  }
}

void compare(const Bytes& actual, const Bytes& expected, unsigned mod32, std::size_t count) {
  if (actual != expected) {
    auto mismatch = std::mismatch(actual.begin(), actual.end(), expected.begin());
    std::fprintf(stderr, "upload mismatch at byte %zu, width %u, count %zu, destination mod32 %u\n",
                 std::size_t(mismatch.first - actual.begin()), unsigned(width), count, mod32);
    std::abort();
  }
}

void exercise(std::size_t n, unsigned each, unsigned mod32, unsigned first, std::mt19937_64& rng) {
  Slots src(n + first + 1);
  for (auto& slot : src) slot = rng();
  if (n) src[first] = 0x1122334455667788ull;
  if (n > 1) src[first + n - 1] = 0xFFEEDDCCBBAA0099ull;
  Bytes actual(n * each + 96, guard), expected(actual);
  const auto at = offset(actual, mod32);
  reference(expected, at, src.data() + first, n, each);
  width = each;
  for (auto pack : {stock, trial}) {
    std::fill(actual.begin(), actual.end(), guard);
    pack(actual.data() + at, src.data() + first, n);
    compare(actual, expected, mod32, n);
  }
}

void benchmark(unsigned mod32, std::mt19937_64& rng) {
  width = 4;
  Slots src(full);
  Bytes actual(full * 4 + 96, guard), expected(actual);
  const auto at = offset(actual, mod32);
  std::array<double, 9> ratios{}, stock_times{}, trial_times{};
  for (std::size_t group = 0; group <= ratios.size(); ++group) {
    for (auto& slot : src) slot = rng();
    reference(expected, at, src.data(), full, 4);
    auto time = [&](auto pack) {
      std::fill(actual.begin(), actual.end(), guard);
      using Clock = std::chrono::steady_clock;
      const auto start = Clock::now();
      pack(actual.data() + at, src.data(), full);
      const auto elapsed = Clock::now() - start;
      compare(actual, expected, mod32, full);
      const auto ms = std::chrono::duration<double, std::milli>(elapsed).count();
      if (!(ms > 0)) std::abort();
      return ms;
    };
    const double a = time(stock), b = time(trial), c = time(trial), d = time(stock);
    if (!group) continue;
    stock_times[group - 1] = (a + d) / 2;
    trial_times[group - 1] = (b + c) / 2;
    ratios[group - 1] = (b + c) / (a + d);
    std::printf("dst mod32 %u, ABBA %zu ms %.4f %.4f %.4f %.4f\n", mod32, group, a, b, c, d);
  }
  const auto median = [](auto values) {
    std::sort(values.begin(), values.end());
    return values[values.size()/2];
  };
  std::printf("1920x1088 dst mod32 %u, median ms stock %.4f trial %.4f, median trial/stock %.4f\n",
              mod32, median(stock_times), median(trial_times), median(ratios));
}
}  // namespace

int main(int argc, char** argv) {
  if (argc > 2 || (argc == 2 && std::strcmp(argv[1], "--bench"))) return 2;
  std::mt19937_64 rng(724631);
  unsigned cases = 0;
  for (unsigned each : {1u, 2u, 4u, 8u}) {
    for (unsigned mod = 0; mod < 32; ++mod) {
      for (unsigned first : {0u, 1u}) {
        for (unsigned n = 0; n <= 39; ++n) {
          exercise(n, each, mod, first, rng);
          ++cases;
        }
      }
    }
    for (unsigned n : {63u, 64u, 65u, 255u, 256u, 257u, 4095u, 4096u, 4097u}) {
      exercise(n, each, n % 32, 1, rng);
      ++cases;
    }
  }
  for (auto n : {visible, full}) for (unsigned mod : {0u, 16u, 3u}) {
    exercise(n, 4, mod, 1, rng);
    ++cases;
  }
  std::printf("%u byte-exact stock and trial checks including guard bytes and full surfaces\n", cases);
  if (argc == 2) {
    for (unsigned mod : {0u, 16u, 3u}) benchmark(mod, rng);
  }
}
