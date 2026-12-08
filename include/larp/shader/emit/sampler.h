// Immediate samplers (port of larp-shader emit/sampler.rs): the console's
// four sampler words (the GPU's public SQ_IMG_SAMP_WORD0-3 layout) as a D3D12
// static sampler.
//
// Word 0: address modes x, y, z (bits 0-8, 3 each), log2 of the maximum
// anisotropy (9-11), comparison function (12-14), reduction (29-30: 0
// filtering, 1 minimum, 2 maximum). Word 1: minimum and maximum LOD (0-11,
// 12-23, unsigned 4.8). Word 2: LOD bias (0-13, signed 5.8), magnification
// and minification filters (20-21, 22-23: point, linear, anisotropic point,
// anisotropic linear), mip filter (26-27: none, point, linear). Word 3:
// border colour (30-31: transparent black, opaque black, opaque white,
// custom).
//
// Comparison is the sampling instruction's, not the sampler's: the console
// encodes a comparison function in every sampler (D3D's default, less or
// equal, when unused).
#pragma once

#include <array>

#include "larp/core/base.h"

namespace larp::shader::emit {

// A static sampler in D3D12 terms; the integers are the D3D12_FILTER,
// D3D12_TEXTURE_ADDRESS_MODE, D3D12_COMPARISON_FUNC and
// D3D12_STATIC_BORDER_COLOR values. The floats come from fixed-point
// fields: never NaN.
struct StaticSampler {
  u32 filter = 0;
  // U, V, W.
  std::array<u32, 3> address{};
  f32 mip_lod_bias = 0;
  u32 max_anisotropy = 0;
  u32 comparison = 0;
  u32 border = 0;
  f32 min_lod = 0;
  f32 max_lod = 0;

  friend constexpr bool operator==(const StaticSampler&, const StaticSampler&) = default;

  // Decodes the four sampler words.
  [[nodiscard]] static constexpr StaticSampler from_words(const std::array<u32, 4>& w) noexcept {
    const auto bits = [](u32 word, u32 at, u32 n) { return (word >> at) & ((u32{1} << n) - 1); };
    // wrap, mirror, clamp, mirror once; the half-border modes have no D3D
    // form and become their nearest.
    constexpr std::array<u32, 8> kAddress = {1, 2, 3, 5, 3, 5, 4, 5};
    const u32 mag = bits(w[2], 20, 2);
    const u32 min = bits(w[2], 22, 2);
    const u32 mip = bits(w[2], 26, 2);
    const u32 red = bits(w[0], 29, 2);
    const u32 reduction = red == 1 ? 2 : red == 2 ? 3 : 0;
    const u32 filter = mag >= 2 || min >= 2 ? 0x55 | (reduction << 7)
                                            : ((min & 1) << 4) | ((mag & 1) << 2) | (mip == 2 ? 1u : 0u) | (reduction << 7);
    const auto lod = [](u32 v) { return static_cast<f32>(v) / 256.0f; };
    // Without a mip filter the base level is sampled.
    const f32 min_lod = mip == 0 ? 0.0f : lod(bits(w[1], 0, 12));
    const f32 max_lod = mip == 0 ? 0.0f : lod(bits(w[1], 12, 12));
    // The 14-bit bias, sign-extended.
    const u32 raw = bits(w[2], 0, 14);
    const i32 bias = static_cast<i32>(raw) - ((raw & 0x2000) != 0 ? 0x4000 : 0);
    const u32 aniso = bits(w[0], 9, 3);
    return {
        .filter = filter,
        .address = {kAddress[bits(w[0], 0, 3)], kAddress[bits(w[0], 3, 3)], kAddress[bits(w[0], 6, 3)]},
        .mip_lod_bias = static_cast<f32>(bias) / 256.0f,
        .max_anisotropy = u32{1} << (aniso < 4 ? aniso : 4),
        .comparison = bits(w[0], 12, 3) + 1,
        // shortcut: a custom border colour (type 3, a table entry) becomes
        // transparent black; upgrade when a title uses one.
        .border = bits(w[3], 30, 2) % 3,
        .min_lod = min_lod,
        .max_lod = max_lod,
    };
  }
};

}  // namespace larp::shader::emit
