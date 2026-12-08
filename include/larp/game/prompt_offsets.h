// Where a build keeps what the key-cap prompt hook needs (larp-game
// prompts.rs of the released Rust build, 06c7b857: PointerOffset, CodeOffset,
// HookOffsets). Apart from prompts.h so that the build list (builds.h) can
// hold them without the rest.
#pragma once

#include "larp/core/base.h"

namespace larp::game::prompts {

/// An offset from an image's base to an 8-byte pointer.
struct PointerOffset {
  u32 value = 0;
  friend constexpr bool operator==(const PointerOffset&, const PointerOffset&) = default;
};

/// An offset from an image's base to a function's first instruction.
struct CodeOffset {
  u32 value = 0;
  friend constexpr bool operator==(const CodeOffset&, const CodeOffset&) = default;
};

/// Where a build keeps what the hook needs.
struct HookOffsets {
  /// The pointer through which the UI runtime calls the function that
  /// builds a movie's address from a request.
  PointerOffset movie_address_builder;
  /// The function that assigns C text to a UI runtime string.
  CodeOffset string_assign;
  friend constexpr bool operator==(const HookOffsets&, const HookOffsets&) = default;
};

}  // namespace larp::game::prompts
