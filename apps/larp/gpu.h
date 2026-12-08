// The GPU layer this build of `larp` runs titles on: the one place it is
// chosen. `install_gpu` hands the layer's entry points to the runtime
// (`hle::d3d12x::set_gpu_entry`: device creation and what goes with it) and
// its hooks (`hle::set_gpu_hooks`), before the title's imports are bound.
//
// - Default: the C++ `larp_gpu` as far as it is ported. Device creation,
//   feature queries, root signatures, fences and query heaps work; a method
//   of a part not ported yet logs once (`method: not implemented`, with the
//   object, the slot and the caller) and fails with E_NOTIMPL.
// - `LARP_RUST_GPU` (CMake option): the Rust `larp-gpu` behind its C
//   interface; its adapter fills the same two tables.
#pragma once

#include <string_view>

namespace larp::app {

// Installs the layer; returns its name for the log.
const char* install_gpu();

// The title of the window the layer shows the picture in (edition.h), before
// the title makes its device. The C++ layer makes no window yet: nothing.
void set_window_title(std::wstring_view title);

}  // namespace larp::app
