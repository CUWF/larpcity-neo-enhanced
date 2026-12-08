#include "larp/loader/hooks.h"

#include <array>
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

}  // namespace

std::optional<uptr> watchdog_heartbeat(uptr base, std::span<const u8, 32> blake3) noexcept {
  // The hash as lowercase hex (as blake3's to_hex), as far as the prefix goes.
  static constexpr char kDigits[] = "0123456789abcdef";
  std::array<char, 16> hex{};
  for (usize i = 0; i < hex.size() / 2; ++i) {
    hex[2 * i] = kDigits[blake3[i] >> 4];
    hex[2 * i + 1] = kDigits[blake3[i] & 0xf];
  }
  if (std::string_view(hex.data(), hex.size()) != kBuild_1_0_2_1) return std::nullopt;
  return base + kHeartbeat;
}

}  // namespace larp::hooks
