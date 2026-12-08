// Which console the title runs on (port of larp-gpu console.rs). Titles pick
// settings (resolution, memory budgets) by it, so the user chooses; Series X
// unless told.
#pragma once

#include <atomic>
#include <string_view>
#include <utility>

#include "larp/core/base.h"

namespace larp::gpu::console {

enum class Console : u8 { SeriesX, SeriesS };

inline constexpr usize kGiB = usize{1} << 30;

// Title memory in bytes: (GPU-optimal, standard). Series X in the advanced
// configuration; Series S has one range, counted as standard (7,776 MiB, the
// published console-mode figure). shortcut: later system updates gave
// Series S titles more; the title sizes nothing from this figure (it goes by
// the device type), so update it if a title does.
[[nodiscard]] constexpr std::pair<usize, usize> title_memory(Console c) noexcept {
  return c == Console::SeriesX ? std::pair{10 * kGiB, 7 * kGiB / 2} : std::pair{usize{0}, usize{7'776} << 20};
}

[[nodiscard]] constexpr std::string_view name(Console c) noexcept {
  return c == Console::SeriesX ? "Xbox Series X" : "Xbox Series S";
}

namespace detail {
inline std::atomic<bool> series_s{false};
}

// Set before the title starts.
inline void set(Console c) noexcept { detail::series_s.store(c == Console::SeriesS, std::memory_order_relaxed); }
[[nodiscard]] inline Console current() noexcept {
  return detail::series_s.load(std::memory_order_relaxed) ? Console::SeriesS : Console::SeriesX;
}

}  // namespace larp::gpu::console
