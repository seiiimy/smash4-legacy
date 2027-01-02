// Guest memory outside the main block, and the table from guest address to C++ function.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "mem1_writes.h"

namespace ppc {
uint8_t* g_memory;

#if defined(S4_LOCAL_REGION_WORD) && S4_LOCAL_REGION_WORD
// Specialize width and direction within each cold word helper. This
// removes a second ABI boundary while keeping one checked translator.
static S4_HOT uint8_t* translate_region(uint32_t ea, uint32_t bytes, bool write) {
#else
uint8_t* region(uint32_t ea, uint32_t bytes, bool write) {
#endif
  uint32_t at;
  if (ea - MEM1_BASE < MEM1_SIZE && bytes <= MEM1_SIZE - (ea - MEM1_BASE)) at = RAM_SIZE + (ea - MEM1_BASE);
  else if (ea - BUCKET_BASE < BUCKET_SIZE && bytes <= BUCKET_SIZE - (ea - BUCKET_BASE)) at = RAM_SIZE + MEM1_SIZE + (ea - BUCKET_BASE);
  else if (const uint32_t o = ea - LC_BASE; o < 3 * LC_STEP && o % LC_STEP < LC_SIZE && bytes <= LC_SIZE - o % LC_STEP) at = RAM_SIZE + MEM1_SIZE + BUCKET_SIZE + o / LC_STEP * LC_SIZE + o % LC_STEP;
  else return nullptr;
  if (write && bytes) for (uint32_t p = at >> PAGE_SHIFT; p <= (at + bytes - 1) >> PAGE_SHIFT; ++p) {
    g_dirty[p] = 1;
    note_backing_write(p);
  }
  return g_memory + at;
}

#if defined(S4_LOCAL_REGION_WORD) && S4_LOCAL_REGION_WORD
uint8_t* region(uint32_t ea, uint32_t bytes, bool write) {
  return translate_region(ea, bytes, write);
}
template <> S4_RARE uint32_t load_rare<uint32_t>(Context& c, uint32_t ea) {
  const uint8_t* p = translate_region(ea, 4, false);
  if (!p) fatal(c, "read outside memory", ea);
  uint32_t v;
  std::memcpy(&v, p, sizeof v);
  return swapped(v);
}
template <> S4_RARE void store_rare<uint32_t>(Context& c, uint32_t ea, uint32_t v) {
  uint8_t* p = translate_region(ea, 4, true);
  if (!p) fatal(c, "write outside memory", ea);
  v = swapped(v);
  std::memcpy(p, &v, sizeof v);
}
#endif

uint8_t* span(uint32_t ea, uint32_t bytes, bool write) {
  if (ea >= RAM_SIZE || bytes > RAM_SIZE - ea) return region(ea, bytes, write);
  if (write && bytes) std::memset(g_dirty + (ea >> PAGE_SHIFT), 1, ((ea + bytes - 1) >> PAGE_SHIFT) - (ea >> PAGE_SHIFT) + 1);
  return g_memory + ea;
}

// Two levels: 64 KB of addresses each, filled only where there is code.
static Fn* pages[65536];
void set_function(uint32_t addr, Fn fn) {
  Fn*& page = pages[addr >> 16];
  if (!page) page = new Fn[16384]();
  page[(addr & 0xFFFF) >> 2] = fn;
}
Fn lookup(uint32_t addr) {
  const Fn* page = pages[addr >> 16];
  return page && !(addr & 3) ? page[(addr & 0xFFFF) >> 2] : nullptr;
}
void call(Context& c, uint8_t* m, uint32_t addr) {
  const Fn fn = lookup(addr);
  if (!fn) fatal(c, "call to an address with no function", addr);
  fn(c, m);
}
}  // namespace ppc
