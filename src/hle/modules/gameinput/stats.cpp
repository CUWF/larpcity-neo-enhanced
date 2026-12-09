// Counts of input's way through the layer, two debug lines per report (port
// of larp-hle modules/gameinput/stats.rs; see the header).
//
// The log keeps at most 96 bytes of a text argument and six arguments a
// record, so each line goes out as consecutive records of the site "input
// report", its text in order in their `text` arguments. Unlike the Rust
// (whose measures were only emptied when the debug level was on), every
// measure is emptied at every report.
#include "larp/hle/modules/gameinput/stats.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/core/log.h"
#include "larp/core/platform.h"
#include "larp/hle/gpu_hooks.h"
#include "larp/hle/modules/gameinput.h"

namespace larp::hle::gameinput::stats {

namespace {

using detail::Samples;

/// Samples kept per measure and report (the rest are only counted).
constexpr usize CAP = usize{1} << 14;
/// Changes followed to their pickup and presents, per device not yet read by
/// the title (a device the title does not read must not push out another's).
constexpr usize UNREAD = 128;
/// States kept per pad device for matching another pad's (`trails`).
constexpr usize KEPT = 128;
/// How far back another pad's state is matched (microseconds).
constexpr u64 TRAIL_WINDOW_US = 10'000'000;
/// Pad devices: host slots and the keyboard's stand-in.
constexpr usize PAD_DEVICES = PADS + 1;

constexpr usize CALLS = 4;
constexpr std::array<std::string_view, CALLS> CALL_NAMES = {"current", "next", "previous", "temporal"};

constexpr u64 sat_sub(u64 a, u64 b) noexcept { return a > b ? a - b : 0; }

/// One device's calls (slot DEVICES: calls naming no device).
struct Calls {
  std::array<u64, CALLS> total{};
  /// The frame the counts below are for.
  u64 frame = 0;
  std::array<u32, CALLS> in_frame{};
  /// The most in one frame.
  std::array<u32, CALLS> most{};
  /// Answers other than a reading: not found, reference too old.
  u64 not_found = 0;
  u64 too_old = 0;

