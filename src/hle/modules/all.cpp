// Implementations, one module per area of the console API (port of larp-hle
// modules/mod.rs).
//
// Adding an API: write a function named exactly like the import, with its
// Win64 signature, then list it with LARP_HLE_EXPORT in the module's
// `module()`. Run `larp census` over your titles to see what is still
// missing.
#include "larp/hle/modules/apu.h"
#include "larp/hle/modules/audio.h"
#include "larp/hle/modules/d3d12x.h"
#include "larp/hle/modules/dsp.h"
#include "larp/hle/modules/files.h"
#include "larp/hle/modules/gameinput.h"
#include "larp/hle/modules/kernel.h"
#include "larp/hle/modules/lifecycle.h"
#include "larp/hle/modules/media.h"
#include "larp/hle/modules/dstorage.h"
#include "larp/hle/modules/net.h"
#include "larp/hle/modules/placement.h"
#include "larp/hle/modules/waits.h"
#include "larp/hle/modules/xg.h"
#include "larp/hle/modules/xmem.h"
#include "larp/hle/modules/xgameruntime.h"
#include "larp/hle/modules/xsystem.h"
#include "larp/hle/registry.h"

namespace larp::hle::modules {

std::vector<HleModule> all() {
  // The Rust order.
  // xasync, xuser, xgameui, xpackage, xnetworking, speech, xgame, storage,
  // display, xgamesave and xstore are not listed, as in the Rust: titles
  // reach them through xgameruntime's QueryApiImpl. xsystem's module is its
  // registry imports (the device type).
  std::vector<HleModule> out;
  out.push_back(kernel::module());
  out.push_back(xgameruntime::module());
  out.push_back(gameinput::module());
  out.push_back(d3d12x::module());
  out.push_back(audio::module());
  out.push_back(dsp::module());
  out.push_back(xg::module());
  out.push_back(apu::module());
  out.push_back(media::module());
  out.push_back(dstorage::module());
  out.push_back(files::module());
  out.push_back(lifecycle::module());
  out.push_back(net::module());
  out.push_back(placement::module());
  out.push_back(waits::module());
  out.push_back(xmem::module());
  out.push_back(xsystem::module());
  return out;
}

}  // namespace larp::hle::modules
