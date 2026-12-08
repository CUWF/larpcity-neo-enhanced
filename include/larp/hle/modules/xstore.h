// XStore as an offline console answers it (port of larp-hle
// modules/xstore.rs): the game's own licence is local and active (a full,
// owned game); the user owns no add-ons but those named in `LARP_OWNED`
// (durables the user bought on their console account, whose licences are
// then valid); what needs the store service (catalog, consumables, purchase
// and update pages, collection ids, update checks) fails with the documented
// store network error.
#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"

namespace larp::hle::xstore {

using xgameruntime::Hresult;

inline constexpr xgameruntime::Guid kProvider{0x0dd112ac, 0x7c24, 0x448c, {0xb9, 0x2b, 0x39, 0x60, 0xfb, 0x5b, 0xd3, 0x0c}};
// As the title (2026) asks for it; every slot it calls takes the public
// API's arguments in the 2020 order.
inline constexpr xgameruntime::Guid kIid2026{0xb09d803c, 0x2414, 0x4a05, {0x82, 0xc6, 0x66, 0xdf, 0xdc, 0x9e, 0x9a, 0x44}};
// The same table extended by durables licensing (0x238, 0x240).
inline constexpr xgameruntime::Guid kDurablesIid{0x2d42fea5, 0xe71d, 0x4b76, {0x97, 0xcd, 0xc5, 0x0a, 0xfb, 0xb3, 0xae, 0x5d}};

// The documented "failed to communicate with the store network".
inline constexpr Hresult kNetworkError = static_cast<Hresult>(0x89245301u);

// The game licence, as the public API lays it out.
struct GameLicense {
  u8 sku_store_id[18];
  bool is_active;
  bool is_trial_owned_by_this_user;
  bool is_disc_license;
  bool is_trial;
  u32 trial_seconds_remaining;
  u8 trial_unique_id[64];
  i64 expiration;
};
static_assert(sizeof(GameLicense) == 104);

extern const xgameruntime::Object object;
[[nodiscard]] std::span<const xgameruntime::Interface> interfaces() noexcept;

namespace detail {
// A full, active licence for the game's SKU (`<store id>/0010`, the store's
// first SKU), not a trial, without expiry.
[[nodiscard]] GameLicense game_license();
// The licence handles: which one a title holds says whether it is valid.
[[nodiscard]] const void* valid_license() noexcept;
[[nodiscard]] const void* invalid_license() noexcept;
// `LARP_OWNED` as ids: separated by commas, trimmed, upper case, no empty
// ones.
[[nodiscard]] std::vector<std::string> parse_owned(std::string_view text);
// The store ids of add-ons the user owns on their console account
// (`LARP_OWNED`, read once). Not set: none.
[[nodiscard]] const std::vector<std::string>& owned_ids();
}  // namespace detail

}  // namespace larp::hle::xstore
