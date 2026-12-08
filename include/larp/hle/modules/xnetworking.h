// XNetworking as an offline console answers it (port of larp-hle
// modules/xnetworking.rs): the network stack is up (titles wait for that
// before anything else) but reaches nothing, the connectivity hint never
// changes, and the title's security allow list, which comes from the
// service, cannot be fetched.
#pragma once

#include <span>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"

namespace larp::hle::xnetworking {

inline constexpr xgameruntime::Guid kProvider{0x37e56907, 0x2f10, 0x41e8, {0xb7, 0x2f, 0x36, 0xed, 0xb1, 0x85, 0x33, 0x1a}};
// As the title (2026) asks for it; the slots it calls (0x18-0x88) take the
// same arguments as under the provider's own id (older titles).
inline constexpr xgameruntime::Guid kIid2026{0xbf2346b2, 0x39af, 0x4658, {0xb5, 0xea, 0x44, 0x71, 0x3c, 0x7e, 0x83, 0xb3}};

// `HRESULT_FROM_WIN32(ERROR_NETWORK_UNREACHABLE)`: what needs the service.
inline constexpr xgameruntime::Hresult kUnreachable = static_cast<xgameruntime::Hresult>(0x800704CFu);

// The connectivity hint: level, cost, interface type, then four flags.
struct ConnectivityHint {
  u32 level;
  u32 cost;
  u32 interface_type;
  bool initialized;
  bool approaching_data_limit;
  bool over_data_limit;
  bool roaming;

  friend constexpr bool operator==(const ConnectivityHint&, const ConnectivityHint&) = default;
};
static_assert(sizeof(ConnectivityHint) == 16);

extern const xgameruntime::Object object;
[[nodiscard]] std::span<const xgameruntime::Interface> interfaces() noexcept;

}  // namespace larp::hle::xnetworking
