// A title function run again for threads the title was not built for (port
// of larp-loader replay.rs).
//
// The title keeps a copy of its render state per recording thread ("slot")
// and its state setters have two ways through them: on a recording thread (a
// flag byte in the thread's TLS block is 1) a setter changes that thread's
// slot, found by an index byte beside the flag; on any other thread it
// changes every slot, with code written out for the slots the build has.
// Slots added behind the title's back are reached by the first way and not
// by the second.
//
// So each such function is detoured to a thunk. On a recording thread the
// thunk is a jump to the function. Elsewhere it first calls the function
// once for every added slot with the thread's TLS bytes saying "recording
// thread, that slot", so the function does for the added slot what it is
// about to do for the title's own, by its own code; then, with the bytes as
// they were, it calls it as the title did, last, so that what the function
// leaves in the calling thread's own state is what the title leaves there.
// Functions the function calls meanwhile see the same bytes and follow. A
// detoured function entered while another one's call is under way on the
// thread (flag 0) is not run again by itself: the outer one's added runs
// went through it, once per slot.
//
// Some setters store to the calling thread's slot only and mark every slot
// dirty. Those are not run again: the thunk sets their dirty bits in the
// added slots' words after the call.
//
// What must hold of a function for this to be the same as a longer loop in
// it is the caller's to know: that it does nothing else that a repeat with
// the same arguments would change.
//
// The thunk passes on rcx, rdx, r8, r9, r10, xmm0 to xmm3 and eight stack
// arguments, afresh for each run, and returns the last run's rax and xmm0.
#pragma once

#include <array>
#include <atomic>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/loader/detour.h"

namespace larp::replay {

// The most slots that can be added (Rust's MAX_ADDED).
inline constexpr usize kMaxAdded = 16;

// A function for replay_install: its start, its end, and the dirty bits it
// sets in the added slots instead of running again, or 0.
struct Function {
  uptr start;
  uptr end;
  u32 dirty;
};

// detour::detour with the displaced instructions found by decoding the
// function `[target, end)`: refused if its first five bytes hold a branch or
// are branched into. As detour(); `[target, end)` is a whole function of
// mapped code.
[[nodiscard]] detour::Res<> detour_found(uptr target, uptr end, uptr hook, std::atomic<uptr>& original) noexcept;

// Says which TLS bytes the thunk and its helpers read: the title's TLS
// index, and the offsets of the flag and the index bytes in its block.
void replay_bytes(u32 tls_index, usize flag_at, usize index_at) noexcept;

// The index bytes of the added slots' threads: from now on a detoured
// function called off the recording threads runs once more for each.
void replay_for(std::span<const u8> index_bytes) noexcept;

// Says where the three rows of the slots' dirty words are.
void replay_dirty(std::array<uptr, 3> rows) noexcept;

// Calls run again since the process started.
[[nodiscard]] usize replayed() noexcept;

// Detours each function of `functions` to the replay thunk. Returns the ones
// that could not be detoured, with why. replay_bytes is called first. Each
// range is a whole function of mapped title code; no title code runs yet.
[[nodiscard]] std::vector<std::pair<uptr, detour::Error>> replay_install(std::span<const Function> functions);

namespace detail {

// What a detour displaces: the bytes, and the offsets of the 32-bit fields
// that are relative to the instruction's end.
struct Displaced {
  std::vector<u8> bytes;
  std::vector<usize> relative;
};

// The first whole instructions of the function `code` (which is at address
// `target` and runs to the function's end), five bytes or more, with the
// offsets of the fields relative to the instruction's end (RIP-relative
// operands, direct calls). nullopt if they hold a branch, or if code of the
// function branches into them.
[[nodiscard]] std::optional<Displaced> displaced(std::span<const u8> code, uptr target);

// The count of added slots, kept for this thread's passes (the outermost
// begin of a replayed call takes it).
usize snapshot_added_count() noexcept;
// The slot of the pass with `left` runs still to make, counted from the kept
// count; nullopt when `left` is more than it.
[[nodiscard]] std::optional<usize> replay_slot(u32 left) noexcept;

}  // namespace detail

}  // namespace larp::replay
