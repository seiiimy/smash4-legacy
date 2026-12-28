// What the graphics chip wrote, kept apart from guest memory. The game's own memory is never touched, so going back
// in time stays exact, and everything the chip reads later still sees its results.
//
// Each cache line of 32 bytes remembers what the guest had there at that moment. The console's processor writes whole
// lines back, so once the game changes any byte of a line, the game's whole line counts again. Nobody has to tell us.
// Only a line written again with exactly its old bytes goes unnoticed.
//
// Vertices that a graphics card streamed out can stay on the card: `hold` notes where. They become bytes here only when
// somebody needs them as bytes.
//
// Whole pictures can stay there too, in the console's layout, in a copy of memory that the card has. `own` notes which
// pieces of 256 bytes are newest there. The rest of that copy is only filled in where the card is about to read it.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../ppc/ppc.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace gfx {
// When something was last written on each page, as a number that only grows. Asking about many pages costs little.
class PageStamps {
public:
  explicit PageStamps(uint32_t pages) : pages_(static_cast<uint64_t*>(std::calloc(pages, 8))), groups_(pages / 64 + 1) { if (!pages_) std::abort(); }
  uint64_t now() const { return now_; }
  void put(uint32_t first, uint32_t last) { ++now_; for (uint32_t p = first; p <= last; ++p) one(p); }
  uint64_t at(uint32_t p) const { return pages_.get()[p]; }
  void begin() { ++now_; }
  void one(uint32_t p) { pages_.get()[p] = groups_[p / 64] = now_; }
  bool since(uint32_t first, uint32_t last, uint64_t when) const {
    for (uint32_t g = first / 64; g <= last / 64; ++g) if (groups_[g] > when)
      for (uint32_t p = std::max(first, g * 64), end = std::min(last, g * 64 + 63); p <= end; ++p) if (pages_.get()[p] > when) return true;
    return false;
  }

private:
  struct Free { void operator()(uint64_t* p) const { std::free(p); } };
  std::unique_ptr<uint64_t, Free> pages_;        // from calloc: what nobody touches takes no memory
  std::vector<uint64_t> groups_;                 // the newest of 64 pages
  uint64_t now_ = 0;
};

// Where the game wrote, without reading its memory. Every store of the game marks its page (ppc::g_dirty), whatever the game
// tells the chip, and going back in time already relies on that. A mark we have seen gets another value, which is not zero
// either: a save still finds the page, and the next store there puts its own value back.
// A save or going back takes all marks away, and nobody can say any more what was written just before. The page at address 0,
// where no game writes, carries a mark of ours. When that is gone, `saves` grows, and everybody who relied on marks has to
// look at bytes again, unless we were asked right before the save (`before_save`).
class GuestWrites {
public:
  static constexpr uint8_t SEEN = 4;             // state/save.cpp has its own meaning for 1 and 2
  uint64_t now() const { return stamps_.now(); }
  uint64_t saves() {
    if (ppc::g_dirty[0] != SEEN) { if (!ready_) ++saves_; ppc::g_dirty[0] = SEEN; }
    ready_ = false;
    return saves_;
  }
  void forget() { ++saves_; ready_ = false; ppc::g_dirty[0] = SEEN; }
  // The guest stands still, and the next thing that happens is a save.
  void before_save() { saves(); take(0, ppc::PAGE_COUNT - 1); ready_ = true; }
  // Whether the game wrote on a page of this range after `when`, a number from `now`. After this call, `now` is a number for
  // which the answer is no.
  bool since(uint32_t at, uint32_t count, uint64_t when) {
    const auto* p = count ? ppc::span(at, count, false) : nullptr;
    if (!p) return true;
    const uint32_t first = uint32_t((p - ppc::g_memory) >> ppc::PAGE_SHIFT), last = uint32_t((p - ppc::g_memory + count - 1) >> ppc::PAGE_SHIFT);
    take(first, last);
    return stamps_.since(first, last, when);
  }
  // The same for one page, by its number
  bool page_since(uint32_t page, uint64_t when) {
    if (page >= ppc::RAM_SIZE >> ppc::PAGE_SHIFT) return since(page << 12, 4096, when);
    if (ppc::g_dirty[page] & 3) take(page, page);
    return stamps_.at(page) > when;
  }

private:
  void take(uint32_t first, uint32_t last) {
    uint8_t* const marks = ppc::g_dirty;
    for (uint32_t from = first; from <= last; from += 4096) {
      const uint32_t end = std::min(last, from + 4095);
      uint8_t any = 0;
      for (uint32_t p = from; p <= end; ++p) any |= marks[p];
      if (!(any & 3)) continue;
      stamps_.begin();
      for (uint32_t p = from; p <= end; ++p) if (marks[p] & 3) { marks[p] = SEEN; stamps_.one(p); }
    }
  }
  PageStamps stamps_{ppc::PAGE_COUNT};
  uint64_t saves_ = 1;
  bool ready_ = false;
};
inline GuestWrites guest_writes;                 // one for the program, like the memory and its marks

