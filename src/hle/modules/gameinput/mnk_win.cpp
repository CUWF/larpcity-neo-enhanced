// Mouse and keyboard as a pad, from `bindings.ini` (port of larp-hle
// modules/gameinput/mnk.rs; see the header), or, without
// `LARP_MNK_BINDINGS`, from `controls.ini` as the released Rust build reads
// it (controls.h).
//
// Log lines keep the Rust's text; what it wrote into the sentence (an error)
// is a named argument of the record.
#include "larp/hle/modules/gameinput/mnk.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <deque>
#include <expected>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/core/log.h"
#include "larp/core/platform.h"
#include "larp/hle/modules/gameinput.h"
#include "larp/hle/modules/gameinput/controls.h"
#include "larp/hle/modules/gameinput/menumouse.h"
#include "larp/hle/mouselook.h"
#include "larp/hle/runtime.h"

#include <windows.h>

namespace larp::hle::gameinput::mnk {

namespace {

using detail::Bindings;
using detail::Sprint;
using detail::SprintMode;
using detail::Wheel;
using menumouse::UiMode;

/// The mouse buttons the window's message loop has seen down, a bit per
/// virtual key: a press the 8 ms poll races with is still seen, and a
/// release is the real button-up.
std::atomic<u32> g_latched{0};
/// The mouse was the menus' at the last poll.
std::atomic<bool> g_ui_was_on{false};
/// Mouse buttons held since a menu let the mouse go: ignored until let go.
std::atomic<u32> g_swallowed{0};

struct ButtonName {
  std::string_view name;
  u32 bit;
};
constexpr std::array<ButtonName, 14> BUTTONS = {{
    {"A", A},
    {"B", B},
    {"X", X},
    {"Y", Y},
    {"LB", LEFT_SHOULDER},
    {"RB", RIGHT_SHOULDER},
    {"LS", LEFT_STICK},
    {"RS", RIGHT_STICK},
    {"Menu", MENU},
    {"View", VIEW},
    {"DpadUp", UP},
    {"DpadDown", DOWN},
    {"DpadLeft", LEFT},
    {"DpadRight", RIGHT},
}};
/// The triggers, the left stick's four ways and the right stick's (look,
/// beside the mouse).
constexpr std::array<std::string_view, 10> AXES = {"LT",       "RT",       "MoveLeft",  "MoveRight", "MoveDown",
                                                   "MoveUp",   "LookLeft", "LookRight", "LookDown",  "LookUp"};

/// A sprint click starts this long after the player starts moving (the
/// stick already pushed when the game sees it in), and holds this long.
constexpr std::chrono::milliseconds SPRINT_DELAY{60};
constexpr std::chrono::milliseconds SPRINT_CLICK{120};
/// `tap`: A pressed this long, then let go this long, over and over.
constexpr std::chrono::milliseconds SPRINT_TAP_ON{70};
constexpr std::chrono::milliseconds SPRINT_TAP_OFF{90};

constexpr bool is_space(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

std::string_view trim(std::string_view s) noexcept {
  while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
  while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
  return s;
}

constexpr char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
constexpr char upper(char c) noexcept { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; }

bool ieq(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (usize i = 0; i < a.size(); ++i) {
    if (lower(a[i]) != lower(b[i])) return false;
  }
  return true;
}

std::string lowered(std::string_view s) {
  std::string out(trim(s));
  for (char& c : out) c = lower(c);
  return out;
}

/// A finite number above zero, as the file's sensitivities are.
std::optional<float> positive(std::string_view s) noexcept {
  s = trim(s);
  if (!s.empty() && s.front() == '+') s.remove_prefix(1);
  if (s.empty()) return std::nullopt;
  float v = 0.0f;
  const char* const end = s.data() + s.size();
  const auto r = std::from_chars(s.data(), end, v);
  if (r.ec != std::errc{} || r.ptr != end || !std::isfinite(v) || !(v > 0.0f)) return std::nullopt;
  return v;
}

/// Whether `s` is well-formed UTF-8 (a file that is not does not read).
bool utf8(std::string_view s) noexcept {
  static constexpr std::array<u32, 5> lowest = {0, 0, 0x80, 0x800, 0x10000};
  usize i = 0;
  while (i < s.size()) {
    const u8 c = static_cast<u8>(s[i]);
    if (c < 0x80) {
      ++i;
      continue;
    }
    usize len = 0;
    u32 cp = 0;
    if ((c & 0xE0) == 0xC0) {
      len = 2;
      cp = c & 0x1Fu;
    } else if ((c & 0xF0) == 0xE0) {
      len = 3;
      cp = c & 0x0Fu;
    } else if ((c & 0xF8) == 0xF0) {
      len = 4;
      cp = c & 0x07u;
    } else {
      return false;
    }
    if (i + len > s.size()) return false;
    for (usize k = 1; k < len; ++k) {
      const u8 t = static_cast<u8>(s[i + k]);
      if ((t & 0xC0) != 0x80) return false;
      cp = (cp << 6) | (t & 0x3Fu);
    }
    if (cp < lowest[len] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
    i += len;
  }
  return true;
}

/// The file's text, or why it does not read.
std::expected<std::string, std::string> read_text(const Path& path) {
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    const u32 code = GetLastError();
    return std::unexpected(std::format("os error {}", code));
  }
  std::string out;
  std::array<char, 4096> buf{};
  for (;;) {
    DWORD n = 0;
    if (ReadFile(file, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr) == 0) {
      const u32 code = GetLastError();
      CloseHandle(file);
      return std::unexpected(std::format("os error {}", code));
    }
    if (n == 0) break;
    out.append(buf.data(), n);
  }
  CloseHandle(file);
  if (!utf8(out)) return std::unexpected(std::string("stream did not contain valid UTF-8"));
  return out;
}

constexpr std::string_view sprint_name(SprintMode mode) noexcept {
  switch (mode) {
    case SprintMode::Click:
      return "Click";
    case SprintMode::HoldLs:
      return "HoldLs";
    case SprintMode::TapA:
      return "TapA";
    case SprintMode::HoldA:
      return "HoldA";
  }
  return "Click";
}

/// A file's bytes; nullopt when it cannot be read.
std::optional<std::vector<u8>> read_bytes(const Path& path) {
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return std::nullopt;
  std::vector<u8> out;
  std::array<u8, 4096> buf{};
  for (;;) {
    DWORD n = 0;
    if (ReadFile(file, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr) == 0) {
      CloseHandle(file);
      return std::nullopt;
    }
    if (n == 0) break;
    out.insert(out.end(), buf.data(), buf.data() + n);
  }
  CloseHandle(file);
  return out;
}

/// An environment variable's text (UTF-8); nullopt when unset.
std::optional<std::string> env_text(const wchar_t* name) {
  const DWORD need = GetEnvironmentVariableW(name, nullptr, 0);
  if (need == 0) return std::nullopt;
  std::wstring value(need, L'\0');
  const DWORD got = GetEnvironmentVariableW(name, value.data(), need);
  if (got >= need) return std::nullopt;
  value.resize(got);
  return path_text(Path(value));
}

/// The released build's log target for these lines.
constexpr char kControlsModule[] = "larp_hle::modules::gameinput::mouse";

/// `controls.ini`, looked for and read as the released Rust build does
/// (controls.h): the bindings it makes; nullopt where it turns mouse and
/// keyboard off (`enabled = 0`, `LARP_CONTROLS=pad`). Without a file the
/// Classic PC profile's keys are in use.
/// What `read_controls` resolved (controls::active).
std::optional<controls::Controls> g_controls;

std::optional<Bindings> read_controls() {
  std::optional<Path> exe;
  {
    std::wstring name(1024, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (n != 0 && n < name.size()) {
      name.resize(n);
      exe = Path(name);
    }
  }
  std::error_code ec;
  std::optional<Path> cwd = std::filesystem::current_path(ec);
  if (ec) cwd.reset();
  std::optional<Path> asked;
  if (const auto text = env_text(L"LARP_CONTROLS_INI")) {
    // Trimmed, as the variable is read there.
    std::string_view t = trim(*text);
    if (!t.empty()) asked = Path(std::u8string(t.begin(), t.end()));
  }
  const std::vector<Path> places = controls::candidates(asked, exe, cwd, runtime::title().settings_file());
  controls::Entries entries;
  std::string tried;
  bool found = false;
  for (const Path& place : places) {
    if (!tried.empty()) tried += "; ";
    tried += path_text(place);
    // An empty file counts: it is the user's, and says "no custom keys".
    if (const auto bytes = read_bytes(place)) {
      entries = controls::parse_ini(controls::decode(*bytes));
      log_text(Level::Info, kControlsModule,
               std::format("loaded custom controls.ini path={} entries={}", path_text(place), entries.size()));
      found = true;
      break;
    }
  }
  if (!found) {
    log_text(Level::Warn, kControlsModule,
             std::format("no controls.ini found (default keybinds in use). To customise keys, copy "
                         "controls.example.ini to controls.ini in your Larp folder (next to options.ini), or set "
                         "LARP_CONTROLS_INI to its full path searched={}",
                         tried));
  }
  controls::Env env;
  env.controls = env_text(L"LARP_CONTROLS");
  env.mouse_sens = env_text(L"LARP_MOUSE_SENS");
  env.mouse_invert_y = env_text(L"LARP_MOUSE_INVERT_Y");
  env.wheel_invert = env_text(L"LARP_WHEEL_SCROLL_INVERT");
  env.walk_key = env_text(L"LARP_WALK_KEY");
  env.keyboard_driving = env_text(L"LARP_KEYBOARD_DRIVING");
  const controls::Controls c = controls::resolve(std::move(entries), env);
  if (!c.not_applied.empty()) {
    std::string what;
    for (const std::string& name : c.not_applied) {
      if (!what.empty()) what += "; ";
      what += name;
    }
    log_text(Level::Warn, kControlsModule,
             std::format("controls.ini: read but without effect in this build (its mouse and keyboard engine has no "
                         "seat or weapon read): {}",
                         what));
  }
  log_text(Level::Info, kControlsModule,
           std::format("mouse & keyboard config ready sensitivity={} invert_y={} wheel_invert={} binds={} "
                       "profile=\"{}\"",
                       c.sensitivity, c.invert_y, c.wheel_invert, c.keys.buttons.size(),
                       controls::profile_name(c.profile)));
  g_controls = c;
  if (!c.enabled) {
    log_text(Level::Info, kControlsModule,
             "mouse & keyboard: off (`enabled = 0` in controls.ini, or LARP_CONTROLS=pad)");
    return std::nullopt;
  }
  return controls::to_bindings(c);
}

std::optional<Bindings> read_config() {
  const std::optional<Path> path = env_path(L"LARP_MNK_BINDINGS");
  if (!path) return read_controls();
  std::expected<Bindings, std::string> parsed = std::unexpected(std::string());
  if (auto text = read_text(*path); text) {
    parsed = detail::parse(*text);
  } else {
    parsed = std::unexpected(std::move(text.error()));
  }
  if (!parsed) {
    const std::string why = std::move(parsed.error());
    LARP_LOG(Warn, "gameinput", "mouse and keyboard: off, bindings.ini does not read", log_arg("error", why));
    return std::nullopt;
  }
  const std::string file = path_text(*path);
  LARP_LOG(Info, "gameinput", "mouse and keyboard: on, as bindings.ini binds them", log_arg("file", file),
           log_arg("buttons", parsed->buttons.size()), log_arg("sensitivity", parsed->sensitivity),
           log_arg("sprint", sprint_name(parsed->sprint_mode)));
  return std::move(*parsed);
}

/// The bindings, read once (`LARP_MNK_BINDINGS`'s file, else `controls.ini`);
/// nullptr: off.
const Bindings* config() {
  static const std::optional<Bindings> bindings = read_config();
  return bindings ? &*bindings : nullptr;
}

struct Mouse {
  uptr window = 0;
  detail::Look look;
  std::optional<Instant> last;
  bool centered = false;
};

std::mutex g_mouse_mutex;
Mouse g_mouse;
std::mutex g_wheel_mutex;
Wheel g_wheel;
std::mutex g_sprint_mutex;
Sprint g_sprint;

bool latched(u8 vk) noexcept { return (g_latched.load(std::memory_order_relaxed) & (1u << vk)) != 0; }

/// The cursor's displacement from the client area's centre, and the cursor
/// put back there; nullopt without the focus, or with the cursor outside the
/// client area before the look has it.
std::optional<std::array<i32, 2>> recenter(HWND hwnd, bool centered) {
  RECT rect{};
  POINT cursor{};
  if (GetClientRect(hwnd, &rect) == 0 || rect.right <= 0 || rect.bottom <= 0) return std::nullopt;
  POINT top_left{0, 0};
  POINT bottom_right{rect.right, rect.bottom};
  if (ClientToScreen(hwnd, &top_left) == 0 || ClientToScreen(hwnd, &bottom_right) == 0 ||
      GetCursorPos(&cursor) == 0 || GetForegroundWindow() != hwnd) {
    return std::nullopt;
  }
  // Not pulled from the title bar or outside before the look has it.
  if (!centered && (cursor.x < top_left.x || cursor.x >= bottom_right.x || cursor.y < top_left.y ||
                    cursor.y >= bottom_right.y)) {
    return std::nullopt;
  }
  const POINT center{top_left.x + (bottom_right.x - top_left.x) / 2, top_left.y + (bottom_right.y - top_left.y) / 2};
  const std::array<i32, 2> delta = {static_cast<i32>(cursor.x - center.x), static_cast<i32>(cursor.y - center.y)};
  if ((delta[0] != 0 || delta[1] != 0) && SetCursorPos(center.x, center.y) == 0) return std::nullopt;
  return delta;
}

}  // namespace

void forget_buttons() noexcept { g_latched.store(0, std::memory_order_relaxed); }

bool note_button(u32 message, uptr wparam) noexcept {
  u8 vk = 0;
  bool held = false;
  switch (message) {
    case WM_LBUTTONDOWN:
      vk = 1;
      held = true;
      break;
    case WM_LBUTTONUP:
      vk = 1;
      break;
    case WM_RBUTTONDOWN:
      vk = 2;
      held = true;
      break;
    case WM_RBUTTONUP:
      vk = 2;
      break;
    case WM_MBUTTONDOWN:
      vk = 4;
      held = true;
      break;
    case WM_MBUTTONUP:
      vk = 4;
      break;
    // The high word of `wparam`: XBUTTON1 is Mouse4, XBUTTON2 Mouse5.
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
      vk = ((wparam >> 16) & 0xffff) == 2 ? u8{6} : u8{5};
      held = message == WM_XBUTTONDOWN;
      break;
    default:
      return false;
  }
  if (held) {
    g_latched.fetch_or(1u << vk, std::memory_order_relaxed);
  } else {
    g_latched.fetch_and(~(1u << vk), std::memory_order_relaxed);
  }
  return true;
}

void wheel_scroll(void* hwnd, i32 delta) {
  if (enabled() && !MENU_OPEN.load(std::memory_order_relaxed) && GetForegroundWindow() == static_cast<HWND>(hwnd)) {
    const std::lock_guard lock(g_wheel_mutex);
    g_wheel.scroll(delta);
  }
}

}  // namespace larp::hle::gameinput::mnk

namespace larp::hle::gameinput::controls {
const Controls* active() {
  (void)mnk::enabled();  // reads the file once
  // Set inside that one read, before it returns; not written again.
  return mnk::g_controls ? &*mnk::g_controls : nullptr;
}
}  // namespace larp::hle::gameinput::controls

namespace larp::hle::gameinput::mnk {

std::optional<AimSettings> aim_settings() {
  const Bindings* b = config();
  if (b == nullptr) return std::nullopt;
  return b->aim;
}

bool enabled() { return config() != nullptr; }

bool hides_cursor() {
  if (!enabled() || MENU_OPEN.load(std::memory_order_relaxed)) return false;
  if (mouselook::captured()) return true;
  const std::lock_guard lock(g_mouse_mutex);
  return g_mouse.centered;
}

std::optional<PadState> sample(std::span<const KeyState> keys) {
  const Bindings* b = config();
  if (b == nullptr) return std::nullopt;
  const std::lock_guard mouse_lock(g_mouse_mutex);
  Mouse& m = g_mouse;
  const HWND hwnd = GetForegroundWindow();
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (MENU_OPEN.load(std::memory_order_relaxed) || hwnd == nullptr || pid != GetCurrentProcessId()) {
    mouselook::set_captured(hwnd, false);
    m = Mouse{};
    {
      const std::lock_guard lock(g_wheel_mutex);
      g_wheel = Wheel{};
    }
    return PadState{};
  }
  const uptr window = reinterpret_cast<uptr>(hwnd);
  if (m.window != window) {
    m = Mouse{};
    m.window = window;
  }
  // The title's look takes the mouse 1:1 in the world; on its menus the
  // cursor is free, and on the weapon wheel the mouse is the stick.
  bool native = mouselook::installed() && !mouselook::menu_or_paused().has_value();
  mouselook::set_captured(hwnd, native);
  native = native && !mouselook::radial_wheel_active();
  const Instant now = std::chrono::steady_clock::now();
  const Duration elapsed = m.last ? Duration(now - *m.last) : Duration(std::chrono::milliseconds(8));
  if (native) {
    m.look.velocity = {};
    m.look.stick = {};
    m.centered = false;
    m.last = now;
  } else if (mouselook::installed() && !mouselook::captured()) {
    // A menu: the cursor is the title's and the player's, not the look's.
    m = Mouse{};
    m.window = window;
  } else if (elapsed >= std::chrono::milliseconds(8)) {
    const std::optional<std::array<i32, 2>> displacement = recenter(hwnd, m.centered);
    const std::array<i32, 2> delta =
        m.centered ? displacement.value_or(std::array<i32, 2>{0, 0}) : std::array<i32, 2>{0, 0};
    m.centered = displacement.has_value();
    m.look.update(delta, now, elapsed, b->sensitivity);
    m.last = now;
  }
  // The mouse buttons held now, a bit per virtual key.
  u32 physical = 0;
  for (const int vk : {1, 2, 4, 5, 6}) {
    if (GetAsyncKeyState(vk) < 0) physical |= 1u << vk;
  }
  // On the title's menus and map the mouse is theirs (menumouse): its
  // buttons and wheel are not the bindings'. Back in the world, a button
  // still held from a menu's click does nothing until let go.
  const UiMode ui = mouselook::ui_mode();
  const bool was_ui = g_ui_was_on.exchange(ui != UiMode::None, std::memory_order_relaxed);
  if (ui != UiMode::None && !was_ui) {
    forget_buttons();
    const std::lock_guard lock(g_wheel_mutex);
    g_wheel = Wheel{};
  } else if (ui == UiMode::None && was_ui) {
    g_swallowed.store(physical, std::memory_order_relaxed);
    forget_buttons();
  }
  const u32 swallowed = g_swallowed.fetch_and(physical, std::memory_order_relaxed) & physical;
  detail::Inputs in;
  in.ui = ui != UiMode::None;
  in.ui_pad = menumouse::pad(ui, physical);
  static const Instant start = now;
  const u64 ms = static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count());
  {
    const std::lock_guard lock(g_wheel_mutex);
    in.wheel_key = g_wheel.poll(ms);
  }
  in.mouse = (g_latched.load(std::memory_order_relaxed) | physical) & ~swallowed;
  in.stick = m.look.stick;
  const std::lock_guard sprint_lock(g_sprint_mutex);
  return detail::pad(*b, keys, in, g_sprint, now);
}

std::optional<iptr> window_message(void* hwnd, u32 message, uptr wparam, iptr lparam) {
  if (!enabled()) return std::nullopt;
  mouselook::window_message(hwnd, message, lparam);
  const bool client = static_cast<u32>(lparam & 0xFFFF) == static_cast<u32>(HTCLIENT);
  // The title's menus and map: the cursor shows and is theirs.
  const UiMode ui = mouselook::ui_mode();
  if (ui != UiMode::None) {
    if (message == WM_SETCURSOR && client) {
      SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512))  /* IDC_ARROW */);
      return iptr{1};
    }
    if (message == WM_KILLFOCUS) {
      forget_buttons();
    } else {
      menumouse::window_message(ui, hwnd, message, wparam, lparam);
    }
    return std::nullopt;
  }
  if (message == WM_MOUSEWHEEL) {
    wheel_scroll(hwnd, static_cast<i32>(static_cast<i16>(static_cast<u16>((wparam >> 16) & 0xffff))));
  } else if (message == WM_KILLFOCUS) {
    forget_buttons();
  } else if (message == WM_SETCURSOR && client && hides_cursor()) {
    SetCursor(nullptr);
    return iptr{1};
  } else {
    note_button(message, wparam);
  }
  return std::nullopt;
}

