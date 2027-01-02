// SPDX-License-Identifier: GPL-3.0-or-later
#include "scheduler.h"
#include "arm64_stack.h"
#ifdef S4_TRACE_WAITS
#include "wait_trace.h"
#endif
#include "../platform/pages.h"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <type_traits>
#ifdef S4_PROFILE_SLICES
#include "slice_profile.h"
#include <chrono>
#endif

extern "C" void s4_fiber_switch(void** save_sp, void* load_sp);

namespace sched {
static_assert(std::is_trivially_copyable_v<State>);
static State* g;
static uint8_t* stacks;
#ifdef _WIN32
// Mapping lifetime belongs to the host, independent of the restored thread
// count. An older checkpoint can still refer to any previously used slot.
static bool committed[MAX_THREADS];
#endif
static void* host_sp;          // where run() waits. Never saved: it is the same function every time
static int current = -1;

State& state() { return *g; }
uint8_t* host_stack_top(int i) { return stacks + (size_t)(i + 1) * HOST_STACK; }
bool on_thread() { return current >= 0; }
Thread& self() { return g->threads[current]; }
#if defined(S4_LOCAL_MUTEX_PAIR) && S4_LOCAL_MUTEX_PAIR
uint32_t running_handle() { return on_thread() ? self().handle : 0; }
#endif
uint64_t now() { return g->now; }

void init() {
  if (!g) {
    g = static_cast<State*>(platform::map_pages((sizeof(State) + 0xFFFF) & ~size_t(0xFFFF)));
#ifdef _WIN32
    stacks = static_cast<uint8_t*>(platform::reserve_pages((size_t)MAX_THREADS * HOST_STACK));
#else
    stacks = static_cast<uint8_t*>(platform::map_pages((size_t)MAX_THREADS * HOST_STACK));
#endif
    if (!g || !stacks) { std::fputs("Not enough memory for the threads\n", stderr); std::exit(1); }
#ifndef _WIN32
    for (int i = 0; i < MAX_THREADS; ++i) platform::protect_pages(stacks + (size_t)i * HOST_STACK, platform::page_size());
#endif
  }
  std::memset(static_cast<void*>(g), 0, sizeof *g);
  current = -1;
}

// ---- fibers ----
void switch_out() {
  Thread& t = self();
  current = -1;
  s4_fiber_switch(reinterpret_cast<void**>(&t.host_sp), host_sp);
}

static void thread_main() {
  Thread& t = self();
  ppc::call(t.c, ppc::g_memory, t.entry);
  exit(t.c.r[3]);
}

static void prepare_stack(int index) {
  uint8_t* top = host_stack_top(index) - 128;      // room for what a function may use above its frame
  auto* s = reinterpret_cast<uint64_t*>(top);      // 16-byte aligned
#if defined(__x86_64__) && defined(_WIN32)
  *s = (uint64_t)(uintptr_t)&thread_main;
  s -= 11 + 22;
  std::memset(s, 0, 33 * 8);
  s[20] = 0x0000037F00001F80ull;                   // default float settings
  s[22] = (uint64_t)(uintptr_t)(host_stack_top(index) - HOST_STACK);
  s[23] = s[22] + platform::page_size();
  s[24] = (uint64_t)(uintptr_t)host_stack_top(index);
#elif defined(__x86_64__)
  *s = (uint64_t)(uintptr_t)&thread_main;
  s -= 7;
  std::memset(s, 0, 7 * 8);
  s[0] = 0x0000037F00001F80ull;
#elif defined(__aarch64__)
  s = prepare_arm64_stack(s, (uint64_t)(uintptr_t)&thread_main);
#endif
  g->threads[index].host_sp = (uint64_t)(uintptr_t)s;
}

// ---- choosing ----
static bool can_run(const Thread& t) { return t.status == Status::Ready && !t.suspended; }

static bool before(const Thread& a, const Thread& b) {
  return a.priority != b.priority ? a.priority < b.priority : a.order < b.order;
}

static int pick(int core) {
  int best = -1;
  for (uint32_t i = 0; i < g->used; ++i) {
    const Thread& t = g->threads[i];
    if (!can_run(t) || !(t.affinity >> core & 1)) continue;
    if (g->core_lock[core] && t.handle != g->core_lock[core]) continue;
    // A thread that turned off switching stays on its core
    bool held = false;
    for (int k = 0; k < CORES; ++k) held |= k != core && g->core_lock[k] && g->core_lock[k] == t.handle;
    if (!held && (best < 0 || before(t, g->threads[best]))) best = (int)i;
  }
  return best;
}

static void ready(Thread& t) {
  t.status = Status::Ready;
  t.wait_key = t.wait_owner = 0;
  t.deadline = NEVER;
  t.order = ++g->next_order;
}

// A thread that holds something others wait for is as important as the most important of them.
static void update_priorities() {
  for (uint32_t i = 0; i < g->used; ++i) g->threads[i].priority = g->threads[i].base_priority;
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t i = 0; i < g->used; ++i) {
      const Thread& w = g->threads[i];
      if (w.status != Status::Waiting || !w.wait_owner) continue;
      Thread* o = find(w.wait_owner);
      if (o && w.priority < o->priority) { o->priority = w.priority; changed = true; }
    }
  }
}

