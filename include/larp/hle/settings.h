// The layer's settings for the title (`game::settings`): the settings file
// beside the saves, and the values it gives put into the title's settings
// blocks at the title's own points (port of larp-hle settings.rs).
//
// How a value reaches the title: at the entry of every
// `frame_settings_mgr_apply` (`applying`), the block the title is about to
// make current gets every value of ours, so the boot apply has them before
// anything reads them. An option that takes effect while the title runs is
// changed the way the title's menu pages change a setting: at the entry of
// the condition of the settings manager's update (`asking`), which the title
// asks every frame, a copy of the current block with the new value goes to
// the manager's set.
//
// The options and what the file takes are the released Rust build's
// (06c7b857), which is newer than the pinned reference: the output size is
// read from the file (`resolution`, its environment variable still wins), an
// option's old key is read as its current one, and the file is decoded as
// `controls.ini` is (UTF-16 by its byte order mark, a leading mark skipped).
// Options of that build whose part of the layer this build does not have
// (language, HUD placement and scale, exposure, NVAPI CVV, first person,
// DittoSR, MVFG, 5x and 6x) are read and kept and have no effect; `load`
// names the ones that are set.
//
// The menu over the game (larp-hle settings/menu.rs) is larp/hle/settings_menu.h:
// a change made there is written to the file and queued for `asking`. The
// environment is read once, at `load`.
#pragma once

#include <atomic>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "larp/core/base.h"
#include "larp/core/platform.h"
#include "larp/game/hooks.h"

