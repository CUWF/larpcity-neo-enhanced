// Something of ours done right after one call in the title's code returns,
// whatever the function called takes and returns (port of larp-loader
// after.rs).
//
// The call (`E8 rel32`) is aimed at a stub that names the site and jumps to
// a thunk. The thunk keeps the return address aside, puts its own second
// half in its place and jumps to the function the title called, which so
// runs with the argument registers (rcx, rdx, r8, r9, r10, xmm0 to xmm3) and
// the stack exactly as the title set them. When it returns, the thunk calls
// what was asked for, with the first argument (rcx) the function was called
// with, and returns to the title with the function's rax and xmm0. While the
// function runs, a walk of the thread's stack is wrong above it: the address
// it returns to is no function's.
#pragma once

#include <span>

#include "larp/core/base.h"
#include "larp/loader/detour.h"

namespace larp::after {

// Makes the call at `target` (the bytes `old`, `E8 rel32`) run `after` when
// the function it names has returned, with the rcx that function was called
// with and `cookie`.
//
// `target` is a call instruction of mapped title code with the bytes `old`;
// the function it names returns to its caller (no jump out past it, no
// exception through it); no title code runs yet.
[[nodiscard]] detour::Res<> call_after(uptr target, std::span<const u8, 5> old, void (*after)(uptr, uptr),
                                       uptr cookie) noexcept;

}  // namespace larp::after
