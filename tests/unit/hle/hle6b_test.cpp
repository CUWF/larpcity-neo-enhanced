#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "larp/core/base.h"
#include "larp/hle/modules/gameinput.h"
#include "larp/hle/modules/gameinput/stats.h"

namespace {

using namespace larp;
namespace gi = larp::hle::gameinput;
namespace st = larp::hle::gameinput::stats;

bool close_to(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
bool has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }
bool ends(const std::string& text, std::string_view part) {
  return text.size() >= part.size() && text.compare(text.size() - part.size(), part.size(), part) == 0;
}
}  // namespace

// ---- stats ----

TEST(stats_samples_median_and_text) {
  st::detail::Samples s;
  CHECK(s.ms() == "-");
  CHECK(s.plain() == "-");
  s.add(1000);
  s.add(3000);
  s.add(2000);
  const auto t = s.take();
  CHECK(t.count == 3);
  CHECK(t.median == 2000);
  CHECK(t.worst == 3000);
  CHECK(s.count == 0 && s.worst == 0 && s.values.empty());
  s.add(2000);
  s.add(3000);
  CHECK(s.ms() == "3.0/3.0");
  s.add(1500);
  CHECK(s.ms() == "1.5/1.5");
  s.add(2);
  s.add(5);
  s.add(1);
  CHECK(s.plain() == "2/5");
  s.add_duration(std::chrono::milliseconds(5));
  s.add_duration(std::chrono::nanoseconds(-10));
  const auto d = s.take();
  CHECK(d.count == 2);
  CHECK(d.worst == 5000);
}

TEST(stats_samples_keep_a_cap) {
  st::detail::Samples s;
  for (u64 i = 0; i < (u64{1} << 14) + 10; ++i) s.add(i);
  CHECK(s.values.size() == (usize{1} << 14));
  CHECK(s.count == (u64{1} << 14) + 10);
  s.add(u64{1} << 40);
  CHECK(s.worst == (u64{1} << 40));
}

TEST(stats_active_and_same) {
  gi::PadState rest{};
  CHECK(!st::detail::active(rest));
  gi::PadState a{};
  a.buttons = gi::A;
  CHECK(st::detail::active(a));
  gi::PadState stick{};
  stick.left_x = -0.3f;
  CHECK(st::detail::active(stick));
  stick.left_x = 0.25f;
  CHECK(!st::detail::active(stick));
  gi::PadState x{};
  x.right_y = 0.50f;
  gi::PadState y{};
  y.right_y = 0.52f;
  CHECK(st::detail::same(x, y));
  y.right_y = 0.54f;
  CHECK(!st::detail::same(x, y));
  y = x;
  y.buttons = gi::B;
  CHECK(!st::detail::same(x, y));
}

// The log's level is Info in the tests: the counting is switched on for each.
struct Collecting {
  Collecting() { st::detail::collect(true); }
  ~Collecting() { st::detail::collect(std::nullopt); }
};

TEST(stats_host_line_text) {
  (void)st::detail::host_line();
  gi::HOST_PACKETS[1].store(3);
  gi::HOST_PACKET_STEPS[1].store(5);
  const std::string line = st::detail::host_line();
  CHECK(has(line, "host pads since the last line: packet number changes per slot [0, 3, 0, 0], its rise per slot "
                  "[0, 5, 0, 0] (a rise above the changes: several changes of the host's state between two polls); "
                  "a host pad used since the start: "));
  CHECK(ends(line, "true") || ends(line, "false"));
  CHECK(gi::HOST_PACKETS[1].load() == 0);
  CHECK(gi::HOST_PACKET_STEPS[1].load() == 0);
}

TEST(stats_input_line_counts) {
  const Collecting on;
  (void)st::detail::input_line();
  const std::string empty = st::detail::input_line();
  CHECK(has(empty, "input over 1 frames: reading calls: none; GetCurrentTimestamp 0; gamepad readings handed out: "
                   "age - ms, readings behind the newest -, since the poll thread last read the host - ms "
                   "(median/worst; current readings from 0 threads); poll thread: interval - ms"));
  CHECK(has(empty, "XInputGetState - ms on a pad, - on an empty slot on a thread of its own (0 calls); rumble: 0.00 "
                   "calls/frame, XInputSetState - ms on the rumble thread, the call itself - ms; pad changes by "
                   "device: none; the same active state reached by another pad later: none; from a change: "
                   "to the title's first read - ms (- frames begun), to the next present - ms (- frames begun), "
                   "the first read to the first present after it - ms, to the second - ms"));
  CHECK(ends(empty, "to the second - ms"));

  st::call(st::Call::Current, usize{0});
  st::call(st::Call::Current, usize{0});
  st::call(st::Call::Next, std::nullopt);
  st::failed(usize{0}, false);
  st::failed(std::nullopt, true);
  st::timestamp();
  st::timestamp();
  st::timestamp();
  st::rumble(std::chrono::milliseconds(5));
  st::get_state(std::chrono::microseconds(1500), true);
  st::get_state(std::chrono::microseconds(200), false);
  st::set_state(std::chrono::microseconds(2500));
  st::poll_host(std::chrono::microseconds(100), std::chrono::microseconds(300));
  const std::string line = st::detail::input_line();
  CHECK(has(line, "reading calls; device 0: current 2.00/frame (most 2), not found 1, reference too old 0; none "
                  "named: next 1.00/frame (most 1), not found 0, reference too old 1; GetCurrentTimestamp 3;"));
  CHECK(has(line, "its wait for the host lock 0.1/0.1 ms, keyboard query 0.3/0.3 ms, XInputGetState 1.5/1.5 ms on a "
                  "pad, 0.2/0.2 on an empty slot on a thread of its own (1 calls); rumble: 1.00 calls/frame, "
                  "XInputSetState 2.5/2.5 ms on the rumble thread, the call itself 5.0/5.0 ms;"));
  const std::string after = st::detail::input_line();
  CHECK(has(after, "reading calls: none; GetCurrentTimestamp 0;"));
}

