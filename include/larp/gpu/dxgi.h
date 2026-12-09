// The DXGI side of the device (port of larp-gpu dxgi.rs): one adapter with one
// output, reached from the device by interface query. Tables follow the PC
// interfaces' order (IUnknown, the object methods, then each interface's).
#pragma once

#include <array>

#include "larp/gpu/object.h"

namespace larp::gpu::dxgi {

// The DXGI device interfaces, base first (as on PC).
inline constexpr std::array<object::Iid, 3> kDeviceIids = {
    object::guid(0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}),
    object::guid(0x77db970f, 0x6276, 0x48ba, {0xba, 0x28, 0x07, 0x01, 0x43, 0xb4, 0x39, 0x2c}),
    object::guid(0x05008617, 0xfbfd, 0x4051, {0xa7, 0x90, 0x14, 0x48, 0x84, 0xb4, 0xf6, 0xa9}),
};
inline constexpr std::array<object::Iid, 3> kAdapterIids = {
    object::guid(0x2411e7e1, 0x12ac, 0x4ccf, {0xbd, 0x14, 0x97, 0x98, 0xe8, 0x53, 0x4d, 0xc0}),
    object::guid(0x29038f61, 0x3839, 0x4626, {0x91, 0xfd, 0x08, 0x68, 0x79, 0x01, 0x1a, 0x05}),
    object::guid(0x0aa1ae0a, 0xfa0e, 0x4b84, {0x86, 0x44, 0xe0, 0x5f, 0xf8, 0xe5, 0xac, 0xb5}),
};
inline constexpr std::array<object::Iid, 3> kFactoryIids = {
    object::guid(0x7b7166ec, 0x21c7, 0x44ae, {0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69}),
    object::guid(0x770aae78, 0xf26f, 0x4dba, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}),
    object::guid(0x50c83a1c, 0xe072, 0x4c48, {0x87, 0xb0, 0x36, 0x30, 0xfa, 0x36, 0xa6, 0xd0}),
};
inline constexpr std::array<object::Iid, 1> kOutputIids = {
    object::guid(0xae02eedb, 0xc735, 0x4690, {0x8d, 0x52, 0x5a, 0x8d, 0xc2, 0x02, 0x13, 0xaa}),
};

// DXGI_ADAPTER_DESC.
struct AdapterDescription {
  char16_t name[128];
  u32 vendor, device, subsystem, revision;
  usize dedicated_video_memory, dedicated_system_memory, shared_system_memory;
  u32 luid[2];
};
static_assert(sizeof(AdapterDescription) == 0x130);

// A display mode as the console lists it: size, refresh rate (numerator,
// denominator), format, scanline order, scaling, flags.
struct Mode {
  u32 width, height;
  u32 refresh[2];
  u32 format, scanlines, scaling, flags;
};
static_assert(sizeof(Mode) == 32);

inline constexpr u32 kAmd = 0x1002;

// The DXGI device object (static; the D3D12 device answers queries for it).
[[nodiscard]] object::This device() noexcept;

// larp_core::NATIVE_OUTPUT: the native output the runner selected and
// verified before the GPU starts (apps/larp run.rs sets it once, for a native
// ultrawide mode). Where it is set the output's one mode is of this size, not
// the console's 3840x2160. Set once: false if it was set before.
// (Kept here until `core` has it; draw.rs, host.rs, planes.rs and
// hud_layout.rs read it too.)
bool set_native_output(u32 width, u32 height) noexcept;
[[nodiscard]] std::optional<std::pair<u32, u32>> native_output() noexcept;

}  // namespace larp::gpu::dxgi
