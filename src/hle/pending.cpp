// See larp/hle/pending.h. The interface lists `QueryApiImpl` asks for under
// these names are the ported modules' own. The fourth batch (net, dsp,
// audio) has no runtime interface and adds nothing. The sixth batch
// (gameinput) adds the settings menu's stand-in: a menu that is never open.
#include "larp/hle/pending.h"

#include "larp/hle/modules/display.h"
#include "larp/hle/modules/storage.h"
#include "larp/hle/modules/xgame.h"
#include "larp/hle/modules/xgamesave.h"
#include "larp/hle/modules/xstore.h"
#include "larp/hle/modules/xsystem.h"

namespace larp::hle::pending {

std::span<const xgameruntime::Interface> xsystem_interfaces() noexcept { return xsystem::interfaces(); }
std::span<const xgameruntime::Interface> xgame_interfaces() noexcept { return xgame::interfaces(); }
std::span<const xgameruntime::Interface> storage_interfaces() noexcept { return storage::interfaces(); }
std::span<const xgameruntime::Interface> display_interfaces() noexcept { return display::interfaces(); }
std::span<const xgameruntime::Interface> xgamesave_interfaces() noexcept { return xgamesave::interfaces(); }
std::span<const xgameruntime::Interface> xstore_interfaces() noexcept { return xstore::interfaces(); }

namespace settings {

// The menu closed, and nothing that could open it: the input is the title's.
bool input(u32, bool) noexcept { return false; }

}  // namespace settings

}  // namespace larp::hle::pending
