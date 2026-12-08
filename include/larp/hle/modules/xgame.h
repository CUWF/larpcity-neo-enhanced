// The title's own id (from its manifest), which runtime areas exist, and
// game invites and events (port of larp-hle modules/xgame.rs). Offline no
// invite arrives and events go nowhere.
#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"

namespace larp::hle::xgame {

using xgameruntime::Hresult;

// Title id and launching another title.
inline constexpr xgameruntime::Guid kTitleProvider{0x973a344e, 0x24bf, 0x4d0f, {0x84, 0x57, 0x56, 0xc5, 0x34, 0x89, 0x2b, 0x29}};
// As Minecraft (2022) asks for it.
inline constexpr xgameruntime::Guid kTitleIid{0x2549f142, 0x6419, 0x4a06, {0x97, 0xb5, 0x93, 0x1a, 0xab, 0x7c, 0x2f, 0x34}};
// Feature checks; the interface id is the provider's, as for the next two.
inline constexpr xgameruntime::Guid kFeatures{0x8836fe87, 0xedb9, 0x4fe3, {0x8d, 0xad, 0x05, 0xf0, 0xd2, 0xcd, 0x5b, 0x40}};
inline constexpr xgameruntime::Guid kInvites{0x0651aae2, 0x4012, 0x4077, {0xbf, 0x84, 0x8b, 0x90, 0x97, 0x09, 0x0e, 0x2c}};
inline constexpr xgameruntime::Guid kEvents{0xbbfbdcc7, 0xbfe7, 0x409b, {0xa5, 0xca, 0xed, 0xf0, 0x54, 0x96, 0x0b, 0x4d}};

extern const xgameruntime::Object title_object;
extern const xgameruntime::Object features_object;
extern const xgameruntime::Object invites_object;
extern const xgameruntime::Object events_object;
[[nodiscard]] std::span<const xgameruntime::Interface> interfaces() noexcept;

namespace detail {
// Our own arguments for the relaunch: the title's executable (`current`)
// replaced by `exe`, earlier title arguments dropped, `args` after `--`.
// `exe` and `args` are UTF-8.
[[nodiscard]] std::vector<std::wstring> relaunch_args(std::vector<std::wstring> ours, std::wstring_view current,
                                                      std::string_view exe, std::string_view args);
}  // namespace detail

}  // namespace larp::hle::xgame
