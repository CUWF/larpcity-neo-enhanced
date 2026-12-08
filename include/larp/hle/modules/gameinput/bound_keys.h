// The keys mouse and keyboard binds to each gamepad control: what the
// key-cap prompts show (larp::game::prompts::use_bound_keys). Port of
// `bound_keys_of` of the released Rust build's larp-hle
// modules/gameinput/mouse.rs (06c7b857), over the bindings controls.h reads.
#pragma once

#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/core/pad.h"
#include "larp/hle/modules/gameinput/controls.h"

namespace larp::hle::gameinput::controls {

/// Each control's keys, first choice first, in the order the file binds
/// them, which puts a control's named action (sprint, enter_vehicle,
/// interact, ...) before its extra keys. The mouse buttons are the triggers
/// first (aim and shoot); the middle and side buttons follow the keys of the
/// right stick's click and the shoulders where nothing else claims them. The
/// right stick's directions are the mouse and are left out, so their prompts
/// keep the stick's picture.
[[nodiscard]] std::vector<std::pair<pad::PadControl, std::vector<u8>>> bound_keys_of(const Keys& keys);

}  // namespace larp::hle::gameinput::controls
