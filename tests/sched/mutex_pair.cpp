// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic coreinit import test. Real thread, lock, memory and restore
// implementations. No guest program, controller or network is needed.
#include "../../runtime/os/os.h"
#include "../../runtime/state/save.h"
#include "../../runtime/ppc/mem1_writes.h"
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"mutex test line %d: %s\n",__LINE__,#x); std::abort(); } } while (0)

// The thread module also exports unrelated OS calls. None may be used by
// this test. The mutex functions themselves come from the real module.
namespace os {
uint32_t rd32(uint32_t) { std::abort(); }
void wr32(uint32_t,uint32_t) { std::abort(); }
uint64_t rd64(uint32_t) { std::abort(); }
void wr64(uint32_t,uint64_t) { std::abort(); }
uint32_t native(ppc::Fn) { std::abort(); }
uint32_t variable(const char*) { std::abort(); }
uint32_t call_guest(Context&,uint32_t,uint32_t,uint32_t,uint32_t) { std::abort(); }
void fill(Context&,uint32_t,uint8_t,uint32_t) { std::abort(); }
[[noreturn]] void stop(Context&,const char*) { std::abort(); }
}

#ifdef S4_TEST_MUTEX_PAIR
namespace guest_sync {
static unsigned acquisitions, releases;
void observe_mutex_pair(bool unlock) { ++(unlock ? releases : acquisitions); }
}
#endif

