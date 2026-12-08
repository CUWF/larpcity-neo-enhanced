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

}  // namespace larp::hooks
