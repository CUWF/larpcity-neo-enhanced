// Port of larp-loader tls_watch.rs (the Rust feature "diagnostics"). Always
// compiled; without LARP_DIAGNOSTICS the functions do nothing.
#include "larp/loader/tls_watch.h"

#if defined(LARP_DIAGNOSTICS)

#include <atomic>
#include <optional>
#include <vector>

#include <intrin.h>
#include <windows.h>

#include "larp/core/log.h"
#include "larp/loader/crash.h"
#include "larp/loader/tls.h"

namespace larp::tls_watch {

namespace {

// The watched words' offsets in the title's thread-local block.
constexpr usize kWords[3] = {0x188, 0x198, 0x1a8};
// A word below this (and not zero) holds no pointer.
constexpr u64 kSmall = 0x10000;
// Small-value writes logged in the process.
constexpr u32 kLoggedSmall = 16;

// DR7 for DR0 to DR2: local enables L0, L1, L2, and for each R/W = 01 (data
// write) and LEN = 10 (8 bytes), at bits 16, 20 and 24.
constexpr u64 kDr7Ours = 0b010101 | (u64{0x999} << 16);
// Every DR7 bit of DR0 to DR2 (enables, conditions and lengths).
constexpr u64 kDr7Mask = 0b111111 | (u64{0xfff} << 16);
// DR6's BS bit: a single step (trap flag), which is not ours.
constexpr u64 kDr6Step = u64{1} << 14;
// `CONTEXT_DEBUG_REGISTERS` without the architecture bit.
constexpr u32 kContextDebug = 0x10;

// A thread's state, in a dynamic TLS slot of its own: the low three bits
// say how far arming got, bit 3 that a small value was written, and the
// hits on each word are counted in 20 bits from kCountShift.
constexpr uptr kState = 0b111;
constexpr uptr kNone = 0;
// Armed; the test writes are running.
constexpr uptr kTesting = 1;
constexpr uptr kArmed = 2;
// The registers did not read back as set.
constexpr uptr kNotSet = 3;
// The registers read back as set, but the test writes did not all fire.
constexpr uptr kNotFiring = 4;
constexpr uptr kSmallSeen = uptr{1} << 3;
constexpr u32 kCountShift[3] = {4, 24, 44};
constexpr uptr kCountMax = 0xfffff;

// The dynamic TLS slot holding each thread's state; set when the handler is
// installed.
constexpr u32 kNoSlot = TLS_OUT_OF_INDEXES;
std::atomic<u32> g_slot{kNoSlot};

std::atomic<u32> g_threads_armed{0};
std::atomic<u32> g_threads_not_set{0};
std::atomic<u32> g_threads_not_firing{0};
std::atomic<u64> g_hits{0};
std::atomic<u64> g_small_hits{0};
std::atomic<u32> g_logged{0};

LogArg hex(const char* name, u64 value) noexcept {
  LogArg a;
  a.tag = ArgTag::Hex;
  a.name = name;
  a.bits = value;
  return a;
}

// This thread's state. Leaves the thread's last error as it was: the
// handler runs between any two of the title's instructions.
uptr state_of(u32 slot) noexcept {
  const DWORD error = GetLastError();
  const uptr state = reinterpret_cast<uptr>(TlsGetValue(slot));
  SetLastError(error);
  return state;
}

// The slot was set on this thread by arming before the handler writes it,
// so no allocation happens here.
void set_state(u32 slot, uptr state) noexcept {
  const DWORD error = GetLastError();
  TlsSetValue(slot, reinterpret_cast<void*>(state));
  SetLastError(error);
}

uptr count(uptr state, usize word) noexcept { return (state >> kCountShift[word]) & kCountMax; }

uptr bump(uptr state, usize word) noexcept {
  return count(state, word) == kCountMax ? state : state + (uptr{1} << kCountShift[word]);
}

// The title's thread-local block on this thread, if it has one.
std::optional<uptr> title_block() noexcept {
  const std::optional<u32> index = tls::title_tls_index();
  if (!index) return std::nullopt;
  // The thread's TLS array pointer (TEB+0x58), a plain load.
  const uptr array = static_cast<uptr>(__readgsqword(0x58));
  if (array == 0) return std::nullopt;
  // The array has a slot for every TLS index of the process.
  const uptr block = *reinterpret_cast<const uptr*>(array + uptr{*index} * 8);
  if (block == 0) return std::nullopt;
  return block;
}

// Reads the calling thread's debug registers; false if that fails.
bool debug_registers(CONTEXT& context) noexcept {
  context = CONTEXT{};
  context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
  return GetThreadContext(GetCurrentThread(), &context) != 0;
}

bool set_registers(const u64 targets[3]) noexcept {
  CONTEXT c;
  if (!debug_registers(c)) return false;
  c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
  c.Dr0 = targets[0];
  c.Dr1 = targets[1];
  c.Dr2 = targets[2];
  c.Dr6 = 0;
  c.Dr7 = (c.Dr7 & ~kDr7Mask) | kDr7Ours;
  // Sets only the debug registers of the calling thread.
  if (SetThreadContext(GetCurrentThread(), &c) == 0) return false;
  CONTEXT back;
  if (!debug_registers(back)) return false;
  return back.Dr0 == targets[0] && back.Dr1 == targets[1] && back.Dr2 == targets[2] &&
         (back.Dr7 & kDr7Mask) == kDr7Ours;
}

// Logs a write that left a value that is no pointer in a watched word.
void log_small(usize word, u64 value, const CONTEXT& context) {
  const u32 tid = GetCurrentThreadId();
  const std::string before = crash::locate(static_cast<uptr>(context.Rip));
  LARP_LOG_RATE(Warn, 255, 0, "tls_watch",
                "TLS write watch: a thread wrote a small value to its title block; the writing instruction is "
                "the one before `before` (a data breakpoint traps after the write); return addresses follow",
                log_arg("thread", tid), hex("value", value), hex("word", word), log_arg("before", before));
  const std::vector<u64> frames = crash::unwind(context);
  // A record's text holds kMaxText bytes: the addresses go out in as many
  // records as they need.
  std::string line;
  const auto flush = [&line, tid] {
    if (line.empty()) return;
    LARP_LOG_RATE(Warn, 255, 0, "tls_watch", "TLS write watch: return addresses", log_arg("thread", tid),
                  log_arg("frames", line));
    line.clear();
  };
  for (usize i = 1; i < frames.size(); ++i) {
    const std::string frame = crash::locate(static_cast<uptr>(frames[i]));
    if (!line.empty() && line.size() + 1 + frame.size() > kMaxText) flush();
    if (!line.empty()) line += ' ';
    line += frame;
  }
  flush();
}

LONG CALLBACK on_exception(EXCEPTION_POINTERS* info) {
  // The system passes valid exception pointers.
  const EXCEPTION_RECORD& record = *info->ExceptionRecord;
  CONTEXT& context = *info->ContextRecord;
  if (record.ExceptionCode != static_cast<DWORD>(EXCEPTION_SINGLE_STEP)) return EXCEPTION_CONTINUE_SEARCH;
  const u32 slot = g_slot.load(std::memory_order_acquire);
  if (slot == kNoSlot) return EXCEPTION_CONTINUE_SEARCH;
  uptr state = state_of(slot);
  if ((state & kState) == kNone || (state & kState) == kNotSet) return EXCEPTION_CONTINUE_SEARCH;
  const std::optional<uptr> block = title_block();
  if (!block) return EXCEPTION_CONTINUE_SEARCH;
  if ((context.ContextFlags & kContextDebug) == 0) {
    // The exception's context lacks the debug registers: they are read and
    // put in it, so that continuing clears DR6 and keeps the rest.
    CONTEXT r;
    if (!debug_registers(r)) return EXCEPTION_CONTINUE_SEARCH;
    context.Dr0 = r.Dr0;
    context.Dr1 = r.Dr1;
    context.Dr2 = r.Dr2;
    context.Dr3 = r.Dr3;
    context.Dr6 = r.Dr6;
    context.Dr7 = r.Dr7;
    context.ContextFlags |= CONTEXT_DEBUG_REGISTERS;
  }
  const u64 registers[3] = {context.Dr0, context.Dr1, context.Dr2};
  u64 ours = 0;
  for (usize i = 0; i < 3; ++i) {
    const usize word = kWords[i];
    if ((context.Dr6 & (u64{1} << i)) == 0 || registers[i] != static_cast<u64>(*block + word)) continue;
    ours |= u64{1} << i;
    state = bump(state, i);
    if ((state & kState) == kTesting) continue;
    g_hits.fetch_add(1, std::memory_order_relaxed);
    // The word is in this thread's block, which is live.
    const u64 value = *reinterpret_cast<const volatile u64*>(*block + word);
    if (value != 0 && value < kSmall) {
      state |= kSmallSeen;
      g_small_hits.fetch_add(1, std::memory_order_relaxed);
      if (g_logged.fetch_add(1, std::memory_order_relaxed) < kLoggedSmall) log_small(word, value, context);
    }
  }
  if (ours == 0) return EXCEPTION_CONTINUE_SEARCH;
  set_state(slot, state);
  context.Dr6 &= ~ours;
  if ((context.Dr6 & kDr6Step) != 0) {
    // A single step of someone else's as well: theirs to handle.
    return EXCEPTION_CONTINUE_SEARCH;
  }
  return EXCEPTION_CONTINUE_EXECUTION;
}

}  // namespace

TlsWatchCounts tls_watch_counts() noexcept {
  TlsWatchCounts c;
  c.threads_armed = g_threads_armed.load(std::memory_order_relaxed);
  c.threads_not_set = g_threads_not_set.load(std::memory_order_relaxed);
  c.threads_not_firing = g_threads_not_firing.load(std::memory_order_relaxed);
  c.hits = g_hits.load(std::memory_order_relaxed);
  c.small_hits = g_small_hits.load(std::memory_order_relaxed);
  return c;
}

void install() noexcept {
  const u32 slot = TlsAlloc();
  if (slot == kNoSlot) {
    LARP_LOG(Debug, "tls_watch", "TLS write watch: no TLS slot free, nothing is watched");
    return;
  }
  u32 none = kNoSlot;
  if (g_slot.compare_exchange_strong(none, slot, std::memory_order_acq_rel)) {
    // The handler only acts on single-step exceptions of registers it set,
    // and lets everything else through.
    AddVectoredExceptionHandler(1, &on_exception);
  }
}

void arm_this_thread() noexcept {
  const u32 slot = g_slot.load(std::memory_order_acquire);
  if (slot == kNoSlot) return;
  const std::optional<uptr> block = title_block();
  if (!block) return;
  const u64 targets[3] = {static_cast<u64>(*block + kWords[0]), static_cast<u64>(*block + kWords[1]),
                          static_cast<u64>(*block + kWords[2])};
  const bool set = (*block % 8 == 0) && set_registers(targets);
  const u32 tid = GetCurrentThreadId();
  if (!set) {
    set_state(slot, kNotSet);
    if (g_threads_not_set.fetch_add(1, std::memory_order_relaxed) == 0) {
      LARP_LOG(Debug, "tls_watch",
               "TLS write watch: the debug registers did not read back as set, this thread is not watched",
               log_arg("thread", tid));
    }
    return;
  }
  set_state(slot, kTesting);
  for (const u64 target : targets) {
    // The word is in this thread's own block, which no other thread writes,
    // and gets back the value it holds.
    volatile u64* const word = reinterpret_cast<volatile u64*>(static_cast<uptr>(target));
    const u64 held = *word;
    *word = held;
  }
  const uptr tested = state_of(slot);
  if (count(tested, 0) == 1 && count(tested, 1) == 1 && count(tested, 2) == 1) {
    set_state(slot, kArmed);
    if (g_threads_armed.fetch_add(1, std::memory_order_relaxed) == 0) {
      LARP_LOG(Debug, "tls_watch", "TLS write watch: armed (the first thread)", log_arg("thread", tid),
               hex("block", *block));
    }
  } else {
    set_state(slot, kNotFiring);
    if (g_threads_not_firing.fetch_add(1, std::memory_order_relaxed) == 0) {
      LARP_LOG(Debug, "tls_watch",
               "TLS write watch: the debug registers read back as set, but the test writes did not all fire",
               log_arg("thread", tid));
    }
  }
}

std::string at_assertion(uptr block) {
  const u32 slot = g_slot.load(std::memory_order_acquire);
  if (slot == kNoSlot) return "  TLS write watch: not installed";
  const uptr state = state_of(slot);
  const char* armed = "";
  switch (state & kState) {
    case kNone: armed = "this thread was never armed"; break;
    case kTesting: armed = "this thread was armed, its test writes running"; break;
    case kArmed: armed = "this thread was armed"; break;
    case kNotSet: armed = "this thread's debug registers did not read back as set"; break;
    default: armed = "this thread's debug registers read back as set but its test writes did not fire"; break;
  }
  std::string hits;
  for (usize i = 0; i < 3; ++i) {
    if (i != 0) hits += ", ";
    hits += std::format("+{:#x} {}", kWords[i], count(state, i));
  }
  const bool seen = (state & kSmallSeen) != 0;
  std::string line = std::format(
      "  TLS write watch: {}; hits on this thread: {}; small-value write recorded on this thread: {}", armed, hits,
      seen ? "yes" : "no");
  bool small_now = false;
  for (const usize word : kWords) {
    // The words are in `block`, this thread's live block.
    const u64 value = *reinterpret_cast<const volatile u64*>(block + word);
    if (value != 0 && value < kSmall) small_now = true;
  }
  if (small_now && !seen) {
    line += "; a word holds a small value no watched write on this thread left: it was written "
            "by another thread, by the kernel during a system call (a hardware breakpoint set "
            "this way does not fire on a kernel-mode write), or before this thread was armed";
  }
  const TlsWatchCounts c = tls_watch_counts();
  line += std::format("; in the process: {} threads armed, {} not set, {} not firing, {} hits, {} small",
                      c.threads_armed, c.threads_not_set, c.threads_not_firing, c.hits, c.small_hits);
  return line;
}

}  // namespace larp::tls_watch

#else  // !LARP_DIAGNOSTICS

namespace larp::tls_watch {

TlsWatchCounts tls_watch_counts() noexcept { return TlsWatchCounts{}; }

void install() noexcept {}

void arm_this_thread() noexcept {}

std::string at_assertion(uptr) { return "  TLS write watch: not installed"; }

}  // namespace larp::tls_watch

#endif  // LARP_DIAGNOSTICS
