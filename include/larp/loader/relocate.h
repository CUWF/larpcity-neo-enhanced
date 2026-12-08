// Static data of the title's moved out of its image, with room behind it
// (port of larp-loader/src/relocate.rs). A table the code indexes is copied
// to a block of ours near the image, zeroes behind it, and every
// RIP-relative operand that lands in it is re-aimed at the block. What
// addresses a range is found in the code (candidates from a 4-byte scan,
// confirmed by decoding the function around each with Zydis), checked
// against the count the build's table gives; an absolute pointer into a
// range, or an image-base-relative displacement that could reach it,
// refuses the move.
//
// This file has the read-only half: `search` and `function_ends`, on an
// image mapped in this process. refdiff reloc: identical to the Rust on
// system DLLs mapped with DONT_RESOLVE_DLL_REFERENCES.
#pragma once

#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "larp/core/base.h"

namespace larp::relocate {

struct Moved {
  u32 rva, len;   // where it is in the image
  u32 room;       // bytes it gets in our block (>= len; zeroes behind)
  u32 sites;      // instructions of the build that address it
  // Instructions that reach it from outside it: each one's offset in the image.
  std::span<const u32> extra{};
  // Displacements from a register holding an outside address: field offset, value.
  std::span<const std::pair<u32, i32>> fields{};
};

enum class MoveErrc : u8 { Headers, Sites, Pointer, ImageRelative, Extra, NoRoom, Reach, Protect };

struct MoveError {
  MoveErrc code;
  usize range = 0;  // Sites, Pointer, ImageRelative, Extra
  u32 at = 0;       // the rva (Sites: of the range), or NoRoom's size
  u32 got = 0, want = 0;  // Sites
};

struct Site {
  u32 field;  // the displacement field's offset in the image
  usize range;
};

struct Found {
  std::vector<Site> sites;
  u32 lowest = 0, highest = 0;  // first range's start, last range's end (by rva)
  std::vector<std::pair<u32, u32>> code;  // executable sections [begin, end)
};

// Every reference of the image's code to the ranges, checked against their
// counts. `base`: a PE32+ image mapped in this process.
[[nodiscard]] std::expected<Found, MoveError> search(uptr base, std::span<const Moved> moved);

// The end of each function (from the function table, or for a leaf from its
// first ret within 256 bytes), or nullopt.
[[nodiscard]] std::vector<std::optional<u32>> function_ends(uptr base, std::span<const u32> starts);

#if defined(_WIN32)
// Moves each range to memory of ours near the image (keeping its address
// modulo 64: some stores need alignment) and re-aims the code at it. Returns
// where each range now is. On an error nothing was changed, except Protect:
// a code section that could not be made writable after others were.
// `base`: the title's image of the build `moved` was written for; no title
// code runs yet.
[[nodiscard]] std::expected<std::vector<uptr>, MoveError> move_data(uptr base, std::span<const Moved> moved);
#endif

}  // namespace larp::relocate
