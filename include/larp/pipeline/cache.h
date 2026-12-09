// Offline conversion of the user's game data into host formats (port of
// larp-pipeline). Everything runs on the user's machine and writes into the
// user's cache; nothing produced here is ever committed.
//
// The unit of work is a Converter: bytes in, bytes out, deterministic.
// Results live in a content-addressed Cache keyed by converter id, converter
// version and input bytes, so a game update or a converter fix only redoes
// what changed. Layout: <root>/<hex[0..2]>/<hex[2..]>, same as the Rust
// (cache.rs as released, commit 06c7b857).
#pragma once

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/base.h"
#include "larp/core/platform.h"

namespace larp::pipeline {

class Converter {
 public:
  virtual ~Converter() = default;
  // Stable identifier, e.g. "texture.detile". Part of the cache key.
  [[nodiscard]] virtual std::string_view id() const noexcept = 0;
  // Bump whenever the output for a given input changes.
  [[nodiscard]] virtual u32 version() const noexcept = 0;
  [[nodiscard]] virtual Result<std::vector<u8>> convert(std::span<const u8> input) const noexcept = 0;
};

// BLAKE3(id || 0 || version_le32 || input).
struct CacheKey {
  std::array<u8, 32> hash{};
  [[nodiscard]] static CacheKey of(const Converter& c, std::span<const u8> input) noexcept;
  [[nodiscard]] std::string hex() const;
  constexpr bool operator==(const CacheKey&) const = default;
};

class Cache {
 public:
  // Opens (creating) a cache at `root`; refuses locations inside a larp source tree.
  [[nodiscard]] static Result<Cache> open(Path root) noexcept;
  [[nodiscard]] Path path_for(const CacheKey& key) const;
  // The cached output for `input`, converting it first if needed. Written
  // then renamed, so readers never see partial output. Callers that miss on
  // the same key at once convert it once; other keys convert side by side.
  // If the file cannot be put in place but is there (another process
  // published the key meanwhile), that is a hit.
  [[nodiscard]] Result<Path> get_or_convert(const Converter& c, std::span<const u8> input) const noexcept;
  [[nodiscard]] const Path& root() const noexcept { return root_; }

 private:
  explicit Cache(Path root) : root_(std::move(root)) {}
  Path root_;
};

namespace detail {
// Whether a conversion to `path` is under way in this process (for tests).
[[nodiscard]] bool in_flight(const Path& path);
}  // namespace detail

}  // namespace larp::pipeline
