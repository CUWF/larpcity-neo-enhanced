// The loader's errors as the Rust's `Display` prints them, for the lines the
// title hooks log (apps/larp mips, subrender).
#pragma once

#include <format>
#include <string>

#include "larp/loader/detour.h"
#include "larp/loader/relocate.h"

namespace larp::app {

inline std::string detour_text(const detour::Error& e) {
  switch (e.code) {
    case detour::Errc::Length:
      return std::format("a detour displaces 5 to {} bytes and a patch as many as it replaces, not {}",
                         detour::kMaxDisplaced, e.at);
    case detour::Errc::Displacement: return std::format("a displacement at {} is not inside the displaced bytes", e.at);
    case detour::Errc::OtherCode: return std::format("the code at {:#x} is not the code the hook was written for", e.at);
    case detour::Errc::NoRoom: return std::format("no free page near {:#x}", e.at);
    case detour::Errc::Reach: return std::format("{:#x} is out of reach of a 32-bit displacement", e.at);
    case detour::Errc::Protect: return std::format("the code at {:#x} cannot be made writable", e.at);
  }
  return "a detour error";
}

inline std::string move_text(const relocate::MoveError& e) {
  using relocate::MoveErrc;
  switch (e.code) {
    case MoveErrc::Headers: return "the image's headers cannot be read";
    case MoveErrc::Sites:
      return std::format("range {} (title+{:#x}) has {} references in this image, not {}", e.range, e.at, e.got, e.want);
    case MoveErrc::Pointer: return std::format("an absolute pointer at title+{:#x} points into range {}", e.at, e.range);
    case MoveErrc::ImageRelative:
      return std::format("the operand at title+{:#x} may address range {} from the image base", e.at, e.range);
    case MoveErrc::Extra:
      return std::format("the instruction at title+{:#x} named for range {} has no RIP-relative operand", e.at, e.range);
    case MoveErrc::NoRoom: return std::format("no room near the image for {:#x} bytes", e.at);
    case MoveErrc::Reach:
      return std::format("the block of ours is out of reach of the reference at title+{:#x}", e.at);
    case MoveErrc::Protect: return std::format("the code at title+{:#x} cannot be made writable", e.at);
  }
  return "a move error";
}

}  // namespace larp::app
