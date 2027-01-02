// Private headless diagnostic. Include after the platform headers in vulkan_draw.cpp only.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <charconv>
#include <cstring>
#ifdef _WIN32
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#else
#include <openssl/evp.h>
#endif

namespace gfx::attachment_trace {
static FILE* out;
#ifdef _WIN32
static BCRYPT_ALG_HANDLE algorithm;
static bool open_digest() {
  return !algorithm && BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0;
}
static void close_digest() {
  if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
  algorithm = nullptr;
}
#else
static bool open_digest() { return EVP_sha256() != nullptr; }
static void close_digest() {}
#endif
static uint32_t event, draw, select_one;
static bool failed;

static bool number(const char* s, uint32_t& value) {
  if (!s || !*s) return false;
  const char* last = s + std::strlen(s);
  const auto parsed = std::from_chars(s, last, value);
  return parsed.ec == std::errc{} && parsed.ptr == last;
}
void begin(uint64_t frame) {
  static uint32_t chosen = 0;
  static const bool enabled = [] {
    const char* only = std::getenv("S4_PRIVATE_ATTACHMENT_EVENT");
    return number(std::getenv("S4_PRIVATE_ATTACHMENT_FRAME"), chosen) && chosen &&
           (!only || (number(only, select_one) && select_one));
  }();
  if (!enabled || frame != chosen) return;
  std::fputs("Private attachment readbacks enabled. Exclude this run from timings.\n", stderr);
  if (out || !open_digest() ||
      !(out = std::fopen("attachments.txt", "wbx"))) {
    std::fputs("Private attachment trace unavailable. Use a fresh working folder.\n", stderr);
    close_digest();
    return;
  }
  failed = std::fprintf(out, "ATTACHMENTS 1 %u %u\n", chosen, select_one) < 0;
  event = draw = 0;
}
static bool digest(const uint8_t* bytes, size_t pitch, uint32_t count, uint32_t rows, char (&hex)[65]) {
  if (!bytes || !count || !rows || count > pitch) return false;
  uint8_t hash[32]{};
#ifdef _WIN32
  BCRYPT_HASH_HANDLE h = nullptr;
  if (BCryptCreateHash(algorithm, &h, nullptr, 0, nullptr, 0, 0) < 0) return false;
  bool ok = true;
  for (uint32_t y = 0; y < rows && ok; ++y)
    ok = BCryptHashData(h, const_cast<uint8_t*>(bytes + size_t(y) * pitch), count, 0) >= 0;
  ok = ok && BCryptFinishHash(h, hash, sizeof hash, 0) >= 0;
  BCryptDestroyHash(h);
#else
  EVP_MD_CTX* h = EVP_MD_CTX_new();
  if (!h) return false;
  bool ok = EVP_DigestInit_ex(h, EVP_sha256(), nullptr) == 1;
  for (uint32_t y = 0; y < rows && ok; ++y)
    ok = EVP_DigestUpdate(h, bytes + size_t(y) * pitch, count) == 1;
  unsigned bytes_out = 0;
  ok = ok && EVP_DigestFinal_ex(h, hash, &bytes_out) == 1 && bytes_out == sizeof hash;
  EVP_MD_CTX_free(h);
#endif
  if (!ok) return false;
  constexpr char digit[] = "0123456789abcdef";
  for (unsigned i = 0; i < 32; ++i) { hex[i * 2] = digit[hash[i] >> 4]; hex[i * 2 + 1] = digit[hash[i] & 15]; }
  hex[64] = 0;
  return true;
}
void finish(uint64_t tv, uint64_t pad) {
  if (!out) return;
  if (!failed && event && draw && tv && pad && tv != pad && select_one <= event)
    failed = std::fprintf(out, "END %u %u %llu %llu\n", event, draw, (unsigned long long)tv,
                          (unsigned long long)pad) < 0;
  else failed = true;
  if (std::fclose(out) || failed) std::fputs("Attachment diagnostic incomplete. Discard this trace.\n", stderr);
  out = nullptr;
  close_digest();
}
} // namespace gfx::attachment_trace
