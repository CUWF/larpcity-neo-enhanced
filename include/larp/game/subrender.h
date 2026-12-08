// More recording threads than the build has: what the layer changes in the
// title for it, for one exact executable.
//
// The title records its parallel render phases on five threads. A thread's
// TLS block has a flag byte (1 on a recording thread) and an index byte (the
// thread's number), and the title's per-thread data are static tables
// addressed by the index ("by worker", five elements) or by index + flag
// ("by slot", six: the render thread's and the five). An added thread gets
// an index byte the build never used, far enough up that its elements of
// every table lie behind the title's own, and every table is moved to where
// it has that room.
#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>

#include "larp/core/base.h"
#include "larp/game/builds.h"
#include "larp/game/mips.h"

namespace larp::game::subrender {

using mips::CallSite;

/// What a table is addressed by.
enum class By : u8 {
  /// The TLS index byte plus the flag byte: six elements in the build.
  Slot,
  /// The TLS index byte: five elements in the build.
  Worker,
  /// The thread's number among the recording threads (0, 1, 2, ...).
  Thread,
  /// The number of tasks under way when a task is made.
  Rank,
};

constexpr std::string_view debug_name(By v) noexcept {
  switch (v) {
    case By::Slot: return "Slot";
    case By::Worker: return "Worker";
    case By::Thread: return "Thread";
    case By::Rank: return "Rank";
  }
  return "By";
}

/// What an added thread's element of a table starts as.
enum class Fill : u8 {
  Zero,
  /// Every byte 0xFF: the title's initialisers set the build's elements to
  /// -1, one by one.
  Ones,
  /// The bytes of the build's last element when the recording threads are
  /// first started.
  Copy,
};

constexpr std::string_view debug_name(Fill v) noexcept {
  switch (v) {
    case Fill::Zero: return "Zero";
    case Fill::Ones: return "Ones";
    case Fill::Copy: return "Copy";
  }
  return "Fill";
}

/// What is done for the added threads' elements after a call of the title's
/// that finishes the build's last element of an array (its rcx).
enum class Act : u8 {
  /// The same call with each added element's address.
  Call,
  /// The last element's bytes copied to each added one (viewports).
  Copy,
};

constexpr std::string_view debug_name(Act v) noexcept {
  switch (v) {
    case Act::Call: return "Call";
    case Act::Copy: return "Copy";
  }
  return "Act";
}

/// A static table of the title's with an element per recording thread.
#define LARP_GAME_SUBRENDER_TABLE_FIELDS(F)                                   \
  /* Its offset in the image and its length there. */                         \
  F(rva, usize)                                                               \
  F(len, usize)                                                               \
  /* An element's size. */                                                    \
  F(stride, usize)                                                            \
  /* Where in the table each row's first element lies: one row, or several */ \
  /* the code reaches from the first one's address.                        */ \
  F(rows, std::span<const usize>)                                             \
  F(by, By)                                                                   \
  F(fill, Fill)                                                               \
  /* How many instructions of the build address it. */                        \
  F(sites, u32)                                                               \
  /* Instructions that reach it from an address outside it. */                \
  F(extra, std::span<const u32>)                                              \
  /* 32-bit displacements that reach it from a register holding the        */ \
  /* address of an object it lies in, which stays: where, and the value.   */ \
  F(fields, std::span<const Tuple2<u32, i32>>)                                \
  /* Offsets in an element of pointers into the element itself, which a    */ \
  /* copy of it has to have aimed at the copy.                             */ \
  F(fix, std::span<const usize>)
LARP_GAME_STRUCT(Table, LARP_GAME_SUBRENDER_TABLE_FIELDS);

/// Title code rewritten in place: where, and the bytes there.
#define LARP_GAME_SUBRENDER_SITE_FIELDS(F) \
  F(rva, usize)                            \
  F(old, std::span<const u8>)
LARP_GAME_STRUCT(Site, LARP_GAME_SUBRENDER_SITE_FIELDS);

/// A call in code that builds or rewrites an array by worker or by slot
/// element by element, written out five or six times: the one on the last
/// element.
#define LARP_GAME_SUBRENDER_BUILT_FIELDS(F)                                   \
  F(call, CallSite)                                                           \
  F(stride, usize)                                                            \
  F(by, By)                                                                   \
  F(act, Act)                                                                 \
  /* Where the last element of each array the code has just finished lies  */ \
  /* from the call's rcx.                                                  */ \
  F(rows, std::span<const std::ptrdiff_t>)                                    \
  /* The array among `tables` the added elements are in, where the call's  */ \
  /* rcx is not its last element (a temporary the title then stores from). */ \
  F(into, std::optional<usize>)
LARP_GAME_STRUCT(Built, LARP_GAME_SUBRENDER_BUILT_FIELDS);

/// The seven viewports the title allocates for "the thread's slot, or the
/// one after it while the thread has a current viewport", all alike: the
/// added threads' are allocated after the function that makes them and
/// copied from the last after the one that refreshes them.
#define LARP_GAME_SUBRENDER_SLOT_VIEWPORTS_FIELDS(F)                          \
  /* The table of their pointers among `tables`. */                           \
  F(table, usize)                                                             \
  F(create, usize)                                                            \
  F(refresh, usize)                                                           \
  /* xmem_new16(size) -> address, and a viewport's size. */                   \
  F(allocate, usize)                                                          \
  F(size, usize)
LARP_GAME_STRUCT(SlotViewports, LARP_GAME_SUBRENDER_SLOT_VIEWPORTS_FIELDS);

/// The queue object of async compute, which ends with an event per slot: it
/// is made longer and the added slots' events are made after its constructor.
#define LARP_GAME_SUBRENDER_ASYNC_QUEUE_FIELDS(F)                             \
  /* `mov ecx, size` before the allocation and `mov edx, size` before the  */ \
  /* sized free.                                                           */ \
  F(alloc, Site)                                                              \
  F(free, Site)                                                               \
  F(size, usize)                                                              \
  /* The call of its constructor (`this`). */                                 \
  F(construct, CallSite)                                                      \
  /* The events' offset in the object (by slot) and                        */ \
  /* frame_event_create_auto() -> handle.                                  */ \
  F(events_at, usize)                                                         \
  F(event_create, usize)
LARP_GAME_STRUCT(AsyncQueue, LARP_GAME_SUBRENDER_ASYNC_QUEUE_FIELDS);

/// The particle manager's three arrays by worker, which lie inside the
/// object: the object is made longer and the arrays are used at its end.
#define LARP_GAME_SUBRENDER_PARTICLES_FIELDS(F)                               \
  /* `mov ecx, size` before the allocation and `mov edx, size` before the  */ \
  /* sized free.                                                           */ \
  F(alloc, Site)                                                              \
  F(free, Site)                                                               \
  F(size, usize)                                                              \
  /* The constructor (`this`), which fills the arrays where the build has  */ \
  /* them.                                                                 */ \
  F(constructor, usize)                                                       \
  /* Each array's offset in the object, its element's size and the byte    */ \
  /* its elements are filled with.                                         */ \
  F(arrays, std::array<Tuple3<usize, usize, u8>, 3>)                          \
  /* The 32-bit displacements that address an array: offset in the image,  */ \
  /* and which array.                                                      */ \
  F(uses, std::span<const Tuple2<usize, usize>>)
LARP_GAME_STRUCT(Particles, LARP_GAME_SUBRENDER_PARTICLES_FIELDS);

#define LARP_GAME_SUBRENDER_SUBRENDER_FIELDS(F)                               \
  F(tables, std::span<const Table>)                                           \
  /* The table of wait semaphores among `tables`, and                      */ \
  /* frame_sema_create(initial) -> handle.                                 */ \
  F(wait_semaphores, usize)                                                   \
  F(semaphore_create, usize)                                                  \
  /* Functions that change every slot when called off a recording thread,  */ \
  /* each with 0 (it is run again for an added slot) or the dirty bits it  */ \
  /* sets in every slot while it stores to the first only. And the table   */ \
  /* of the dirty words among `tables`: three rows of a word per slot.     */ \
  F(replay, std::span<const Tuple2<usize, u32>>)                              \
  F(dirty_words, usize)                                                       \
  /* frame_run_render_phases(list): its first call makes the recording     */ \
  /* threads.                                                              */ \
  F(run_phases, usize)                                                        \
  /* `mov [count], 5`: the immediate is the instruction's last four bytes. */ \
  F(count, Site)                                                              \
  /* In frame_subrender_worker_main, `mov byte [rax + flag], 1` with the   */ \
  /* thread's number in sil and its TLS block in rax.                      */ \
  F(index_store, Site)                                                        \
  /* In frame_worker_tagged_wait_q, `movzx r10d, byte [rax + index]`: r10  */ \
  /* becomes the waiter's tag (less one) and its semaphore's number.       */ \
  F(tag_index, Site)                                                          \
  /* `cmp reg, 4`: the highest rank that has a page reservation. */           \
  F(rank_bounds, std::array<Site, 3>)                                         \
  /* `mov byte [g_rdev_async_compute_enabled_q], 1`. */                       \
  F(async_compute, Site)                                                      \
  F(async_queue, AsyncQueue)                                                  \
  /* `mov byte [mask], 0x1F`: a bit for each recording thread's context,   */ \
  /* which takes its "queue slot" from this mask when it is made. The mask */ \
  /* is a byte, so the recording threads are eight at most.                */ \
  F(context_slots, Site)                                                      \
  /* A texture's state record has two pointers per queue slot, five of     */ \
  /* each (first_use_rec at +0, worker_xrec at +0x28): the six             */ \
  /* instructions that address them by the slot (load, store, clear in     */ \
  /* gctx_record_first_use; the same in gctx_worker_xrec_get_or_alloc).    */ \
  F(track_slots, std::array<Site, 6>)                                         \
  /* The two places in rtgt_shadow_zcm_copy_map_q that take this thread's  */ \
  /* view of a local light's depth target ([12 rows][5] of {views, count}, */ \
  /* 16 bytes each, by the index byte).                                    */ \
  F(shadow_views, std::array<Site, 2>)                                        \
  /* In tex_alloc_state_track, the call that clears a record just          */ \
  /* allocated (rcx).                                                      */ \
  F(track_made, CallSite)                                                     \
  F(built, std::span<const Built>)                                            \
  F(slot_viewports, SlotViewports)                                            \
  /* Sizes of objects that end, or are made to end, with an array by       */ \
  /* worker (`mov ecx, size` at the allocation, `mov edx, size` at the     */ \
  /* sized free), and the size that holds the added elements.              */ \
  F(grown, std::span<const Tuple2<Site, u32>>)                                \
  /* A function that sets every element of a table (its number in          */ \
  /* `tables`) to -1, the build's five by name: the layer does it for the  */ \
  /* added ones after it.                                                  */ \
  F(reset, Tuple2<usize, usize>)                                              \
  F(particles, Particles)                                                     \
  /* Offsets of the flag and the index bytes in the TLS block. */             \
  F(flag_at, usize)                                                           \
  F(index_at, usize)                                                          \
  /* The index bytes of the threads that can be added, in order. */           \
  F(added, std::span<const u8>)
LARP_GAME_STRUCT(Subrender, LARP_GAME_SUBRENDER_SUBRENDER_FIELDS);

/// The one build's table (constant-initialized; `hooks::Hooks::subrender`
/// points at it).
extern const Subrender SUBRENDER;

}  // namespace larp::game::subrender