namespace {
constexpr uint32_t page = 1u << ppc::PAGE_SHIFT;
constexpr uint32_t base = 0x10100000, obj = base + 0x100, holder = base + 0x3000, waiter = base + 0x4000;
constexpr uint32_t entry = 0x02000000;
ppc::Fn acquire, release, try_lock;
ppc::Fn resolve(const char* name) {
  const auto& module = os::threads_module;
  CHECK(std::strcmp(module.name,"coreinit") == 0);
  for (int i = 0; i < module.count; ++i)
    if (std::strcmp(module.list[i].name,name) == 0) return module.list[i].fn;
  std::abort();
}
uint32_t invoke(ppc::Fn fn, uint32_t m) {
  auto& c = sched::self().c;
  c.r[3] = m;
  fn(c,ppc::g_memory);
  return c.r[3];
}
void mutex_state(uint32_t m, uint32_t owner, uint32_t count) {
  auto& c = sched::self().c;
  CHECK(ppc::ld32(c,ppc::g_memory,m+0x1c) == owner);
  CHECK(ppc::ld32(c,ppc::g_memory,m+0x20) == count);
}
void launch(uint32_t handle, ppc::Fn fn, int priority, bool start = true) {
  const auto addr = entry + (handle - holder);
  ppc::set_function(addr,fn);
  CHECK(sched::create(handle,addr,0,0,0x20000000 + handle,priority,1));
  if (start) CHECK(sched::resume(handle) == 1);
}
void traces(const char* tag) {
  std::printf("%s %016llx %016llx %llu\n",tag,(unsigned long long)state::hash_memory(),
              (unsigned long long)sched::hash(),(unsigned long long)sched::state().switches);
}

void boundaries(ppc::Context& c, uint8_t* mem) {
  CHECK(sched::self().handle == holder);
  CHECK(mem == ppc::g_memory);
  const uint32_t cases[] = {obj,obj+4,obj+1,base+page-0x24,base+page-0x20,
    base+page-0x1c,ppc::RAM_SIZE-0x24,ppc::MEM1_BASE+0x40,ppc::BUCKET_BASE+0x100,
    ppc::LC_BASE+0x70,ppc::LC_BASE+2*ppc::LC_STEP+0x124,0xffffffe4u};
  for (auto m : cases) {
    const uint32_t a = m+0x1cu;
    auto* pair = ppc::span(a,8,false);
    CHECK(pair);
    const size_t first = size_t(pair-mem) >> ppc::PAGE_SHIFT;
    const size_t last = size_t(pair-mem+7) >> ppc::PAGE_SHIFT;
    const auto set = [&](uint32_t owner,uint32_t count) {
      ppc::st32(c,mem,a,owner);
      ppc::st32(c,mem,a+4,count);
    };
    set(0,0x75);
    ppc::g_dirty[first] = ppc::g_dirty[last] = 0;
    const auto old = ppc::mem1_writes[0];
#ifdef S4_TEST_MUTEX_PAIR
    const auto locks = guest_sync::acquisitions, unlocks = guest_sync::releases;
#endif
    CHECK(invoke(acquire,m) == m);
    mutex_state(m,holder,1);
    CHECK(ppc::g_dirty[first] && ppc::g_dirty[last]);
    if (m == ppc::MEM1_BASE+0x40) CHECK(ppc::mem1_writes[0] == old+2);
    ppc::g_dirty[first] = ppc::g_dirty[last] = 0;
    CHECK(invoke(try_lock,m) == 1);
    mutex_state(m,holder,2);
    CHECK(ppc::g_dirty[last] && (first == last || !ppc::g_dirty[first]));
    CHECK(invoke(release,m) == m);
    mutex_state(m,holder,1);
    ppc::g_dirty[first] = ppc::g_dirty[last] = 0;
    CHECK(invoke(release,m) == m);
    mutex_state(m,0,0);
    CHECK(ppc::g_dirty[first] && ppc::g_dirty[last]);
    set(waiter,1);
    ppc::g_dirty[first] = ppc::g_dirty[last] = 0;
    CHECK(invoke(try_lock,m) == 0);
    CHECK(invoke(release,m) == m);
    CHECK(!ppc::g_dirty[first] && !ppc::g_dirty[last]);
    mutex_state(m,waiter,1);
    set(holder,0);
    CHECK(invoke(release,m) == m);
    mutex_state(m,holder,0xffffffffu);
    CHECK(invoke(acquire,m) == m);
    mutex_state(m,holder,0);
    set(0,0);
#ifdef S4_TEST_MUTEX_PAIR
    const bool plain = m <= ppc::RAM_SIZE-0x24 && !(m & 3) && first == last;
    CHECK(guest_sync::acquisitions == locks+plain);
    CHECK(guest_sync::releases == unlocks+plain);
#endif
  }
}

unsigned phase;
void contender(ppc::Context&,uint8_t*) {
  CHECK(phase == 1);
  phase = 2;
  CHECK(invoke(try_lock,obj) == 0);
  CHECK(invoke(acquire,obj) == obj);
  CHECK(phase == 3);
  mutex_state(obj,waiter,1);
  phase = 4;
  CHECK(invoke(release,obj) == obj);
}
void owner(ppc::Context&,uint8_t*) {
  CHECK(phase == 0);
  CHECK(invoke(acquire,obj) == obj);
  phase = 1;
  CHECK(sched::resume(waiter) == 1);
  CHECK(phase == 2 && sched::waiting(obj) && sched::self().priority == 3);
  sched::sleep(8);
  mutex_state(obj,holder,1);
  phase = 3;
  CHECK(invoke(release,obj) == obj);
  CHECK(phase == 4 && !sched::waiting(obj) && sched::self().priority == 16);
  mutex_state(obj,0,0);
  phase = 5;
}
void restored_waiter() {
  CHECK(state::init());
  guest_sync::mutex_init(obj);
  launch(holder,owner,16);
  launch(waiter,contender,3,false);
  CHECK(sched::run(1) == sched::Ran::Reached);
  CHECK(phase == 2 && sched::waiting(obj));
  state::save(1);
  const auto suspended = sched::hash();
  const auto memory = state::hash_memory();
  uint64_t final_threads = 0, final_memory = 0;
  for (int trial = 0; trial < 3; ++trial) {
    if (trial) {
      CHECK(state::load(1));
      CHECK(sched::hash() == suspended && state::hash_memory() == memory);
      CHECK(sched::waiting(obj));
      phase = 2; // host-only trace, not part of the guest checkpoint
    }
    CHECK(sched::run(12) == sched::Ran::Reached && phase == 5);
    CHECK(ppc::g_dirty[obj >> ppc::PAGE_SHIFT] == 1);
    if (!trial) {
      final_threads = sched::hash();
      final_memory = state::hash_memory();
    }
    CHECK(sched::hash() == final_threads && state::hash_memory() == final_memory);
    traces("restored");
  }
}

constexpr unsigned pairs = 131072, width = 32;
uint64_t elapsed;
void parked(ppc::Context&,uint8_t*) {
  sched::wait(sched::self().handle + 4);
  std::abort(); // releasing an unrelated mutex must not wake this thread
}
void bench(ppc::Context& c,uint8_t* mem) {
  const auto start = std::chrono::steady_clock::now();
  for (unsigned i = 0; i < pairs; ++i) {
    const auto address = obj + (i % width) * 0x40;
    c.r[3] = address;
    acquire(c,mem);
    c.r[3] = address;
    release(c,mem);
  }
  const auto done = std::chrono::steady_clock::now();
  elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(done-start).count();
  for (unsigned i = 0; i < width; ++i) mutex_state(obj+i*0x40,0,0);
}
void measure(unsigned others) {
  CHECK(state::init());
  for (unsigned i = 0; i < width; ++i) guest_sync::mutex_init(obj+i*0x40);
  for (unsigned i = 0; i < others; ++i) launch(waiter+4*i,parked,8);
  CHECK(sched::run(1) == sched::Ran::Reached);
  for (unsigned i = 0; i < others; ++i) CHECK(sched::waiting(waiter+4*i+4));
  launch(holder,bench,16);
  state::save(1);
#ifdef S4_TEST_MUTEX_PAIR
  const auto locks = guest_sync::acquisitions, unlocks = guest_sync::releases;
#endif
  CHECK(sched::run(2) == sched::Ran::Reached);
  CHECK(elapsed > 0 && ppc::g_dirty[obj >> ppc::PAGE_SHIFT] == 1);
  for (unsigned i = 0; i < others; ++i) CHECK(sched::waiting(waiter+4*i+4));
#ifdef S4_TEST_MUTEX_PAIR
  CHECK(guest_sync::acquisitions == locks+pairs && guest_sync::releases == unlocks+pairs);
#endif
  traces("measured");
  std::printf("synthetic %u %u %llu\n",others,pairs,(unsigned long long)elapsed);
}
} // namespace

int main() {
  acquire = resolve("OSLockMutex");
  release = resolve("OSUnlockMutex");
  try_lock = resolve("OSTryLockMutex");
  CHECK(acquire && release && try_lock);
  CHECK(resolve("OSFastMutex_Lock") == acquire && resolve("OSFastMutex_Unlock") == release);
  CHECK(state::init());
#ifdef S4_LOCAL_MUTEX_PAIR
#if S4_LOCAL_MUTEX_PAIR
  CHECK(sched::running_handle() == 0);
#endif
#endif
  launch(holder,boundaries,10);
  CHECK(sched::run(1) == sched::Ran::Reached);
  traces("boundaries");
  restored_waiter();
  measure(0);
  measure(31);
  std::puts("PASS synthetic mutex imports, bounds, contention and repeated restore");
}
