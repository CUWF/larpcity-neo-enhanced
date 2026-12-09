// See larp/hle/pending.h. The interface lists `QueryApiImpl` asks for under
// these names are the ported modules' own. The fourth batch (net, dsp,
// audio) has no runtime interface and adds nothing. The sixth batch
// (gameinput) added the settings menu's stand-in, which now passes on to the
// ported menu.
#include "larp/hle/pending.h"

#include "larp/hle/modules/display.h"
#include "larp/hle/modules/storage.h"
#include "larp/hle/modules/xgame.h"
#include "larp/hle/modules/xgamesave.h"
#include "larp/hle/modules/xstore.h"
#include "larp/hle/modules/xsystem.h"
#include "larp/hle/settings_menu.h"

namespace larp::hle::pending {

std::span<const xgameruntime::Interface> xsystem_interfaces() noexcept { return xsystem::interfaces(); }
std::span<const xgameruntime::Interface> xgame_interfaces() noexcept { return xgame::interfaces(); }
std::span<const xgameruntime::Interface> storage_interfaces() noexcept { return storage::interfaces(); }
std::span<const xgameruntime::Interface> display_interfaces() noexcept { return display::interfaces(); }
std::span<const xgameruntime::Interface> xgamesave_interfaces() noexcept { return xgamesave::interfaces(); }
std::span<const xgameruntime::Interface> xstore_interfaces() noexcept { return xstore::interfaces(); }

namespace settings {

// The menu is ported (larp/hle/settings_menu.h): these pass on to it, under
// the names gameinput's poll and the mouse call.
void from_pad(bool pad) noexcept { hle::settings::menu::from_pad(pad); }
bool input_with_state(u32 held, u32 pad_buttons, std::span<const u8> raw_vks) noexcept {
  return hle::settings::menu::input_with_state(held, pad_buttons, raw_vks);
}
bool is_open() noexcept { return hle::settings::menu::is_open(); }

}  // namespace settings

}  // namespace larp::hle::pending
