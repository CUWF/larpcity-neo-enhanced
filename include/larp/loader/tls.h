// Static TLS of an executable mapped as a DLL (port of larp-loader tls.rs).
//
// An exe always gets TLS index 0, so title code reaches its block as
// `mov r64, gs:[0x58]` then `[r64]`, without reading `_tls_index`. Mapped as
// a DLL, the image gets another index: every such load becomes a call to a
// per-register thunk that yields `&array[index]`, and `_tls_index` is set to
// 0. Also here: memory of ours within rel32 reach of the image, which the
// thunks, detours and moved data live in.
#pragma once

#include <array>
#include <optional>
#include <span>

#include "larp/core/base.h"

namespace larp::pe {
struct ImageInfo;
}

namespace larp::tls {

inline constexpr usize kLoadLen = 9;     // 65 REX 8B ModRM 25 58 00 00 00
inline constexpr usize kThunkSize = 32;  // one per register, 16 in a page

// The TLS index the OS gave the title's image, once redirect() ran.
[[nodiscard]] std::optional<u32> title_tls_index() noexcept;

// Rewrites each `mov r64, gs:[0x58]` (r64 not RSP) in `code`, which is at
// address `at`, as `call thunks + r * 32; nop4`. Returns how many. A byte
// match, not a decode (in the title every hit is an instruction start).
// A thunk out of rel32 reach of a site is an error (Errc::OutOfRange) before
// that site's bytes are written; sites patched earlier in `code` stay patched.
[[nodiscard]] Result<usize> patch(std::span<u8> code, uptr at, uptr thunks) noexcept;

// The 16 thunks for `index`: `mov r, gs:[0x58]; lea r, [r + index*8]; ret`.
[[nodiscard]] std::array<u8, 16 * kThunkSize> thunk_page(u32 index) noexcept;

// `len` writable zeroed bytes within rel32 reach of [base, base + size):
// below the image first, then above, 64 KiB steps, 1 GiB each side. Leaked.
[[nodiscard]] Result<u8*> near_block(uptr base, usize size, usize len) noexcept;

// Redirects the image's TLS-array loads if the OS gave it an index other
// than 0. Returns the number of loads patched. `base`: the image `info`
// describes, mapped and not yet running.
[[nodiscard]] Result<usize> redirect(uptr base, const pe::ImageInfo& info) noexcept;

}  // namespace larp::tls
