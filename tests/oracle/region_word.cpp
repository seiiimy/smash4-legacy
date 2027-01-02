// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone test. Link runtime/ppc/dispatch.cpp and compile both files with
// -Iruntime/ppc -std=c++20 -DS4_LOCAL_REGION_WORD=0, then with =1.
#include "mem1_writes.h"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#if !defined(S4_LOCAL_REGION_WORD) || (S4_LOCAL_REGION_WORD != 0 && S4_LOCAL_REGION_WORD != 1)
#error "Specify S4_LOCAL_REGION_WORD=0 or 1 on the entire build"
#endif

namespace {
using namespace ppc;
struct Fault { Context* context; const char* what; uint32_t address; };
uint32_t current;
unsigned valid, rejected;
void check(bool ok, int line) {
  if (!ok) {
    std::fprintf(stderr, "region_word failure line %d guest %08x\n", line, current);
    std::exit(1);
  }
}
#define CHECK(x) check((x), __LINE__)

// Independent guest ranges and backing offsets. Use 64-bit bounds calculations
// so that wrapping at the top of the guest address space is never accepted.
struct Block { uint32_t guest, bytes, offset; };
constexpr Block blocks[] = {
  {0, 0x50000000, 0}, {0xf4000000, 0x02000000, 0x50000000},
  {0xe0000000, 0x04000000, 0x52000000}, {0xffc00000, 0x8000, 0x56000000},
  {0xffc40000, 0x8000, 0x56008000}, {0xffc80000, 0x8000, 0x56010000}
};
static_assert(BACKING_SIZE == 0x56018000 && PAGE_SHIFT == 12);
uint8_t dirty[PAGE_COUNT];
uint64_t writes[MEM1_SIZE >> PAGE_SHIFT];

void metadata() {
  CHECK(std::memcmp(g_dirty, dirty, sizeof dirty) == 0);
  CHECK(std::memcmp(mem1_writes, writes, sizeof writes) == 0);
}

void run(Context& c, uint32_t ea) {
  current = ea;
  uint32_t off = BACKING_SIZE;
  for (auto b : blocks)
    if (ea >= b.guest && uint64_t(ea) + 4 <= uint64_t(b.guest) + b.bytes)
      off = b.offset + (ea - b.guest);
  if (off == BACKING_SIZE) {
    for (bool write : {false, true}) {
      try {
        if (write) st32(c, g_memory, ea, 0x12345678);
        else (void)ld32(c, g_memory, ea);
        CHECK(false);
      } catch (const Fault& f) {
        CHECK(f.context == &c && f.address == ea);
        CHECK(!std::strcmp(f.what, write ? "write outside memory" : "read outside memory"));
      }
      metadata();
    }
    ++rejected;
    return;
  }

#ifdef _WIN32
  CHECK(VirtualAlloc(g_memory + off, 4, MEM_COMMIT, PAGE_READWRITE));
#endif
  auto* p = g_memory + off;
  p[0] = 0x81; p[1] = 0x42; p[2] = 0x08; p[3] = 0xf3;
  CHECK(ld32(c, g_memory, ea) == 0x814208f3);
  metadata();
  // An already-dirty page still advances the MEM1 generation on every store.
  for (uint32_t value : {0x9137b05au, 0x9137b05au, 0u}) {
    st32(c, g_memory, ea, value);
    for (unsigned i = 0; i < 4; ++i) CHECK(p[i] == uint8_t(value >> (24 - 8*i)));
    for (uint32_t page = off / 4096; page <= (off + 3) / 4096; ++page) {
      dirty[page] = 1;
      if (page >= 0x50000 && page < 0x52000) ++writes[page - 0x50000];
    }
    metadata();
    CHECK(ld32(c, g_memory, ea) == value);
    metadata();
  }
  ++valid;
}
}

namespace ppc {
alignas(64) uint8_t g_dirty[PAGE_COUNT]{};
[[noreturn]] void fatal(Context& c, const char* what, uint32_t address) {
  throw Fault{&c, what, address};
}
}

int main() {
  using namespace ppc;
#ifdef _WIN32
  g_memory = static_cast<uint8_t*>(VirtualAlloc(nullptr, BACKING_SIZE, MEM_RESERVE, PAGE_READWRITE));
  CHECK(g_memory != nullptr);
#else
  g_memory = static_cast<uint8_t*>(mmap(nullptr, BACKING_SIZE, PROT_READ | PROT_WRITE,
                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  CHECK(g_memory != MAP_FAILED);
#endif
  Context c{};
  c.backedges = 1023;
  mem1_writes[0] = writes[0] = UINT64_MAX;
  for (auto b : blocks) {
    for (uint32_t pivot : {b.guest, b.guest + 4096, b.guest + b.bytes}) {
      for (int delta = -5; delta <= 4; ++delta) {
        // Reset page marks for every access so earlier hits cannot hide a miss.
        std::memset(g_dirty, 0, sizeof g_dirty);
        std::memset(dirty, 0, sizeof dirty);
        run(c, pivot + uint32_t(delta));
        CHECK(c.backedges == 1023);
      }
    }
  }
#ifdef _WIN32
  CHECK(VirtualFree(g_memory, 0, MEM_RELEASE));
#else
  CHECK(munmap(g_memory, BACKING_SIZE) == 0);
#endif
  g_memory = nullptr;
  std::printf("region_word valid=%u rejected=%u\n", valid, rejected);
}
