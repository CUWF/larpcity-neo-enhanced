// Which of the host's processors the title runs on (port of larp-hle
// modules/placement.rs).
//
// The console is uniform: eight cores of one kind with two hardware threads
// each, seven of them the title's, which are the fourteen processors its
// masks count. The title places its threads by those numbers with
// `SetThreadGroupAffinity`, its only placement call. On the console that
// only keeps groups of threads apart; it says nothing about which of a
// host's cores are the better ones, and a host has kinds: cores with a
// larger shared cache, or cores of a faster class.
//
// `LARP_CORES` says what is done:
// - `fast`, the default: the threads that run the title are bound to the
//   host's better cores, with the layer's threads that do a frame's work
//   beside them, and the title's masks are not passed on: the host's
//   scheduler spreads those threads over those cores. Every other thread
//   runs on all the processors the process was started with (pipeline
//   workers, writers and watchers, the emulated console units, the host
//   libraries' threads). The process itself is not bound: a thread's mask
//   must lie inside its process's. A new thread starts with its process's
//   mask, not its creator's, so each thread is bound by itself, before it
//   runs anything of its own: the title's main thread first thing
//   (title_thread); every thread a title image creates (CreateThread here
//   creates it suspended and binds it); the layer's threads that run title
//   code as each starts (title_thread); the layer's frame threads as each
//   starts (on_frame_thread). A mask a title image gives a thread with
//   `SetThreadAffinityMask` is not passed on either. A host whose cores are
//   all alike to the process binds nothing.
// - `title`: the process is not bound, and a mask of console processors is
//   translated: each console processor is one host core, taken in the host's
//   order, and the thread may run on every hardware thread of the cores its
//   mask names. A host that cannot give each console processor a core of its
//   own gets no placement.
// - `free`: nothing is bound and no mask is passed on.
#pragma once

#include "larp/core/base.h"
#include "larp/hle/registry.h"

namespace larp::hle::placement {

// `GROUP_AFFINITY`.
struct GroupAffinity {
  uptr mask;
  u16 group;
  u16 reserved[3];
};

// Reads the mode and, in `fast`, which processors threads are bound to, and
// has the layer's frame threads bound as they start. Called once, before any
// title code runs.
void start();

// Binds the calling thread, one that runs title code, where the title's
// threads run. Called first by such a thread.
void title_thread();

// The title's placement of a thread: not passed on, or translated from the
// console's processors to the host's, by the mode.
i32 SetThreadGroupAffinity(void* thread, const GroupAffinity* affinity, GroupAffinity* previous);

// A title image's mask for a thread: in `fast` not passed on (the answer is
// the mask the thread is taken to have, the better cores); in the other
// modes the host's call as it is.
uptr SetThreadAffinityMask(void* thread, uptr mask);

// A title image's new thread, bound where the title's threads run before it
// runs: created suspended, bound, then let go unless the title asked for it
// suspended.
void* CreateThread(const void* attributes, usize stack, const void* start, void* parameter, u32 flags, u32* id);

[[nodiscard]] HleModule module();

}  // namespace larp::hle::placement
