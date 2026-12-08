// Native 1:1 mouse aiming for retail b99f876b, and the mouse on the title's
// map and menus (port of larp-hle mouselook.rs; see the header).
//
// Log lines keep the Rust's text; what it wrote into the sentence (an error)
// is a named argument of the record.
#include "larp/hle/mouselook.h"

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/core/log.h"
#include "larp/hle/modules/gameinput.h"
#include "larp/hle/modules/gameinput/menumouse.h"
#include "larp/hle/modules/gameinput/mnk.h"
#include "larp/loader/callhook.h"

#include <windows.h>

namespace larp::hle::mouselook {

namespace {

namespace mm = gameinput::menumouse;
using callhook::Regs;
using detail::ptr_ok;
using mm::UiMode;

constexpr usize PREFERRED = 0x1'4000'0000;
constexpr usize LOOK_PULL = 0x00e4'e3d0;
constexpr std::array<u8, 8> LOOK_PULL_PROLOGUE = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53};
/// The engine's millisecond clock (u32), as `look_pull` reads it.
constexpr usize ENGINE_TIME_MS = 0x0abb'ef40;
constexpr usize UI_FRONTEND_ACTIVE = 0x0984'8c01;
constexpr usize USER_PAUSE = 0x0abb'e2e0;
constexpr usize MENU_PAUSE = 0x0abb'e2e1;
constexpr usize SYS_PAUSE = 0x0744'6278;
constexpr usize LOCAL_PLAYER = 0x0ab5'6e38;
constexpr usize UI_HUD_MGR = 0x0999'abd8;
/// `joaat` hashes of HUD components.
constexpr u32 HUD_QUICK_SELECT = 0x2c79'0e9c;
constexpr u32 HUD_PAUSE_MENU = 0x01c4'6ad2;
constexpr u32 HUD_SHOP_MENU = 0x4ce0'2008;

/// Counts older than this when the look runs again are dropped: the cameras
/// did not run (a map, a cut-scene), and the camera must not jump.
constexpr u64 STALE_US = 100'000;

std::atomic<uptr> g_base{0};
std::atomic<uptr> g_after{0};
std::atomic<u32> g_sens_bits{0};
std::atomic<bool> g_invert_y{false};
std::atomic<bool> g_captured{false};
std::atomic<i32> g_raw_dx{0};
std::atomic<i32> g_raw_dy{0};
/// When the look last ran (µs since start), and the block and counts it
/// took: a second camera blending in within 1.5 ms gets the same counts.
std::atomic<u64> g_last_look_us{0};
struct Latch {
  uptr block = 0;
  u64 us = 0;
  i32 dx = 0;
  i32 dy = 0;
};
std::mutex g_latch_mutex;
Latch g_latch;
/// The window raw input was registered for.
std::atomic<uptr> g_raw_window{0};

/// Active `look_pull` calls on this thread: (real return, block).
thread_local std::vector<std::pair<u64, u64>> t_look_calls;
/// Active `get_map_cam` calls from the map's update on this thread: the
/// real return.
thread_local std::vector<u64> t_map_cam_calls;

u64 now_us() noexcept {
  static const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  return static_cast<u64>(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
}

constexpr u64 sat_sub(u64 a, u64 b) noexcept { return a > b ? a - b : 0; }

/// An unaligned read of title memory.
template <class T>
T rd(u64 at) noexcept {
  T v;
  std::memcpy(&v, reinterpret_cast<const void*>(static_cast<uptr>(at)), sizeof v);
  return v;
}

/// An unaligned write of title memory.
template <class T>
void wr(u64 at, T v) noexcept {
  std::memcpy(reinterpret_cast<void*>(static_cast<uptr>(at)), &v, sizeof v);
}

/// A title function at `at`.
template <class F>
F* title_fn(u64 at) noexcept {
  return reinterpret_cast<F*>(static_cast<uptr>(at));
}

void install_menus(uptr base);

/// The counts for one run of the look on `block`.
std::pair<i32, i32> take_delta(uptr block) {
  const u64 now = now_us();
  const u64 last = g_last_look_us.exchange(now, std::memory_order_relaxed);
  if (!g_captured.load(std::memory_order_relaxed) || radial_wheel_active() || sat_sub(now, last) > STALE_US) {
    g_raw_dx.store(0, std::memory_order_relaxed);
    g_raw_dy.store(0, std::memory_order_relaxed);
    return {0, 0};
  }
  const std::lock_guard lock(g_latch_mutex);
  if (g_latch.block != 0 && block != g_latch.block && sat_sub(now, g_latch.us) < 1'500) {
    return {g_latch.dx, g_latch.dy};
  }
  const i32 dx = g_raw_dx.exchange(0, std::memory_order_acq_rel);
  const i32 dy = g_raw_dy.exchange(0, std::memory_order_acq_rel);
  g_latch = Latch{block, now, dx, dy};
  return {dx, dy};
}

void look_entered(Regs* regs) {
  const u64 block = regs->rcx;
  if (!ptr_ok(block)) return;
  t_look_calls.emplace_back(regs->ret, block);
  regs->ret = g_after.load(std::memory_order_relaxed);
}

void look_returned(u64 /*rax*/, u64* slot) {
  if (t_look_calls.empty()) std::abort();
  const auto [ret, block] = t_look_calls.back();
  t_look_calls.pop_back();
  *slot = ret;
  const auto [dx, dy] = take_delta(static_cast<uptr>(block));
  if (dx == 0 && dy == 0) return;
  const uptr base = g_base.load(std::memory_order_relaxed);
  const float sens = std::bit_cast<float>(g_sens_bits.load(std::memory_order_relaxed));
  // `block` is the live `LookInputBlock` the look just filled; the engine
  // clock lies in the image's data.
  const float sx = detail::zoom_scale(rd<float>(block + 0x30));
  const float sy = detail::zoom_scale(rd<float>(block + 0x34));
  const std::array<float, 2> d =
      detail::look_deltas(dx, dy, sens, sx, sy, g_invert_y.load(std::memory_order_relaxed));
  const float h = rd<float>(block);
  const float p = rd<float>(block + 0x04);
  wr<float>(block, std::isfinite(h) ? h + d[0] : d[0]);
  wr<float>(block + 0x04, std::isfinite(p) ? p + d[1] : d[1]);
  // As a pad's look would leave it: the input fresh, now.
  const u32 now_ms = rd<u32>(base + ENGINE_TIME_MS);
  wr<float>(block + 0x8c, 1.0f);
  wr<u32>(block + 0x90, now_ms);
  wr<u8>(block + 0x94, 1);
}

void register_raw(void* hwnd) {
  // The mouse (generic desktop page, usage 2), its messages to `hwnd`.
  RAWINPUTDEVICE rid{};
  rid.usUsagePage = 0x01;
  rid.usUsage = 0x02;
  rid.dwFlags = 0;
  rid.hwndTarget = static_cast<HWND>(hwnd);
  if (RegisterRawInputDevices(&rid, 1, static_cast<UINT>(sizeof(RAWINPUTDEVICE))) == 0) {
    const u32 code = GetLastError();
    LARP_LOG(Warn, "mouselook", "mouse aiming: raw mouse input not registered", log_arg("error", code));
  } else {
    LARP_LOG(Info, "mouselook", "mouse aiming: raw mouse input registered on the game window");
  }
}

void raw_input(iptr lparam) {
  // A buffer as large as a mouse's RAWINPUT (48 bytes on x64).
  alignas(8) std::array<u8, 64> buf{};
  static_assert(sizeof(RAWINPUT) <= 64);
  UINT size = static_cast<UINT>(buf.size());
  const UINT read = GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, buf.data(), &size,
                                    static_cast<UINT>(sizeof(RAWINPUTHEADER)));
  if (read == static_cast<UINT>(-1) || read < sizeof(RAWINPUTHEADER)) return;
  RAWINPUT raw{};
  std::memcpy(&raw, buf.data(), sizeof raw);
  if (raw.header.dwType != RIM_TYPEMOUSE) return;
  // Relative motion only (a tablet's absolute positions are left out).
  if ((raw.data.mouse.usFlags & static_cast<USHORT>(MOUSE_MOVE_ABSOLUTE)) == 0) {
    g_raw_dx.fetch_add(static_cast<i32>(raw.data.mouse.lLastX), std::memory_order_relaxed);
    g_raw_dy.fetch_add(static_cast<i32>(raw.data.mouse.lLastY), std::memory_order_relaxed);
  }
}

struct HudTable {
  u64 entries;
  usize count;
};

/// The HUD manager's table, where it reads. `base` is the image of BUILD.
std::optional<HudTable> hud_table(uptr base) noexcept {
  const u64 mgr = rd<u64>(base + UI_HUD_MGR);
  if (!ptr_ok(mgr)) return std::nullopt;
  const u64 entries = rd<u64>(mgr + 0x20);
  const usize count = rd<u16>(mgr + 0x28);
  if (count < 1 || count > 4096 || !ptr_ok(entries)) return std::nullopt;
  return HudTable{entries, count};
}

u8 image_byte(uptr base, usize rva) noexcept { return rd<u8>(base + rva); }

}  // namespace

