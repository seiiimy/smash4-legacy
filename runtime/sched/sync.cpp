// SPDX-License-Identifier: GPL-3.0-or-later
#include "sync.h"

namespace guest_sync {
using sched::self;
// Any thread's registers do for reaching memory: they are only used to report an error.
static ppc::Context& ctx() { static ppc::Context host{}; return sched::on_thread() ? self().c : host; }
static uint32_t rd(uint32_t a) { return ppc::ld32(ctx(), ppc::g_memory, a); }
static void wr(uint32_t a, uint32_t v) { ppc::st32(ctx(), ppc::g_memory, a, v); }

// ---- mutex: owner at 0x1C, count at 0x20 ----
void mutex_init(uint32_t m) { for (uint32_t i = 0; i < 0x2C; i += 4) wr(m + i, 0); wr(m, 0x6D557458); }
static void take(uint32_t m, uint32_t count) {
  // Waiting names the owner, so the owner gets the waiter's priority meanwhile
  while (const uint32_t owner = rd(m + 0x1C)) sched::wait(m, sched::NEVER, owner);
  wr(m + 0x1C, self().handle);
  wr(m + 0x20, count);
}
#if defined(S4_LOCAL_MUTEX_PAIR) && S4_LOCAL_MUTEX_PAIR
// A plain owner/count pair in one main-RAM page. The guest runs on
// one host thread. Neither original word access yields or calls the
// guest. Keep all other memory, waits and recursive changes scalar.
template<bool Unlock>
static S4_HOT bool mutex_pair(uint32_t m) {
  constexpr uint32_t page = 1u << ppc::PAGE_SHIFT;
  if (m > ppc::RAM_SIZE - 0x24u || (m & 3u)) return false;
  const uint32_t at = m + 0x1Cu;
  if ((at & (page - 1u)) > page - 8u) return false;
  const uint32_t me = sched::running_handle();
  if (!me) return false;
  const uint64_t owned = ppc::swapped((uint64_t(me) << 32) | uint64_t(1));
  auto* const pair = ppc::g_memory + at;
  if constexpr (Unlock) {
    uint64_t current;
    std::memcpy(&current, pair, sizeof current);
    if (current != owned) return false;
  } else {
    uint32_t owner;
    std::memcpy(&owner, pair, sizeof owner);
    if (owner) return false;
  }
  const uint64_t next = Unlock ? 0 : owned;
  std::memcpy(pair, &next, sizeof next);
  ppc::g_dirty[at >> ppc::PAGE_SHIFT] = 1;
#ifdef S4_TEST_MUTEX_PAIR
  extern void observe_mutex_pair(bool unlock);
  observe_mutex_pair(Unlock);
#endif
  // The awakened waiter may acquire immediately. No write after wake.
  if constexpr (Unlock) sched::wake(m);
  return true;
}
#endif
void mutex_lock(uint32_t m) {
#if defined(S4_LOCAL_MUTEX_PAIR) && S4_LOCAL_MUTEX_PAIR
  if (mutex_pair<false>(m)) return;
#endif
  if (rd(m + 0x1C) == self().handle) wr(m + 0x20, rd(m + 0x20) + 1);
  else take(m, 1);
}
bool mutex_try(uint32_t m) {
  const uint32_t owner = rd(m + 0x1C);
  if (owner && owner != self().handle) return false;
  mutex_lock(m);
  return true;
}
static void release(uint32_t m) { wr(m + 0x1C, 0); wr(m + 0x20, 0); sched::wake(m); }
void mutex_unlock(uint32_t m) {
#if defined(S4_LOCAL_MUTEX_PAIR) && S4_LOCAL_MUTEX_PAIR
  if (mutex_pair<true>(m)) return;
#endif
  if (rd(m + 0x1C) != self().handle) return;
  const uint32_t n = rd(m + 0x20) - 1;
  if (n) wr(m + 0x20, n); else release(m);
}

// ---- condition ----
void cond_init(uint32_t c) { for (uint32_t i = 0; i < 0x1C; i += 4) wr(c + i, 0); wr(c, 0x634E6456); }
void cond_wait(uint32_t c, uint32_t m) {
  const uint32_t count = rd(m + 0x20);
  // If letting go of the lock let another thread run at once, its signal could come before this thread
  // waits, and be lost. So the others only become ready here, and run once this one waits.
  wr(m + 0x1C, 0); wr(m + 0x20, 0);
  sched::wake_later(m);
  sched::wait(c);
  take(m, count);
}
void cond_signal(uint32_t c) { sched::wake(c); }

// ---- event: value at 0x0C, mode at 0x20 (0 manual, 1 automatic) ----
void event_init(uint32_t e, bool value, bool automatic) {
  for (uint32_t i = 0; i < 0x24; i += 4) wr(e + i, 0);
  wr(e, 0x65566E54); wr(e + 0x0C, value); wr(e + 0x20, automatic);
}
void event_signal(uint32_t e) {
  if (rd(e + 0x0C)) return;
  if (!rd(e + 0x20)) { wr(e + 0x0C, 1); sched::wake(e); return; }
  if (!sched::wake(e, 1)) wr(e + 0x0C, 1);         // a waiting thread uses the signal up
}
void event_signal_all(uint32_t e) {
  if (rd(e + 0x0C)) return;
  if (!rd(e + 0x20) || !sched::waiting(e)) wr(e + 0x0C, 1);
  sched::wake(e);
}
void event_reset(uint32_t e) { wr(e + 0x0C, 0); }
bool event_wait(uint32_t e, uint64_t ticks) {
  if (rd(e + 0x0C)) { if (rd(e + 0x20)) wr(e + 0x0C, 0); return true; }
  return ticks ? sched::wait(e, ticks) : false;
}

// ---- semaphore: count at 0x0C ----
void semaphore_init(uint32_t s, int32_t count) {
  for (uint32_t i = 0; i < 0x20; i += 4) wr(s + i, 0);
  wr(s, 0x73506852); wr(s + 0x0C, (uint32_t)count);
}
int32_t semaphore_try(uint32_t s) {
  const int32_t n = (int32_t)rd(s + 0x0C);
  if (n > 0) wr(s + 0x0C, (uint32_t)n - 1);
  return n;
}
int32_t semaphore_wait(uint32_t s) {
  for (;;) { const int32_t n = semaphore_try(s); if (n > 0) return n; sched::wait(s); }
}
int32_t semaphore_signal(uint32_t s) {
  const int32_t n = (int32_t)rd(s + 0x0C);
  wr(s + 0x0C, (uint32_t)n + 1);
  sched::wake(s);
  return n;
}

// ---- message queue: messages 0x2C, size 0x30, first 0x34, used 0x38 ----
// Senders wait on the queue's own address, receivers on its receive list at 0x1C.
void queue_init(uint32_t q, uint32_t messages, uint32_t size) {
  for (uint32_t i = 0; i < 0x3C; i += 4) wr(q + i, 0);
  wr(q, 0x6D536751); wr(q + 0x2C, messages); wr(q + 0x30, size);
}
bool queue_send(uint32_t q, const Message& message, bool block, bool urgent) {
  const Message copy = message;
  while (rd(q + 0x38) >= rd(q + 0x30)) { if (!block) return false; sched::wait(q); }
  const uint32_t size = rd(q + 0x30), used = rd(q + 0x38);
  uint32_t first = rd(q + 0x34), at = (first + used) % size;
  if (urgent) { first = (first + size - 1) % size; wr(q + 0x34, first); at = first; }
  for (uint32_t i = 0; i < 4; ++i) wr(rd(q + 0x2C) + at * 16 + i * 4, copy.v[i]);
  wr(q + 0x38, used + 1);
  sched::wake(q + 0x1C);
  return true;
}
bool queue_receive(uint32_t q, Message& message, bool block) {
  while (!rd(q + 0x38)) { if (!block) return false; sched::wait(q + 0x1C); }
  const uint32_t first = rd(q + 0x34);
  for (uint32_t i = 0; i < 4; ++i) message.v[i] = rd(rd(q + 0x2C) + first * 16 + i * 4);
  wr(q + 0x34, (first + 1) % rd(q + 0x30));
  wr(q + 0x38, rd(q + 0x38) - 1);
  sched::wake(q);
  return true;
}
}  // namespace guest_sync