namespace larp::hle::settings {

// The GPU layer's side of its own options (reflex, the upscalers, frame
// generation, sharpening, texture detail). An empty slot is skipped: a build
// whose layer has no such part.
struct Layer {
  // reflex::set: 0 off, 1 on, 2 on with boost.
  void (*reflex_set)(u8 mode) = nullptr;
  // antilag::set (the AMD flavor's layer): Anti-Lag 2 on or off.
  void (*antilag_set)(bool on) = nullptr;
  // frame::setting_rate (the AMD flavor's layer): the frame-rate cap the title's settings block takes, so
  // the frame clock follows a cap of 120 or 240.
  void (*frame_setting_rate)(u32 rate) = nullptr;
  // dlssfg::ask: the pictures made to each of the title's frames.
  u32 (*dlssfg_ask)(u32 count) = nullptr;
  // dlss::ask_upscaler: `has` + `which` stand for the option's value or none.
  void (*dlss_ask_upscaler)(bool has, u32 which) = nullptr;
  void (*dlss_ask_scale)(double scale) = nullptr;
  void (*sharpen_ask)(double strength) = nullptr;
  void (*dlssfg_ask_generator)(bool has, u32 which) = nullptr;
  void (*cardmem_ask_texture_drop)(u32 levels) = nullptr;
};
// Before `load`.
void set_layer(const Layer& layer) noexcept;

// Reads the settings file at `path`, writing it with its defaults first if
// there is none, gives the layer its own options, and says on stdout and in
// the log what it changes. Call before the title runs.
void load(const Path& path);

// The settings file's keys that are the layer's own and no option of the
// menu: read before the title starts (`layer_value`).
inline constexpr std::string_view LAYER_KEYS[] = {"pipeline_cache_dir", "keep_graphics_pipelines"};

// Whether `key` is a start option of the build's flavor: a key of the settings file that `larp run` reads
// before the title starts and that is no option of the table, so `load` passes over its line. The AMD
// flavor has the switches of the AMD line's layer (apps/larp/flavor_amd.h); the NVIDIA flavor has none.
// Not written into a new file: its text stays the released build's.
[[nodiscard]] constexpr bool flavor_key([[maybe_unused]] std::string_view key) noexcept {
#if defined(LARP_FLAVOR_AMD)
  for (const std::string_view k : {std::string_view("heap_first_lane"), std::string_view("coherent_views"),
                                   std::string_view("no_live_quads"), std::string_view("cores"),
                                   std::string_view("fsr_fg_version")})
    if (k == key) return true;
#endif
  return false;
}

// The value of one of the layer's own keys (LAYER_KEYS) in the settings file
// at `settings`, as written (its last line); none without the file or the
// key.
[[nodiscard]] std::optional<std::string> layer_value(const Path& settings, std::string_view key);
// The same of a file's text.
[[nodiscard]] std::optional<std::string> layer_value_in(std::string_view text, std::string_view key);

// A value of the menu's own file beside `settings` (`menu_style.ini`, which
// the released build's settings menu writes; this build has no menu and only
// reads it): `key = value` lines, trimmed, the last of a key.
[[nodiscard]] std::optional<std::string> menu_value(const Path& settings, std::string_view key);
// The same of a file's text.
[[nodiscard]] std::optional<std::string> menu_value_in(std::string_view text, std::string_view key);

// The console chosen in the settings menu for the next start: true for
// Series S, false for Series X, none if not chosen.
[[nodiscard]] std::optional<bool> chosen_console(const Path& settings);
// Whether the command line chose the console (the menu's choice is then not
// used).
void console_from_command_line(bool given) noexcept;
[[nodiscard]] bool console_was_from_command_line() noexcept;

// Notes that the environment variable `var` was set from the menu's file at
// the start (not fixed by the user).
void set_by_menu(std::string_view var);
[[nodiscard]] bool was_set_by_menu(std::string_view var);

// The output size this run asks for (the environment's, else the file's);
// none where the title keeps its own saved one. Known from `load` on.
[[nodiscard]] std::optional<std::pair<u32, u32>> requested_resolution();
// The same, by its name in the pinned source.
[[nodiscard]] inline std::optional<std::pair<u32, u32>> output_size() { return requested_resolution(); }

// Whether the title's update's condition is hooked: a change made while the
// title runs takes effect at once, and `asking` (with the LOD scale's hold
// in it) runs every frame.
[[nodiscard]] bool live() noexcept;
// Where the title keeps its world LOD scale, in the image
// (game::hooks' LodScale).
void lod_scale_at(uptr at) noexcept;
// One hold of the title's world LOD scale: what the option asked for is put
// back whenever the title has replaced it. Called at the entry of the
// settings manager update's condition (`asking`); from a thread's loop when
// that condition is not watched.
void lod_scale_once();

// The title's settings manager is hooked: its apply always, its update's
// condition if `live` (else every change waits for the next start).
void hooked(const game::hooks::SettingsManager& manager, bool live);

// At the entry of `frame_settings_mgr_apply(manager, block, flag)`: our
// values into `block`, which the title is about to make current; the title's
// own values read from it first where ours are not in it. `block` must be
// the title's settings block, `game::settings::BLOCK_SIZE` bytes, writable,
// and not read by another thread meanwhile.
void applying(u8* block);

// At the entry of `frame_settings_mgr_needs_update(manager)`: a change
// waiting to take effect in this run goes to the manager's set in a copy of
// its current block, unless the manager holds a pending or a restart-pending
// block of its own (then at a later frame). `manager` must be the title's
// settings manager, at the entry of its update's condition.
void asking(uptr manager);

namespace detail {
// For the unit tests: forgets what `load` read, the first apply, and the
// LOD scale's hold.
void reset_for_test();
// The legacy UI surface size (+0x63C, +0x640) for outputs below 4K: the
// virtual HUD's when one is installed, else 3840x2160 to match the patched
// UI memory pool.
[[nodiscard]] std::pair<u32, u32> legacy_ui_size(std::optional<std::pair<u32, u32>> active_virtual) noexcept;
// One look at the title's world LOD scale at `at` and its correction to
// `want` (f32 bits; 0: nothing asked): the value found before the write,
// when it wrote.
[[nodiscard]] std::optional<u32> lod_hold(u32 want, uptr at) noexcept;
// Whether a correction may be said: sixteen lines a run, then silence.
[[nodiscard]] bool lod_say(std::atomic<u8>& said) noexcept;
// The value the hold keeps (none: the title's own).
void lod_want(std::optional<double> want) noexcept;
}  // namespace detail

}  // namespace larp::hle::settings
