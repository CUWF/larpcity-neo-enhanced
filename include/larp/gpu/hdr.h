// HDR10 presentation (port of larp-gpu hdr.rs; LARP_HDR=1): the host
// display's HDR luminance from IDXGIOutput6::GetDesc1 for the title's ask to
// turn HDR on, and the swap chain's color space
// (DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020).
#pragma once

#include <array>
#include <optional>
#include <string_view>

#include "larp/core/base.h"

struct IDXGISwapChain3;

namespace larp::gpu::hdr {

// Whether HDR10 output was opted in with LARP_HDR=1 (read once).
[[nodiscard]] bool hdr_enabled();

// Whether a LARP_HDR value asks for HDR10: `1`, the spaces around it left out
// (a cmd line's `set LARP_HDR=1 && ...` leaves `1 `).
[[nodiscard]] bool asked_on(std::string_view value) noexcept;

// Whether the swap chain is presenting in HDR10 (PQ / BT.2020) now.
[[nodiscard]] bool hdr_active() noexcept;

// The SDR UI's paper white in nits on an HDR10 output
// (LARP_HDR_PAPER_WHITE, 80 to 500, default 150; read once).
[[nodiscard]] f32 paper_white();

// The host display's HDR luminance {min, max, max full frame} in nits when
// LARP_HDR=1 and the Windows display is in HDR mode (asked once).
[[nodiscard]] std::optional<std::array<f32, 3>> display_info();

// Sets the swap chain's color space: HDR10 when LARP_HDR=1 is active and the
// back buffer is 10-bit (`format`, a DXGI_FORMAT, is R10G10B10A2_UNORM).
void apply_swap_chain(IDXGISwapChain3* swap_chain, u32 format);

namespace detail {
// Rust's `str::parse::<f32>`: the number `text` is in whole (an optional
// sign, then `inf`, `infinity` or `nan` in any case, or decimal digits with
// an optional point and exponent), rounded to the nearest f32; none for
// anything else.
[[nodiscard]] std::optional<f32> parse_f32(std::string_view text) noexcept;
// paper_white's value for what the variable says (none: not set).
[[nodiscard]] f32 paper_white_of(std::optional<std::string_view> value) noexcept;
// The luminances display_info answers with for what the output reports and
// what LARP_HDR_MAX_NITS says (none: not set, or no number).
[[nodiscard]] std::array<f32, 3> luminance(f32 min, f32 max, f32 max_full, std::optional<std::string_view> max_nits) noexcept;
}  // namespace detail

}  // namespace larp::gpu::hdr
