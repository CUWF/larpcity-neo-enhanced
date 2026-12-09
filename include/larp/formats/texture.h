// Texture layouts of the console GPU (RDNA2, GFX10.3): a texture's size and
// alignment, where each mip and array slice starts, the address of each
// element, and copies between tiled memory and linear rows.
//
// Units: an element is a texel, or a 4x4 block of a block-compressed
// format. Mips of one array slice (or one depth slab of a thick 3D texture)
// are stored together, smallest first: the mip tail (the small mips sharing
// one block) at offset 0, mip 0 last.
//
// The algorithm follows AMD's address library (addrlib), as shipped in Mesa
// under `src/amd/addrlib`: block dimensions, mip placement and mip tails
// from `gfx10addrlib.cpp` and `addrlib2.cpp`
// (`ComputeSurfaceInfoMacroTiled`, `ComputeThinBlockDimension`,
// `GetMipTailDim`, `GetMaxNumMipsInTail`, `HwlComputeSurfaceInfoLinear`,
// `ComputeSurfaceAddrFromCoordMacroTiled`), and the 256-byte micro tile
// patterns from `gfx10SwizzlePattern.h` (the RB+ tables, as on RDNA2).
// addrlib carries this notice:
//
// Copyright (C) 2007-2026 Advanced Micro Devices, Inc. All rights reserved.
// SPDX-License-Identifier: MIT
//
// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the
// "Software"), to deal in the Software without restriction, including
// without limitation the rights to use, copy, modify, merge, publish,
// distribute, sublicense, and/or sell copies of the Software, and to permit
// persons to whom the Software is furnished to do so, subject to the
// following conditions: the above copyright notice and this permission
// notice shall be included in all copies or substantial portions of the
// Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
// EXPRESS OR IMPLIED.
//
// Ported from larp-formats texture.rs as released (commit 06c7b857); results
// are identical to the Rust (see design/PROGRESS.md row 9 and `refdiff
// texture`).
#pragma once

#include <array>
#include <optional>
#include <span>
#include <vector>

#include "larp/core/base.h"

namespace larp::tex {

// The Rust module's error variants. Every Error returned here carries the
// variant's index in Error::site:
//   Invalid (0, Errc::Malformed): the description makes no texture (zero
//     size, bad element size, a mode this dimension cannot use, too many
//     mips), or a coordinate, mip or slice lies outside it.
//   Unsupported (1, Errc::Unsupported): a valid layout whose addressing is
//     not implemented here.
//   TooSmall (2, Errc::OutOfRange): a buffer is smaller than the layout or
//     the rows need.
//   kSiteInternal (3, Errc::OutOfRange): where the Rust would panic on an
//     index out of bounds. Not reachable through make(); kept so no path
//     reads or writes outside a buffer.
enum class TexError : u16 { Invalid = 0, Unsupported = 1, TooSmall = 2 };
inline constexpr u16 kSiteInternal = 3;

// A swizzle mode, by its hardware number (addrlib's `ADDR_SW_*` order).
struct Swizzle {
  u32 value = 0;

  static const Swizzle kLinear;
  static const Swizzle k256bS;
  static const Swizzle k256bD;
  static const Swizzle k4kbS;
  static const Swizzle k4kbD;
  static const Swizzle k64kbS;
  static const Swizzle k64kbD;
  static const Swizzle k64kbST;
  static const Swizzle k64kbDT;
  static const Swizzle k4kbSX;
  static const Swizzle k4kbDX;
  static const Swizzle k4kbRX;
  static const Swizzle k64kbZX;
  static const Swizzle k64kbSX;
  static const Swizzle k64kbDX;
  static const Swizzle k64kbRX;

  // log2 of the block size in bytes (0 for linear); nullopt for modes GFX10
  // does not have.
  [[nodiscard]] constexpr std::optional<u32> block_log2() const noexcept {
    switch (value) {
      case 0: return 0;
      case 1: case 2: return 8;
      case 5: case 6: case 21: case 22: case 23: return 12;
      case 9: case 10: case 17: case 18: case 24: case 25: case 26: case 27: return 16;
      default: return std::nullopt;
    }
  }

  [[nodiscard]] constexpr bool standard() const noexcept {
    return value == 1 || value == 5 || value == 9 || value == 17 || value == 21 || value == 25;
  }
  [[nodiscard]] constexpr bool display() const noexcept {
    return value == 2 || value == 6 || value == 10 || value == 18 || value == 22 || value == 26;
  }
  [[nodiscard]] constexpr bool z_order() const noexcept { return value == 24; }

