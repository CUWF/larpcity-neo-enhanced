// What `larp run` reads and decides before the title's image is touched
// (port of the parts of apps/larp run.rs and main.rs at 06c7b857 that are
// not hooks): the pipelines folder, graphics pipeline residency, the start
// options chosen in the settings menu, the title's watchdog switch, and
// `larp config`'s line for the game folder. Apart from the title's image
// they need nothing of a run, so the unit tests link them.
#pragma once

#include <condition_variable>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "larp/core/base.h"
#include "larp/core/config.h"

namespace larp::app::start {

// Whether warmed graphics pipelines stay resident:
// `LARP_KEEP_GRAPHICS_PIPELINES` when set, else `keep_graphics_pipelines` in
// settings.ini (`on`). The variable is read trimmed (cmd's `set NAME=1 && ...`
// leaves `1 `). Any value but `0` or `1` is off, and is said.
[[nodiscard]] bool keep_graphics_pipelines(std::optional<std::wstring_view> env, std::optional<std::string_view> setting);

// The folder compiled pipelines are kept in: `LARP_PIPELINE_CACHE_DIR`, else
// `pipeline_cache_dir` of the title's settings file (read here, before the
// title starts), else the cache's `pipelines`. A folder asked for that is
// inside the source tree or cannot be made is said once, and the cache's is
// used. Says the folder on stdout when it is not the cache's.
[[nodiscard]] Result<Path> pipelines_dir(const Config& cfg, const Path& settings);

// One start option of the settings menu that is an environment variable:
// the menu file's key, the variable, and the values taken (file's, variable's).
struct MenuVar {
  std::string_view key;
  std::string_view var;
  std::span<const std::pair<std::string_view, std::string_view>> values;
};
[[nodiscard]] std::span<const MenuVar> menu_vars() noexcept;
// What `var` is set to for the menu file's `value` of `key`; none for a value
// the option does not have.
[[nodiscard]] std::optional<std::string_view> menu_var_value(const MenuVar& option, std::string_view value) noexcept;

// The start options chosen in the settings menu (its own file beside the
// title's settings file, hle::settings::menu_value): each variable the
// environment does not set is set from it, each budget the command line does
// not give is taken from it. Run before the title; says each on stdout.
[[nodiscard]] std::pair<std::optional<u64>, std::optional<u64>> menu_choices(const Path& exe, std::optional<u64> stream,
                                                                             std::optional<u64> card);
// The same against a settings file's path (the tests').
[[nodiscard]] std::pair<std::optional<u64>, std::optional<u64>> menu_choices_at(const Path& settings,
                                                                                std::optional<u64> stream,
                                                                                std::optional<u64> card);

// `larp config`'s text for the game folder.
[[nodiscard]] std::string describe_game_dir(const std::optional<Path>& path);

// `LARP_TITLE_WATCHDOG=0`: the title's watchdog is told to quit. It ends the
// process when its heartbeat has not changed for 30 one-second ticks, by
// writing to address 0 (which reads as a crash); larp feeds the heartbeat
// while a draw waits for its pipeline, but a stall elsewhere (stream-in, a
// long driver call) still trips it. The flag is set again every half second,
// as the title may clear it while it starts. Off by default: with it a real
// hang stays a hang instead of ending.
//
// The guard stops and joins its worker when it goes, before the mapped image
// can be released.
class QuietTitleWatchdog {
 public:
  // Sets bit 0 of the byte at `flag` every half second until destroyed.
  explicit QuietTitleWatchdog(uptr flag);
  ~QuietTitleWatchdog();
  QuietTitleWatchdog(const QuietTitleWatchdog&) = delete;
  QuietTitleWatchdog& operator=(const QuietTitleWatchdog&) = delete;

 private:
  std::mutex mu_;
  std::condition_variable wake_;
  bool stop_ = false;
  std::thread worker_;
};

// Whether `LARP_TITLE_WATCHDOG` (its value, none if unset) asks for it.
[[nodiscard]] bool title_watchdog_off(std::optional<std::string_view> value) noexcept;

}  // namespace larp::app::start
