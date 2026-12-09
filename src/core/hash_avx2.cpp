// BLAKE3 on eight whole chunks at once (AVX2): each of the sixteen state words is a vector with one lane per
// chunk. Called by Blake3::update for runs of whole chunks where the processor has AVX2 (larp/core/cpu.h);
// the chaining values it makes are the ones the portable code in hash.cpp makes a chunk at a time.
#include <array>

#include "larp/core/base.h"

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#if defined(_MSC_VER)
#define LARP_AVX2_TARGET
#else
#define LARP_AVX2_TARGET __attribute__((target("avx2")))
#endif

namespace larp::blake3_detail {

namespace {

constexpr std::array<u32, 4> kIv = {0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A};
constexpr std::array<u8, 16> kPerm = {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8};
// The message word each round's sixteen G inputs take: the permutation applied round by round.
constexpr std::array<std::array<u8, 16>, 7> kSchedule = [] {
  std::array<std::array<u8, 16>, 7> s{};
  for (u8 i = 0; i < 16; ++i) s[0][i] = i;
  for (usize r = 1; r < 7; ++r)
    for (usize i = 0; i < 16; ++i) s[r][i] = s[r - 1][kPerm[i]];
  return s;
}();

// Eight rows of eight words into eight columns (lane k of v[i] becomes lane i of v[k]).
LARP_AVX2_TARGET inline void transpose(__m256i v[8]) noexcept {
  const __m256i ab_0145 = _mm256_unpacklo_epi32(v[0], v[1]), ab_2367 = _mm256_unpackhi_epi32(v[0], v[1]);
  const __m256i cd_0145 = _mm256_unpacklo_epi32(v[2], v[3]), cd_2367 = _mm256_unpackhi_epi32(v[2], v[3]);
  const __m256i ef_0145 = _mm256_unpacklo_epi32(v[4], v[5]), ef_2367 = _mm256_unpackhi_epi32(v[4], v[5]);
  const __m256i gh_0145 = _mm256_unpacklo_epi32(v[6], v[7]), gh_2367 = _mm256_unpackhi_epi32(v[6], v[7]);
  const __m256i abcd_04 = _mm256_unpacklo_epi64(ab_0145, cd_0145), abcd_15 = _mm256_unpackhi_epi64(ab_0145, cd_0145);
  const __m256i abcd_26 = _mm256_unpacklo_epi64(ab_2367, cd_2367), abcd_37 = _mm256_unpackhi_epi64(ab_2367, cd_2367);
  const __m256i efgh_04 = _mm256_unpacklo_epi64(ef_0145, gh_0145), efgh_15 = _mm256_unpackhi_epi64(ef_0145, gh_0145);
  const __m256i efgh_26 = _mm256_unpacklo_epi64(ef_2367, gh_2367), efgh_37 = _mm256_unpackhi_epi64(ef_2367, gh_2367);
  v[0] = _mm256_permute2x128_si256(abcd_04, efgh_04, 0x20);
  v[1] = _mm256_permute2x128_si256(abcd_15, efgh_15, 0x20);
  v[2] = _mm256_permute2x128_si256(abcd_26, efgh_26, 0x20);
  v[3] = _mm256_permute2x128_si256(abcd_37, efgh_37, 0x20);
  v[4] = _mm256_permute2x128_si256(abcd_04, efgh_04, 0x31);
  v[5] = _mm256_permute2x128_si256(abcd_15, efgh_15, 0x31);
  v[6] = _mm256_permute2x128_si256(abcd_26, efgh_26, 0x31);
  v[7] = _mm256_permute2x128_si256(abcd_37, efgh_37, 0x31);
}

LARP_AVX2_TARGET inline void g(__m256i& a, __m256i& b, __m256i& c, __m256i& d, __m256i mx, __m256i my) noexcept {
  const __m256i rot16 = _mm256_setr_epi8(2, 3, 0, 1, 6, 7, 4, 5, 10, 11, 8, 9, 14, 15, 12, 13,
                                         2, 3, 0, 1, 6, 7, 4, 5, 10, 11, 8, 9, 14, 15, 12, 13);
  const __m256i rot8 = _mm256_setr_epi8(1, 2, 3, 0, 5, 6, 7, 4, 9, 10, 11, 8, 13, 14, 15, 12,
                                        1, 2, 3, 0, 5, 6, 7, 4, 9, 10, 11, 8, 13, 14, 15, 12);
  a = _mm256_add_epi32(_mm256_add_epi32(a, b), mx);
  d = _mm256_shuffle_epi8(_mm256_xor_si256(d, a), rot16);
  c = _mm256_add_epi32(c, d);
  b = _mm256_xor_si256(b, c);
  b = _mm256_or_si256(_mm256_srli_epi32(b, 12), _mm256_slli_epi32(b, 20));
  a = _mm256_add_epi32(_mm256_add_epi32(a, b), my);
  d = _mm256_shuffle_epi8(_mm256_xor_si256(d, a), rot8);
  c = _mm256_add_epi32(c, d);
  b = _mm256_xor_si256(b, c);
  b = _mm256_or_si256(_mm256_srli_epi32(b, 7), _mm256_slli_epi32(b, 25));
}

// One block of eight inputs: cv[i] and m[i] hold word i of each. cv becomes the eight new chaining values.
LARP_AVX2_TARGET inline void compress8(__m256i cv[8], const __m256i m[16], __m256i counter_lo, __m256i counter_hi,
                                       u32 block_len, u32 flags) noexcept {
  __m256i s0 = cv[0], s1 = cv[1], s2 = cv[2], s3 = cv[3], s4 = cv[4], s5 = cv[5], s6 = cv[6], s7 = cv[7];
  __m256i s8 = _mm256_set1_epi32(static_cast<int>(kIv[0])), s9 = _mm256_set1_epi32(static_cast<int>(kIv[1]));
  __m256i s10 = _mm256_set1_epi32(static_cast<int>(kIv[2])), s11 = _mm256_set1_epi32(static_cast<int>(kIv[3]));
  __m256i s12 = counter_lo, s13 = counter_hi;
  __m256i s14 = _mm256_set1_epi32(static_cast<int>(block_len)), s15 = _mm256_set1_epi32(static_cast<int>(flags));
  for (const auto& w : kSchedule) {
    g(s0, s4, s8, s12, m[w[0]], m[w[1]]);
    g(s1, s5, s9, s13, m[w[2]], m[w[3]]);
    g(s2, s6, s10, s14, m[w[4]], m[w[5]]);
    g(s3, s7, s11, s15, m[w[6]], m[w[7]]);
    g(s0, s5, s10, s15, m[w[8]], m[w[9]]);
    g(s1, s6, s11, s12, m[w[10]], m[w[11]]);
    g(s2, s7, s8, s13, m[w[12]], m[w[13]]);
    g(s3, s4, s9, s14, m[w[14]], m[w[15]]);
  }
  cv[0] = _mm256_xor_si256(s0, s8);
  cv[1] = _mm256_xor_si256(s1, s9);
  cv[2] = _mm256_xor_si256(s2, s10);
  cv[3] = _mm256_xor_si256(s3, s11);
  cv[4] = _mm256_xor_si256(s4, s12);
  cv[5] = _mm256_xor_si256(s5, s13);
  cv[6] = _mm256_xor_si256(s6, s14);
  cv[7] = _mm256_xor_si256(s7, s15);
}

}  // namespace

// The chaining values of the eight whole chunks (1024 bytes each) at `inputs`, numbered `counter` and up,
// hashed with `key` (the IV); none of them is a root. out[k] is chunk k's.
LARP_AVX2_TARGET void chunks8_avx2(const u8* const inputs[8], const u32 key[8], u64 counter, u32 out[8][8]) noexcept {
  constexpr u32 kChunkStart = 1, kChunkEnd = 2;
  __m256i cv[8];
  for (int i = 0; i < 8; ++i) cv[i] = _mm256_set1_epi32(static_cast<int>(key[i]));
  alignas(32) u32 lo[8], hi[8];
  for (u64 k = 0; k < 8; ++k) {
    lo[k] = static_cast<u32>(counter + k);
    hi[k] = static_cast<u32>((counter + k) >> 32);
  }
  const __m256i counter_lo = _mm256_load_si256(reinterpret_cast<const __m256i*>(lo));
  const __m256i counter_hi = _mm256_load_si256(reinterpret_cast<const __m256i*>(hi));
  for (usize block = 0; block < 16; ++block) {
    __m256i m[16];
    for (int k = 0; k < 8; ++k) {
      m[k] = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(inputs[k] + block * 64));
      m[8 + k] = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(inputs[k] + block * 64 + 32));
    }
    transpose(m);
    transpose(m + 8);
    compress8(cv, m, counter_lo, counter_hi, 64, (block == 0 ? kChunkStart : 0) | (block == 15 ? kChunkEnd : 0));
  }
  transpose(cv);
  for (int k = 0; k < 8; ++k) _mm256_storeu_si256(reinterpret_cast<__m256i*>(out[k]), cv[k]);
  _mm256_zeroupper();
}

