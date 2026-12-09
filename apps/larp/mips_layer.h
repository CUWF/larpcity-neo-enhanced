// What the mip-streaming replacements (mips.h) ask of the GPU layer: handles
// for the ranges the title asks its allocator for, their reads, views and
// plain images (the Rust's `larp_gpu::mips`). A table of functions, so the
// replacements are the same code over the Rust layer behind its C interface
// (mips_layer_rust.cpp), over the C++ layer once its mips module is ported,
// and over a stand-in in the unit tests.
#pragma once

#include <array>
#include <optional>
#include <utility>

#include "larp/core/base.h"

namespace larp::app::mips {

// What a handle stands for.
enum class Kind : u8 {
  // A level set read whole into a range of its own (the title's fresh
  // range): the levels from `first` on, laid out from offset 0.
  Whole,
  // A texture's in-place memory: every level at its place in the full
  // layout, per slice, of which the levels from `first` on are resident.
  InPlace,
};

// A mip texture's content but its first level: the hash of its mip file's
// path and the texinfo's index in that file.
struct Content {
  u32 path = 0, index = 0;
};

// A range the title asks for.
struct Range {
  Kind kind = Kind::Whole;
  // The title's texinfo (its address: a name for the diagnostics).
  uptr texinfo = 0;
  // The class's key (the class table entry's first qword).
  u64 klass = 0;
  // The console description of the class's full texture.
  std::array<u32, 14> desc{};
  // The first title level the range will hold when its reads have landed.
  u32 first = 0;
  // The bytes the title asked its allocator for.
  u64 size = 0;
  // The title's CPU reads this texture's finest level.
  bool cpu_read = false;
  // A whole range whose bytes are the image of the description shifted to
  // start at `first` (the title's cube view of a whole range).
  bool shifted = false;
  std::optional<Content> content;
};

// A loaded texture at its place.
struct Loaded {
  uptr texture = 0;
  std::array<u32, 14> desc{};
  // The texture's bytes in title memory, whole there, and their size.
  uptr memory = 0;
  u64 size = 0;
  // The start of those bytes the layer keeps as placed, for the title's row
  // reader (`placed_row_prefix`).
  usize row_prefix_len = 0;
};

// Bytes of the layer's, kept until this goes: a plain image of a texture's
// level (tight rows, of blocks for a block-compressed format, slices in
// order) with its measures, or the start of a loaded texture's memory.
struct Bytes {
  const u8* at = nullptr;
  usize len = 0;
  // An image's: the level's width and height in texels, its depth (a
  // volume's) or slices, the bytes of one row (of blocks) and the rows of a
  // slice.
  u32 width = 0, height = 0, depth = 0;
  u32 row_bytes = 0, rows = 0;
  // What keeps the bytes, and what lets go of it (may be null).
  void* token = nullptr;
  void (*free)(void* token) = nullptr;

  Bytes() = default;
  Bytes(const Bytes&) = delete;
  Bytes& operator=(const Bytes&) = delete;
  Bytes(Bytes&& o) noexcept { *this = std::move(o); }
  Bytes& operator=(Bytes&& o) noexcept {
    if (this != &o) {
      reset();
      at = o.at, len = o.len, width = o.width, height = o.height, depth = o.depth;
      row_bytes = o.row_bytes, rows = o.rows, token = o.token, free = o.free;
      o.token = nullptr, o.free = nullptr, o.at = nullptr, o.len = 0;
    }
    return *this;
  }
  ~Bytes() { reset(); }
  void reset() noexcept {
    if (free && token) free(token);
    token = nullptr, free = nullptr, at = nullptr, len = 0;
  }
};

struct Layer {
  u64 (*hand_out)(const Range& range);
  u64 (*hand_out_loaded)(const Loaded& loaded);
  bool (*is_handle)(u64 value);
  bool (*is_loaded)(u64 handle);
  void (*set_levels)(u64 handle, u32 first);
  bool (*wants_reads)(u64 handle);
  void (*not_read)(u64 len);
  u8* (*read_into)(u64 handle, u64 offset, u64 len);
  void (*issued)(u64 handle);
  bool (*reads_pending)(u64 handle);
  void (*release)(u64 handle);
  void (*field_names)(u64 handle, bool names);
  // The layer's view of a handle: the console's resource description (14
  // dwords), its view description (16 dwords), the title's descriptor slot.
  void (*view)(const u32* resource, const u32* desc, u64 slot);
  // The plain image of level 0 kept for a handle handed out with
  // Range::cpu_read; false while there is none.
  bool (*cpu_image)(u64 handle, Bytes* out);
  // The plain image of a loaded handle's level; false for none.
  bool (*level_image)(u64 handle, u32 level, Bytes* out);
  // The first `len` bytes of a loaded handle's memory as placed; false for none.
  bool (*memory_start)(u64 handle, usize len, Bytes* out);
  // The first `len` bytes (fewer where the texture is smaller) kept at the
  // hand-out, while the texture has never shown a resource object; false
  // for none. May be null (a layer that keeps none).
  bool (*placed_row_prefix)(u64 handle, usize len, Bytes* out) = nullptr;
  // Diagnostics only (the mip events' record); may be null.
  void (*swapped)(uptr texinfo, u8 wanted);
};

// The Rust layer's table (mips_layer_rust.cpp); null in a build without it.
[[nodiscard]] const Layer* rust_layer() noexcept;

}  // namespace larp::app::mips
