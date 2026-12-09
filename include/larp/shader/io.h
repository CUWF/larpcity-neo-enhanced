// I/O raising (decision 0003): what a program's input registers, its
// interpolation and its exports mean (port of larp-shader io.rs).
//
// Pixel shaders get the VGPRs `SPI_PS_INPUT_ADDR` enables, in a fixed
// order (barycentrics, then position, front face...). `v_interp_p1` and
// `v_interp_p2` (and their f16 forms) evaluate an attribute from a pair of
// barycentrics; `v_interp_mov` reads one vertex's value. After the 32-bit
// export patch (NativeProgram::patched_code) exports carry plain
// 32-bit values: `mrt<n>` is render target n, `mrtz` depth, stencil and
// sample mask, `null` nothing. A lane whose EXEC bit is clear at the
// export that ends the program (`done`) is discarded: that export's guard
// after structurisation.
//
// Vertex shaders that run as the hardware VS get the vertex id in v0, the
// primitive id in v2 and the instance id in v3; the fetch shader loads
// channel k of each attribute into its VGPR + k. `exp pos0` is the
// position, `exp param<n>` the output with parameter n.
//
// Attributes and outputs are named by their row: a register of the
// container's signature part.
//
// Compute programs get the thread id in the group in v0-v2 and the group
// id in the SGPRs after the user data, as `COMPUTE_PGM_RSRC2` enables them.
//
// Mesh programs run as one NGG stage. The program computes its thread
// index from the wave index (s3 bits 24-27) and the lane (`v_mbcnt`), and
// its group id from v5 of the first lane (`v_readfirstlane`: the group
// times the group size). Lane n exports vertex n (`exp pos`, `exp param`)
// and primitive n (`exp prim`: 10-bit vertex indices at bits 0, 10, 20,
// bit 31 culls); `param` entries with bit 7 are per-primitive outputs. One
// lane sends the output counts (`s_sendmsg` GS_ALLOC_REQ, m0 = vertices |
// primitives << 12).
//
// The Rust's data-carrying enums (`Input`, `Interp`, `Target`) are structs
// with a `Kind` and the fields of every variant; the fields a variant does
// not have are zero (the factories see to it), so `==` is the Rust's.
#pragma once

#include <array>
#include <compare>
#include <expected>
#include <optional>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/shader/error.h"
#include "larp/shader/ir.h"
#include "larp/shader/native.h"
#include "larp/shader/resource.h"

namespace larp::shader::io {

using resource::Site;

enum class Barycentric : u8 {
  PerspectiveSample,
  PerspectiveCenter,
  PerspectiveCentroid,
  PerspectivePullModel,
  LinearSample,
  LinearCenter,
  LinearCentroid,
};

struct Input {
  enum Kind : u8 {
    VertexId,
    PrimitiveId,
    InstanceId,
    // A vertex attribute the fetch shader loads: `row`, `channel`.
    Attribute,
    // `barycentric` is the Rust's `kind`; `index` 0 is i, 1 is j (2 the pull model's w).
    Barycentric,
    // Pixel position channel in `index` (0-3: x, y, z, w).
    Position,
    FrontFace,
    // Sample id and other bits.
    Ancillary,
    SampleCoverage,
    FixedPosition,
    LineStipple,
    // Compute: thread-group id component `index` (an SGPR).
    GroupId,
    // Compute: thread id within the group, component `index` (a VGPR).
    ThreadIdInGroup,
    // Compute: the thread-group info SGPR (wave index and count).
    GroupInfo,
    // Mesh: v5, the group id times the group size (read as uniform).
    MeshGroup,
    // Mesh: s3, the wave's index in the group in bits 24-27.
    MergedWaveInfo,
  };
  Kind kind = VertexId;
  u8 row = 0;      // Attribute
  u8 channel = 0;  // Attribute
  io::Barycentric barycentric = io::Barycentric::PerspectiveSample;  // Barycentric (the Rust's `kind`)
  // Barycentric: 0 i, 1 j, 2 w. Position, GroupId, ThreadIdInGroup: the component (the Rust's `.0`).
  u8 index = 0;

