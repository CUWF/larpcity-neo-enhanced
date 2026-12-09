// The output mode (port of larp-gpu output_mode.rs). The output mode and the
// sizes of the display planes composited into it are independent. In
// particular a 1080p scene can carry a 4K UI plane.
#pragma once

#include <optional>
#include <span>
#include <utility>

#include "larp/core/base.h"

namespace larp::gpu::output_mode {

using Size = std::pair<u32, u32>;

// Set at launch only; the title's resolution setting requires a restart.
// The first size that is not zero stays.
void set_present_size(u32 width, u32 height) noexcept;

// Caps implicit swap chain sizing (used when no explicit resolution was
// requested), so a high-resolution UI overlay plane does not inflate the
// smaller console's default swap chain to 4K. The first cap stays.
void set_default_present_cap(u32 width, u32 height) noexcept;

// The output's size for a scene and the planes over it.
[[nodiscard]] Size for_planes(Size scene, std::span<const Size> overlays) noexcept;

namespace detail {
// The selected size, else the largest width and height of the scene and its
// overlays, each no larger than the cap's.
[[nodiscard]] constexpr Size resolve(std::optional<Size> selected, std::optional<Size> cap, Size scene,
                                     std::span<const Size> overlays) noexcept {
  if (selected) return *selected;
  u32 w = scene.first, h = scene.second;
  for (const Size& o : overlays) {
    w = w > o.first ? w : o.first;
    h = h > o.second ? h : o.second;
  }
  if (cap) return {w < cap->first ? w : cap->first, h < cap->second ? h : cap->second};
  return {w, h};
}
}  // namespace detail

}  // namespace larp::gpu::output_mode