namespace detail {

float effective_sensitivity(std::optional<float> sensitivity) noexcept {
  const float s = sensitivity && std::isfinite(*sensitivity) && *sensitivity > 0.0f ? *sensitivity : DEFAULT_SENS;
  return std::clamp(s, 0.00005f, 0.05f);
}

float zoom_scale(float z) noexcept { return std::isfinite(z) && z >= 0.02f && z <= 2.0f ? z : 1.0f; }

std::array<float, 2> look_deltas(i32 dx, i32 dy, float sens, float sx, float sy, bool invert_y) noexcept {
  const float dh = -static_cast<float>(dx) * sens * sx;
  const float dp = (invert_y ? static_cast<float>(dy) : -static_cast<float>(dy)) * sens * sy;
  return {dh, dp};
}

bool hud_comp_visible(uptr base, u64 entries, usize count, u32 hash) noexcept {
  usize lo = 0;
  usize hi = count;
  while (lo < hi) {
    const usize mid = lo + (hi - lo) / 2;
    const u64 entry = entries + static_cast<u64>(mid) * 16;
    const u32 entry_hash = rd<u32>(entry);
    if (entry_hash < hash) {
      lo = mid + 1;
    } else if (entry_hash > hash) {
      hi = mid;
    } else {
      // Pointers checked before each read.
      const u64 comp = rd<u64>(entry + 8);
      if (!ptr_ok(comp)) return false;
      const u64 vtbl = rd<u64>(comp);
      if (!ptr_ok(vtbl) || rd<u64>(vtbl + 0x28) != static_cast<u64>(base + HUD_STD_STATE_VFN)) return false;
      if (rd<u8>(comp + 0x3a) != 2 || rd<u16>(comp + 0x38) != 0) return false;
      const u32 vis = rd<u32>(comp + 0x34);
      return (vis & 2) != 0 || (vis & 1) == 0;
    }
  }
  return false;
}

}  // namespace detail

