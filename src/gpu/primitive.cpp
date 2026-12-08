#include "larp/gpu/primitive.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <optional>

namespace larp::gpu::primitive {
namespace {

enum class Kind : u8 { F32, F16, Unorm8, Unorm16 };

struct Components {
  usize n;
  Kind kind;
};

// Component count and kind of the vertex formats rectangles use.
std::optional<Components> components(u32 format) noexcept {
  switch (format) {
    case 2: return Components{4, Kind::F32};
    case 6: return Components{3, Kind::F32};
    case 16: return Components{2, Kind::F32};
    case 41: return Components{1, Kind::F32};
    case 10: return Components{4, Kind::F16};
    case 34: return Components{2, Kind::F16};
    case 54: return Components{1, Kind::F16};
    case 11: return Components{4, Kind::Unorm16};
    case 35: return Components{2, Kind::Unorm16};
    case 28:
    case 29:
    case 87:
    case 91: return Components{4, Kind::Unorm8};
    default: return std::nullopt;
  }
}

usize bytes_of(Kind k) noexcept {
  switch (k) {
    case Kind::F32: return 4;
    case Kind::F16:
    case Kind::Unorm16: return 2;
    case Kind::Unorm8: return 1;
  }
  return 1;
}

f32 read(Kind k, const u8* at, usize c) noexcept {
  const u8* b = at + c * bytes_of(k);
  switch (k) {
    case Kind::F32: {
      f32 v;
      std::memcpy(&v, b, 4);
      return v;
    }
    case Kind::F16: return half_to_f32(static_cast<u16>(b[0] | b[1] << 8));
    case Kind::Unorm16: return static_cast<f32>(static_cast<u16>(b[0] | b[1] << 8)) / 65535.0f;
    case Kind::Unorm8: return static_cast<f32>(b[0]) / 255.0f;
  }
  return 0;
}

// Rust's `f32::clamp(0.0, 1.0)` then `* scale`, `.round()`, `as` cast
// (NaN stays NaN through clamp, and casts to 0).
template <class T>
T unorm(f32 v, f32 scale) noexcept {
  if (std::isnan(v)) return 0;
  const f32 r = std::round(std::clamp(v, 0.0f, 1.0f) * scale);
  return static_cast<T>(r);
}

void write(Kind k, u8* at, usize c, f32 v) noexcept {
  u8* b = at + c * bytes_of(k);
  switch (k) {
    case Kind::F32: std::memcpy(b, &v, 4); return;
    case Kind::F16: {
      const u16 h = f32_to_half(v);
      std::memcpy(b, &h, 2);
      return;
    }
    case Kind::Unorm16: {
      const u16 u = unorm<u16>(v, 65535.0f);
      std::memcpy(b, &u, 2);
      return;
    }
    case Kind::Unorm8: b[0] = unorm<u8>(v, 255.0f); return;
  }
}

}  // namespace

void expand_rects(std::span<const u8> src, std::span<u8> dst, usize stride, std::span<const Element> elements) noexcept {
  if (stride == 0) return;
  const usize rects = std::min(src.size() / (3 * stride), dst.size() / (6 * stride));
  static constexpr usize kOrder[5] = {0, 1, 2, 0, 2};
  for (usize r = 0; r < rects; ++r) {
    const u8* rect = src.data() + r * 3 * stride;
    u8* out = dst.data() + r * 6 * stride;
    const auto v = [&](usize i) { return rect + i * stride; };
    for (usize slot = 0; slot < 5; ++slot) std::memcpy(out + slot * stride, v(kOrder[slot]), stride);
    u8* fourth = out + 5 * stride;
    std::memcpy(fourth, v(0), stride);
    for (const Element& e : elements) {
      const usize at = e.offset;
      const auto comp = components(e.format);
      if (!comp) continue;
      // Only the components inside the vertex: the rest belong to the next one.
      const usize inside = (stride > at ? stride - at : 0) / bytes_of(comp->kind);
      for (usize c = 0; c < std::min(comp->n, inside); ++c) {
        const auto get = [&](usize i) { return read(comp->kind, v(i) + at, c); };
        const f32 value = get(0) + get(2) - get(1);
        write(comp->kind, fourth + at, c, value);
      }
    }
  }
}

f32 half_to_f32(u16 h) noexcept {
  const u32 sign = u32{static_cast<u32>(h >> 15)} << 31;
  const u32 exp = (h >> 10) & 0x1f;
  const u32 man = h & 0x3ff;
  u32 bits;
  if (exp == 0 && man == 0) {
    bits = sign;
  } else if (exp == 0) {
    // Subnormal: scale the mantissa.
    const f32 v = static_cast<f32>(man) * 5.9604644775390625e-8f;  // 2^-24, exact
    return sign != 0 ? -v : v;
  } else if (exp == 31) {
    bits = sign | 0x7f80'0000 | man << 13;
  } else {
    bits = sign | (exp + 112) << 23 | man << 13;
  }
  return std::bit_cast<f32>(bits);
}

u16 f32_to_half(f32 v) noexcept {
  const u32 bits = std::bit_cast<u32>(v);
  const u16 sign = static_cast<u16>((bits >> 16) & 0x8000);
  const i32 exp = static_cast<i32>((bits >> 23) & 0xff) - 127 + 15;
  const u32 man = bits & 0x7f'ffff;
  if (exp >= 31) return sign | 0x7c00;  // too large: infinity
  if (exp <= 0) {
    if (exp < -10) return sign;  // below half the smallest subnormal: zero
    // Half subnormals are m * 2^-24. An f32 in this range is still normal,
    // so its significand has the implicit leading 1; shift it into the half
    // mantissa, rounding to even.
    const u32 sig = (u32{1} << 23) | man;
    const u32 shift = static_cast<u32>(14 - exp);
    const u32 halfway = u32{1} << (shift - 1);
    const u32 q = sig >> shift;
    const u32 r = sig & ((u32{1} << shift) - 1);
    const u32 m = q + ((r > halfway || (r == halfway && (q & 1) != 0)) ? 1u : 0u);
    return static_cast<u16>(sign | static_cast<u16>(m));
  }
  // Rounded to nearest: a carry out of the mantissa is added into the exponent.
  const u32 half = static_cast<u32>(exp) << 10;
  return static_cast<u16>(sign | static_cast<u16>(half + ((man + 0x1000) >> 13)));
}

}  // namespace larp::gpu::primitive
