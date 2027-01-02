// SPDX-License-Identifier: GPL-3.0-or-later
// One wait crossing the window, a timed wait and a separate cancellation.
#include "../../runtime/sched/wait_trace.h"
#include "../../runtime/state/save.h"
#include <cstdlib>

static constexpr uint32_t base = 0x10010000, key = 0x10020000;
static void waiter(ppc::Context&, uint8_t*) {
  if (!sched::wait(key, 100, base+0x800)) std::abort();
  if (sched::wait(key, 7)) std::abort();
  sched::wait(key);
  std::abort();
}
static void owner(ppc::Context&, uint8_t*) {
  sched::sleep(30);
  if (sched::wake(key) != 1) std::abort();
  sched::sleep(20);
  sched::cancel(base);
}
static uint64_t simulate(FILE* trace) {
  if (!state::init()) std::abort();
  sched::wait_trace::out = trace;
  sched::wait_trace::select(0, false);
  for (unsigned i = 0; i < 2; ++i) {
    const unsigned code = 0x02000000+i*4, h = base+i*0x800;
    ppc::set_function(code, i ? owner : waiter);
    if (!sched::create(h, code, 0, 0, 0x20000000+i*0x10000, 5+i, 1)) std::abort();
    sched::resume(h);
  }
  sched::run(10);
  sched::wait_trace::select(1, trace != nullptr);
  sched::run(20);
  sched::wait_trace::boundary();
  // Resuming a still-blocked thread changes its queue order, not its wait.
  sched::suspend(base);
  sched::resume(base);
  sched::wait_trace::select(2, trace != nullptr);
  sched::run(42);
  sched::wait_trace::boundary();
  sched::wait_trace::select(3, false);
  sched::run(60);
  return sched::hash();
}
int main() {
  auto baseline = simulate(nullptr);
  return simulate(stdout) == baseline ? 0 : 1;
}
