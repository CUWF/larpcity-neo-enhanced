// Persistent local storage: a host folder of the title's own
// (`runtime::Title::storage`, under the data directory, never the cache)
// with the quota its manifest declares, seen by the title as a drive
// (`files`). Port of larp-hle modules/storage.rs.
#pragma once

#include <optional>
#include <span>
#include <string>

#include "larp/core/base.h"
#include "larp/core/platform.h"
#include "larp/hle/modules/xgameruntime.h"

namespace larp::hle::storage {

using xgameruntime::Hresult;

inline constexpr xgameruntime::Guid kProvider{0xf4faf4d4, 0x2d04, 0x4fce, {0xb3, 0xe0, 0x47, 0x4a, 0x71, 0x3a, 0x3e, 0x84}};
inline constexpr xgameruntime::Guid kIid{0xd29411df, 0x0794, 0x4553, {0x8b, 0x27, 0x95, 0xfc, 0x02, 0xd0, 0xf7, 0x5d}};
// As the title (2026) asks for it; it calls 0x20 (path) and 0x28 (space)
// with the same arguments.
inline constexpr xgameruntime::Guid kIid2026{0x41a4e10c, 0x5a7e, 0x41d9, {0x8c, 0x37, 0x37, 0xbd, 0xe6, 0x2a, 0x07, 0xd6}};

// `E_FAIL`.
inline constexpr Hresult kFail = static_cast<Hresult>(0x80004005u);

struct SpaceInfo {
  // Writable now.
  u64 available_free;
  // Left in the quota.
  u64 total_free;
  u64 used;
  // The quota.
  u64 total;

  friend constexpr bool operator==(const SpaceInfo&, const SpaceInfo&) = default;
};
static_assert(sizeof(SpaceInfo) == 32);

extern const xgameruntime::Object object;
[[nodiscard]] std::span<const xgameruntime::Interface> interfaces() noexcept;

// What the host disk under `dir` has free (unlimited if unknown).
[[nodiscard]] u64 disk_free(const Path& dir);

namespace detail {
// The path titles get: the root of a virtual drive over the folder. None
// (the path calls fail) before the title is set.
[[nodiscard]] std::optional<std::string> folder();
[[nodiscard]] SpaceInfo space();
}  // namespace detail

}  // namespace larp::hle::storage
