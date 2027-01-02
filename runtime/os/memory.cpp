// Heaps, block copies and the locked cache. SPDX-License-Identifier: GPL-3.0-or-later
#include "os.h"
#include <algorithm>
#include <cstdlib>
#include <map>
#include <vector>
#include "../state/save.h"

namespace os {
#define OS(name) static void name(Context& c, uint8_t*)
void fill(Context& c, uint32_t at, uint8_t v, uint32_t n) {
  if (!n) return;
  uint8_t* p = ppc::span(at, n, true);
  if (!p) ppc::fatal(c, "fill outside memory", at);
  std::memset(p, v, n);
}
void copy(Context& c, uint32_t to, uint32_t from, uint32_t n) {
  if (!n || to == from) return;
  const uint8_t* s = ppc::span(from, n, false);
  uint8_t* d = ppc::span(to, n, true);
  if (!s || !d) ppc::fatal(c, "copy outside memory", s ? to : from);
  std::memmove(d, s, n);
}
OS(memcpy_) { const uint32_t d = arg(c, 0); copy(c, d, arg(c, 1), arg(c, 2)); ret(c, d); }
OS(memset_) { const uint32_t d = arg(c, 0); fill(c, d, (uint8_t)arg(c, 1), arg(c, 2)); ret(c, d); }
OS(DCZeroRange) {                                        // whole 32-byte lines
  const uint32_t a = arg(c, 0) & ~31u, e = (arg(c, 0) + arg(c, 1) + 31) & ~31u;
  if (arg(c, 1)) fill(c, a, 0, e - a);
}

// ---- heaps ----
// Header: tag 0x00, start 0x18, end 0x1C, flags 0x30. Expanded heap: free list 0x40, used list 0x48, mode 0x52.
// Block: marks 0x00 (bit 31 taken from the end, 8-30 gap before it), size 0x04, previous 0x08, next 0x0C, tag 0x10.
constexpr uint32_t EXPANDED = 0x45585048, FRAME = 0x46524D48, HEAD = 0x14, H_FREE = 0x40, H_USED = 0x48, SMALLEST = HEAD + 4;
constexpr uint32_t FREE_TAG = 0x46520000, USED_TAG = 0x55440000;

static void header(Context& c, uint32_t h, uint32_t tag, uint32_t start, uint32_t end, uint32_t flags) {
  fill(c, h, 0, 0x54);
  wr32(h, tag); wr32(h + 0x18, start); wr32(h + 0x1C, end); wr32(h + 0x30, flags);
}
struct Neighbors { uint32_t before, after; };
// Each rejected hole costs a size and a link read. Inline the same checked
// big-endian RAM load as rd32 for these walks, leaving translated addresses
// and boundary crossings to the regular OS access path. No state survives a walk.
static S4_HOT uint32_t scan_word(uint32_t ea) {
  if (S4_LIKELY(ea <= ppc::RAM_SIZE - sizeof(uint32_t))) {
#ifdef S4_TEST_HEAP_READS
    extern void count_heap_scan(uint32_t);
    count_heap_scan(ea);
#endif
    uint32_t value;
    std::memcpy(&value, ppc::g_memory + ea, sizeof value);
    return ppc::swapped(value);
  }
  return rd32(ea);
}
// Optional mirror for expanded heaps managed exclusively by these OS
// calls. Ordered addresses preserve first fit and nearest-fit tie order.
// Never serialize host pointers or carry this across a guest restore.
struct FreeBlocks {
  struct Hole { uint32_t at, room; };
  std::vector<Hole> holes;
  auto find(uint32_t at) {
    return std::lower_bound(holes.begin(), holes.end(), at, [](Hole h, uint32_t key) { return h.at < key; });
  }
  void erase(uint32_t at) {
    auto it = find(at);
    if (it != holes.end() && it->at == at) holes.erase(it);
  }
  void put(uint32_t at, uint32_t room) {
    auto it = find(at);
    if (it != holes.end() && it->at == at) it->room = room;
    else holes.insert(it, Hole{at, room});
  }
  Neighbors gap(uint32_t start) {
    const auto it = find(start);
    return {it == holes.begin() ? 0 : (it - 1)->at, it == holes.end() ? 0 : it->at};
  }
};
static FreeBlocks* free_blocks(uint32_t heap, bool reset = false) {
  static const bool enabled = [] {
    const char* flag = std::getenv("S4_HEAP_INDEX");
    return flag && flag[0] == '1' && !flag[1];
  }();
  if (!enabled) return nullptr;
  static uint64_t epoch = 0;
  static std::map<uint32_t, FreeBlocks> heaps;
  if (epoch != state::memory_epoch) { heaps.clear(); epoch = state::memory_epoch; }
  if (reset) { heaps.erase(heap); return nullptr; }
  auto [it, fresh] = heaps.try_emplace(heap);
  auto& blocks = it->second;
  if (fresh) {
    for (uint32_t b = rd32(heap + H_FREE); b; b = rd32(b + 12))
      blocks.holes.push_back({b, rd32(b + 4)});
  }
  return &blocks;
}
static Neighbors unlink(uint32_t list, uint32_t b) {
  const uint32_t p = rd32(b + 8), n = rd32(b + 12);
  if (p) wr32(p + 12, n); else wr32(list, n);
  if (n) wr32(n + 8, p); else wr32(list + 4, p);
  return {p, n};
}
static void link(uint32_t list, uint32_t b, uint32_t after) {
  const uint32_t next = after ? rd32(after + 12) : rd32(list);
  wr32(b + 8, after); wr32(b + 12, next);
  if (after) wr32(after + 12, b); else wr32(list, b);
  if (next) wr32(next + 8, b); else wr32(list + 4, b);
}
// Return the resulting block, which may include the previous free extent.
static uint32_t insert_free(uint32_t heap, uint32_t start, uint32_t end, Neighbors neighbors, FreeBlocks* blocks = nullptr) {
  const auto [before, b] = neighbors;
  if (b && b == end) {
    end = b + HEAD + rd32(b + 4);
    unlink(heap + H_FREE, b);
    if (blocks) blocks->erase(b);
  }
  if (before && before + HEAD + rd32(before + 4) == start) {
    wr32(before + 4, end - before - HEAD);
    if (blocks) blocks->put(before, end - before - HEAD);
    return before;
  }
  if (blocks) blocks->put(start, end - start - HEAD);
  wr32(start, 0); wr32(start + 4, end - start - HEAD); wr32(start + 16, FREE_TAG);
  link(heap + H_FREE, start, before);
  return start;
}
static void add_free(uint32_t heap, uint32_t start, uint32_t end) {
  if (auto* blocks = free_blocks(heap)) {
    insert_free(heap, start, end, blocks->gap(start), blocks);
    return;
  }
  const uint32_t last = rd32(heap + H_FREE + 4);
  if (last < start) {
    insert_free(heap, start, end, {last, 0});
    return;
  }
  // A live allocation can separate this block from the final free extent.
  // Its predecessor still bounds the insertion gap. Read that link straight
  // from the restored list, without building or retaining a host index.
  const uint32_t penultimate = last ? rd32(last + 8) : 0;
  if (last && last >= end && penultimate < start) {
    insert_free(heap, start, end, {penultimate, last});
    return;
  }
  uint32_t before = 0, b = rd32(heap + H_FREE);
#ifdef S4_LOCAL_HEAP_TAIL
  // Address distance predicts which end is closer on a fragmented heap.
  // Limit the reverse walk in case the holes cluster at high addresses.
  // Read both links from guest memory, so restores need no cached state.
  if (b && b < start && start < penultimate && last - start < start - b) {
    uint32_t next = penultimate;
    for (unsigned i = 1; i < 16; ++i) {
      const uint32_t prev = scan_word(next + 8);
      if (!prev || prev == start) break;
      if (prev < start) {
        insert_free(heap, start, end, {prev, next});
        return;
      }
      next = prev;
    }
  }
#endif
  while (b && b < start) { before = b; b = scan_word(b + 12); }
  insert_free(heap, start, end, {before, b});
}
uint32_t heap_create(Context& c, uint32_t at, uint32_t size, uint32_t flags) {
  const uint32_t h = (at + 3) & ~3u, end = (at + size) & ~3u;
  if (!at || h > end || end - h < 0x54 + SMALLEST) return 0;
  free_blocks(h, true);
  header(c, h, EXPANDED, h + 0x54, end, flags);
  add_free(h, h + 0x54, end);
  return h;
}
#ifdef S4_LOCAL_HEAP_WALK
// Chase two independent pointer chains on long, fragmented heaps. Only
// the ordinary walk selects a candidate. The opposite walk proves a
// suffix by checking each forward link, starting with a null terminator.
// It never follows a translated pointer or changes memory. A suffix can
// only be consumed if the ordinary walk actually reaches its first node.
template<bool Back, class Accept>
static void ordered_walk(uint32_t heap, uint32_t size, const uint32_t& best_size, Accept accept) {
  constexpr unsigned next = Back ? 8 : 12, prev = Back ? 12 : 8;
  uint32_t b = rd32(heap + H_FREE + (Back ? 4 : 0));
  if (!b || accept(b, scan_word(b + 4))) return;
  b = scan_word(b + next);
  if (b && b <= ppc::RAM_SIZE - 16 && heap <= ppc::RAM_SIZE - H_FREE - 8) {
    uint32_t far = rd32(heap + H_FREE + (Back ? 0 : 4));
    // A request as large as the list's address span cannot fit
    // between distinct holes. Keep the original probe sequence there.
    if (far && far <= ppc::RAM_SIZE - 16 &&
        (Back ? b > far && b - far > size : far > b && far - b > size)) {
      // Prefer the single dependency chain for early fits. Start the
      // opposite walk only for the second half of the address interval.
      // A fragmented or unordered list can change the amount of work,
      // never which nodes can be accepted.
      const auto middle = (b + far) / 2;
      while (b && (Back ? b > middle : b < middle)) {
        if (b > ppc::RAM_SIZE - 16) break;
        if (accept(b, scan_word(b + 4))) return;
        b = scan_word(b + next);
      }
      uint32_t suffix = 0, resume = 0;
      while (b && b != suffix && far && b <= ppc::RAM_SIZE - 16 && far <= ppc::RAM_SIZE - 16) {
        const auto walk = scan_word(b + next), reverse = scan_word(far + prev);
        const auto room = scan_word(far + 4), check = scan_word(far + next);
        if (accept(b, scan_word(b + 4))) return;
        const auto seen = b;
        b = walk;
        if (check != suffix || seen == far) break;
        // Sizes smaller than the request or no better than the current
        // best can never win. That bound only decreases. Replay from the
        // first other size in ordinary order, retaining all alignment and
        // tie decisions. Stop the second walk on consecutive possibilities.
        if (room >= size && room < best_size) {
          if (resume && resume == suffix) break;
          resume = far;
        }
        suffix = far;
        far = reverse;
      }
      if (b && b == suffix) b = resume;
    }
  }
  // A mismatch, premature stop or possible fault uses the original
  // ordered access path from the next unconsumed node.
  for (; b; b = scan_word(b + next))
    if (accept(b, scan_word(b + 4))) return;
}
#endif
uint32_t heap_alloc(Context& c, uint32_t heap, uint32_t size, int32_t align) {
  if (rd32(heap) != EXPANDED) ppc::fatal(c, "not an expanded heap", heap);
  if (size > 0x7FFFFFF0u) return 0;
  size = std::max(4u, (size + 3) & ~3u);
  const bool from_end = align < 0;
  const uint32_t a = std::max(4u, (uint32_t)(from_end ? -(int64_t)align : align));
  const bool nearest = ppc::ld16(c, ppc::g_memory, heap + 0x52) & 1;
  uint32_t best = 0, best_data = 0, best_size = ~0u;
  auto candidate = [&](uint32_t b, uint32_t room) {
    if (room < size || room >= best_size) return false;
    const uint32_t lo = b + HEAD, hi = lo + room;
    const uint32_t data = from_end ? (hi - size) & ~(a - 1) : (lo + a - 1) & ~(a - 1);
    if (data < lo || data > hi - size) return false;
    best = b; best_data = data; best_size = room;
    return !nearest || room == size;
  };
  auto* blocks = free_blocks(heap);
  if (blocks) {
    const auto& holes = blocks->holes;
    // Skip a group only when none of its blocks can hold the payload.
    // Alignment, ties and nearest fit still use the ordered scalar test.
    constexpr size_t group = 8;
    for (size_t i = 0; i < holes.size();) {
      const size_t n = std::min(group, holes.size() - i);
      const auto* first = holes.data() + (from_end ? holes.size() - i - n : i);
      i += n;
      if (n == group) {
        uint32_t largest = 0;
        for (size_t j = 0; j < group; ++j) largest = std::max(largest, first[j].room);
        if (largest < size) continue;
      }
      for (size_t j = 0; j < n; ++j) {
        const auto h = first[from_end ? n - 1 - j : j];
        if (candidate(h.at, h.room)) break;
      }
      if (best && (!nearest || best_size == size)) break;
    }
  } else {
#ifdef S4_LOCAL_HEAP_WALK
    if (from_end) ordered_walk<true>(heap, size, best_size, candidate);
    else ordered_walk<false>(heap, size, best_size, candidate);
#else
    for (uint32_t b = rd32(heap + H_FREE + (from_end ? 4 : 0)); b; b = scan_word(b + (from_end ? 8 : 12)))
      if (candidate(b, scan_word(b + 4))) break;
#endif
  }
  if (!best) return 0;
  uint32_t start = best, end = best + HEAD + best_size, block = best_data - HEAD, tail = best_data + size;
  // Both fragments occupy the gap left by best. Nothing can be inserted
  // between them during this allocation, so neither needs a second walk.
  auto gap = unlink(heap + H_FREE, best);
  const bool prefix = block - start >= SMALLEST, suffix = end - tail >= SMALLEST;
  if (blocks) {
    if (prefix != suffix) {
      // A single remainder stays between the same two neighbors. Free
      // extents are already coalesced, so narrowing this one cannot
      // create a new adjacency. Avoid shifting the vector twice.
      auto it = blocks->find(best);
      *it = prefix ? FreeBlocks::Hole{start, block - start - HEAD}
                   : FreeBlocks::Hole{tail, end - tail - HEAD};
      blocks = nullptr;  // insert_free still updates the guest links
    } else {
      blocks->erase(best);
    }
  }
  if (prefix) {
    gap.before = insert_free(heap, start, block, gap, blocks);
    start = block;
  }
  if (suffix) {
    insert_free(heap, tail, end, gap, blocks);
    end = tail;
  }
  wr32(block, (from_end ? 0x80000000u : 0) | (block - start) << 8 | (ppc::ld16(c, ppc::g_memory, heap + 0x50) & 0xFF));
  wr32(block + 4, end - best_data); wr32(block + 16, USED_TAG);
  link(heap + H_USED, block, rd32(heap + H_USED + 4));
  if (rd32(heap + 0x30) & 1) fill(c, best_data, 0, end - best_data);
  return best_data;
}
void heap_free(Context& c, uint32_t heap, uint32_t data) {
  if (!data) return;
  const uint32_t b = data - HEAD;
  if (rd32(heap) != EXPANDED || rd32(b + 16) != USED_TAG) ppc::fatal(c, "free of something that was not allocated", data);
  const uint32_t start = b - (rd32(b) >> 8 & 0x7FFFFF), end = data + rd32(b + 4);
  unlink(heap + H_USED, b);
  wr32(b + 16, 0);                                       // a second free is caught
  add_free(heap, start, end);
}
OS(MEMCreateExpHeapEx) { ret(c, heap_create(c, arg(c, 0), arg(c, 1), arg(c, 2))); }
OS(MEMDestroyExpHeap) { free_blocks(arg(c, 0), true); wr32(arg(c, 0), 0); }
OS(MEMAllocFromExpHeapEx) { ret(c, heap_alloc(c, arg(c, 0), arg(c, 1), (int32_t)arg(c, 2))); }
OS(MEMFreeToExpHeap) { heap_free(c, arg(c, 0), arg(c, 1)); }
OS(MEMSetAllocModeForExpHeap) {
  const uint32_t at = arg(c, 0) + 0x52, old = ppc::ld16(c, ppc::g_memory, at);
  ppc::st16(c, ppc::g_memory, at, (old & ~1u) | (arg(c, 1) & 1));
  ret(c, old & 1);
}
OS(MEMGetTotalFreeSizeForExpHeap) { uint32_t n = 0; for (uint32_t b = rd32(arg(c, 0) + H_FREE); b; b = rd32(b + 12)) n += rd32(b + 4); ret(c, n); }
OS(MEMGetAllocatableSizeForExpHeapEx) {
  const int32_t align = (int32_t)arg(c, 1); const uint32_t a = std::max(4u, (uint32_t)(align < 0 ? -(int64_t)align : align)); uint32_t n = 0;
  for (uint32_t b = rd32(arg(c, 0) + H_FREE); b; b = rd32(b + 12)) {
    const uint32_t lo = (b + HEAD + a - 1) & ~(a - 1), hi = b + HEAD + rd32(b + 4);
    if (hi > lo) n = std::max(n, hi - lo);
  }
  ret(c, n);
}
// Frame heap: only a front and a back that move toward each other
static uint32_t frame_create(Context& c, uint32_t at, uint32_t size, uint32_t flags) {
  const uint32_t h = (at + 3) & ~3u, end = (at + size) & ~3u;
  if (!at || h > end || end - h < 0x4C) return 0;
  header(c, h, FRAME, h + 0x4C, end, flags);
  wr32(h + 0x40, h + 0x4C); wr32(h + 0x44, end);
  return h;
}
OS(MEMAllocFromFrmHeapEx) {
  const uint32_t h = arg(c, 0), size = std::max(4u, (arg(c, 1) + 3) & ~3u); const int32_t align = (int32_t)arg(c, 2);
  const uint32_t a = std::max(4u, (uint32_t)(align < 0 ? -(int64_t)align : align)), lo = rd32(h + 0x40), hi = rd32(h + 0x44);
  uint32_t at = 0;
  if (align >= 0) { const uint64_t p = ((uint64_t)lo + a - 1) & ~(uint64_t)(a - 1); if (p + size <= hi) { at = (uint32_t)p; wr32(h + 0x40, at + size); } }
  else if (size <= hi - lo) { const uint32_t p = (hi - size) & ~(a - 1); if (p >= lo) { at = p; wr32(h + 0x44, at); } }
  if (at && rd32(h + 0x30) & 1) fill(c, at, 0, size);
  ret(c, at);
}
OS(MEMGetAllocatableSizeForFrmHeapEx) {
  const uint32_t h = arg(c, 0), a = std::max(4u, (uint32_t)std::abs((int32_t)arg(c, 1))), lo = (rd32(h + 0x40) + a - 1) & ~(a - 1), hi = rd32(h + 0x44);
  ret(c, hi > lo ? hi - lo : 0);
}
OS(MEMGetBaseHeapHandle) { const uint32_t k = arg(c, 0); ret(c, k == 0 || k == 1 ? rd32(BASE_HEAPS + k * 4) : k == 8 ? rd32(BASE_HEAPS + 8) : 0); }
OS(MEMAllocFromDefaultHeap) { ret(c, heap_alloc(c, rd32(BASE_HEAPS + 4), arg(c, 0), 0x40)); }
OS(MEMAllocFromDefaultHeapEx) { ret(c, heap_alloc(c, rd32(BASE_HEAPS + 4), arg(c, 0), (int32_t)arg(c, 1))); }
OS(MEMFreeToDefaultHeap) { heap_free(c, rd32(BASE_HEAPS + 4), arg(c, 0)); }
// An allocator is a pair of the game's own functions; the arguments are already in place
OS(MEMAllocFromAllocator) { ppc::call(c, ppc::g_memory, rd32(rd32(arg(c, 0)))); }
OS(MEMFreeToAllocator) { ppc::call(c, ppc::g_memory, rd32(rd32(arg(c, 0)) + 4)); }

OS(OSGetMemBound) {
  const uint32_t kind = arg(c, 0), at = arg(c, 1), size = arg(c, 2), low = (game_data_end() + 0xFFFF) & ~0xFFFFu;
  if (kind != 1 && kind != 2) { ret(c, ~0u); return; }
  if (at) wr32(at, kind == 1 ? ppc::MEM1_BASE : low);
  if (size) wr32(size, kind == 1 ? ppc::MEM1_SIZE : ppc::RAM_SIZE - low);
  ret(c, 0);
}
OS(OSGetForegroundBucket) { const uint32_t at = arg(c, 0), size = arg(c, 1); if (at) wr32(at, ppc::BUCKET_BASE); if (size) wr32(size, ppc::BUCKET_SIZE); ret(c, 1); }

// ---- locked cache: 16 KB per core, handed out in 512-byte blocks ----
static uint32_t lc_marks(Context& c) { return LC_STATE + c.core * 0x28; }
OS(LCAlloc) {
  const uint32_t n = (arg(c, 0) + 511) / 512, marks = lc_marks(c);
  if (n && n <= 32) for (uint32_t i = 0; i + n <= 32; ++i) {
    uint32_t k = 0;
    while (k < n && !ppc::ld8(c, ppc::g_memory, marks + i + k)) ++k;
    if (k < n) continue;
    for (k = 0; k < n; ++k) ppc::st8(c, ppc::g_memory, marks + i + k, k == n - 1 ? 2 : 1);
    wr32(marks + 32, rd32(marks + 32) + n);
    ret(c, ppc::LC_BASE + c.core * ppc::LC_STEP + i * 512);
    return;
  }
  ret(c, 0);
}
OS(LCDealloc) {
  const uint32_t o = arg(c, 0) - ppc::LC_BASE - c.core * ppc::LC_STEP, marks = lc_marks(c);
  if (o >= 0x4000 || o & 511) return;
  for (uint32_t i = o / 512; i < 32; ++i) {
    const uint32_t v = ppc::ld8(c, ppc::g_memory, marks + i);
    if (!v) break;
    ppc::st8(c, ppc::g_memory, marks + i, 0); wr32(marks + 32, rd32(marks + 32) - 1);
    if (v == 2) break;
  }
}
OS(LCGetUnallocated) { ret(c, 0x4000 - rd32(lc_marks(c) + 32) * 512); }
OS(LCEnableDMA) { const uint32_t at = lc_marks(c) + 36; wr32(at, rd32(at) + 1); ret(c, 1); }
OS(LCDisableDMA) { const uint32_t at = lc_marks(c) + 36; if (rd32(at)) wr32(at, rd32(at) - 1); }
OS(LCIsDMAEnabled) { ret(c, rd32(lc_marks(c) + 36) != 0); }
OS(lc_move) { const uint32_t n = arg(c, 2); copy(c, arg(c, 0), arg(c, 1), (n ? n : 128) * 32); }   // done at once
OS(nothing) { (void)c; }

void init_memory(Context& c) {
  const uint32_t low = (game_data_end() + 0xFFFF) & ~0xFFFFu;
  wr32(BASE_HEAPS + 0, frame_create(c, ppc::MEM1_BASE, ppc::MEM1_SIZE, 0));
  wr32(BASE_HEAPS + 4, heap_create(c, low, ppc::RAM_SIZE - low, 4));
  wr32(BASE_HEAPS + 8, frame_create(c, ppc::BUCKET_BASE, 0x02800000, 0));   // the rest of the bucket is the system's
}

#define E(n) {#n, n}
static const Entry list[] = {
  {"memcpy", memcpy_}, {"memmove", memcpy_}, {"memset", memset_}, {"OSBlockMove", memcpy_}, {"OSBlockSet", memset_}, E(DCZeroRange),
  {"DCFlushRange", nothing}, {"DCFlushRangeNoSync", nothing}, {"DCInvalidateRange", nothing},
  E(MEMCreateExpHeapEx), E(MEMDestroyExpHeap), E(MEMAllocFromExpHeapEx), E(MEMFreeToExpHeap), E(MEMSetAllocModeForExpHeap), E(MEMGetTotalFreeSizeForExpHeap),
  E(MEMGetAllocatableSizeForExpHeapEx), E(MEMAllocFromFrmHeapEx), E(MEMGetAllocatableSizeForFrmHeapEx), E(MEMGetBaseHeapHandle), E(MEMAllocFromAllocator), E(MEMFreeToAllocator),
  E(OSGetMemBound), E(OSGetForegroundBucket), E(LCAlloc), E(LCDealloc), E(LCGetUnallocated), E(LCEnableDMA), E(LCDisableDMA), E(LCIsDMAEnabled),
  {"LCLoadDMABlocks", lc_move}, {"LCStoreDMABlocks", lc_move}, {"LCWaitDMAQueue", nothing},
  // imported as variables that hold a function's address
  E(MEMAllocFromDefaultHeap), E(MEMAllocFromDefaultHeapEx), E(MEMFreeToDefaultHeap)};
const Module memory_module = {"coreinit", list, sizeof list / sizeof *list};
}  // namespace os
