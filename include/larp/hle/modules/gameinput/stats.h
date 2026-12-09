// Counts of input's way through the layer, two debug lines per report
// (gpu_hooks' on_every_report): the title's reading calls per device and
// frame, what the gamepad readings it got were (age, how far behind the
// newest), the poll thread's interval and its host calls, the title's rumble
// calls, and the time from a change of pad state, as the poll thread reads
// it, to the title's first read of it and to the presents after (port of
// larp-hle modules/gameinput/stats.rs; declarations, implemented in
// src/hle/modules/gameinput/stats.cpp).
//
// The title reads each pad device's current reading once per input update
// and walks no pad history, so a pad reading's age is the time since the pad
// last changed: it measures staleness only while the pad moves. The time
// since the poll thread last finished (`since poll`) is how old the host
// state behind any current reading is.
//
// Nothing is counted while the log's level cap is below debug.
//
// It reads gameinput's HOST_PACKETS, HOST_PACKET_STEPS and HOST_PAD_USED,
// now(), and gpu_hooks' frame_current().
#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "larp/core/base.h"
#include "larp/hle/modules/gameinput.h"

namespace larp::hle::gameinput::stats {

/// The reading functions the title may call, by the table's order.
enum class Call : u8 { Current = 0, Next = 1, Previous = 2, Temporal = 3 };

/// A reading call of the title's on `device` (nullopt: none named).
void call(Call call, std::optional<usize> device);
/// What a reading call answered instead of a reading: not found, or
/// (`too_old`) reference too old.
void failed(std::optional<usize> device, bool too_old);
/// A GetCurrentTimestamp call.
void timestamp();
/// A gamepad reading handed out: its device, sequence and timestamp, the
/// device's newest sequence, and whether it was the current reading.
void pad_reading(usize device, u64 sequence, u64 timestamp, u64 newest, bool current);

/// The poll thread begins a poll.
void poll_begins();
/// The poll thread waited `wait` for the host lock and the keyboard's query
/// took `keys`.
void poll_host(Duration wait, Duration keys);
/// The poll thread has read the host and recorded what changed.
void polled();
/// One XInputGetState: how long, and whether the slot had a pad.
void get_state(Duration took, bool connected);
/// One XInputSetState.
void set_state(Duration took);
/// The title's rumble call took `wait` (it leaves the levels for the rumble
/// thread).
void rumble(Duration wait);

/// Records a host pad slot's packet-number change and step rise.
void host_packet(usize slot, u32 steps);
/// The poll thread made a gamepad reading: the pad's state changed. An
/// active state (`at`: gameinput::now()) is matched against the other pad
/// devices' recent ones (two devices of one controller, one late).
void changed(usize device, u64 sequence, u64 at, const PadState& state);

/// After each present (gpu_hooks' on_present).
void presented();
/// The report's lines (gpu_hooks' on_every_report).
void report();

namespace detail {

/// Values (microseconds or counts) since the last report. At most 1 << 14
/// are kept per measure and report (the rest are only counted).
struct Samples {
  std::vector<u32> values;
  u64 count = 0;
  u64 worst = 0;

  void add(u64 value);
  void add_duration(Duration d);

  struct Taken {
    u64 count, median, worst;
  };
  /// Count, median and worst, and empties it.
  Taken take();
  /// "median/worst ms" of microsecond samples (one decimal each), or "-"
  /// with none.
  std::string ms();
  /// "median/worst" of plain counts, or "-" with none.
  std::string plain();
};

/// A state worth matching across devices: not at rest (a button held or a
/// stick or trigger past a quarter).
[[nodiscard]] bool active(const PadState& p) noexcept;
/// The same state, to a few hundredths (0.03) on each axis.
[[nodiscard]] bool same(const PadState& a, const PadState& b) noexcept;

/// The report's first line ("host pads since the last line: ..."); takes
/// (zeroes) HOST_PACKETS and HOST_PACKET_STEPS.
[[nodiscard]] std::string host_line();
/// The report's second line ("input over N frames: ..."); empties every
/// count and measure it names.
[[nodiscard]] std::string input_line();

/// Nothing is counted and no line is made unless the log takes debug lines
/// (release: `tracing::enabled!(DEBUG)`). A test sets it instead: on, off,
/// or none for the log's level again.
void collect(std::optional<bool> on) noexcept;

}  // namespace detail

}  // namespace larp::hle::gameinput::stats
