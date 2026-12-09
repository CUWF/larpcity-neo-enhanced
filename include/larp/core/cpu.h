// What the processor can do beyond the x86-64 baseline, asked once. The wide code paths (CRC-32 by carry-less
// multiplication, BLAKE3 and Adler-32 on vectors) are picked by these at run time; each has a plain
// fallback that makes the same bytes.
#pragma once

#include "larp/core/base.h"

namespace larp::cpu {

struct Features {
  bool ssse3 = false;
  bool sse41 = false;
  bool pclmul = false;
  bool avx2 = false;  // with the operating system keeping the upper halves
};

// CPUID's answer (all false off x86-64). `LARP_CPU=baseline` in the environment turns every one off, to
// compare the paths or to rule one out.
[[nodiscard]] const Features& features() noexcept;

}  // namespace larp::cpu
