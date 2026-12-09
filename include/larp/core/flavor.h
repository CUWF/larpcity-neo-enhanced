// Which cards the program is built for (the build's flavor), fixed when it is compiled.
//
// The regular builds come from two lines of the Rust source: the release (NVIDIA, also the default here) and
// the AMD line, which is the release of its day plus the AMD changes. `cmake -DLARP_RUST_SRC=amd`
// (cmake/RustGpu.cmake) links the AMD line's GPU and shader code and defines LARP_FLAVOR_AMD for every
// library, tool and test, so what the AMD line does differently outside that code is chosen here, by the
// build, and never by looking at the card the program happens to run on.
#pragma once

namespace larp::flavor {

#if defined(LARP_FLAVOR_AMD)
inline constexpr bool kAmd = true;
#else
inline constexpr bool kAmd = false;
#endif

// The flavor's name, as the log's first lines say it.
inline constexpr const char* kName = kAmd ? "amd" : "nvidia";

}  // namespace larp::flavor
