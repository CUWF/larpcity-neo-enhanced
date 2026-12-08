// System dialogs a title opens (XGameUi) (port of larp-hle
// modules/xgameui.rs). A profile card has nothing to show and closes at
// once. Text entry opens a small host dialog (title, description, default
// text, the length limit) on a thread of its own and completes the call
// with what the user typed, or as cancelled (`E_ABORT`) when the dialog is
// dismissed or cannot open.
#pragma once

#include <span>
#include <string>
#include <string_view>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"

namespace larp::hle::xgameui {

inline constexpr xgameruntime::Guid kProvider{0xdfcd4649, 0x4ff8, 0x4043, {0xba, 0x07, 0x35, 0xd6, 0x07, 0xdf, 0x98, 0xb0}};
// As the title (2026) asks for it; the slots it calls (0x38, 0x40,
// 0x88-0x98) take the public API's arguments in the 2020 order.
inline constexpr xgameruntime::Guid kIid2026{0xeaf669df, 0x5542, 0x4590, {0x99, 0xa3, 0x8d, 0xc0, 0x61, 0xf8, 0x37, 0xcc}};

extern const xgameruntime::Object object;
[[nodiscard]] std::span<const xgameruntime::Interface> interfaces() noexcept;

namespace detail {
// At most `max` characters of the UTF-8 text `typed` (0: no limit).
[[nodiscard]] std::string limit(std::string_view typed, u32 max);
}  // namespace detail

}  // namespace larp::hle::xgameui
