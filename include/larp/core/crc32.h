// CRC-32 (IEEE 802.3, reflected, polynomial 0xEDB88320): zlib's crc32,
// which the DirectStorage result store and the formats check against.
// Slicing-by-8 with tables built at compile time; at run time, 64 bytes or more go 64 at a time through
// carry-less multiplication where the processor has it (PCLMULQDQ and SSE4.1; crc32.cpp), about ten times
// as fast. Both make the same number.
#pragma once

#include <array>
#include <span>
#include <type_traits>

#include "larp/core/base.h"

namespace larp {

namespace crc32_detail {
consteval std::array<std::array<u32, 256>, 8> tables() {
  std::array<std::array<u32, 256>, 8> t{};
  for (u32 i = 0; i < 256; ++i) {
    u32 c = i;
    for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB8'8320u ^ (c >> 1) : c >> 1;
    t[0][i] = c;
  }
  for (u32 i = 0; i < 256; ++i)
    for (usize s = 1; s < 8; ++s) t[s][i] = (t[s - 1][i] >> 8) ^ t[0][t[s - 1][i] & 0xFF];
  return t;
}
inline constexpr auto kTables = tables();
}  // namespace crc32_detail

namespace crc32_detail {
// The table walk on the inverted state `c`.
[[nodiscard]] constexpr u32 by_table(u32 c, std::span<const u8> bytes) noexcept {
  const auto& t = kTables;
  usize i = 0;
  for (; i + 8 <= bytes.size(); i += 8) {
    const u32 lo = c ^ (u32{bytes[i]} | u32{bytes[i + 1]} << 8 | u32{bytes[i + 2]} << 16 | u32{bytes[i + 3]} << 24);
    c = t[7][lo & 0xFF] ^ t[6][(lo >> 8) & 0xFF] ^ t[5][(lo >> 16) & 0xFF] ^ t[4][lo >> 24] ^ t[3][bytes[i + 4]] ^
        t[2][bytes[i + 5]] ^ t[1][bytes[i + 6]] ^ t[0][bytes[i + 7]];
  }
  for (; i < bytes.size(); ++i) c = t[0][(c ^ bytes[i]) & 0xFF] ^ (c >> 8);
  return c;
}
// crc32() of 64 bytes or more at run time (crc32.cpp).
[[nodiscard]] u32 wide(u32 crc, std::span<const u8> bytes) noexcept;
}  // namespace crc32_detail

// zlib's crc32(crc, bytes): `crc` is a previous result (0 to start).
[[nodiscard]] constexpr u32 crc32(u32 crc, std::span<const u8> bytes) noexcept {
  if (!std::is_constant_evaluated() && bytes.size() >= 64) return crc32_detail::wide(crc, bytes);
  return ~crc32_detail::by_table(~crc, bytes);
}

}  // namespace larp
