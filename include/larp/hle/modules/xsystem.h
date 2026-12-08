// XSystem: the console's identity and sandbox, and how analytics describe
// the device (port of larp-hle modules/xsystem.rs). Fixed values: one offline
// retail console, the model the user chose (larp::gpu::console).
//
// The device type is not a runtime call: code linked into the title reads
// `ConsoleMode` from a registry key (`RegOpenKeyW`, `RegQueryValueExW`) and
// takes a missing value for a PC. Those imports are this file's module.
#pragma once

#include <span>

#include "larp/core/base.h"
#include "larp/gpu/console.h"
#include "larp/hle/modules/xgameruntime.h"
#include "larp/hle/registry.h"

namespace larp::hle::xsystem {

using xgameruntime::Hresult;

inline constexpr xgameruntime::Guid kProvider{0xe349bd1a, 0xfc20, 0x4e40, {0xb9, 0x9c, 0x41, 0x78, 0xcc, 0x6b, 0x40, 0x9f}};
// The interface as Minecraft (2022) asks for it; an older table ended before
// the device id.
inline constexpr xgameruntime::Guid kIid{0x6fd71f09, 0x7513, 0x49f0, {0x89, 0xbc, 0xbf, 0xaf, 0x5d, 0xf6, 0xf8, 0x52}};
// Analytics information; its interface id is the provider's.
inline constexpr xgameruntime::Guid kAnalytics{0xb884675d, 0xb738, 0x4a9c, {0x81, 0x5d, 0x9a, 0x9a, 0x1e, 0x0c, 0x6c, 0x9b}};
// The interface as the title (2026) asks for it; it calls the same three
// slots (0x18, 0x20, 0x28) with the same arguments.
inline constexpr xgameruntime::Guid kIid2026{0x1861cf2e, 0xe18b, 0x4834, {0xa9, 0xf5, 0xb4, 0xa4, 0xe6, 0xef, 0xb4, 0xcf}};

struct Version {
  u16 major;
  u16 minor;
  u16 build;
  u16 revision;

  friend constexpr bool operator==(const Version&, const Version&) = default;
};
static_assert(sizeof(Version) == 8);

struct AnalyticsInfo {
  Version os;
  Version hosting_os;
  // NUL-terminated.
  u8 family[64];
  u8 form[64];
};
static_assert(sizeof(AnalyticsInfo) == 144);

extern const xgameruntime::Object object;
extern const xgameruntime::Object analytics_object;
[[nodiscard]] std::span<const xgameruntime::Interface> interfaces() noexcept;

// What the title's code maps to each model's device type.
[[nodiscard]] u32 console_mode(gpu::console::Console console) noexcept;

// Our titles import only these registry functions, so no other call can
// reach the host with our key.
u32 RegOpenKeyW(void* root, const wchar_t* sub, void** out);
u32 RegOpenKeyExW(void* root, const wchar_t* sub, u32 options, u32 access, void** out);
u32 RegQueryValueExW(void* key, const wchar_t* name, u32* reserved, u32* kind, u8* data, u32* size);
u32 RegCloseKey(void* key);

// The "device type" module (the registry imports above).
[[nodiscard]] HleModule module();

}  // namespace larp::hle::xsystem