// The parents of `pairs` (1 to 4) pairs of chaining values: out[i] is that of in[2i] and in[2i + 1], hashed
// with `key`; none of them is a root.
LARP_AVX2_TARGET void parents_avx2(const u32 in[][8], usize pairs, const u32 key[8], u32 out[][8]) noexcept {
  constexpr u32 kParent = 4;
  __m256i m[16];
  // Lane i takes pair i: its left value is words 0..7 of the block, its right value words 8..15. Lanes
  // without a pair take the first again.
  for (usize i = 0; i < 8; ++i) {
    const usize pair = i < pairs ? i : 0;
    m[i] = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(in[2 * pair]));
    m[8 + i] = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(in[2 * pair + 1]));
  }
  transpose(m);
  transpose(m + 8);
  __m256i cv[8];
  for (int i = 0; i < 8; ++i) cv[i] = _mm256_set1_epi32(static_cast<int>(key[i]));
  compress8(cv, m, _mm256_setzero_si256(), _mm256_setzero_si256(), 64, kParent);
  transpose(cv);
  for (usize i = 0; i < pairs; ++i) _mm256_storeu_si256(reinterpret_cast<__m256i*>(out[i]), cv[i]);
  _mm256_zeroupper();
}

}  // namespace larp::blake3_detail
#endif
