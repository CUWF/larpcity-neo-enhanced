// XUser: one offline local user, signed in, never a guest, with every
// privilege (port of larp-hle modules/xuser.rs). Served as the user
// provider's objects from `QueryApiImpl`; adding a user completes through
// `xasync` like any other async call. No input device is associated with
// the user (there are none, `gameinput`).
#pragma once

#include <span>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"

namespace larp::hle::xuser {

// The user provider.
inline constexpr xgameruntime::Guid kProvider{0x01acd177, 0x91f9, 0x4763, {0xa3, 0x8e, 0xcc, 0xbb, 0x55, 0xce, 0x32, 0xe0}};
// Its main interface.
inline constexpr xgameruntime::Guid kIid{0xeb9bf948, 0x18dc, 0x4d82, {0xbb, 0xcc, 0x40, 0xe0, 0xa8, 0x09, 0xc4, 0xc0}};
// The interface titles ask for to read a gamertag.
inline constexpr xgameruntime::Guid kGamertagIid{0xcef4fac0, 0x7676, 0x4a94, {0xa1, 0x19, 0x4c, 0x43, 0xf9, 0xeb, 0x5b, 0x74}};
// The user's devices and audio endpoints.
inline constexpr xgameruntime::Guid kDeviceProvider{0x7d824997, 0x10dc, 0x45ab, {0x86, 0xb7, 0x27, 0x37, 0x76, 0x7c, 0x0b, 0xf1}};
// The device interface as Minecraft (2022) asks for it.
inline constexpr xgameruntime::Guid kDeviceIid{0x0cc6a956, 0xe7e1, 0x4fdf, {0x93, 0x41, 0x9d, 0x5d, 0xa6, 0x49, 0xeb, 0xc8}};

// The documented "no such user" error.
inline constexpr xgameruntime::Hresult kUserNotFound = static_cast<xgameruntime::Hresult>(0x89245104u);
// The documented "failed to get token": tokens come from the service.
inline constexpr xgameruntime::Hresult kFailedToGetToken = static_cast<xgameruntime::Hresult>(0x89245111u);

inline constexpr u64 kXuid = 0x0009'0000'0000'0001ull;
inline constexpr u64 kLocalId = 1;

// The only user; a handle is its address, duplicating and closing are free.
struct User {};

extern const xgameruntime::Object object;
extern const xgameruntime::Object gamertag_object;
extern const xgameruntime::Object device_object;

[[nodiscard]] std::span<const xgameruntime::Interface> interfaces() noexcept;

}  // namespace larp::hle::xuser