bool installed() noexcept { return g_base.load(std::memory_order_acquire) != 0; }

void install_for(std::string_view blake3_hex, uptr base) {
  const std::optional<gameinput::mnk::AimSettings> aim = gameinput::mnk::aim_settings();
  if (!aim) return;
  if (!aim->native) {
    LARP_LOG(Info, "mouselook", "mouse aiming: through the right stick (NativeAim = 0)");
    return;
  }
  if (blake3_hex != BUILD) {
    LARP_LOG(Info, "mouselook", "mouse aiming: through the right stick (no look hook for this build)");
    return;
  }
  install(base, aim->sensitivity, aim->invert_y, aim->menus);
}

void install(uptr base, std::optional<float> sensitivity, bool invert_y, bool menus) {
  const float sens = detail::effective_sensitivity(sensitivity);
  g_sens_bits.store(std::bit_cast<u32>(sens), std::memory_order_relaxed);
  g_invert_y.store(invert_y, std::memory_order_relaxed);
  const Result<uptr> stub = callhook::after_stub(look_returned);
  if (!stub) {
    LARP_LOG(Warn, "mouselook", "mouse aiming: not in, its return stub was not made",
             log_arg("error", errc_text(stub.error().code)));
    return;
  }
  g_after.store(*stub, std::memory_order_relaxed);
  g_base.store(base, std::memory_order_release);
  // `hook_entry` compares the prologue first.
  const Result<void> hooked = callhook::hook_entry(base + LOOK_PULL, LOOK_PULL_PROLOGUE, look_entered);
  if (hooked) {
    const std::string at = std::format("{:#x}", PREFERRED + LOOK_PULL);
    LARP_LOG(Info, "mouselook",
             "mouse aiming: 1:1 through the title's look (released on its menus, F10 and the weapon wheel)",
             log_arg("at", at), log_arg("sensitivity", sens), log_arg("invert_y", invert_y));
    if (menus) install_menus(base);
  } else {
    g_base.store(0, std::memory_order_release);
    LARP_LOG(Warn, "mouselook", "mouse aiming: not in, the look's entry is not the code expected",
             log_arg("error", errc_text(hooked.error().code)));
  }
}

bool captured() noexcept { return g_captured.load(std::memory_order_relaxed); }

void set_captured(void* hwnd, bool on) {
  const bool was = g_captured.exchange(on, std::memory_order_relaxed);
  if (!on) {
    g_raw_dx.store(0, std::memory_order_relaxed);
    g_raw_dy.store(0, std::memory_order_relaxed);
    if (was) ClipCursor(nullptr);  // releases the clip
    return;
  }
  const HWND window = static_cast<HWND>(hwnd);
  RECT rect{};
  if (GetClientRect(window, &rect) == 0) return;
  POINT tl{rect.left, rect.top};
  POINT br{rect.right, rect.bottom};
  if (ClientToScreen(window, &tl) == 0 || ClientToScreen(window, &br) == 0 || br.x - tl.x <= 4 || br.y - tl.y <= 4) {
    return;
  }
  const RECT clip{tl.x + 1, tl.y + 1, br.x - 1, br.y - 1};
  ClipCursor(&clip);
}

void window_message(void* hwnd, u32 message, iptr lparam) {
  if (!installed() || hwnd == nullptr) return;
  // The window with the focus (the title's or the one shown in), on its own
  // thread; again only when the focus moves to another of ours.
  const uptr window = reinterpret_cast<uptr>(hwnd);
  if (GetForegroundWindow() == static_cast<HWND>(hwnd) &&
      g_raw_window.exchange(window, std::memory_order_relaxed) != window) {
    register_raw(hwnd);
  }
  if (message == WM_INPUT && g_captured.load(std::memory_order_relaxed)) raw_input(lparam);
}

bool radial_wheel_active() {
  const uptr base = g_base.load(std::memory_order_acquire);
  if (base == 0 || map_active()) return false;
  // The base is set only for the image of BUILD.
  if (image_byte(base, UI_FRONTEND_ACTIVE) != 0 || image_byte(base, USER_PAUSE) != 0 ||
      image_byte(base, MENU_PAUSE) != 0 || image_byte(base, SYS_PAUSE) != 0 || rd<u64>(base + LOCAL_PLAYER) == 0) {
    return false;
  }
  const std::optional<HudTable> table = hud_table(base);
  if (!table) return false;
  if (detail::hud_comp_visible(base, table->entries, table->count, HUD_PAUSE_MENU) ||
      detail::hud_comp_visible(base, table->entries, table->count, HUD_SHOP_MENU)) {
    return false;
  }
  return detail::hud_comp_visible(base, table->entries, table->count, HUD_QUICK_SELECT);
}

