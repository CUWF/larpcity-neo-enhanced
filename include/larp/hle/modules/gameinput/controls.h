// `controls.ini`: the mouse and keyboard file of the released Rust build
// (larp-hle modules/gameinput/mouse.rs at 06c7b857), read the way that build
// reads it, and turned into the bindings this build's mouse and keyboard
// engine takes (mnk.h, which is the pinned reference's and read its own
// `bindings.ini` only).
//
// Ported: where the file is looked for, its encoding (UTF-16 by its byte
// order mark, else UTF-8 with any other byte replaced), its `key = value`
// lines, the key names, every binding key with its aliases and built-in
// default, the Classic PC preset and how a file's profile is told, and the
// options `sensitivity`, `invert_y`, `wheel_invert` and `enabled`.
//
// Not in this build's engine, so read and named in the log but without
// effect: the walk key, keyboard driving (handbrake, horn, radio, headlights
// at the wheel), the pilot-seat flight keys, the puzzle drag, the
// right-stick-mouse hold, `lmb_melee`, `ads_sensitivity` and
// `vehicle_auto_center`. They need the seat and weapon reads of the released
// build. The file is never written (the released build saves a filled-in
// profile; its menu's Controls tab is not ported).
#pragma once

#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/core/platform.h"
#include "larp/hle/modules/gameinput.h"
#include "larp/hle/modules/gameinput/mnk.h"

namespace larp::hle::gameinput::controls {

/// A `controls.ini`'s bytes as UTF-8 text: UTF-16 by its byte order mark (LE
/// or BE), else UTF-8 with any byte that is not replaced by U+FFFD. The keys
/// and values are ASCII, so no binding is lost to the encoding. The settings
/// file is decoded the same way.
[[nodiscard]] std::string decode(std::span<const u8> bytes);

/// The file's entries: key (lower case) to value, both trimmed; the last
/// line of a key counts. `;` and `#` start a comment, `[section]` lines and
/// lines without a key or a value are skipped.
using Entries = std::map<std::string, std::string, std::less<>>;
[[nodiscard]] Entries parse_ini(std::string_view text);

/// A key's or mouse button's virtual key by its name in the file (trimmed,
/// any case): a letter or digit, `0x..`, MOUSE1..MOUSE5 (LMB, RMB, MMB,
/// XBUTTON1, XBUTTON2), SPACE, SHIFT, CTRL, ALT and their sides, the arrows,
/// F1..F12, the numpad and the punctuation keys.
[[nodiscard]] std::optional<u8> parse_vk(std::string_view name);

/// The name `parse_vk` reads back, as the log shows a key.
[[nodiscard]] std::string vk_name(u8 vk);

/// The keys that fly an aircraft from the pilot's seat (`flight_*`).
struct FlightBinds {
  std::vector<u8> throttle_up, throttle_down, yaw_left, yaw_right, pitch_down, pitch_up, roll_left, roll_right,
      fire, gear;

  [[nodiscard]] bool any() const noexcept;
  friend bool operator==(const FlightBinds&, const FlightBinds&) = default;
};

/// What the file binds, as the released build holds it.
struct Keys {
  /// (virtual key, pad button bit).
  std::vector<std::pair<u8, u32>> buttons;
  /// Keys or mouse buttons that press LS + RS together (focus).
  std::vector<u8> focus;
  /// 0: unbound.
  u8 left_trigger = 0;
  u8 right_trigger = 0;
  std::vector<u8> move_up, move_down, move_left, move_right;
  u8 handbrake = 0;
  u8 right_stick_mouse = 0;
  std::vector<u8> walk, horn, radio, headlights, left_drag, right_drag;
  FlightBinds flight;

  friend bool operator==(const Keys&, const Keys&) = default;
};

/// The bindings of `entries`, each key at its built-in default where the
/// file does not name it. `walk_env`: `LARP_WALK_KEY`, taken where the file
/// has no `walk`.
[[nodiscard]] Keys build(const Entries& entries, std::optional<std::string_view> walk_env = std::nullopt);

/// A set of bindings: `Modern` is the built-in layout (a file without
/// binding keys set to it), `Classic` the classic PC action-game layout
/// (the default), `Custom` whatever the file says.
enum class Profile : u8 { Modern, Classic, Custom };
[[nodiscard]] std::string_view profile_name(Profile p) noexcept;
[[nodiscard]] std::optional<Profile> parse_profile(std::string_view text);

/// The entries the Classic PC profile sets.
[[nodiscard]] std::span<const std::pair<std::string_view, std::string_view>> classic_preset() noexcept;

/// The file's profile: by its `profile` key where the bindings are that
/// profile's, by the bindings alone without the key; a file with no binding
/// keys is Classic.
[[nodiscard]] Profile infer_profile(const Entries& entries);

/// `infer_profile`, and for Classic the preset's entries put into `entries`
/// (all of them, or only the keys added after the profile first shipped
/// where the file already is that profile).
Profile load_profile(Entries& entries);

/// `LARP_CONTROLS`: `mnk` (kbm, kb, mouse, keyboard), `pad` (controller,
/// gamepad), anything else auto.
enum class Mode : u8 { Auto, Mnk, Pad };
[[nodiscard]] Mode parse_mode(std::string_view text);

/// The environment's part, each as the variable's text if set.
struct Env {
  std::optional<std::string> controls;          // LARP_CONTROLS
  std::optional<std::string> mouse_sens;        // LARP_MOUSE_SENS
  std::optional<std::string> mouse_invert_y;    // LARP_MOUSE_INVERT_Y
  std::optional<std::string> wheel_invert;      // LARP_WHEEL_SCROLL_INVERT
  std::optional<std::string> walk_key;          // LARP_WALK_KEY
  std::optional<std::string> keyboard_driving;  // LARP_KEYBOARD_DRIVING
};

/// A file (or none) and the environment, resolved.
struct Controls {
  Keys keys;
  Profile profile = Profile::Classic;
  /// Mouse and keyboard is on (`enabled`, `LARP_CONTROLS`).
  bool enabled = true;
  float sensitivity = 1.0f;
  bool invert_y = false;
  bool wheel_invert = false;
  bool keyboard_driving = false;
  /// What the file asks for that this build's engine does not do (see the
  /// header's note), by name.
  std::vector<std::string> not_applied;
};
[[nodiscard]] Controls resolve(Entries entries, const Env& env);

/// What `controls.ini` (or, without one, the defaults) gave this run, read at
/// the first call with the engine's bindings (mnk.h); nullptr where
/// `LARP_MNK_BINDINGS` names a `bindings.ini` instead. Implemented with the
/// engine (mnk_win.cpp).
[[nodiscard]] const Controls* active();

/// The engine's bindings of `c`: the buttons, the focus keys on both stick
/// clicks, the triggers with the left and right mouse buttons beside their
/// keys, the middle and side buttons where nothing claims them (RS, LB, RB),
/// the wheel on D-pad left and right, I/J/K/L on the right stick, and the
/// look's sensitivity.
[[nodiscard]] mnk::detail::Bindings to_bindings(const Controls& c);

/// The places a `controls.ini` is looked for, in order: `explicit_path`
/// (`LARP_CONTROLS_INI`), the folder above the executable's, its
/// `data\7952987A`, the executable's folder, the working folder, then the
/// folder of the title's settings file; each place once.
[[nodiscard]] std::vector<Path> candidates(const std::optional<Path>& explicit_path, const std::optional<Path>& exe,
                                           const std::optional<Path>& cwd, const Path& settings);

}  // namespace larp::hle::gameinput::controls
