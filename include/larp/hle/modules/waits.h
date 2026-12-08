// The title's `Sleep` (port of larp-hle modules/waits.rs), passed to the
// host with the call's place in the title noted for the frame's waits (the
// GPU layer's framewaits): its polls sleep where its render thread ends a
// frame and where one of its pools has run out, and only the place tells
// those apart.
#pragma once

#include "larp/core/base.h"
#include "larp/hle/registry.h"

namespace larp::hle::waits {

// `Sleep(ms)`: the caller's return address is the place.
void Sleep(u32 ms);

[[nodiscard]] HleModule module();

}  // namespace larp::hle::waits