  // Pipe and bank XOR modes (`_T`, `_X`): their addresses depend on the
  // GPU's pipe configuration.
  [[nodiscard]] constexpr bool xor_() const noexcept { return value >= 16; }

  friend constexpr bool operator==(const Swizzle&, const Swizzle&) = default;
};
inline constexpr Swizzle Swizzle::kLinear{0};
inline constexpr Swizzle Swizzle::k256bS{1};
inline constexpr Swizzle Swizzle::k256bD{2};
inline constexpr Swizzle Swizzle::k4kbS{5};
inline constexpr Swizzle Swizzle::k4kbD{6};
inline constexpr Swizzle Swizzle::k64kbS{9};
inline constexpr Swizzle Swizzle::k64kbD{10};
inline constexpr Swizzle Swizzle::k64kbST{17};
inline constexpr Swizzle Swizzle::k64kbDT{18};
inline constexpr Swizzle Swizzle::k4kbSX{21};
inline constexpr Swizzle Swizzle::k4kbDX{22};
inline constexpr Swizzle Swizzle::k4kbRX{23};
inline constexpr Swizzle Swizzle::k64kbZX{24};
inline constexpr Swizzle Swizzle::k64kbSX{25};
inline constexpr Swizzle Swizzle::k64kbDX{26};
inline constexpr Swizzle Swizzle::k64kbRX{27};

enum class Dimension : u8 { Tex1d, Tex2d, Tex3d };

// One plane of a texture.
struct Desc {
  Dimension dimension = Dimension::Tex2d;
  // In texels.
  u32 width = 0;
  u32 height = 0;
  // Depth of a 3D texture, else the array size.
  u32 depth = 0;
  u32 mips = 0;
  // 1, 2, 4, 8 or 16.
  u32 element_bytes = 0;
  // Texels per element side: 1, or 4 for block compression.
  u32 block = 0;
  u32 samples = 0;
  Swizzle swizzle;

  friend constexpr bool operator==(const Desc&, const Desc&) = default;
};

struct Tail {
  u32 offset = 0;
  u32 x = 0;
  u32 y = 0;
  u32 z = 0;

  friend constexpr bool operator==(const Tail&, const Tail&) = default;
};

// Where one mip lives inside a slice.
struct Mip {
  // Size in elements (depth 1 unless the texture is 3D).
  u32 width = 0;
  u32 height = 0;
  u32 depth = 0;
  // Padded size in elements: whole blocks, or the tail's share of one.
  u32 pitch = 0;
  u32 rows = 0;
  u32 depth_pitch = 0;
  // Byte offset of its first block in the slice (0 in the tail).
  u64 offset = 0;
  // In the mip tail: byte offset inside the tail block and the element
  // position the mip starts at.
  std::optional<Tail> tail;

  friend constexpr bool operator==(const Mip&, const Mip&) = default;
};

namespace detail {
// Block-local byte offsets and the copy plan of one swizzle pattern
// (texture.cpp).
struct SwizzleTable;
}  // namespace detail

struct Layout {
  Desc desc;
  // Block dimensions in elements (linear: the pitch alignment, 1, 1).
  std::array<u32, 3> block{};
  // 3D blocks span `block[2]` depth slices (GFX10 3D `S` and `D` modes).
  bool thick = false;
  // Array slices, depth slabs of `block[2]` slices (thick), or depth
  // slices (thin and linear 3D).
  u32 slices = 0;
  // Bytes of one slice: its whole mip chain.
  u64 slice_size = 0;
  u64 size = 0;
  u64 alignment = 0;
  // The first mip in the tail; `mips.size()` without one.
  u32 first_tail_mip = 0;
  std::vector<Mip> mips;

  // Rust: Layout::new.
  [[nodiscard]] static Result<Layout> make(const Desc& desc);

  // Whether offset() and the copies work for this layout: linear and the
  // modes without pipe or bank XOR, single-sampled.
  //
  // shortcut: no addressing for the XOR modes (`_X`, `_T`) and MSAA;
  // they need the GPU's pipe and bank configuration (Series X and S
  // differ). Titles use them for render targets and depth, which the
  // host renders; add them when a title copies into or out of one.
  [[nodiscard]] bool addressable() const noexcept {
    return desc.swizzle == Swizzle::kLinear || table_ != nullptr;
  }

  // Byte offset of element (`x`, `y`) of mip `mip` in array slice or
  // depth slice `z`. Coordinates must lie inside the mip.
  [[nodiscard]] Result<u64> offset(u32 mip, u32 x, u32 y, u32 z) const noexcept;

