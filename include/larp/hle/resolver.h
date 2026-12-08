// Our implementation of the console's system API surface (port of larp-hle
// lib.rs).
//
// A title imports from three kinds of DLLs, and each gets its own policy:
//
//   Windows API sets the console shares with PC (`api-ms-win-core-synch-*`,
//   `ws2_32.dll`): host pass-through, overridden here where console
//   behaviour differs (paths, memory).
//   Console-only system APIs (`xgameruntime.dll`, `xmem.dll`,
//   `d3d12_xs.dll`): implemented here, in the modules.
//   Anything else: an unimplemented-import stub from the loader.
//
// Resolution order for every import: an implementation in the modules, then
// the host if HostPolicy allows that DLL, then Missing.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "larp/core/base.h"
#include "larp/hle/host.h"
#include "larp/hle/registry.h"
#include "larp/loader/resolve.h"
#include "larp/pe/image.h"

namespace larp::hle {

// Resolves a title's imports against our runtime and the host.
class HleResolver final : public ::larp::resolve::ImportResolver {
 public:
  HleResolver() = default;
  explicit HleResolver(HostPolicy policy) noexcept : host(std::move(policy)) {}

  // Where an import would come from, without binding anything.
  [[nodiscard]] std::optional<::larp::resolve::Provenance> classify(std::string_view dll,
                                                                    const pe::ImportSymbol& symbol) const;

  [[nodiscard]] ::larp::resolve::Resolution resolve(std::string_view dll,
                                                    const pe::ImportSymbol& symbol) const override;

  HostPolicy host;
};

namespace detail {
// The name an import is looked up under: its own, or `#n` for an ordinal.
[[nodiscard]] std::string symbol_name(const pe::ImportSymbol& symbol);
}  // namespace detail

}  // namespace larp::hle
