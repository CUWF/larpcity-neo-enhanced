// The geometry shader that completes the console's rectangle lists (port of
// larp-shader emit/rect.rs; the notes are in rect.cpp), and the reader of a
// signature part that it shares with the translate driver (emit/mod.rs
// `signature`).
#pragma once

#include <expected>
#include <optional>
#include <span>
#include <vector>

#include "larp/core/base.h"
#include "larp/shader/emit/container.h"
#include "larp/shader/error.h"

namespace larp::shader::emit {

// The rows of an `ISG1`/`OSG1` part.
[[nodiscard]] std::expected<std::vector<container::SigElement>, ShaderError> signature(std::span<const u8> part);

// The geometry shader (a DXIL container) for rectangle lists drawn with the
// translated vertex shader `vs` and, if the pipeline has one, the translated
// pixel shader `ps` (both as HostShader::dxil). Its inputs and outputs are
// the vertex shader's outputs, register for register, so it links with both.
// A pixel shader that declares a primitive id gets the rectangle's number,
// which the host leaves to the geometry stage when there is one.
// An empty container where the Rust panics (Shader::finish).
[[nodiscard]] std::expected<std::vector<u8>, ShaderError> rect_list_gs(std::span<const u8> vs,
                                                                       std::optional<std::span<const u8>> ps);

}  // namespace larp::shader::emit
