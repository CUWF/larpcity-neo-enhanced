// Per-build addresses in known title builds (port of larp-loader hooks.rs).
// Only per-build offsets live here (nothing of the title itself). Every
// lookup checks the build's hash first.
#pragma once

#include <optional>
#include <span>

#include "larp/core/base.h"

namespace larp::hooks {

// The address of the title's watchdog heartbeat in the image at `base` whose
// original BLAKE3 is `blake3`; nullopt for another build.
[[nodiscard]] std::optional<uptr> watchdog_heartbeat(uptr base, std::span<const u8, 32> blake3) noexcept;

// The address of the title's watchdog quit flag (bit 0 of a byte: set, the
// watchdog's thread leaves before it counts) in the image at `base` whose
// original BLAKE3 is `blake3`, when the watchdog's trap is where it was
// found; nullopt for another build. Reads the mapped image's code.
[[nodiscard]] std::optional<uptr> watchdog_quit_flag(uptr base, std::span<const u8, 32> blake3) noexcept;

}  // namespace larp::hooks
