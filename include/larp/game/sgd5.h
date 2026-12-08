// SGD5: the engine's shader file. Each record holds one shader container,
// deflate-packed. The header tables are not decoded yet, so records are found
// by their marker and cross-checked by their sizes:
//
//   u8 name length (with NUL), name, NUL, u8 kind,
//   u32 n, u32 0x000DDCE7, u32 n, u32 unpacked size, raw deflate (n - 12 bytes)
//
// Port of larp-game/src/sgd5.rs; identical results (refdiff sgd5).
#pragma once

#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "larp/core/base.h"

namespace larp::sgd5 {

// Containers are at most a few MiB; refuse absurd sizes.
inline constexpr usize kMaxUnpacked = usize{64} << 20;

struct Record {
  usize offset;                          // of the marker in the file
  std::optional<std::string_view> name;  // like PS_<name>_<hash>_Wrapped
  u8 kind;                               // 0x32 most shaders, 0x41, 0x3c, 0x40, 0x42
  std::span<const u8> packed;
  usize unpacked_size;

  // The container, or nullopt if the stream is corrupt or the wrong size.
  [[nodiscard]] std::optional<std::vector<u8>> unpack() const;
};

// An SGD5 file, or a file holding one.
[[nodiscard]] bool is_sgd5(std::span<const u8> file) noexcept;

// Every record, in file order. Views point into `file`.
[[nodiscard]] std::vector<Record> records(std::span<const u8> file);

}  // namespace larp::sgd5
