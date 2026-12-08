// The keyboard's stand-in gamepad: which key drives each gamepad control
// (port of larp-core pad.rs of the released Rust build, 06c7b857).
//
// Anything that shows a control to the player names the key from it. It
// knows nothing of readings or devices. (This build's input reads the keys
// through its own table, gameinput::FALLBACK_BUTTONS, which holds the same
// keys.)
#pragma once

#include <array>
#include <optional>
#include <string_view>

#include "larp/core/base.h"

namespace larp::pad {

/// The Windows virtual keys of Backspace, Tab, Enter, Esc and the arrows.
inline constexpr u8 VK_BACK = 0x08;
inline constexpr u8 VK_TAB = 0x09;
inline constexpr u8 VK_RETURN = 0x0D;
inline constexpr u8 VK_ESCAPE = 0x1B;
inline constexpr u8 VK_LEFT = 0x25;
inline constexpr u8 VK_UP = 0x26;
inline constexpr u8 VK_RIGHT = 0x27;
inline constexpr u8 VK_DOWN = 0x28;

/// A control of a gamepad.
enum class PadControl : u8 {
  Menu,
  View,
  A,
  B,
  X,
  Y,
  Up,
  Down,
  Left,
  Right,
  LeftShoulder,
  RightShoulder,
  LeftStick,
  RightStick,
  LeftTrigger,
  RightTrigger,
  LeftStickUp,
  LeftStickDown,
  LeftStickLeft,
  LeftStickRight,
  RightStickUp,
  RightStickDown,
  RightStickLeft,
  RightStickRight,
};

/// Every control, in the order declared.
inline constexpr std::array<PadControl, 24> ALL_CONTROLS = {
    PadControl::Menu,          PadControl::View,           PadControl::A,
    PadControl::B,             PadControl::X,              PadControl::Y,
    PadControl::Up,            PadControl::Down,           PadControl::Left,
    PadControl::Right,         PadControl::LeftShoulder,   PadControl::RightShoulder,
    PadControl::LeftStick,     PadControl::RightStick,     PadControl::LeftTrigger,
    PadControl::RightTrigger,  PadControl::LeftStickUp,    PadControl::LeftStickDown,
    PadControl::LeftStickLeft, PadControl::LeftStickRight, PadControl::RightStickUp,
    PadControl::RightStickDown, PadControl::RightStickLeft, PadControl::RightStickRight,
};

/// The control's name, as the Rust's `Debug` prints it.
[[nodiscard]] constexpr std::string_view control_name(PadControl control) noexcept {
  constexpr std::array<std::string_view, 24> names = {
      "Menu",          "View",           "A",              "B",              "X",            "Y",
      "Up",            "Down",           "Left",           "Right",          "LeftShoulder", "RightShoulder",
      "LeftStick",     "RightStick",     "LeftTrigger",    "RightTrigger",   "LeftStickUp",  "LeftStickDown",
      "LeftStickLeft", "LeftStickRight", "RightStickUp",   "RightStickDown", "RightStickLeft", "RightStickRight",
  };
  return names[static_cast<usize>(control)];
}

/// The virtual key that drives `control` on the keyboard's stand-in gamepad.
[[nodiscard]] constexpr u8 fallback_key(PadControl control) noexcept {
  switch (control) {
    case PadControl::Menu: return VK_ESCAPE;
    case PadControl::View: return VK_TAB;
    case PadControl::A: return VK_RETURN;
    case PadControl::B: return VK_BACK;
    case PadControl::X: return 'X';
    case PadControl::Y: return 'Y';
    case PadControl::Up: return VK_UP;
    case PadControl::Down: return VK_DOWN;
    case PadControl::Left: return VK_LEFT;
    case PadControl::Right: return VK_RIGHT;
    case PadControl::LeftShoulder: return 'Q';
    case PadControl::RightShoulder: return 'E';
    case PadControl::LeftStick: return 'F';
    case PadControl::RightStick: return 'H';
    case PadControl::LeftTrigger: return 'Z';
    case PadControl::RightTrigger: return 'C';
    case PadControl::LeftStickUp: return 'W';
    case PadControl::LeftStickDown: return 'S';
    case PadControl::LeftStickLeft: return 'A';
    case PadControl::LeftStickRight: return 'D';
    case PadControl::RightStickUp: return 'I';
    case PadControl::RightStickDown: return 'K';
    case PadControl::RightStickLeft: return 'J';
    case PadControl::RightStickRight: return 'L';
  }
  return 0;
}

/// Where the stand-in pad's letters are on the keyboard: scan code (set 1)
/// and the letter a US layout prints there.
struct LetterPosition {
  u32 scan;
  u8 letter;
};
inline constexpr std::array<LetterPosition, 17> LETTER_POSITIONS = {{
    {0x10, 'Q'}, {0x11, 'W'}, {0x12, 'E'}, {0x13, 'R'}, {0x15, 'Y'}, {0x17, 'I'},
    {0x1E, 'A'}, {0x1F, 'S'}, {0x20, 'D'}, {0x21, 'F'}, {0x23, 'H'}, {0x24, 'J'},
    {0x25, 'K'}, {0x26, 'L'}, {0x2C, 'Z'}, {0x2D, 'X'}, {0x2E, 'C'},
}};

/// The scan code of the stand-in pad's letter `vk` on a US layout.
[[nodiscard]] constexpr std::optional<u32> letter_position(u8 vk) noexcept {
  for (const LetterPosition& at : LETTER_POSITIONS) {
    if (at.letter == vk) return at.scan;
  }
  return std::nullopt;
}

/// The key a layout has where the US layout has `letter`, for the letters
/// read by their place (LETTER_POSITIONS); `scan_to_vk` is the layout's scan
/// code to virtual key (`MapVirtualKeyExW`). Any other key, or a place where
/// the layout has no letter: `letter`.
template <class F>
[[nodiscard]] constexpr u8 letter_in_layout(u8 letter, F&& scan_to_vk) {
  if (const std::optional<u32> scan = letter_position(letter)) {
    const u32 vk = scan_to_vk(*scan);
    if (vk >= 0x41 && vk <= 0x5A) return static_cast<u8>(vk);
  }
  return letter;
}

}  // namespace larp::pad