  static constexpr Input of(Kind k) noexcept { return {k, 0, 0, io::Barycentric::PerspectiveSample, 0}; }
  static constexpr Input attribute(u8 row, u8 channel) noexcept {
    return {Attribute, row, channel, io::Barycentric::PerspectiveSample, 0};
  }
  static constexpr Input bary(io::Barycentric kind, u8 index) noexcept { return {Barycentric, 0, 0, kind, index}; }
  static constexpr Input position(u8 c) noexcept { return {Position, 0, 0, io::Barycentric::PerspectiveSample, c}; }
  static constexpr Input group_id(u8 c) noexcept { return {GroupId, 0, 0, io::Barycentric::PerspectiveSample, c}; }
  static constexpr Input thread_id_in_group(u8 c) noexcept {
    return {ThreadIdInGroup, 0, 0, io::Barycentric::PerspectiveSample, c};
  }
  friend constexpr auto operator<=>(const Input&, const Input&) = default;
};

// An attribute channel of the input signature.
struct Attribute {
  Usage usage{};
  u8 row = 0;
  u8 channel = 0;
  // The upper f16 half of the channel (packed fp16 inputs).
  bool high = false;
  friend constexpr auto operator<=>(const Attribute&, const Attribute&) = default;
};

struct Interp {
  enum Kind : u8 {
    // This site's result (`v_interp_p2*`) is `attribute` interpolated
    // with `barycentric`; `first` are the `v_interp_p1*` halves it
    // completes (one per path where the compiler shares a first half).
    Interpolated,
    // One vertex's value (`v_interp_mov_f32`), `vertex` as encoded: 0 for
    // P10, 1 for P20, 2 for P0 (the provoking vertex). Fields: `attribute`, `vertex`.
    Vertex,
    // A half of an interpolation whose i or j is computed rather than
    // loaded: each half evaluates as the hardware does, from the
    // attribute's vertex values (`v_interp_p1*`: P0 + i P10, with P10 =
    // P1 - P0; `v_interp_p2*`: its old dst + j P20, with P20 = P2 - P0).
    // Field: `attribute`.
    Weighted,
  };
  Kind kind = Weighted;
  Attribute attribute;
  Barycentric barycentric = Barycentric::PerspectiveSample;  // Interpolated
  std::vector<Site> first;                                   // Interpolated
  u8 vertex = 0;                                             // Vertex

  static Interp interpolated(Attribute a, Barycentric b, std::vector<Site> first) {
    return {Interpolated, a, b, std::move(first), 0};
  }
  static Interp of_vertex(Attribute a, u8 vertex) { return {Vertex, a, Barycentric::PerspectiveSample, {}, vertex}; }
  static Interp weighted(Attribute a) { return {Weighted, a, Barycentric::PerspectiveSample, {}, 0}; }
  friend bool operator==(const Interp&, const Interp&) = default;
};

struct Target {
  enum Kind : u8 {
    // Render target `index`.
    Color,
    // Depth, stencil, sample mask (channels as `DB_SHADER_CONTROL` enables).
    Depth,
    Null,
    // Position `index` (pos0-pos4).
    Position,
    // `usage`, `row`.
    Param,
    // `param0` of a vertex shader without outputs: the hardware wants one
    // parameter export regardless.
    Unread,
    // The primitive export of a merged or mesh stage.
    Primitive,
    // A mesh program's per-primitive output (a row of `PSG1`): `usage`, `row`.
    PrimitiveParam,
  };
  Kind kind = Null;
  u8 index = 0;   // Color, Position (the Rust's `.0`)
  Usage usage{};  // Param, PrimitiveParam
  u8 row = 0;     // Param, PrimitiveParam

  static constexpr Target of(Kind k) noexcept { return {k, 0, Usage{}, 0}; }
  static constexpr Target color(u8 n) noexcept { return {Color, n, Usage{}, 0}; }
  static constexpr Target position(u8 n) noexcept { return {Position, n, Usage{}, 0}; }
  static constexpr Target param(Usage usage, u8 row) noexcept { return {Param, 0, usage, row}; }
  static constexpr Target primitive_param(Usage usage, u8 row) noexcept { return {PrimitiveParam, 0, usage, row}; }
  friend constexpr auto operator<=>(const Target&, const Target&) = default;
};

struct Export {
  Site site{};
  Target target;
  // Per channel, as the instruction enables them.
  std::array<std::optional<ir::Value>, 4> values{};
  // Two f16 values per dword.
  bool compressed = false;
  // The program's last export (for pixels: kills the lanes not in EXEC).
  bool done = false;
  friend bool operator==(const Export&, const Export&) = default;
};

struct Io {
  // Input values the hardware loads, with their meaning; other VGPRs
  // read before written hold undefined values.
  std::vector<std::pair<ir::Value, Input>> inputs;
  std::vector<std::pair<Site, Interp>> interps;
  std::vector<Export> exports;
  // Compute: how many SGPRs the hardware initializes (ComputeIo::initialized_sgprs).
  std::optional<u8> initialized_sgprs;
  friend bool operator==(const Io&, const Io&) = default;
};

// Raises the I/O of `p`, built from `native`'s patched code. Fails for
// stages whose stage data is not read and on constructs not covered yet.
[[nodiscard]] std::expected<Io, ShaderError> raise(const ir::Program& p, const NativeProgram& native);

}  // namespace larp::shader::io
