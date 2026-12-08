// `larp::app::install_gpu` (apps/larp/gpu.h) for a `larp` built with
// LARP_RUST_GPU: the Rust layer behind the runtime's tables. apps/larp/gpu.cpp
// defines the C++ layer's when the option is off.
#include <string_view>

#include "larp/ffi/rust_gpu.h"

namespace larp::app {

const char* install_gpu();
void set_window_title(std::wstring_view title);

const char* install_gpu() { return ffi::rust_gpu::install(); }
void set_window_title(std::wstring_view title) { ffi::rust_gpu::set_window_title(title); }

}  // namespace larp::app
