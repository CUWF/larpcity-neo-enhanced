// Native GFX10 programs the console compiler stores in a DXIL part (port of
// larp-shader native.rs; the layout notes are there in full).
//
// An XDAT index after the program header lists blobs stored around the
// bitcode; kind 0x0d blobs are zlib-packed ("XBCH") FSSM payloads holding a
// record per hardware stage: code, root layout, used resources, and stage
// data (PS inputs and export patches, VS inputs/outputs, CS dispatch
// settings, mesh outputs and limits). Unknown versions are rejected so a
// format change shows up as an error.
#pragma once

#include <array>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "larp/shader/error.h"

namespace larp::shader {

// Hardware shader stage a native program runs as.
enum class HwStage : u8 { Ls, Hs, Es, Gs, Vs, Ps, Ms /* mesh */, Cs };

// The SGPR holding user-data dword `index`: merged stages (and mesh shaders,
// which run as one) have 8 system SGPRs first.
[[nodiscard]] constexpr u8 user_sgpr(HwStage s, u8 index) noexcept {
  return (s == HwStage::Vs || s == HwStage::Ps || s == HwStage::Cs) ? index : static_cast<u8>(index + 8);
}

// What a semantic is. Values other than the named ones are Rust's Other(n).
enum class Usage : u8 { Generic = 6, ClipDistance = 7 };

// Root parameter type. Other values are Rust's Other(n).
enum class RootType : u32 {
  Constants = 0,
  Descriptor = 1,        // a 64-bit buffer address
  Table = 3,             // the 32-bit heap address of a descriptor table range
  ImmediateSampler = 4,  // a sampler the root signature fixes
  ResourceHeap = 5,      // the CBV/SRV/UAV heap (SM 6.6 dynamic resources)
  SamplerHeap = 6,
};

// Other values are Rust's Other(n).
enum class ResourceType : u8 { Srv = 0, Sampler = 1, Cbv = 2, Uav = 3 };

// A pixel shader input: what v_interp of attribute `attr` reads.
struct PsInput {
  Usage usage{};
  u8 row = 0;  // register in the input signature
  u8 mask = 0;
  u8 attr = 0;
  bool flat = false, fp16 = false;
  // Two 16-bit values per dword; row2 is the second element's register.
  bool pack2 = false;
  u8 row2 = 0;
  friend constexpr bool operator==(const PsInput&, const PsInput&) = default;
};

// A vertex attribute the fetch shader loads: channel k into VGPR vgpr + k.
struct VsInput {
  Usage usage{};
  u8 row = 0, mask = 0, vgpr = 0;
  friend constexpr bool operator==(const VsInput&, const VsInput&) = default;
};

// What `exp param<param>` of a vertex shader writes.
struct VsOutput {
  Usage usage{};
  u8 row = 0;  // register in the output signature
  u8 param = 0;
  // 16-bit values, one per dword (low half) unless pack2: then two per dword.
  bool fp16 = false, pack2 = false;
  friend constexpr bool operator==(const VsOutput&, const VsOutput&) = default;
};

// The export code of one render target for its full 32-bit format.
struct ExportPatch {
  u8 mrt = 0;
  u32 offset = 0;  // where it goes in the code, in dwords
  std::vector<u32> code;
  friend bool operator==(const ExportPatch&, const ExportPatch&) = default;
};

struct VsIo {
  std::vector<VsInput> inputs;
  std::vector<VsOutput> outputs;
  friend bool operator==(const VsIo&, const VsIo&) = default;
};

struct PsIo {
  std::vector<PsInput> inputs;
  u32 input_addr = 0;         // SPI_PS_INPUT_ADDR: which system values arrive in VGPRs
  u32 db_shader_control = 0;  // DB_SHADER_CONTROL: depth export, kill
  std::vector<ExportPatch> patches;
  friend bool operator==(const PsIo&, const PsIo&) = default;
};

// A compute program's dispatch settings.
struct ComputeIo {
  u32 rsrc2 = 0;  // COMPUTE_PGM_RSRC2
  std::array<u32, 3> threads{};  // numthreads

