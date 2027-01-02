// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic layout and button tests. No title or player needed.
#include "../../host/boundary_motion.h"
#include "../../runtime/driver/landing_routes.h"
#include <cassert>
#include <cstdio>
#include <map>
using namespace driver;
using namespace driver::landing;
static_assert([] {
  using K = os::PadKind;
  constexpr K devices[]{K::None, K::GamePad, K::Pro, K::GameCube};
  constexpr bool permitted[4][4]{
      {false, false, false, false}, {false, false, true, false},
      {false, false, true, false}, {false, false, false, true}};
  for (unsigned a=0; a<4; ++a) for (unsigned b=0; b<4; ++b)
    if (supported_pair(devices[a],devices[b]) != permitted[a][b]) return false;
  return true;
}());
using Ram = std::map<uint32_t,uint32_t>;
constexpr uint32_t root=0x11000000, registry=0x12000000, pool=0x13000000;
static Ram world() {
  Ram m{{0x102f7024,root},{root+24,8},{0x1035184c,root+1000},
        {root+1000,registry},{registry,pool},{registry+8,2}};
  for(unsigned i=0;i<2;i++){
    const auto e=root+0x10000+i*0x10000, b=pool+(1-i)*0x76b0, a=b+560;
    const auto r=0x14000000+i*0x1000, q=r+0x400;
    m[root+36+i*4]=e;
    m[e+12]=m[e+0xdb4]=1; m[e+0xdc0]=b;
    m[b]=m[a]=i?0u:0x10017u; m[b+4]=i?23:11; m[b+8]=i; m[b+12]=a;
    m[b+28]=0x400; m[b+36]=0x10126c98;
    m[a+32]=m[a+29284]=r; m[r]=0x1012d42c; m[r+156]=a; m[r+160]=24u<<16;
    m[a+0x44]=m[a+0x727c]=q; m[q]=0x1012ccec; m[q+4]=a;
    m[q+0x38]=109; m[q+0x3c]=m[q+0x40]=m[q+0x44]=0;
    m[q+0x48]=i?0x3fcf684c:0x3fcb2cb3;
  }
  return m;
}
static auto reader(const Ram& m) {
  return [&m](uint32_t at)->std::optional<uint32_t>{
    assert(at>=0x10000000 && at<=0x1ffffffc && !(at&3));
    if(auto it=m.find(at);it!=m.end())return it->second;
    return {};
  };
}
static auto resolve(const Ram& m, std::array<uint32_t,PLAYERS>* locations=nullptr) {
  return observe(reader(m),0x20000000,locations);
}
static auto active(const Ram& m, std::array<uint32_t,PLAYERS>* locations=nullptr) {
  return observe_active(reader(m),0x20000000,locations);
}
static void sample_pair(Ram m) {
  constexpr uint32_t limit=0x20000000, posture=0x15000000, kinetic=0x16000000;
  constexpr uint32_t offsets[]{0x2c0,0x334,0x370,0x3d8,0x430,0x488,0x4e0,0x514};
  constexpr uint32_t stride=0x10000, other=kinetic+stride;
  constexpr uint64_t boundary=(uint64_t{1}<<32)+19;
  for(unsigned seat=0;seat<2;++seat) {
    const auto owner=pool+(1-seat)*0x76b0+560;
    const auto p=posture+seat*stride, k=kinetic+seat*stride;
    m[owner+0x18]=m[owner+0x72e4]=p;
    m[p]=0x10129264; m[p+0x78]=owner;
    m[p+16]=0x80000000; m[p+20]=std::bit_cast<uint32_t>(float(seat)); m[p+24]=0;
    m[owner+0x34]=m[owner+0x7278]=k;
    m[k]=0x1012c5c0; m[k+4]=owner; m[k+12]=8; m[k+16]=k+24; m[k+0x120]=0;
    for (unsigned i=0;i<8;++i) {
      const auto source=k+offsets[i];
      m[k+24+16*i]=source; m[k+28+16*i]=i;
      const bool enabled=(seat ? i==3 : i==0 || i>=6);
      m[source+24]=enabled ? 0x01000000 : 0xff;
      if(!enabled) continue; // no component storage for disabled rows
      m[source]=std::bit_cast<uint32_t>(float(seat));
      const float dy=seat ? -2.f : i==7 ? -16777216.f : i==6 ? 16777216.f : 1.f;
      m[source+4]=std::bit_cast<uint32_t>(dy);
    }
  }
  const auto take=[&] {return motion::observe(reader(m),limit,boundary);};
  const auto both=take();
  assert(both && (*both)[0].completed==boundary && (*both)[1].completed==boundary);
  assert((*both)[0].x==0x80000000 && (*both)[1].y==0x3f800000);
  const auto a=host::boundary_motion((*both)[0]), b=host::boundary_motion((*both)[1]);
  assert(a && b && a->frame==-1 && b->frame==-1);
  assert(a->owner.handle==0x10017 && b->owner.handle==0 && b->owner.fighter.entry==1);
  assert(a->enabled==0xc1 && a->sum(a->enabled)->y==1);
  assert(b->enabled==8 && b->sum(b->enabled)->x==1 && b->sum(b->enabled)->y==-2);
  host::FighterCallback cb{};
  cb.key=b->owner;
  cb.event.present=true;
  assert(!host::bind_self_motion(cb,19,*b,8)); // no callback timestamp on post-step reads
  const auto saved=m;
  const auto invalid=[&](uint32_t at,uint32_t bad) {
    m[at]=bad;
    assert(!take());
    m=saved;
  };
  invalid(root+40,0); // explicit vacancy cannot qualify a pair
  invalid(other+4,pool+0x76b0+560);
  invalid(other+12,7);
  invalid(other+24,kinetic+offsets[0]);
  invalid(other+28+7*16,6);
  invalid(other+offsets[3]+4,0x7f800000);
  invalid(posture+20,0x7fc00000);
  invalid(posture+0x78,pool+560);
  invalid(pool+560+0x7278,kinetic);
  m[pool+560+0x18]=m[pool+560+0x72e4]=0xfffffffc;
  assert(!take());
  m=saved;
  m.erase(other+offsets[7]+24); // missing is not disabled
  assert(!take());
  m[other+0x120]=0x01000000;
  const auto gated=take();
  assert(gated && (*gated)[1].gate && (*gated)[1].mask==0);
  m=saved;
  auto torn=[&](uint32_t at) {
    if(at==other+offsets[7]+24) {
      m[pool+0x76b0]=m[pool+0x76b0+560]=0x10018;
    }
    return reader(m)(at);
  };
  assert(!motion::observe(torn,limit,boundary));
  const auto rebound=take();
  assert(rebound && (*rebound)[0].a.handle==0x10018 && rebound!=both);
  m=saved;
  assert(take()==both);
}
static void at(Actor& a, unsigned age) {
  float last=0,clock=0;
  for(unsigned tick=0;tick<age;++tick){last=clock;clock+=std::bit_cast<float>(a.rate);}
  a.clock=std::bit_cast<uint32_t>(clock);
  a.previous=std::bit_cast<uint32_t>(last);
}
static void directional(Actors actors) {
  // Invented rates. Back and up share a rate here to test motion identity.
  constexpr Timing rows[]={{11,110,0x3fa00000,18},{23,111,0x3f800000,8},
                           {23,112,0x3f800000,12},{11,113,0x40200000,9}};
  const auto sample=[&]{return std::optional{actors};};
  for(const auto& row:rows){
    unsigned i=row.kind==11?0:1;
    auto& a=actors[i];
    a.motion=row.motion;
    a.rate=row.rate;
    for(unsigned t=0;t<=row.ticks;++t){
      at(a,t);
      const auto lead=t+1>=row.ticks?0:row.ticks-t-1;
      assert(!early(a) && early(a,rows)==lead);
      for(unsigned w=0;w<=10;++w){
        History h{};
        Pads p{{{os::PadKind::GamePad,os::PAD_A},{os::PadKind::Pro,os::PAD_B}}};
        JumpButtons buttons{os::PAD_Y,os::PAD_X};
        p.player[i].buttons|=buttons[i];
        Windows windows{10,10};windows[i]=w;
        const auto expected=p.player[i].buttons & ~(w<10 && lead>w?buttons[i]:0u);
        const auto before=h;
        auto out=h.filter(p,windows,sample,buttons,rows);
        assert(out.player[i].buttons==expected && out.player[1-i].buttons==p.player[1-i].buttons);
        const auto snap=h;
        at(a,row.ticks);
        assert(h.filter(p,windows,sample,buttons,rows).player[i].buttons==expected);
        at(a,t);
        h=before;
        assert(h.filter(p,windows,sample,buttons,rows).player[i].buttons==expected && h==snap);
      }
    }
    at(a,2);
    const Timing duplicate[]={row,row};
    assert(!early(a,duplicate));
    for(auto field:{&Actor::status,&Actor::kind,&Actor::rate,&Actor::clock,&Actor::previous,&Actor::offset}){
      auto changed=a;
      changed.*field^=1;
      assert(!early(changed,rows));
    }
    a.motion=114;
    assert(!early(a,rows));
  }
}
static void measured_windows(Actors actors) {
  const auto rows=select_timings({},true);
  assert(rows.size()==16 && select_timings({},false).empty());
  const Timing local[]={{11,110,0x3f800000u,17}};
  assert(select_timings(local,false).data()==local && select_timings(local,true).data()==local);
  const auto sample=[&]{ return std::optional{actors}; };
  unsigned tested=0;
  for (unsigned s=0;s<2;s++) {
    auto& a=actors[s];
    for (const auto& route:driver::neutral::routes) {
      a.motion=route.landing;
      const auto full=s ? route.second_lag : route.first_lag;
      for (unsigned ticks:{full,full/2}) {
        // Independent rational expression, rounded once at the end.
        const auto numerator=(s && a.motion==109) ? 700. : 600.;
        a.rate=std::bit_cast<uint32_t>(float(numerator/(27.*ticks)));
        for (unsigned t=0;t<=ticks;t++) {
          at(a,t);
          const auto lead=t+1>=ticks ? 0 : ticks-t-1;
          assert(early(a,rows)==lead);
          assert(early(a)==(a.motion==109 ? lead : 0));
          assert(early(a,select_timings(local,true))==(a.motion==109 ? lead : 0));
          for (int delta:{-1,1}) {
            Actor other=a;
            other.rate+=delta;
            at(other,t);
            assert(!early(other,rows));
          }
          for (unsigned w=0;w<=10;w++) {
            History h{};
            Windows limits{10,10};
            limits[s]=w;
            Pads p{{{os::PadKind::GamePad,os::PAD_Y|os::PAD_A},{os::PadKind::Pro,os::PAD_X|os::PAD_B}}};
            const JumpButtons keys{os::PAD_Y,os::PAD_X};
            const auto want=p.player[s].buttons & ~(w<10 && lead>w ? keys[s] : 0u);
            auto result=h.filter(p,limits,sample,keys,rows);
            assert(result.player[s].buttons==want && result.player[1-s].buttons==p.player[1-s].buttons);
            const auto saved=h;
            at(a,ticks);
            assert(h.filter(p,limits,sample,keys,rows).player[s].buttons==want);
            h=saved;
            assert(h.filter(p,limits,sample,keys,rows).player[s].buttons==want);
            p.player[s].buttons=0;
            h.filter(p,limits,sample,keys,rows);
            p.player[s].buttons=keys[s];
            assert(h.filter(p,limits,sample,keys,rows).player[s].buttons==keys[s]);
            at(a,t);
          }
        }
        ++tested;
      }
    }
  }
  assert(tested==20);
}
static void vacancies(const Ram& ram, const Actor& link) {
  const auto both=resolve(ram);
  const auto complete=active(ram);
  assert(both && complete && (*complete)[0]==(*both)[0] && (*complete)[1]==(*both)[1]);
  const auto invalid=[](const Ram& m){
    std::array<uint32_t,PLAYERS> clocks{42,73};
    assert(!active(m,&clocks) && !clocks[0] && !clocks[1]);
  };
  const Pads p{{{os::PadKind::GamePad,os::PAD_Y|os::PAD_A},{os::PadKind::Pro,os::PAD_X|os::PAD_B}}};
  const JumpButtons keys{os::PAD_Y,os::PAD_X};
  const Windows w{};
  for(unsigned gone=0;gone<2;++gone) for(bool empty:{false,true}) {
    const unsigned live=1-gone;
    auto m=ram;
    const auto address=root+36+4*gone, entry=m.at(address), old=m.at(entry+0xdc0);
    const auto b=m.at(m.at(root+36+4*live)+0xdc0), a=b+560;
    const auto r=m.at(a+32), q=m.at(a+0x44);
    if(empty) m[entry+12]=m[entry+0xdb4]=m[entry+0xdc0]=0;
    else m[address]=0;
    std::array<uint32_t,PLAYERS> clocks{42,73};
    const auto pair=active(m,&clocks);
    assert(!resolve(m) && pair && !(*pair)[gone] && (*pair)[live]==(*both)[live]);
    assert(!clocks[gone] && clocks[live]==q+0x3c);
    assert(!takeoff_byte((*pair)[live],clocks[live]));
    auto takeoff=m;
    takeoff[b+4]=link.kind; takeoff[r+160]=link.status<<16;
    takeoff[q+0x38]=link.motion; takeoff[q+0x3c]=link.clock;
    takeoff[q+0x40]=link.previous; takeoff[q+0x48]=link.rate;
    const auto aligned=active(takeoff,&clocks);
    assert(aligned && takeoff_byte((*aligned)[live],clocks[live])==q+0x3f);
    assert(!takeoff_byte((*aligned)[live],0) && !takeoff_byte((*aligned)[gone],clocks[live]));

    // Never infer a vacancy from a missing word or a partially cleared entry.
    auto bad=m; bad.erase(address); invalid(bad);
    bad=m; bad[root+36+4*live]=0; invalid(bad);
    bad=m; bad[address]=bad.at(root+36+4*live); invalid(bad);
    if(empty) {
      bad=m; bad[entry+0xdc0]=old; invalid(bad);
      bad=m; bad.erase(entry+12); invalid(bad);
      bad=m; bad[entry+0xdb4]=1; invalid(bad);
    }
    for(auto key:{a,a+0x727c,r+156,q+4,b+8}) {
      bad=m; bad[key]^=4; invalid(bad);
    }
    bad=m; bad.erase(q+0x48); invalid(bad);

    auto now=[&]{return active(m);};
    auto gap=[&]{return active(bad);};
    auto occupied=[&]{return active(ram);};
    auto check=[&](const Pads& out,bool mask_live,bool mask_gone){
      assert(out.player[live].buttons==(p.player[live].buttons & ~(mask_live?keys[live]:0u)));
      assert(out.player[gone].buttons==(p.player[gone].buttons & ~(mask_gone?keys[gone]:0u)));
    };
    History h;
    check(h.filter(p,w,gap,keys),false,false);
    check(h.filter(p,w,now,keys),false,false);
    h={};
    check(h.filter(p,w,now,keys),true,false);
    const auto single=h;
    assert((single.seats[gone]==Seat{keys[gone],0,0,p.player[gone].kind}));
    assert(single.seats[live].owner==(*both)[live].handle);
    h={};
    check(h.filter(p,w,occupied,keys),true,true);
    check(h.filter(p,w,gap,keys),true,true);
    const auto saved=h;
    check(h.filter(p,w,now,keys),true,true);
    const auto masked=h;
    assert(masked.seats[gone].held==keys[gone] && masked.seats[gone].owner==0);
    h=saved;
    check(h.filter(p,w,now,keys),true,true);
    assert(h==masked);
    auto reentry=ram;
    reentry[old]=reentry[old+560]=ram.at(old)+1;
    auto next=[&]{return active(reentry);};
    assert(next());
    check(h.filter(p,w,next,keys),true,true);
    const auto resumed=h;
    h=masked;
    check(h.filter(p,w,next,keys),true,true);
    assert(h==resumed && h.seats[gone].owner==reentry.at(old));
    auto up=p; up.player[gone].buttons&=~keys[gone];
    h=masked;
    h.filter(up,w,now,keys);
    check(h.filter(p,w,now,keys),true,false);
    assert(h==single);
    check(h.filter(p,w,next,keys),true,false);
    assert(h.seats[gone].owner==reentry.at(old) && !h.seats[gone].held);
    h.filter(up,w,next,keys);
    check(h.filter(p,w,next,keys),true,true);

    m[q+0x38]=110; m[q+0x48]=directional_rate(live?16:22);
    check(History{}.filter(p,w,now,keys),false,false);
    check(History{}.filter(p,w,now,keys,select_timings({},true)),true,false);
    check(History{}.filter(p,{10,10},now,keys,select_timings({},true)),false,false);
  }
}
int main(){
  for(auto bad:{"","1","0,","0,2,","0,00","-1,2","11,0","0,11","10,+0"," 1,2"})assert(!parse(bad));
  assert((parse("0,10")==Windows{0,10}) && (parse("10,0")==Windows{10,0}));
  const Ram ram=world();
  sample_pair(ram);
  std::array<uint32_t,PLAYERS> clocks{};
  const auto observed=resolve(ram,&clocks);
  assert(clocks[0]==0x1400043c && clocks[1]==0x1400143c);
  Actor link{1,0,5,10,24,0,0,0,std::bit_cast<uint32_t>(7.f/6.f)};
  for (unsigned k=0;k<8;++k) {
    at(link,k);
    assert(short_of_takeoff(link)==(k==5));
  }
  at(link,5);
  const float delta=std::bit_cast<float>(link.rate);
  assert(std::bit_cast<float>(link.clock)+delta<7.f);
  assert(std::bit_cast<float>(link.clock+1)+delta==7.f);
  for(auto member:{&Actor::kind,&Actor::status,&Actor::motion,&Actor::clock,
                   &Actor::previous,&Actor::offset,&Actor::rate}) {
    Actor changed=link;
    changed.*member^=1;
    assert(!short_of_takeoff(changed));
  }
  assert(observed && observed->at(1).handle==0 && observed->at(0).handle==0x10017);
  directional(*observed);
  measured_windows(*observed);
  vacancies(ram,link);
  // The comparison reader still requires both seats and returns no partial addresses.
  for (unsigned i=0;i<2;++i) {
    auto missing=ram;
    missing[root+36+4*i]=0;
    clocks={42,73};
    assert(!resolve(missing,&clocks) && clocks[0]==42 && clocks[1]==73);
    missing=ram;
    auto e=missing[root+36+4*i];
    missing[e+12]=missing[e+0xdb4]=missing[e+0xdc0]=0;
    assert(!resolve(missing,&clocks) && clocks[0]==42 && clocks[1]==73);
  }
  for(const auto& [address,value]:ram){
    auto changed=ram;
    changed.erase(address);
    clocks={};
    assert(!resolve(changed,&clocks) && !clocks[0] && !clocks[1]);
  }
  for(auto key:{root+36,root+40,registry,registry+8,pool+12,pool+560+32,pool+560+0x44,0x102f7024u}){
    auto changed=ram;
    changed[key]=0xffffffff;
    assert(!resolve(changed));
  }
  for(auto key:{pool+560, pool+8, pool+36, pool+28, pool+4}){
    auto changed=ram;
    changed[key]=(key==pool+28?0:key==pool+4?58:changed[key]+1);
    assert(!resolve(changed));
  }
  // Auto landing doubles neutral-air motion rates on both measured fighters.
  // A held edge remains suppressed across recovery. A fresh edge on the
  // actual recovery tick must still pass even when the window is zero.
  for (unsigned side=0; side<2; ++side) {
    auto fast=*observed;
    auto& a=fast[side];
    a.rate=side?0x404f684cu:0x404b2cb3u;
    const unsigned duration=side?8:7;
    for (unsigned age=0; age<=duration; ++age) {
      at(a,age);
      const unsigned distance=age+1>=duration?0:duration-age-1;
      assert(early(a)==distance);
      for(unsigned w=0;w<=10;++w){
        History h;
        Windows windows{10,10};
        windows[side]=w;
        Pads p{{{os::PadKind::GamePad,os::PAD_X},{os::PadKind::Pro,os::PAD_X}}};
        const auto sample_fast=[&]{return std::optional{fast};};
        auto filtered=h.filter(p,windows,sample_fast);
        assert(filtered.player[side].buttons==(distance>w?0u:unsigned(os::PAD_X)));
        assert(filtered.player[1-side].buttons==os::PAD_X);
        at(a,duration);
        assert(h.filter(p,windows,sample_fast).player[side].buttons==filtered.player[side].buttons);
        at(a,age);
      }
    }
    at(a,0);
    assert(early(a)==duration-1);
    a.rate^=1;
    assert(early(a)==0);
  }
  auto pair=*observed;
  auto sample=[&]{return std::optional{pair};};
  unsigned tested=0;
  for(unsigned i=0;i<2;i++){
    auto& a=pair[i];
    const unsigned recover=i?16:14;
    for(unsigned age=0;age<=recover;++age){
      at(a,age);
      auto lead=age+1>=recover ? 0 : recover-1-age;
      assert(early(a)==lead);
      for(unsigned w=0;w<=10;w++){
        Windows windows{10,10};windows[i]=w;
        History h;
        Pads p{{{os::PadKind::GamePad,os::PAD_A|os::PAD_X},{os::PadKind::Pro,os::PAD_X|os::PAD_B}}};
        p.player[i].left_x=-0.25f;
        auto before=h;
        auto out=h.filter(p,windows,sample);
        assert(bool(out.player[i].buttons&os::PAD_X)==(w==10||w>=lead));
        assert(out.player[i].left_x==-0.25f && (out.player[i].buttons & ~os::PAD_X)==(p.player[i].buttons & ~os::PAD_X));
        assert(out.player[1-i].buttons==p.player[1-i].buttons);
        auto snap=h;
        auto later=a;
        at(a,recover);
        assert(h.filter(p,windows,sample).player[i].buttons==out.player[i].buttons);
        auto released=p;
        released.player[i].buttons&=~os::PAD_X;
        h.filter(released,windows,sample);
        assert(h.filter(p,windows,sample).player[i].buttons==p.player[i].buttons);
        a=later;
        h=before;
        assert(h.filter(p,windows,sample).player[i].buttons==out.player[i].buttons && h==snap);
        auto unknown=[](){return std::optional<Actors>{};};
        h=before;
        assert(h.filter(p,windows,unknown).player[i].buttons==p.player[i].buttons);
        p.player[1].kind=os::PadKind::GameCube;
        assert(h.filter(p,windows,sample).player[i].buttons==p.player[i].buttons);
        ++tested;
      }
    }
    at(a,4);
    for(auto field:{&Actor::kind,&Actor::status,&Actor::motion,&Actor::clock,&Actor::previous,&Actor::rate,&Actor::offset}){
      auto wrong=a;
      wrong.*field^=1;
      assert(early(wrong)==0);
    }
  }
  for (auto device : {os::PadKind::Pro, os::PadKind::GameCube}) {
    History h;
    Pads p{{{device,os::PAD_X},{device,os::PAD_X}}};
    auto first=h.filter(p,Windows{0,10},sample);
    assert(first.player[0].buttons==0 && first.player[1].buttons==os::PAD_X);
    auto restored=h;
    pair[0].handle++;
    assert(h.filter(p,Windows{0,10},sample).player[0].buttons==0);
    pair[0].handle--;
    for(auto& seat:p.player)seat.kind=os::PadKind::None;
    restored.filter(p,Windows{0,10},sample);
    assert(restored==History{});
  }
  for(auto invalid:{"","x","x,y,y","x,a","y,1","x, y","x.y","y,X"})
    assert(!parse_buttons(invalid));
  for(auto mapping:{"x,x","x,y","y,x","y,y"}){
    auto buttons=parse_buttons(mapping);
    assert(buttons);
    for(unsigned i=0;i<2;++i){
      const auto key=mapping[2*i]=='x'?os::PAD_X:os::PAD_Y;
      assert((*buttons)[i]==key);
      Windows w{10,10}; w[i]=0;
      History h;
      Pads p{{{os::PadKind::GamePad,0},{os::PadKind::Pro,0}}};
      constexpr uint32_t all=os::PAD_A|os::PAD_X|os::PAD_Y;
      p.player[i].buttons=all & ~key;
      unsigned reads=0;
      auto poll=[&]{++reads;return sample();};
      assert(h.filter(p,w,poll,*buttons).player[i].buttons==(all & ~key) && !reads);
      for(auto& pad:p.player)pad.buttons=all;
      auto filtered=h.filter(p,w,poll,*buttons);
      assert(reads==1 && filtered.player[i].buttons==(all & ~key));
      assert(filtered.player[1-i].buttons==all && h.seats[i].held==key);
      const auto saved=h;
      auto missing=[](){return std::optional<Actors>{};};
      // If the first sample had no owner, the guest already saw the press.
      // Recovering ownership must not introduce a late release or new edge.
      History unknown;
      assert(unknown.filter(p,w,missing,*buttons).player[i].buttons==all);
      const auto gap=unknown;
      assert(unknown.filter(p,w,sample,*buttons).player[i].buttons==all);
      const auto recovered=unknown;
      unknown=gap;
      assert(unknown.filter(p,w,sample,*buttons).player[i].buttons==all && unknown==recovered);
      p.player[i].buttons&=~key;
      unknown.filter(p,w,sample,*buttons);
      p.player[i].buttons=all;
      assert(unknown.filter(p,w,sample,*buttons).player[i].buttons==(all & ~key));
      assert(h.filter(p,w,missing,*buttons).player[i].buttons==(all & ~key));
      auto replacement=pair;
      ++replacement[i].handle;
      auto next=[&]{return std::optional{replacement};};
      assert(h.filter(p,w,next,*buttons).player[i].buttons==(all & ~key));
      const auto changed=h;
      h=saved;
      assert(h.filter(p,w,next,*buttons).player[i].buttons==(all & ~key) && h==changed);
      p.player[i].buttons&=~key;
      h.filter(p,w,missing,*buttons);
      p.player[i].buttons=all;
      at(replacement[i],i?16:14);
      assert(h.filter(p,w,next,*buttons).player[i].buttons==all);
    }
  }
  for(unsigned i=0;i<2;i++){
    History h;
    Pads p{{{os::PadKind::GamePad,os::PAD_X},{os::PadKind::Pro,os::PAD_X}}};
    const auto absent=[](){return std::optional<Actors>{};};
    assert(h.filter(p,Windows{},sample).player[i].buttons==0);
    assert(h.filter(p,Windows{},absent).player[i].buttons==0);
    auto interrupted=p;
    interrupted.player[1-i]={};
    assert(h.filter(interrupted,Windows{},sample).player[i].buttons==0);
    assert(h.filter(p,Windows{},sample).player[i].buttons==0);
    interrupted.player[i].buttons=0;
    h.filter(interrupted,Windows{},absent);
    assert(h.filter(p,Windows{10,10},sample).player[i].buttons==os::PAD_X);
  }
  std::printf("PASS %u jump-window combinations and %zu absent reads\n",tested,ram.size());
}
