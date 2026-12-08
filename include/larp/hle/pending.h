// Stand-ins for parts of the runtime that are not ported yet: the smallest
// function a ported file needs, with the Rust's default/off behaviour, to be
// replaced when its module is ported.
//
// The first batch (registry, host, runtime, resolver; modules kernel, files,
// placement, waits) needs none. The second batch (xasync, xgameruntime,
// xuser, xgameui, xpackage, xnetworking, speech) needed the interface lists
// of the runtime areas `QueryApiImpl` searches that were not ported.
//
// The third batch (xsystem, xgame, lifecycle, storage, display, xgamesave,
// xstore) ports those areas. No stand-in is left for them: the six functions
// below keep their names, because xgameruntime's `QueryApiImpl` calls them,
// and now forward to the real tables (`<module>::interfaces()`). They go
// away when xgameruntime is next touched and calls the modules itself.
//
// The fourth batch (net, dsp, audio) adds nothing here. None of the three
// has a runtime interface: titles import them by name from ws2_32.dll,
// winhttp.dll, chad.dll and AcpHal.dll (see their `module()`), so there is
// no table xgameruntime's `QueryApiImpl` would have to be taught to search.
// Should one of them gain an interface, it gets a named function here like
// those below, and xgameruntime must be taught to call it.
//
// GPU layer: the third batch makes no larp_gpu call beyond those in
// larp/hle/gpu_hooks.h (`window_input`, `alt_enter`, `save_pipeline_cache`)
// and the ported larp/gpu/console.h, so nothing is added here for it. The
// fourth batch's only one is `on_report` (diagnostics builds of audio),
// which gpu_hooks.h has.
//
// The sixth batch (gameinput and its sdl and script) needs the in-game
// settings menu (`crate::settings`, F10), which goes with the GPU layer:
// `settings` below is its stand-in, a menu that is never open.
#pragma once

#include <span>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"

namespace larp::hle::pending {

// xsystem::interfaces() (system information).
[[nodiscard]] std::span<const xgameruntime::Interface> xsystem_interfaces() noexcept;
// xgame::interfaces() (title id, feature checks, invites, events).
[[nodiscard]] std::span<const xgameruntime::Interface> xgame_interfaces() noexcept;
// storage::interfaces() (persistent local storage).
[[nodiscard]] std::span<const xgameruntime::Interface> storage_interfaces() noexcept;
// display::interfaces() (HDR, URIs, display deferrals, screenshots).
[[nodiscard]] std::span<const xgameruntime::Interface> display_interfaces() noexcept;
// xgamesave::interfaces() (game saves).
[[nodiscard]] std::span<const xgameruntime::Interface> xgamesave_interfaces() noexcept;
// xstore::interfaces() (the store).
[[nodiscard]] std::span<const xgameruntime::Interface> xstore_interfaces() noexcept;

// The settings menu over the game (`crate::settings`, re-exported from its
// `menu` module): what gameinput's poll needs of it.
//
// PLACEHOLDER VALUES: settings.rs only re-exports these constants from
// settings/menu.rs, which was not among the files this port was made from,
// so their numbers could not be copied. They are distinct bits here, in the
// order gameinput's tables name them, and nothing but `input` below (which
// ignores them) reads them. Take the exact values from menu.rs when the
// menu is ported.
namespace settings {

/// The menu's actions, bits of `input`'s `held`.
inline constexpr u32 TOGGLE = 1u << 0;
inline constexpr u32 UP = 1u << 1;
inline constexpr u32 DOWN = 1u << 2;
inline constexpr u32 LEFT = 1u << 3;
inline constexpr u32 RIGHT = 1u << 4;
inline constexpr u32 CONFIRM = 1u << 5;
inline constexpr u32 BACK = 1u << 6;
inline constexpr u32 NEXT_PAGE = 1u << 7;
inline constexpr u32 PREV_PAGE = 1u << 8;

/// A poll's actions held on the host's pads and keyboard (`held`), and
/// whether anything at all is held (`anything`). Returns whether the menu
/// takes the input (the title then gets a pad at rest and no keys).
/// Stand-in: there is no menu to open, so it never takes the input.
[[nodiscard]] bool input(u32 held, bool anything) noexcept;

}  // namespace settings

}  // namespace larp::hle::pending
