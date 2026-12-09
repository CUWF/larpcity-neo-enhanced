#include "larp/core/cpu.h"

#include <cstdlib>
#include <cstring>

#if defined(_M_X64) || defined(__x86_64__)
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#include <immintrin.h>
#endif
#endif

namespace larp::cpu {

namespace {

Features detect() noexcept {
  Features f;
#if defined(_M_X64) || defined(__x86_64__)
  if (const char* v = std::getenv("LARP_CPU"); v != nullptr && std::strcmp(v, "baseline") == 0) return f;
  unsigned r1[4] = {}, r7[4] = {};
#if defined(_MSC_VER)
  int regs[4];
  __cpuid(regs, 0);
  const int leaves = regs[0];
  __cpuid(regs, 1);
  std::memcpy(r1, regs, sizeof r1);
  if (leaves >= 7) {
    __cpuidex(regs, 7, 0);
    std::memcpy(r7, regs, sizeof r7);
  }
  const auto xcr0 = [] { return static_cast<unsigned long long>(_xgetbv(0)); };
#else
  __get_cpuid(1, &r1[0], &r1[1], &r1[2], &r1[3]);
  __get_cpuid_count(7, 0, &r7[0], &r7[1], &r7[2], &r7[3]);
  const auto xcr0 = [] {
    unsigned lo, hi;
    __asm__("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return static_cast<unsigned long long>(hi) << 32 | lo;
  };
#endif
  const unsigned ecx = r1[2];
  f.ssse3 = (ecx >> 9 & 1) != 0;
  f.sse41 = (ecx >> 19 & 1) != 0;
  f.pclmul = (ecx >> 1 & 1) != 0;
  const bool osxsave = (ecx >> 27 & 1) != 0, avx = (ecx >> 28 & 1) != 0;
  f.avx2 = osxsave && avx && (xcr0() & 6) == 6 && (r7[1] >> 5 & 1) != 0;
#endif
  return f;
}

}  // namespace

const Features& features() noexcept {
  static const Features f = detect();
  return f;
}

}  // namespace larp::cpu
