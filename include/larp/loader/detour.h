// Detours: our code in place of a title function, which stays callable
// (port of larp-loader detour.rs).
//
//   function:  jmp relay              ; E9 rel32, over its first instructions
//   relay:     jmp [rip+0]; <hook>    ; FF 25 00000000, imm64
//   original:  <the instructions the jump displaced>
//              jmp [rip+0]; <function + their length>
//
// No decoder: the caller names the displaced bytes (whole instructions, 5 to
// 19 bytes, from the disassembly of the one build the hook is for) and where
// their RIP-relative displacements lie; the bytes are compared with the
// image first, so another build is refused, not broken. Relay pages lie
// within rel32 reach (tls::near_block); all writes happen before the title runs.
#pragma once

#include <atomic>
#include <expected>
#include <optional>
#include <span>

#include "larp/core/base.h"

namespace larp::detour {

inline constexpr usize kMaxDisplaced = 19;

enum class Errc : u8 { Length, Displacement, OtherCode, NoRoom, Reach, Protect };
struct Error {
  Errc code;
  uptr at = 0;  // the length, offset or address the error is about
};
template <class T = void>
using Res = std::expected<T, Error>;

// Puts `hook` in place of the function at `target`, whose first bytes are
// `displaced`; stores in `original` what to call for the function as it was.
[[nodiscard]] Res<> detour(uptr target, std::span<const u8> displaced, std::span<const usize> rip_relative, uptr hook,
                           std::atomic<uptr>& original) noexcept;
// Puts `hook` in place of the function for good (nothing of it is kept).
[[nodiscard]] Res<> replace(uptr target, std::span<const u8> entry, uptr hook) noexcept;
// Makes the call at `target` (E8 rel32, bytes `old`) call `hook`.
[[nodiscard]] Res<> call_site(uptr target, std::span<const u8, 5> old, uptr hook) noexcept;
// `len` zeroed writable bytes a rel32 in code near `target` reaches.
[[nodiscard]] Res<uptr> near_data(uptr target, usize len) noexcept;
// Writes `new_bytes` over the instructions `old` at `target`.
[[nodiscard]] Res<> patch(uptr target, std::span<const u8> old, std::span<const u8> new_bytes) noexcept;
// Puts `stub` (position independent, ends in ret) near `target` and writes a
// call to it over the instructions `old` (the rest become nops).
[[nodiscard]] Res<> call_stub(uptr target, std::span<const u8> old, std::span<const u8> stub) noexcept;

}  // namespace larp::detour
