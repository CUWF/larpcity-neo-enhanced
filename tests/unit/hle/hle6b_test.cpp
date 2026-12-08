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
#include "larp/hle/modules/gameinput/menumouse.h"
#include "larp/hle/modules/gameinput/mnk.h"
#include "larp/hle/modules/gameinput/stats.h"
#include "larp/hle/mouselook.h"

namespace {

using namespace larp;
namespace gi = larp::hle::gameinput;
namespace st = larp::hle::gameinput::stats;
namespace mnk = larp::hle::gameinput::mnk;
namespace mm = larp::hle::gameinput::menumouse;
namespace ml = larp::hle::mouselook;

// Window messages, by number (no <windows.h> here).
constexpr u32 kMouseMove = 0x0200;
constexpr u32 kLDown = 0x0201;
constexpr u32 kLUp = 0x0202;
constexpr u32 kRDown = 0x0204;
constexpr u32 kRUp = 0x0205;
constexpr u32 kMDown = 0x0207;
constexpr u32 kMUp = 0x0208;
constexpr u32 kWheel = 0x020A;
constexpr u32 kXDown = 0x020B;
constexpr u32 kXUp = 0x020C;
constexpr u32 kKeyDown = 0x0100;

bool close_to(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }
bool has(const std::string& text, std::string_view part) { return text.find(part) != std::string::npos; }
bool ends(const std::string& text, std::string_view part) {
  return text.size() >= part.size() && text.compare(text.size() - part.size(), part.size(), part) == 0;
}
iptr at_lparam(i32 x, i32 y) { return static_cast<iptr>((static_cast<u32>(y) << 16) | (static_cast<u32>(x) & 0xffff)); }
uptr wheel_wparam(i32 delta) { return static_cast<uptr>(static_cast<u16>(static_cast<i16>(delta))) << 16; }
gi::KeyState key_state(u8 vk) {
  gi::KeyState k{};
  k.virtual_key = vk;
  return k;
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
  (void)st::detail::input_line();
  const std::string empty = st::detail::input_line();
  CHECK(has(empty, "input over 1 frames: reading calls: none; GetCurrentTimestamp 0; gamepad readings handed out: "
                   "age - ms, readings behind the newest -, since the poll thread last read the host - ms "
                   "(median/worst; current readings from 0 threads); poll thread: interval - ms"));
  CHECK(has(empty, "XInputGetState - ms on a pad, - on an empty slot on a thread of its own (0 calls); rumble: 0.00 "
                   "calls/frame, XInputSetState - ms on the rumble thread, the call itself - ms; pad changes by "
                   "device: none; the same active state reached by another host slot later: none; from a change: "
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
  (void)st::detail::input_line();
  const u64 at = gi::now();
  st::changed(0, 1, at);
  st::changed(7, 1, at);  // not a pad device of the title's: not counted
  std::string line = st::detail::input_line();
  CHECK(has(line, "pad changes by device: device 0 1 (1 not read by the title yet, 0 no longer followed);"));
  st::pad_reading(0, 1, at, 1, true);
  st::presented();
  st::presented();
  st::changed(0, 2, gi::now());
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

TEST(stats_trails_between_host_slots) {
  (void)st::detail::input_line();
  gi::PadState held{};
  held.buttons = gi::X | gi::UP;
  held.left_x = 0.5f;
  std::array<std::optional<gi::PadState>, gi::PADS> pads{};
  const u64 t0 = 50'000'000;
  pads[2] = held;
  st::host_pads(pads, t0);
  gi::PadState late = held;
  late.left_x = 0.51f;
  pads[3] = late;
  st::host_pads(pads, t0 + 2500);
  const std::string line = st::detail::input_line();
  CHECK(has(line, "the same active state reached by another host slot later: host slot 3 after host slot 2 "
                  "2.5/2.5 ms (1);"));
  pads[2].reset();
  pads[3].reset();
  st::host_pads(pads, t0 + 5000);
  CHECK(has(st::detail::input_line(), "by another host slot later: none;"));
}

// ---- mnk ----

TEST(mnk_key_names) {
  using mnk::detail::key;
  CHECK(key("a") == u8{0x41});
  CHECK(key(" 7 ") == u8{0x37});
  CHECK(key("Mouse1") == u8{1});
  CHECK(key("mouse3") == u8{4});
  CHECK(key(" Mouse4 ") == u8{5});
  CHECK(key("MOUSE5") == u8{6});
  CHECK(key("WheelUp") == mnk::detail::WHEEL_UP);
  CHECK(key("wheeldown") == mnk::detail::WHEEL_DOWN);
  CHECK(key("0x1F") == u8{0x1F});
  CHECK(key("0xfe") == u8{0xFE});
  CHECK(!key("0x00"));
  CHECK(!key("0xFF"));
  CHECK(!key("0x100"));
  CHECK(!key("0x"));
  CHECK(!key("0xZZ"));
  CHECK(key("ctrl") == u8{17});
  CHECK(key("Shift") == u8{16});
  CHECK(key("Alt") == u8{18});
  CHECK(key("Esc") == u8{27});
  CHECK(key("Space") == u8{32});
  CHECK(key("Left") == u8{37});
  CHECK(key("Up") == u8{38});
  CHECK(key("Right") == u8{39});
  CHECK(key("Down") == u8{40});
  CHECK(key("Enter") == u8{13});
  CHECK(key("Tab") == u8{9});
  CHECK(key("Backspace") == u8{8});
  CHECK(!key("bogus"));
  CHECK(!key(""));
  CHECK(mnk::detail::is_mouse_button(1) && mnk::detail::is_mouse_button(6));
  CHECK(!mnk::detail::is_mouse_button(0) && !mnk::detail::is_mouse_button(7));
}

TEST(mnk_flags_and_sprint_modes) {
  using mnk::detail::flag;
  using mnk::detail::parse_sprint_mode;
  using mnk::detail::SprintMode;
  CHECK(flag(" On ") == true);
  CHECK(flag("1") == true);
  CHECK(flag("YES") == true);
  CHECK(flag("true") == true);
  CHECK(flag("0") == false);
  CHECK(flag("off") == false);
  CHECK(flag("No") == false);
  CHECK(flag("False") == false);
  CHECK(!flag("2"));
  CHECK(parse_sprint_mode("click") == SprintMode::Click);
  CHECK(parse_sprint_mode(" Hold ") == SprintMode::HoldLs);
  CHECK(parse_sprint_mode("HoldLS") == SprintMode::HoldLs);
  CHECK(parse_sprint_mode("tap") == SprintMode::TapA);
  CHECK(parse_sprint_mode("TapA") == SprintMode::TapA);
  CHECK(parse_sprint_mode("holda") == SprintMode::HoldA);
  CHECK(!parse_sprint_mode("run"));
}

TEST(mnk_parse_file) {
  const auto b = mnk::detail::parse(
      "# bindings\r\n"
      "A = Space, Mouse1   # jump\r\n"
      "lb = Q\n"
      "\n"
      "RT = Mouse2\n"
      "MoveUp = W\n"
      "LookLeft = Left\n"
      "Sprint = Shift\n"
      "Sensitivity = 0.08\n"
      "AimSensitivity = 0.002\n"
      "NativeAim = 0\n"
      "MenuMouse = off\n"
      "InvertY = yes\n"
      "SprintMode = tap\n");
  REQUIRE(b.has_value());
  REQUIRE(b->buttons.size() == 3);
  CHECK(b->buttons[0].first == 32 && b->buttons[0].second == gi::A);
  CHECK(b->buttons[1].first == 1 && b->buttons[1].second == gi::A);
  CHECK(b->buttons[2].first == 0x51 && b->buttons[2].second == gi::LEFT_SHOULDER);
  CHECK(b->axes[1] == std::vector<u8>{2});
  CHECK(b->axes[5] == std::vector<u8>{0x57});
  CHECK(b->axes[6] == std::vector<u8>{37});
  CHECK(b->sprint == std::vector<u8>{16});
  CHECK(close_to(b->sensitivity, 0.08f));
  REQUIRE(b->aim.sensitivity.has_value());
  CHECK(close_to(*b->aim.sensitivity, 0.002f, 1e-7f));
  CHECK(!b->aim.native);
  CHECK(!b->aim.menus);
  CHECK(b->aim.invert_y);
  CHECK(b->sprint_mode == mnk::detail::SprintMode::TapA);

  const auto d = mnk::detail::parse("");
  REQUIRE(d.has_value());
  CHECK(close_to(d->sensitivity, 0.045f));
  CHECK(d->aim.native && d->aim.menus && !d->aim.invert_y && !d->aim.sensitivity);
  CHECK(d->sprint_mode == mnk::detail::SprintMode::Click);

  const auto e1 = mnk::detail::parse("A = Space\n  Foo = Q  # what\n");
  REQUIRE(!e1.has_value());
  CHECK(e1.error() == "line 2: Foo = Q");
  const auto e2 = mnk::detail::parse("A Space");
  REQUIRE(!e2.has_value());
  CHECK(e2.error() == "line 1: A Space");
  const auto e3 = mnk::detail::parse("\n\nSensitivity = -1\n");
  REQUIRE(!e3.has_value());
  CHECK(e3.error() == "line 3: Sensitivity = -1");
  CHECK(!mnk::detail::parse("B = Nope").has_value());
  CHECK(!mnk::detail::parse("Sensitivity = inf").has_value());
  CHECK(!mnk::detail::parse("NativeAim = maybe").has_value());
}

TEST(mnk_wheel_presses) {
  using namespace mnk::detail;
  Wheel w;
  w.scroll(240);
  CHECK(w.queue.size() == 2);
  CHECK(w.rest == 0);
  CHECK(w.poll(0) == WHEEL_UP);
  CHECK(w.poll(69) == WHEEL_UP);
  CHECK(!w.poll(70));
  CHECK(!w.poll(109));
  CHECK(w.poll(110) == WHEEL_UP);
  CHECK(!w.poll(180));
  CHECK(!w.poll(1000));

  Wheel r;
  r.scroll(100);
  CHECK(r.queue.empty() && r.rest == 100);
  r.scroll(-50);  // the other way: what was left is dropped
  CHECK(r.queue.empty() && r.rest == -50);
  r.scroll(-70);
  CHECK(r.rest == 0);
  REQUIRE(r.queue.size() == 1);
  CHECK(r.queue.front() == WHEEL_DOWN);

  Wheel many;
  many.scroll(120 * 40);
  CHECK(many.queue.size() == WHEEL_QUEUE_MAX);
}

TEST(mnk_sprint_modes) {
  using namespace mnk::detail;
  using std::chrono::milliseconds;
  const gi::Instant t0 = std::chrono::steady_clock::now();
  Sprint s;
  CHECK(s.step(true, t0, SprintMode::Click) == 0);
  CHECK(s.step(true, t0 + milliseconds(59), SprintMode::Click) == 0);
  CHECK(s.step(true, t0 + milliseconds(60), SprintMode::Click) == gi::LEFT_STICK);
  CHECK(s.step(true, t0 + milliseconds(179), SprintMode::Click) == gi::LEFT_STICK);
  CHECK(s.step(true, t0 + milliseconds(180), SprintMode::Click) == 0);
  CHECK(s.step(false, t0 + milliseconds(200), SprintMode::Click) == 0);
  CHECK(!s.since);
  CHECK(s.step(true, t0 + milliseconds(300), SprintMode::Click) == 0);
  CHECK(s.step(true, t0 + milliseconds(360), SprintMode::Click) == gi::LEFT_STICK);

  Sprint tap;
  CHECK(tap.step(true, t0, SprintMode::TapA) == gi::A);
  CHECK(tap.step(true, t0 + milliseconds(69), SprintMode::TapA) == gi::A);
  CHECK(tap.step(true, t0 + milliseconds(70), SprintMode::TapA) == 0);
  CHECK(tap.step(true, t0 + milliseconds(159), SprintMode::TapA) == 0);
  CHECK(tap.step(true, t0 + milliseconds(160), SprintMode::TapA) == gi::A);

  Sprint hold;
  CHECK(hold.step(true, t0, SprintMode::HoldLs) == gi::LEFT_STICK);
  CHECK(hold.step(true, t0, SprintMode::HoldA) == gi::A);
  CHECK(hold.step(false, t0, SprintMode::HoldA) == 0);
}

TEST(mnk_key_held_sides) {
  const std::array<gi::KeyState, 2> keys = {key_state(0xA1), key_state(0x57)};
  CHECK(mnk::detail::key_held(keys, 0x10));
  CHECK(!mnk::detail::key_held(keys, 0x11));
  CHECK(mnk::detail::key_held(keys, 0x57));
  CHECK(mnk::detail::key_held(keys, 0xA1));
  CHECK(!mnk::detail::key_held(keys, 0xA0));
  const std::array<gi::KeyState, 1> alt = {key_state(0xA4)};
  CHECK(mnk::detail::key_held(alt, 0x12));
}

TEST(mnk_pad_mapping) {
  using namespace mnk::detail;
  const auto parsed = parse(
      "A = Space\n"
      "X = Mouse2\n"
      "B = WheelDown\n"
      "Y = WheelUp\n"
      "RT = Mouse1\n"
      "LT = Z\n"
      "MoveUp = W\n"
      "MoveLeft = A\n"
      "MoveRight = D\n"
      "LookRight = L\n"
      "LookDown = K\n"
      "Sprint = Shift\n"
      "SprintMode = holdls\n");
  REQUIRE(parsed.has_value());
  const Bindings& b = *parsed;
  const gi::Instant now = std::chrono::steady_clock::now();

  const std::array<gi::KeyState, 3> keys = {key_state(0x57), key_state(0xA0), key_state(0x20)};
  Inputs in;
  in.mouse = 1u << 1;
  in.wheel_key = WHEEL_DOWN;
  in.stick = {0.3f, -0.2f};
  Sprint sprint;
  gi::PadState p = pad(b, keys, in, sprint, now);
  CHECK(p.buttons == (gi::A | gi::B | gi::LEFT_STICK));
  CHECK(p.right_trigger == 1.0f);
  CHECK(p.left_trigger == 0.0f);
  CHECK(p.left_x == 0.0f);
  CHECK(p.left_y == 1.0f);
  CHECK(p.right_x == 0.3f);
  CHECK(p.right_y == -0.2f);

  // Standing still never sprints; opposite keys cancel; look keys go over the mouse.
  const std::array<gi::KeyState, 5> more = {key_state(0x41), key_state(0x44), key_state(0xA0), key_state(0x4C),
                                            key_state(0x4B)};
  Sprint still;
  p = pad(b, more, in, still, now);
  CHECK(p.left_x == 0.0f);
  CHECK((p.buttons & gi::LEFT_STICK) != 0);  // both ways held: still "moving" by the keys
  CHECK(p.right_x == 1.0f);
  CHECK(p.right_y == -1.0f);
  const std::array<gi::KeyState, 1> only_shift = {key_state(0xA0)};
  Sprint none;
  p = pad(b, only_shift, in, none, now);
  CHECK((p.buttons & gi::LEFT_STICK) == 0);

  // The title's menus: the mouse and wheel are not the bindings', nothing sprints.
  Inputs ui = in;
  ui.ui = true;
  ui.mouse = (1u << 1) | (1u << 2);
  ui.ui_pad.buttons = gi::UP;
  ui.ui_pad.left_trigger = 1.0f;
  Sprint s2;
  p = pad(b, keys, ui, s2, now);
  CHECK(p.buttons == (gi::A | gi::UP));
  CHECK(p.right_trigger == 0.0f);
  CHECK(p.left_trigger == 1.0f);
  CHECK(p.left_y == 1.0f);

  CHECK(held(keys, in, 1));
  CHECK(!held(keys, in, 2));
  CHECK(held(keys, in, WHEEL_DOWN));
  CHECK(!held(keys, in, WHEEL_UP));
  CHECK(!held(keys, ui, 1));
  CHECK(!held(keys, ui, WHEEL_DOWN));
  CHECK(held(keys, ui, 0x57));
}

TEST(mnk_look_curve) {
  using mnk::detail::Look;
  using std::chrono::milliseconds;
  const gi::Instant t0 = std::chrono::steady_clock::now();
  Look look;
  look.update({0, 0}, t0, milliseconds(8), 0.045f);
  CHECK(look.stick[0] == 0.0f && look.stick[1] == 0.0f);
  // 10 counts in 8 ms at 0.045: target 0.45, filtered by 1 - exp(-0.4), lifted past the dead zone.
  look.update({10, 0}, t0, milliseconds(8), 0.045f);
  CHECK(close_to(look.velocity[0], 0.148356f, 1e-4f));
  CHECK(close_to(look.stick[0], 0.352751f, 1e-4f));
  CHECK(look.stick[1] == 0.0f);
  // No motion for 40 ms: at rest.
  look.update({0, 0}, t0 + milliseconds(39), milliseconds(8), 0.045f);
  CHECK(look.stick[0] > 0.0f);
  look.update({0, 0}, t0 + milliseconds(40), milliseconds(8), 0.045f);
  CHECK(look.stick[0] == 0.0f && look.velocity[0] == 0.0f);

  // Mouse up (dy < 0) is the stick up; the direction is kept.
  Look up;
  up.update({-6, -6}, t0, milliseconds(8), 0.045f);
  CHECK(up.stick[0] < 0.0f);
  CHECK(up.stick[1] > 0.0f);
  CHECK(close_to(up.stick[0], -up.stick[1], 1e-6f));

  // A burst is limited to the stick's full throw.
  Look fast;
  fast.update({1000, 0}, t0, milliseconds(8), 0.045f);
  CHECK(close_to(fast.stick[0], 1.0f, 1e-5f));
  CHECK(fast.velocity[0] > 1.0f);

  // The smallest motion still passes the dead zone.
  Look slow;
  slow.update({1, 0}, t0, milliseconds(8), 0.045f);
  CHECK(slow.stick[0] > 0.24f && slow.stick[0] < 0.27f);
}

TEST(mnk_note_button) {
  mnk::forget_buttons();
  CHECK(mnk::note_button(kLDown, 0));
  CHECK(mnk::note_button(kLUp, 0));
  CHECK(mnk::note_button(kRDown, 0));
  CHECK(mnk::note_button(kRUp, 0));
  CHECK(mnk::note_button(kMDown, 0));
  CHECK(mnk::note_button(kMUp, 0));
  CHECK(mnk::note_button(kXDown, uptr{2} << 16));
  CHECK(mnk::note_button(kXUp, uptr{2} << 16));
  CHECK(!mnk::note_button(kMouseMove, 0));
  CHECK(!mnk::note_button(kWheel, 0));
  CHECK(!mnk::note_button(kKeyDown, 0));
  mnk::forget_buttons();
}

// ---- menumouse ----

TEST(menumouse_norm_at) {
  const auto n = mm::detail::norm_at(400, 150, {800, 600});
  CHECK(close_to(n[0], 0.5f) && close_to(n[1], 0.25f));
  const auto low = mm::detail::norm_at(-20, -1, {800, 600});
  CHECK(low[0] == 0.0f && low[1] == 0.0f);
  const auto high = mm::detail::norm_at(900, 601, {800, 600});
  CHECK(high[0] == 1.0f && high[1] == 1.0f);
}

TEST(menumouse_held_drag) {
  mm::detail::Held h;
  CHECK(!h.moved({5, 5}, {0.1f, 0.1f}));
  h.press({100, 100}, {0.25f, 0.25f});
  CHECK(h.down && !h.dragged);
  CHECK(!h.moved({103, 100}, {0.26f, 0.25f}));  // 9 < 16: short of a drag
  CHECK(!h.dragged);
  const auto first = h.moved({104, 100}, {0.27f, 0.25f});
  REQUIRE(first.has_value());
  CHECK(h.dragged);
  CHECK(first->dx == 4 && first->dy == 0);
  CHECK(first->from[0] == 0.25f && first->from[1] == 0.25f);
  const auto second = h.moved({110, 97}, {0.3f, 0.24f});
  REQUIRE(second.has_value());
  CHECK(second->dx == 6 && second->dy == -3);
  CHECK(second->from[0] == 0.27f);
  CHECK(h.last[0] == 110 && h.last[1] == 97);
  static_assert(mm::detail::DRAG_THRESHOLD_SQ == 16);
}

TEST(menumouse_menu_clicks) {
  const auto none = gi::PadState{};
  CHECK(mm::pad(mm::UiMode::None, 0) == none);
  CHECK(!mm::window_message(mm::UiMode::None, nullptr, kLDown, 0, 0));

  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kRDown, 0, 0));
  gi::PadState p = mm::pad(mm::UiMode::Menu, 1u << 2);
  CHECK((p.buttons & gi::B) != 0);
  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kLDown, 0, at_lparam(10, 10)));
  p = mm::pad(mm::UiMode::Menu, (1u << 1) | (1u << 2));
  CHECK((p.buttons & gi::A) != 0);
  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kXDown, uptr{1} << 16, 0));
  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kXDown, uptr{2} << 16, 0));
  p = mm::pad(mm::UiMode::Menu, (1u << 5) | (1u << 6));
  CHECK((p.buttons & gi::LEFT_SHOULDER) != 0);
  CHECK((p.buttons & gi::RIGHT_SHOULDER) != 0);
  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kMDown, 0, 0));
  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kMUp, 0, 0));
  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kRUp, 0, 0));
  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kXUp, uptr{1} << 16, 0));
  CHECK(!mm::window_message(mm::UiMode::Menu, nullptr, kKeyDown, 0, 0));

  // A new mode starts clean.
  p = mm::pad(mm::UiMode::Map, 0);
  CHECK(p == none);
  CHECK(mm::pad(mm::UiMode::None, 0) == none);
}

