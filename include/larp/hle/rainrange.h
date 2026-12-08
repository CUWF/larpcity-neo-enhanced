// The rain collision volume's height range, taken with the view it belongs
// to (port of larp-hle rainrange.rs).
//
// In rain the title draws a top-down depth map of the scene around the
// camera (the rain collision phase), and pass_weathering_heightmap_build
// turns it into the map of world heights that the fog march and the
// weathering read: height = top + depth * (bottom - top). The phase's
// update, in the game tick, writes the view and the top and bottom together.
// At the update/render sync the phase's prepare copies the view for the
// depth draws, but not the top and bottom: the build reads those from the
// phase when the render thread records it, and by then the next frame's tick
// may have written the next frame's. A frame's depth is then read with the
// next frame's range and every height of the map is wrong for that frame:
// the ground fog jumps for a frame whenever the range changes. Nothing in
// the title orders the two.
//
// So the pair is copied where the view is, right after the prepare
// (`prepared`), and the build's two reads are pointed at the copy (`read`).
// The hooks' table: larp::game::hooks::RainHeightRange.
#pragma once

#include "larp/core/base.h"
#include "larp/game/hooks.h"

namespace larp::hle::rainrange {

// The hooks are about to be placed for this build. Call before them. The
// table must live for the rest of the process; later calls are ignored.
void hooked(const game::hooks::RainHeightRange& table) noexcept;

// The phase's prepare has copied its view for the draws: the range that goes
// with that view is copied too. `phase` is the rain collision phase object,
// whose prepare just ran.
void prepared(uptr phase) noexcept;

// What the build's two calls of the phase's getter get: an address whose
// `range_at` is the copy, so the load after each call reads the top or the
// bottom of the last prepare.
[[nodiscard]] uptr read() noexcept;

}  // namespace larp::hle::rainrange
