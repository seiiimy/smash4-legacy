// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "scheduler.h"
#include <cstdio>

// Host-only diagnostic for one forward run. Never add fields to saved threads.
// A queued wait ends when it becomes ready, even if dispatch happens later.
namespace sched::wait_trace {
struct Start {
  uint64_t id, frame, tick;   // initial order stays the wait ID even if resume() reorders this thread
  uint32_t handle, key, lr;
  std::source_location site;
  bool watched;
};
inline Start starts[MAX_THREADS]{};
inline FILE* out = nullptr;
inline uint64_t frame, rows;
inline bool selected;

inline void select(uint64_t f, bool record) {
  frame = f;
  selected = record;
}

inline void event(const Thread& t, const char* what, const Start& start, uint32_t actor) {
  using U = unsigned long long;
  ++rows;
  const char* name = start.site.file_name();
  for (const char* p = name; *p; ++p) if (*p == '/' || *p == '\\') name = p+1;
  std::fprintf(out, "WAIT %s frame=%llu slot=%u thread=%08X key=%08X owner=%08X actor=%08X lr=%08X "
                    "id=%llu first=%llu start=%llu now=%llu ticks=%llu deadline=%llu site=%s:%u\n",
               what, U(frame), unsigned(&t - state().threads), t.handle, t.wait_key, t.wait_owner, actor,
               start.lr, U(start.id), U(start.frame), U(start.tick), U(now()), U(now()-start.tick), U(t.deadline), name, unsigned(start.site.line()));
}

inline void begin(const Thread& t, std::source_location site) {
  Start& s = starts[&t - state().threads];
  s = {t.order, frame, now(), t.handle, t.wait_key, t.c.lr, site, selected};
  if (selected) event(t, "start", s, 0);
}

inline void report(const Thread& t, const char* what, bool pending = false) {
  Start& s = starts[&t - state().threads];
  if (!selected && !s.watched) {
    s = {};
    return;
  }
  if (!s.id || s.handle != t.handle || s.key != t.wait_key || s.tick > now()) {
    std::fprintf(out, "WAIT unmatched frame=%llu slot=%u\n", (unsigned long long)frame,
                 unsigned(&t - state().threads));
    return;
  }
  // Keep following a selected wait through its actual end, even outside the window.
  s.watched = pending;
  event(t, what, s, !pending && on_thread() ? self().handle : 0);
  if (!pending) s = {};
}

inline void boundary() {
  if (!selected) return;
  unsigned waiting = 0;
  for (uint32_t i = 0; i < state().used; ++i) waiting += state().threads[i].status == Status::Waiting;
  ++rows;
  std::fprintf(out, "WAIT boundary frame=%llu now=%llu hz=%llu waiting=%u\n", (unsigned long long)frame,
               (unsigned long long)now(), (unsigned long long)TICKS_PER_SECOND, waiting);
  for (uint32_t i = 0; i < state().used; ++i) {
    const Thread& t = state().threads[i];
    if (t.status == Status::Waiting) report(t, "pending", true);
  }
}
}  // namespace sched::wait_trace
