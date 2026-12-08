#include <array>
#include <string_view>
#include <vector>

#include "check.h"
#include "larp/core/crc32.h"

using namespace larp;

namespace {
std::span<const u8> bytes(std::string_view s) { return {reinterpret_cast<const u8*>(s.data()), s.size()}; }
// Bit at a time, the definition.
u32 slow(u32 crc, std::span<const u8> b) {
  u32 c = ~crc;
  for (const u8 x : b) {
    c ^= x;
    for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB8'8320u ^ (c >> 1) : c >> 1;
  }
  return ~c;
}
}  // namespace

TEST(crc32_check_values) {
  static_assert(crc32(0, {}) == 0);
  CHECK(crc32(0, bytes("123456789")) == 0xCBF4'3926u);  // the standard check value
  CHECK(crc32(0, bytes("The quick brown fox jumps over the lazy dog")) == 0x414F'A339u);
  // Chained as zlib's: crc(a + b) == crc(crc(a), b).
  CHECK(crc32(crc32(0, bytes("12345")), bytes("6789")) == 0xCBF4'3926u);
}

TEST(crc32_matches_bitwise_on_all_lengths_and_alignments) {
  std::vector<u8> data(300);
  u32 x = 0x1234'5678;
  for (u8& b : data) {
    x = x * 1'664'525u + 1'013'904'223u;
    b = static_cast<u8>(x >> 24);
  }
  for (usize off = 0; off < 9; ++off)
    for (usize len = 0; off + len <= data.size(); len += 7) {
      const auto s = std::span<const u8>(data).subspan(off, len);
      CHECK(crc32(0x55, s) == slow(0x55, s));
    }
}