std::optional<std::string_view> menu_or_paused() {
  const uptr base = g_base.load(std::memory_order_acquire);
  if (base == 0) return std::nullopt;
  if (map_active()) return std::string_view("map");
  // The base is set only for the image of BUILD.
  if (image_byte(base, UI_FRONTEND_ACTIVE) != 0) return std::string_view("frontend");
  if (image_byte(base, USER_PAUSE) != 0) return std::string_view("user_pause");
  if (image_byte(base, MENU_PAUSE) != 0) return std::string_view("menu_pause");
  if (image_byte(base, SYS_PAUSE) != 0) return std::string_view("sys_pause");
  if (rd<u64>(base + LOCAL_PLAYER) == 0) return std::string_view("no_local_player");
  if (const std::optional<HudTable> table = hud_table(base); table) {
    if (detail::hud_comp_visible(base, table->entries, table->count, HUD_PAUSE_MENU)) {
      return std::string_view("pause_menu");
    }
    if (detail::hud_comp_visible(base, table->entries, table->count, HUD_SHOP_MENU)) {
      return std::string_view("shop_menu");
    }
    if (detail::hud_comp_visible(base, table->entries, table->count, HUD_QUICK_SELECT)) return std::nullopt;
  }
  return std::nullopt;
}

// ---- The map (Darner's map hooks) ----

namespace {

constexpr usize MAP_MGR = 0x074f'c260;
constexpr usize MAP_INPUT_HANDLER_VTABLE = 0x061b'ae50;
constexpr usize MAP_UPDATE_ENTRY = 0x0232'2ea0;
constexpr std::array<u8, 8> MAP_UPDATE_PROLOGUE = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54};
constexpr usize MAP_BIND_INPUT = 0x0232'3df0;
constexpr std::array<u8, 7> MAP_BIND_PROLOGUE = {0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x40};
constexpr usize MAP_UNBIND_INPUT = 0x0232'2a20;
constexpr std::array<u8, 5> MAP_UNBIND_PROLOGUE = {0x56, 0x48, 0x83, 0xec, 0x20};
constexpr std::array<u8, 10> MAP_UNBIND_CHECK = {0x56, 0x48, 0x83, 0xec, 0x20, 0x48, 0x83, 0x79, 0x48, 0x00};
constexpr usize MAP_DTOR_ENTRY = 0x0232'2dc0;
constexpr std::array<u8, 6> MAP_DTOR_PROLOGUE = {0x56, 0x57, 0x48, 0x83, 0xec, 0x28};
constexpr usize MAP_GET_CAM_SITE = 0x0232'2ec3;
constexpr usize MAP_GET_CAM_TARGET = 0x0232'4020;
constexpr usize MAP_CENTER_CURSOR_SITE = 0x0232'3392;
constexpr usize MAP_ADD_TARGET_DELTA = 0x022d'aac0;
constexpr std::array<u8, 5> MAP_ADD_TARGET_DELTA_PROLOGUE = {0x56, 0x48, 0x83, 0xec, 0x60};
constexpr usize MAP_ZOOM_STEP_PIVOT = 0x022d'af20;
constexpr std::array<u8, 12> MAP_ZOOM_STEP_PIVOT_PROLOGUE = {0x48, 0x83, 0xec, 0x28, 0x48, 0x83,
                                                             0xb9, 0xc0, 0x01, 0x00, 0x00, 0x00};
constexpr usize MAP_SCREEN_NORM_TO_WORLD = 0x022d'a8c0;
constexpr std::array<u8, 8> MAP_SCREEN_NORM_TO_WORLD_PROLOGUE = {0x56, 0x48, 0x83, 0xec, 0x30, 0x48, 0x89, 0xce};
constexpr usize MAP_SET_INTERIOR_MODE = 0x022d'a980;
constexpr std::array<u8, 8> MAP_SET_INTERIOR_MODE_PROLOGUE = {0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48};
constexpr usize MAP_ON_DRAG_POST = 0x022c'9be0;
constexpr std::array<u8, 8> MAP_ON_DRAG_POST_PROLOGUE = {0x56, 0x48, 0x83, 0xec, 0x40, 0xc4, 0xe2, 0x79};
constexpr usize MAP_SET_CURSOR_NORM = 0x0232'46d0;
constexpr std::array<u8, 8> MAP_SET_CURSOR_NORM_PROLOGUE = {0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x50, 0xc5};
constexpr usize MAP_INIT_CURSOR = 0x0232'4060;
constexpr std::array<u8, 8> MAP_INIT_CURSOR_PROLOGUE = {0x56, 0x57, 0x48, 0x83, 0xec, 0x48, 0x48, 0x89};
constexpr usize MAP_SET_CURSOR_ACTIVE = 0x0232'40c0;
constexpr std::array<u8, 8> MAP_SET_CURSOR_ACTIVE_PROLOGUE = {0x48, 0x81, 0xc1, 0x59, 0x01, 0x00, 0x00, 0x45};
constexpr usize MAP_MARK_PANNED = 0x0232'4120;
constexpr std::array<u8, 8> MAP_MARK_PANNED_PROLOGUE = {0x38, 0x91, 0x5b, 0x01, 0x00, 0x00, 0x75, 0x01};
constexpr usize MAP_MGR_RESET_IDLE = 0x022d'dfc0;
constexpr std::array<u8, 8> MAP_MGR_RESET_IDLE_PROLOGUE = {0xc7, 0x81, 0xb8, 0x04, 0x00, 0x00, 0x00, 0x00};
/// The map counts as open this long after its handler last updated.
constexpr u64 MAP_UPDATE_STALE_US = 250'000;
/// Map drag: Darner's default 2.5, at which the map follows the cursor 1:1.
constexpr float MAP_DRAG_SENS = 2.5f;