TEST(menumouse_menu_wheel) {
  (void)mm::pad(mm::UiMode::None, 0);
  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kWheel, wheel_wparam(120), 0));
  gi::PadState p = mm::pad(mm::UiMode::Menu, 0);
  CHECK((p.buttons & gi::UP) != 0);
  CHECK((p.buttons & gi::DOWN) == 0);
  (void)mm::pad(mm::UiMode::None, 0);
  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kWheel, wheel_wparam(-60), 0));
  CHECK(mm::pad(mm::UiMode::Menu, 0).buttons == 0);  // half a notch
  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kWheel, wheel_wparam(-60), 0));
  p = mm::pad(mm::UiMode::Menu, 0);
  CHECK((p.buttons & gi::DOWN) != 0);
  (void)mm::pad(mm::UiMode::None, 0);
}

TEST(menumouse_map_drag_and_clicks) {
  (void)mm::pad(mm::UiMode::None, 0);
  CHECK(!mm::map_cursor_active());
  CHECK(!ml::map_zoom_hooked());
  (void)mm::take_drag();

  // A drag pans and is no click.
  CHECK(mm::window_message(mm::UiMode::Map, nullptr, kLDown, 0, at_lparam(10, 10)));
  CHECK(mm::map_cursor_active());
  CHECK(mm::window_message(mm::UiMode::Map, nullptr, kMouseMove, 0, at_lparam(12, 10)));
  CHECK(!mm::take_drag());
  CHECK(mm::window_message(mm::UiMode::Map, nullptr, kMouseMove, 0, at_lparam(30, 10)));
  CHECK(mm::window_message(mm::UiMode::Map, nullptr, kMouseMove, 0, at_lparam(35, 4)));
  const auto drag = mm::take_drag();
  REQUIRE(drag.has_value());
  CHECK(drag->dx_px == 25 && drag->dy_px == -6);
  CHECK(!mm::take_drag());
  CHECK(mm::window_message(mm::UiMode::Map, nullptr, kLUp, 0, at_lparam(35, 4)));
  CHECK((mm::pad(mm::UiMode::Map, 0).buttons & gi::A) == 0);

  // A click without a drag is A; a middle click X; the held left button is not A on the map.
  CHECK(mm::window_message(mm::UiMode::Map, nullptr, kLDown, 0, at_lparam(50, 50)));
  CHECK((mm::pad(mm::UiMode::Map, 1u << 1).buttons & gi::A) == 0);
  CHECK(mm::window_message(mm::UiMode::Map, nullptr, kLUp, 0, at_lparam(50, 50)));
  CHECK((mm::pad(mm::UiMode::Map, 0).buttons & gi::A) != 0);
  CHECK(mm::window_message(mm::UiMode::Map, nullptr, kMDown, 0, at_lparam(50, 50)));
  CHECK(mm::window_message(mm::UiMode::Map, nullptr, kMUp, 0, at_lparam(50, 50)));
  CHECK((mm::pad(mm::UiMode::Map, 0).buttons & gi::X) != 0);

  // Without the zoom hook the wheel is the triggers.
  CHECK(mm::window_message(mm::UiMode::Map, nullptr, kWheel, wheel_wparam(-120), 0));
  CHECK(mm::take_zoom_wheel() == 0);
  const gi::PadState p = mm::pad(mm::UiMode::Map, 0);
  CHECK(p.left_trigger == 1.0f);
  CHECK(p.right_trigger == 0.0f);

  // Leaving the map lets its cursor go.
  (void)mm::pad(mm::UiMode::Menu, 0);
  CHECK(!mm::map_cursor_active());
  (void)mm::pad(mm::UiMode::None, 0);
  mm::set_map_cursor_active(true);
  CHECK(mm::map_cursor_active());
  mm::set_map_cursor_active(false);
}

