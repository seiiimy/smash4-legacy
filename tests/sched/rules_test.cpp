// The scheduler's rules, one at a time. Threads here are small C++ functions placed at made-up guest
// addresses. SPDX-License-Identifier: GPL-3.0-or-later
#include "../../runtime/sched/sync.h"
#include "../../runtime/state/save.h"
#include <cfenv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

using namespace sched;
static char trace[4096];                           // what happened, in order
static size_t trace_n;
static void say(char x) { if (trace_n < sizeof trace - 1) trace[trace_n++] = x, trace[trace_n] = 0; }
static int failures, checks;
static void expect(const char* what, bool ok) { ++checks; if (!ok) { ++failures; printf("FAILED %s   [%s]\n", what, trace); } }
static void expect_trace(const char* what, const char* wanted) { expect(what, !strcmp(trace, wanted)); }

constexpr uint32_t CODE = 0x02000000, OBJ = 0x10000000, FIRST_HANDLE = 0x10010000;
static uint32_t next_code, next_thread;
using Body = void (*)(uint32_t arg);
static Body bodies[64];
template <int N> static void stub(ppc::Context& c, uint8_t*) { bodies[N](c.r[3]); }
template <int... N> static ppc::Fn stub_at(int i, std::integer_sequence<int, N...>) { static const ppc::Fn f[] = {stub<N>...}; return f[i]; }
static uint32_t thread(Body body, uint32_t arg, int priority, uint32_t affinity, bool start = true) {
  const uint32_t i = next_code++, at = CODE + i * 4, h = FIRST_HANDLE + next_thread++ * 0x800;
  bodies[i] = body;
  ppc::set_function(at, stub_at((int)i, std::make_integer_sequence<int, 64>()));
  if (!create(h, at, arg, 0, 0x20000000 + next_thread * 0x10000, priority, affinity)) { puts("no thread"); exit(1); }
  if (start) resume(h);
  return h;
}
static void begin() {
  if (!state::init()) { puts("not enough memory for scheduler tests"); std::exit(2); }
  next_code = next_thread = 0; trace_n = 0; trace[0] = 0;
}
constexpr uint64_t MS = TICKS_PER_SECOND / 1000;
static uint32_t other;

#ifdef _WIN32
// Check actual mappings rather than relying on a count from the allocator.
static bool stack_layout(int live) {
  SYSTEM_INFO info{};
  GetSystemInfo(&info);
  auto* base = host_stack_top(0) - HOST_STACK;
  for (int i = 0; i < MAX_THREADS; ++i) {
    auto* bottom = host_stack_top(i) - HOST_STACK;
    MEMORY_BASIC_INFORMATION guard{}, usable{};
    if (bottom != base + i * HOST_STACK ||
        !VirtualQuery(bottom, &guard, sizeof guard) || guard.AllocationBase != base ||
        guard.State != MEM_RESERVE ||
        !VirtualQuery(bottom + info.dwPageSize, &usable, sizeof usable) ||
        usable.AllocationBase != base) return false;
    if (i < live) {
      if (usable.State != MEM_COMMIT || usable.Protect != PAGE_READWRITE ||
          usable.BaseAddress != bottom + info.dwPageSize ||
          usable.RegionSize != HOST_STACK - info.dwPageSize) return false;
    } else if (usable.State != MEM_RESERVE) return false;
  }
  return true;
}
#endif