std::atomic<uptr> g_map_cam_after{0};
std::atomic<uptr> g_live_map_handler{0};
std::atomic<uptr> g_live_map_cam{0};
std::atomic<u64> g_last_map_update_us{0};
std::atomic<bool> g_map_hooked{false};
std::atomic<bool> g_map_zoom_hooked{false};
std::atomic<bool> g_map_helpers_ok{false};
std::atomic<bool> g_map_raycast_ok{false};
std::atomic<bool> g_logged_map{false};
/// The menus' and the map's mouse is on (`MenuMouse`, its hooks tried).
std::atomic<bool> g_menus_on{false};

/// Four floats on 16 bytes, as the title's vector arguments are.
struct alignas(16) Vec4 {
  float v[4];
};

std::optional<u64> widget_from_holder(u64 holder) noexcept {
  if (!ptr_ok(holder)) return std::nullopt;
  // A widget holder (`0x14530dc70` reads `+0x10`).
  const u64 w = rd<u64>(holder + 0x10);
  if (!ptr_ok(w)) return std::nullopt;
  return w;
}

bool widget_visible(u64 w) noexcept {
  if (!ptr_ok(w)) return false;
  // An `fwuiWidget`; as `0x14530e200` reads its visibility.
  return ptr_ok(rd<u64>(w)) && (rd<u32>(w + 0x148) & 0x400) == 0 && rd<u8>(w + 0x153) == 1 && rd<u8>(w + 0x155) == 1;
}

bool map_handler_bound(uptr base, u64 handler) noexcept {
  if (base == 0 || !ptr_ok(handler)) return false;
  // The handler's vtable, its behaviour active (`+0x3c`) and its input bound
  // (`+0x48`).
  return rd<u64>(handler) == static_cast<u64>(base + MAP_INPUT_HANDLER_VTABLE) && rd<u8>(handler + 0x3c) != 0 &&
         ptr_ok(rd<u64>(handler + 0x48));
}

bool map_active_at(uptr base, u64 handler, u64 cam, bool recent) noexcept {
  // The handler checked first; the camera a visible widget with a viewport.
  if (!recent || !map_handler_bound(base, handler)) return false;
  if (!(ptr_ok(cam) && (cam & 0x0f) == 0)) {
    const std::optional<u64> held = widget_from_holder(rd<u64>(handler + 0x30));
    if (!held) return false;
    cam = *held;
  }
  return widget_visible(cam) && ptr_ok(rd<u64>(cam + 0x1c0));
}

void forget_map() noexcept {
  g_live_map_handler.store(0, std::memory_order_release);
  g_live_map_cam.store(0, std::memory_order_release);
  g_last_map_update_us.store(0, std::memory_order_release);
  mm::set_map_cursor_active(false);
}

u64 stamp_now() noexcept {
  const u64 now = now_us();
  return now == 0 ? 1 : now;
}

void map_update_entered(Regs* regs) {
  const u64 handler = regs->rcx;
  const uptr base = g_base.load(std::memory_order_acquire);
  if (base == 0 || !ptr_ok(handler) || rd<u64>(handler) != static_cast<u64>(base + MAP_INPUT_HANDLER_VTABLE)) return;
  if (map_handler_bound(base, handler)) {
    g_live_map_handler.store(static_cast<uptr>(handler), std::memory_order_release);
    g_last_map_update_us.store(stamp_now(), std::memory_order_release);
  } else if (g_live_map_handler.load(std::memory_order_relaxed) == static_cast<uptr>(handler)) {
    forget_map();
  }
}

void map_bind_entered(Regs* regs) {
  const u64 handler = regs->rcx;
  const uptr base = g_base.load(std::memory_order_acquire);
  if (!map_handler_bound(base, handler)) return;
  g_live_map_handler.store(static_cast<uptr>(handler), std::memory_order_release);
  g_last_map_update_us.store(stamp_now(), std::memory_order_release);
  const std::optional<u64> cam = widget_from_holder(rd<u64>(handler + 0x30));
  if (cam && (*cam & 0x0f) == 0) g_live_map_cam.store(static_cast<uptr>(*cam), std::memory_order_release);
}

void map_unbound(Regs* regs) {
  const uptr handler = static_cast<uptr>(regs->rcx);
  if (handler != 0 && g_live_map_handler.load(std::memory_order_acquire) == handler) forget_map();
}

