// A write watch on three words of the title's thread-local block (port of
// larp-loader tls_watch.rs; active only when LARP_DIAGNOSTICS is defined,
// otherwise every function is a no-op and the counts are zero). A title job
// frees a pointer it reads from one of them and has found a small value
// there that is no pointer, although the title's own code only stores
// allocation results in them. The watch names the code that writes such a
// value. It is a diagnostic, to be deleted once that writer is named.
//
// The words are the pointers of three per-thread lists, at +0x188, +0x198
// and +0x1A8 of the block. A thread watches its own block with debug
// registers DR0 to DR2 (break on write, 8 bytes, local enable), which it
// sets itself before title code runs on it (arm_this_thread): the title's
// main thread before the title's images attach, and every thread that
// starts once one is attached, from our TLS callback (threads.h). Threads
// that were running before the first attach are not watched. A write to
// this thread's block by another thread does not fire (the registers are
// per thread), nor does one the kernel makes during a system call.
//
// Arming is checked twice: the registers are read back, then each word is
// written with the value it holds, which must fire the watch once per word.
//
// A data breakpoint traps once the writing instruction is done, as a
// single-step exception whose DR6 names the register that fired. The
// handler, first in the vectored list, counts each hit; a value that is not
// zero and is below 0x10000 is no pointer, and the first 16 such writes are
// logged at once with the instruction pointer and the stack's return
// addresses.
//
// Under Wine the registers are set through ptrace by wineserver; that fails
// when the process is already traced, and the read-back then shows it.
#pragma once

#include <string>

#include "larp/core/base.h"

namespace larp::tls_watch {

// What the watch has done in this process.
struct TlsWatchCounts {
  // Threads whose registers read back as set and whose test writes fired.
  u32 threads_armed = 0;
  // Threads whose registers did not read back as set.
  u32 threads_not_set = 0;
  // Threads whose registers read back as set but whose test writes did not
  // all fire.
  u32 threads_not_firing = 0;
  // Writes to the watched words, test writes left out.
  u64 hits = 0;
  // Of those, the writes that left a value that is not zero and is below
  // 0x10000.
  u64 small_hits = 0;
};

// The watch's counts so far.
[[nodiscard]] TlsWatchCounts tls_watch_counts() noexcept;

// Installs the exception handler, at the head of the vectored list; call
// before any thread arms. Without a free TLS slot nothing is watched.
void install() noexcept;

// Watches the three words of this thread's title block, if the title has a
// block on it; reports a thread whose registers do not take.
void arm_this_thread() noexcept;

// For a crash report at the title's assertion, on the asserting thread:
// what the watch saw of this thread's words in `block`.
[[nodiscard]] std::string at_assertion(uptr block);

}  // namespace larp::tls_watch