TEST(stats_changes_followed) {
  const Collecting on;
  (void)st::detail::input_line();
  const u64 at = gi::now();
  gi::PadState idle{};
  st::changed(0, 1, at, idle);
  st::changed(7, 1, at, idle);  // not a pad device: not counted
  std::string line = st::detail::input_line();
  CHECK(has(line, "pad changes by device: device 0 1 (1 not read by the title yet, 0 no longer followed);"));
  st::pad_reading(0, 1, at, 1, true);
  st::presented();
  st::presented();
  st::changed(0, 2, gi::now(), idle);
  st::pad_reading(0, 2, gi::now(), 2, true);
  line = st::detail::input_line();
  CHECK(has(line, "pad changes by device: device 0 1 (0 not read by the title yet, 0 no longer followed);"));
  CHECK(has(line, "current readings from 1 threads"));
  CHECK(!has(line, "to the title's first read - ms"));
  CHECK(!has(line, "the first read to the first present after it - ms"));
  st::presented();
  st::presented();
  line = st::detail::input_line();
  CHECK(has(line, "pad changes by device: none;"));
}

TEST(stats_trails_between_pad_devices) {
  const Collecting on;
  (void)st::detail::input_line();
  gi::PadState held{};
  held.buttons = gi::X | gi::UP;
  held.left_x = 0.5f;
  const u64 t0 = 50'000'000;
  st::changed(2, 1, t0, held);
  gi::PadState late = held;
  late.left_x = 0.51f;
  st::changed(4, 1, t0 + 2500, late);  // the keyboard's stand-in is a pad device too
  st::changed(3, 1, t0 + 3000, gi::PadState{});  // at rest: not matched
  const std::string line = st::detail::input_line();
  CHECK(has(line, "the same active state reached by another pad later: device 4 after device 2 2.5/2.5 ms (1);"));
  CHECK(has(st::detail::input_line(), "by another pad later: none;"));
}

// stats.rs `info_level_skips_stats_collection_and_report_without_panicking`.
TEST(stats_nothing_is_counted_below_debug) {
  {
    const Collecting on;
    (void)st::detail::host_line();
    (void)st::detail::input_line();
    st::presented();
    st::presented();
    (void)st::detail::input_line();
  }
  st::detail::collect(false);
  gi::PadState active{};
  active.buttons = 1;
  st::host_packet(0, 3);
  st::poll_begins();
  st::poll_begins();
  st::poll_host(std::chrono::milliseconds(1), std::chrono::milliseconds(2));
  st::polled();
  st::get_state(std::chrono::milliseconds(3), true);
  st::get_state(std::chrono::milliseconds(4), false);
  st::set_state(std::chrono::milliseconds(5));
  st::rumble(std::chrono::milliseconds(6));
  st::call(st::Call::Current, usize{0});
  st::failed(usize{0}, false);
  st::failed(usize{0}, true);
  st::timestamp();
  st::changed(0, 900, 100, active);
  st::pad_reading(0, 900, 50, 900, true);
  st::presented();
  st::report();
  CHECK(gi::HOST_PACKETS[0].load() == 0 && gi::HOST_PACKET_STEPS[0].load() == 0);
  const std::string line = st::detail::input_line();
  CHECK(has(line, "reading calls: none; GetCurrentTimestamp 0; gamepad readings handed out: age - ms"));
  CHECK(has(line, "poll thread: interval - ms, its wait for the host lock - ms, keyboard query - ms, "
                  "XInputGetState - ms on a pad, - on an empty slot on a thread of its own (0 calls); rumble: 0.00"));
  CHECK(has(line, "pad changes by device: none; the same active state reached by another pad later: none; from a "
                  "change: to the title's first read - ms"));

  // stats.rs `debug_level_collects_stats_and_emits_report_lines`.
  st::detail::collect(true);
  st::host_packet(0, 3);
  st::host_packet(0, 0);
  st::host_packet(9, 1);  // no such slot
  CHECK(has(st::detail::host_line(), "packet number changes per slot [2, 0, 0, 0], its rise per slot [3, 0, 0, 0]"));
  st::call(st::Call::Current, usize{0});
  st::failed(usize{0}, false);
  st::timestamp();
  const u64 change_at = gi::now() > 1000 ? gi::now() - 1000 : 0;
  st::changed(0, 1, change_at, active);
  st::pad_reading(0, 1, change_at, 1, true);
  st::presented();
  st::presented();
  const std::string counted = st::detail::input_line();
  CHECK(has(counted, "device 0: current 1.00/frame (most 1), not found 1, reference too old 0"));
  CHECK(has(counted, "GetCurrentTimestamp 1;"));
  CHECK(has(counted, "pad changes by device: device 0 1 (0 not read by the title yet, 0 no longer followed);"));
  CHECK(!has(counted, "to the title's first read - ms"));
  st::detail::collect(std::nullopt);
}