/// The map re-centres its cursor (the call of MAP_SET_CURSOR_NORM at
/// MAP_CENTER_CURSOR_SITE): to the mouse's, while the mouse has the map.
void map_center_cursor_before(Regs* regs) {
  if (ui_mode() != UiMode::Map || !mm::map_cursor_active()) return;
  const uptr base = g_base.load(std::memory_order_acquire);
  if (base == 0 || !ptr_ok(regs->rcx) || !ptr_ok(regs->rdx)) return;
  // `rdx` the call's cursor buffer (four floats on its stack).
  wr<std::array<float, 2>>(regs->rdx, mm::cursor_norm());
  if (g_map_helpers_ok.load(std::memory_order_relaxed) && rd<u8>(regs->rcx + 0x159) == 0) {
    title_fn<void(u64, u8)>(base + MAP_SET_CURSOR_ACTIVE)(regs->rcx, 1);
  }
}

void map_get_cam_before(Regs* regs) {
  t_map_cam_calls.push_back(regs->ret);
  regs->ret = g_map_cam_after.load(std::memory_order_relaxed);
}

void ensure_map_cursor(uptr base, u64 handler) {
  if (!g_map_helpers_ok.load(std::memory_order_relaxed)) return;
  // A live handler on the map's thread; as the title starts its cursor.
  if (rd<u8>(handler + 0x159) == 0) {
    title_fn<void(u64)>(base + MAP_INIT_CURSOR)(handler);
    title_fn<void(u64, u8)>(base + MAP_SET_CURSOR_ACTIVE)(handler, 1);
  }
}

void after_pan_or_zoom(uptr base, u64 handler, u64 cam) {
  if (!g_map_helpers_ok.load(std::memory_order_relaxed)) return;
  // Live handler and camera; the helpers' prologues checked.
  wr<u8>(cam + 0x48b, 2);
  title_fn<void(u64)>(base + MAP_ON_DRAG_POST)(cam);
  const u64 mgr = rd<u64>(base + MAP_MGR);
  if (ptr_ok(mgr)) title_fn<void(u64)>(base + MAP_MGR_RESET_IDLE)(mgr);
  title_fn<void(u64, u8)>(base + MAP_MARK_PANNED)(handler, 1);
}

void cancel_pan_lerp(u64 cam) noexcept {
  if (rd<u32>(cam + 0x350) != 0) {
    wr<u32>(cam + 0x350, 0);
    wr<u32>(cam + 0x478, 0);
  }
}

/// A drag as the world's motion under the cursor: both cursor points cast
/// onto the map's plane.
std::optional<std::array<float, 2>> drag_world_delta(uptr base, u64 cam, const mm::DragStep& step) {
  if (!g_map_raycast_ok.load(std::memory_order_relaxed) || step.prev_norm == step.cur_norm) return std::nullopt;
  const auto safe = [](const std::array<float, 2>& p) {
    return p[0] >= 0.02f && p[0] <= 0.98f && p[1] >= 0.12f && p[1] <= 0.98f;
  };
  std::array<float, 2> a = step.prev_norm;
  std::array<float, 2> b = step.cur_norm;
  if (!(safe(a) && safe(b))) {
    const float dx = std::clamp(step.cur_norm[0] - step.prev_norm[0], -0.8f, 0.8f);
    const float dy = std::clamp(step.cur_norm[1] - step.prev_norm[1], -0.7f, 0.7f);
    a = {0.5f - 0.5f * dx, 0.5f - 0.5f * dy};
    b = {0.5f + 0.5f * dx, 0.5f + 0.5f * dy};
  }
  // A live camera; the cast's prologue checked.
  const u64 viewport = rd<u64>(cam + 0x1c0);
  const float plane = rd<float>(cam + 0x308);
  if (!ptr_ok(viewport) || !std::isfinite(plane)) return std::nullopt;
  const auto to_world = title_fn<u8(u64, const float*, float, float*)>(base + MAP_SCREEN_NORM_TO_WORLD);
  const Vec4 pa{{a[0], a[1], 0.0f, 0.0f}};
  const Vec4 pb{{b[0], b[1], 0.0f, 0.0f}};
  const float nan = std::numeric_limits<float>::quiet_NaN();
  Vec4 wa{{nan, nan, nan, nan}};
  Vec4 wb{{nan, nan, nan, nan}};
  if (to_world(viewport, pa.v, plane, wa.v) == 0 || to_world(viewport, pb.v, plane, wb.v) == 0) return std::nullopt;
  const float k = MAP_DRAG_SENS / 2.5f;
  const float dx = (wa.v[0] - wb.v[0]) * k;
  const float dy = (wa.v[1] - wb.v[1]) * k;
  if (std::isfinite(dx) && std::isfinite(dy) && (dx != 0.0f || dy != 0.0f) && std::hypot(dx, dy) <= 8'000.0f) {
    return std::array<float, 2>{dx, dy};
  }
  return std::nullopt;
}

