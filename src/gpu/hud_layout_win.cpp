#include "larp/gpu/hud_layout.h"

#include <atomic>
#include <bit>

#include "env_win.h"
#include "larp/core/switch.h"
#include "larp/gpu/dxgi.h"

namespace larp::gpu::hud_layout {
namespace {

std::atomic<bool> g_edges{false};
std::atomic<u32> g_scale{std::bit_cast<u32>(1.0f)};
std::atomic<bool> g_live{false};
std::atomic<u64> g_active_stage{0};

f32 scale_now() noexcept { return std::bit_cast<f32>(g_scale.load(std::memory_order_relaxed)); }

}  // namespace

void enable_live(std::pair<u32, u32> stage) noexcept {
  set_active_virtual_size(stage);
  g_live.store(true, std::memory_order_release);
}

bool live() noexcept { return g_live.load(std::memory_order_acquire); }

void set_active_virtual_size(std::pair<u32, u32> stage) noexcept {
  g_active_stage.store(u64{stage.first} | u64{stage.second} << 32, std::memory_order_release);
}

std::optional<std::pair<u32, u32>> active_virtual_size() noexcept {
  const u64 value = g_active_stage.load(std::memory_order_acquire);
  if (value == 0) return std::nullopt;
  return std::pair<u32, u32>{static_cast<u32>(value), static_cast<u32>(value >> 32)};
}

void ask_placement(f64 value) noexcept { g_edges.store(value == 1.0, std::memory_order_relaxed); }

void ask_scale(f64 value) noexcept {
  g_scale.store(std::bit_cast<u32>(detail::scale_of(value)), std::memory_order_relaxed);
}

bool virtual_hud() {
  static const bool on = [] {
    const auto value = env::var(L"LARP_EXPERIMENTAL_VIRTUAL_HUD");
    return detail::virtual_hud_said(value ? std::optional<std::string_view>(*value) : std::nullopt);
  }();
  return on;
}

bool active() {
  return !virtual_hud() && dxgi::native_output().has_value() &&
         (g_edges.load(std::memory_order_relaxed) || scale_now() != 1.0f);
}

bool selected_edges() noexcept { return g_edges.load(std::memory_order_relaxed); }

std::optional<std::pair<u32, u32>> selected_virtual_size(std::pair<u32, u32> output) noexcept {
  return virtual_size(output, g_edges.load(std::memory_order_relaxed), scale_now());
}

std::optional<Viewport> viewport(const Viewport& original, bool minimap) {
  if (!active()) return std::nullopt;
  const auto output = dxgi::native_output();
  if (!output) return std::nullopt;
  return detail::viewport_on(original, minimap, *output, g_edges.load(std::memory_order_relaxed), scale_now());
}

namespace detail {

bool virtual_hud_said(std::optional<std::string_view> value) noexcept {
  return value && switches::detail::trimmed(*value) == "1";
}

f32 scale_of(f64 value) noexcept {
  if (!std::isfinite(value)) return 1.0f;
  return static_cast<f32>(value < 0.5 ? 0.5 : value > 1.5 ? 1.5 : value);
}

std::optional<Viewport> viewport_on(const Viewport& original, bool minimap, std::pair<u32, u32> output,
                                    bool asked_edges, f32 asked_scale) noexcept {
  const auto [width, height] = output;
  const auto stage = virtual_size(output, false, 1.0f);
  if (!stage) return std::nullopt;
  const f32 ratio = (static_cast<f32>(height) * static_cast<f32>(stage->first)) /
                    (static_cast<f32>(width) * static_cast<f32>(stage->second));
  const f32 scale = minimap ? asked_scale : 1.0f;
  const bool edges = minimap && asked_edges;
  if (!virtual_size(output, edges, scale)) return std::nullopt;
  const f32 left = edges ? 0.0f : 1920.0f * (1.0f - ratio);
  Viewport out = original;
  out.top_left_x = left;
  out.top_left_y = 2160.0f * (1.0f - scale);
  out.width = 3840.0f * ratio * scale;
  out.height = 2160.0f * scale;
  return out;
}

}  // namespace detail

}  // namespace larp::gpu::hud_layout
