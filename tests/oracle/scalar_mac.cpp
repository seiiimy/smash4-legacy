// SPDX-License-Identifier: GPL-2.0-or-later
// Build via test_scalar_mac.py --native (dynamic rounding) or --bench.
// The test script supplies the current emitted widened helper verbatim.
#include "scalar_mac.h"
#include "wide_reference.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cfenv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
using ppc::bits;
using ppc::Context;

void check(bool ok) { if (!ok) std::abort(); }
static uint64_t state = 459;
uint64_t next() {
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  return state;
}

template<bool Sub, bool Neg, bool Wide>
inline double original(const Context& c, double a, double k, double b) {
  double result;
  if constexpr (Wide) result = wide_mac<Sub>(c,a,k,b);
  else result = ppc::fs(c, Sub ? ppc::msubs(a,k,b) : ppc::madds(a,k,b));
  if constexpr (Neg) return ppc::negated(result);
  return result;
}

uint64_t cases = 0, proven = 0;
template<bool Sub, bool Neg>
void compare(const Context& c, double a, double k, double b) {
  const uint64_t ref = bits(original<Sub,Neg,false>(c,a,k,b));
  check(ref == bits(ppc::scalar_mac<Sub,Neg>(c,a,k,b)));
  ++cases;
  // The generator's static proof is narrower than this low-bit check.
  if ((bits(k) & 0x1FFFFFFFull) == 0) {
    check(ref == bits(original<Sub,Neg,true>(c,a,k,b)));
    check(ref == bits(ppc::scalar_mac<Sub,Neg,true>(c,a,k,b)));
    ++proven;
  }
}
void compare_all(const Context& c, double a, double k, double b) {
  compare<false,false>(c,a,k,b);
  compare<false,true>(c,a,k,b);
  compare<true,false>(c,a,k,b);
  compare<true,true>(c,a,k,b);
}
void verify() {
  const auto raw = [](uint64_t x) { return std::bit_cast<double>(x); };
  const double edge[] = {
    0., -0., 1., -1., 0x1p-24, -0x1p-24, 0x1p-126, -0x1p-126, 0x1p-149, -0x1p-150,
    0x1p-1022, raw(1), raw(0x000fffffff000000ull), raw(0x8000000000000001ull),
    raw(bits(1.)+0x07ffffff), raw(bits(1.)+0x08000000), raw(bits(1.)+0x08000001),
    0x1.fffffep127, -0x1.fffffep127, 0x1.fffffffffffffp1023,
    raw(0x7ff0000000000000ull), raw(0xfff0000000000000ull), raw(0xfff8000000000045ull),
    raw(0x7ff0000000000001ull), raw(0x7ff0000020000000ull)
  };
  const int modes[] = {FE_TONEAREST
#if defined(S4_TEST_DIRECTED)
    , FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO
#endif
  };
  const int saved = std::fegetround();
  for (int mode : modes) {
    check(std::fesetround(mode) == 0);
    for (uint32_t ni : {0u,ppc::FPSCR_NI}) {
      Context c{};
      c.fpscr = ni;
      for (double a : edge) for (double k : edge) for (double b : edge)
        compare_all(c,a,k,b);
      for (unsigned i = 0; i != 8192; ++i) {
        double a = raw(next()), k = raw(next()), b = raw(next());
        compare_all(c,a,k,b);
        compare_all(c,a,ppc::from_single(uint32_t(next())),b);
      }
      // Perturb both sides of a halfway single result, including nonzero
      // residuals too small to survive the first rounding to binary64.
      for (uint64_t offset = 0; offset != 65; ++offset) {
        double delta = raw(bits(0x1p-24) - 32 + offset);
        compare_all(c,1.,1.,delta);
        compare_all(c,-1.,1.,delta);
      }
    }
  }
  check(std::fesetround(saved) == 0);
  std::printf("PASS scalar %llu, wide %llu, %zu rounding modes, both NI states\n",
              (unsigned long long)cases,(unsigned long long)proven,sizeof modes/sizeof modes[0]);
}

struct Values { double x, y, k, q; };
using Inputs = std::array<Values,2048>;
constexpr unsigned repeats = 128;
template<bool Candidate, bool Wide, bool Sub, bool Neg>
inline double op(const Context& c, double a, double k, double b) {
  if constexpr (Candidate) return ppc::scalar_mac<Sub,Neg,Wide>(c,a,k,b);
  return original<Sub,Neg,Wide>(c,a,k,b);
}
template<bool Candidate, bool Wide>
[[gnu::noinline]] uint64_t kernel(const Context& c, const Inputs& input) {
  uint64_t h = 459;
  for (unsigned pass = 0; pass < repeats; ++pass) {
    const double change = pass * 0x1p-17;
    for (const Values& v : input) {
      double r = op<Candidate,Wide,true,true>(c,v.y,v.k,v.x+change);
      double s = op<Candidate,Wide,true,true>(c,r,v.q,v.y);
      double t = op<Candidate,Wide,false,false>(c,s,v.k,r);
      double u = op<Candidate,Wide,false,false>(c,t,v.q,s);
      h = (h ^ bits(u)) * 1099511628211ull;
    }
  }
  return h;
}

template<bool Wide> void bench(const Inputs& in, const char* label) {
  using Clock = std::chrono::steady_clock;
  Context c{};
  const uint64_t ref = kernel<false,Wide>(c,in);
  check(ref == kernel<true,Wide>(c,in));
  std::array<double,4> a{}, b{};
  unsigned ia = 0, ib = 0;
  std::printf("%s, %u scalar fused operations per trial\n",label,unsigned(repeats*in.size()*4));
  for (char mode : std::string_view("ABBABAAB")) {
    std::atomic_signal_fence(std::memory_order_seq_cst);
    auto start = Clock::now();
    uint64_t h = mode == 'A' ? kernel<false,Wide>(c,in) : kernel<true,Wide>(c,in);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    auto stop = Clock::now();
    check(h == ref && stop > start);
    const double ns = std::chrono::duration<double,std::nano>(stop-start).count()/(repeats*in.size()*4);
    if (mode == 'A') a[ia++] = ns;
    else b[ib++] = ns;
    std::printf("%c %.4f ",mode,ns);
  }
  auto median = [](auto x) { std::sort(x.begin(),x.end()); return (x[1]+x[2])/2; };
  std::printf("\nmedian ns/op scalar %.4f candidate %.4f B/A %.4f checksum %016llx\n",
              median(a),median(b),median(b)/median(a),(unsigned long long)ref);
}
}

int main(int argc, char** argv) {
  verify();
  if (argc == 1) return 0;
  if (argc != 2 || std::string_view(argv[1]) != "--bench") return 2;
  check(std::fesetround(FE_TONEAREST) == 0);
  Inputs in{};
  state = 459;
  auto value = [] { return double(int32_t(next()%65536)-32768)*0x1p-15; };
  for (auto& v : in) v = {value(),value(),value(),value()};
  bench<false>(in, "dynamic factor, on-grid inputs");
  bench<true>(in, "proven factor, emitted wide control");
  for (unsigned i = 0; i < in.size(); i += 5) in[i].k += 0x1.1p-34;
  bench<false>(in, "dynamic factor, mixed inputs");
}
