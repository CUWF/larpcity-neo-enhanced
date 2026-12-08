// Mouse and keyboard as a pad, from `bindings.ini` (`LARP_MNK_BINDINGS`, the
// file's path; a file that does not read: off) or, with the variable unset,
// from `controls.ini` as the released Rust build reads it (controls.h; on
// with the Classic PC keys where there is no file). Ported from
// Darner's `mnk.rs` (v2026.12.04.01) by way of larp-hle
// modules/gameinput/mnk.rs; declarations, implemented in
// src/hle/modules/gameinput/mnk_win.cpp.
//
// Keys and mouse buttons press the pad's buttons, triggers and left stick as
// the file binds them; the mouse's motion is the right stick (the cursor
// kept at the window's centre and hidden while the game window has the
// focus); each wheel notch is a short press of `WheelUp` or `WheelDown`.
//
// Keys are read from the keyboard state the poll already has, so the F10
// menu, which takes the keys while open, takes these too; the mouse's look
// rests while it is open.
#pragma once

#include <array>
#include <atomic>
#include <deque>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/hle/modules/gameinput.h"

namespace larp::hle::gameinput::mnk {

/// The settings menu (F10) takes the input: the mouse rests and the cursor
/// is left free. Set by the poll (gameinput::menu_input).
inline std::atomic<bool> MENU_OPEN{false};

/// Forgets every latched mouse button: the focus is gone, so no button-up is
/// coming.
void forget_buttons() noexcept;

/// A mouse message from the window's loop (the buttons the loop has seen
/// down are latched, a bit per virtual key: a press the 8 ms poll races with
/// is still seen). Returns whether it was a button's.
bool note_button(u32 message, uptr wparam) noexcept;

/// A `WM_MOUSEWHEEL` delta from the window procedure: counted while mouse
/// and keyboard is on, the window has the focus and F10 is closed.
void wheel_scroll(void* hwnd, i32 delta);

/// The native look's settings (larp/hle/mouselook.h): `NativeAim` (1, or 0
/// for the right stick only), `AimSensitivity` (radians per mouse count,
/// unset: 0.0015), `InvertY` (0 or 1) and `MenuMouse` (1, or 0 for the pad's
/// way on menus and the map).
struct AimSettings {
  bool native = true;
  std::optional<float> sensitivity;
  bool invert_y = false;
  bool menus = true;
};

/// The native look's settings; nullopt while mouse and keyboard is off.
/// (The Rust re-exports it as `gameinput::aim_settings`.)
[[nodiscard]] std::optional<AimSettings> aim_settings();

/// Mouse and keyboard is on: the bindings were read (once).
[[nodiscard]] bool enabled();

/// The cursor is hidden: mouse and keyboard on, F10 closed, the cursor held
/// at the window's centre for the look.
[[nodiscard]] bool hides_cursor();

/// The pad mouse and keyboard make now, `keys` the keyboard's held keys as
/// the poll has them; nullopt while off.
[[nodiscard]] std::optional<PadState> sample(std::span<const KeyState> keys);

/// The windows' message handler (gpu_hooks' on_window_input): mouse buttons
/// and the wheel noted, the buttons forgotten with the focus, and the cursor
/// hidden over the client area while the look holds it. Every message but a
/// hidden (or, on the title's menus, shown) cursor's goes on to the window
/// as before (nullopt).
std::optional<iptr> window_message(void* hwnd, u32 message, uptr wparam, iptr lparam);

/// The pure parts, for the implementation and its tests.
namespace detail {

/// The wheel as two pseudo virtual keys (0x0E and 0x0F are unassigned).
inline constexpr u8 WHEEL_UP = 0x0E;
inline constexpr u8 WHEEL_DOWN = 0x0F;
/// One notch, as `WM_MOUSEWHEEL` counts.
inline constexpr i32 WHEEL_DELTA_ = 120;
/// A notch presses its key this long, then lets go this long (ms).
inline constexpr u64 WHEEL_PULSE_MS = 70;
inline constexpr u64 WHEEL_GAP_MS = 40;
/// Notches waiting, at most.
inline constexpr usize WHEEL_QUEUE_MAX = 16;

/// Whether `vk` names a mouse button (`Mouse1`..`Mouse5` are the virtual
/// keys 1, 2, 4, 5 and 6).
[[nodiscard]] constexpr bool is_mouse_button(u8 vk) noexcept { return vk >= 1 && vk <= 6; }

/// Wheel deltas as presses: each whole notch one short press, one after
/// another.
struct Wheel {
  /// Delta short of a whole notch.
  i32 rest = 0;
  std::deque<u8> queue;
  /// The key being pressed, and until when (ms).
  std::optional<std::pair<u8, u64>> now;
  /// No new press before this (ms).
  u64 free_at = 0;

