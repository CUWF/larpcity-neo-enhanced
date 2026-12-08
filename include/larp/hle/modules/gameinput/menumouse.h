// The mouse on the title's menus and map, ported from Darner's
// `gameinput.rs` (v2026.12.04.01) by way of larp-hle
// modules/gameinput/menumouse.rs: the system cursor shows and points.
// Declarations, implemented in src/hle/modules/gameinput/menumouse_win.cpp.
//
// On a menu left click is A, right click B, the wheel the d-pad's up and down, the
// side buttons the shoulders. On the map the cursor is the map's own:
// dragging with the left (or middle) button pans it 1:1, the wheel zooms
// about the cursor, a left click (no drag) is A (a waypoint), right click B,
// a middle click X.
//
// The window's thread feeds it (window_message), the poll takes the pad it
// makes (pad), the title's map and menu threads take the cursor, drag and
// zoom (mouselook).
#pragma once

#include <array>
#include <optional>

#include "larp/core/base.h"
#include "larp/hle/modules/gameinput.h"

namespace larp::hle::gameinput::menumouse {

/// What the mouse is for now.
enum class UiMode : u8 {
  /// The world (or F10, or no hooks): not the menus'.
  None,
  Menu,
  Map,
};

/// One drag step since the map last took one: where the cursor was and is
/// (normalized to the client area), and by how many pixels it moved.
struct DragStep {
  std::array<float, 2> prev_norm{};
  std::array<float, 2> cur_norm{};
  i32 dx_px = 0;
  i32 dy_px = 0;

  friend constexpr bool operator==(const DragStep&, const DragStep&) = default;
};

/// The cursor, normalized to the client area (0..1 each way; 0.5, 0.5 until
/// the mouse moves).
[[nodiscard]] std::array<float, 2> cursor_norm() noexcept;

/// The map's cursor follows the mouse (it moved, clicked or scrolled on the
/// map).
[[nodiscard]] bool map_cursor_active() noexcept;
void set_map_cursor_active(bool on) noexcept;

/// The wheel's delta on the map since it was last taken (positive: in).
[[nodiscard]] i32 take_zoom_wheel() noexcept;

/// The drag since it was last taken.
[[nodiscard]] std::optional<DragStep> take_drag();

/// A window message while the mouse is the menus' (`mode` not None): the
/// cursor's position, clicks, drags and the wheel. Returns whether it was
/// taken (the bindings do not see it). A new mode starts clean (a button
/// held across the change is never a click in it).
bool window_message(UiMode mode, void* hwnd, u32 message, uptr wparam, iptr lparam);

/// The pad the mouse makes on the menus now; `buttons_held` the mouse
/// buttons held now (bits by virtual key, as `GetAsyncKeyState` has them),
/// so a release the window missed lets go. A click's button is pressed
/// 80 ms; a wheel notch on a menu 70 ms, then let go 40 ms.
[[nodiscard]] PadState pad(UiMode mode, u32 buttons_held);

/// The pure parts, for the implementation and its tests.
namespace detail {

/// Drag past this (squared pixels) before the map pans.
inline constexpr i32 DRAG_THRESHOLD_SQ = 16;

/// A button that drags (left, middle): where it went down and was last.
struct Held {
  bool down = false;
  std::array<i32, 2> origin{};
  std::array<i32, 2> last{};
  std::array<float, 2> origin_norm{};
  std::array<float, 2> last_norm{};
  bool dragged = false;

  void press(std::array<i32, 2> at, std::array<float, 2> norm) noexcept;

  struct Moved {
    i32 dx, dy;
    std::array<float, 2> from;
  };
  /// The pixels moved and the step's start (normalized), nullopt short of a
  /// drag.
  std::optional<Moved> moved(std::array<i32, 2> at, std::array<float, 2> norm) noexcept;
};

/// A client position normalized to a client area of `size`, clamped to 0..1.
[[nodiscard]] std::array<float, 2> norm_at(i32 x, i32 y, std::array<i32, 2> size) noexcept;

}  // namespace detail

}  // namespace larp::hle::gameinput::menumouse
