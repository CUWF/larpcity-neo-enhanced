// The Rust GPU layer as this program's GPU layer (design/HYBRID.md): the
// adapter that fills the runtime's two tables, `hle::d3d12x::GpuEntry`
// (device creation and what goes with it) and `hle::GpuHooks` (what the
// runtime tells and asks the layer), from the Rust `larp-gpu` behind its C
// interface (larp/ffi/gpu_rust.h, the static library ffi/larp-gpu-ffi).
//
// Only targets built with the CMake option LARP_RUST_GPU link this (the
// library `larp_rust_gpu`); unit tests and refdiff stay pure C++.
//
// A module moves from Rust to C++ by taking its slots back: after
// `install()`, read the table (`hle::d3d12x::gpu_entry()`, `hle::gpu_hooks()`),
// replace the slots the C++ port answers, and set it again.
#pragma once

#include <string_view>

#include "larp/core/base.h"

namespace larp::ffi::rust_gpu {

// Installs the layer: its log lines go to the C++ log (`larp::log_text`,
// at the log's level cap, so call `log_init` first), the console model is
// the one `gpu::console::current()` names, and both tables are set. Before
// the title's imports are bound. Returns the layer's name for the log.
// Later calls only return the name.
const char* install();

// The text of the layer's own window, the one the picture is shown in: set
// once, when the window is made, in place of the layer's "larp". The layer
// keeps it as the start of its caption and adds its build's name and the
// frame figures after it. Before the title makes its device.
void set_window_title(std::wstring_view title);

// Tells the Rust layer the console model again (`gpu::console::set` after
// `install`). Also done at each device creation.
void sync_console() noexcept;

}  // namespace larp::ffi::rust_gpu
