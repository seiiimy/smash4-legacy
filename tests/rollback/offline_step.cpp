// SPDX-License-Identifier: GPL-3.0-or-later
// For tests/driver/guest.c only. The ownership samples, pads and focus are
// synthetic. Step the actual guest, then play the expected guest inputs straight.
#include "../../runtime/driver/offline_step.h"
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace {
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"offline step failed line %d: %s\n",__LINE__,#x); std::exit(1); } } while (0)
using driver::landing::ActiveActors;
using driver::landing::Actor;
constexpr auto plus = os::PAD_PLUS, z = os::PAD_ZR;
const ActiveActors both{Actor{0,0},Actor{1,2}};

driver::Pads input(uint32_t a, uint32_t b) {
  driver::Pads pads{};
  pads.player[0].kind = os::PadKind::GameCube;
  pads.player[0].buttons = a;
  pads.player[0].left_x = .75f;
  pads.player[1].kind = os::PadKind::Pro;
  pads.player[1].buttons = b;
  pads.player[1].left_x = -.5f;
  return pads;
}

play::InputTiming::Frame reads(const driver::Pads& pads) {
  play::InputTiming::Frame samples{};
  for (int i = 0; i < driver::PLAYERS; ++i) {
    const auto kind = pads.player[i].kind;
    if (kind == os::PadKind::None) continue;
    samples.reads[i] = play::InputTiming::Read{{},false,kind == os::PadKind::GameCube,unsigned(i)};
  }
  return samples;
}

void transitions() {
  play::OfflineStep gate;
  auto idle = input(0,0);
  auto regular = reads(idle);
  auto press = input(plus,0);
  CHECK(gate.advance(idle,both,true,regular));
  CHECK(!gate.advance(press,both,true,regular));
  CHECK(!gate.advance(idle,both,true,regular));
  // Window loses focus, then CubeBuffer returns a placeholder before
  // its next USB packet. Neither observation can release a held key.
  auto gap = regular;
  gap.reads[0].reset();
  CHECK(!gate.advance(idle,both,false,{}));
  CHECK(!gate.advance(idle,both,true,gap));
  auto held = input(plus | z,0);
  CHECK(!gate.advance(held,both,true,regular));
  held = input(plus | z,0);
  CHECK(!gate.advance(held,both,true,gap)); // unchanged, cached
  CHECK(!gate.advance(idle,both,true,regular));
  auto step = input(z,0);
  CHECK(gate.advance(step,both,true,regular) && !step.player[0].buttons);
  CHECK(!gate.advance(idle,both,true,regular));

  // Port substitution and fallback to the keyboard are both Pro to the OS.
  auto changed = regular;
  changed.reads[1]->port = 3;
  auto incoming = input(0,plus | z);
  CHECK(!gate.advance(incoming,both,true,changed));
  CHECK(!gate.advance(idle,both,true,changed));
  changed.reads[1]->keyboard = true;
  incoming = input(0,z);
  CHECK(!gate.advance(incoming,both,true,changed));
  incoming = input(z,z);
  CHECK(gate.advance(incoming,both,true,changed)); // unaffected P1 edge
  CHECK(!incoming.player[0].buttons && !incoming.player[1].buttons);
  CHECK(!gate.advance(idle,both,true,changed));

  // A respawn or replacement can change the handle without a vacant frame.
  auto spawn = both;
  spawn[1]->handle += 1;
  auto returning = input(0,plus);
  CHECK(!gate.advance(returning,spawn,true,changed));
  CHECK(!gate.advance(idle,spawn,true,changed));
  spawn[1]->motion += 1;  // the same fighter, normal motion transition
  returning = input(0,z);
  CHECK(gate.advance(returning,spawn,true,changed) && !returning.player[1].buttons);
  // Crossing into menus with held Z consumes only that button.
  auto menu = input(os::PAD_A,z | os::PAD_B);
  CHECK(gate.advance(menu,{},true,changed));
  CHECK(menu.player[0].buttons == os::PAD_A && menu.player[1].buttons == os::PAD_B);
  CHECK(gate.advance(idle,{},true,changed));
  menu = input(0,z);
  CHECK(gate.advance(menu,{},true,changed) && menu.player[1].buttons == z);
}

void isolation() {
  os::Options opt{};
  auto ok = [&](bool replay=false, bool remap=false, bool check=false, bool fast=false, uint64_t count=0) {
    return play::OfflineStep::allowed(opt,replay,remap,check,fast,count);
  };
  CHECK(!ok());
  opt.game = "synthetic";
  CHECK(!ok());
  opt.legacy_profile = true;
  CHECK(ok());
  CHECK(!ok(true) && !ok(false,true) && !ok(false,false,true));
  CHECK(!ok(false,false,false,true) && !ok(false,false,false,false,1));
  opt.saves = "saves";
  CHECK(!ok());
  opt.saves = nullptr;
  opt.partial_archives = "partial";
  CHECK(!ok());
  opt.partial_archives = nullptr;
  opt.probe_update_only = true;
  CHECK(!ok());
  opt.probe_update_only = false;
  opt.game = "";
  CHECK(!ok());
  opt.game = nullptr;
  CHECK(!ok());

  play::OfflineStep gate;
  auto menu = [&](const std::optional<ActiveActors>& actors) {
    auto pads = input(plus,z);
    CHECK(gate.advance(pads,actors,true,reads(pads)));
    CHECK(pads.player[0].buttons == plus && pads.player[1].buttons == z);
  };
  menu({});
  menu(ActiveActors{});
  menu(ActiveActors{Actor{1,0},Actor{0,2}});
  menu(ActiveActors{Actor{0,0},Actor{1,0}});
  // No fresh Start when ownership first appears with Start held.
  auto held = input(plus,z);
  CHECK(gate.advance(held,ActiveActors{Actor{0,0},std::nullopt},true,reads(held)));
  CHECK(!held.player[0].buttons && !held.player[1].buttons);
  auto empty = input(0,0);
  CHECK(gate.advance(empty,both,true,reads(empty)));
  auto pause = input(0,plus);
  CHECK(!gate.advance(pause,both,true,reads(pause)));
  // If a previously consumed hold crosses to a menu, mask it until release.
  auto exit = input(z,plus);
  CHECK(gate.advance(exit,{},true,reads(exit)));
  CHECK(exit.player[0].buttons == z && exit.player[1].buttons == 0);
  CHECK(gate.advance(empty,{},true,reads(empty)));
  menu({});
}

void compare() {
  play::OfflineStep gate;
  const auto first = driver::frame();
  driver::capture();
  std::vector<std::pair<driver::Pads,driver::Hashes>> expected;
  auto freeze = [&](driver::Pads pads, bool focused=true) {
    const auto frame = driver::frame();
    const auto pictures = driver::pictures();
    CHECK(!gate.advance(pads,both,focused,reads(pads)));
    CHECK(frame == driver::frame() && pictures == driver::pictures());
  };
  auto tick = [&](driver::Pads pads, const driver::Pads& clean) {
    CHECK(gate.advance(pads,both,true,reads(pads)));
    for (int i = 0; i < driver::PLAYERS; ++i) {
      CHECK(pads.player[i].kind == clean.player[i].kind);
      CHECK(pads.player[i].buttons == clean.player[i].buttons);
      CHECK(pads.player[i].left_x == clean.player[i].left_x);
    }
    const auto pictures = driver::pictures();
    CHECK(driver::step(pads) == driver::Step::Done);
    CHECK(driver::pictures() == pictures + 1);
    expected.emplace_back(clean,driver::hashes());
    CHECK(driver::frame() == first + expected.size());
  };
  const auto idle = input(0,0);
  tick(idle,idle);
  freeze(input(plus,0));
  CHECK(gate.caption(driver::frame()).value_or("").find("paused") != std::string::npos);
  freeze(input(plus,0));
  CHECK(!gate.caption(driver::frame()));
  freeze(idle);
  const auto held = input(z | os::PAD_A,os::PAD_B);
  const auto clean = input(os::PAD_A,os::PAD_B);
  tick(held,clean);
  CHECK(gate.caption(driver::frame()).has_value());
  for (int i = 1; i < 20; ++i) freeze(held);
  tick(held,clean);
  for (int i = 1; i < 4; ++i) freeze(held);
  tick(held,clean);
  tick(input(z,z),idle);  // P2 edges even with P1 held
  freeze(idle,false);
  for (int i = 0; i < 24; ++i) freeze(input(z,z));
  freeze(idle);
  auto gone = idle;
  gone.player[1] = {};
  freeze(gone);
  for (int i = 0; i < 24; ++i) freeze(input(0,z | plus));
  tick(input(z,z | plus),idle);  // P1 still advances during P2 lockout
  freeze(idle);
  tick(input(0,z),idle);
  tick(input(plus,z),idle);     // resume without injecting a held Z
  tick(input(0,z),idle);
  tick(idle,idle);
  tick(input(0,z),input(0,z));  // a new running Z is a normal guest action

  CHECK(expected.size() == 11);
  CHECK(driver::restore(first) && driver::frame() == first);
  for (const auto& [pads,hashes] : expected) {
    CHECK(driver::step(pads) == driver::Step::Done);
    CHECK(driver::hashes() == hashes);
  }
  CHECK(driver::frame() == first + expected.size());
}
}

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  isolation();
  transitions();
  CHECK(driver::start(argv[1],{}));
  for (int t = 0; t < 20; ++t) CHECK(driver::step(input(0,0)) == driver::Step::Done);
  compare();
  std::puts("PASS synthetic offline frame step and straight guest comparison. No title, display or devices tested.");
}
