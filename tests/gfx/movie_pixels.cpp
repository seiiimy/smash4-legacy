// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone synthetic exercise for the full-resolution opening surface.
#include "../../runtime/gfx/movie_planes.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

using Planes = gfx::MoviePlanes;
constexpr int words = 1920 * 1080, bytes = Planes::bytes * 3 / 2;
using Surface = std::vector<uint64_t>;
using Source = std::vector<uint8_t>;

static void reference(const uint8_t* data, uint64_t* out) {
  for (unsigned y = 0; y < 1080; ++y) {
    auto sy = (2*y + 1) / 3;
    auto luma = data + sy * Planes::width;
    auto chroma = data + Planes::bytes + (sy / 2) * Planes::width;
    for (unsigned x = 0; x < 1920; ++x) {
      auto sx = (2*x + 1) / 3, pair = sx & ~1u;
      out[y*1920 + x] = Planes::rgba(luma[sx], chroma[pair], chroma[pair+1]);
    }
  }
}

int main(int argc, char**) {
  Source in(bytes+1);
  Surface expected(words+2, ~0ull), actual(expected);
  std::mt19937 rng(87289);
  for (int test = 0; test < 9; ++test) {
    for (auto& sample : in) sample = test < 2 ? uint8_t(255*test) : uint8_t(rng());
    if (test == 2) {
      for (int i = 0; i < bytes; ++i) in[i+1] = uint8_t(i*37 + i/1280);
    }
    auto original = in;
    reference(in.data()+1, expected.data()+1);
    Planes::expand(in.data()+1, actual.data()+1);
    if (expected != actual || original != in) return 1;
  }
  std::printf("PASS %d exact pixels, including row boundaries, zero high words and guards\n", 9*words);
  if (argc == 1) return 0;
  using Clock = std::chrono::steady_clock;
  std::vector<double> samples[2];
  for (int n = 0; n < 11; ++n) {
    in[n+1] ^= 37;
    for (int mode : {0,1,1,0}) {
      auto start = Clock::now();
      if (mode) Planes::expand(in.data()+1, actual.data()+1);
      else reference(in.data()+1, expected.data()+1);
      const auto ms = std::chrono::duration<double, std::milli>(Clock::now()-start).count();
      if (n) samples[mode].push_back(ms);
      if (mode && actual != expected) return 2;
    }
  }
  for (int mode : {0,1}) {
    auto& s = samples[mode];
    std::sort(s.begin(),s.end());
    const auto ms = (s[9]+s[10])*0.5;
    std::printf("movie %s median %.4f ms %.2f GB/s payload\n",
                mode ? "trial" : "reference", ms, (words*8.0+bytes)/ms/1e6);
  }
}
