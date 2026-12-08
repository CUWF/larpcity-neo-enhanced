// `xg_xs.dll`: the console's texture layout library (port of larp-hle
// modules/xg.rs). Titles ask it which swizzle mode a texture should use, how
// large it is, where each mip and slice lies, and to copy linear data into
// tiled memory and back. Served from `larp/formats/texture.h`.
//
// The title imports `XGCreateTextureComputer` and `XGSuggestSwizzleMode` and
// calls these computer methods: Release (0x08), the layout (0x10), an
// element's offset (0x30), copies into (0x40) and out of (0x48) a
// subresource, and the 64 KiB tiling (0x50). The other slots log and fail.
#pragma once

#include <array>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"
#include "larp/hle/registry.h"

namespace larp::hle::xg {

using xgameruntime::Hresult;

inline constexpr Hresult kFail = static_cast<Hresult>(0x80004005u);  // E_FAIL

// `D3D12_RESOURCE_DESC`, whose layout field carries `0x100 | swizzle mode`
// on the console (1 row major, 0 "pick one").
struct ResourceDesc {
  u32 dimension;
  u64 alignment;
  u64 width;
  u32 height;
  u16 depth_or_array;
  u16 mips;
  u32 format;
  u32 samples;
  u32 quality;
  u32 layout;
  u32 flags;
};
static_assert(sizeof(ResourceDesc) == 0x38);

inline constexpr u32 kSwizzled = 0x100;
inline constexpr u32 kRowMajor = 1;
inline constexpr u32 kAllowRenderTarget = 1;
inline constexpr u32 kAllowDepthStencil = 2;
inline constexpr u32 kTexture1d = 2;
inline constexpr u32 kTexture2d = 3;
inline constexpr u32 kTexture3d = 4;

// The layout struct has room for 15 mips.
inline constexpr usize kMips = 15;

// One mip in the layout the title reads (offsets 0x00, 0x08, 0x10 and 0x1c
// are read by the title; the rest follow the library's older public shape).
struct MipOut {
  u64 size;
  u64 offset;
  u64 slice_size;
  u32 pitch_texels;
  u32 pitch_bytes;
  u32 alignment;
  // Width, height in elements, depth or array size.
  u32 padded[3];
  u32 elements[2];
  u32 texels[2];
  u32 depth_or_array;
  u32 samples;
  u32 swizzle;
  u64 bank_rotation[2];
  u32 slice_depth;
  u32 in_tail;
  // Where a tail mip starts in elements: x bits 0-10, y 11-21.
  u32 tail_position;
};

struct PlaneOut {
  // 1 data, 7 depth, 8 stencil (metadata planes are not made).
  u32 usage;
  u64 size;
  u64 slice_size;
  u64 offset;
  u64 alignment;
  u32 element_bytes;
  u32 standard_mips;
  u32 tail_mips;
  MipOut mips[kMips];
};

struct LayoutOut {
  u64 size;
  u64 alignment;
  u32 mips;
  u32 planes;
  PlaneOut plane[4];
  u32 dimension;
};
static_assert(sizeof(MipOut) == 0x70);
static_assert(sizeof(PlaneOut) == 0x6c8);
static_assert(sizeof(LayoutOut) == 0x1b40);

struct PackedMips {
  u8 standard;
  u8 packed;
  u32 tiles;
  u32 start;
};

struct SubresourceTiling {
  u32 width;
  u16 height;
  u16 depth;
  u32 start;
};

// The object `XGCreateTextureComputer` hands out: its first word points at
// the 13 methods (Win64 functions taking the computer first).
struct Computer;

// The computer's methods as the title calls them, by slot.
using AddRefFn = u32 (*)(Computer*);                                                  // 0x00, 0x08
using LayoutFn = Hresult (*)(Computer*, LayoutOut*);                                  // 0x10
using UnusedFn = Hresult (*)(Computer*);                                              // 0x18.. (not called)
using ElementOffsetFn = u64 (*)(Computer*, u32 plane, u32 mip, u64 x, u32 y, u32 z, u32 sample, u32* bit);  // 0x30
using CopyIntoFn = Hresult (*)(Computer*, u8* tiled, u32 plane, u32 subresource, const u8* linear, u32 row,
                               u32 depth);                                            // 0x40
using CopyFromFn = Hresult (*)(Computer*, u8* linear, u32 plane, u32 subresource, u32 sample, const u8* tiled,
                               u32 row, u32 depth);                                   // 0x48
using TilingFn = Hresult (*)(Computer*, u32* tiles, PackedMips* packed, std::array<u32, 3>* shape, u32* count,
                             u32 first, SubresourceTiling* out);                      // 0x50

// Slot `index` (offset / 8) of a computer's method table, as `F`.
template <class F>
[[nodiscard]] F method(Computer* computer, usize index) noexcept {
  const void* const* const table = *reinterpret_cast<const void* const* const*>(computer);
  return reinterpret_cast<F>(const_cast<void*>(table[index]));
}

// `(desc, flags, out layout)`; the title passes flags 0 and puts the result
// in the description's layout field.
Hresult XGSuggestSwizzleMode(const ResourceDesc* desc, u32 flags, u32* out);
Hresult XGCreateTextureComputer(const ResourceDesc* desc, Computer** out);

[[nodiscard]] HleModule module();

}  // namespace larp::hle::xg
