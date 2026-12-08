// The device titles get from device creation (port of larp-gpu device.rs),
// laid out as their inlined code expects: the object header, then device
// fields. Its table starts like the PC device interface (IUnknown, the object
// methods, then the device methods in PC order); console additions follow.
// Methods not written log their table offset and fail, so a run shows what
// to write next.
//
// Slots whose modules are not ported yet (list, pipeline, descriptor,
// fence, query, signature) stay `missing` until they land; see
// device_win.cpp's table.
#pragma once

#include <array>
#include <cstddef>

#include "larp/gpu/object.h"

namespace larp::gpu::device {

using object::Hresult;
using object::Iid;
using object::This;

// What D3D returns when none of the requested feature levels is supported.
inline constexpr Hresult kUnsupported = static_cast<Hresult>(0x887A'0004u);

// The device interface id (the same as on PC). Titles also import it as data.
inline constexpr Iid kIid = object::guid(0x189819f1, 0x1db6, 0x4b57, {0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7});

// The levels the device answers to, as on PC: ID3D12Device1 to
// ID3D12Device8, and ID3D12Device11, which the title creates its device as.
inline constexpr std::array<Iid, 9> kLevelIids = {
    object::guid(0x77acce80, 0x638e, 0x4e65, {0x88, 0x95, 0xc1, 0xf2, 0x33, 0x86, 0x86, 0x3e}),
    object::guid(0x30baa41e, 0xb15b, 0x475c, {0xa0, 0xbb, 0x1a, 0xf5, 0xc5, 0xb6, 0x43, 0x28}),
    object::guid(0x81dadc15, 0x2bad, 0x4392, {0x93, 0xc5, 0x10, 0x13, 0x45, 0xc4, 0xaa, 0x98}),
    object::guid(0xe865df17, 0xa9ee, 0x46f9, {0xa4, 0x63, 0x30, 0x98, 0x31, 0x5a, 0xa2, 0xe5}),
    object::guid(0x8b4f173b, 0x2fea, 0x4b80, {0x8f, 0x58, 0x43, 0x07, 0x19, 0x1a, 0xb9, 0x5d}),
    object::guid(0xc70b221b, 0x40e4, 0x4a17, {0x89, 0xaf, 0x02, 0x5a, 0x07, 0x27, 0xa6, 0xdc}),
    object::guid(0x5c014b53, 0x68a1, 0x4b9b, {0x8b, 0xd1, 0xdd, 0x60, 0x46, 0xb9, 0x35, 0x8b}),
    object::guid(0x728f1fa2, 0xea11, 0x4a9f, {0x9b, 0x52, 0x9b, 0x42, 0xa4, 0x84, 0xd5, 0xc9}),
    object::guid(0x5405c344, 0xd457, 0x444e, {0xb4, 0xdd, 0x23, 0x66, 0xe4, 0x5a, 0xee, 0x39}),
};

// The interface version these layouts were checked against (2.4).
inline constexpr u32 kCheckedVersion = 0x0002'0004;
// Feature level 12_2, what the console hardware supports.
inline constexpr u32 kHighestFeatureLevel = 0xc200;

struct Device {
  object::Object header;
  // GPU address of a null constant buffer; none yet.
  u64 null_constant_buffer = 0;
  // Byte 0 non-zero: calls the title would otherwise inline come to the
  // table. The rest is reserved.
  u32 out_of_line[16] = {1};
};
static_assert(sizeof(Device) == 0x58 && offsetof(Device, null_constant_buffer) == 0x10);

// Whether `iid` names the device: its first interface or a newer level.
[[nodiscard]] bool is_device(const Iid* iid) noexcept;
// The one device of the process.
[[nodiscard]] This device() noexcept;
// Set when the title creates the device as ID3D12Device11: its lists and
// queues then have the newer layouts (two more methods each).
[[nodiscard]] bool newer() noexcept;

// Device creation: (adapter, parameters, iid, out). The parameters start
// with the interface version; the rest does not matter yet.
Hresult create(const void* adapter, const u32* parameters, const Iid* iid, This* out);

// What D3D12ConfigureVirtualMemoryX takes and fills in.
struct VirtualMemory {
  u32 flags;
  // GPU page table size in 4 MiB pages.
  u32 page_table_pages;
  // Memory kept across title processes for the frame buffer.
  u32 preserved_bytes;
  // Out: the range graphics addresses fall in.
  u64 lowest, highest;
};
static_assert(sizeof(VirtualMemory) == 0x20);

// d3d12_xs!D3D12ConfigureVirtualMemoryX, called before any graphics
// allocation: the range out is all of user space (GPU addresses are CPU ones).
Hresult configure_virtual_memory(VirtualMemory* config);

// Installs the device into the object model (object::ObjectHooks's device
// and is_device), keeping its names_on.
void install() noexcept;

namespace detail {
void reset_newer() noexcept;  // tests
}

}  // namespace larp::gpu::device
