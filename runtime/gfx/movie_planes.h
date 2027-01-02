// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <cstdint>
#if defined(__AVX2__)
#include <immintrin.h>
#endif

namespace gfx {
// Two unassigned texture slots, in order. Keep guest addresses only
// until the next draw. The opening binds linear R8 and RG8 over NV12.
struct MoviePlanes {
  uint32_t y = 0, uv = 0;
  static constexpr uint32_t width = 1280, height = 720, bytes = width * height;

  void texture(const uint32_t* w) {
    const auto first = y;
    *this = {};
    if (w[0] != UINT32_MAX || !w[3]) return;
    const auto matches = [&](uint32_t x, uint32_t h, uint32_t format) {
      // 2D, linear aligned, pitch in groups of eight, no mip or layer.
      return w[1] == (9u | ((x / 8 - 1) << 8) | ((x - 1) << 19)) &&
             w[2] == ((h - 1) | (format << 26));
    };
    if (matches(width, height, 1)) y = w[3];
    else if (first && uint64_t(first) + bytes == w[3] && matches(width / 2, height / 2, 7)) {
      y = first;
      uv = w[3];
    }
  }
  // Limited-range BT.709, R in the low byte of the color surface.
  static uint32_t rgba(int luma, int u, int v) {
    const int a = 298 * (luma - 16);
    u -= 128; v -= 128;
    const auto channel = [](int x) { return uint32_t(std::clamp((x + 128) >> 8, 0, 255)); };
    return channel(a + 459 * v) | (channel(a - 55 * u - 136 * v) << 8) |
           (channel(a + 541 * u) << 16) | 0xff000000u;
  }
  // Fixed 1280x720 linear NV12 to 1920x1080 only. The center rule
  // (2*i+1)/3 expands each pair to [first, second, second] on both axes.
  // Compute each source pixel once and write the 64-bit surface directly.
  static void expand(const uint8_t* data, uint64_t* surface) {
    constexpr uint32_t pitch = width * 3 / 2;
    for (uint32_t row = 0; row < height; row += 2) {
      const auto* y0 = data + row * width;
      const auto* uv = data + bytes + row / 2 * width;
      auto* dst = surface + row / 2 * 3 * pitch;
#if defined(__AVX2__)
      static_assert(width % 8 == 0);
      for (uint32_t x = 0; x < width; x += 8, dst += 12) {
        // Eight luma samples in each row share four interleaved chroma pairs.
        const auto chroma = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(uv + x));
        const auto u = _mm256_sub_epi32(_mm256_cvtepu8_epi32(_mm_shuffle_epi8(chroma,
            _mm_setr_epi8(0,0,2,2,4,4,6,6, -1,-1,-1,-1,-1,-1,-1,-1))), _mm256_set1_epi32(128));
        const auto v = _mm256_sub_epi32(_mm256_cvtepu8_epi32(_mm_shuffle_epi8(chroma,
            _mm_setr_epi8(1,1,3,3,5,5,7,7, -1,-1,-1,-1,-1,-1,-1,-1))), _mm256_set1_epi32(128));
        const auto mul = [](__m256i a, int m) { return _mm256_mullo_epi32(a, _mm256_set1_epi32(m)); };
        const auto r = mul(v, 459), g = _mm256_add_epi32(mul(u, -55), mul(v, -136)), b = mul(u, 541);
        const auto line = [&](const uint8_t* src, uint64_t* to, bool repeat) {
          const auto y = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(src + x)));
          const auto a = _mm256_add_epi32(mul(y, 298), _mm256_set1_epi32(128 - 298 * 16));
          const auto channel = [=](__m256i c) { return _mm256_srai_epi32(_mm256_add_epi32(a, c), 8); };
          // Signed 32-bit intermediates, then saturate to unsigned bytes.
          const auto rg = _mm256_packs_epi32(channel(r), channel(g));
          const auto ba = _mm256_packs_epi32(channel(b), _mm256_set1_epi32(255));
          const auto rgba8 = _mm256_shuffle_epi8(_mm256_packus_epi16(rg, ba),
              _mm256_broadcastsi128_si256(_mm_setr_epi8(0,4,8,12, 1,5,9,13, 2,6,10,14, 3,7,11,15)));
          const auto put = [&](unsigned offset, __m256i indices) {
            const auto pixels = _mm256_and_si256(_mm256_permutevar8x32_epi32(rgba8, indices),
                                                  _mm256_set1_epi64x(0xffffffffu));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(to + offset), pixels);
            if (repeat) _mm256_storeu_si256(reinterpret_cast<__m256i*>(to + pitch + offset), pixels);
          };
          put(0, _mm256_setr_epi32(0,0,1,0,1,0,2,0));
          put(4, _mm256_setr_epi32(3,0,3,0,4,0,5,0));
          put(8, _mm256_setr_epi32(5,0,6,0,7,0,7,0));
        };
        line(y0, dst, false);
        line(y0 + width, dst + pitch, true);
      }
#else
      for (uint32_t x = 0; x < width; x += 2, dst += 3) {
        const int u = uv[x], v = uv[x+1];
        dst[0] = rgba(y0[x], u, v);
        dst[1] = dst[2] = rgba(y0[x+1], u, v);
        dst[pitch] = dst[2*pitch] = rgba(y0[x+width], u, v);
        dst[pitch+1] = dst[pitch+2] = dst[2*pitch+1] = dst[2*pitch+2] = rgba(y0[x+width+1], u, v);
      }
#endif
    }
  }
};
}  // namespace gfx