// Whoever remembers a sum of bytes: which sixteenths of them still have to be compared before marks alone are enough. When
// they are, one sixteenth is looked at every sixteenth time all the same, in case something ever writes without a mark.
struct Trust {
  uint64_t when = 0, saves = 0;                  // GuestWrites::now and saves at the last look
  uint16_t open = 0xFFFF;
  bool lost = true;                              // marks were, since the last look at all of it
  void looked() { when = guest_writes.now(); saves = guest_writes.saves(); open = 0; lost = false; }
  void check() { if (const uint64_t s = guest_writes.saves(); saves != s) { saves = s; open = 0xFFFF; lost = true; } }
  // The sixteenth to look at in this frame, or 16: none
  unsigned part(uint64_t frame) const {
    if (!open) return frame & 15 ? 16 : frame >> 4 & 15;
    unsigned i = frame & 15;
    while (!(open >> i & 1)) i = (i + 1) & 15;
    return i;
  }
  void same(unsigned part) { open &= uint16_t(~(1u << part)); lost &= open != 0; }
};

// Which bytes the game has, as one number for each page. Reading all of them each time would take longer than drawing. A
// page counts as unchanged while it has no new mark (GuestWrites). When marks were lost, or the game says that it wrote there
// and no mark does, a sixteenth is looked at in every frame. That only holds for pages somebody asks for all the time: the
// others are read again, because their memory may have been something else in between.
class GuestPages {
public:
  uint64_t looked = 0;                           // bytes read for this
  uint64_t unmarked = 0;                         // pages that changed without a mark. There should be none
  uint64_t of(uint32_t page) {
    auto& group = groups_[page >> 8];
    if (!group) group = std::make_unique<Group>();
    auto& p = group->pages[page & 255];
    const bool written = guest_writes.page_since(page, p.trust.when);
    p.trust.check();
    const bool sure = p.sure && !written && (!p.trust.open || frame_ - p.frame <= 2);
    if (sure && p.frame == frame_) return p.sum;
    const unsigned which = p.trust.part(p.trust.open ? frame_ : frame_ + page);
    if (sure && which == 16) { p.frame = frame_; return p.sum; }
    const auto* now = ppc::span(page << 12, 4096, false);
    if (!now) return 0;
    auto& parts = group->parts[page & 255];
    // Somebody who asks for one page nearly always wants the ones after it, and no processor fetches across pages by itself
    if (sure) {
      for (unsigned line = 0; line < 256; line += 64) ask(now, 8 * 4096 + which * 256 + line);
      looked += 256; p.frame = frame_;
      if (sum(now + which * 256, 256) == parts[which]) { p.trust.same(which); return p.sum; }
      unmarked += !p.trust.lost;
    }
    looked += 4096;
    for (unsigned line = 0; line < 512; line += 64) ask(now, 4096 + line);
    p.sum = 1;
    for (unsigned i = 0; i < 16; ++i) p.sum = (p.sum ^ (parts[i] = sum(now + i * 256, 256))) * 0x9E3779B97F4A7C15ull, p.sum ^= p.sum >> 29;
    p.sum |= 1;                                  // 0: no such page
    p.sure = true; p.frame = frame_; p.trust.looked();
    return p.sum;
  }
  // The game says that it wrote here. Its marks know better which pages, unless they were lost since the last look.
  void touched(uint32_t at, uint32_t count) {
    if (!count) return;
    const uint32_t first = at >> 12, last = uint32_t(std::min<uint64_t>(uint64_t(at) + count - 1, 0xFFFFFFFF) >> 12);
    told_.put(first, last);
    for (uint32_t page = first; page <= last; ++page) {
      auto& group = groups_[page >> 8];
      if (!group) { page |= 255; continue; }
      auto& p = group->pages[page & 255];
      guest_writes.page_since(page, 0);          // takes the mark now: a save may be next
      p.trust.check();
      if (p.trust.lost) p.sure = false; else p.trust.open = 0xFFFF;
    }
  }
  // Whether nothing of this can have changed since a look in this frame: no mark, and nobody said so
  struct Look { uint64_t frame = 0, saves = 0, marks = 0, told = 0; };
  Look look() const { return {frame_, guest_writes.saves(), guest_writes.now(), told_.now()}; }
  bool quiet(uint32_t at, uint32_t count, const Look& then) const {
    return then.frame == frame_ && then.saves == guest_writes.saves() && !told_.since(at >> 12, uint32_t((uint64_t(at) + count - 1) >> 12), then.told) && !guest_writes.since(at, count, then.marks);
  }
  void next_frame() { ++frame_; }
  static uint64_t sum(const uint8_t* p, uint32_t n) {
    uint64_t h[4] = {n, 2, 3, 4};
    for (; n >= 32; p += 32, n -= 32) for (unsigned k = 0; k < 4; ++k) { uint64_t v; std::memcpy(&v, p + 8 * k, 8); h[k] = (h[k] ^ v) * 0x9E3779B97F4A7C15ull; h[k] ^= h[k] >> 32; }
    for (; n; ++p, --n) h[0] = (h[0] ^ *p) * 0x100000001B3ull;
    for (unsigned k = 1; k < 4; ++k) h[0] = (h[0] ^ h[k]) * 0xC2B2AE3D27D4EB4Full, h[0] ^= h[0] >> 31;
    return h[0];
  }

private:
  static void ask(const uint8_t* p, size_t further) { __builtin_prefetch((const void*)(uintptr_t(p) + further)); }     // only a hint: it may be no memory at all
  struct Page { uint64_t sum = 0, frame = 0; Trust trust; bool sure = false; };
  struct Group { std::array<Page, 256> pages; std::array<std::array<uint64_t, 16>, 256> parts; };
  std::array<std::unique_ptr<Group>, 4096> groups_;
  PageStamps told_{1u << 20};
  uint64_t frame_ = 1;
};

