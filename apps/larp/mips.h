// Mip streaming's functions that name memory, replaced whole (port of the
// Rust front end's mips.rs; the build's table is larp/game/mips.h). What each
// replacement is and why is told at the top of mips.cpp.
#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/game/mips.h"
#include "mips_layer.h"

namespace larp::app::mips {

// Replaces streamed textures' functions that name memory (mip streaming's
// and loaded textures') in the image at `base`, over `layer`. All or none:
// every entry is compared before the first is written. The layer serves mip
// levels and loaded textures only under handles, so a build with no table,
// or an image whose entries are not the code the table names, is an error
// that stops the run. Call before the title runs, after the stream pager's
// hooks.
[[nodiscard]] std::expected<void, std::string> install(std::string_view blake3_hex, uptr base, const Layer* layer);

// The calling thread's static TLS block of the title's (the loader maps the
// title as a library with a TLS index of its own).
[[nodiscard]] uptr title_tls_block() noexcept;

namespace detail {

// The title's test at a release: a rounded size that is not a multiple of
// 64 KiB is a small range.
[[nodiscard]] constexpr bool small(u32 size) noexcept { return static_cast<u16>(size) != 0; }
// The block formats, as the title tests a format byte (70..84, 94..99, 121..124).
[[nodiscard]] constexpr bool block_format(u8 format) noexcept {
  return static_cast<u8>(format - 70) < 15 || static_cast<u8>(format - 94) < 6 || static_cast<u8>(format - 121) < 4;
}

// The plain image of a texture's level, as the title lays one out: rows of
// `row` bytes (of blocks for a block format) at a pitch of `row`, `rows` of
// them, `depth` slices at a pitch of `slice`.
struct Measures {
  u32 row, slice, rows, depth;
};
// Copies `image` into `len` bytes at `to` laid out by `m`; `what` names the
// reader. Measures that differ from the image's are said; what lies in both
// is copied.
void lay_out(const Bytes& image, Measures m, u8* to, usize len, std::string_view what);

// A layout object of this module's: 72 bytes in the shape of the title's
// layout object, its fields what the title's would hold for a plain image of
// the level, and a vtable whose eight entries answer for that plain image.
struct LayoutVtable;
struct PlainLayout {
  const LayoutVtable* vtable;
  u64 computer;            // +8: the title's texture computer; none
  u32 tiled_row;           // +16: the row pitch of the level's tiled image; here the plain one
  u32 level;               // +20
  u32 subresource;         // +24: level + slice * levels
  u32 slice_index;         // +28: the slice the texel offset takes in place of the caller's z (0: none)
  u32 row;                 // +32 the row pitch
  u32 slice;               // +36 the slice pitch
  u32 rows;                // +40 the rows (of blocks)
  u32 depth;               // +44 the slices
  u32 bytes_per_element;   // +48: the format's bits per element / 8
  u32 pad;
  u64 size;                // +56 the tiled image's bytes: here the plain image's
  u64 slice_size;          // +64 a tiled slice's
  // The layer's, past the title's 72 bytes: the bytes of an element, of a
  // block for a block format (whose readers pass block coordinates).
  u32 element;
};
// The title's eight layout entries, in its order.
struct LayoutVtable {
  PlainLayout* (*destroy)(PlainLayout*, u32);                           // +0
  u32 (*bytes_per_element)(const PlainLayout*);                        // +8
  u64 (*texel_offset)(const PlainLayout*, u32 x, u32 y, u32 z, u32);   // +16
  u32 (*linear_offset)(const PlainLayout*, u32 x, u32 y, u32 z);       // +24
  u8 (*tile_copy)(const PlainLayout*, u8* to, const u8* from);         // +32
  u8 (*detile_copy)(const PlainLayout*, u8* to, const u8* from);       // +40
  u64 (*slice_size)(const PlainLayout*);                               // +48
  u32 (*plain_size)(const PlainLayout*);                               // +56
};
[[nodiscard]] const LayoutVtable& layout_vtable() noexcept;

// For the unit tests: the table, the image's base and the layer set without
// touching any code, and the replacements themselves.
void set_for_test(const game::mips::Mips* table, uptr base, const Layer* layer) noexcept;
struct Replacements {
  u64 (*residency_update)(u64 job);
  u64 (*release_levels)(u64 texinfo, u64 entry);
  u64 (*release_ready)(u64 key, u64 levels, u64 old);
  u64 (*drop_ready)(u64 texinfo, u64 levels);
  u64 (*swap_in)(u64 texinfo, u64 entry);
  u64 (*slot_free_memory)(u64 texinfo, u64 at_texture);
  u64 (*gpu_address)(u64 texture);
};
[[nodiscard]] Replacements replacements() noexcept;

// The number of rows and the words of a row the title's row reader takes
// from a texture's width (`tex_rows_u32_read_from_memory_q`).
[[nodiscard]] constexpr std::pair<u32, u32> row_dimensions(u16 width) noexcept {
  const u32 shift = 8u - (width & 7u);
  return {static_cast<u32>(width) >> shift, 1u << shift};
}
// The bytes the row reader takes for loaded handle `handle` (the layer's
// kept prefix first, else its rebuilt memory's start).
[[nodiscard]] std::vector<u8> rows_memory_for_test(u64 handle, usize len);

}  // namespace detail

}  // namespace larp::app::mips
