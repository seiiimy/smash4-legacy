// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic portable oracle. This file and block14.h have no runtime dependencies.
#include "block14.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <utility>
#include <vector>

using block14::Layout;
using block14::Tail;
static void check(bool b) { if (!b) std::abort(); }
struct Memory {
    std::array<uint8_t,512> data{};
    std::vector<std::pair<uint32_t,uint16_t>> writes;
    unsigned reads=0;
    uint8_t byte(uint32_t x) { ++reads; return data.at(x); }
    int32_t signed_word(uint32_t x) {
        ++reads;
        int n = 256*data.at(x)+data.at(x+1);
        return n >= 32768 ? n-65536 : n;
    }
    void put(uint32_t x, uint32_t value) {
        writes.emplace_back(x, static_cast<uint16_t>(value));
        data.at(x)=uint8_t(value>>8);
        data.at(x+1)=uint8_t(value);
    }
};

// Deliberately re-read every operand. Divide with floor, not signed shift.
static Tail reference(Memory& m, Layout v, uint32_t scale) {
    for (unsigned i=0; i<7; ++i) {
        int x=m.byte(v.input+i);
        m.put(v.scratch+4*i,x/16);
        m.put(v.scratch+4*i+2,x%16);
    }
    for (unsigned i=0; i<28; i+=2) {
        int x=m.signed_word(v.scratch+i);
        if (x>=8) m.put(v.scratch+i,x-16);
    }
    Tail t{};
    for (unsigned i=0; i<28; i+=2) {
        const int64_t x=m.signed_word(v.scratch+i);
        const int64_t p=int64_t(m.signed_word(v.history))*m.signed_word(v.coefficients);
        const int64_t q=int64_t(m.signed_word(v.history+2))*m.signed_word(v.coefficients+2);
        const int64_t z=x*int64_t(scale);
        const uint32_t low=uint32_t(2048*z+p+q+1024);
        const int64_t n=low>=0x80000000u ? int64_t(low)-4294967296LL : low;
        int64_t y=n/2048;
        if (n<0 && n%2048) --y;
        if (y>32767) y=32767;
        if (y< -32768) y=-32768;
        m.put(v.output+i,uint32_t(y));
        const uint32_t prior=m.signed_word(v.history);
        m.put(v.history,uint32_t(y));
        m.put(v.history+2,prior);
        t={uint32_t(p),uint32_t(z),uint32_t(y),prior,uint32_t(n<0 && n%2048)};
    }
    return t;
}

int main() {
    std::mt19937 random(438);
    constexpr Layout v{3,51,99,131,484};
    unsigned signs=0,carry=0;
    for (unsigned n=0; n<8192; ++n) {
        Memory m;
        for (auto& x:m.data) x=uint8_t(random());
        if (n<256) for (unsigned i=0;i<7;++i) m.data[v.input+i]=uint8_t(n);
        Memory ref=m;
        uint32_t gain=n<4096 ? uint32_t(int16_t(1u<<(n%16))) : uint32_t(random());
        Tail expected=reference(ref,v,gain), got{};
        check(block14::run(m,v,512,n%992,gain,got));
        check(ref.reads==105 && m.reads==11 && got==expected);
        check(ref.writes==m.writes && ref.data==m.data);
        signs|=got.last==32767u ? 1 : got.last==uint32_t(-32768) ? 2 : 4;
        carry|=1u<<got.carry;
    }
    check(signs==7 && carry==3);
    unsigned refused=0;
    auto reject=[&](Layout layout, uint32_t bytes, uint32_t edges) {
        Memory m;
        Tail t{1,2,3,4,5};
        check(!block14::run(m,layout,bytes,edges,0,t));
        check(!m.reads && m.writes.empty() && t==Tail{1,2,3,4,5});
        ++refused;
    };
    for (unsigned n=992; n<1024; ++n) reject(v,512,0xfffffc00u+n);
    constexpr uint32_t Layout::*fields[]={&Layout::input,&Layout::scratch,&Layout::coefficients,
                                          &Layout::history,&Layout::output};
    for (auto a:fields) {
        Layout bad=v; bad.*a=0xffffffffu;
        reject(bad,512,0);
        for (auto b:fields) if (a!=b) {
            bad=v; bad.*a=v.*b+1;
            reject(bad,512,0);
        }
    }
    reject(v,511,0);
    reject(v,0,0);
    std::printf("PASS 8192 blocks, %u refusals, ordered writes and 105 to 11 reads\n",refused);
}
