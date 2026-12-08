// Native 1:1 mouse aiming for retail b99f876b, ported from Darner's
// `mousehook.rs` (v2026.12.04.01; RVAs from the preferred base 0x140000000)
// by way of larp-hle mouselook.rs. Declarations, implemented in
// src/hle/mouselook_win.cpp.
//
// `look_pull` (0x140e4e3d0) fills the `LookInputBlock` both cameras read
// with their heading and pitch deltas in radians. Its entry is hooked
// (larp/loader/callhook.h) to take its return; when it returns, the raw
// mouse counts gathered since (`WM_INPUT`) are scaled by the sensitivity and
// the camera's own zoom scale (+0x30, +0x34) and added to its heading
// (+0x00) and pitch (+0x04).
//
// The mouse is captured (hidden, held in the client area, its counts taken)
// while the window has the focus, F10 is closed and the title is in the
// world and not on a pause, frontend or shop screen (its globals, as
// Darner reads them). The weapon wheel gives the mouse back to the right
// stick (gameinput/mnk.h).
//
// On the title's menus and map the cursor shows and points (Darner's map
// hooks; the input side is gameinput/menumouse.h): the map's cursor follows
// it, a drag pans the map and the wheel zooms about it. Not here: selecting
// the menu item under the cursor, the vehicle camera's auto-centre.
#pragma once

#include <array>
#include <optional>
#include <string_view>

#include "larp/core/base.h"
#include "larp/hle/modules/gameinput/menumouse.h"

namespace larp::hle::mouselook {

/// The build these offsets are of (BLAKE3 of the executable, hex).
inline constexpr std::string_view BUILD = "b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93";

/// The look hook is in: the mouse aims 1:1.
[[nodiscard]] bool installed() noexcept;

/// Installs the look hook if mouse and keyboard is on (`bindings.ini`), its
/// `NativeAim` not off and the image (`blake3_hex`) is BUILD. Call before
/// the title runs.
void install_for(std::string_view blake3_hex, uptr base);

/// Installs the look hook: `base` the title's image, of BUILD; `sensitivity`
/// radians per count (nullopt, not finite or not positive: the default
/// 0.0015; clamped to 0.00005..0.05), `invert_y` up and down swapped,
/// `menus` the map's and the menus' hooks too.
///
/// `base` must be the mapped title image of BUILD, and no title thread runs.
void install(uptr base, std::optional<float> sensitivity, bool invert_y, bool menus);

/// Whether the mouse is captured for the look now.
[[nodiscard]] bool captured() noexcept;

/// Captures the mouse (`on`) for the look in `hwnd`, or lets it go: held in
/// the client area while captured. Called every poll; the counts gathered
/// while not captured are dropped.
void set_captured(void* hwnd, bool on);

/// A window message for the look: raw input registered for the window the
/// first time it sends one, and `WM_INPUT`'s counts gathered while captured.
/// Every message goes on to the window.
void window_message(void* hwnd, u32 message, iptr lparam);

/// The weapon / equipment / radio wheel shows (and no pause or shop menu).
[[nodiscard]] bool radial_wheel_active();

/// Why the mouse is not the look's now, of the title's screens: "map",
/// "frontend", "user_pause", "menu_pause", "sys_pause", "no_local_player",
/// "pause_menu", "shop_menu"; nullopt in the world
/// (the weapon wheel included), and without the hook.
[[nodiscard]] std::optional<std::string_view> menu_or_paused();

/// What the mouse is for now: the map, a menu, or the world (also with F10
/// open, or without the hooks).
[[nodiscard]] gameinput::menumouse::UiMode ui_mode();

/// The wheel zooms the map about the cursor (else the triggers zoom it).
[[nodiscard]] bool map_zoom_hooked() noexcept;

/// The title's map is open and updating.
[[nodiscard]] bool map_active();

/// The pure parts, for the implementation and its tests.
namespace detail {

/// A map drag without the ray cast: pixels rotated by the map's heading
/// (degrees) over its zoom, at Darner's drag sensitivity 2.5. A zoom that is
/// not finite or not above 0.05 counts as 1; a heading not finite as 0.
[[nodiscard]] std::array<float, 2> drag_pixels_delta(i32 dx, i32 dy, float heading_deg, float zoom) noexcept;

/// Whether `at` can be a pointer of the title's: at least 0x10000, in the
/// lower half, a multiple of 4.
[[nodiscard]] constexpr bool ptr_ok(u64 at) noexcept { return at >= 0x10000 && (at >> 47) == 0 && (at & 3) == 0; }

/// Radians per mouse count at a zoom scale of 1 (Darner's default).
inline constexpr float DEFAULT_SENS = 0.0015f;

/// The offset in the image of the HUD components' standard state function
/// (their vtable's +0x28), by which hud_comp_visible knows one.
inline constexpr usize HUD_STD_STATE_VFN = 0x04df'8430;

/// The sensitivity install() uses: `sensitivity` if finite and positive,
/// else the default; clamped to 0.00005..0.05.
[[nodiscard]] float effective_sensitivity(std::optional<float> sensitivity) noexcept;

/// The camera's zoom scale as read from the look's block: itself if finite
/// and in 0.02..2, else 1.
[[nodiscard]] float zoom_scale(float z) noexcept;

/// The heading and pitch deltas (radians) of `dx`, `dy` mouse counts. The title's
/// axes: mouse right turns clockwise (heading down), mouse up (dy < 0)
/// raises the pitch (unless `invert_y`).
[[nodiscard]] std::array<float, 2> look_deltas(i32 dx, i32 dy, float sens, float sx, float sy,
                                               bool invert_y) noexcept;

/// Whether a HUD component of `hash` shows, in the HUD manager's sorted
/// table (`entries`, `count` 16-byte entries: hash, +8 the component), as
/// the title judges it. `entries` must point at `count`
/// entries of a live table; `base` is the image's (only compared with).
[[nodiscard]] bool hud_comp_visible(uptr base, u64 entries, usize count, u32 hash) noexcept;

}  // namespace detail

}  // namespace larp::hle::mouselook
