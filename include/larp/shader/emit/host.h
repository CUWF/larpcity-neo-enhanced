// The stand-in stages of larp-shader emit/host.rs (`stub_vs`, `stub_ps`).
// Not ported: `Host`, the D3D12 device the Rust's tests make pipelines on.
#pragma once

#include <expected>
#include <string>

#include "larp/shader/emit/emit.h"

namespace larp::shader::emit::host {

// A vertex shader that feeds `ps`'s inputs (zeros) and a position. The error
// is the text of the ShaderError the pixel shader's container gave.
[[nodiscard]] std::expected<HostShader, std::string> stub_vs(const HostShader& ps);

// A pixel shader that reads nothing and writes target 0.
[[nodiscard]] HostShader stub_ps();

}  // namespace larp::shader::emit::host
