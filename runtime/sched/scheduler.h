// Runs the game's threads one at a time, always in the same order.
//
// Each game thread is a fiber. The three console cores take turns; on its turn a core runs its most
// important ready thread until that thread waits, or has gone round a fixed number of loops. Time is
// counted, never read from a clock. So the same inputs always give the same run.
//
// Everything that says where the threads are lives in one State and one block of stacks, both at fixed
// addresses: copying them saves the threads, copying them back resumes them in the middle of a function.
//
// Rule for code that runs on a game thread (our system functions): nothing that owns heap memory may be
// alive when it waits. The stack can be thrown away or put back to an older version.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "ppc.h"
#ifdef S4_TRACE_WAITS
#include <source_location>
#endif

namespace sched {

constexpr int MAX_THREADS = 128, CORES = 3;
// Match startup can nest guest calls deeply in the unoptimized boot build.
// Only the live portion of each stack is copied into a rollback checkpoint.
constexpr uint32_t HOST_STACK = 4 * 1024 * 1024;
constexpr uint64_t TICKS_PER_SECOND = 62156250;     // the console's timer: a 248.625 MHz bus / 4
constexpr uint64_t NEVER = ~0ull;
constexpr uint32_t SLICE_TICKS = 512;               // time that passes per 1024 loops, about 8 microseconds
constexpr int LOWEST_PRIORITY = 31;                 // 0 is the most important

enum class Status : uint32_t { Free, Ready, Waiting, Done };

struct Thread {
  ppc::Context c;
  Status status;
  uint32_t handle;            // guest address that names the thread
  uint32_t entry;
  int32_t priority, base_priority;   // base: what the game set. priority: raised while it blocks others
  uint32_t affinity;          // bit per core
  uint32_t suspended;         // counts; the thread runs only at 0
  uint32_t detached;
  uint32_t exit_value;
  uint32_t wait_key;          // what it waits for: a guest address, 0 = only time
  uint32_t wait_owner;        // handle of the thread that holds what it waits for, 0 = nobody
  uint32_t timed_out;
  uint32_t reserved;
  uint64_t deadline;
  uint64_t order;             // first come, first served among equals
  uint64_t host_sp;
};

struct State {                // plain data
  uint64_t now, next_order, switches;
  uint32_t used;              // slots ever used
  uint32_t next_core;
  uint32_t core_lock[CORES];  // handle of the thread that turned off switching on this core
  uint32_t reserved;
  Thread threads[MAX_THREADS];
};

enum class Ran { Reached, Deadlock };   // Deadlock: nothing can ever run again

void init();                                  // call once; again to start over
State& state();
uint8_t* host_stack_top(int index);

// ---- from the host, between runs ----
Ran run(uint64_t until);                      // runs threads until the counted time reaches `until`

// ---- from a game thread or the host ----
// A new thread starts suspended. Returns false on an invalid or duplicate
// handle, exhaustion of slots or failure to commit the host stack.
bool create(uint32_t handle, uint32_t entry, uint32_t r3, uint32_t r4, uint32_t stack_top, int priority, uint32_t affinity);
Thread* find(uint32_t handle);
uint32_t resume(uint32_t handle);             // both return the count from before
uint32_t suspend(uint32_t handle);
void set_priority(uint32_t handle, int priority);
void cancel(uint32_t handle);                 // ends another thread where it stands
void detach(uint32_t handle);
int wake(uint32_t key, int count = MAX_THREADS);   // most important first; returns how many
int wake_later(uint32_t key, int count = MAX_THREADS);   // the same, without letting them go first
bool waiting(uint32_t key);
uint64_t now();

// ---- from a game thread ----
Thread& self();
bool on_thread();
#if defined(S4_LOCAL_MUTEX_PAIR) && S4_LOCAL_MUTEX_PAIR
uint32_t running_handle();  // Zero on the host. Valid only until the next scheduling point.
#endif
// False when time ran out. The diagnostic identifies even calls sharing one queue.
#ifdef S4_TRACE_WAITS
bool wait(uint32_t key, uint64_t ticks = NEVER, uint32_t owner = 0,
          std::source_location site = std::source_location::current());
#else
bool wait(uint32_t key, uint64_t ticks = NEVER, uint32_t owner = 0);
#endif
void sleep(uint64_t ticks);
void yield();                                 // lets equals on this core go first
bool join(uint32_t handle, uint32_t* exit_value);
[[noreturn]] void exit(uint32_t value);
void set_affinity(uint32_t handle, uint32_t affinity);
extern void (*on_finish)(Thread&);             // told when a thread ends, while its handle still works
bool lock_core(bool on);                      // stops switching on this core; returns the old setting

uint64_t hash();                              // of everything above except host addresses
}  // namespace sched
