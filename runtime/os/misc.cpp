// zlib, the memory copier, and small system functions: settings, idle timer, microphone, video sizes.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// zlib: written for this project from RFC 1950 to 1952. The choices the format leaves open (matches, block sizes, the shape
// of Huffman trees, return codes, sizes asked of zalloc) follow zlib 1.2.5 to 1.3.1 by Jean-loup Gailly and Mark Adler, so
// the result is the same bytes. Everything a stream remembers is in the game's memory, without host addresses.
#include "os.h"
#include "legacy_parameters.h"
#include "video_trace.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>

namespace os {
#define OS(name) static void name(Context& c, uint8_t*)
static_assert(std::endian::native == std::endian::little, "zlib's state and its bit reader expect this");
constexpr uint32_t MISC = OS_AREA + 0x9A000;             // up to +0x6000: nothing else uses it
constexpr uint32_t CAPTURE_OFF = MISC, MESSAGES = MISC + 0x100, MESSAGE_STEP = 0x30;

// ---- checksums ----
static uint32_t adler(uint32_t sum, const uint8_t* p, size_t n) {
  uint32_t a = sum & 0xFFFF, b = sum >> 16;
  while (n) {
    size_t k = std::min<size_t>(n, 5552);                // as many as fit before the sums overflow
    n -= k;
    for (; k >= 8; k -= 8, p += 8) {
      b += a * 8 + p[0] * 8u + p[1] * 7u + p[2] * 6u + p[3] * 5u + p[4] * 4u + p[5] * 3u + p[6] * 2u + p[7];
      a += (uint32_t)p[0] + p[1] + p[2] + p[3] + p[4] + p[5] + p[6] + p[7];
    }
    while (k--) { a += *p++; b += a; }
    a %= 65521; b %= 65521;
  }
  return b << 16 | a;
}
static constexpr auto CRC = [] {
  std::array<std::array<uint32_t, 256>, 8> t{};
  for (uint32_t i = 0; i < 256; ++i) { uint32_t v = i; for (int k = 0; k < 8; ++k) v = v >> 1 ^ (v & 1 ? 0xEDB88320u : 0); t[0][i] = v; }
  for (size_t k = 1; k < 8; ++k) for (uint32_t i = 0; i < 256; ++i) t[k][i] = t[k - 1][i] >> 8 ^ t[0][t[k - 1][i] & 255];
  return t;
}();
static uint32_t crc(uint32_t sum, const uint8_t* p, size_t n) {
  sum = ~sum;
  for (; n >= 8; n -= 8, p += 8) {
    uint32_t a, b; std::memcpy(&a, p, 4); std::memcpy(&b, p + 4, 4); a ^= sum;
    sum = CRC[7][a & 255] ^ CRC[6][a >> 8 & 255] ^ CRC[5][a >> 16 & 255] ^ CRC[4][a >> 24] ^ CRC[3][b & 255] ^ CRC[2][b >> 8 & 255] ^ CRC[1][b >> 16 & 255] ^ CRC[0][b >> 24];
  }
  while (n--) sum = sum >> 8 ^ CRC[0][(sum ^ *p++) & 255];
  return ~sum;
}
static const uint8_t* bytes(Context& c, uint32_t at, uint32_t n) { const uint8_t* p = ppc::span(at, n, false); if (!p) ppc::fatal(c, "zlib reads outside memory", at); return p; }
OS(adler32) { const uint32_t p = arg(c, 1), n = arg(c, 2); ret(c, p ? adler(arg(c, 0), bytes(c, p, n), n) : 1); }
OS(crc32) { const uint32_t p = arg(c, 1), n = arg(c, 2); ret(c, p ? crc(arg(c, 0), bytes(c, p, n), n) : 0); }

// ---- the console's z_stream: 14 words ----
enum : uint32_t { NEXT_IN = 0, AVAIL_IN = 4, TOTAL_IN = 8, NEXT_OUT = 12, AVAIL_OUT = 16, TOTAL_OUT = 20, MSG = 24, STATE = 28, ZALLOC = 32, ZFREE = 36, OPAQUE = 40, DATA_TYPE = 44, ADLER = 48, STREAM_SIZE = 56 };
enum : int { Z_OK = 0, Z_STREAM_END = 1, Z_NEED_DICT = 2, Z_STREAM_ERROR = -2, Z_DATA_ERROR = -3, Z_MEM_ERROR = -4, Z_BUF_ERROR = -5, Z_VERSION_ERROR = -6 };
enum : int { NO_FLUSH = 0, PARTIAL_FLUSH = 1, SYNC_FLUSH = 2, FULL_FLUSH = 3, FINISH = 4, BLOCK = 5, TREES = 6 };

// Without functions of its own the stream uses the game's default heap. zlib would write their addresses into the
// stream; it stays 0 here, because the number native() gives depends on what ran before.
static uint32_t z_alloc(Context& c, uint32_t z, uint32_t items, uint32_t size) {
  if (const uint32_t f = rd32(z + ZALLOC)) return call_guest(c, f, rd32(z + OPAQUE), items, size);
  const uint32_t v = variable("MEMAllocFromDefaultHeap");
  if (const uint32_t f = v ? rd32(v) : 0) return call_guest(c, f, items * size);
  return heap_alloc(c, rd32(BASE_HEAPS + 4), items * size, 0x40);
}
static void z_free(Context& c, uint32_t z, uint32_t block) {
  if (!block) return;
  if (const uint32_t f = rd32(z + ZFREE)) { call_guest(c, f, rd32(z + OPAQUE), block); return; }
  const uint32_t v = variable("MEMFreeToDefaultHeap");
  if (const uint32_t f = v ? rd32(v) : 0) call_guest(c, f, block);
  else heap_free(c, rd32(BASE_HEAPS + 4), block);
}
static void say(uint32_t z, int number, const char* text) {   // stream->msg. Each text has its own place, always the same
  const uint32_t at = MESSAGES + (uint32_t)number * MESSAGE_STEP; Context none{};
  uint32_t i = 0; do ppc::st8(none, ppc::g_memory, at + i, (uint8_t)text[i]); while (text[i++]);
  wr32(z + MSG, at);
}
// One of our structures in the game's memory. Only valid until the next wait or call of the game
template <typename T> static T* part(Context& c, uint32_t at, uint32_t count = 1) {
  uint8_t* p = at % alignof(T) ? nullptr : ppc::span(at, count * (uint32_t)sizeof(T), true);
  if (!p) ppc::fatal(c, "zlib's memory is damaged", at);
  return reinterpret_cast<T*>(p);
}
static uint32_t reach(uint32_t at, uint32_t n) {         // how many of these bytes exist: games may pass a size with no meaning
  if (ppc::span(at, n, false)) return n;
  uint32_t lo = 0, hi = n;
  // Upper midpoint without overflowing when a caller passes UINT32_MAX.
  while (lo < hi) { const uint32_t mid = hi - (hi - lo) / 2; if (ppc::span(at, mid, false)) lo = mid; else hi = mid - 1; }
  return lo;
}
static bool wrong_version(uint32_t text, uint32_t size) { Context none{}; return !text || ppc::ld8(none, ppc::g_memory, text) != '1' || size != STREAM_SIZE; }

constexpr uint16_t LENGTH_BASE[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t LENGTH_EXTRA[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t DISTANCE_BASE[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t DISTANCE_EXTRA[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
constexpr uint8_t LENGTH_ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
static uint32_t reversed(uint32_t v, uint32_t n) { uint32_t r = 0; while (n--) { r = r << 1 | (v & 1); v >>= 1; } return r; }

// ---- inflate ----
enum Mode : uint32_t { HEAD, GZ_FLAGS, GZ_FIXED, GZ_EXTRA_SIZE, GZ_EXTRA, GZ_NAME, GZ_COMMENT, GZ_CHECK, DICT_ID, DICT, TYPE, TYPE_NOW, STORED, COPY_FIRST, COPY, TABLE, CODE_LENGTHS, LENGTHS,
  LEN_FIRST, LEN, LEN_EXTRA, DIST, DIST_EXTRA, MATCH, LITERAL, CHECK, TOTAL, DONE, BAD, NO_MEMORY };
constexpr uint32_t INFLATE_MARK = 0x496E666C, LIT_BITS = 10, DIST_BITS = 8;
struct Inflate {
  uint32_t mark, mode, last, wrap, gzip, flags, check, total;       // wrap: 1 zlib, 2 gzip, 3 either, 0 bare
  uint32_t window_bits, window_size, window_have, window_next, window;
  uint32_t hold, bits;                                              // bits read and not used yet, the next one lowest
  uint32_t value, extra, distance, codes, dists, code_lengths, have;
  uint32_t lit[1 << LIT_BITS], dist[1 << DIST_BITS];                // by the next bits. 0: a longer code, or none
  uint16_t lit_count[16], dist_count[16], lit_sorted[288], dist_sorted[32];   // [0] counts all codes
  uint8_t lengths[320];
};
constexpr uint32_t INFLATE_SIZE = 7116;                  // what zlib 1.2.5 asks for on a 32-bit machine: a game's zalloc may count on it
static_assert(sizeof(Inflate) <= INFLATE_SIZE);
// What a code means: its length in bits 0-4, kind, extra bits to read in 12-15, value from 16
enum : uint32_t { K_LITERAL = 0x100, K_END = 0x200, K_BAD = 0x400 };
enum Codes { LENGTH_CODES, LITERAL_CODES, DISTANCE_CODES };
static uint32_t meaning(Codes kind, uint32_t s) {
  if (kind == LENGTH_CODES) return s << 16;
  if (kind == DISTANCE_CODES) return s < 30 ? (uint32_t)DISTANCE_BASE[s] << 16 | (uint32_t)DISTANCE_EXTRA[s] << 12 : K_BAD;
  return s < 256 ? s << 16 | K_LITERAL : s == 256 ? K_END : s < 286 ? (uint32_t)LENGTH_BASE[s - 257] << 16 | (uint32_t)LENGTH_EXTRA[s - 257] << 12 : K_BAD;
}
static bool build(Codes kind, const uint8_t* lengths, uint32_t n, uint32_t* table, uint32_t table_bits, uint16_t* count, uint16_t* sorted) {
  std::memset(count, 0, 32); std::memset(table, 0, sizeof *table << table_bits);
  for (uint32_t s = 0; s < n; ++s) ++count[lengths[s]];
  const uint32_t all = n - count[0];
  int room = 1; uint16_t at[16] = {}; uint32_t longest = 0;
  for (uint32_t k = 1; k < 16; ++k) { room = room * 2 - count[k]; if (room < 0) return false; if (k < 15) at[k + 1] = (uint16_t)(at[k] + count[k]); if (count[k]) longest = k; }
  if (all ? room && (kind == LENGTH_CODES || longest != 1) : kind == LENGTH_CODES) return false;    // one code of one bit may stand alone
  for (uint32_t s = 0; s < n; ++s) if (lengths[s]) sorted[at[lengths[s]]++] = (uint16_t)s;
  uint32_t code = 0, i = 0;
  for (uint32_t k = 1; k <= table_bits; ++k, code <<= 1) for (uint32_t j = 0; j < count[k]; ++j, ++code) {
    const uint32_t v = meaning(kind, sorted[i++]) | k;
    for (uint32_t p = reversed(code, k); p < 1u << table_bits; p += 1u << k) table[p] = v;
  }
  count[0] = (uint16_t)all;
  return true;
}
// The next code, or 0 if `bits` bits are not enough to know it
static uint32_t find(Codes kind, const uint32_t* table, uint32_t table_bits, const uint16_t* count, const uint16_t* sorted, uint64_t hold, uint32_t bits) {
  if (const uint32_t v = table[hold & ((1u << table_bits) - 1)]) return (v & 31) <= bits ? v : 0;
  uint32_t code = 0, first = 0, index = 0;
  for (uint32_t k = 1; k < 16; ++k) {
    if (k > bits) return 0;
    code = code << 1 | (uint32_t)(hold >> (k - 1) & 1);
    if (code - first < count[k]) return meaning(kind, sorted[index + code - first]) | k;
    index += count[k]; first = (first + count[k]) << 1;
    if (index >= count[0]) return K_BAD | k;
  }
  return K_BAD | 15;
}
static uint32_t find_literal(const Inflate& s, uint64_t hold, uint32_t bits) { return find(LITERAL_CODES, s.lit, LIT_BITS, s.lit_count, s.lit_sorted, hold, bits); }
static uint32_t find_distance(const Inflate& s, uint64_t hold, uint32_t bits) { return find(DISTANCE_CODES, s.dist, DIST_BITS, s.dist_count, s.dist_sorted, hold, bits); }
static void fixed_codes(Inflate& s) {
  uint8_t n[288]; for (int i = 0; i < 288; ++i) n[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
  build(LITERAL_CODES, n, 288, s.lit, LIT_BITS, s.lit_count, s.lit_sorted);
  std::memset(n, 5, 32); build(DISTANCE_CODES, n, 32, s.dist, DIST_BITS, s.dist_count, s.dist_sorted);
}
static void repeat(uint8_t* to, uint32_t back, uint32_t n) {   // the two may overlap: earlier bytes first. Never writes past n
  const uint8_t* from = to - back;
  if (back >= 8 && n >= 8) {
    uint8_t* const last = to + n - 8;
    for (; to < last; to += 8, from += 8) std::memcpy(to, from, 8);
    std::memcpy(last, last - back, 8);
  } else if (back == 1) std::memset(to, *from, n);
  else while (n--) *to++ = *from++;
}
struct Flow {                                            // one call's input and output, and the older output
  const uint8_t *in, *in_end; uint8_t *first, *out, *out_end; const uint8_t* window;
  uint64_t hold; uint32_t bits;
  bool need(uint32_t n) { while (bits < n) { if (in == in_end) return false; hold |= (uint64_t)*in++ << bits; bits += 8; } return true; }
  bool more() { if (in == in_end) return false; hold |= (uint64_t)*in++ << bits; bits += 8; return true; }
  uint32_t take(uint32_t n) { const uint32_t v = (uint32_t)(hold & ((1ull << n) - 1)); hold >>= n; bits -= n; return v; }
  void clear() { hold = 0; bits = 0; }
};
// Up to n bytes from `back` bytes ago. 0: it never came
static uint32_t copy_back(const Inflate& s, Flow& f, uint32_t back, uint32_t n) {
  const uint64_t made = (uint64_t)(f.out - f.first);
  if (back <= made) repeat(f.out, back, n);
  else {
    const uint32_t older = back - (uint32_t)made;
    if (older > s.window_have) return 0;
    const uint32_t from = s.window_next >= older ? s.window_next - older : s.window_size - (older - s.window_next);
    n = std::min({n, older, s.window_size - from});
    std::memcpy(f.out, f.window + from, n);
  }
  f.out += n;
  return n;
}
struct Trouble { int number; const char* text; };
constexpr Trouble TOO_FAR = {13, "invalid distance too far back"}, BAD_LITERAL = {11, "invalid literal/length code"}, BAD_DISTANCE = {12, "invalid distance code"};

// Whole codes at a time while there is plenty of input and room. Ends between two codes
static const Trouble* fast(Inflate& s, Flow& f) {
  const Trouble* wrong = nullptr;
  while (f.in_end - f.in >= 8 && f.out_end - f.out >= 260) {
    uint64_t next; std::memcpy(&next, f.in, 8);
    f.hold |= next << f.bits; f.in += (63 - f.bits) >> 3; f.bits |= 56;                 // 56 to 63 bits now
    uint32_t v = s.lit[f.hold & ((1 << LIT_BITS) - 1)];
    if (v & K_LITERAL) {                                 // up to three short ones without reading more
      f.take(v & 31); *f.out++ = (uint8_t)(v >> 16);
      v = s.lit[f.hold & ((1 << LIT_BITS) - 1)]; if (!(v & K_LITERAL)) continue;
      f.take(v & 31); *f.out++ = (uint8_t)(v >> 16);
      v = s.lit[f.hold & ((1 << LIT_BITS) - 1)]; if (!(v & K_LITERAL)) continue;
      f.take(v & 31); *f.out++ = (uint8_t)(v >> 16);
      continue;
    }
    if (!v) v = find_literal(s, f.hold, f.bits);
    f.take(v & 31);
    if (v & K_LITERAL) { *f.out++ = (uint8_t)(v >> 16); continue; }
    if (v & K_END) { s.mode = TYPE; break; }
    if (v & K_BAD) { wrong = &BAD_LITERAL; break; }
    uint32_t n = (v >> 16) + f.take(v >> 12 & 15);
    v = s.dist[f.hold & ((1 << DIST_BITS) - 1)]; if (!v) v = find_distance(s, f.hold, f.bits);
    f.take(v & 31);
    if (v & K_BAD) { wrong = &BAD_DISTANCE; break; }
    const uint32_t back = (v >> 16) + f.take(v >> 12 & 15);
    while (n) { const uint32_t k = copy_back(s, f, back, n); if (!k) { wrong = &TOO_FAR; break; } n -= k; }
    if (wrong) break;
  }
  f.in -= f.bits >> 3; f.bits &= 7; f.hold &= (1u << f.bits) - 1;                        // give back whole bytes
  return wrong;
}
static uint32_t checksum(const Inflate& s, uint32_t sum, const uint8_t* p, size_t n) { return s.gzip ? crc(sum, p, n) : adler(sum, p, n); }

static int run(Inflate& s, Flow& f, int flush, Trouble& trouble) {
  uint8_t* counted = f.first;                            // output already in the check value
  const auto count = [&] { s.total += (uint32_t)(f.out - counted); if (s.wrap) s.check = checksum(s, s.check, counted, (size_t)(f.out - counted)); counted = f.out; };
  const auto bad = [&](const Trouble& t) { trouble = t; s.mode = BAD; };
  const auto header_byte = [&](uint32_t v) { if (s.flags & 0x200) { const uint8_t b = (uint8_t)v; s.check = crc(s.check, &b, 1); } };
  int result = Z_OK;
  for (bool go = true; go;) switch (s.mode) {
    case HEAD: {
      if (!s.wrap) { s.mode = TYPE_NOW; break; }
      if (!f.need(16)) { go = false; break; }
      const uint32_t h = (uint32_t)f.hold;
      if (s.wrap & 2 && h == 0x8B1F) { s.gzip = 1; s.check = 0; s.flags = 0x200; header_byte(0x1F); header_byte(0x8B); if (!s.window_bits) s.window_bits = 15; f.clear(); s.mode = GZ_FLAGS; break; }
      if (!(s.wrap & 1) || ((h & 255) << 8 | h >> 8) % 31) { bad({0, "incorrect header check"}); break; }
      if ((h & 15) != 8) { bad({1, "unknown compression method"}); break; }
      const uint32_t n = (h >> 4 & 15) + 8;
      if (!s.window_bits) s.window_bits = n;
      if (n > 15 || n > s.window_bits) { bad({2, "invalid window size"}); break; }
      s.gzip = 0; s.check = 1; s.mode = h & 0x2000 ? DICT_ID : TYPE; f.clear();
      break;
    }
    case GZ_FLAGS: {
      if (!f.need(16)) { go = false; break; }
      const uint32_t h = f.take(16);
      if ((h & 255) != 8) { bad({1, "unknown compression method"}); break; }
      if (h & 0xE000) { bad({3, "unknown header flags set"}); break; }
      s.flags = h; header_byte(h); header_byte(h >> 8); s.value = 6; s.mode = GZ_FIXED;
      break;
    }
    case GZ_FIXED: case GZ_EXTRA:                        // the time and system, or bytes nobody asked for
      while (s.value && f.in != f.in_end) { header_byte(*f.in++); --s.value; }
      if (s.value) go = false; else s.mode = s.mode == GZ_FIXED ? GZ_EXTRA_SIZE : GZ_NAME;
      break;
    case GZ_EXTRA_SIZE:
      if (s.flags & 0x400) { if (!f.need(16)) { go = false; break; } s.value = f.take(16); header_byte(s.value); header_byte(s.value >> 8); }
      s.mode = GZ_EXTRA;
      break;
    case GZ_NAME: case GZ_COMMENT:
      if (s.flags & (s.mode == GZ_NAME ? 0x800 : 0x1000)) {
        uint32_t v = 1;
        while (v && f.in != f.in_end) header_byte(v = *f.in++);
        if (v) { go = false; break; }
      }
      s.mode = s.mode == GZ_NAME ? GZ_COMMENT : GZ_CHECK;
      break;
    case GZ_CHECK:
      if (s.flags & 0x200) { if (!f.need(16)) { go = false; break; } if (f.hold != (s.check & 0xFFFF)) { bad({4, "header crc mismatch"}); break; } f.clear(); }
      s.check = 0; s.mode = TYPE;
      break;
    case DICT_ID: if (!f.need(32)) { go = false; break; } s.check = __builtin_bswap32((uint32_t)f.hold); f.clear(); s.mode = DICT; break;
    case DICT: result = Z_NEED_DICT; go = false; break;  // the game has no inflateSetDictionary, so it stays here
    case TYPE: if (flush == BLOCK || flush == TREES || (!s.last && !f.need(3))) { go = false; break; } s.mode = TYPE_NOW; break;
    case TYPE_NOW: {
      if (s.last) { f.take(f.bits & 7); s.mode = CHECK; break; }
      if (!f.need(3)) { go = false; break; }
      s.last = f.take(1);
      const uint32_t kind = f.take(2);
      if (kind == 1) { fixed_codes(s); s.mode = LEN_FIRST; if (flush == TREES) go = false; }
      else if (kind == 3) bad({5, "invalid block type"});
      else s.mode = kind ? TABLE : STORED;
      break;
    }
    case STORED:
      f.take(f.bits & 7);
      if (!f.need(32)) { go = false; break; }
      if ((f.hold & 0xFFFF) != ((f.hold >> 16 & 0xFFFF) ^ 0xFFFF)) { bad({6, "invalid stored block lengths"}); break; }
      s.value = (uint32_t)f.hold & 0xFFFF; f.clear(); s.mode = COPY_FIRST; if (flush == TREES) go = false;
      break;
    case COPY_FIRST: s.mode = COPY; break;
    case COPY: {
      if (!s.value) { s.mode = TYPE; break; }
      const uint32_t n = (uint32_t)std::min<uint64_t>({s.value, (uint64_t)(f.in_end - f.in), (uint64_t)(f.out_end - f.out)});
      if (!n) { go = false; break; }
      std::memmove(f.out, f.in, n); f.in += n; f.out += n; s.value -= n;
      break;
    }
    case TABLE:
      if (!f.need(14)) { go = false; break; }
      s.codes = f.take(5) + 257; s.dists = f.take(5) + 1; s.code_lengths = f.take(4) + 4; s.have = 0;
      if (s.codes > 286 || s.dists > 30) { bad({7, "too many length or distance symbols"}); break; }
      s.mode = CODE_LENGTHS;
      break;
    case CODE_LENGTHS:
      while (s.have < s.code_lengths && f.need(3)) s.lengths[LENGTH_ORDER[s.have++]] = (uint8_t)f.take(3);
      if (s.have < s.code_lengths) { go = false; break; }
      while (s.have < 19) s.lengths[LENGTH_ORDER[s.have++]] = 0;
      if (!build(LENGTH_CODES, s.lengths, 19, s.lit, 7, s.lit_count, s.lit_sorted)) { bad({8, "invalid code lengths set"}); break; }
      s.have = 0; s.mode = LENGTHS;
      break;
    case LENGTHS: {
      if (s.have >= s.codes + s.dists) {
        if (!s.lengths[256]) bad({10, "invalid code -- missing end-of-block"});
        else if (!build(LITERAL_CODES, s.lengths, s.codes, s.lit, LIT_BITS, s.lit_count, s.lit_sorted)) bad({14, "invalid literal/lengths set"});
        else if (!build(DISTANCE_CODES, s.lengths + s.codes, s.dists, s.dist, DIST_BITS, s.dist_count, s.dist_sorted)) bad({15, "invalid distances set"});
        else { s.mode = LEN_FIRST; if (flush == TREES) go = false; }
        break;
      }
      const uint32_t v = find(LENGTH_CODES, s.lit, 7, s.lit_count, s.lit_sorted, f.hold, f.bits), k = v & 31, what = v >> 16;
      if (!v) { go = f.more(); break; }
      if (what < 16) { f.take(k); s.lengths[s.have++] = (uint8_t)what; break; }
      const uint32_t more = what == 16 ? 2 : what == 17 ? 3 : 7;
      if (!f.need(k + more)) { go = false; break; }
      f.take(k);
      const uint32_t times = f.take(more) + (what == 18 ? 11 : 3);
      if ((what == 16 && !s.have) || s.have + times > s.codes + s.dists) { bad({9, "invalid bit length repeat"}); break; }
      std::memset(s.lengths + s.have, what == 16 ? s.lengths[s.have - 1] : 0, times); s.have += times;
      break;
    }
    case LEN_FIRST: s.mode = LEN; break;
    case LEN: {
      if (f.in_end - f.in >= 8 && f.out_end - f.out >= 260) { if (const Trouble* t = fast(s, f)) bad(*t); break; }
      const uint32_t v = find_literal(s, f.hold, f.bits);
      if (!v) { go = f.more(); break; }
      f.take(v & 31); s.value = v >> 16; s.extra = v >> 12 & 15;
      if (v & K_BAD) bad(BAD_LITERAL); else s.mode = v & K_LITERAL ? LITERAL : v & K_END ? TYPE : LEN_EXTRA;
      break;
    }
    case LEN_EXTRA: if (!f.need(s.extra)) { go = false; break; } s.value += f.take(s.extra); s.mode = DIST; break;
    case DIST: {
      const uint32_t v = find_distance(s, f.hold, f.bits);
      if (!v) { go = f.more(); break; }
      f.take(v & 31); s.distance = v >> 16; s.extra = v >> 12 & 15;
      if (v & K_BAD) bad(BAD_DISTANCE); else s.mode = DIST_EXTRA;
      break;
    }
    case DIST_EXTRA: if (!f.need(s.extra)) { go = false; break; } s.distance += f.take(s.extra); s.mode = MATCH; break;
    case MATCH: {
      if (f.out == f.out_end) { go = false; break; }
      const uint32_t n = copy_back(s, f, s.distance, (uint32_t)std::min<uint64_t>(s.value, (uint64_t)(f.out_end - f.out)));
      if (!n) { bad(TOO_FAR); break; }
      if (!(s.value -= n)) s.mode = LEN;
      break;
    }
    case LITERAL: if (f.out == f.out_end) { go = false; break; } *f.out++ = (uint8_t)s.value; s.mode = LEN; break;
    case CHECK:
      if (s.wrap) {
        if (!f.need(32)) { go = false; break; }
        count();
        if ((s.gzip ? (uint32_t)f.hold : __builtin_bswap32((uint32_t)f.hold)) != s.check) { bad({16, "incorrect data check"}); break; }
        f.clear();
      }
      s.mode = TOTAL;
      break;
    case TOTAL:
      if (s.wrap && s.gzip) { if (!f.need(32)) { go = false; break; } if ((uint32_t)f.hold != s.total) { bad({17, "incorrect length check"}); break; } f.clear(); }
      s.mode = DONE;
      break;
    case DONE: result = Z_STREAM_END; go = false; break;
    case BAD: result = Z_DATA_ERROR; go = false; break;
    default: return Z_STREAM_ERROR;
  }
  count();
  return result;
}
static void remember(Inflate& s, const uint8_t* end, uint32_t n) {   // the last output, for matches in later calls
  uint8_t* const w = ppc::span(s.window, s.window_size, true);
  if (n >= s.window_size) { std::memcpy(w, end - s.window_size, s.window_size); s.window_next = 0; s.window_have = s.window_size; return; }
  const uint32_t k = std::min(n, s.window_size - s.window_next);
  std::memcpy(w + s.window_next, end - n, k); std::memcpy(w, end - n + k, n - k);
  s.window_next = (s.window_next + n) % s.window_size; s.window_have = std::min(s.window_have + n, s.window_size);
}
static Inflate* inflate_state(Context& c, uint32_t z) {
  const uint32_t at = z ? rd32(z + STATE) : 0;
  if (!at) return nullptr;
  Inflate* s = part<Inflate>(c, at);
  return s->mark == INFLATE_MARK ? s : nullptr;
}
static void reset(uint32_t z, Inflate& s) {
  s.mode = HEAD; s.last = s.gzip = s.flags = s.total = s.hold = s.bits = s.window_size = s.window_have = s.window_next = 0; s.check = 1;
  wr32(z + TOTAL_IN, 0); wr32(z + TOTAL_OUT, 0); wr32(z + MSG, 0); wr32(z + ADLER, 1);
}
static int inflate_start(Context& c, uint32_t z, int window, uint32_t version, uint32_t size) {
  if (wrong_version(version, size)) return Z_VERSION_ERROR;
  if (!z) return Z_STREAM_ERROR;
  wr32(z + MSG, 0);
  const uint32_t wrap = window < 0 ? 0 : (uint32_t)(window >> 4) + 1, bits = window < 0 ? 0u - (uint32_t)window : window < 48 ? (uint32_t)window & 15 : (uint32_t)window;
  const uint32_t at = z_alloc(c, z, 1, INFLATE_SIZE);
  if (!at) return Z_MEM_ERROR;
  if (bits && (bits < 8 || bits > 15)) { z_free(c, z, at); wr32(z + STATE, 0); return Z_STREAM_ERROR; }
  Inflate& s = *part<Inflate>(c, at);
  std::memset(&s, 0, sizeof s);
  s.mark = INFLATE_MARK; s.wrap = wrap; s.window_bits = bits; wr32(z + STATE, at); reset(z, s);
  return Z_OK;
}
OS(inflateInit_) { const uint32_t z = arg(c, 0), v = arg(c, 1), n = arg(c, 2); ret(c, (uint32_t)inflate_start(c, z, 15, v, n)); }
OS(inflateInit2_) { const uint32_t z = arg(c, 0), w = arg(c, 1), v = arg(c, 2), n = arg(c, 3); ret(c, (uint32_t)inflate_start(c, z, (int)w, v, n)); }
OS(inflateReset) { const uint32_t z = arg(c, 0); Inflate* s = inflate_state(c, z); if (s) reset(z, *s); ret(c, (uint32_t)(s ? Z_OK : Z_STREAM_ERROR)); }
OS(inflateEnd) {
  const uint32_t z = arg(c, 0); Inflate* s = inflate_state(c, z);
  if (!s) { ret(c, (uint32_t)Z_STREAM_ERROR); return; }
  const uint32_t window = s->window, at = rd32(z + STATE); s->mark = 0;
  z_free(c, z, window); z_free(c, z, at); wr32(z + STATE, 0); ret(c, Z_OK);
}
OS(inflate) {
  const uint32_t z = arg(c, 0); const int flush = (int)arg(c, 1); Inflate* s = inflate_state(c, z);
  const uint32_t in = z ? rd32(z + NEXT_IN) : 0, in_size = z ? rd32(z + AVAIL_IN) : 0, out = z ? rd32(z + NEXT_OUT) : 0, out_size = z ? rd32(z + AVAIL_OUT) : 0;
  if (!s || !out || (!in && in_size)) { ret(c, (uint32_t)Z_STREAM_ERROR); return; }
  if (s->mode == NO_MEMORY) { ret(c, (uint32_t)Z_MEM_ERROR); return; }
  if (s->mode == TYPE) s->mode = TYPE_NOW;
  const uint32_t have = reach(in, in_size), room = reach(out, out_size);
  Flow f{}; f.in = ppc::span(in, have, false); f.in_end = f.in + have; f.first = f.out = ppc::span(out, room, false); f.out_end = f.out + room; f.hold = s->hold; f.bits = s->bits;
  if (s->window_size) f.window = part<uint8_t>(c, s->window, s->window_size);
  Trouble trouble{-1, nullptr};
  int r = run(*s, f, flush, trouble);
  if ((f.in == f.in_end && have < in_size) || (f.out == f.out_end && room < out_size)) ppc::fatal(c, "inflate reaches the end of memory", z);
  const uint32_t used = have - (uint32_t)(f.in_end - f.in), made = (uint32_t)(f.out - f.first);
  if (made) ppc::span(out, made, true);                  // marks only what was written: the room given may be far larger
  s->hold = (uint32_t)f.hold; s->bits = f.bits;
  wr32(z + NEXT_IN, in + used); wr32(z + AVAIL_IN, in_size - used); wr32(z + TOTAL_IN, rd32(z + TOTAL_IN) + (r == Z_NEED_DICT ? 0 : used));      // zlib does not count them then
  wr32(z + NEXT_OUT, out + made); wr32(z + AVAIL_OUT, out_size - made); wr32(z + TOTAL_OUT, rd32(z + TOTAL_OUT) + made);
  if (s->wrap && (made || (s->mode >= DICT_ID && s->mode < BAD))) wr32(z + ADLER, s->check);
  wr32(z + DATA_TYPE, s->bits + (s->last ? 64 : 0) + (s->mode == TYPE ? 128 : 0) + (s->mode == LEN_FIRST || s->mode == COPY_FIRST ? 256 : 0));
  if (trouble.text) say(z, trouble.number, trouble.text);
  if (s->window_size || (s->mode < CHECK && made)) {
    if (!s->window) {                                    // only streams that need a second call ask for this memory
      const uint32_t w = z_alloc(c, z, 1u << s->window_bits, 1);
      s = part<Inflate>(c, rd32(z + STATE));             // the game ran: a save may have been made
      if (!w) { s->mode = NO_MEMORY; ret(c, (uint32_t)Z_MEM_ERROR); return; }
      s->window = w;
    }
    if (!s->window_size) { s->window_size = 1u << s->window_bits; s->window_next = s->window_have = 0; part<uint8_t>(c, s->window, s->window_size); }
    remember(*s, f.out, made);
  }
  // Apply the optional title rule only after the decoder has finished
  // verifying the original stream and recording its original dictionary.
  // The output span has already been marked dirty above.
  if (r == Z_STREAM_END && (auto_landing::enabled || legacy_dash::enabled) &&
      rd32(z+TOTAL_OUT) == auto_landing::size) {
    const bool applied = legacy_parameters::apply(f.first, made, rd32(z+TOTAL_OUT), s->check, crc);
    if (os::print) {
      const char* message = applied ? "Legacy fighter parameters applied\n"
                                    : "Legacy size match only, unrecognized table left unchanged\n";
      os::print(message, std::strlen(message));
    }
  }
  if (((!used && !made) || flush == FINISH) && r == Z_OK) r = Z_BUF_ERROR;
  ret(c, (uint32_t)r);
}

// ---- deflate ----
constexpr uint32_t DEFLATE_MARK = 0x4465666C, SHORTEST = 3, LONGEST = 258, MARGIN = LONGEST + SHORTEST + 1, LIT_CODES = 286, DIST_CODES = 30;
enum : uint32_t { STARTING = 42, BUSY = 113, FINISHED = 666 };
enum : uint32_t { DEFAULT_STRATEGY, FILTERED, HUFFMAN_ONLY, RLE, FIXED };
struct Deflate {
  uint32_t mark, status, wrap, level, strategy; int32_t last_flush; uint32_t trailer_done;   // wrap: 0 bare, 1 zlib, 2 gzip
  uint32_t buffer, pending, room, symbols;                            // compressed bytes that wait; from +room on, 3 bytes for each symbol of the block
  uint32_t window_size, hash_bits, window, prev, head;                // positions of earlier strings, by hash and then one after another
  uint32_t at, match_at, ahead, best_before, match, waiting, not_hashed; int32_t block_at;
  uint32_t good, lazy, nice, chain, hold, bits;
  uint16_t lit_uses[LIT_CODES], dist_uses[DIST_CODES];
};
constexpr uint32_t DEFLATE_SIZE = 5828;                  // as for INFLATE_SIZE. The other blocks have zlib's sizes too
static_assert(sizeof(Deflate) <= DEFLATE_SIZE);
struct Effort { uint16_t good, lazy, nice, chain; };     // zlib's table: how hard each level looks for matches
constexpr Effort EFFORT[10] = {{0, 0, 0, 0}, {4, 4, 8, 4}, {4, 5, 16, 8}, {4, 6, 32, 32}, {4, 4, 16, 16}, {8, 16, 32, 32}, {8, 16, 128, 128}, {8, 32, 128, 256}, {32, 128, 258, 1024}, {32, 258, 258, 4096}};
static constexpr auto LENGTH_CODE = [] { std::array<uint8_t, 256> t{}; for (uint32_t k = 0; k < 29; ++k) for (uint32_t n = LENGTH_BASE[k]; n < LENGTH_BASE[k] + (1u << LENGTH_EXTRA[k]) && n <= LONGEST; ++n) t[n - 3] = (uint8_t)k; return t; }();
static uint32_t distance_code(uint32_t back) { const uint32_t d = back - 1; if (d < 4) return d; const uint32_t n = (uint32_t)std::bit_width(d) - 1; return n * 2 + (d >> (n - 1) & 1); }

struct Tree { uint8_t bits[288]; uint16_t code[288]; int last; };
static void number(Tree& t, int n) {                     // codes from their lengths, lowest bit first in the stream
  uint32_t count[16] = {}, next[16] = {};
  for (int i = 0; i < n; ++i) ++count[t.bits[i]];
  count[0] = 0;
  for (int k = 1; k < 16; ++k) next[k] = (next[k - 1] + count[k - 1]) << 1;
  for (int i = 0; i < n; ++i) t.code[i] = t.bits[i] ? (uint16_t)reversed(next[t.bits[i]]++, t.bits[i]) : 0;
}
// Huffman lengths no longer than `limit`. Ties and overlong codes are settled as zlib does. Returns the bits all uses take
static uint32_t grow(const uint16_t* uses, int n, int limit, Tree& t) {
  uint32_t weight[2 * 288]; uint8_t depth[2 * 288] = {}; int parent[2 * 288] = {}, heap[2 * 288 + 1], size = 0, order[2 * 288], placed = 0;
  t.last = -1; std::memset(t.bits, 0, sizeof t.bits);
  for (int i = 0; i < n; ++i) if (uses[i]) { heap[++size] = t.last = i; weight[i] = uses[i]; }
  while (size < 2) { const int i = t.last < 2 ? ++t.last : 0; heap[++size] = i; weight[i] = 1; }      // the format wants two codes
  const auto before = [&](int a, int b) { return weight[a] < weight[b] || (weight[a] == weight[b] && depth[a] <= depth[b]); };
  const auto sink = [&](int k) {
    const int v = heap[k];
    for (int j = k * 2; j <= size; j *= 2) { if (j < size && before(heap[j + 1], heap[j])) ++j; if (before(v, heap[j])) break; heap[k] = heap[j]; k = j; }
    heap[k] = v;
  };
  for (int k = size / 2; k; --k) sink(k);
  int node = n;
  do {
    const int a = heap[1]; heap[1] = heap[size--]; sink(1);
    const int b = heap[1];
    order[placed++] = a; order[placed++] = b;            // rarest first
    weight[node] = weight[a] + weight[b]; depth[node] = (uint8_t)(std::max(depth[a], depth[b]) + 1); parent[a] = parent[b] = node;
    heap[1] = node++; sink(1);
  } while (size >= 2);
  int bits[2 * 288], count[16] = {}, over = 0;
  bits[heap[1]] = 0;
  for (int k = placed; k--;) {
    const int i = order[k]; bits[i] = bits[parent[i]] + 1;
    if (bits[i] > limit) { bits[i] = limit; ++over; }
    if (i < n) ++count[bits[i]];
  }
  const bool cut = over > 0;
  for (; over > 0; over -= 2) { int k = limit - 1; while (!count[k]) --k; --count[k]; count[k + 1] += 2; --count[limit]; }
  if (cut) for (int b = limit, k = 0; b; --b) for (int left = count[b]; left;) { const int i = order[k++]; if (i < n) { bits[i] = b; --left; } }
  uint32_t total = 0;
  for (int k = 0; k < placed; ++k) if (const int i = order[k]; i < n) { t.bits[i] = (uint8_t)bits[i]; total += (uint32_t)uses[i] * (uint32_t)bits[i]; }
  number(t, n);
  return total;
}
struct FixedTrees { Tree lit, dist; };
static FixedTrees fixed_trees() {
  FixedTrees t{};
  for (int i = 0; i < 288; ++i) t.lit.bits[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
  std::memset(t.dist.bits, 5, 32); number(t.lit, 288); number(t.dist, 32);
  return t;
}

struct Packer {                                          // one call of deflate: host addresses that last until it ends
  Deflate& s; uint8_t *window, *buffer; uint16_t *prev, *head;
  const uint8_t* in; uint32_t in_left; uint8_t* out; uint32_t out_left; uint32_t check, used, made; int data_type;
  uint32_t far() const { return s.window_size - MARGIN; }
  void put(uint32_t v, uint32_t n) {                     // at most 16 bits
    s.hold |= v << s.bits; s.bits += n;
    while (s.bits >= 8) { buffer[s.pending++] = (uint8_t)s.hold; s.hold >>= 8; s.bits -= 8; }
  }
  void to_byte() { if (s.bits) put(0, 8 - s.bits); }
  void raw(uint32_t v) { buffer[s.pending++] = (uint8_t)v; }
  void send() {                                          // as much as fits
    const uint32_t n = std::min(s.pending, out_left);
    std::memcpy(out, buffer, n); out += n; out_left -= n; made += n; s.pending -= n;
    if (n && s.pending) std::memmove(buffer, buffer + n, s.pending);
  }
  void new_block() { std::memset(s.lit_uses, 0, sizeof s.lit_uses); std::memset(s.dist_uses, 0, sizeof s.dist_uses); s.lit_uses[256] = 1; s.symbols = 0; }
  bool symbol(uint32_t back, uint32_t v) {               // a match of v + 3 bytes, or the byte v if back is 0. True: the block is full
    uint8_t* p = buffer + s.room + s.symbols++ * 3; p[0] = (uint8_t)back; p[1] = (uint8_t)(back >> 8); p[2] = (uint8_t)v;
    if (back) { ++s.lit_uses[257 + LENGTH_CODE[v]]; ++s.dist_uses[distance_code(back)]; } else ++s.lit_uses[v];
    return s.symbols == s.room - 1;
  }
  void stored(const uint8_t* p, uint32_t n, bool last) {
    put(last, 3); to_byte(); raw(n); raw(n >> 8); raw(~n); raw(~n >> 8);
    if (n) std::memcpy(buffer + s.pending, p, n);
    s.pending += n;
  }
  void body(const Tree& lit, const Tree& dist) {         // the output never catches up with the symbols it comes from: a block takes under 4 bytes a symbol
    uint64_t hold = s.hold; uint32_t bits = s.bits, to = s.pending;
    const auto add = [&](uint32_t v, uint32_t n) { hold |= (uint64_t)v << bits; bits += n; };
    for (uint32_t i = 0; i < s.symbols; ++i) {
      const uint8_t* p = buffer + s.room + i * 3; const uint32_t back = p[0] | p[1] << 8, v = p[2];
      if (!back) add(lit.code[v], lit.bits[v]);
      else {
        const uint32_t n = LENGTH_CODE[v], d = distance_code(back);
        add(lit.code[257 + n], lit.bits[257 + n]); add(v + 3 - LENGTH_BASE[n], LENGTH_EXTRA[n]); add(dist.code[d], dist.bits[d]); add(back - DISTANCE_BASE[d], DISTANCE_EXTRA[d]);
      }
      for (; bits >= 8; bits -= 8, hold >>= 8) buffer[to++] = (uint8_t)hold;
    }
    s.hold = (uint32_t)hold; s.bits = bits; s.pending = to; put(lit.code[256], lit.bits[256]);
  }
  // Runs of equal code lengths: {what, extra bits' value} in pairs
  static int runs(const uint8_t* bits, int last, uint8_t* out_) {
    int n = 0;
    for (int i = 0; i <= last;) {
      const int v = bits[i]; int k = 1; while (i + k <= last && bits[i + k] == v) ++k;
      i += k;
      const auto one = [&](int what, int extra) { out_[n++] = (uint8_t)what; out_[n++] = (uint8_t)extra; };
      if (v) { one(v, 0); --k; }
      while (k >= 3) { const int most = v ? 6 : 138, j = std::min(k, most); if (v) one(16, j - 3); else if (j <= 10) one(17, j - 3); else one(18, j - 11); k -= j; }
      while (k--) one(v, 0);
    }
    return n;
  }
  void block(const uint8_t* p, uint32_t n, bool last) {  // p is null when the bytes are no longer in the window
    if (!s.level) { stored(p, n, last); new_block(); if (last) to_byte(); return; }
    Tree lit, dist, small; uint8_t run[2 * (LIT_CODES + DIST_CODES)]; uint16_t uses[19] = {};
    if (data_type == 2) {
      uint32_t odd = 0; for (int i = 0; i < 32; ++i) if (0xF3FFC07Fu >> i & 1) odd |= s.lit_uses[i];
      bool words = s.lit_uses[9] || s.lit_uses[10] || s.lit_uses[13]; for (int i = 32; i < 256; ++i) words |= s.lit_uses[i] != 0;
      data_type = !odd && words;
    }
    uint32_t cost = grow(s.lit_uses, LIT_CODES, 15, lit) + grow(s.dist_uses, DIST_CODES, 15, dist);
    const int lit_runs = runs(lit.bits, lit.last, run), all = lit_runs + runs(dist.bits, dist.last, run + lit_runs);
    for (int i = 0; i < all; i += 2) ++uses[run[i]];
    cost += grow(uses, 19, 7, small) + uses[16] * 2u + uses[17] * 3u + uses[18] * 7u;
    int order = 18; while (order >= 3 && !small.bits[LENGTH_ORDER[order]]) --order;
    cost += 3 * ((uint32_t)order + 1) + 14;
    uint32_t plain = 0, extra = 0;
    for (uint32_t i = 0; i < LIT_CODES; ++i) { plain += s.lit_uses[i] * (i < 144 ? 8u : i < 256 ? 9u : i < 280 ? 7u : 8u); if (i > 256) extra += s.lit_uses[i] * (uint32_t)LENGTH_EXTRA[i - 257]; }
    for (uint32_t i = 0; i < DIST_CODES; ++i) { plain += s.dist_uses[i] * 5u; extra += s.dist_uses[i] * (uint32_t)DISTANCE_EXTRA[i]; }
    const uint32_t best = (cost + extra + 10) >> 3, fixed = (plain + extra + 10) >> 3; const bool simple = fixed <= best || s.strategy == FIXED;
    if (n + 4 <= (simple ? fixed : best) && p) stored(p, n, last);
    else if (simple) { const FixedTrees t = fixed_trees(); put(2 + last, 3); body(t.lit, t.dist); }
    else {
      put(4 + last, 3); put((uint32_t)lit.last - 256, 5); put((uint32_t)dist.last, 5); put((uint32_t)order - 3, 4);
      for (int i = 0; i <= order; ++i) put(small.bits[LENGTH_ORDER[i]], 3);
      for (int i = 0; i < all; i += 2) { const uint32_t w = run[i]; put(small.code[w], small.bits[w]); if (w > 15) put(run[i + 1], w == 16 ? 2 : w == 17 ? 3 : 7); }
      body(lit, dist);
    }
    new_block(); if (last) to_byte();
  }
  bool end_block(bool last) { block(s.block_at >= 0 ? window + s.block_at : nullptr, (uint32_t)((int32_t)s.at - s.block_at), last); s.block_at = (int32_t)s.at; send(); return !out_left; }   // true: no room left

  uint32_t hash(uint32_t i) const { const uint32_t k = (s.hash_bits + 2) / 3, w = window[i] << 2 * k ^ window[i + 1] << k ^ window[i + 2]; return w & ((1u << s.hash_bits) - 1); }
  uint32_t enter(uint32_t i) { uint16_t& h = head[hash(i)]; const uint32_t old = h; prev[i & (s.window_size - 1)] = (uint16_t)old; h = (uint16_t)i; return old; }
  void fill_window() {
    do {
      const uint32_t w = s.window_size; uint32_t room = 2 * w - s.ahead - s.at;
      if (s.at >= w + far()) {                           // the older half leaves
        std::memcpy(window, window + w, w - room); s.match_at -= w; s.at -= w; s.block_at -= (int32_t)w; s.not_hashed = std::min(s.not_hashed, s.at);
        for (uint32_t i = 0; i < 1u << s.hash_bits; ++i) head[i] = (uint16_t)(head[i] >= w ? head[i] - w : 0);
        for (uint32_t i = 0; i < w; ++i) prev[i] = (uint16_t)(prev[i] >= w ? prev[i] - w : 0);
        room += w;
      }
      if (!in_left) return;
      const uint32_t n = std::min(in_left, room);
      std::memcpy(window + s.at + s.ahead, in, n);
      if (s.wrap == 1) check = adler(check, in, n); else if (s.wrap == 2) check = crc(check, in, n);
      in += n; in_left -= n; used += n; s.ahead += n;
      while (s.not_hashed && s.ahead + s.not_hashed >= SHORTEST) { enter(s.at - s.not_hashed); --s.not_hashed; }   // strings cut short by the end of earlier input
    } while (s.ahead < MARGIN && in_left);
  }
  uint32_t longest(uint32_t old) {                       // the best match at s.at; sets match_at if it beats best_before
    const uint8_t* here = window + s.at; const uint32_t most = std::min(LONGEST, s.ahead), nice = std::min(s.nice, s.ahead), limit = s.at > far() ? s.at - far() : 0;
    uint32_t best = s.best_before, tries = best >= s.good ? s.chain >> 2 : s.chain;
    if (best >= most) return std::min(best, s.ahead);
    do {
      const uint8_t* p = window + old;
      if (p[best] != here[best] || p[best - 1] != here[best - 1] || p[0] != here[0]) continue;
      uint32_t n = 0;
      while (n + 8 <= most) { uint64_t a, b; std::memcpy(&a, p + n, 8); std::memcpy(&b, here + n, 8); if (a != b) { n += (uint32_t)std::countr_zero(a ^ b) >> 3; goto counted; } n += 8; }
      while (n < most && p[n] == here[n]) ++n;
    counted:
      if (n > best) { s.match_at = old; best = n; if (n >= nice) break; }
    } while ((old = prev[old & (s.window_size - 1)]) > limit && --tries);
    return std::min(best, s.ahead);
  }

  enum Outcome { MORE, BLOCK_DONE, ENDING, ENDED };      // ENDING: the last block is made, but not all of it fitted
  Outcome close(int flush, uint32_t not_hashed) {
    s.not_hashed = not_hashed;
    if (flush == FINISH) return end_block(true) ? ENDING : ENDED;
    return s.symbols && end_block(false) ? MORE : BLOCK_DONE;
  }
  bool feed(uint32_t least, int flush, bool& over) {     // false: come back with more input
    over = false;
    if (s.ahead >= least) return true;
    fill_window();
    if (s.ahead < least && flush == NO_FLUSH) return false;
    over = !s.ahead;
    return true;
  }
  Outcome store(int flush) {
    const uint32_t most = std::min(0xFFFFu, s.room * 4 - 5);
    for (;;) {
      if (s.ahead <= 1) { fill_window(); if (!s.ahead && flush == NO_FLUSH) return MORE; if (!s.ahead) break; }
      s.at += s.ahead; s.ahead = 0;
      const uint32_t end = (uint32_t)s.block_at + most;
      if (s.at >= end) { s.ahead = s.at - end; s.at = end; if (end_block(false)) return MORE; }
      if (s.at - (uint32_t)s.block_at >= far() && end_block(false)) return MORE;
    }
    s.not_hashed = 0;
    if (flush == FINISH) return end_block(true) ? ENDING : ENDED;
    return (int32_t)s.at > s.block_at && end_block(false) ? MORE : BLOCK_DONE;
  }
  Outcome quick(int flush) {                             // levels 1 to 3: take the first good match
    for (;;) {
      bool over; if (!feed(MARGIN, flush, over)) return MORE;
      if (over) break;
      const uint32_t old = s.ahead >= SHORTEST ? enter(s.at) : 0; bool full;
      if (old && s.at - old <= far()) s.match = longest(old);
      if (s.match >= SHORTEST) {
        full = symbol(s.at - s.match_at, s.match - SHORTEST); s.ahead -= s.match;
        if (s.match <= s.lazy && s.ahead >= SHORTEST) { while (--s.match) enter(++s.at); ++s.at; }
        else { s.at += s.match; s.match = 0; }
      } else { full = symbol(0, window[s.at]); --s.ahead; ++s.at; }
      if (full && end_block(false)) return MORE;
    }
    return close(flush, std::min(s.at, SHORTEST - 1));
  }
  Outcome careful(int flush) {                           // levels 4 to 9: a match waits, in case the next byte starts a longer one
    for (;;) {
      bool over; if (!feed(MARGIN, flush, over)) return MORE;
      if (over) break;
      const uint32_t old = s.ahead >= SHORTEST ? enter(s.at) : 0, before = s.match_at;
      s.best_before = s.match; s.match = SHORTEST - 1;
      if (old && s.best_before < s.lazy && s.at - old <= far()) {
        s.match = longest(old);
        if (s.match <= 5 && (s.strategy == FILTERED || (s.match == SHORTEST && s.at - s.match_at > 4096))) s.match = SHORTEST - 1;
      }
      if (s.best_before >= SHORTEST && s.match <= s.best_before) {
        const uint32_t last_hash = s.at + s.ahead - SHORTEST; const bool full = symbol(s.at - 1 - before, s.best_before - SHORTEST);
        s.ahead -= s.best_before - 1;
        for (uint32_t k = s.best_before - 2; k; --k) if (++s.at <= last_hash) enter(s.at);
        s.waiting = 0; s.match = SHORTEST - 1; ++s.at;
        if (full && end_block(false)) return MORE;
      } else if (s.waiting) {
        if (symbol(0, window[s.at - 1])) end_block(false);
        ++s.at; --s.ahead;
        if (!out_left) return MORE;
      } else { s.waiting = 1; ++s.at; --s.ahead; }
    }
    if (s.waiting) { symbol(0, window[s.at - 1]); s.waiting = 0; }
    return close(flush, std::min(s.at, SHORTEST - 1));
  }
  Outcome plain(int flush) {                             // no matches, or only repeats of the last byte
    for (;;) {
      bool over; if (!feed(s.strategy == RLE ? LONGEST + 1 : 1, flush, over)) return MORE;
      if (over) break;
      uint32_t n = 0;
      if (s.strategy == RLE && s.ahead >= SHORTEST && s.at) { const uint8_t* p = window + s.at; const uint32_t most = std::min(LONGEST, s.ahead); while (n < most && p[n] == p[-1]) ++n; }
      const bool full = n >= SHORTEST ? symbol(1, n - SHORTEST) : symbol(0, window[s.at]);
      if (n < SHORTEST) n = 1;
      s.at += n; s.ahead -= n;
      if (full && end_block(false)) return MORE;
    }
    return close(flush, 0);
  }
  int run_all(int flush) {
    const int before = s.last_flush; s.last_flush = flush;
    const auto rank = [](int f) { return f * 2 - (f > 4 ? 9 : 0); };
    const auto stuck = [&] { if (!out_left) { s.last_flush = -1; return true; } return false; };         // so the next call may ask for the same flush again
    if (!out_left) return Z_BUF_ERROR;
    if (s.pending) { send(); if (stuck()) return Z_OK; }
    else if (!in_left && rank(flush) <= rank(before) && flush != FINISH) return Z_BUF_ERROR;
    if (s.status == FINISHED && in_left) return Z_BUF_ERROR;
    if (s.status == STARTING) {
      const uint32_t speed = s.strategy >= HUFFMAN_ONLY || s.level < 2 ? 0 : s.level < 6 ? 1 : s.level == 6 ? 2 : 3;
      if (s.wrap == 1) { uint32_t h = ((uint32_t)std::bit_width(s.window_size) - 9) << 12 | 0x800 | speed << 6; h += 31 - h % 31; raw(h >> 8); raw(h); check = 1; }
      if (s.wrap == 2) { for (const uint32_t v : {0x1Fu, 0x8Bu, 8u, 0u, 0u, 0u, 0u, 0u, s.level == 9 ? 2u : speed ? 0u : 4u, 3u}) raw(v); check = 0; }    // no time; made on "Unix": a guess
      s.status = BUSY; send();
      if (s.pending) { s.last_flush = -1; return Z_OK; }
    }
    if (in_left || s.ahead || (flush != NO_FLUSH && s.status != FINISHED)) {
      const Outcome r = !s.level ? store(flush) : s.strategy == HUFFMAN_ONLY || s.strategy == RLE ? plain(flush) : s.level < 4 ? quick(flush) : careful(flush);
      if (r == ENDING || r == ENDED) s.status = FINISHED;
      if (r == MORE || r == ENDING) { stuck(); return Z_OK; }
      if (r == BLOCK_DONE) {
        if (flush == PARTIAL_FLUSH) { put(2, 3); put(0, 7); }
        else if (flush != BLOCK) { stored(nullptr, 0, false); if (flush == FULL_FLUSH) { std::memset(head, 0, 2u << s.hash_bits); if (!s.ahead) { s.at = 0; s.block_at = 0; s.not_hashed = 0; } } }
        send(); if (stuck()) return Z_OK;
      }
    }
    if (flush != FINISH) return Z_OK;
    if (!s.wrap || s.trailer_done) return Z_STREAM_END;
    if (s.wrap == 1) for (int k = 24; k >= 0; k -= 8) raw(check >> k);
    else { for (int k = 0; k < 32; k += 8) raw(check >> k); }
    return -100;                                         // the gzip size follows, which needs the stream's total
  }
};
static Deflate* deflate_state(Context& c, uint32_t z) {
  const uint32_t at = z ? rd32(z + STATE) : 0;
  if (!at) return nullptr;
  Deflate* s = part<Deflate>(c, at);
  return s->mark == DEFLATE_MARK ? s : nullptr;
}
static int deflate_stop(Context& c, uint32_t z) {
  Deflate* s = deflate_state(c, z);
  if (!s) return Z_STREAM_ERROR;
  const uint32_t blocks[5] = {s->buffer, s->head, s->prev, s->window, rd32(z + STATE)}; const bool busy = s->status == BUSY; s->mark = 0;
  for (const uint32_t b : blocks) z_free(c, z, b);
  wr32(z + STATE, 0);
  return busy ? Z_DATA_ERROR : Z_OK;                     // thrown away before the end
}
OS(deflateEnd) { ret(c, (uint32_t)deflate_stop(c, arg(c, 0))); }
OS(deflateInit2_) {
  const uint32_t z = arg(c, 0), method = arg(c, 2), memory = arg(c, 4), strategy = arg(c, 5); int level = (int)arg(c, 1), bits = (int)arg(c, 3); uint32_t wrap = 1;
  if (wrong_version(arg(c, 6), arg(c, 7))) { ret(c, (uint32_t)Z_VERSION_ERROR); return; }
  if (!z) { ret(c, (uint32_t)Z_STREAM_ERROR); return; }
  wr32(z + MSG, 0);
  if (level == -1) level = 6;
  if (bits < -15) { ret(c, (uint32_t)Z_STREAM_ERROR); return; }
  if (bits < 0) { wrap = 0; bits = -bits; } else if (bits > 15) { wrap = 2; bits -= 16; }
  if (memory < 1 || memory > 9 || method != 8 || bits < 8 || bits > 15 || level < 0 || level > 9 || strategy > FIXED || (bits == 8 && wrap != 1)) { ret(c, (uint32_t)Z_STREAM_ERROR); return; }
  if (bits == 8) bits = 9;
  const uint32_t window = 1u << bits, hash = 1u << (memory + 7), room = 1u << (memory + 6), at = z_alloc(c, z, 1, DEFLATE_SIZE);
  if (!at) { ret(c, (uint32_t)Z_MEM_ERROR); return; }
  std::memset(part<Deflate>(c, at), 0, sizeof(Deflate)); part<Deflate>(c, at)->mark = DEFLATE_MARK; wr32(z + STATE, at);
  uint32_t got[4]; const uint32_t want[4][2] = {{window, 2}, {window, 2}, {hash, 2}, {room, 4}};
  for (int i = 0; i < 4; ++i) got[i] = z_alloc(c, z, want[i][0], want[i][1]);
  Deflate& s = *part<Deflate>(c, at);
  s.window = got[0]; s.prev = got[1]; s.head = got[2]; s.buffer = got[3]; s.status = STARTING;
  if (!got[0] || !got[1] || !got[2] || !got[3]) { say(z, 18, "insufficient memory"); deflate_stop(c, z); ret(c, (uint32_t)Z_MEM_ERROR); return; }
  s.wrap = wrap; s.level = (uint32_t)level; s.strategy = strategy; s.room = room; s.window_size = window; s.hash_bits = memory + 7; s.last_flush = -2;
  s.good = EFFORT[level].good; s.lazy = EFFORT[level].lazy; s.nice = EFFORT[level].nice; s.chain = EFFORT[level].chain; s.match = s.best_before = SHORTEST - 1; s.lit_uses[256] = 1;
  std::memset(part<uint16_t>(c, s.head, hash), 0, hash * 2);
  wr32(z + TOTAL_IN, 0); wr32(z + TOTAL_OUT, 0); wr32(z + DATA_TYPE, 2); wr32(z + ADLER, wrap == 2 ? 0 : 1);
  ret(c, Z_OK);
}
OS(deflate) {
  const uint32_t z = arg(c, 0); const int flush = (int)arg(c, 1); Deflate* s = deflate_state(c, z);
  if (!s || flush < 0 || flush > BLOCK) { ret(c, (uint32_t)Z_STREAM_ERROR); return; }
  const uint32_t in = rd32(z + NEXT_IN), in_size = rd32(z + AVAIL_IN), out = rd32(z + NEXT_OUT), out_size = rd32(z + AVAIL_OUT);
  if (!out || (!in && in_size) || (s->status == FINISHED && flush != FINISH)) { ret(c, (uint32_t)Z_STREAM_ERROR); return; }
  const uint32_t have = reach(in, in_size), room = reach(out, out_size);
  Packer p{*s, part<uint8_t>(c, s->window, s->window_size * 2), part<uint8_t>(c, s->buffer, s->room * 4), part<uint16_t>(c, s->prev, s->window_size), part<uint16_t>(c, s->head, 1u << s->hash_bits),
           ppc::span(in, have, false), have, ppc::span(out, room, false), room, rd32(z + ADLER), 0, 0, (int)rd32(z + DATA_TYPE)};
  int r = p.run_all(flush);
  if ((!p.in_left && have < in_size) || (!p.out_left && room < out_size)) ppc::fatal(c, "deflate reaches the end of memory", z);
  if (r == -100) {
    if (s->wrap == 2) for (uint32_t k = 0, n = rd32(z + TOTAL_IN) + p.used; k < 32; k += 8) p.raw(n >> k);
    p.send(); s->trailer_done = 1; r = s->pending ? Z_OK : Z_STREAM_END;
  }
  if (p.made) ppc::span(out, p.made, true);
  wr32(z + NEXT_IN, in + p.used); wr32(z + AVAIL_IN, in_size - p.used); wr32(z + TOTAL_IN, rd32(z + TOTAL_IN) + p.used);
  wr32(z + NEXT_OUT, out + p.made); wr32(z + AVAIL_OUT, out_size - p.made); wr32(z + TOTAL_OUT, rd32(z + TOTAL_OUT) + p.made);
  wr32(z + ADLER, p.check); wr32(z + DATA_TYPE, (uint32_t)p.data_type);
  ret(c, (uint32_t)r);
}
OS(deflateBound) {                                       // zlib 1.2.5's sums. The game may size a buffer with them
  const uint32_t z = arg(c, 0), n = arg(c, 1), any = n + ((n + 7) >> 3) + ((n + 63) >> 6) + 5; const Deflate* s = deflate_state(c, z);
  if (!s) { ret(c, any + 6); return; }
  const uint32_t wrap = !s->wrap ? 0 : s->wrap == 1 ? 6 : 18;
  ret(c, s->window_size == 0x8000 && s->hash_bits == 15 ? n + (n >> 12) + (n >> 14) + (n >> 25) + 7 + wrap : any + wrap);
}
#define E(n) {#n, n}
static const Entry zlib[] = {E(adler32), E(crc32), E(deflate), E(deflateBound), E(deflateEnd), E(deflateInit2_), E(inflate), E(inflateEnd), E(inflateInit2_), E(inflateInit_), E(inflateReset)};
const Module zlib_module = {"zlib125", zlib, sizeof zlib / sizeof *zlib};

// ---- dmae: the graphics chip's memory copier. Done at once ----
OS(DMAECopyMem) {                                        // to, from, words, swap: none, 16, 32 or 64 bits
  const uint32_t to = arg(c, 0), from = arg(c, 1), n = arg(c, 2), swap = arg(c, 3);
  if (n > 0x3FFFFFFF || swap > 3) stop(c, "DMAECopyMem: a size or swap mode that does not exist");
  copy(c, to, from, n * 4);
  if (swap && n) {
    uint8_t* p = ppc::span(to, n * 4, true); const uint32_t unit = 1u << swap;
    for (uint32_t i = 0; i + unit <= n * 4; i += unit) std::reverse(p + i, p + i + unit);
  }
  ret64(c, sched::now());
}
OS(DMAEWaitDone) { ret(c, 1); }
static const Entry dmae[] = {E(DMAECopyMem), E(DMAEWaitDone)};
const Module dmae_module = {"dmae", dmae, sizeof dmae / sizeof *dmae};

// ---- mic: the GamePad's microphone, which is never there. Every number is Cemu's ----
OS(MICInit) { if (const uint32_t e = arg(c, 3)) wr32(e, (uint32_t)-8); ret(c, ~0u); }           // "not connected", and no handle
OS(mic_other) { ret(c, (uint32_t)(arg(c, 0) > 1 ? -2 : -7)); }                                  // a wrong handle, or "not started"
static const Entry mic[] = {E(MICInit), {"MICOpen", mic_other}, {"MICClose", mic_other}, {"MICUninit", mic_other}, {"MICGetState", mic_other}, {"MICSetState", mic_other}, {"MICGetStatus", mic_other}, {"MICSetDataConsumed", mic_other}};
const Module mic_module = {"mic", mic, sizeof mic / sizeof *mic};

// ---- sysapp ----
// We have no other programs to switch to, so the game never goes to the background: as if the player came straight back.
OS(no_switch) { ret(c, 0); }
OS(SYSGetArguments) {                                    // nobody started the game with arguments. Guess: the blocks asked for become empty
  uint32_t p = arg(c, 0); const uint32_t caller = arg(c, 1);
  for (int i = 0; p && i < 64 && rd32(p); ++i, p += 16) { wr32(p + 8, 0); wr32(p + 12, 0); }
  if (caller) fill(c, caller, 0, 16);
  ret(c, 0);
}
OS(_SYSGetSystemApplicationTitleId) {                    // the American ones
  constexpr uint32_t IDS[12] = {0x10040100, 0x10047100, 0x10048100, 0x10049100, 0x1004A100, 0x1004B100, 0x1004C100, 0x1004D100, 0x1004E100, 0x10059100, 0x1005A100, 0x10062100};
  const uint32_t n = arg(c, 0);
  if (n >= 12) stop(c, "_SYSGetSystemApplicationTitleId: a program that does not exist");
  ret64(c, (uint64_t)(n == 9 ? 0x0005001B : 0x00050010) << 32 | IDS[n]);
}
static const Entry sysapp[] = {E(SYSGetArguments), {"SYSSwitchToEManual", no_switch}, {"SYSSwitchToEShop", no_switch}, E(_SYSGetSystemApplicationTitleId)};
const Module sysapp_module = {"sysapp", sysapp, sizeof sysapp / sizeof *sysapp};

// ---- coreinit: settings of the console ----
constexpr uint32_t REGION_USA = 2, COUNTRY_USA = 49, ENGLISH = 1, HANDLE = 0x10;
OS(zero) { ret(c, 0); }
OS(open_service) { ret(c, HANDLE); }                     // any number that is not an error will do
OS(nothing) { (void)c; }
static void im_done(Context& c, uint32_t call, uint32_t context) { if (call) call_guest(c, call, 0, context); ret(c, 0); }   // told at once
OS(IM_GetParameter) {                                    // the idle timer: never dims, never turns off
  const uint32_t what = arg(c, 2), out = arg(c, 3), call = arg(c, 4), context = arg(c, 5);
  if (what > 10) stop(c, "IM_GetParameter: a setting that does not exist");
  wr32(out, what == 0 ? 600 : 0);                        // Cemu's ten minutes; the others say "off"
  im_done(c, call, context);
}
OS(IM_SetDeviceState) { im_done(c, arg(c, 3), arg(c, 4)); }
OS(MCP_GetSysProdSettings) {
  const uint32_t p = arg(c, 1);
  fill(c, p, 0, 0x46); wr32(p, REGION_USA); wr32(p + 8, REGION_USA); wr32(p + 16, 0x4E545343);       // "NTSC". No serial number: nobody's console
  ret(c, 0);
}
struct Setting { const char* name; uint32_t bytes, value; };
constexpr Setting SETTINGS[] = {{"cafe.cntry_reg", 4, COUNTRY_USA}, {"cafe.language", 4, ENGLISH}, {"cafe.initial_launch", 1, 2}, {"cafe.eula_version", 4, 0}, {"cafe.eula_agree", 1, 0}, {"cafe.version", 2, 0},
  {"cafe.eco", 1, 0}, {"cafe.fast_boot", 1, 0}, {"parent.enable", 4, 0}, {"nn.act.account_repaired", 1, 0}, {"p_acct1.net_communication_on_game", 1, 0}, {"p_acct1.int_movie", 1, 0},
  {"p_acct1.network_launcher", 1, 0}, {"p_acct1.int_browser", 1, 0}, {"s_acct01.nn.ec.eshop_initialized", 1, 1}};
OS(UCReadSysConfig) {                                    // each item: name[64], access, type, error, size, where to. The values are Cemu's
  const uint32_t n = arg(c, 1), items = arg(c, 2); int r = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t p = items + i * 0x54, type = rd32(p + 0x44), to = rd32(p + 0x50); std::string name = text(c, p).substr(0, 63);
    for (char& ch : name) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
    const Setting* s = nullptr;
    for (const Setting& k : SETTINGS) if (name == k.name) s = &k;
    wr32(p + 0x48, s ? 0 : (uint32_t)-0x200009);         // "key not found"
    if (!s) { r = -0x200009; continue; }
    const uint32_t size = type == 1 ? 1 : type == 2 ? 2 : type == 3 || type == 4 ? 4 : s->bytes;                 // the type the game asks for
    if (to) for (uint32_t k = 0; k < size; ++k) ppc::st8(c, ppc::g_memory, to + k, (uint8_t)(s->value >> 8 * (size - 1 - k)));
  }
  ret(c, (uint32_t)r);
}
// The console's own fonts. They belong to Nintendo and are not in the game's archive, so there are none: "not available".
OS(OSGetSharedData) { if (const uint32_t p = arg(c, 2)) wr32(p, 0); if (const uint32_t p = arg(c, 3)) wr32(p, 0); ret(c, 0); }
OS(OSSetScreenCapturePermission) { const uint32_t was = !rd32(CAPTURE_OFF); wr32(CAPTURE_OFF, !arg(c, 0)); ret(c, was); }
OS(bspGetHardwareVersion) { wr32(arg(c, 0), 0x26100028); ret(c, 0); }                            // the Wii U sold in shops
// Chip registers. Those chips do not exist here: they read as 0 and forget what is written, as in Cemu. Only the groups Cemu knows
OS(OSReadRegister16) { if (arg(c, 0)) stop(c, "OSReadRegister16: an unknown chip"); ret(c, 0); }
OS(OSWriteRegister16) { if (arg(c, 1)) stop(c, "OSWriteRegister16: an unknown chip"); }
static bool known_chip(uint32_t chip, uint32_t n) { return (chip == 3 || chip == 6) && n < 16; }
OS(__OSReadRegister32Ex) { if (!known_chip(arg(c, 0), arg(c, 1))) stop(c, "__OSReadRegister32Ex: an unknown chip"); ret(c, 0); }
OS(__OSWriteRegister32Ex) { if (!known_chip(arg(c, 0), arg(c, 1))) stop(c, "__OSWriteRegister32Ex: an unknown chip"); }

// ---- files ----
OS(no_drive) { ret(c, (uint32_t)-6); }                   // no SD card or other drive to mount: FSGetMountSource finds none either
OS(FSAppendFile) {                                       // client, block, size of one, how many, file, errors
  // The console sets room aside at the end of the file. Ours grows when written, so there is nothing to do; Cemu does the
  // same. Guess: the file's size does not change until then
  static const ppc::Fn look = function("coreinit", "FSGetStatFile");
  const uint32_t count = arg(c, 3), sp = c.r[1], out = (sp - 0x80) & ~15u;
  c.r[5] = arg(c, 4); c.r[6] = out; c.r[1] = out - 16;
  look(c, ppc::g_memory);                                // takes its turn at the drive, and knows if the file is open
  c.r[1] = sp;
  if (!arg(c, 0)) ret(c, count);
}
static const Entry core[] = {E(FSAppendFile), {"FSMount", no_drive}, {"FSUnmount", no_drive}, {"IMDisableDim", zero}, {"IMEnableDim", zero}, {"IM_Open", open_service}, {"IM_Close", zero}, E(IM_GetParameter), E(IM_SetDeviceState),
  {"MCP_Open", open_service}, {"MCP_Close", zero}, E(MCP_GetSysProdSettings), {"UCOpen", open_service}, {"UCClose", zero}, E(UCReadSysConfig), E(OSGetSharedData), E(OSSetScreenCapturePermission), E(bspGetHardwareVersion),
  {"OSBlockThreadsOnExit", nothing},                     // exit() stops every thread here anyway
  {"OSDriver_Register", zero},                           // drivers are told when the game goes to the background: never
  {"OSGetSecurityLevel", zero},                          // a console from a shop
  {"OSSavesDone_ReadyToRelease", nothing},               // answers a request to go to the background: never made
  E(OSReadRegister16), E(OSWriteRegister16), E(__OSReadRegister32Ex), E(__OSWriteRegister32Ex)};
const Module misc_module = {"coreinit", core, sizeof core / sizeof *core};
} // namespace os

// Keep the Windows SDK macros out of the compressor above.
#include "video_mf.h"
namespace os {

// ---- h264. Guest layout follows devkitPro/wut include/h264/{decode,stream}.h.
// The work block owns the input descriptor, callback arguments and a replayable
// history of compressed access units. No host address survives a guest call.
constexpr uint32_t H_BAD_STREAM = 0x01000000, H_BAD_PARAM = 0x01010000, H_NO_SPACE = 0x01020000;
constexpr uint32_t H_HEADER = 0x100, H_MAGIC = 0x53345631, H_MAX = 16u << 20;
static bool video_range(uint32_t p, uint32_t n) {
  return p && n && uint64_t(p) + n <= UINT32_MAX && ppc::span(p, n, false);
}
OS(H264DECMemoryRequirement) {                           // profile, level, width, height, result
  const uint32_t profile = arg(c, 0), level = arg(c, 1), w = arg(c, 2), h = arg(c, 3), out = arg(c, 4);
  if (w < 32 || h < 32 || w > 2800 || h > 1408 || !video_range(out, 4) || level >= 52) { ret(c, H_BAD_PARAM); return; }
  if (profile != 66 && profile != 77 && profile != 100) { ret(c, 0x01080000); return; }
  constexpr uint32_t STEPS[][2] = {{10, 0x18C}, {11, 0x384}, {20, 0x948}, {21, 0x1290}, {30, 0x1FA4}, {31, 0x4650}, {32, 0x5000}, {41, 0x8000}, {42, 0x8800}, {50, 0x1AF40}, {51, 0x2D000}};   // up to this level, KB
  for (const auto& s : STEPS) if (level <= s[0]) { wr32(out, (s[1] << 10) + 0x447); break; }
  ret(c, 0);
}
struct Stream {                                          // the bits of a header, without the bytes that keep it from looking like a start
  Context& c; uint32_t at, end; uint32_t zeros = 0, value = 0, left = 0;
  bool valid = true;
  uint32_t bit() {
    if (!left) {
      if (at >= end) { valid = false; return 0; }
      value = ppc::ld8(c, ppc::g_memory, at++);
      if (zeros >= 2 && value == 3) { zeros = 0; if (at >= end) { valid = false; return 0; } value = ppc::ld8(c, ppc::g_memory, at++); }
      zeros = value ? 0 : zeros + 1; left = 8;
    }
    return value >> --left & 1;
  }
  uint32_t bits(int n) { uint32_t v = 0; while (n--) v = v << 1 | bit(); return v; }
  uint32_t number() {                                    // unsigned Exp-Golomb
    int n = 0;
    while (!bit()) if (!valid || ++n >= 32) { valid = false; return 0; }
    return (uint32_t)((1ull << n) - 1 + bits(n));
  }
  int32_t with_sign() { const uint32_t v = number(); return v & 1 ? (int32_t)(v / 2 + 1) : -(int32_t)(v / 2); }
};
static bool picture_size(Stream s, uint32_t& w, uint32_t& h) {     // from a sequence parameter set
  // Do not borrow missing bits from the following access unit.
  const auto* raw = ppc::span(s.at, s.end - s.at, false);
  for (uint32_t i = 2; i < s.end - s.at; ++i) {
    if (raw[i] == 1 && !raw[i - 1] && !raw[i - 2]) { s.end = s.at + i - 2; break; }
  }
  const uint32_t profile = s.bits(8);
  if (profile != 66 && profile != 77 && profile != 100) return false;
  s.bits(16);
  if (s.number() >= 32) return false;
  if (profile == 100) {
    if (s.number() > 1) return false;
    s.number(); s.number(); s.bit();
    if (s.bit()) for (int i = 0; i < 8; ++i) if (s.bit()) { int last = 8, next = 8; for (int k = 0; k < (i < 6 ? 16 : 64); ++k) { if (next) next = (last + (uint32_t)s.with_sign()) & 255; if (next) last = next; } }
  }
  if (s.number() > 12) return false;
  const uint32_t order = s.number();
  if (order > 2 || (order == 0 && s.number() > 12)) return false;
  if (order == 1) { s.bit(); s.number(); s.number(); const uint32_t n = s.number(); if (n > 255) return false; for (uint32_t i = 0; i < n; ++i) s.number(); }
  if (s.number() > 16) return false;
  s.bit();
  const uint32_t cols = s.number(), rows = s.number(), progressive = s.bit();
  if (!s.valid || cols >= 4095 || rows >= 4095) return false;
  w = 16 * (cols + 1); h = (progressive ? 16 : 32) * (rows + 1);
  return true;
}
OS(H264DECGetImageSize) {                                // data, its size, where to start, results
  const uint32_t p = arg(c, 0), out_w = arg(c, 3), out_h = arg(c, 4); const int32_t n = (int32_t)arg(c, 1), from = (int32_t)arg(c, 2);
  if (n < 4 || from < 0 || from >= n - 4 || !video_range(p, n) ||
      !video_range(out_w, 4) || !video_range(out_h, 4)) { ret(c, H_BAD_PARAM); return; }
  const auto at = [&](uint32_t i) { return ppc::ld8(c, ppc::g_memory, p + i); };
  for (uint32_t i = (uint32_t)std::max(from, 2); i + 2 < (uint32_t)n; ++i) {
    if (at(i) != 1 || at(i - 1) || at(i - 2) || (at(i + 1) & 31) != 7) continue;
    uint32_t w = 0, h = 0;
    if (!picture_size(Stream{c, p + i + 2, p + (uint32_t)n}, w, h)) break;
    wr32(out_w, w); wr32(out_h, h); ret(c, 0); return;
  }
  ret(c, H_BAD_STREAM);
}
static bool video_work(uint32_t w) {
  if (!video_range(w, H_HEADER) || rd32(w + 32) != H_MAGIC) return false;
  const uint32_t room = rd32(w + 28);
  return room >= H_HEADER && room <= H_HEADER + H_MAX && video_range(w, room);
}
OS(H264DECCheckMemSegmentation) { ret(c, video_range(arg(c, 0), arg(c, 1)) ? 0 : H_BAD_PARAM); }
OS(H264DECInitParam) {
  const uint32_t n = arg(c, 0), w = arg(c, 1);
  if (n > INT32_MAX || !video_range(w, n)) { ret(c, H_BAD_PARAM); return; }
  if (n < H_HEADER) { ret(c, H_NO_SPACE); return; }
  fill(c, w, 0, H_HEADER);
  wr32(w + 28, std::min(n, H_HEADER + H_MAX)); wr32(w + 32, H_MAGIC);
  ret(c, 0);
}
OS(H264DECSetBitstream) {
  const uint32_t w = arg(c, 0), p = arg(c, 1), n = arg(c, 2);
  if (!video_work(w) || !video_range(p, n)) { ret(c, H_BAD_PARAM); return; }
  wr32(w, p); wr32(w + 4, n); wr64(w + 8, std::bit_cast<uint64_t>(c.f[1].ps0)); ret(c, 0);
}
OS(H264DECSetParam_FPTR_OUTPUT) {
  const uint32_t w = arg(c, 0);
  if (!video_work(w)) { ret(c, H_BAD_PARAM); return; }
  wr32(w + 16, arg(c, 1)); ret(c, 0);
}
OS(H264DECSetParam_OUTPUT_PER_FRAME) {
  const uint32_t w = arg(c, 0);
  if (!video_work(w)) { ret(c, H_BAD_PARAM); return; }
  wr32(w + 20, arg(c, 1) != 0); ret(c, 0);
}
OS(H264DECSetParam_USER_MEMORY) {
  const uint32_t w = arg(c, 0), pp = arg(c, 1);
  if (!video_work(w) || !video_range(pp, 4)) { ret(c, H_BAD_PARAM); return; }
  wr32(w + 24, rd32(pp)); ret(c, 0);
}
static void video_phase(Context& c, uint32_t next, const char* event, bool reset) {
  const uint32_t w = arg(c, 0);
  if (!video_work(w) || (next == 2 && rd32(w + 36) != 1)) { ret(c, H_BAD_PARAM); return; }
  if (video_trace) video_trace(event, 0., 0);
  wr32(w + 36, next);
  wr32(w, 0); wr32(w + 4, 0);
  // End/Begin can bracket dependent packets within the same stream.
  // Open and Close delimit the work area's lifetime. A new independent
  // picture replaces the compressed history in video_picture.
  if (reset) {
    wr32(w + 40, 0); wr32(w + 44, 0); wr32(w + 48, 0);
  }
  ret(c, 0);
}
OS(H264DECOpen) { video_phase(c, 1, "open", true); }
OS(H264DECBegin) { video_phase(c, 2, "begin", false); }
OS(H264DECEnd) { video_phase(c, 1, "end", false); }
OS(H264DECClose) { video_phase(c, 0, "close", true); }

static bool overlaps(uint32_t p, uint32_t n, uint32_t q, uint32_t size) {
  return uint64_t(p) + n > q && uint64_t(q) + size > p;
}
// The slice selects a PPS, which selects an SPS. Unused definitions can
// occur between pictures. Keep offsets valid only until the current call
// returns, so a rewind always sees the guest's own parameter sets.
struct VideoSets {
  struct Definition {
    s4_video::Packet packet{};
    uint32_t sequence = 0, width = 0, height = 0;
  };
  Definition sequence[32]{}, picture[256]{};
};

struct VideoUnit {
  uint32_t type = 0, pps = 0, after_aud = 0, after_sps = 0;

  bool read(Context& c, uint32_t p, uint32_t n, VideoSets& sets) {
    const auto* bytes = ppc::span(p, n, false);
    uint32_t start = 0, header = 0;
    // The opening can prepend one SPS/PPS pair to an AUD-led picture.
    enum class Prefix { Empty, Sps, SpsPps, Other };
    auto prefix = Prefix::Empty;
    auto consume = [&](uint32_t end) {
      if (header + 1 >= end || (bytes[header] & 0x80)) return false;
      const auto kind = bytes[header] & 31;
      Stream bits{c, p + header + 1, p + end};
      if (kind == 9) {
        if (prefix != Prefix::Empty && prefix != Prefix::SpsPps) return false;
        after_aud = after_sps = end;
      } else if (kind == 7 || kind == 8) {
        if (type) return false;
        VideoSets::Definition def{{bytes + start, end - start}};
        if (kind == 7) {
          if (!picture_size(bits, def.width, def.height)) return false;
          bits.bits(24);
          const auto id = bits.number();
          if (!bits.valid || id >= 32) return false;
          sets.sequence[id] = def;
          after_sps = end;
        } else {
          const auto id = bits.number();
          def.sequence = bits.number();
          if (!bits.valid || id >= 256 || def.sequence >= 32) return false;
          sets.picture[id] = def;
        }
      } else if (kind == 1 || kind == 5) {
        const auto first = bits.number(), slice = bits.number(), id = bits.number();
        if (!bits.valid || slice > 9 || id >= 256) return false;
        if (type && (!first || type != uint32_t(kind) || id != pps)) return false;
        type = kind;
        pps = id;
      }
      return true;
    };
    for (uint32_t i = 2; i < n; ++i) {
      if (bytes[i] != 1 || bytes[i - 1] || bytes[i - 2]) continue;
      const uint32_t at = i >= 3 && !bytes[i - 3] ? i - 3 : i - 2;
      if (header) {
        if (!consume(at)) return false;
        const auto kind = bytes[header] & 31;
        if (prefix == Prefix::Empty && kind == 7) prefix = Prefix::Sps;
        else if (prefix == Prefix::Sps && kind == 8) prefix = Prefix::SpsPps;
        else prefix = Prefix::Other;
      } else {
        for (uint32_t j = 0; j < at; ++j) if (bytes[j]) return false;
      }
      start = at;
      header = i + 1;
    }
    return header && consume(n) && type;
  }
};

// One Annex B access unit per call. Rebuild the decoder from the last
// self-contained IDR. Replaying a discarded branch must never leave the
// native codec holding later reference frames. Limit the replay cost.
static uint32_t video_picture(Context& c, uint32_t w, uint32_t fb) {
  const uint32_t p = rd32(w), room = rd32(w + 28);
  const uint32_t input_size = rd32(w + 4);
  uint32_t n = input_size;
  if (!video_range(p, n) || overlaps(p, n, w, room)) return H_BAD_PARAM;
  if (uint64_t(n) + 4 > room - H_HEADER) return H_NO_SPACE;
  const auto* data = ppc::span(p, n, false);
  VideoSets current;
  VideoUnit unit;
  if (!unit.read(c, p, n, current)) return H_BAD_STREAM;
  const bool idr = unit.type == 5;
  uint32_t width = rd32(w + 44), height = rd32(w + 48);
  std::vector<uint8_t> restart;
  const auto prior = rd32(w + 40);
  if (idr) {
    const auto& incoming = current.picture[unit.pps];
    const bool missing_pps = !incoming.packet.length;
    const bool recover = missing_pps || !current.sequence[incoming.sequence].packet.length;
    VideoSets saved;
    if (recover) {
      if (prior < 4 || prior > room - H_HEADER) return H_BAD_STREAM;
      uint32_t count = 0;
      for (uint32_t pos = 0; pos < prior;) {
        if (prior - pos < 4 || ++count > 256) return H_BAD_STREAM;
        const auto length = rd32(w + H_HEADER + pos);
        pos += 4;
        if (!length || length > prior - pos) return H_BAD_STREAM;
        VideoUnit old;
        if (!old.read(c, w + H_HEADER + pos, length, saved) ||
            old.type != (count == 1 ? 5u : 1u)) return H_BAD_STREAM;
        const auto& active = saved.picture[old.pps];
        if (!active.packet.length || !saved.sequence[active.sequence].packet.length)
          return H_BAD_STREAM;
        pos += length;
      }
    }
    const auto& picture = missing_pps ? saved.picture[unit.pps] : incoming;
    if (!picture.packet.length) return H_BAD_STREAM;
    const auto& supplied = current.sequence[picture.sequence];
    const bool missing_sps = !supplied.packet.length;
    const auto& sequence = missing_sps ? saved.sequence[picture.sequence] : supplied;
    if (!sequence.packet.length) return H_BAD_STREAM;
    width = sequence.width;
    height = sequence.height;
    if (recover) {
      const auto extra = (missing_sps ? sequence.packet.length : 0u) +
                         (missing_pps ? picture.packet.length : 0u);
      if (extra > room - H_HEADER - 4 - n) return H_NO_SPACE;
      const auto at = missing_sps ? unit.after_aud : unit.after_sps;
      restart.reserve(n + extra);
      restart.insert(restart.end(), data, data + at);
      auto append = [&](s4_video::Packet set) {
        restart.insert(restart.end(), set.bytes, set.bytes + set.length);
      };
      if (missing_sps) append(sequence.packet);
      if (missing_pps) append(picture.packet);
      restart.insert(restart.end(), data + at, data + n);
      data = restart.data();
      n = uint32_t(restart.size());
    }
  }
  const uint32_t used = idr ? 0 : prior;
  if ((!used && !idr) || !width || !height || width > 2800 || height > 1408) return H_BAD_STREAM;
  if (used > room - H_HEADER - n - 4) return H_NO_SPACE;
  const uint32_t pitch = (width + 255) & ~255u, rows = height + height / 2;
  if (!video_range(fb, pitch * rows) || overlaps(fb, pitch * rows, w, room) ||
      overlaps(fb, pitch * rows, p, input_size)) return H_BAD_PARAM;
  std::vector<s4_video::Packet> packets;
  const uint32_t history = w + H_HEADER;
  for (uint32_t i = 0; i < used;) {
    if (used - i < 4 || packets.size() >= 255) return H_BAD_STREAM;
    const uint32_t size = rd32(history + i);
    i += 4;
    if (!size || size > used - i) return H_BAD_STREAM;
    packets.push_back({ppc::span(history + i, size, false), size});
    i += size;
  }
  packets.push_back({data, n});
  std::vector<uint8_t> nv12;
  if (!s4_video::decode(packets, width, height, nv12) || nv12.size() != width * rows) return H_BAD_STREAM;

  if (video_trace && idr) video_trace(restart.empty() ? "idr" : "resume-idr", std::bit_cast<double>(rd64(w + 8)), 0);
  // Commit only after the complete picture exists. Mark output and history
  // as dirty so state::load restores both on the next rollback.
  wr32(history + used, n);
  std::memcpy(ppc::span(history + used + 4, n, true), data, n);
  wr32(w + 40, used + 4 + n); wr32(w + 44, width); wr32(w + 48, height);
  uint8_t* target = ppc::span(fb, pitch * rows, true);
  for (uint32_t y = 0; y < rows; ++y) std::memcpy(target + y * pitch, nv12.data() + y * width, width);
  const uint32_t out = w + 0x40, result = w + 0x50;
  fill(c, out, 0, 0x10 + 0x78);
  wr32(out, 1); wr32(out + 4, out + 12); wr32(out + 8, rd32(w + 24)); wr32(out + 12, result);
  wr64(result + 8, rd64(w + 8)); wr32(result + 16, width); wr32(result + 20, height);
  wr32(result + 24, pitch); wr32(result + 0x44, fb);
  wr32(w, 0); wr32(w + 4, 0);
  return 0;
}
OS(H264DECExecute) {
  const uint32_t w = arg(c, 0), fb = arg(c, 1);
  if (!video_work(w) || rd32(w + 36) != 2 || !fb) { ret(c, H_BAD_PARAM); return; }
  const uint32_t fn = rd32(w + 16);
  if (!fn || !ppc::lookup(fn)) { ret(c, H_BAD_PARAM); return; }
  const uint32_t result = video_picture(c, w, fb);
  if (video_trace) video_trace("execute", std::bit_cast<double>(rd64(w + 8)), result);
  // All host containers and COM references were destroyed before this
  // callback, which may suspend the guest and be entered again on restore.
  if (!result) call_guest(c, fn, w + 0x40);
  ret(c, result);
}
static const Entry h264[] = {E(H264DECCheckMemSegmentation), E(H264DECMemoryRequirement), E(H264DECGetImageSize), E(H264DECInitParam), E(H264DECSetBitstream), E(H264DECSetParam_FPTR_OUTPUT), E(H264DECSetParam_OUTPUT_PER_FRAME),
  E(H264DECSetParam_USER_MEMORY), E(H264DECOpen), E(H264DECClose), E(H264DECBegin), E(H264DECExecute), E(H264DECEnd)};
const Module h264_module = {"h264", h264, sizeof h264 / sizeof *h264};
}  // namespace os
