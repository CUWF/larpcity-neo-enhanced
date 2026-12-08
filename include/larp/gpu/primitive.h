// Console primitive types the host lacks (port of larp-gpu primitive.rs).
// A rectangle list gives three corners per rectangle, the second the one
// between the other two, and the hardware adds the fourth at v0 + v2 - v1
// (the title's full-screen rectangles come as top left, bottom left, bottom
// right); on the host each rectangle becomes two triangles, with the fourth
// vertex made from the other three on the CPU.
//
// shortcut: the fourth vertex is computed from vertex inputs, not from vertex
// shader outputs as the hardware does; that is the same for vertex shaders
// linear in their inputs (blits, 2D quads). Inputs in formats `components`
// does not know keep the first vertex's value, and so do components past the
// end of the vertex (an element that reaches into the next one, which the
// layout allows).
//
// A pipeline the title makes for rectangles completes them on the GPU
// instead, in a geometry stage; this expansion is what is left for a pipeline
// that could not get that stage.
#pragma once

#include <span>

#include "larp/core/base.h"

namespace larp::gpu::primitive {

// A vertex element: byte offset in the vertex, DXGI format number.
struct Element {
  u32 offset;
  u32 format;
};

// Expands rectangles of `stride`-byte vertices from `src` (three vertices
// each) into six vertices each in `dst`: (v0, v1, v2) and (v0, v2, v3), so
// both triangles turn the same way. Whole rectangles only, as many as both
// spans hold.
void expand_rects(std::span<const u8> src, std::span<u8> dst, usize stride, std::span<const Element> elements) noexcept;

// IEEE half <-> single, as the Rust's own (round to nearest even; too large:
// infinity; NaN payloads kept in the top mantissa bits).
[[nodiscard]] f32 half_to_f32(u16 h) noexcept;
[[nodiscard]] u16 f32_to_half(f32 v) noexcept;

}  // namespace larp::gpu::primitive
