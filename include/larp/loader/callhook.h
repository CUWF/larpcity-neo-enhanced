// Ported from Darner (darner-loader `callhook.rs`, v2026.12.04.01), by way
// of larp-loader callhook.rs.
//
// Small hooks in the title's code: a `call rel32` redirected to a thunk
// (call-site redirect), or a function entry turned into a jump to one (entry
// hook). Same mechanism as the static TLS redirect (tls.h): generated code
// on a page within `rel32` reach of the image, the title's bytes rewritten
// while no title code runs, after checking them.
//
// The thunk saves every volatile register, the flags and xmm0-5, calls a
// routine of ours with a pointer to the saved general registers (Regs),
// restores everything, runs the bytes it replaced (an entry hook's prologue;
// nothing for a call site) and jumps on to the original code: the title sees
// the same registers, flags and stack as without it. The routine runs on a
// 16-byte aligned stack with its shadow space.
//
// A routine may replace Regs::ret (the return address of the call being
// made) with an after_stub: the function then returns there, the stub calls
// a second routine with the function's `rax` and a slot to put the real
// return address in, and returns there with `rax` and xmm0 as the function
// left them.
#pragma once

#include <span>
#include <vector>

#include "larp/core/base.h"

namespace larp::callhook {

// The general registers as the thunk saved them, lowest address first;
// `ret` is the return address on the stack (writable: see above).
struct Regs {
  u64 r11;
  u64 r10;
  u64 r9;
  u64 r8;
  u64 rdx;
  u64 rcx;
  u64 rax;
  u64 flags;
  u64 ret;
};
static_assert(sizeof(Regs) == 9 * 8);

// Called before the hooked code, with the saved registers.
using Before = void (*)(Regs*);
// Called when a function whose return an after_stub took returns: its
// `rax`, and the slot to write the real return address into.
using After = void (*)(u64, u64*);

// Whether `code` (5 bytes at address `site`) is `call target`.
[[nodiscard]] bool is_call_to(std::span<const u8> code, uptr site, uptr target) noexcept;

// Redirects the `call target` at `site` to a thunk that runs `before`, then
// `target`. Refuses (and changes nothing) unless the 5 bytes there are that
// call. `site` is mapped title code that no thread runs yet.
[[nodiscard]] Result<void> redirect_call(uptr site, uptr target, Before before) noexcept;

// Turns the function entry at `entry`, whose first bytes must be `prologue`
// (whole instructions, position independent, at least 5 bytes), into a jump
// to a thunk that runs `before`, then the prologue, then the function from
// `entry + prologue.size()`. Refuses (and changes nothing) if the bytes
// differ. `entry` is mapped title code that no thread runs yet, and no code
// jumps into the middle of the prologue.
[[nodiscard]] Result<void> hook_entry(uptr entry, std::span<const u8> prologue, Before before) noexcept;

// Writes `new_bytes` over the code at `at` if the bytes there are `expected`
// (refuses, changing nothing, otherwise; the log names what is there). `at`
// is mapped title code that no thread runs yet.
[[nodiscard]] Result<void> patch_bytes(uptr at, std::span<const u8> expected, std::span<const u8> new_bytes) noexcept;

// The address of a stub that calls `after` (see above); one per routine,
// made once.
[[nodiscard]] Result<uptr> after_stub(After after) noexcept;

namespace detail {

// The thunk: saves, calls `before`, restores, runs `replaced`, jumps to
// `resume`. Position independent.
[[nodiscard]] std::vector<u8> before_thunk(uptr before, std::span<const u8> replaced, uptr resume);
// The stub a function returns to when a Before routine took its return.
[[nodiscard]] std::vector<u8> after_code(uptr after);

}  // namespace detail

}  // namespace larp::callhook
