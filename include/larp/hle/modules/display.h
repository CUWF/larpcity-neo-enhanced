// The display and what the system shell does for a title: HDR mode, screen
// timeout deferrals, launching URIs, screenshots (port of larp-hle
// modules/display.rs).
#pragma once

#include <span>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"

namespace larp::hle::display {

using xgameruntime::Hresult;

// HDR mode; asked for with this interface id since 2020.
inline constexpr xgameruntime::Guid kHdrProvider{0x03f0fe74, 0xfdd9, 0x4e5c, {0xb6, 0x30, 0xf9, 0x33, 0x9c, 0x47, 0xac, 0xc5}};
inline constexpr xgameruntime::Guid kHdrIid{0x35f07670, 0x706e, 0x4bfb, {0x94, 0x76, 0x09, 0x07, 0x98, 0xc5, 0xeb, 0xf3}};
// Launching URIs and screen timeout deferrals; the interface id is the
// provider's.
inline constexpr xgameruntime::Guid kShell{0x1b339674, 0x328d, 0x4283, {0xa2, 0x00, 0x31, 0x71, 0xf1, 0x8d, 0x36, 0x39}};
// Screenshots and clips.
inline constexpr xgameruntime::Guid kCaptureProvider{0xa4f1aee2, 0x4bf1, 0x4485, {0xb0, 0x08, 0xa7, 0xc2, 0x6d, 0x52, 0xac, 0x27}};
// As the title (2026) asks for it; it calls 0x28 (take a screenshot) with
// the public API's arguments.
inline constexpr xgameruntime::Guid kCaptureIid2026{0x22e672d7, 0xb4e3, 0x406c, {0xbd, 0x50, 0x8f, 0x0d, 0x25, 0x23, 0x6f, 0x9e}};

extern const xgameruntime::Object hdr_object;
extern const xgameruntime::Object shell_object;
extern const xgameruntime::Object capture_object;
[[nodiscard]] std::span<const xgameruntime::Interface> interfaces() noexcept;

}  // namespace larp::hle::display