TEST(menumouse_cursor_without_a_window) {
  // No window: no client area, so the cursor stays where it was.
  const auto before = mm::cursor_norm();
  CHECK(before[0] >= 0.0f && before[0] <= 1.0f && before[1] >= 0.0f && before[1] <= 1.0f);
  CHECK(mm::window_message(mm::UiMode::Menu, nullptr, kMouseMove, 0, at_lparam(300, 200)));
  CHECK(mm::cursor_norm() == before);
  (void)mm::pad(mm::UiMode::None, 0);
}

// ---- mouselook ----

TEST(mouselook_sensitivity) {
  using ml::detail::effective_sensitivity;
  CHECK(effective_sensitivity(std::nullopt) == 0.0015f);
  CHECK(effective_sensitivity(std::numeric_limits<float>::quiet_NaN()) == 0.0015f);
  CHECK(effective_sensitivity(std::numeric_limits<float>::infinity()) == 0.0015f);
  CHECK(effective_sensitivity(-1.0f) == 0.0015f);
  CHECK(effective_sensitivity(0.0f) == 0.0015f);
  CHECK(effective_sensitivity(0.002f) == 0.002f);
  CHECK(effective_sensitivity(1.0f) == 0.05f);
  CHECK(effective_sensitivity(1e-9f) == 0.00005f);
  static_assert(ml::detail::DEFAULT_SENS == 0.0015f);
}

