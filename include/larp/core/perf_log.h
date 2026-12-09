// CPU-side figures for play.log, off unless LARP_PERF_LOG=1 (design 8.1).
//
// With it on, one `larp::perf` line is written at the GPU layer's report interval (every 5 s, beside its
// fps line): the frame times' median, 99th and 99.9th percentile and the "1% low" frame rate, the process's
// CPU use and its busiest threads', and the DirectStorage requests' time in the queue and in the workers
// (median and 99th percentile).
//
// Cost while off: each hook is one relaxed load of a bool and a branch that is not taken; no clock is
// read, nothing is stored. While on: a present reads the clock once and adds to a histogram; a request
// reads it three times; the report walks the process's threads once per interval.
#pragma once

#include <atomic>
#include <bit>

#include "larp/core/base.h"
#include "larp/core/platform.h"

namespace larp::perf {

namespace detail {
extern std::atomic<bool> g_on;
void frame_slow() noexcept;
void dstorage_slow(u64 queued, u64 started, u64 bytes) noexcept;

// Durations in 8 buckets per power of two (bucket width at most 12.5% of the value), of nanoseconds.
// Many threads add; the report takes the counts and clears them.
inline constexpr usize kSub = 8;
inline constexpr usize kBuckets = 64 * kSub;
[[nodiscard]] constexpr usize bucket_of(u64 ns) noexcept {
  if (ns < kSub) return static_cast<usize>(ns);
  const int top = 63 - std::countl_zero(ns);  // >= 3
  return static_cast<usize>(top - 2) * kSub + static_cast<usize>((ns >> (top - 3)) & (kSub - 1));
}
// The largest value of bucket `b`.
[[nodiscard]] constexpr u64 bucket_top(usize b) noexcept {
  if (b < kSub) return b;
  const usize top = b / kSub + 2;
  const u64 low = (u64{kSub} + b % kSub) << (top - 3);
  return low + ((u64{1} << (top - 3)) - 1);
}
}  // namespace detail

// Reads LARP_PERF_LOG (once; later calls do nothing). Before it, everything here is off.
void start() noexcept;
[[nodiscard]] inline bool on() noexcept { return detail::g_on.load(std::memory_order_relaxed); }

// A present, on the thread that presents.
inline void frame() noexcept {
  if (on()) [[unlikely]] detail::frame_slow();
}

// The clock for dstorage_done: 0 while off.
[[nodiscard]] inline u64 stamp() noexcept { return on() ? thread::ticks() : 0; }
// A DirectStorage request has finished: stamp() when the title submitted it and when a worker took it
// (0: not measured), and the bytes it made.
inline void dstorage_done(u64 queued, u64 started, u64 bytes) noexcept {
  if (queued != 0) [[unlikely]] detail::dstorage_slow(queued, started, bytes);
}

// The interval's line, then a new interval. Nothing while off.
void report() noexcept;

}  // namespace larp::perf