namespace detail {

void Wheel::scroll(i32 delta) {
  if (delta != 0 && rest != 0 && (delta < 0) != (rest < 0)) rest = 0;
  const i64 sum = static_cast<i64>(rest) + static_cast<i64>(delta);
  rest = static_cast<i32>(std::clamp<i64>(sum, INT32_MIN, INT32_MAX));
  const u8 key_now = rest > 0 ? WHEEL_UP : WHEEL_DOWN;
  const i32 notches = rest / WHEEL_DELTA_;
  const usize n = static_cast<usize>(notches < 0 ? -static_cast<i64>(notches) : static_cast<i64>(notches));
  rest %= WHEEL_DELTA_;
  for (usize i = 0; i < n; ++i) {
    if (queue.size() < WHEEL_QUEUE_MAX) queue.push_back(key_now);
  }
}

std::optional<u8> Wheel::poll(u64 ms) {
  if (now) {
    const auto [pressed, until] = *now;
    if (ms < until) return pressed;
    now.reset();
    free_at = until + WHEEL_GAP_MS;
  }
  if (ms >= free_at && !queue.empty()) {
    const u8 next = queue.front();
    queue.pop_front();
    now = std::pair<u8, u64>(next, ms + WHEEL_PULSE_MS);
    return next;
  }
  return std::nullopt;
}

std::optional<SprintMode> parse_sprint_mode(std::string_view s) {
  const std::string v = lowered(s);
  if (v == "click") return SprintMode::Click;
  if (v == "hold" || v == "holdls") return SprintMode::HoldLs;
  if (v == "tap" || v == "tapa") return SprintMode::TapA;
  if (v == "holda") return SprintMode::HoldA;
  return std::nullopt;
}

u32 Sprint::step(bool wanted, Instant now, SprintMode mode) {
  if (!wanted) {
    since.reset();
    return 0;
  }
  if (!since) since = now;
  const auto t = now - *since;
  switch (mode) {
    case SprintMode::Click:
      return t >= SPRINT_DELAY && t < SPRINT_DELAY + SPRINT_CLICK ? LEFT_STICK : 0u;
    case SprintMode::HoldLs:
      return LEFT_STICK;
    case SprintMode::HoldA:
      return A;
    case SprintMode::TapA: {
      const i64 period = std::chrono::duration_cast<std::chrono::microseconds>(SPRINT_TAP_ON + SPRINT_TAP_OFF).count();
      const i64 on = std::chrono::duration_cast<std::chrono::microseconds>(SPRINT_TAP_ON).count();
      const i64 us = std::chrono::duration_cast<std::chrono::microseconds>(t).count();
      return (us < 0 ? 0 : us) % period < on ? A : 0u;
    }
  }
  return 0;
}

std::optional<bool> flag(std::string_view input) {
  const std::string v = lowered(input);
  if (v == "1" || v == "on" || v == "true" || v == "yes") return true;
  if (v == "0" || v == "off" || v == "false" || v == "no") return false;
  return std::nullopt;
}

std::optional<u8> key(std::string_view name) {
  std::string n(trim(name));
  for (char& c : n) c = upper(c);
  if (n.size() == 1) {
    const char c = n[0];
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return static_cast<u8>(c);
  }
  if (n.size() >= 2 && n[0] == '0' && n[1] == 'X') {
    std::string_view hex = std::string_view(n).substr(2);
    if (!hex.empty() && hex.front() == '+') hex.remove_prefix(1);
    if (hex.empty()) return std::nullopt;
    u32 v = 0;
    for (const char c : hex) {
      u32 digit = 0;
      if (c >= '0' && c <= '9') {
        digit = static_cast<u32>(c - '0');
      } else if (c >= 'A' && c <= 'F') {
        digit = static_cast<u32>(c - 'A') + 10;
      } else {
        return std::nullopt;
      }
      v = v * 16 + digit;
      if (v > 0xFF) return std::nullopt;
    }
    if (v == 0 || v >= 255) return std::nullopt;
    return static_cast<u8>(v);
  }
  struct Named {
    std::string_view name;
    u8 vk;
  };
  static constexpr std::array<Named, 18> NAMES = {{
      {"MOUSE1", 1},
      {"MOUSE2", 2},
      {"MOUSE3", 4},
      {"MOUSE4", 5},
      {"MOUSE5", 6},
      {"WHEELUP", WHEEL_UP},
      {"WHEELDOWN", WHEEL_DOWN},
      {"BACKSPACE", 8},
      {"TAB", 9},
      {"ENTER", 13},
      {"SHIFT", 16},
      {"CTRL", 17},
      {"ALT", 18},
      {"ESC", 27},
      {"SPACE", 32},
      {"LEFT", 37},
      {"UP", 38},
      {"RIGHT", 39},
  }};
  for (const Named& named : NAMES) {
    if (n == named.name) return named.vk;
  }
  if (n == "DOWN") return u8{40};
  return std::nullopt;
}

std::expected<Bindings, std::string> parse(std::string_view file) {
  Bindings b;
  usize pos = 0;
  usize number = 0;
  while (pos < file.size()) {
    const usize nl = file.find('\n', pos);
    std::string_view line = file.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
    pos = nl == std::string_view::npos ? file.size() : nl + 1;
    ++number;
    line = trim(line.substr(0, line.find('#')));
    if (line.empty()) continue;
    const auto bad = [&]() { return std::unexpected(std::format("line {}: {}", number, line)); };
    const usize eq = line.find('=');
    if (eq == std::string_view::npos) return bad();
    const std::string_view out = trim(line.substr(0, eq));
    const std::string_view input = line.substr(eq + 1);
    if (ieq(out, "Sensitivity")) {
      const auto v = positive(input);
      if (!v) return bad();
      b.sensitivity = *v;
      continue;
    }
    if (ieq(out, "AimSensitivity")) {
      const auto v = positive(input);
      if (!v) return bad();
      b.aim.sensitivity = *v;
      continue;
    }
    if (ieq(out, "NativeAim")) {
      const auto v = flag(input);
      if (!v) return bad();
      b.aim.native = *v;
      continue;
    }
    if (ieq(out, "MenuMouse")) {
      const auto v = flag(input);
      if (!v) return bad();
      b.aim.menus = *v;
      continue;
    }
    if (ieq(out, "SprintMode")) {
      const auto v = parse_sprint_mode(input);
      if (!v) return bad();
      b.sprint_mode = *v;
      continue;
    }
    if (ieq(out, "InvertY")) {
      const auto v = flag(input);
      if (!v) return bad();
      b.aim.invert_y = *v;
      continue;
    }
    std::vector<u8> keys;
    usize at = 0;
    for (;;) {
      const usize comma = input.find(',', at);
      const auto k = key(input.substr(at, comma == std::string_view::npos ? std::string_view::npos : comma - at));
      if (!k) return bad();
      keys.push_back(*k);
      if (comma == std::string_view::npos) break;
      at = comma + 1;
    }
    if (ieq(out, "Sprint")) {
      b.sprint.insert(b.sprint.end(), keys.begin(), keys.end());
      continue;
    }
    const auto button =
        std::find_if(BUTTONS.begin(), BUTTONS.end(), [out](const ButtonName& n) { return ieq(n.name, out); });
    if (button != BUTTONS.end()) {
      for (const u8 k : keys) b.buttons.emplace_back(k, button->bit);
      continue;
    }
    const auto axis = std::find_if(AXES.begin(), AXES.end(), [out](std::string_view n) { return ieq(n, out); });
    if (axis == AXES.end()) return bad();
    auto& bound = b.axes[static_cast<usize>(axis - AXES.begin())];
    bound.insert(bound.end(), keys.begin(), keys.end());
  }
  return b;
}

bool key_held(std::span<const KeyState> keys, u8 vk) noexcept {
  std::array<u8, 2> sides = {vk, vk};
  if (vk == 0x10) sides = {0xA0, 0xA1};
  if (vk == 0x11) sides = {0xA2, 0xA3};
  if (vk == 0x12) sides = {0xA4, 0xA5};
  for (const KeyState& k : keys) {
    if (k.virtual_key == sides[0] || k.virtual_key == sides[1]) return true;
  }
  return false;
}

void Look::update(std::array<i32, 2> delta, Instant now, Duration elapsed, float sensitivity) {
  if (delta[0] != 0 || delta[1] != 0) last_motion = now;
  if (!last_motion || now - *last_motion >= std::chrono::milliseconds(40)) {
    velocity = {};
    stick = {};
    return;
  }
  const float seconds = (std::max)(std::chrono::duration<float>(elapsed).count(), 0.001f);
  const float weight = 1.0f - std::exp(-seconds / 0.020f);
  // Velocity filtered before it is limited: clamping bursts first loses
  // motion at low frame rates.
  const std::array<float, 2> counts = {static_cast<float>(delta[0]), -static_cast<float>(delta[1])};
  for (usize i = 0; i < 2; ++i) {
    const float target = counts[i] * sensitivity * 0.008f / seconds;
    velocity[i] += weight * (target - velocity[i]);
  }
  const float length = std::hypot(velocity[0], velocity[1]);
  if (length <= 0.001f) {
    stick = {};
  } else {
    // Small movements past the controller's dead zone, direction kept.
    const float gain = (0.24f + 0.76f * (std::min)(length, 1.0f)) / length;
    stick = {velocity[0] * gain, velocity[1] * gain};
  }
}

bool held(std::span<const KeyState> keys, const Inputs& in, u8 vk) noexcept {
  const bool wheel = vk == WHEEL_UP || vk == WHEEL_DOWN;
  if (in.ui && (is_mouse_button(vk) || wheel)) return false;
  if (wheel) return in.wheel_key.has_value() && *in.wheel_key == vk;
  if (is_mouse_button(vk)) return (in.mouse & (1u << vk)) != 0;
  return key_held(keys, vk);
}

PadState pad(const Bindings& b, std::span<const KeyState> keys, const Inputs& in, Sprint& sprint, Instant now) {
  const auto is_held = [&](u8 vk) { return held(keys, in, vk); };
  std::array<float, 10> axes{};
  for (usize i = 0; i < axes.size(); ++i) {
    axes[i] = std::any_of(b.axes[i].begin(), b.axes[i].end(), is_held) ? 1.0f : 0.0f;
  }
  const bool moving = axes[2] != 0.0f || axes[3] != 0.0f || axes[4] != 0.0f || axes[5] != 0.0f;
  const bool sprint_wanted = !in.ui && moving && std::any_of(b.sprint.begin(), b.sprint.end(), is_held);
  const u32 sprint_buttons = sprint.step(sprint_wanted, now, b.sprint_mode);
  u32 buttons = in.ui_pad.buttons;
  for (const auto& [vk, bit] : b.buttons) {
    if (is_held(vk)) buttons |= bit;
  }
  const float look_x = axes[7] - axes[6];
  const float look_y = axes[9] - axes[8];
  PadState out;
  out.buttons = buttons | sprint_buttons;
  out.left_trigger = (std::max)(axes[0], in.ui_pad.left_trigger);
  out.right_trigger = (std::max)(axes[1], in.ui_pad.right_trigger);
  out.left_x = axes[3] - axes[2];
  out.left_y = axes[5] - axes[4];
  // The look keys over the mouse while one is held.
  out.right_x = look_x != 0.0f ? look_x : in.stick[0];
  out.right_y = look_y != 0.0f ? look_y : in.stick[1];
  return out;
}

}  // namespace detail

}  // namespace larp::hle::gameinput::mnk
