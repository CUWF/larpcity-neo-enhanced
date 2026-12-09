#include "larp/loader/hooks.h"

#include <array>
#include <cstring>
#include <string_view>

namespace larp::hooks {
namespace {

// First 16 hex digits of the BLAKE3 of the Series X 1.0.2.1 executable.
constexpr std::string_view kBuild_1_0_2_1 = "b99f876b74d4a77f";

// The watchdog's heartbeat (title+0x71b6338): a time three of the title's
// functions store there as it advances. The watchdog thread looks at it
// once a second and ends the process when it has not changed for 30 looks
// in a row, or when a section the title marked as GPU work has been open
// for 300 s (the loop's first form only). The handler it calls decodes
// "GPU Loc Sig" and writes 0x4d8bd421 to address 0: the kill the crash
// reports show. Only the watchdog reads the heartbeat, and only to see
// whether it changed, so a value written to it from outside counts as the
// title advancing.
constexpr uptr kHeartbeat = 0x71b6338;

// The watchdog's quit flag (bit 0 of the byte at title+0x71b6340): set, its
// thread leaves before it counts.
constexpr uptr kWatchdogQuit = 0x71b6340;

// Where the watchdog kills the process (title+0x23cf683):
// `mov dword ptr [0], 0x4d8bd421`.
constexpr uptr kWatchdogTrap = 0x23cf683;
constexpr u8 kWatchdogTrapBytes[11] = {0xc7, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00, 0x21, 0xd4, 0x8b, 0x4d};

// Whether the hash's lowercase hex (as blake3's to_hex) starts with the
// build's prefix.
bool is_build_1_0_2_1(std::span<const u8, 32> blake3) noexcept {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::array<char, 16> hex{};
  for (usize i = 0; i < hex.size() / 2; ++i) {
    hex[2 * i] = kDigits[blake3[i] >> 4];
    hex[2 * i + 1] = kDigits[blake3[i] & 0xf];
  }
  return std::string_view(hex.data(), hex.size()) == kBuild_1_0_2_1;
}

}  // namespace

std::optional<uptr> watchdog_heartbeat(uptr base, std::span<const u8, 32> blake3) noexcept {
  if (!is_build_1_0_2_1(blake3)) return std::nullopt;
  return base + kHeartbeat;
}

std::optional<uptr> watchdog_quit_flag(uptr base, std::span<const u8, 32> blake3) noexcept {
  if (!is_build_1_0_2_1(blake3)) return std::nullopt;
  // Inside the mapped image of the build the offsets were read from; code
  // is readable.
  if (std::memcmp(reinterpret_cast<const void*>(base + kWatchdogTrap), kWatchdogTrapBytes,
                  sizeof kWatchdogTrapBytes) != 0)
    return std::nullopt;
  return base + kWatchdogQuit;
}

}  // namespace larp::hooks
