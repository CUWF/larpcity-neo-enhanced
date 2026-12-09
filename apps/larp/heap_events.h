// The title's statements that a range of its graphics heap is written, heard
// for the heap as a card buffer (port of apps/larp heap_events.rs): each
// detour turns its function's arguments into byte ranges of title memory and
// tells the GPU layer's feed. The table for the build is
// `game::hooks::HeapEvents`. What the feed does with a range is its own.
//
// The feed is reached through a small table (`Feed`), so that this file does
// not name the layer: a `larp` built with LARP_RUST_GPU starts with the Rust
// layer's (larp_rs_heapfeed_*, larp/ffi/gpu_rust.h and gpu_rust_heap.h); one
// without has none until set_feed, and places no hook.
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "larp/core/base.h"
#include "larp/game/hooks.h"
#include "larp/loader/detour.h"

namespace larp::app::heap_events {

// What the title's announcement was (for the feed's counts only): the Rust
// layer's `heapfeed::Event`, in its order.
enum class Event : u8 {
  WriteBack,         // a cache write-back of cached heap memory
  Flip,              // the frame heaps' flip: what was allocated after the write-back job
  TransientRelease,  // a transient page released
  TransientKick,     // a kept transient page at a kick, up to its cursor
  TransientRetired,  // a transient page its context retired and still holds
  Material,          // the material constants pool
  RecordPool,        // the record pool
  InstanceLists,     // the instance lists a view's finish job fills
  Layer,             // a write of the layer's own (not told from here)
};

// A range [from, to) of title memory.
struct Range {
  uptr from;
  uptr to;
};

// A named part of the heap's title memory, for the check's report. The name
// is a literal: the feed may keep it.
struct Region {
  std::string_view name;
  uptr from;
  uptr to;
};

// The GPU layer's heap feed (larp-gpu heapfeed.rs) and the one other call
// the flip's hook makes (reflex::frame_built). Every entry but `table` is
// set in a feed that is used.
struct Feed {
  bool (*on)() = nullptr;                                 // heapfeed::on
  void (*written)(uptr address, usize len, Event) = nullptr;  // heapfeed::written
  void (*cards_own)(std::span<const Range>) = nullptr;    // heapfeed::cards_own
  void (*regions)(std::span<const Region>) = nullptr;     // heapfeed::regions
  void (*transient_pool)(uptr from, uptr to) = nullptr;   // heapfeed::transient_pool
  void (*flipped)() = nullptr;                            // heapfeed::flipped
  void (*hooked)() = nullptr;                             // heapfeed::hooked
  void (*frame_built)() = nullptr;                        // reflex::frame_built
  // Diagnostics (tableslots::table): place 0 the bind, 1 a hit record. May
  // be null (a layer built without its diagnostics).
  void (*table)(usize place, uptr material, uptr table, u64 base, std::span<const u32> slots) = nullptr;
};

// The feed the hooks tell from now on. Before heap_events(), and before the
// title runs.
void set_feed(const Feed& feed) noexcept;

// Detours the title's statements that a range of its graphics heap is
// written, in the image at `base`, if it is a build we have them for, and
// tells the feed when all are in (heapfeed::hooked): without all of them the
// heap is not fed (its buffers have host copies of their own). Call before
// the title runs.
void heap_events(std::string_view blake3_hex, uptr base);

namespace detail {

// A context's page state as it stands.
struct PageState {
  uptr record;  // the page record (0: no page)
  uptr memory;  // the page's memory
  uptr cursor;
  usize left;   // the bytes left below the cursor
};

// The counts of what the detours saw (print_seen's line), by these indices.
inline constexpr usize kWalkStopped = 0;
inline constexpr usize kOutside = 1;
inline constexpr usize kStaleMark = 2;
inline constexpr usize kKickBelowTrim = 3;
inline constexpr usize kEndPhaseBelowTrim = 4;
inline constexpr usize kAsyncKickAllocated = 5;
inline constexpr usize kBindWhileSetting = 6;
inline constexpr usize kBindWaited = 7;
[[nodiscard]] u64 seen_count(usize what) noexcept;

// The table and the image the hooks work by (heap_events() sets them); for
// tests, with structures of their own. reset() forgets them, the pool, the
// marks and the counts (no hook may run meanwhile).
void set_table(const game::hooks::HeapEvents* table, uptr image) noexcept;
void reset() noexcept;

// Where a cursor stands after the trim before a keep-enqueue.
[[nodiscard]] uptr trimmed(const game::hooks::HeapEvents& t, const PageState& state) noexcept;
// The kept page of `cmdbuf` as it stands: from its cursor up to its mark, or
// to its end without one, is told, and the mark moves to the cursor. False
// if the context has no page in the pool.
bool kept(uptr cmdbuf, PageState* state) noexcept;
// The pages on the freed chains of a batch's entries are told and their
// marks forgotten.
void release_freed(uptr batch);
// The pages a batch of the graphics queue names at its enqueue, with no
// keep-enqueue under way.
void enqueue_pages(uptr batch);
// The line of what the detours saw.
[[nodiscard]] std::string seen_line();
// The key of `object` in the frame's instance map as the view's finish job
// forms it with pool index `pool`; none when the pool has no descriptor.
[[nodiscard]] std::optional<u32> instance_key(const game::hooks::ViewItems& v, uptr image, uptr object,
                                              usize pool) noexcept;
// Whether the frame's instance map holds `key`, probed as its inserter does.
[[nodiscard]] bool map_holds(const game::hooks::ViewItems& v, uptr image, u32 key) noexcept;
// The finish job `finish` for the view `vis`, with the entries whose object
// the frame's instance map does not hold left out of the list it reads (the
// title's list is put back at the return). By the table of set_table().
u64 without_unheld(uptr vis, u64 (*finish)(uptr));
// A detour's error in the words of the Rust's `DetourError`.
[[nodiscard]] std::string error_text(const detour::Error& e);

}  // namespace detail

}  // namespace larp::app::heap_events
