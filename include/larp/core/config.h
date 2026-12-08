// larp core: where the user's files live, and rule #1 (game-derived data
// never lands in a source tree). Port of crates/larp-core config.rs and
// policy.rs (design §10.2 file 4).
#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "larp/core/platform.h"

namespace larp {

// Marker file at the root of every larp source tree.
inline constexpr std::string_view kRootMarker = ".larp-root";

// Ok only if `destination` is outside every larp source tree: no ancestor of
// its resolved path (links and junctions followed for the part that exists)
// holds the marker, and it is not below the tree this binary was built from.
// `destination` need not exist yet. Errc::Policy when inside; Errc::Io when
// it cannot be resolved. Every writer of game-derived data calls it first.
[[nodiscard]] Result<void> ensure_outside_repo(const Path& destination) noexcept;

// Canonical form of `path`: the longest existing prefix canonicalised, the
// rest appended with `.` removed and `..` applied lexically.
[[nodiscard]] Result<Path> resolve_path(const Path& path) noexcept;

struct Config {
  std::optional<Path> game_dir;  // LARP_GAME_DIR: the user's dump of the title
  Path cache_dir;                // LARP_CACHE_DIR: all derived data; may be deleted at any time
  Path data_dir;                 // LARP_DATA_DIR: what titles write and must keep

  // From the environment; defaults to %LOCALAPPDATA%/larp-neo/{cache,data}
  // (elsewhere $XDG_CACHE_HOME or ~/.cache). The Rust build's default is
  // `larp/{cache,data}`: this edition never writes there by default.
  [[nodiscard]] static Result<Config> load() noexcept;

  // `<root>/<sub>`, policy-checked, then created.
  [[nodiscard]] Result<Path> cache_subdir(std::string_view sub) const noexcept;
  [[nodiscard]] Result<Path> data_subdir(std::string_view sub) const noexcept;
};

// What asked for a pipelines folder other than `<cache>/pipelines`.
enum class PipelinesFrom : u8 {
  Env,       // `LARP_PIPELINE_CACHE_DIR`
  Settings,  // `pipeline_cache_dir` in the title's settings file
};

struct PipelinesOverride {
  Path dir;
  PipelinesFrom from;
  bool operator==(const PipelinesOverride&) const = default;
};

// The pipelines folder asked for and what asked: the environment's
// (`LARP_PIPELINE_CACHE_DIR`) before the settings file's
// (`pipeline_cache_dir`). An empty value, or `default` in the file, asks for
// none: `<cache>/pipelines` is then the folder. Surrounding spaces and quotes
// go, as cmd keeps them (`set X="D:\a b"`).
[[nodiscard]] std::optional<PipelinesOverride> pipelines_override(std::optional<std::wstring_view> env,
                                                                  std::optional<std::string_view> setting);

// An environment value as a path: surrounding spaces and quotes go; empty
// after that, as unset.
[[nodiscard]] std::optional<Path> env_path_value(std::wstring_view value);

// `dir` as an absolute path, created, after checking that it is outside the
// source tree: a cache folder kept elsewhere than under the cache's root.
[[nodiscard]] Result<Path> cache_dir_at(const Path& dir) noexcept;

}  // namespace larp
