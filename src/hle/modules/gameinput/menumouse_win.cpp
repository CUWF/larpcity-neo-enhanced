// The mouse on the title's menus and map (port of larp-hle
// modules/gameinput/menumouse.rs; see the header).
#include "larp/hle/modules/gameinput/menumouse.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/hle/modules/gameinput.h"
#include "larp/hle/mouselook.h"

#include <windows.h>

namespace larp::hle::gameinput::menumouse {

namespace {

using detail::Held;

/// How long a click's button is pressed.
constexpr std::chrono::milliseconds PULSE{80};
/// A wheel notch on a menu: pressed this long, then let go this long.
constexpr std::chrono::milliseconds WHEEL_PULSE{70};
constexpr std::chrono::milliseconds WHEEL_GAP{40};

std::atomic<u32> g_cursor_x{0x3f00'0000u};
std::atomic<u32> g_cursor_y{0x3f00'0000u};
std::atomic<bool> g_map_cursor_active{false};
std::atomic<i32> g_zoom_wheel{0};
std::mutex g_drag_mutex;
std::optional<DragStep> g_drag;

void clear_map_inputs() {
  g_zoom_wheel.store(0, std::memory_order_relaxed);
  const std::lock_guard lock(g_drag_mutex);
  g_drag.reset();
}

i32 saturating_add(i32 a, i32 b) noexcept {
  const i64 sum = static_cast<i64>(a) + static_cast<i64>(b);
  return static_cast<i32>(std::clamp<i64>(sum, INT32_MIN, INT32_MAX));
}

struct Ui {
  UiMode mode = UiMode::None;
  Held lmb;
  Held mmb;
  bool rmb = false;
  bool xb1 = false;
  bool xb2 = false;
  std::vector<std::pair<u32, Instant>> pulses;
  i32 wheel_steps = 0;
  i32 wheel_rest = 0;
  /// The wheel's press: up or down, and since when; then a gap until.
  std::optional<std::pair<bool, Instant>> wheel_now;
  std::optional<Instant> wheel_free_at;

  void pulse(u32 button) {
    std::erase_if(pulses, [button](const std::pair<u32, Instant>& p) { return p.first == button; });
    pulses.emplace_back(button, std::chrono::steady_clock::now());
  }

  /// Follows the mode: a new mode starts clean (a button held across the
  /// change is never a click in it).
  void sync(UiMode now_mode) {
    if (mode == now_mode) return;
    *this = Ui{};
    mode = now_mode;
    clear_map_inputs();
    if (now_mode != UiMode::Map) set_map_cursor_active(false);
  }
};

std::mutex g_ui_mutex;
Ui g_ui;

std::optional<std::array<i32, 2>> client(void* hwnd) {
  RECT rect{};
  if (GetClientRect(static_cast<HWND>(hwnd), &rect) == 0 || rect.right <= 0 || rect.bottom <= 0) return std::nullopt;
  return std::array<i32, 2>{static_cast<i32>(rect.right), static_cast<i32>(rect.bottom)};
}

void place(std::array<float, 2> norm) noexcept {
  g_cursor_x.store(std::bit_cast<u32>(norm[0]), std::memory_order_relaxed);
  g_cursor_y.store(std::bit_cast<u32>(norm[1]), std::memory_order_relaxed);
}

}  // namespace

namespace detail {

void Held::press(std::array<i32, 2> at, std::array<float, 2> norm) noexcept {
  down = true;
  origin = at;
  last = at;
  origin_norm = norm;
  last_norm = norm;
  dragged = false;
}

std::optional<Held::Moved> Held::moved(std::array<i32, 2> at, std::array<float, 2> norm) noexcept {
  if (!down) return std::nullopt;
  std::array<i32, 2> from = last;
  std::array<float, 2> from_norm = last_norm;
  if (!dragged) {
    const i32 dx = at[0] - origin[0];
    const i32 dy = at[1] - origin[1];
    if (dx * dx + dy * dy < DRAG_THRESHOLD_SQ) return std::nullopt;
    dragged = true;
    from = origin;
    from_norm = origin_norm;
  }
  last = at;
  last_norm = norm;
  return Moved{at[0] - from[0], at[1] - from[1], from_norm};
}

std::array<float, 2> norm_at(i32 x, i32 y, std::array<i32, 2> size) noexcept {
  return {std::clamp(static_cast<float>(x) / static_cast<float>(size[0]), 0.0f, 1.0f),
          std::clamp(static_cast<float>(y) / static_cast<float>(size[1]), 0.0f, 1.0f)};
}

}  // namespace detail

std::array<float, 2> cursor_norm() noexcept {
  return {std::bit_cast<float>(g_cursor_x.load(std::memory_order_relaxed)),
          std::bit_cast<float>(g_cursor_y.load(std::memory_order_relaxed))};
}

bool map_cursor_active() noexcept { return g_map_cursor_active.load(std::memory_order_relaxed); }

void set_map_cursor_active(bool on) noexcept { g_map_cursor_active.store(on, std::memory_order_relaxed); }

i32 take_zoom_wheel() noexcept { return g_zoom_wheel.exchange(0, std::memory_order_acq_rel); }

std::optional<DragStep> take_drag() {
  const std::lock_guard lock(g_drag_mutex);
  return std::exchange(g_drag, std::nullopt);
}

bool window_message(UiMode mode, void* hwnd, u32 message, uptr wparam, iptr lparam) {
  const std::lock_guard lock(g_ui_mutex);
  Ui& ui = g_ui;
  ui.sync(mode);
  if (mode == UiMode::None) return false;
  const std::array<i32, 2> at = {static_cast<i32>(static_cast<i16>(static_cast<u16>(lparam & 0xffff))),
                                 static_cast<i32>(static_cast<i16>(static_cast<u16>((lparam >> 16) & 0xffff)))};
  const std::optional<std::array<i32, 2>> size = client(hwnd);
  const std::array<float, 2> norm = size ? detail::norm_at(at[0], at[1], *size) : cursor_norm();
  const bool map = mode == UiMode::Map;
  switch (message) {
    case WM_MOUSEMOVE: {
      if (size) place(norm);
      if (map) {
        set_map_cursor_active(true);
        std::optional<Held::Moved> step = ui.lmb.moved(at, norm);
        if (!step) step = ui.mmb.moved(at, norm);
        if (step) {
          const std::lock_guard drag_lock(g_drag_mutex);
          if (g_drag) {
            g_drag->cur_norm = norm;
            g_drag->dx_px = saturating_add(g_drag->dx_px, step->dx);
            g_drag->dy_px = saturating_add(g_drag->dy_px, step->dy);
          } else {
            g_drag = DragStep{step->from, norm, step->dx, step->dy};
          }
        }
      }
      break;
    }
    case WM_LBUTTONDOWN:
      place(norm);
      ui.lmb.press(at, norm);
      if (map) {
        set_map_cursor_active(true);
      } else {
        ui.pulse(A);
      }
      break;
    case WM_LBUTTONUP: {
      const Held was = std::exchange(ui.lmb, Held{});
      if (map && was.down && !was.dragged) ui.pulse(A);
      break;
    }
    case WM_MBUTTONDOWN:
      if (map) {
        place(norm);
        set_map_cursor_active(true);
        ui.mmb.press(at, norm);
      }
      break;
    case WM_MBUTTONUP:
      if (map) {
        const Held was = std::exchange(ui.mmb, Held{});
        if (was.down && !was.dragged) ui.pulse(X);
      }
      break;
    case WM_RBUTTONDOWN:
      if (map) set_map_cursor_active(true);
      ui.rmb = true;
      ui.pulse(B);
      break;
    case WM_RBUTTONUP:
      ui.rmb = false;
      break;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP: {
      const bool down = message == WM_XBUTTONDOWN;
      const bool second = ((wparam >> 16) & 0xffff) == 2;
      (second ? ui.xb2 : ui.xb1) = down;
      if (down) ui.pulse(second ? RIGHT_SHOULDER : LEFT_SHOULDER);
      break;
    }
    case WM_MOUSEWHEEL: {
      const i32 delta = static_cast<i32>(static_cast<i16>(static_cast<u16>((wparam >> 16) & 0xffff)));
      if (map && mouselook::map_zoom_hooked()) {
        set_map_cursor_active(true);
        g_zoom_wheel.fetch_add(delta, std::memory_order_relaxed);
      } else {
        ui.wheel_rest += delta;
        const i32 notches = ui.wheel_rest / 120;
        ui.wheel_rest %= 120;
        ui.wheel_steps = std::clamp(ui.wheel_steps + notches, -16, 16);
      }
      break;
    }
    default:
      return false;
  }
  return true;
}

PadState pad(UiMode mode, u32 buttons_held) {
  const std::lock_guard lock(g_ui_mutex);
  Ui& ui = g_ui;
  ui.sync(mode);
  if (mode == UiMode::None) return PadState{};
  const auto held = [buttons_held](u32 vk) { return (buttons_held & (1u << vk)) != 0; };
  if (!held(1)) ui.lmb = Held{};
  if (!held(2)) ui.rmb = false;
  if (!held(4)) ui.mmb = Held{};
  if (!held(5)) ui.xb1 = false;
  if (!held(6)) ui.xb2 = false;
  const Instant now = std::chrono::steady_clock::now();
  std::erase_if(ui.pulses, [now](const std::pair<u32, Instant>& p) { return !(now - p.second < PULSE); });
  u32 buttons = 0;
  for (const auto& p : ui.pulses) buttons |= p.first;
  if (mode == UiMode::Menu && ui.lmb.down) buttons |= A;
  if (ui.rmb) buttons |= B;
  if (ui.xb1) buttons |= LEFT_SHOULDER;
  if (ui.xb2) buttons |= RIGHT_SHOULDER;
  // The wheel: one press per notch, a gap between.
  if (ui.wheel_now && now - ui.wheel_now->second >= WHEEL_PULSE) {
    ui.wheel_now.reset();
    ui.wheel_free_at = now + WHEEL_GAP;
  }
  if (!ui.wheel_now && ui.wheel_steps != 0 && (!ui.wheel_free_at || now >= *ui.wheel_free_at)) {
    const bool up = ui.wheel_steps > 0;
    ui.wheel_steps -= up ? 1 : -1;
    ui.wheel_now = std::pair<bool, Instant>(up, now);
  }
  PadState out;
  out.buttons = buttons;
  if (ui.wheel_now) {
    const bool up = ui.wheel_now->first;
    if (mode == UiMode::Menu) {
      out.buttons |= up ? UP : DOWN;
    } else if (up) {
      // The map without the zoom hook: the triggers zoom.
      out.right_trigger = 1.0f;
    } else {
      out.left_trigger = 1.0f;
    }
  }
  return out;
}

}  // namespace larp::hle::gameinput::menumouse
