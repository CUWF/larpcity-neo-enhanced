// Process-wide state the implementations need (port of larp-hle runtime.rs).
#pragma once

#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "larp/core/base.h"
#include "larp/core/platform.h"

namespace larp::hle::runtime {

// Records where the title's main image is mapped. The title expects
// `GetModuleHandle(NULL)` and friends to return this, not our own exe.
void set_main_image(uptr base) noexcept;
[[nodiscard]] std::optional<uptr> main_image() noexcept;

// The `SizeOfImage` of the image mapped at `base` (a mapped image keeps its
// headers).
[[nodiscard]] usize image_size(uptr base) noexcept;

// A hook's after stub (mapmouse, vehicle, mousehook) ran on a thread with no
// call of the hooked function pending: the return address it would put back
// is lost, so the title cannot go on. Said in the log and the crash log
// before the process ends (abort runs no handler that would write either).
// (larp-hle lib.rs `hook_return_lost`.)
[[noreturn]] void hook_return_lost(std::string_view hook);
// Its text; `thread`: the calling thread's name, if it has one.
[[nodiscard]] std::string hook_return_lost_text(std::string_view hook, std::optional<std::string_view> thread);

// Records the file a title image was mapped from: the title asks for its
// own path (`GetModuleFileName`) to find its data, and must not get our
// cache copy.
void set_image_path(uptr base, const Path& path);
// Forgets a title image that was unmapped again.
void forget_image(uptr base);
[[nodiscard]] std::optional<Path> image_path(uptr base);
// The title image whose original file is called `file` (any case).
[[nodiscard]] std::optional<uptr> image_named(std::string_view file);

// Maps a title DLL the title loads itself (`LoadLibrary`) and returns its
// base; no base if `file` is not one of the title's DLLs; the error is the
// text to log.
using TitleDllResult = std::expected<std::optional<uptr>, std::string>;
using TitleDllLoader = std::function<TitleDllResult(std::string_view file)>;

// Set once, by whoever mapped the title (it knows the folders and the
// resolver); later calls are ignored.
void set_title_dll_loader(TitleDllLoader loader);
[[nodiscard]] TitleDllResult load_title_dll(std::string_view file);

// What the title's manifest (`MicrosoftGame.config` beside its executable)
// says about it, and where its persistent local storage lives.
struct Title {
  u32 id = 0;
  // The store's product id (empty if the manifest has none).
  std::string store_id;
  // Persistent local storage: our folder for it and the title's quota.
  // Game saves live beside it (saves()).
  Path storage;
  u64 storage_bytes = 0;

  // Id, store id and storage quota from the manifest (zero or empty where
  // it has none); the storage folder is left for the caller.
  [[nodiscard]] static Title from_manifest(std::string_view text);

  // Where game saves live: next to persistent local storage, under the data
  // directory, never the cache.
  [[nodiscard]] Path saves() const;
  // The layer's settings file for the title: beside the saves.
  [[nodiscard]] Path settings_file() const;

  friend bool operator==(const Title&, const Title&) = default;
};

void set_title(Title title);
// The running title; the default (id 0, no storage) until set.
[[nodiscard]] Title title();

// Gives the process the console's millisecond timers. Titles pace themselves
// with short waits and cannot tune the timer on the console; a desktop
// process waits in 15.6 ms ticks unless it asks for finer ones, and Windows
// 11 drops that request while the window is hidden unless the process opts
// out. Process-wide, for the whole run.
// The request is winmm's timeBeginPeriod(1), as the release's, so that it is
// counted with every other caller's in the process and none of them can end
// it (runtime_win.cpp has the reason at length).
struct ConsoleTimers {
  // timeBeginPeriod(1) took; else whether ntdll's own request did.
  bool by_winmm = false;
  bool by_ntdll = false;
  // The system's timer interval after it, in 100 ns units; 0: not known.
  u32 resolution_100ns = 0;
};
ConsoleTimers use_console_timers() noexcept;
// The system's timer interval now, in 100 ns units (10,000 is 1 ms, 156,250
// the desktop's tick); 0: not known.
[[nodiscard]] u32 timer_resolution_100ns() noexcept;

}  // namespace larp::hle::runtime