TEST(mouselook_zoom_and_deltas) {
  using ml::detail::look_deltas;
  using ml::detail::zoom_scale;
  CHECK(zoom_scale(0.5f) == 0.5f);
  CHECK(zoom_scale(0.02f) == 0.02f);
  CHECK(zoom_scale(2.0f) == 2.0f);
  CHECK(zoom_scale(0.01f) == 1.0f);
  CHECK(zoom_scale(2.5f) == 1.0f);
  CHECK(zoom_scale(-0.5f) == 1.0f);
  CHECK(zoom_scale(std::numeric_limits<float>::quiet_NaN()) == 1.0f);

  // Mouse right: heading down. Mouse up (dy < 0): pitch up.
  auto d = look_deltas(10, -4, 0.001f, 1.0f, 0.5f, false);
  CHECK(close_to(d[0], -0.01f, 1e-7f));
  CHECK(close_to(d[1], 0.002f, 1e-7f));
  d = look_deltas(10, -4, 0.001f, 1.0f, 0.5f, true);
  CHECK(close_to(d[0], -0.01f, 1e-7f));
  CHECK(close_to(d[1], -0.002f, 1e-7f));
  d = look_deltas(-3, 0, 0.0015f, 0.25f, 1.0f, false);
  CHECK(close_to(d[0], 0.001125f, 1e-7f));
  CHECK(d[1] == 0.0f);
}