  // User SGPRs before the system ones.
  [[nodiscard]] constexpr u8 user_sgprs() const noexcept { return static_cast<u8>(rsrc2 >> 1 & 0x1F); }
  // The SGPR of each enabled thread-group id component, in order after the
  // user SGPRs, then the thread-group info SGPR if enabled.
  [[nodiscard]] std::pair<std::array<std::optional<u8>, 3>, std::optional<u8>> system_sgprs() const noexcept;
  // SGPRs the hardware initializes: user, enabled system ones, then the
  // scratch wave offset when scratch is enabled (bit 0).
  [[nodiscard]] u8 initialized_sgprs() const noexcept;
  // Thread id components in v0, v1, v2 (1 to 3).
  [[nodiscard]] constexpr u8 thread_id_vgprs() const noexcept { return static_cast<u8>((rsrc2 >> 11 & 3) + 1); }
  // LDS bytes per thread group (512-byte granules).
  [[nodiscard]] constexpr u32 lds_bytes() const noexcept { return (rsrc2 >> 15 & 0x1FF) * 512; }
  friend constexpr bool operator==(const ComputeIo&, const ComputeIo&) = default;
};

// A mesh program's outputs and limits (one hardware NGG stage).
struct MeshIo {
  // exp param<n> targets; param bit 7 set: a per-primitive output (PSG1 row).
  std::vector<VsOutput> outputs;
  u32 clip_cntl = 0;  // PA_CL_VS_OUT_CNTL
  u32 threads = 0;    // thread-group size in lanes
  u32 max_vertices = 0, max_primitives = 0;
  u8 topology = 0;  // 1 lines, 2 triangles
  u32 lds_bytes = 0;
  friend bool operator==(const MeshIo&, const MeshIo&) = default;
};

// Inputs and outputs, for the stages whose stage data is read.
using StageIo = std::variant<std::monostate, VsIo, PsIo, ComputeIo, MeshIo>;

// One root parameter (or table range) and the user SGPRs holding it.
struct RootParam {
  RootType root{};
  u32 table_offset_dwords = 0;
  u32 sgprs = 0;          // user SGPRs from user_data on
  u32 base_register = 0;  // b/t/u/s number of the first descriptor
  u8 user_data = 0;       // first user-data dword (user_sgpr)
  u8 slot = 0;            // index in the root signature
  friend constexpr bool operator==(const RootParam&, const RootParam&) = default;
};

// A descriptor range the program reads.
struct UsedResource {
  ResourceType kind{};
  RootType root{};
  u32 table_offset_dwords = 0;
  u32 lower_bound = 0;  // shader register of the first descriptor read
  u32 stride = 0;
  u8 dwords = 0;  // descriptor size (4 or 8)
  u8 user_data = 0, slot = 0;
  friend constexpr bool operator==(const UsedResource&, const UsedResource&) = default;
};

struct NativeProgram {
  HwStage stage{};
  bool wave64 = false;  // 64 lanes per wave (else 32); sizes lane masks
  u16 vgprs = 0;        // VGPRs used (v0 up to this)
  std::vector<RootParam> layout;
  std::vector<UsedResource> used;
  StageIo io;
  std::vector<u8> code;  // GFX10 machine code, as stored

  // The code with each render target's export patched for its full 32-bit
  // format, so exports carry the shader's values unconverted (as the console
  // does at pipeline creation for that format). A program with a rule of its
  // own that replaces code gets that code here too, on the hosts the rule is
  // for (emit/by_hash). None where the Rust panics: a patch or a replaced
  // stretch that reaches past the code.
  [[nodiscard]] std::optional<std::vector<u8>> patched_code() const;
  friend bool operator==(const NativeProgram&, const NativeProgram&) = default;
};

// The native programs in a DXIL part's data; empty for the PC layout.
[[nodiscard]] std::expected<std::vector<NativeProgram>, ShaderError> native_programs(std::span<const u8> part);

}  // namespace larp::shader
