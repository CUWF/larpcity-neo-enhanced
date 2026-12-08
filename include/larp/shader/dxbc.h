// The DXBC container and the DXIL program inside it (port of larp-shader
// dxbc.rs and dxil.rs).
//
//   0x00  "DXBC"
//   0x04  digest[16]
//   0x14  version major u16, minor u16
//   0x18  total size u32
//   0x1C  part count u32
//   0x20  part offsets u32[count]
//   part: fourcc[4], size u32, data[size]
//
// DXIL part:
//   0x00  program version u32   (kind << 16 | major << 4 | minor)
//   0x04  size in dwords u32
//   0x08  "DXIL"                <- bitcode offset is relative to here
//   0x0C  dxil version u32
//   0x10  bitcode offset u32    (16 in standard PC DXIL)
//   0x14  bitcode size u32
//
// Everything borrows the caller's bytes.
#pragma once

#include <array>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "larp/shader/error.h"

namespace larp::shader {

struct FourCC {
  std::array<u8, 4> b{};
  static constexpr FourCC of(const char (&s)[5]) noexcept {
    return {{static_cast<u8>(s[0]), static_cast<u8>(s[1]), static_cast<u8>(s[2]), static_cast<u8>(s[3])}};
  }
  friend constexpr bool operator==(const FourCC&, const FourCC&) = default;
  // Printable ASCII, '.' for the rest.
  [[nodiscard]] std::string text() const;
};

namespace fourcc {
inline constexpr FourCC kDxil = FourCC::of("DXIL"), kStat = FourCC::of("STAT"), kRts0 = FourCC::of("RTS0"),
                        kPsv0 = FourCC::of("PSV0"), kIsg1 = FourCC::of("ISG1"), kOsg1 = FourCC::of("OSG1"),
                        kPsg1 = FourCC::of("PSG1"),  // per-primitive outputs of a mesh shader
    kSfi0 = FourCC::of("SFI0"), kHash = FourCC::of("HASH"), kIldb = FourCC::of("ILDB"), kIldn = FourCC::of("ILDN");
}

struct Part {
  FourCC fourcc;
  // Offset of the part header within the container.
  usize offset = 0;
  std::span<const u8> data;
};

struct Container {
  std::array<u8, 16> digest{};
  u16 major = 0, minor = 0;
  // The header's total size: the container is exactly this many bytes, whatever follows it.
  usize size = 0;
  std::vector<Part> parts;
  // The container's bytes (size of them): what a program's hash is taken of.
  std::span<const u8> raw;

  [[nodiscard]] static std::expected<Container, ShaderError> parse(std::span<const u8> data);
  [[nodiscard]] const Part* part(FourCC f) const noexcept;
};

// ShaderKind: 0 Pixel .. 15 Node; anything else is Unknown(raw).
enum class ShaderKind : u16 {
  Pixel, Vertex, Geometry, Hull, Domain, Compute, Library, RayGeneration, Intersection, AnyHit, ClosestHit, Miss,
  Callable, Mesh, Amplification, Node,
};
[[nodiscard]] constexpr bool is_known(ShaderKind k) noexcept { return static_cast<u16>(k) <= 15; }

// Xbox additions recognised around the bitcode.
struct XboxExtras {
  bool xdat = false;  // the prefix starts with an XDAT table
  bool xbop = false;  // the trailer contains an xbop blob (compiler options)
  friend constexpr bool operator==(const XboxExtras&, const XboxExtras&) = default;
};

struct DxilProgram {
  ShaderKind kind{};  // raw value kept when unknown
  u8 sm_major = 0, sm_minor = 0;
  u32 dxil_version = 0;
  // LLVM bitcode (starts with BC C0 DE).
  std::span<const u8> bitcode;
  // Bytes between the bitcode header and the bitcode. Empty on PC.
  std::span<const u8> prefix;
  // Bytes after the bitcode, up to the program size. Empty on PC.
  std::span<const u8> trailer;

  [[nodiscard]] static std::expected<DxilProgram, ShaderError> parse(std::span<const u8> part);
  // True for a program laid out exactly like PC DXIL.
  [[nodiscard]] bool is_standard_layout() const noexcept { return prefix.empty() && trailer.empty(); }
  [[nodiscard]] XboxExtras xbox_extras() const noexcept;
};

namespace detail {
[[nodiscard]] std::expected<u16, ShaderError> u16_at(std::span<const u8> data, usize at);
[[nodiscard]] std::expected<u32, ShaderError> u32_at(std::span<const u8> data, usize at);
[[nodiscard]] std::expected<u64, ShaderError> u64_at(std::span<const u8> data, usize at);
}  // namespace detail

}  // namespace larp::shader
