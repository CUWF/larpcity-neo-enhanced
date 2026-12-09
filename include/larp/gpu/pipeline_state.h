// A stream's graphics state (port of larp-gpu pipeline/host.rs's
// GraphicsState), owned: the title's stream lives only for the creation
// call. Subobjects the stream leaves out keep D3D12's defaults.
//
// `describe` is part of a pipeline's name in its blob on disk and of the key
// a title pipeline has across runs, so it is the Rust's text byte for byte:
// the `{:?}` of the windows crate's structures (all derived), of the input
// elements' names (a C string's, then a String's) and of the floats.
#pragma once

#include <windows.h>
#include <d3d12.h>

#include <array>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "larp/core/base.h"
#include "larp/gpu/pipeline.h"

namespace larp::gpu::pipeline {

// The console's own primitive topology types.
inline constexpr i32 kRectangles = 19;
inline constexpr i32 kQuads = 32;

struct GraphicsState {
  D3D12_BLEND_DESC blend;
  u32 sample_mask = ~u32{0};
  D3D12_RASTERIZER_DESC rasterizer;
  D3D12_DEPTH_STENCIL_DESC depth;
  bool depth_bounds = false;
  // Input elements, their names pointing into `names`.
  std::vector<D3D12_INPUT_ELEMENT_DESC> inputs;
  std::vector<std::unique_ptr<char[]>> names;
  D3D12_INDEX_BUFFER_STRIP_CUT_VALUE strip_cut = D3D12_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
  D3D12_PRIMITIVE_TOPOLOGY_TYPE topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
  D3D12_RT_FORMAT_ARRAY targets;
  DXGI_FORMAT depth_format = DXGI_FORMAT_UNKNOWN;
  DXGI_SAMPLE_DESC samples;

  GraphicsState() noexcept;
  GraphicsState(const GraphicsState&) = delete;
  GraphicsState& operator=(const GraphicsState&) = delete;

  // Whether a draw can set the quad sample mask with this pipeline (the
  // title's dithered fade-in, quad_pipeline): depth-tested, depth format 20,
  // triangles, one sample. Every quad mask variant seen in a catalog was of
  // such a pipeline, but most pipelines of that kind never get one asked for.
  [[nodiscard]] bool takes_quad_mask() const noexcept;

  // Takes in one subobject of a stream: its type, then its data at +4 (+8 for
  // those holding pointers). Whether it took anything from it. `at` points at
  // a whole subobject of type `kind`.
  bool read(u32 kind, const u8* at);

  // Installs input layout elements from semantic names (none holds a zero
  // byte) and [semantic_index, format, input_slot, aligned_byte_offset,
  // input_slot_class, instance_data_step_rate] records, as `read(12, ..)`
  // does of a title's layout.
  void set_input_layout(std::span<const std::string> semantic_names, std::span<const std::array<u32, 6>> fields);

  // Everything the state holds, as text.
  [[nodiscard]] std::string describe() const;

  [[nodiscard]] D3D12_DEPTH_STENCIL_DESC1 depth1() const noexcept;
  // The vertex buffer slots the input layout reads.
  [[nodiscard]] u32 slots() const noexcept;
  // The input elements with their byte offsets worked out.
  [[nodiscard]] std::vector<Input> elements() const;
};

// The title's blend state as the host takes it: blending off on integer
// render targets (the console ignores blending there, D3D12 refuses it).
// With one description for every target, each target gets its own copy so
// the others keep theirs.
[[nodiscard]] D3D12_BLEND_DESC host_blend(const D3D12_BLEND_DESC& blend, const D3D12_RT_FORMAT_ARRAY& targets) noexcept;

namespace detail {
// Rust's `{:?}` of an f32, and of a C string's bytes then of the String that holds it.
[[nodiscard]] std::string debug_f32(f32 v);
[[nodiscard]] std::string debug_cstr(std::string_view bytes);
[[nodiscard]] std::string debug_str(std::string_view text);
}  // namespace detail

}  // namespace larp::gpu::pipeline