void map_cam_returned(u64 rax, u64* slot) {
  if (t_map_cam_calls.empty()) std::abort();
  const u64 ret = t_map_cam_calls.back();
  t_map_cam_calls.pop_back();
  *slot = ret;
  const uptr base = g_base.load(std::memory_order_acquire);
  const u64 handler = g_live_map_handler.load(std::memory_order_acquire);
  const u64 cam = rax;
  // Pointers checked before the map's state is read.
  if (base == 0 || !ptr_ok(cam) || (cam & 0x0f) != 0 || !map_active_at(base, handler, cam, true)) {
    (void)mm::take_drag();
    (void)mm::take_zoom_wheel();
    return;
  }
  g_live_map_cam.store(static_cast<uptr>(cam), std::memory_order_release);
  g_last_map_update_us.store(stamp_now(), std::memory_order_release);
  if (!g_logged_map.exchange(true, std::memory_order_relaxed)) {
    LARP_LOG(Info, "mouselook", "menu mouse: the map is open, its cursor follows the mouse");
  }
  if (ui_mode() != UiMode::Map) {
    (void)mm::take_drag();
    (void)mm::take_zoom_wheel();
    return;
  }
  // Opening: what is queued waits.
  if (rd<u32>(cam + 0x450) != 0) return;
  const std::optional<mm::DragStep> drag = mm::take_drag();
  const i32 wheel = mm::take_zoom_wheel();
  const bool follow = mm::map_cursor_active();
  if (!follow && !drag && wheel == 0) return;
  // Handler and camera live on this, the map's, thread; every function
  // called had its prologue checked at install.
  const bool helpers = g_map_helpers_ok.load(std::memory_order_relaxed);
  if (follow && helpers) {
    ensure_map_cursor(base, handler);
    // Not locked onto a blip or pulled toward one while the mouse points.
    wr<u8>(cam + 0x48b, 2);
    const std::array<float, 2> norm = mm::cursor_norm();
    title_fn<void(u64, const float*)>(base + MAP_SET_CURSOR_NORM)(handler, norm.data());
    title_fn<void(u64, u8)>(base + MAP_SET_CURSOR_ACTIVE)(handler, 1);
  }
  if (drag) {
    ensure_map_cursor(base, handler);
    cancel_pan_lerp(cam);
    std::array<float, 2> delta{};
    if (const auto world = drag_world_delta(base, cam, *drag); world) {
      delta = *world;
    } else {
      const float heading = rd<float>(cam + 0x238);
      const float zoom = rd<float>(cam + 0x314);
      delta = detail::drag_pixels_delta(drag->dx_px, drag->dy_px, heading, zoom);
    }
    if (std::isfinite(delta[0]) && std::isfinite(delta[1]) && (delta[0] != 0.0f || delta[1] != 0.0f)) {
      const Vec4 d{{delta[0], delta[1], 0.0f, 0.0f}};
      (void)title_fn<u8(u64, const float*)>(base + MAP_ADD_TARGET_DELTA)(cam, d.v);
      after_pan_or_zoom(base, handler, cam);
    }
  }
  if (wheel != 0 && g_map_zoom_hooked.load(std::memory_order_relaxed)) {
    ensure_map_cursor(base, handler);
    cancel_pan_lerp(cam);
    if (rd<u8>(cam + 0x3cc) != 0) {
      // An interior's map: out of it on a wheel down (unless the title locks it).
      const u64 mgr = rd<u64>(base + MAP_MGR);
      const bool locked = ptr_ok(mgr) && rd<u8>(mgr + 0x486) != 0;
      if (wheel < 0 && !locked && helpers) {
        title_fn<void(u64, u8, u8)>(base + MAP_SET_INTERIOR_MODE)(cam, 0, 1);
        title_fn<void(u64, u8)>(base + MAP_SET_CURSOR_ACTIVE)(handler, 1);
        after_pan_or_zoom(base, handler, cam);
      }
    } else {
      const float factor = std::pow(1.24f, std::clamp(static_cast<float>(wheel) / 120.0f, -12.0f, 12.0f));
      if (std::isfinite(factor) && factor > 0.0f) {
        const std::array<float, 2> at = mm::cursor_norm();
        const Vec4 pivot{{at[0], at[1], 0.0f, 0.0f}};
        (void)title_fn<u8(u64, float, const float*)>(base + MAP_ZOOM_STEP_PIVOT)(cam, factor, pivot.v);
        after_pan_or_zoom(base, handler, cam);
      }
    }
  }
}

