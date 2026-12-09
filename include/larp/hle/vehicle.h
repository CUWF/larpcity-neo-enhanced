// What the mouse and keyboard engine asks about where the player sits and
// what is in hand (larp-hle vehicle.rs at 06c7b857: the seat, the cinematic
// camera, the equipped weapon, the vehicle camera's auto-centre).
//
// SEAM, NOT A PORT. vehicle.rs (815 lines) reads the title's player, vehicle
// and weapon objects and hooks its vehicle camera; none of that is in this
// build yet. Every function here is named after the Rust item and answers
// what vehicle.rs answers while its hooks are not installed: on foot,
// nothing known. The engine (gameinput/mouse.h) is written against these, so
// porting vehicle.rs means replacing this header's bodies only.
#pragma once

#include <optional>

#include "larp/core/base.h"

namespace larp::hle::vehicle {

/// Where the player sits.
enum class Seat : u8 {
  /// On foot (or not known).
  None,
  Driver,
  AircraftPilot,
};

/// Vehicle camera auto-centre (`vehicle_auto_center`).
enum class AutoCenterMode : u8 {
  /// The title's own: the camera centres behind the vehicle.
  On = 0,
  /// Free for 1.5 s after the mouse moved, then centred smoothly.
  Auto = 1,
  /// Never centred while in a vehicle.
  Off = 2,
};

/// `vehicle::seat`: not read here, so on foot.
[[nodiscard]] inline Seat seat() noexcept { return Seat::None; }
/// `vehicle::keyboard_driving`: on only with the seat read installed.
[[nodiscard]] inline bool keyboard_driving() noexcept { return false; }
/// `vehicle::is_cinematic_camera_active`.
[[nodiscard]] inline bool is_cinematic_camera_active() noexcept { return false; }
/// `vehicle::is_unarmed`: nullopt, the weapon is not read.
[[nodiscard]] inline std::optional<bool> is_unarmed() noexcept { return std::nullopt; }
/// `vehicle::note_mouse_motion` (the `auto` mode's timer).
inline void note_mouse_motion() noexcept {}
/// `vehicle::auto_center_hook_active`: the camera hook is not placed.
[[nodiscard]] inline bool auto_center_hook_active() noexcept { return false; }
/// `vehicle::set_auto_center_mode`.
inline void set_auto_center_mode(AutoCenterMode) noexcept {}
/// `vehicle::cycle_auto_center` (F8); unreachable while the hook is not in.
[[nodiscard]] inline AutoCenterMode cycle_auto_center() noexcept { return AutoCenterMode::On; }

}  // namespace larp::hle::vehicle