static void indexed_scheduling() {
  constexpr uint32_t a = OBJ, b = OBJ + 0x4c4, absent = OBJ + 0x988;
  static_assert((a * 0x9e3779b9u >> 26) == (b * 0x9e3779b9u >> 26));
  static_assert((a * 0x9e3779b9u >> 26) == (absent * 0x9e3779b9u >> 26));
  begin();
  // Force the contenders into slots 63 and 64. Leave preceding threads suspended.
  bool occupied = true;
  for (uint32_t i = 0; i < 63; ++i)
    occupied &= create(0x18000000u + 4 * i, CODE, 0, 0, 0x24000000u, 2, 1);
  expect("occupy lower slots", occupied);
  thread([](uint32_t) { say(wait(a) ? 'L' : '!'); }, 0, 7, 1);
  thread([](uint32_t) { say(wait(a) ? 'H' : '!'); }, 0, 4, 1);
  thread([](uint32_t) { say(wait(b) ? 'B' : '!'); }, 0, 8, 1);
  const auto sender = thread([](uint32_t) {
    if (wake(0) || wake(a, 0) || wake(a, -1) || wake(absent) || waiting(absent)) say('!');
    say('1');
    if (wake(a, 1) != 1 || !waiting(a) || !waiting(b)) say('!');
    say('2');
    if (wake_later(b) != 1 || waiting(b)) say('!');
    say('3');
    if (wake(a) != 1 || waiting(a)) say('!');
    say('4');
  }, 0, 20, 1, false);
  run(MS);
  expect("waiters across the slot boundary", waiting(a) && waiting(b));
  state::save(1);
  const auto saved = sched::hash();
  expect("resume sender", resume(sender) == 1);
  run(2 * MS);
  expect_trace("collisions preserve priority, count and deferred wakes", "1H23LB4");
  const auto done = sched::hash();
  run(3 * MS);
  expect("restore before host lookup", state::load(1) && sched::hash() == saved && waiting(a));
  expect("host wake uses restored slots before run", wake_later(a, 1) == 1 && waiting(a));
  run(2 * MS);
  expect_trace("host chose the higher slot first", "1H23LB4H");
  expect("restore before guest lookup", state::load(1) && resume(sender) == 1);
  run(2 * MS);
  expect("replayed hash matches", sched::hash() == done);
  expect_trace("restore rebuilds all candidates", "1H23LB4H1H23LB4");

  begin();
  thread([](uint32_t) {
    say(wait(a, 2 * MS) ? 'A' : '!');
    say(!wait(b, 3 * MS) && now() == 3 * MS + MS / 2 ? 'B' : '!');
  }, 0, 4, 1);
  thread([](uint32_t) {
    sleep(MS / 2);
    if (wake(a) != 1 || !waiting(b)) say('!');
    sleep(MS);
    say('T');
  }, 0, 10, 1);
  run(2 * MS);
  expect_trace("earlier deadline replaced after wake", "AT");
  run(4 * MS);
  expect_trace("later wait still expires on time", "ATB");

  begin();
  other = thread([](uint32_t) { wait(a, MS); say('!'); }, 0, 4, 1);
  thread([](uint32_t) {
    detach(other);
    cancel(other);
    if (waiting(a) || wake(a)) say('!');
    thread([](uint32_t) { say(wait(b) ? 'K' : '!'); }, 0, 6, 1);
    if (!waiting(b) || wake(b) != 1) say('!');
  }, 0, 15, 1);
  run(3 * MS);
  expect_trace("cancelled slot reused with a different key", "K");
}

