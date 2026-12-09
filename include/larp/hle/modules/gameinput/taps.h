// Keeps a sampled digital keyboard or mouse tap visible to one
// current-reading request for this pad (port of larp-hle
// modules/gameinput/taps.rs at 06c7b857). With an 8 ms poll, a short press
// and release can both precede the next title frame. Taps are never replayed
// on a later device or after a long stall; analog stick motion follows its
// own rules.
#pragma once

#include <array>
#include <bit>

#include "larp/core/base.h"
#include "larp/hle/modules/gameinput.h"

namespace larp::hle::gameinput::taps {

/// The pad's buttons (14 bits) and the two triggers past half way.
[[nodiscard]] constexpr u16 bits(const PadState& p) noexcept {
  return static_cast<u16>((p.buttons & 0x3fff) | (p.left_trigger > 0.5f ? 1u << 14 : 0u) |
                          (p.right_trigger > 0.5f ? 1u << 15 : 0u));
}

struct Taps {
  u16 previous = 0;
  u16 pending = 0;
  std::array<u64, 16> expires{};

  /// A poll's `keys` with the presses the title has not read yet still down
  /// (each at most 100 ms); `active`: the mouse is captured on a pad that is
  /// there, else nothing is kept.
  constexpr PadState poll(PadState keys, bool active, u64 now) noexcept {
    if (!active) {
      previous = 0;
      pending = 0;
      return keys;
    }
    const u16 down = bits(keys);
    const u16 rising = static_cast<u16>(down & ~previous);
    previous = down;
    pending = static_cast<u16>(pending | rising);
    u16 check = pending;
    while (check != 0) {
      const usize i = static_cast<usize>(std::countr_zero(check));
      const u16 bit = static_cast<u16>(1u << i);
      check = static_cast<u16>(check & ~bit);
      if ((rising & bit) != 0) {
        expires[i] = now > ~u64{0} - 100'000 ? ~u64{0} : now + 100'000;
      } else if (now >= expires[i]) {
        pending = static_cast<u16>(pending & ~bit);
      }
    }
    keys.buttons |= static_cast<u32>(pending & 0x3fff);
    if ((pending & (1u << 14)) != 0) keys.left_trigger = 1.0f;
    if ((pending & (1u << 15)) != 0) keys.right_trigger = 1.0f;
    return keys;
  }

  /// The title read `pad`: its presses are seen.
  constexpr void read(const PadState& pad) noexcept { pending = static_cast<u16>(pending & ~bits(pad)); }
};

}  // namespace larp::hle::gameinput::taps
