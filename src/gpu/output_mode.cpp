#include "larp/gpu/output_mode.h"

#include <atomic>

namespace larp::gpu::output_mode {
namespace {

// A size set once: width in the low half, height in the high; 0 is none
// (neither half of a size that was set is zero).
struct Once {
  std::atomic<u64> value{0};
  void set(u32 width, u32 height) noexcept {
    if (width == 0 || height == 0) return;
    u64 none = 0;
    value.compare_exchange_strong(none, u64{width} | u64{height} << 32, std::memory_order_acq_rel);
  }
  [[nodiscard]] std::optional<Size> get() const noexcept {
    const u64 v = value.load(std::memory_order_acquire);
    if (v == 0) return std::nullopt;
    return Size{static_cast<u32>(v), static_cast<u32>(v >> 32)};
  }
};

Once g_selected;
Once g_max_implicit;

}  // namespace

void set_present_size(u32 width, u32 height) noexcept { g_selected.set(width, height); }

void set_default_present_cap(u32 width, u32 height) noexcept { g_max_implicit.set(width, height); }

Size for_planes(Size scene, std::span<const Size> overlays) noexcept {
  return detail::resolve(g_selected.get(), g_max_implicit.get(), scene, overlays);
}

}  // namespace larp::gpu::output_mode