  // Depth slices a subresource of mip `mip` covers: the mip's depth for
  // 3D textures, else 1 (one array slice). 0 for a mip the layout lacks.
  [[nodiscard]] u32 subresource_depth(u32 mip) const noexcept;

  // The bytes from the texture's start that mip `first` and the smaller
  // ones take: the smaller a mip, the nearer the start it lies, so a
  // title that streams textures has memory for the smaller mips only and
  // another texture right behind them. All of the layout where slices
  // follow each other (each holds its whole chain).
  [[nodiscard]] u64 bytes_from(u32 first) const noexcept;

  // Copies one subresource out of tiled memory (the whole texture, `size`
  // bytes, or the bytes_from() of the mip) into linear rows: mip `mip` of
  // array slice `slice` (3D: every depth slice of the mip, `slice` 0).
  // Rows are `row_pitch` bytes apart, depth slices `depth_pitch`.
  // The two buffers must not overlap.
  [[nodiscard]] Result<void> detile(std::span<const u8> tiled, u32 mip, u32 slice, std::span<u8> linear,
                                    usize row_pitch, usize depth_pitch) const;

  // The reverse of detile(): linear rows into tiled memory.
  [[nodiscard]] Result<void> tile(std::span<u8> tiled, u32 mip, u32 slice, std::span<const u8> linear,
                                  usize row_pitch, usize depth_pitch) const;

  friend bool operator==(const Layout&, const Layout&) = default;

 private:
  struct Split {
    u32 slice;
    u32 z;
  };
  static Layout make_linear(const Desc& d);
  static Result<Layout> make_tiled(const Desc& d, u32 block_log2);
  [[nodiscard]] Split split(u32 z) const noexcept;
  [[nodiscard]] u64 row(const Mip& m, u32 y, u32 z) const noexcept;
  [[nodiscard]] u64 column(const Mip& m, u32 x) const noexcept;
  Result<void> walk(bool to_linear, std::span<const u8> src, std::span<u8> dst, u32 mip, u32 slice,
                    usize row_pitch, usize depth_pitch) const;

  // log2(block[i]), for shift and mask coordinate arithmetic.
  std::array<u8, 3> block_log2_{};
  // Block-local byte offsets and the strip plan, one shared table per
  // (kind, element size, block size); null for linear and unsupported modes.
  // Two layouts are equal when they name the same table, as in the Rust.
  const detail::SwizzleTable* table_ = nullptr;
};

// What a DXGI format stores per element: bytes, texels per element side
// (4 for block compression), and whether its stencil is a second plane
// (the GPU keeps depth and stencil apart).
struct Format {
  u32 bytes = 0;
  u32 block = 0;
  bool stencil = false;

  friend constexpr bool operator==(const Format&, const Format&) = default;
};

// By DXGI format number. nullopt for 96-bit, 1-bit, packed 4:2:2 and video
// formats.
//
// shortcut: those formats have no layout here; add them when a title uses
// one.
[[nodiscard]] std::optional<Format> format(u32 dxgi) noexcept;

// A texture as the console allocates it: a D3D12-style description with
// a swizzle mode.
struct TextureDesc {
  Dimension dimension = Dimension::Tex2d;
  // In texels.
  u32 width = 0;
  u32 height = 0;
  // Depth of a 3D texture, else the array size.
  u32 depth_or_array = 0;
  // 0: the full chain.
  u32 mips = 0;
  // DXGI format number.
  u32 format = 0;
  u32 samples = 0;
  Swizzle swizzle;

  friend constexpr bool operator==(const TextureDesc&, const TextureDesc&) = default;
};

struct Plane {
  // From the start of the texture.
  u64 offset = 0;
  bool stencil = false;
  Layout layout;

  friend bool operator==(const Plane&, const Plane&) = default;
};

// Every data plane of a texture (depth, then stencil), placed one after
// the other.
//
// shortcut: no compression metadata planes (HTILE, CMASK, FMASK, DCC);
// the console adds them to render targets and depth buffers unless the
// description denies them, so those are smaller here than on the console.
// The host GPU renders them, so nothing reads that memory; add the planes
// if a title sizes a pool from console sizes and runs out.
struct Texture {
  std::vector<Plane> planes;
  u64 size = 0;
  u64 alignment = 0;

  // Rust: Texture::new.
  [[nodiscard]] static Result<Texture> make(const TextureDesc& desc);

  friend bool operator==(const Texture&, const Texture&) = default;
};

}  // namespace larp::tex