  /// A delta (positive: up); a turn the other way drops what was left.
  void scroll(i32 delta);
  /// The pseudo key pressed at `ms`, if any.
  std::optional<u8> poll(u64 ms);
};

/// How the pad sprints (`SprintMode` in bindings.ini).
enum class SprintMode : u8 {
  /// The left stick clicked once as the player starts moving.
  Click,
  /// The left stick held in while moving.
  HoldLs,
  /// A tapped over and over while moving.
  TapA,
  /// A held while moving.
  HoldA,
};

/// "click"; "hold" | "holdls"; "tap" | "tapa"; "holda" (trimmed, any case).
[[nodiscard]] std::optional<SprintMode> parse_sprint_mode(std::string_view s);

/// Sprint as the pad does it, while the player moves with a sprint key held
/// (never standing still, where the stick's click is another action). A
/// click starts 60 ms after sprint is wanted and holds 120 ms; `tap` presses
/// A 70 ms, lets go 90 ms, over and over.
struct Sprint {
  /// Since when sprint has been wanted.
  std::optional<Instant> since;
  /// The pad buttons sprint presses now.
  u32 step(bool wanted, Instant now, SprintMode mode);
};

/// "1" | "on" | "true" | "yes" and "0" | "off" | "false" | "no" (trimmed,
/// any case).
[[nodiscard]] std::optional<bool> flag(std::string_view input);

/// A key's virtual key by its name in the file: one letter or digit, `0x..`
/// (1..254), Mouse1..Mouse5, WheelUp, WheelDown, Backspace, Tab, Enter,
/// Shift, Ctrl, Alt, Esc, Space, Left, Up, Right, Down (trimmed, any case).
[[nodiscard]] std::optional<u8> key(std::string_view name);

struct Bindings {
  /// (virtual key, pad button bit).
  std::vector<std::pair<u8, u32>> buttons;
  /// The triggers, the left stick's four ways and the right stick's: LT, RT,
  /// MoveLeft, MoveRight, MoveDown, MoveUp, LookLeft, LookRight, LookDown,
  /// LookUp.
  std::array<std::vector<u8>, 10> axes;
  float sensitivity = 0.045f;
  /// Keys that sprint.
  std::vector<u8> sprint;
  SprintMode sprint_mode = SprintMode::Click;
  AimSettings aim;
};

/// The file's bindings (`out = key[, key...]`, `#` starts a comment; outs:
/// A B X Y LB RB LS RS Menu View DpadUp DpadDown DpadLeft DpadRight, the
/// axes above, Sprint, and the settings Sensitivity, AimSensitivity,
/// NativeAim, MenuMouse, SprintMode, InvertY), or "line N: <the line>" for
/// the first that does not read.
[[nodiscard]] std::expected<Bindings, std::string> parse(std::string_view file);

/// Whether `vk` is held in `keys`. The poll reports Shift, Ctrl and Alt by
/// side only (0xA0..0xA5), so their generic keys (0x10..0x12) are either
/// side's.
[[nodiscard]] bool key_held(std::span<const KeyState> keys, u8 vk) noexcept;

/// The mouse's motion as the right stick: the velocity filtered (20 ms)
/// before it is limited, small movements lifted past the controller's dead
/// zone (0.24) with their direction kept; at rest 40 ms after the last
/// motion.
struct Look {
  std::array<float, 2> velocity{};
  std::array<float, 2> stick{};
  std::optional<Instant> last_motion;

  /// `delta` the cursor's counts since the last update (y down), `elapsed`
  /// the time since it, `sensitivity` the file's `Sensitivity`.
  void update(std::array<i32, 2> delta, Instant now, Duration elapsed, float sensitivity);
};

/// What a poll has besides the keyboard's keys.
struct Inputs {
  /// The mouse is the title's menus' or map's: its buttons and wheel are not
  /// the bindings', and nothing sprints.
  bool ui = false;
  /// The mouse buttons that count as held (latched or held now, and not
  /// swallowed), a bit per virtual key.
  u32 mouse = 0;
  /// The wheel's pseudo key pressed now.
  std::optional<u8> wheel_key;
  /// The pad the menus' mouse makes (menumouse::pad).
  PadState ui_pad;
  /// The mouse's motion as the right stick.
  std::array<float, 2> stick{};
};

/// Whether the bound key `vk` (a key, a mouse button or a wheel pseudo key)
/// is held.
[[nodiscard]] bool held(std::span<const KeyState> keys, const Inputs& in, u8 vk) noexcept;

/// The pad the bindings make of the keys and `in`; the look keys go over the
/// mouse's stick while one is held.
[[nodiscard]] PadState pad(const Bindings& b, std::span<const KeyState> keys, const Inputs& in, Sprint& sprint,
                           Instant now);

}  // namespace detail

}  // namespace larp::hle::gameinput::mnk