/// The map's hooks, after the look's. As install(): the
/// image of BUILD before the title runs; each entry's prologue (or call
/// site's target) is compared first.
void install_menus(uptr base) {
  g_menus_on.store(true, std::memory_order_release);
  const auto same = [base](usize rva, std::span<const u8> bytes) {
    return std::memcmp(reinterpret_cast<const void*>(base + rva), bytes.data(), bytes.size()) == 0;
  };
  if (const Result<void> update = callhook::hook_entry(base + MAP_UPDATE_ENTRY, MAP_UPDATE_PROLOGUE, map_update_entered);
      update) {
    const Result<void> bind = callhook::hook_entry(base + MAP_BIND_INPUT, MAP_BIND_PROLOGUE, map_bind_entered);
    const Result<void> unbind = same(MAP_UNBIND_INPUT, MAP_UNBIND_CHECK)
                                    ? callhook::hook_entry(base + MAP_UNBIND_INPUT, MAP_UNBIND_PROLOGUE, map_unbound)
                                    : Result<void>{};
    const Result<void> dtor = callhook::hook_entry(base + MAP_DTOR_ENTRY, MAP_DTOR_PROLOGUE, map_unbound);
    const Result<void>& first = !bind ? bind : (!unbind ? unbind : dtor);
    if (!first) {
      LARP_LOG(Warn, "mouselook",
               "menu mouse: a map hook is not in (error); the map may keep the mouse a moment longer",
               log_arg("error", errc_text(first.error().code)));
    }
    g_map_hooked.store(true, std::memory_order_release);
  } else {
    LARP_LOG(Warn, "mouselook", "menu mouse: no map (its update is not the code expected: error)",
             log_arg("error", errc_text(update.error().code)));
  }
  if (g_map_hooked.load(std::memory_order_relaxed) && same(MAP_ADD_TARGET_DELTA, MAP_ADD_TARGET_DELTA_PROLOGUE)) {
    if (const Result<uptr> stub = callhook::after_stub(map_cam_returned); stub) {
      g_map_cam_after.store(*stub, std::memory_order_relaxed);
      const Result<void> cam =
          callhook::redirect_call(base + MAP_GET_CAM_SITE, base + MAP_GET_CAM_TARGET, map_get_cam_before);
      if (cam) {
        g_map_zoom_hooked.store(same(MAP_ZOOM_STEP_PIVOT, MAP_ZOOM_STEP_PIVOT_PROLOGUE), std::memory_order_release);
        g_map_raycast_ok.store(same(MAP_SCREEN_NORM_TO_WORLD, MAP_SCREEN_NORM_TO_WORLD_PROLOGUE),
                               std::memory_order_release);
        const bool helpers = same(MAP_SET_INTERIOR_MODE, MAP_SET_INTERIOR_MODE_PROLOGUE) &&
                             same(MAP_ON_DRAG_POST, MAP_ON_DRAG_POST_PROLOGUE) &&
                             same(MAP_SET_CURSOR_NORM, MAP_SET_CURSOR_NORM_PROLOGUE) &&
                             same(MAP_INIT_CURSOR, MAP_INIT_CURSOR_PROLOGUE) &&
                             same(MAP_SET_CURSOR_ACTIVE, MAP_SET_CURSOR_ACTIVE_PROLOGUE) &&
                             same(MAP_MARK_PANNED, MAP_MARK_PANNED_PROLOGUE) &&
                             same(MAP_MGR_RESET_IDLE, MAP_MGR_RESET_IDLE_PROLOGUE);
        g_map_helpers_ok.store(helpers, std::memory_order_release);
        if (helpers) {
          const Result<void> center = callhook::redirect_call(base + MAP_CENTER_CURSOR_SITE,
                                                              base + MAP_SET_CURSOR_NORM, map_center_cursor_before);
          if (!center) {
            LARP_LOG(Warn, "mouselook", "menu mouse: the map's cursor re-centring is not hooked (error)",
                     log_arg("error", errc_text(center.error().code)));
          }
        }
        LARP_LOG(Info, "mouselook", "menu mouse: map cursor, drag and wheel zoom hooked",
                 log_arg("zoom", map_zoom_hooked()),
                 log_arg("raycast", g_map_raycast_ok.load(std::memory_order_relaxed)), log_arg("helpers", helpers));
      } else {
        LARP_LOG(Warn, "mouselook", "menu mouse: no map drag (its call is not the code expected: error)",
                 log_arg("error", errc_text(cam.error().code)));
      }
    } else {
      LARP_LOG(Warn, "mouselook", "menu mouse: no map drag (no return stub: error)",
               log_arg("error", errc_text(stub.error().code)));
    }
  }
}

}  // namespace

UiMode ui_mode() {
  if (!g_menus_on.load(std::memory_order_relaxed) || gameinput::f10_open()) return UiMode::None;
  if (map_active()) return UiMode::Map;
  return menu_or_paused().has_value() ? UiMode::Menu : UiMode::None;
}

bool map_zoom_hooked() noexcept { return g_map_zoom_hooked.load(std::memory_order_relaxed); }

bool map_active() {
  const uptr base = g_base.load(std::memory_order_acquire);
  if (base == 0 || !g_map_hooked.load(std::memory_order_relaxed)) return false;
  const u64 last = g_last_map_update_us.load(std::memory_order_acquire);
  const bool recent = last != 0 && sat_sub(now_us(), last) <= MAP_UPDATE_STALE_US;
  return map_active_at(base, g_live_map_handler.load(std::memory_order_acquire),
                       g_live_map_cam.load(std::memory_order_acquire), recent);
}

namespace detail {

std::array<float, 2> drag_pixels_delta(i32 dx, i32 dy, float heading_deg, float zoom) noexcept {
  const float u = -static_cast<float>(dx);
  const float v = static_cast<float>(dy);
  const float z = std::isfinite(zoom) && zoom > 0.05f ? zoom : 1.0f;
  float s = 0.0f;
  float c = 1.0f;
  if (std::isfinite(heading_deg)) {
    const float radians = heading_deg * (std::numbers::pi_v<float> / 180.0f);
    s = std::sin(radians);
    c = std::cos(radians);
  }
  const float k = MAP_DRAG_SENS / z;
  return {(u * c + v * s) * k, (v * c - u * s) * k};
}

}  // namespace detail

}  // namespace larp::hle::mouselook