class GpuMemory {
public:
  // Fetches held bytes from the card: its own offset and how many.
  using Fetch = bool (*)(void* card, uint32_t offset, uint32_t bytes, uint8_t* to);
  Fetch fetch = nullptr;
  // The same from the card's copy of memory. The first number is an address there.
  Fetch fetch_copy = nullptr;
  void* card = nullptr;
  mutable GuestPages guest;
  const uint64_t id = ++ids_;                    // no other memory ever has this number
  // What the chip itself wrote. Marks of the game know nothing of it.
  uint64_t writes() const { return chip_.now(); }
  bool written_since(uint32_t at, uint32_t count, uint64_t when) const { return count && chip_.since(at >> 12, uint32_t((uint64_t(at) + count - 1) >> 12), when); }
  uint64_t settled() const { return settled_; }  // how often held bytes had to come back
  uint64_t copies_back() const { return copies_back_; }
  // What for. Whoever is about to read says so in `reason`.
  const std::map<std::string, uint64_t>& why_back() const { return why_back_; }
  mutable const char* reason = nullptr;

  // ---- pictures in the card's copy of memory ----
  static constexpr uint32_t piece = 256;
  static bool ownable(uint32_t at, uint32_t count) { return at && count && !(at % piece) && !(count % piece) && ppc::span(at, count, false); }
  // The card has just written all of this range in its copy.
  bool own(uint32_t at, uint32_t count) {
    if (!ownable(at, count) || !replace(at, count)) return false;
    // What stays in the first and the last page is compared with what the game had there when it was written
    for (const uint32_t page : {at >> 12, (at + count - 1) >> 12}) if (const auto* p = pages_.at(page); p && !intact(page, *p) && !settle_pieces(page << 12, 4096, true)) return false;
    for (uint32_t done = 0; done < count;) {
      const uint32_t page = (at + done) >> 12, from = (at + done) & 4095, n = std::min(count - done, 4096 - from);
      const uint64_t now = guest.of(page);
      auto& p = pages_[page];
      if (!now) return false;
      if (p.guest != now) {
        const auto* bytes = ppc::span(page << 12, 4096, false);
        for (uint32_t line = 0; line < 4096; line += 32) if (p.lines[line / 32] && std::memcmp(bytes + line, &p.seen[line], 32)) forget(p, line, 32);
        std::memcpy(p.seen.data(), bytes, 4096);
        p.lines.set(); p.guest = now;
      }
      forget(p, from, n);
      p.card |= uint16_t(((1u << (n / piece)) - 1) << (from / piece));
      p.stamp = ++stamps_;
      done += n;
    }
    any_ = true;
    return true;
  }
  // Whether any of this range is newest in the card's copy.
  bool owns(uint32_t at, uint32_t count) const {
    if (!any_ || !count) return false;
    const uint32_t last = (at + count - 1) >> 12;
    for (uint32_t n = at >> 12; const auto* p = pages_.next(n, last); ++n) if (p->card & pieces(n, at, count)) return true;
    return false;
  }
  // Whether some of this range may be lost. Then reading it here finds out.
  bool holes(uint32_t at, uint32_t count) const {
    const uint32_t last = (at + count - 1) >> 12;
    for (uint32_t n = at >> 12; const auto* p = pages_.next(n, last); ++n) if (p->some_lost && p->card != 0xFFFF && p->lost.any()) return true;
    return false;
  }
  // Fills in the rest of this range in the card's copy, so that the card can read all of it there. send: address, bytes, how many.
  template <typename F> bool complete(uint32_t at, uint32_t count, F send) {
    if (!ownable(at, count)) return false;
    const uint32_t first = at >> 12, last = (at + count - 1) >> 12;
    for (uint32_t n = first; const auto* p = pages_.next(n, last); ++n) if (p->card && !intact(n, *p) && !settle_pieces(n << 12, 4096, true)) return false;
    std::vector<std::pair<uint32_t, uint32_t>> missing;                  // stretches that the card does not have
    auto lacks = [&](uint32_t from, uint32_t n) { if (missing.empty() || missing.back().second != from) missing.push_back({from, from + n}); else missing.back().second += n; };
    for (uint32_t page = first; page <= last; ++page) {
      const auto* p = pages_.at(page);
      const uint16_t wanted = pieces(page, at, count), there = p ? p->card : uint16_t(0);
      if (const uint16_t gone = wanted & uint16_t(~there); gone == 0xFFFF) lacks(page << 12, 4096);
      else for (uint32_t i = 0; i < 16; ++i) if (gone >> i & 1) lacks((page << 12) + i * piece, piece);
    }
    for (const auto& [from, until] : missing) {
      const auto* bytes = read(from, until - from, stretch_);
      if (!bytes || !send(from, bytes, until - from)) return false;
    }
    return true;
  }
  // While this holds, a look in this frame at the same bytes finds the same ones.
  struct Look { GuestPages::Look guest; uint64_t chip = 0; };
  Look look() const { return {guest.look(), chip_.now()}; }
  bool quiet(uint32_t at, uint32_t count, const Look& then) const { return !written_since(at, count, then.chip) && guest.quiet(at, count, then.guest); }
  // Changes whenever something in this range does, from whichever side. No two memories give the same for what a card has
  // in its copy: it outlives them.
  uint64_t stamp(uint32_t at, uint32_t count) const {
    uint64_t h = count;
    const uint32_t last = (at + count - 1) >> 12;
    for (uint32_t page = at >> 12; page <= last; ++page) {
      if (const auto* p = pages_.at(page)) h = (h ^ p->stamp) * 0x9E3779B97F4A7C15ull;
      h = (h ^ guest.of(page)) * 0xC2B2AE3D27D4EB4Full; h ^= h >> 32;
    }
    return h;
  }

