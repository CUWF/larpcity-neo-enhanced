// XPackage: the title's own installation, complete and launchable, with
// every chunk ready; no other package (content, add-ons) is installed
// (port of larp-hle modules/xpackage.rs). The package is the folder of the
// title's executable (`G:` to the title).
#pragma once

#include <span>
#include <string>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"

namespace larp::hle::xpackage {

inline constexpr xgameruntime::Guid kProvider{0xaf406016, 0xe850, 0x4aa8, {0xa8, 0x8d, 0x2f, 0x3d, 0xcb, 0x9d, 0xac, 0x7e}};
// As the title (2026) asks for it. Its slots up to 0xd0 take the arguments
// the public API lists in the same order; 0x110 uninstalls a package,
// 0x128/0x130 mount one with UI, 0x138 enumerates packages.
inline constexpr xgameruntime::Guid kIid2026{0x0b9d556e, 0xab70, 0x43f4, {0xba, 0xa0, 0x99, 0x99, 0xac, 0x4c, 0xb0, 0x40}};

// The documented "could not resolve an identifier for the package".
inline constexpr xgameruntime::Hresult kNoPackage = static_cast<xgameruntime::Hresult>(0x89245208u);

// Our installation's identifier: the title id in hex (titles keep it in 33
// bytes and hand it back to us).
[[nodiscard]] std::string identifier();

struct Progress {
  u64 total_bytes;
  u64 installed_bytes;
  u64 launch_bytes;
  bool launchable;
  bool completed;
};
static_assert(sizeof(Progress) == 32);

extern const xgameruntime::Object object;
[[nodiscard]] std::span<const xgameruntime::Interface> interfaces() noexcept;

}  // namespace larp::hle::xpackage