int main() {
  begin();
#ifdef _WIN32
  expect("stack slots start reserved", stack_layout(0));
#endif
  thread([](uint32_t) { sleep(4 * MS); say('a'); }, 0, 10, 1);
  run(MS);
  state::save(1);
  auto* bottom = host_stack_top(0) - HOST_STACK;
  auto second = thread([](uint32_t) { sleep(2 * MS); say('b'); }, 0, 10, 1);
  run(2 * MS);
  state::save(2);
  run(6 * MS);
  expect("restore with both slots", state::load(2));
  run(6 * MS);
  expect("restore before second creation", state::load(1) && !find(second));
  thread([](uint32_t) { sleep(MS); say('c'); }, 0, 10, 1);
  run(6 * MS);
  expect_trace("replay and reuse second slot", "babaca");

  // Save an already-running Ready fiber while it is suspended. A new entry
  // then overwrites the same slot, including the local used after resume.
  begin();
  thread([](uint32_t) {}, 0, 10, 1, false);  // keep the first slot occupied
  static uintptr_t marker_address;
  const auto pause_with_marker = [](uint32_t arg) {
    volatile char marker = (char)arg;
    marker_address = (uintptr_t)&marker;
    say(marker);
    suspend(self().handle);
    say(marker);
  };
  const auto saved = thread(pause_with_marker, 'a', 10, 1);
  run(MS);
  const auto address = marker_address;
  const auto* slot = &sched::state().threads[1];
  const auto entry = slot->entry;
  expect("saved second slot suspended and ready",
         find(saved) == slot && slot->status == Status::Ready && slot->suspended == 1);
  state::save(1);
  detach(saved);
  cancel(saved);
  const auto replacement = thread(pause_with_marker, 'b', 10, 1);
  run(2 * MS);
  expect("different entry reused same stack location",
         find(replacement) == slot && slot->entry != entry && address && marker_address == address);
  expect_trace("replacement suspended over saved marker", "ab");
  expect("restore overwritten ready stack", state::load(1) && !find(replacement) &&
         find(saved) == slot && slot->entry == entry && slot->status == Status::Ready && slot->suspended == 1);
  expect("resume original suspended fiber", resume(saved) == 1);
  run(2 * MS);
  expect_trace("restored original stack local", "aba");

  begin();
  expect("stack address stable across restart", bottom == host_stack_top(0) - HOST_STACK);
#ifdef _WIN32
  expect("restart retains committed slots and guards", stack_layout(2));
#endif
  thread([](uint32_t) { say('c'); }, 0, 20, 1); thread([](uint32_t) { say('a'); }, 0, 5, 1); thread([](uint32_t) { say('b'); }, 0, 5, 1);
  run(MS); expect_trace("important first, then first come", "abc");

  begin();
  for (uint32_t i = 0; i < 3; ++i) thread([](uint32_t a) { for (int k = 0; k < 2; ++k) { say((char)a); yield(); } }, 'a' + i, 10, 1);
  run(MS); expect_trace("yield takes turns among equals", "abcabc");

  begin();
  thread([](uint32_t) { say('1'); wait(OBJ); say('4'); }, 0, 5, 1); thread([](uint32_t) { say('2'); say('3'); wake(OBJ); say('5'); }, 0, 10, 1);
  run(MS); expect_trace("waking a more important thread runs it at once", "12345");

  begin();
  thread([](uint32_t) { wait(OBJ); say('b'); }, 0, 20, 1); thread([](uint32_t) { sleep(100); say('a'); wake(OBJ); say('c'); }, 0, 10, 1);
  run(MS); expect_trace("waking a less important one does not", "acb");

  begin();
  thread([](uint32_t) { sleep(3 * MS); say('3'); }, 0, 5, 1); thread([](uint32_t) { sleep(MS); say('1'); }, 0, 9, 2); thread([](uint32_t) { sleep(2 * MS); say('2'); }, 0, 9, 4);
  run(10 * MS); expect_trace("sleepers wake in time order", "123"); expect("time stops where asked", now() == 10 * MS);

  begin();
  thread([](uint32_t) { say(wait(OBJ, 2 * MS) ? 'n' : 't'); say(now() >= 2 * MS && now() < 2 * MS + 100 ? 'k' : 'x'); }, 0, 5, 1);
  run(10 * MS); expect_trace("a wait can run out of time", "tk");

  begin();                                         // a loop on core 0 waits for core 1
  thread([](uint32_t) { while (!ppc::ld32(self().c, ppc::g_memory, OBJ)) ppc::backedge(self().c); say('b'); }, 0, 5, 1);
  thread([](uint32_t) { say('a'); ppc::st32(self().c, ppc::g_memory, OBJ, 1); }, 0, 25, 2);
  run(MS); expect_trace("a thread that spins lets the other cores work", "ab");

  begin();                                         // the same core: only a more important thread gets in
  thread([](uint32_t) { for (int i = 0; i < 100000; ++i) ppc::backedge(self().c); say('b'); }, 0, 10, 1);
  thread([](uint32_t) { say('c'); }, 0, 10, 1); thread([](uint32_t) { sleep(5000); say('a'); }, 0, 2, 1);
  run(100 * MS); expect_trace("equals do not interrupt each other, important ones do", "abc");

  begin();                                         // mutex: recursion, order, fairness
  thread([](uint32_t) { guest_sync::mutex_init(OBJ); guest_sync::mutex_lock(OBJ); guest_sync::mutex_lock(OBJ); say('1'); sleep(MS); guest_sync::mutex_unlock(OBJ); sleep(MS); say('2'); guest_sync::mutex_unlock(OBJ); say('5'); }, 0, 15, 1);
  thread([](uint32_t) { sleep(10); say(guest_sync::mutex_try(OBJ) ? 'x' : 'n'); guest_sync::mutex_lock(OBJ); say('4'); guest_sync::mutex_unlock(OBJ); }, 0, 12, 1);
  thread([](uint32_t) { sleep(20); guest_sync::mutex_lock(OBJ); say('3'); guest_sync::mutex_unlock(OBJ); }, 0, 4, 1);
  run(20 * MS); expect_trace("a mutex locks twice and goes to the most important", "1n2345");

  begin();                                         // priority inheritance
  other = thread([](uint32_t) { guest_sync::mutex_init(OBJ); guest_sync::mutex_lock(OBJ); say('l'); for (int i = 0; i < 20000; ++i) ppc::backedge(self().c); say(self().priority == 2 ? 'r' : 'x'); guest_sync::mutex_unlock(OBJ); say(self().priority == 25 ? 'e' : 'x'); }, 0, 25, 1);
  thread([](uint32_t) { sleep(1000); guest_sync::mutex_lock(OBJ); say('H'); guest_sync::mutex_unlock(OBJ); }, 0, 2, 1);
  thread([](uint32_t) { sleep(2000); say('m'); }, 0, 10, 1);
  run(50 * MS); expect_trace("the holder of a lock is as important as who waits for it", "lrHme");

  begin();                                         // events
  guest_sync::event_init(OBJ, false, true);
  for (uint32_t i = 0; i < 2; ++i) thread([](uint32_t a) { guest_sync::event_wait(OBJ); say((char)a); }, 'a' + i, 10, 1);
  thread([](uint32_t) { guest_sync::event_signal(OBJ); say('1'); sleep(100); guest_sync::event_signal(OBJ); guest_sync::event_signal(OBJ); say(guest_sync::event_wait(OBJ, 0) ? 'y' : 'x'); say(guest_sync::event_wait(OBJ, 0) ? 'x' : 'n'); }, 0, 20, 2);
  run(MS); expect_trace("an automatic event lets one through", "1aynb");

  begin();
  guest_sync::event_init(OBJ, false, false);
  for (uint32_t i = 0; i < 2; ++i) thread([](uint32_t a) { guest_sync::event_wait(OBJ); say((char)a); }, 'a' + i, 10, 1);
  thread([](uint32_t) { guest_sync::event_signal(OBJ); say(guest_sync::event_wait(OBJ) ? 'y' : 'x'); guest_sync::event_reset(OBJ); say(guest_sync::event_wait(OBJ, 10) ? 'x' : 't'); }, 0, 20, 1);
  run(MS); expect_trace("a manual event lets everyone through until reset", "abyt");

  begin();                                         // semaphore
  guest_sync::semaphore_init(OBJ, 1);
  thread([](uint32_t) { for (int i = 0; i < 3; ++i) { guest_sync::semaphore_wait(OBJ); say('w'); } }, 0, 10, 1);
  thread([](uint32_t) { say('1'); guest_sync::semaphore_signal(OBJ); say('2'); guest_sync::semaphore_signal(OBJ); say('3'); }, 0, 20, 1);
  run(MS); expect_trace("a semaphore counts", "w1w2w3");

  begin();                                         // message queue of 2: a full one blocks, urgent goes first
  guest_sync::queue_init(OBJ, OBJ + 0x100, 2);
  thread([](uint32_t) { for (uint32_t i = 'a'; i < 'd'; ++i) guest_sync::queue_send(OBJ, {{i, 0, 0, 0}}, true, false); say('.'); say(guest_sync::queue_send(OBJ, {{'z', 0, 0, 0}}, false, false) ? 'x' : 'f'); }, 0, 10, 1);
  thread([](uint32_t) { guest_sync::Message m; guest_sync::queue_receive(OBJ, m, true); say((char)m.v[0]); guest_sync::queue_receive(OBJ, m, true); say((char)m.v[0]); guest_sync::queue_send(OBJ, {{'u', 0, 0, 0}}, true, true);
    while (guest_sync::queue_receive(OBJ, m, false)) say((char)m.v[0]); }, 0, 20, 1);
  run(MS); expect_trace("a message queue blocks when full and keeps order", ".fabuc");

  begin();                                         // condition variable
  guest_sync::mutex_init(OBJ); guest_sync::cond_init(OBJ + 0x40);
  thread([](uint32_t) { guest_sync::mutex_lock(OBJ); say('1'); guest_sync::cond_wait(OBJ + 0x40, OBJ); say('4'); say(ppc::ld32(self().c, ppc::g_memory, OBJ + 0x1C) == self().handle ? 'o' : 'x'); guest_sync::mutex_unlock(OBJ); }, 0, 10, 1);
  thread([](uint32_t) { guest_sync::mutex_lock(OBJ); say('2'); guest_sync::cond_signal(OBJ + 0x40); say('3'); guest_sync::mutex_unlock(OBJ); }, 0, 5, 1);
  run(MS); expect_trace("a condition signalled too early is not kept", "231");
  begin();
  guest_sync::mutex_init(OBJ); guest_sync::cond_init(OBJ + 0x40);
  thread([](uint32_t) { guest_sync::mutex_lock(OBJ); say('1'); guest_sync::cond_wait(OBJ + 0x40, OBJ); say('4'); say(ppc::ld32(self().c, ppc::g_memory, OBJ + 0x1C) == self().handle ? 'o' : 'x'); guest_sync::mutex_unlock(OBJ); }, 0, 5, 1);
  thread([](uint32_t) { guest_sync::mutex_lock(OBJ); say('2'); guest_sync::cond_signal(OBJ + 0x40); say('3'); guest_sync::mutex_unlock(OBJ); }, 0, 10, 1);
  run(MS); expect_trace("a condition gives the lock back", "1234o");

  begin();                                         // join, exit value, suspend, cancel
  other = thread([](uint32_t) { sleep(MS); say('1'); sched::exit(77); }, 0, 20, 2);
  thread([](uint32_t) { uint32_t v = 0; say(join(other, &v) && v == 77 ? '2' : 'x'); say(find(other) ? 'x' : '3'); }, 0, 10, 1);
  run(10 * MS); expect_trace("join waits and returns the exit value", "123");
  begin();
  other = thread([](uint32_t) { for (;;) { say('s'); sleep(MS); } }, 0, 20, 2);
  thread([](uint32_t) { sleep(MS / 2); suspend(other); say('('); sleep(3 * MS); say(')'); resume(other); sleep(3 * MS / 2); cancel(other); say('.'); }, 0, 10, 1);
  run(20 * MS); expect_trace("suspend holds a thread, cancel ends it", "s()ss.");

  begin();
  thread([](uint32_t) { lock_core(true); wake(OBJ); say('1'); lock_core(false); say('3'); }, 0, 10, 1); other = thread([](uint32_t) { wait(OBJ); say('2'); }, 0, 5, 1);
  run(MS); expect_trace("with switching off, an important thread waits its turn", "123");

  begin();                                         // every thread keeps its own rounding mode
  thread([](uint32_t) { std::fesetround(FE_DOWNWARD); sleep(MS); say(std::fegetround() == FE_DOWNWARD ? 'd' : 'x'); }, 0, 10, 1);
  thread([](uint32_t) { std::fesetround(FE_UPWARD); sleep(MS); say(std::fegetround() == FE_UPWARD ? 'u' : 'x'); }, 0, 10, 1);
  run(5 * MS); expect_trace("rounding mode belongs to the thread", "du"); expect("the host keeps its own", std::fegetround() == FE_TONEAREST);

  begin();                                         // a save in the middle of a function, on a deep stack
  struct Deep { static uint32_t down(uint32_t n) { volatile uint32_t here = n * 3; if (!n) { sleep(MS); return 1; } const uint32_t v = down(n - 1); return v + here; } };
  thread([](uint32_t) { const uint32_t v = Deep::down(300); say(v == 1 + 3 * 300 * 301 / 2 ? 'k' : 'x'); }, 0, 10, 1);
  run(MS / 2); state::save(1); const uint64_t at_save = sched::hash();
  run(5 * MS); const uint64_t after = sched::hash(); expect_trace("a deep call finishes", "k");
  for (int i = 0; i < 3; ++i) { state::load(1); expect("load gives the saved threads", sched::hash() == at_save); run(5 * MS); expect("and they end the same way", sched::hash() == after); }
  expect_trace("the same call returns once per load", "kkkk");

  begin();                                         // longjmp inside a thread, and again after going back
  struct Jump { static void down(uint32_t n) { volatile uint32_t here = n; if (!n) { sleep(MS); throw ppc::LongJump{}; } down(n - 1); say((char)here); } };
  thread([](uint32_t) { try { Jump::down(20); } catch (const ppc::LongJump&) { say('j'); } }, 0, 10, 1);
  run(MS / 2); state::save(1); run(5 * MS); state::load(1); run(5 * MS);
  expect_trace("a long jump leaves deep calls, also after a load", "jj");

  begin();
  thread([](uint32_t) { wait(OBJ); }, 0, 10, 1);
  expect("a deadlock is reported", run(NEVER) == Ran::Deadlock);
  begin();
  for (int i = 0; i < 60; ++i) thread([](uint32_t) { sleep(10); say('.'); }, 0, 10, 7);
  run(MS); expect("sixty threads all finish", trace_n == 60);
#ifdef _WIN32
  expect("sixty committed stacks, remaining slots reserved", stack_layout(60));
#endif

  indexed_scheduling();
  printf("%d checks, %d failed\n%s\n", checks, failures, failures ? "FAILED" : "PASS");
  return failures != 0;
}