  bool hold(uint32_t at, uint32_t count, uint32_t offset) {
    const auto* now = at && count ? ppc::span(at, count, false) : nullptr;
    if (!now || !replace(at, count)) return false;
    held_.push_back({at, count, offset, {now, now + count}});
    return true;
  }
  // Where the card has all of these bytes, or false. Not when the game has written there since. compared: somebody has just
  // asked, and the game did not run in between.
  bool on_card(uint32_t at, uint32_t count, uint32_t& offset, bool compared = false) const {
    for (const auto& h : held_) if (at >= h.at && uint64_t(at) + count <= uint64_t(h.at) + h.count) {
      const auto* now = ppc::span(at, count, false);
      if (!now || (!compared && std::memcmp(now, &h.seen[at - h.at], count))) return false;
      offset = h.offset + (at - h.at);
      return true;
    }
    return false;
  }
  bool holds(uint32_t at, uint32_t count) const {
    for (const auto& h : held_) if (at < uint64_t(h.at) + h.count && h.at < uint64_t(at) + count) return true;
    return false;
  }
  // Held bytes in this range become ordinary ones.
  bool settle(uint32_t at, uint32_t count) const {
    return settle([&](const Held& h) { return at < uint64_t(h.at) + h.count && h.at < uint64_t(at) + count; }) && (!any_ || settle_pieces(at, count, false));
  }
  // The card wants this part of its own buffer back.
  bool vacate(uint32_t offset, uint32_t count) const { return settle([&](const Held& h) { return offset < uint64_t(h.offset) + h.count && h.offset < uint64_t(offset) + count; }); }

