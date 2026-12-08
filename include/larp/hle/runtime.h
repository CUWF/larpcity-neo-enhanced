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
void use_console_timers() noexcept;

}  // namespace larp::hle::runtime