  void count(Call call, u64 frame_now) {
    if (frame_now != frame) {
      frame = frame_now;
      in_frame = {};
    }
    const usize i = static_cast<usize>(call);
    total[i] += 1;
    in_frame[i] += 1;
    most[i] = std::max(most[i], in_frame[i]);
  }
};

/// When the title first read a change (or a newer reading): time, frame, and
/// the presents since.
struct Picked {
  u64 at;
  u64 frame;
  u32 presents;
};

/// A change of a pad's state the poll thread read, followed to the title's
/// first read of it (or of a newer one) and to the presents after.
struct Change {
  usize device;
  u64 sequence;
  u64 at;
  u64 frame;
  /// Presents since the change.
  u32 presents;
  std::optional<Picked> picked;
};

struct Stats {
  std::array<Calls, DEVICES + 1> calls{};
  u64 timestamps = 0;
  /// Gamepad readings handed out: now minus their timestamp, and how many
  /// readings the device has had since.
  Samples age;
  Samples behind;
  /// At each current gamepad reading handed out: time since the poll thread
  /// last finished.
  Samples since_poll;
  std::vector<u32> threads;
  /// The poll thread: start to start; its wait for the host lock; the
  /// keyboard's query; XInputGetState on a connected slot, and on an empty
  /// one.
  Samples interval;
  Samples poll_wait;
  Samples keys;
  Samples get_state;
  Samples get_state_empty;
  /// Rumble: XInputSetState, and the title's wait for the host lock.
  Samples set_state;
  Samples rumble_wait;
  u64 rumbles = 0;
  /// Changes: to the title's first read (time, frames begun), to the next
  /// present (time, frames begun), from the first read to the first and
  /// second present after it.
  std::deque<Change> followed;
  Samples to_pickup;
  Samples to_pickup_frames;
  Samples to_present;
  Samples to_present_frames;
  Samples pickup_to_first;
  Samples pickup_to_second;
  /// Pad readings made per pad device, and those no longer followed because
  /// UNREAD newer ones of the device were not read yet; each one's recent
  /// active states and when; for each ordered pair, how long after one pad
  /// had a state the other reached the same: two devices of one controller,
  /// one late.
  std::array<u64, PAD_DEVICES> made{};
  std::array<u64, PAD_DEVICES> dropped{};
  std::array<std::deque<std::pair<PadState, u64>>, PAD_DEVICES> recent;
  std::array<std::array<Samples, PAD_DEVICES>, PAD_DEVICES> trails;
  u64 last_poll_start = 0;
  u64 last_frame = 0;
};

std::mutex g_mutex;
/// What a test set in place of the log's level: 0 none, 1 off, 2 on.
std::atomic<u8> g_collect{0};

/// Whether debug logging is enabled, so input statistics will ever be
/// reported.
bool collecting() noexcept {
  const u8 set = g_collect.load(std::memory_order_relaxed);
  return set != 0 ? set == 2 : log_cap() >= Level::Debug;
}
/// When the poll thread last finished reading the host, by `now`.
std::atomic<u64> g_polled{0};

Stats& state() {
  static Stats s;
  return s;
}

u64 frame_now() noexcept { return ::larp::hle::frame_current(); }

usize device_slot(std::optional<usize> device) noexcept { return std::min(device.value_or(DEVICES), DEVICES); }

std::array<float, 6> axes_of(const PadState& p) noexcept {
  return {p.left_trigger, p.right_trigger, p.left_x, p.left_y, p.right_x, p.right_y};
}

/// "[a, b, c, d]", as the Rust prints a list.
std::string list(const std::array<u64, PADS>& values) {
  std::string out = "[";
  for (usize i = 0; i < values.size(); ++i) {
    if (i != 0) out += ", ";
    out += std::format("{}", values[i]);
  }
  out += "]";
  return out;
}

/// A line of any length as debug records (see the top of the file).
void debug_line(std::string_view text) {
  static LogSite site{"gameinput", "input report", Level::Debug, 20, 0};
  while (!text.empty()) {
    std::array<LogArg, kMaxArgs> args{};
    usize n = 0;
    for (; n < kMaxArgs && !text.empty(); ++n) {
      const usize take = std::min(kMaxText, text.size());
      args[n] = log_arg("text", text.substr(0, take));
      text.remove_prefix(take);
    }
    if (!log_pass(site)) return;
    log_emit(site, std::span<const LogArg>(args.data(), n));
  }
}

}  // namespace

namespace detail {

void Samples::add(u64 value) {
  count += 1;
  worst = std::max(worst, value);
  if (values.size() < CAP) values.push_back(static_cast<u32>(std::min<u64>(value, 0xFFFF'FFFFull)));
}

void Samples::add_duration(Duration d) {
  const auto us = std::chrono::duration_cast<std::chrono::microseconds>(d).count();
  add(us > 0 ? static_cast<u64>(us) : 0);
}

Samples::Taken Samples::take() {
  std::vector<u32> taken = std::move(values);
  values.clear();
  u64 median = 0;
  if (!taken.empty()) {
    const auto mid = taken.begin() + static_cast<std::ptrdiff_t>(taken.size() / 2);
    std::nth_element(taken.begin(), mid, taken.end());
    median = *mid;
  }
  const Taken out{count, median, worst};
  count = 0;
  worst = 0;
  return out;
}

std::string Samples::ms() {
  const Taken t = take();
  if (t.count == 0) return "-";
  return std::format("{:.1f}/{:.1f}", static_cast<double>(t.median) / 1e3, static_cast<double>(t.worst) / 1e3);
}

std::string Samples::plain() {
  const Taken t = take();
  if (t.count == 0) return "-";
  return std::format("{}/{}", t.median, t.worst);
}

bool active(const PadState& p) noexcept {
  if (p.buttons != 0) return true;
  for (const float v : axes_of(p)) {
    if ((v < 0.0f ? -v : v) > 0.25f) return true;
  }
  return false;
}

bool same(const PadState& a, const PadState& b) noexcept {
  if (a.buttons != b.buttons) return false;
  const auto x = axes_of(a);
  const auto y = axes_of(b);
  for (usize i = 0; i < x.size(); ++i) {
    const float d = x[i] - y[i];
    if (!((d < 0.0f ? -d : d) < 0.03f)) return false;
  }
  return true;
}

std::string host_line() {
  std::array<u64, PADS> packets{};
  std::array<u64, PADS> steps{};
  for (usize i = 0; i < PADS; ++i) packets[i] = HOST_PACKETS[i].exchange(0, std::memory_order_relaxed);
  for (usize i = 0; i < PADS; ++i) steps[i] = HOST_PACKET_STEPS[i].exchange(0, std::memory_order_relaxed);
  return std::format(
      "host pads since the last line: packet number changes per slot {}, its rise per slot {} "
      "(a rise above the changes: several changes of the host's state between two polls); a host pad used since "
      "the start: {}",
      list(packets), list(steps), HOST_PAD_USED.load(std::memory_order_relaxed));
}

std::string input_line() {
  const u64 frame = frame_now();
  const std::lock_guard lock(g_mutex);
  Stats& s = state();
  const u64 frames = std::max<u64>(sat_sub(frame, s.last_frame), 1);
  s.last_frame = frame;

  std::string devices;
  for (usize i = 0; i < s.calls.size(); ++i) {
    Calls& c = s.calls[i];
    const bool none = std::all_of(c.total.begin(), c.total.end(), [](u64 n) { return n == 0; });
    if (none && c.not_found == 0 && c.too_old == 0) continue;
    const std::string name = i == DEVICES ? std::string("none named") : std::format("device {}", i);
    std::string per;
    for (usize k = 0; k < CALLS; ++k) {
      if (c.total[k] == 0) continue;
      if (!per.empty()) per += ", ";
      per += std::format("{} {:.2f}/frame (most {})", CALL_NAMES[k],
                         static_cast<double>(c.total[k]) / static_cast<double>(frames), c.most[k]);
    }
    devices += std::format("; {}: {}, not found {}, reference too old {}", name, per, c.not_found, c.too_old);
    const u64 kept = c.frame;
    c = Calls{};
    c.frame = kept;
  }

  const usize threads = s.threads.size();
  s.threads.clear();

  std::string made;
  for (usize i = 0; i < PAD_DEVICES; ++i) {
    const u64 n = std::exchange(s.made[i], 0);
    const u64 dropped = std::exchange(s.dropped[i], 0);
    if (n == 0 && dropped == 0) continue;
    const auto unread = std::count_if(s.followed.begin(), s.followed.end(),
                                      [i](const Change& c) { return c.device == i && !c.picked; });
    if (!made.empty()) made += ", ";
    made += std::format("device {} {} ({} not read by the title yet, {} no longer followed)", i, n, unread, dropped);
  }

  std::string trails;
  for (usize late = 0; late < PAD_DEVICES; ++late) {
    for (usize early = 0; early < PAD_DEVICES; ++early) {
      Samples& t = s.trails[late][early];
      const u64 n = t.count;
      if (n == 0) continue;
      if (!trails.empty()) trails += ", ";
      trails += std::format("device {} after device {} {} ms ({})", late, early, t.ms(), n);
    }
  }

  const u64 empty_calls = s.get_state_empty.count;
  const u64 timestamps = std::exchange(s.timestamps, 0);
  const std::string age = s.age.ms();
  const std::string behind = s.behind.plain();
  const std::string since_poll = s.since_poll.ms();
  const std::string interval = s.interval.ms();
  const std::string poll_wait = s.poll_wait.ms();
  const std::string keys = s.keys.ms();
  const std::string get_state_ms = s.get_state.ms();
  const std::string get_state_empty = s.get_state_empty.ms();
  const double rumbles = static_cast<double>(std::exchange(s.rumbles, 0)) / static_cast<double>(frames);
  const std::string set_state_ms = s.set_state.ms();
  const std::string rumble_wait = s.rumble_wait.ms();
  const std::string to_pickup = s.to_pickup.ms();
  const std::string to_pickup_frames = s.to_pickup_frames.plain();
  const std::string to_present = s.to_present.ms();
  const std::string to_present_frames = s.to_present_frames.plain();
  const std::string pickup_to_first = s.pickup_to_first.ms();
  const std::string pickup_to_second = s.pickup_to_second.ms();

  return std::format(
      "input over {} frames: reading calls{}{}; GetCurrentTimestamp {}; gamepad readings "
      "handed out: age {} ms, readings behind the newest {}, since the poll thread last read the host {} ms "
      "(median/worst; current readings from {} threads); poll thread: interval {} ms, its wait for "
      "the host lock {} ms, keyboard query {} ms, XInputGetState {} ms on a pad, {} on an empty slot on a thread "
      "of its own ({} calls); "
      "rumble: {:.2f} calls/frame, XInputSetState {} ms on the rumble thread, the call itself {} ms; pad changes "
      "by device: "
      "{}; the same active state reached by another pad later: {}; from a change: to the title's first "
      "read {} ms ({} frames "
      "begun), to the next present {} ms ({} frames begun), the first read to the first present after it {} ms, "
      "to the second {} ms",
      frames, devices, devices.empty() ? std::string_view(": none") : std::string_view(""), timestamps, age, behind,
      since_poll, threads, interval, poll_wait, keys, get_state_ms, get_state_empty, empty_calls, rumbles,
      set_state_ms, rumble_wait, made.empty() ? std::string_view("none") : std::string_view(made),
      trails.empty() ? std::string_view("none") : std::string_view(trails), to_pickup, to_pickup_frames, to_present,
      to_present_frames, pickup_to_first, pickup_to_second);
}

void collect(std::optional<bool> on) noexcept {
  g_collect.store(on ? (*on ? u8{2} : u8{1}) : u8{0}, std::memory_order_relaxed);
}

}  // namespace detail

void host_packet(usize slot, u32 steps) {
  if (!collecting() || slot >= PADS) return;
  HOST_PACKETS[slot].fetch_add(1, std::memory_order_relaxed);
  HOST_PACKET_STEPS[slot].fetch_add(steps, std::memory_order_relaxed);
}

void call(Call which, std::optional<usize> device) {
  if (!collecting()) return;
  const u64 frame = frame_now();
  const std::lock_guard lock(g_mutex);
  state().calls[device_slot(device)].count(which, frame);
}

void failed(std::optional<usize> device, bool too_old) {
  if (!collecting()) return;
  const std::lock_guard lock(g_mutex);
  Calls& c = state().calls[device_slot(device)];
  if (too_old) {
    c.too_old += 1;
  } else {
    c.not_found += 1;
  }
}

void timestamp() {
  if (!collecting()) return;
  const std::lock_guard lock(g_mutex);
  state().timestamps += 1;
}

void pad_reading(usize device, u64 sequence, u64 timestamp_us, u64 newest, bool current) {
  if (!collecting()) return;
  const u64 at = now();
  const u64 frame = frame_now();
  const u32 me = thread::current_id();
  const std::lock_guard lock(g_mutex);
  Stats& s = state();
  s.age.add(sat_sub(at, timestamp_us));
  s.behind.add(sat_sub(newest, sequence));
  if (!current) return;
  s.since_poll.add(sat_sub(at, g_polled.load(std::memory_order_relaxed)));
  if (s.threads.size() < 16 && std::find(s.threads.begin(), s.threads.end(), me) == s.threads.end()) {
    s.threads.push_back(me);
  }
  for (Change& c : s.followed) {
    if (c.device == device && c.sequence <= sequence && !c.picked) {
      c.picked = Picked{at, frame, 0};
      s.to_pickup.add(sat_sub(at, c.at));
      s.to_pickup_frames.add(sat_sub(frame, c.frame));
    }
  }
}

void poll_begins() {
  if (!collecting()) return;
  const u64 at = now();
  const std::lock_guard lock(g_mutex);
  Stats& s = state();
  if (s.last_poll_start != 0) s.interval.add(sat_sub(at, s.last_poll_start));
  s.last_poll_start = at;
}

void poll_host(Duration wait, Duration keys) {
  if (!collecting()) return;
  const std::lock_guard lock(g_mutex);
  Stats& s = state();
  s.poll_wait.add_duration(wait);
  s.keys.add_duration(keys);
}

void polled() {
  if (!collecting()) return;
  g_polled.store(now(), std::memory_order_relaxed);
}

void get_state(Duration took, bool connected) {
  if (!collecting()) return;
  const std::lock_guard lock(g_mutex);
  Stats& s = state();
  if (connected) {
    s.get_state.add_duration(took);
  } else {
    s.get_state_empty.add_duration(took);
  }
}

void set_state(Duration took) {
  if (!collecting()) return;
  const std::lock_guard lock(g_mutex);
  state().set_state.add_duration(took);
}

void rumble(Duration wait) {
  if (!collecting()) return;
  const std::lock_guard lock(g_mutex);
  Stats& s = state();
  s.rumbles += 1;
  s.rumble_wait.add_duration(wait);
}

void changed(usize device, u64 sequence, u64 at, const PadState& pad) {
  if (!collecting()) return;
  if (device >= PAD_DEVICES) return;
  const u64 frame = frame_now();
  const std::lock_guard lock(g_mutex);
  Stats& s = state();
  s.made[device] += 1;
  if (detail::active(pad)) {
    for (usize other = 0; other < PAD_DEVICES; ++other) {
      if (other == device) continue;
      const auto& recent = s.recent[other];
      for (auto it = recent.rbegin(); it != recent.rend(); ++it) {
        if (sat_sub(at, it->second) > TRAIL_WINDOW_US) break;
        if (detail::same(it->first, pad)) {
          s.trails[device][other].add(sat_sub(at, it->second));
          break;
        }
      }
    }
    auto& recent = s.recent[device];
    if (recent.size() == KEPT) recent.pop_front();
    recent.emplace_back(pad, at);
  }
  usize unread = 0;
  std::optional<u64> oldest;
  for (const Change& c : s.followed) {
    if (c.device == device && !c.picked) {
      if (!oldest) oldest = c.sequence;
      ++unread;
    }
  }
  if (unread >= UNREAD && oldest) {
    const u64 gone = *oldest;
    std::erase_if(s.followed, [device, gone](const Change& c) { return c.device == device && c.sequence == gone; });
    s.dropped[device] += 1;
  }
  s.followed.push_back(Change{device, sequence, at, frame, 0, std::nullopt});
}

void presented() {
  if (!collecting()) return;
  const u64 at = now();
  const u64 frame = frame_now();
  const std::lock_guard lock(g_mutex);
  Stats& s = state();
  for (Change& c : s.followed) {
    c.presents += 1;
    if (c.presents == 1) {
      s.to_present.add(sat_sub(at, c.at));
      s.to_present_frames.add(sat_sub(frame, c.frame));
    }
    if (c.picked) {
      c.picked->presents += 1;
      if (c.picked->presents == 1) {
        s.pickup_to_first.add(sat_sub(at, c.picked->at));
      } else if (c.picked->presents == 2) {
        s.pickup_to_second.add(sat_sub(at, c.picked->at));
      }
    }
  }
  // Done with: read, and its second present after.
  std::erase_if(s.followed, [](const Change& c) { return c.picked && c.picked->presents >= 2; });
}

void report() {
  if (!collecting()) return;
  debug_line(detail::host_line());
  debug_line(detail::input_line());
}

}  // namespace larp::hle::gameinput::stats