  bool write(uint32_t at, const uint8_t* bytes, uint32_t count) { return replace(at, count) && write_bytes(at, bytes, count); }
private:
  bool write_bytes(uint32_t at, const uint8_t* bytes, uint32_t count) const {
    return each(at, count, [&](Page& page, uint32_t from, uint32_t n, uint32_t done) {
      std::memcpy(&page.ours[from], bytes + done, n);
      if (n == 4096) { page.valid.set(); page.lost.reset(); page.some_lost = false; } else for (uint32_t i = 0; i < n; ++i) { page.valid.set(from + i); page.lost.reset(from + i); }
      page.some_valid = true; page.stamp = ++stamps_;
    });
  }
public:
  // The chip wrote here in a form we cannot express as bytes. Reading it is refused until something replaces it.
  bool lose(uint32_t at, uint32_t count) {
    return replace(at, count) && each(at, count, [&](Page& page, uint32_t from, uint32_t n, uint32_t) {
      for (uint32_t i = 0; i < n; ++i) { page.valid.reset(from + i); page.lost.set(from + i); }
      page.some_lost = true; page.stamp = ++stamps_;
    });
  }
  // The bytes as the chip sees them, or nullptr. Points into guest memory when nothing of ours is there.
  const uint8_t* read(uint32_t at, uint32_t count, std::vector<uint8_t>& copy) const {
    const uint8_t* guest = at && count ? ppc::span(at, count, false) : nullptr;
    if (!guest || ((any_ || !held_.empty()) && !settle(at, count))) return nullptr;
    const uint32_t last = (at + count - 1) >> 12;
    uint32_t page = at >> 12;
    auto ours = [&] { const Page* p; while ((p = pages_.next(page, last)) && !p->some_valid && !p->some_lost) ++page; return p; };
    const Page* next = ours();
    if (!next) return guest;
    copy.assign(guest, guest + count);
    for (; next; ++page, next = ours()) {
      const auto& p = *next;
      const uint32_t start = page << 12;
      const auto* now = ppc::span(start, 4096, false);
      if (!now) return nullptr;
      const uint32_t from = std::max(at, start) - start, until = uint32_t(std::min<uint64_t>(uint64_t(at) + count, uint64_t(start) + 4096) - start);
      for (uint32_t i = from; i < until;) {
        const uint32_t line = i & ~31u, stop = std::min(line + 32, until);
        if (p.lines[line / 32] && !std::memcmp(now + line, &p.seen[line], 32))
          for (; i < stop; ++i) {
            if (p.lost[i]) return nullptr;
            if (p.valid[i]) copy[start + i - at] = p.ours[i];
          }
        i = stop;
      }
    }
    return copy.data();
  }
  void clear() { pages_.clear(); held_.clear(); any_ = false; chip_.put(0, (1u << 20) - 1); }

private:
  struct Page {
    uint16_t card = 0;                           // pieces that are newest in the card's copy
    bool some_valid = false, some_lost = false;  // false: none of those bits is set
    uint64_t guest = 0, stamp = 0;               // guest: what GuestPages said when all of `seen` was taken
    std::bitset<128> lines;
    std::bitset<4096> valid, lost;
    std::array<uint8_t, 4096> ours, seen;
  };
  class Pages {
  public:
    Page* at(uint32_t n) const { const auto& g = groups_[n >> 8]; return g ? (*g)[n & 255].get() : nullptr; }
    Page& operator[](uint32_t n) {
      auto& g = groups_[n >> 8];
      if (!g) g = std::make_unique<Group>();
      auto& p = (*g)[n & 255];
      if (!p) p = std::make_unique<Page>();
      return *p;
    }
    // The first one from n on, and moves n there
    Page* next(uint32_t& n, uint32_t last) const {
      for (; n <= last; ++n) { const auto& g = groups_[n >> 8]; if (!g) n |= 255; else if (auto* p = (*g)[n & 255].get()) return p; }
      return nullptr;
    }
    void clear() { for (auto& g : groups_) g.reset(); }