// Something changed: a more important thread on this core goes first, at once.
static void reconsider() {
  if (!on_thread()) return;
  const int best = pick((int)self().c.core);
  if (best != current && (best >= 0 || !can_run(self())) && (!can_run(self()) || before(g->threads[best], self()))) switch_out();
}

Ran run(uint64_t until) {
  for (;;) {
    for (;;) {                                     // whoever waited long enough, earliest first
      Thread* due = nullptr;
      for (uint32_t i = 0; i < g->used; ++i) {
        Thread& t = g->threads[i];
        if (t.status == Status::Waiting && t.deadline <= g->now &&
            (!due || t.deadline < due->deadline || (t.deadline == due->deadline && t.order < due->order))) due = &t;
      }
      if (!due) break;
      due->timed_out = 1;
      const bool owned = due->wait_owner != 0;
#ifdef S4_TRACE_WAITS
      if (wait_trace::out) wait_trace::report(*due, "timeout");
#endif
      ready(*due);
      if (owned) update_priorities();
    }
    if (g->now >= until) return Ran::Reached;
    int next = -1, core = 0;
    for (int k = 0; k < CORES && next < 0; ++k) {
      core = (int)((g->next_core + k) % CORES);
      next = pick(core);
    }
    if (next < 0) {                                // everyone waits: time jumps to the next thing that happens
      uint64_t soon = NEVER;
      for (uint32_t i = 0; i < g->used; ++i)
        if (g->threads[i].status == Status::Waiting && g->threads[i].deadline < soon) soon = g->threads[i].deadline;
      if (soon == NEVER && until == NEVER) return Ran::Deadlock;
      g->now = soon < until ? soon : until;
      continue;
    }
    g->next_core = (uint32_t)(core + 1) % CORES;
    ++g->switches;
    Thread& t = g->threads[next];
    t.c.core = (uint32_t)core;
    t.c.reserve = 0;                               // another thread may have written there
    current = next;
#ifdef S4_PROFILE_SLICES
    const auto begin = profile::observe ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
#endif
    s4_fiber_switch(&host_sp, reinterpret_cast<void*>((uintptr_t)t.host_sp));
#ifdef S4_PROFILE_SLICES
    if (profile::observe) {
      const auto elapsed = std::chrono::steady_clock::now() - begin;
      profile::observe(next, t.entry, t.c.lr, std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
    }
#endif
  }
}

// ---- threads ----
Thread* find(uint32_t handle) {
  if (handle)
    for (uint32_t i = 0; i < g->used; ++i)
      if (g->threads[i].status != Status::Free && g->threads[i].handle == handle) return &g->threads[i];
  return nullptr;
}

static uint32_t join_key(uint32_t handle) { return handle | 1; }   // handles are aligned, so this key is free

bool create(uint32_t handle, uint32_t entry, uint32_t r3, uint32_t r4, uint32_t stack_top, int priority, uint32_t affinity) {
  if (!handle || handle & 3 || find(handle)) return false;
  int i = 0;
  while (i < MAX_THREADS && g->threads[i].status != Status::Free) ++i;
  if (i == MAX_THREADS) return false;
#ifdef _WIN32
  // Keep the bottom page reserved and inaccessible. Commit before publishing
  // the handle so a failed request leaves guest state and queue order intact.
  if (!committed[i]) {
    const size_t guard = platform::page_size();
    if (guard >= HOST_STACK || !platform::commit_pages(host_stack_top(i) - HOST_STACK + guard,
                                                       HOST_STACK - guard)) return false;
    committed[i] = true;
  }
#endif
  if ((uint32_t)i >= g->used) g->used = (uint32_t)i + 1;
  Thread& t = g->threads[i];
  std::memset(static_cast<void*>(&t), 0, sizeof t);
  t.handle = handle; t.entry = entry;
  t.priority = t.base_priority = priority;
  t.affinity = affinity & 7 ? affinity & 7 : 7;
  t.c.r[1] = (stack_top & ~15u) - 16;
  t.c.r[3] = r3; t.c.r[4] = r4;
  if (on_thread()) { t.c.r[2] = self().c.r[2]; t.c.r[13] = self().c.r[13]; }   // the game's two data pointers
  t.suspended = 1;
  ready(t);
  prepare_stack(i);
  return true;
}

uint32_t resume(uint32_t handle) {
  Thread* t = find(handle);
  if (!t) return 0;
  const uint32_t was = t->suspended;
  if (was && --t->suspended == 0) { t->order = ++g->next_order; reconsider(); }
  return was;
}

uint32_t suspend(uint32_t handle) {
  Thread* t = find(handle);
  if (!t) return 0;
  const uint32_t was = t->suspended++;
  if (on_thread() && t == &self()) switch_out();
  return was;
}

void set_priority(uint32_t handle, int priority) {
  if (Thread* t = find(handle)) { t->base_priority = priority; update_priorities(); reconsider(); }
}

void set_affinity(uint32_t handle, uint32_t affinity) {
  if (Thread* t = find(handle); t && affinity & 7) {
    t->affinity = affinity & 7;
    if (on_thread() && t == &self() && !(t->affinity >> t->c.core & 1)) switch_out();
  }
}

void (*on_finish)(Thread&);
static void finish(Thread& t, uint32_t value) {
  t.exit_value = value;
#ifdef S4_TRACE_WAITS
  if (wait_trace::out && t.status == Status::Waiting) wait_trace::report(t, "cancel");
#endif
  if (on_finish) on_finish(t);
  t.status = t.detached ? Status::Free : Status::Done;
  t.wait_key = t.wait_owner = 0;
  for (auto& lock : g->core_lock) if (lock == t.handle) lock = 0;
  wake(join_key(t.handle));
  update_priorities();
}

void exit(uint32_t value) {
  finish(self(), value);
  switch_out();
  std::abort();                                    // a finished thread is never chosen again
}

void cancel(uint32_t handle) {
  Thread* t = find(handle);
  if (!t || t->status == Status::Done) return;
  if (on_thread() && t == &self()) exit(0xFFFFFFFFu);
  finish(*t, 0xFFFFFFFFu);
}

void detach(uint32_t handle) {
  if (Thread* t = find(handle)) {
    t->detached = 1;
    if (t->status == Status::Done) t->status = Status::Free;
  }
}

bool join(uint32_t handle, uint32_t* exit_value) {
  Thread* t = find(handle);
  if (!t || t->detached || t == &self()) return false;
  while (t->status != Status::Done) {
    wait(join_key(handle));
    if (t->handle != handle || t->status == Status::Free) return false;   // someone else joined it first
  }
  if (exit_value) *exit_value = t->exit_value;
  t->status = Status::Free;
  return true;
}

// ---- waiting ----
#ifdef S4_TRACE_WAITS
bool wait(uint32_t key, uint64_t ticks, uint32_t owner, std::source_location site) {
#else
bool wait(uint32_t key, uint64_t ticks, uint32_t owner) {
#endif
  Thread& t = self();
  t.status = Status::Waiting;
  t.wait_key = key;
  t.wait_owner = owner;
  t.timed_out = 0;
  t.deadline = ticks >= NEVER - g->now ? NEVER : g->now + ticks;
  t.order = ++g->next_order;
#ifdef S4_TRACE_WAITS
  if (wait_trace::out) wait_trace::begin(t, site);
#endif
  if (owner) update_priorities();
  switch_out();
  return !t.timed_out;
}

void sleep(uint64_t ticks) { wait(0, ticks); }

bool waiting(uint32_t key) {
  for (uint32_t i = 0; i < g->used; ++i)
    if (g->threads[i].status == Status::Waiting && g->threads[i].wait_key == key) return true;
  return false;
}

int wake_later(uint32_t key, int count) {
  int woken = 0;
  bool owned = false;
  while (key && woken < count) {
    Thread* best = nullptr;
    for (uint32_t i = 0; i < g->used; ++i) {
      Thread& t = g->threads[i];
      if (t.status == Status::Waiting && t.wait_key == key && (!best || before(t, *best))) best = &t;
    }
    if (!best) break;
    owned |= best->wait_owner != 0;
#ifdef S4_TRACE_WAITS
    if (wait_trace::out) wait_trace::report(*best, "wake");
#endif
    ready(*best);
    ++woken;
  }
  if (owned) update_priorities();
  return woken;
}

int wake(uint32_t key, int count) {
  const int woken = wake_later(key, count);
  if (woken && on_thread() && self().status == Status::Ready) reconsider();
  return woken;
}

void yield() { self().order = ++g->next_order; switch_out(); }

bool lock_core(bool on) {
  uint32_t& lock = g->core_lock[self().c.core];
  const bool was = lock == self().handle;
  if (on) lock = self().handle;
  else if (was) { lock = 0; reconsider(); }
  return was;
}

// ---- hash ----
uint64_t hash() {
  uint64_t h = 0x9E3779B97F4A7C15ull;
  auto add = [&h](const void* p, size_t n) {
    for (size_t i = 0; i < n; i += 8) {
      uint64_t v = 0;
      std::memcpy(&v, static_cast<const uint8_t*>(p) + i, n - i < 8 ? n - i : 8);
      h = (h ^ v) * 0xFF51AFD7ED558CCDull;
      h ^= h >> 32;
    }
  };
  add(g, offsetof(State, threads));
  for (uint32_t i = 0; i < g->used; ++i)
    if (g->threads[i].status != Status::Free) { add(&i, 4); add(&g->threads[i], offsetof(Thread, host_sp)); }
  return h;
}
}  // namespace sched

// ---- what the generated code asks for ----
namespace ppc {
void loop_poll(Context&) {
  sched::state().now += sched::SLICE_TICKS;
  sched::switch_out();                             // the other cores get their turn
}
uint32_t spr_read(Context& c, uint32_t n) {
  switch (n) {
    case 268: case 284: return (uint32_t)++sched::state().now;          // time base, low and high half
    case 269: case 285: return (uint32_t)(sched::state().now >> 32);
    case 1007: return c.core;                                           // which core am I on
    default: fatal(c, "read of a special register", n);
  }
}
void spr_write(Context& c, uint32_t n, uint32_t) { fatal(c, "write to a special register", n); }
void fatal(Context& c, const char* what, uint32_t a) {
  std::fflush(stdout);
  std::fprintf(stderr, "STOPPED: %s: %08X\n", what, a);
  if (sched::on_thread()) std::fprintf(stderr, "  thread %08X on core %u, started at %08X\n", sched::self().handle, c.core, sched::self().entry);
  std::fprintf(stderr, "  lr %08X  ctr %08X  sp %08X  r3 %08X  r4 %08X\n", c.lr, c.ctr, c.r[1], c.r[3], c.r[4]);
  std::fflush(stderr);
  std::_Exit(3);
}
}  // namespace ppc
