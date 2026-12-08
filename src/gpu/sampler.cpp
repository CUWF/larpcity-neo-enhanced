#include "larp/gpu/sampler.h"

#include <algorithm>
#include <bit>
#include <cstddef>

#if defined(_WIN32)
#include <d3d12.h>
#endif

namespace larp::gpu::sampler {

#if defined(_WIN32)
static_assert(sizeof(HostDesc) == sizeof(D3D12_SAMPLER_DESC));
static_assert(offsetof(HostDesc, filter) == offsetof(D3D12_SAMPLER_DESC, Filter));
static_assert(offsetof(HostDesc, address_w) == offsetof(D3D12_SAMPLER_DESC, AddressW));
static_assert(offsetof(HostDesc, max_anisotropy) == offsetof(D3D12_SAMPLER_DESC, MaxAnisotropy));
static_assert(offsetof(HostDesc, border_color) == offsetof(D3D12_SAMPLER_DESC, BorderColor));
static_assert(offsetof(HostDesc, max_lod) == offsetof(D3D12_SAMPLER_DESC, MaxLOD));
#endif

namespace {

// The fields both forms share.
struct Fields {
  // Point 0, bilinear 1, anisotropic point 2, anisotropic bilinear 3.
  u32 mag, min;
  // None 0, point 1, linear 2.
  u32 mip;
  // Plain 0, minimum 1, maximum 2.
  u32 mode;
  // Host address modes.
  u32 address[3];
  u32 anisotropy;
  // Host comparison function.
  u32 compare;
  f32 min_lod, max_lod, bias;
  f32 border[4];

  [[nodiscard]] HostDesc host() const noexcept {
    const auto linear = [](u32 f) { return u32{f == 1 || f == 3}; };
    const bool aniso = mag >= 2 || min >= 2;
    // The console compares when the instruction says so, with the sampler's
    // function; the host needs a comparison sampler for that. A sampler given
    // a real test (less ... greater-or-equal) is one; never, always and none
    // are plain samplers.
    constexpr u32 kLess = 2, kGreaterEqual = 7;
    const bool compares = compare >= kLess && compare <= kGreaterEqual;
    const u32 reduction = mode == 1 ? 2 : mode == 2 ? 3 : u32{compares};
    const u32 filter = aniso ? 0x55 : linear(min) << 4 | linear(mag) << 2 | u32{mip == 2};
    HostDesc d{};
    d.filter = static_cast<i32>(reduction << 7 | filter);
    d.address_u = static_cast<i32>(address[0]);
    d.address_v = static_cast<i32>(address[1]);
    d.address_w = static_cast<i32>(address[2]);
    d.mip_lod_bias = bias;
    d.max_anisotropy = aniso ? std::clamp<u32>(anisotropy, 1, 16) : 1;
    d.comparison_func = static_cast<i32>(std::max<u32>(compare, 1));
    std::copy_n(border, 4, d.border_color);
    d.min_lod = min_lod;
    // Without a mip filter the console samples mip 0 only.
    d.max_lod = mip == 0 ? min_lod : max_lod;
    return d;
  }
};

}  // namespace

HostDesc console(const std::array<u32, 27>& w) noexcept {
  const auto f = [&](usize i) { return std::bit_cast<f32>(w[i]); };
  Fields x{};
  x.mag = w[1];
  x.min = w[2];
  x.mip = w[3];
  x.mode = w[5];
  x.address[0] = w[6];
  x.address[1] = w[7];
  x.address[2] = w[8];
  x.min_lod = f(9);
  x.max_lod = f(10);
  x.bias = f(11);
  x.anisotropy = w[13];
  x.compare = w[16];
  for (usize i = 0; i < 4; ++i) x.border[i] = f(17 + i);
  return x.host();
}

}  // namespace larp::gpu::sampler