  private:
    using Group = std::array<std::unique_ptr<Page>, 256>;
    std::array<std::unique_ptr<Group>, 4096> groups_;
  };
  struct Held { uint32_t at, count, offset; std::vector<uint8_t> seen; };
  // Reading may turn held bytes into ordinary ones. What the chip sees does not change by that.
  mutable Pages pages_;
  mutable std::vector<Held> held_;
  mutable uint64_t settled_ = 0, copies_back_ = 0;
  inline static std::atomic<uint64_t> stamps_{0}, ids_{0};
  mutable std::map<std::string, uint64_t> why_back_;
  mutable bool any_ = false;                     // some page has pieces on the card
  mutable std::vector<uint8_t> back_, stretch_;
  PageStamps chip_{1u << 20};
  static uint16_t pieces(uint32_t page, uint32_t at, uint32_t count) {
    const uint64_t start = uint64_t(page) << 12, from = std::max<uint64_t>(at, start) - start, until = std::min<uint64_t>(uint64_t(at) + count, start + 4096) - start;
    return uint16_t((1u << ((until + piece - 1) / piece)) - (1u << (from / piece)));
  }
  static void forget(Page& p, uint32_t from, uint32_t n) {
    if (!p.some_valid && !p.some_lost) return;
    if (n == 4096) { p.valid.reset(); p.lost.reset(); p.some_valid = p.some_lost = false; }
    else for (uint32_t i = from; i < from + n; ++i) { p.valid.reset(i); p.lost.reset(i); }
  }
  // The game wrote nothing where the card has something newer.
  bool intact(uint32_t page, const Page& p) const {
    if (!p.card || (p.guest && p.guest == guest.of(page))) return true;
    const auto* now = ppc::span(page << 12, 4096, false);
    for (uint32_t i = 0; i < 16; ++i) if ((p.card >> i & 1) && (!now || std::memcmp(now + i * piece, &p.seen[i * piece], piece))) return false;
    return true;
  }
  // Pieces of the card's copy become ordinary bytes. Lines that the game wrote since then are the game's. changed: only
  // pieces in which there are such lines.
  bool settle_pieces(uint32_t at, uint32_t count, bool changed) const {
    if (!count) return true;
    const uint32_t last = (at + count - 1) >> 12;
    uint32_t start = 0, end = 0;
    auto bring = [&] {
      if (start == end) return true;
      back_.resize(end - start);
      ++copies_back_; ++why_back_[reason ? reason : "bytes that a surface left"];
      if (!fetch_copy || !fetch_copy(card, start, end - start, back_.data())) return false;
      for (uint32_t line = start; line < end; line += 32) {
        auto& p = pages_[line >> 12];
        const uint32_t in = line & 4095;
        const auto* now = ppc::span(line, 32, false);
        if (now && !std::memcmp(now, &p.seen[in], 32)) {
          std::memcpy(&p.ours[in], &back_[line - start], 32);
          for (uint32_t i = in; i < in + 32; ++i) { p.valid.set(i); p.lost.reset(i); }
          p.some_valid = true;
        } else { forget(p, in, 32); p.lines.reset(in / 32); p.guest = 0; }
        p.card &= uint16_t(~(1u << (in / piece)));
        p.stamp = ++stamps_;
      }
      return true;
    };
    for (uint32_t n = at >> 12; const auto* p = pages_.next(n, last); ++n) {
      const uint16_t mask = p->card & pieces(n, at, count);
      const auto* now = changed && mask ? ppc::span(n << 12, 4096, false) : nullptr;
      for (uint32_t i = 0; mask && i < 16; ++i) {
        if (!(mask >> i & 1) || (now && !std::memcmp(now + i * piece, &p->seen[i * piece], piece))) continue;
        const uint32_t from = (n << 12) + i * piece;
        if (from == end) { end += piece; continue; }
        if (!bring()) return false;
        start = from; end = from + piece;
      }
    }
    return bring();
  }
  // Something new covers this range. What it covers whole is forgotten, the rest has to be fetched first.
  bool replace(uint32_t at, uint32_t count) {
    if (count) chip_.put(at >> 12, uint32_t(std::min<uint64_t>(uint64_t(at) + count - 1, 0xFFFFFFFF) >> 12));
    std::erase_if(held_, [&](const Held& h) { return h.at >= at && uint64_t(h.at) + h.count <= uint64_t(at) + count; });
    if (any_ && count) {
      // Only pieces at the edges are covered in part
      const uint32_t end = at + count, first = (at + piece - 1) / piece * piece, stop = end / piece * piece;
      if ((at % piece && !settle_pieces(at, 1, false)) || (end % piece && !settle_pieces(end - 1, 1, false))) return false;
      if (first < stop) for (uint32_t n = first >> 12; auto* p = pages_.next(n, (stop - 1) >> 12); ++n)
        if (const uint16_t mask = p->card & pieces(n, first, stop - first)) { p->card &= uint16_t(~mask); p->stamp = ++stamps_; }
    }
    return held_.empty() || settle([&](const Held& h) { return at < uint64_t(h.at) + h.count && h.at < uint64_t(at) + count; });
  }
  template <typename F> bool settle(F which) const {
    for (size_t i = 0; i < held_.size();) {
      if (!which(held_[i])) { ++i; continue; }
      const Held h = std::move(held_[i]);
      held_.erase(held_.begin() + (ptrdiff_t)i);
      std::vector<uint8_t> bytes(h.count);
      ++settled_;
      const auto* now = ppc::span(h.at, h.count, false);
      if (!now || !fetch || !fetch(card, h.offset, h.count, bytes.data())) return false;
      // Lines the game wrote since then are the game's
      for (uint32_t from = 0; from < h.count;) {
        const uint32_t until = std::min(h.count, ((h.at + from) / 32 + 1) * 32 - h.at);
        if (!std::memcmp(now + from, &h.seen[from], until - from) && !write_bytes(h.at + from, &bytes[from], until - from)) return false;
        from = until;
      }
    }
    return true;
  }
  template <typename F> bool each(uint32_t at, uint32_t count, F use) const {
    if (!count) return true;
    if (!at || !ppc::span(at, count, false)) return false;
    for (uint32_t done = 0; done < count;) {
      const uint32_t from = (at + done) & 4095, n = std::min(count - done, 4096 - from);
      const auto* now = ppc::span((at + done) & ~4095u, 4096, false);
      if (!now) return false;
      auto& page = pages_[(at + done) >> 12];
      for (uint32_t line = from & ~31u; line < from + n; line += 32) {
        if (page.lines[line / 32] && std::memcmp(now + line, &page.seen[line], 32))
          for (uint32_t i = line; i < line + 32; ++i) { page.valid.reset(i); page.lost.reset(i); }
        std::memcpy(&page.seen[line], now + line, 32);
        page.lines.set(line / 32);
      }
      page.guest = 0;
      use(page, from, n, done);
      done += n;
    }
    return true;
  }
};
inline const uint8_t* chip_bytes(const GpuMemory* memory, uint32_t at, uint32_t count, std::vector<uint8_t>& copy) {
  return memory ? memory->read(at, count, copy) : ppc::span(at, count, false);
}
}  // namespace gfx