TEST(mouselook_drag_pixels) {
  using ml::detail::drag_pixels_delta;
  auto d = drag_pixels_delta(10, 0, 0.0f, 1.0f);
  CHECK(close_to(d[0], -25.0f) && close_to(d[1], 0.0f));
  d = drag_pixels_delta(0, 4, 0.0f, 1.0f);
  CHECK(close_to(d[0], 0.0f) && close_to(d[1], 10.0f));
  d = drag_pixels_delta(10, 0, 90.0f, 1.0f);
  CHECK(close_to(d[0], 0.0f, 1e-3f) && close_to(d[1], 25.0f, 1e-3f));
  d = drag_pixels_delta(10, 0, 0.0f, 2.0f);
  CHECK(close_to(d[0], -12.5f));
  d = drag_pixels_delta(10, 0, 0.0f, 0.0f);  // a zoom not above 0.05 counts as 1
  CHECK(close_to(d[0], -25.0f));
  d = drag_pixels_delta(10, 0, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity());
  CHECK(close_to(d[0], -25.0f) && close_to(d[1], 0.0f));
}

TEST(mouselook_rect_and_pointers) {
  using ml::detail::ptr_ok;
  CHECK(ptr_ok(0x10000));
  CHECK(!ptr_ok(0xFFFC));
  CHECK(!ptr_ok(0));
  CHECK(!ptr_ok(0x10002));
  CHECK(ptr_ok(0x7FFF'FFFF'FFFCull));
  CHECK(!ptr_ok(0x8000'0000'0000ull));
}

