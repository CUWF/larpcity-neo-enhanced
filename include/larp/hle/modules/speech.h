// Accessibility: speech synthesis for the title's narration (port of
// larp-hle modules/speech.rs). No voice is installed here, and every stream
// is valid WAVE audio of no length, so narration is silent.
// shortcut: silent speech. The host's engine (SAPI through COM, or WinRT
// speech synthesis) needs COM bindings, plus voice enumeration and SSML the
// title sends (slot 0xa8); the title then plays the empty stream and goes on.
#pragma once

#include <span>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"

namespace larp::hle::speech {

// Closed captions, high contrast, speech to text and synthesis.
inline constexpr xgameruntime::Guid kProvider{0x3e241977, 0x6237, 0x41e9, {0x85, 0x59, 0x10, 0x2c, 0x2d, 0x99, 0x83, 0xf1}};
// Unchanged since 2020.
inline constexpr xgameruntime::Guid kIid{0xd722b373, 0x8c4d, 0x4692, {0x9e, 0x51, 0xd6, 0xad, 0x9b, 0x37, 0xaa, 0x7d}};

extern const xgameruntime::Object object;
[[nodiscard]] std::span<const xgameruntime::Interface> interfaces() noexcept;

}  // namespace larp::hle::speech
