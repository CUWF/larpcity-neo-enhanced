// Scripted gamepad input, `LARP_INPUT_SCRIPT=<path>`: timed steps that press
// host pad slot 0's buttons, sticks and triggers, for runs nobody plays
// (port of larp-hle modules/gameinput/script.rs). Slot 0 is then always
// connected: the script's state on top of the host pad there (buttons added,
// a stick or trigger the script sets taking its value), or the script's
// alone with none there. The steps run in the poll thread, so a reading is
// made per change of the merged state.
//
// One step a line, `#` starts a comment:
//
//   <when> <what>
//   <when>: <seconds>s since the process started | f<frame> (frames begun)
//   <what>: press <button> [<ms>]   down, held <ms> (150), up
//           down <button> | up <button>
//           stick <l|r> <x> <y>     -1 to 1, up positive; held until the
//                                   next; 0 0 hands it back to the host
//           trigger <l|r> <v>       0 to 1; 0 hands it back to the host
//
// Buttons: A, B, X, Y, MENU, VIEW, UP, DOWN, LEFT, RIGHT, LEFT_SHOULDER,
// RIGHT_SHOULDER, LEFT_STICK, RIGHT_STICK (any case). Each step happens
// once, at the first poll at or after its moment; steps due at the same poll
// happen in file order. A bad line refuses the whole script.
#pragma once

#include <array>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/hle/modules/gameinput.h"

namespace larp::hle::gameinput::script {

/// When a step happens: seconds since the process started, or a frame begun.
struct When {
  bool is_frame = false;
  Duration seconds{};
  u64 frame = 0;

  static constexpr When at_seconds(Duration d) noexcept { return When{false, d, 0}; }
  static constexpr When at_frame(u64 f) noexcept { return When{true, Duration{}, f}; }
  friend constexpr bool operator==(const When&, const When&) = default;
};

/// What a step does.
struct What {
  enum class Kind : u8 { Press, Down, Up, Stick, Trigger };
  Kind kind = Kind::Down;
  u32 button = 0;     // Press, Down, Up
  Duration held{};    // Press
  usize side = 0;     // Stick, Trigger: left (0) or right (1)
  float x = 0.0f;     // Stick; Trigger's value
  float y = 0.0f;     // Stick

  static constexpr What press(u32 b, Duration held) noexcept { return What{Kind::Press, b, held, 0, 0.0f, 0.0f}; }
  static constexpr What down(u32 b) noexcept { return What{Kind::Down, b, Duration{}, 0, 0.0f, 0.0f}; }
  static constexpr What up(u32 b) noexcept { return What{Kind::Up, b, Duration{}, 0, 0.0f, 0.0f}; }
  static constexpr What stick(usize s, float x, float y) noexcept {
    return What{Kind::Stick, 0, Duration{}, s, x, y};
  }
  static constexpr What trigger(usize s, float v) noexcept { return What{Kind::Trigger, 0, Duration{}, s, v, 0.0f}; }
  friend constexpr bool operator==(const What&, const What&) = default;
};

struct Step {
  When when;
  What what;
  friend constexpr bool operator==(const Step&, const Step&) = default;
};

/// A step as the log names it: "press A 150 ms", "stick l 0.5 -1", ...
[[nodiscard]] std::string to_string(const What& what);

/// The first bad line (from 1) and what is wrong.
struct ParseError {
  usize line = 0;
  std::string what;
};

/// The steps of a script, or the first bad line and what is wrong.
[[nodiscard]] std::expected<std::vector<Step>, ParseError> parse(std::string_view text);

/// The script's pad on host slot 0.
struct Script {
  Instant started{};
  /// Steps still to happen, in file order.
  std::vector<Step> pending;
  u32 buttons = 0;
  /// A press's release: when, and the button.
  std::vector<std::pair<Instant, u32>> releases;
  std::array<std::optional<std::pair<float, float>>, 2> sticks{};
  std::array<std::optional<float>, 2> triggers{};

  /// Brings the script up to `now` (`frame`: frames begun): releases first,
  /// so a press made in this poll is seen down by at least one reading.
  void advance(Instant now, u64 frame);
  /// The host pad with the script's state on top.
  [[nodiscard]] PadState over(PadState pad) const noexcept;
};

/// The host's input, with the script `LARP_INPUT_SCRIPT` names played on
/// slot 0; the host's alone when it is unset, unreadable or has a bad line.
[[nodiscard]] std::unique_ptr<Source> wrap(std::unique_ptr<Source> host);

}  // namespace larp::hle::gameinput::script