TEST(mouselook_hud_component_shows) {
  // A HUD table of three components, as the title lays them out.
  struct Comp {
    alignas(8) unsigned char bytes[0x40];
  };
  static u64 vtbl[6];
  static u64 other_vtbl[6];
  static Comp comps[3];
  alignas(8) static unsigned char table[16 * 3];
  const uptr base = 0x100000;
  vtbl[5] = static_cast<u64>(base + ml::detail::HUD_STD_STATE_VFN);
  other_vtbl[5] = static_cast<u64>(base + 0x1234);
  const u32 hashes[3] = {0x100, 0x200, 0x300};
  const auto set_comp = [&](usize i, const u64* vt, u32 vis, u16 pending, u8 state) {
    std::memset(comps[i].bytes, 0, sizeof comps[i].bytes);
    const u64 vt_at = reinterpret_cast<uptr>(vt);
    std::memcpy(comps[i].bytes, &vt_at, 8);
    std::memcpy(comps[i].bytes + 0x34, &vis, 4);
    std::memcpy(comps[i].bytes + 0x38, &pending, 2);
    comps[i].bytes[0x3a] = state;
    const u64 comp_at = reinterpret_cast<uptr>(comps[i].bytes);
    std::memcpy(table + i * 16, &hashes[i], 4);
    std::memcpy(table + i * 16 + 8, &comp_at, 8);
  };
  const u64 entries = reinterpret_cast<uptr>(table);
  using ml::detail::hud_comp_visible;

  set_comp(0, vtbl, 0, 0, 2);  // not hidden: shows
  set_comp(1, vtbl, 1, 0, 2);  // hidden
  set_comp(2, vtbl, 3, 0, 2);  // hidden, but forced on
  CHECK(hud_comp_visible(base, entries, 3, 0x100));
  CHECK(!hud_comp_visible(base, entries, 3, 0x200));
  CHECK(hud_comp_visible(base, entries, 3, 0x300));
  CHECK(!hud_comp_visible(base, entries, 3, 0x150));
  CHECK(!hud_comp_visible(base, entries, 3, 0x50));
  CHECK(!hud_comp_visible(base, entries, 3, 0x400));
  CHECK(!hud_comp_visible(base, entries, 0, 0x100));
  CHECK(!hud_comp_visible(base, entries, 2, 0x300));

  set_comp(0, vtbl, 0, 0, 1);  // not in its shown state
  CHECK(!hud_comp_visible(base, entries, 3, 0x100));
  set_comp(0, vtbl, 0, 7, 2);  // a change pending
  CHECK(!hud_comp_visible(base, entries, 3, 0x100));
  set_comp(0, other_vtbl, 0, 0, 2);  // not a standard component
  CHECK(!hud_comp_visible(base, entries, 3, 0x100));
  set_comp(0, vtbl, 2, 0, 2);
  CHECK(hud_comp_visible(base, entries, 3, 0x100));
  CHECK(!hud_comp_visible(base + 0x1000, entries, 3, 0x100));  // another image
  const u64 bad = 0x8;  // not a pointer
  std::memcpy(table + 8, &bad, 8);
  CHECK(!hud_comp_visible(base, entries, 3, 0x100));
}

TEST(mouselook_without_the_hook) {
  CHECK(!ml::installed());
  CHECK(!ml::captured());
  CHECK(!ml::radial_wheel_active());
  CHECK(!ml::menu_or_paused().has_value());
  CHECK(ml::ui_mode() == mm::UiMode::None);
  CHECK(!ml::map_active());
  CHECK(!ml::map_zoom_hooked());
  CHECK(ml::BUILD.size() == 64);
}
