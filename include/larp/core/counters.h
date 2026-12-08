// Always-on counters, gauges and per-site timers (design 8.1).
//
// Counters and timers live in a cache-line-aligned block per thread, so the
// hot path is a plain add with no contention: `LARP_COUNT(draws, 1)`, and
// `LARP_TIMED(present)` (two tick reads, then count/sum/max and one of 32
// log2 buckets). The reporter sums all blocks: `snapshot()`. Blocks are
// never freed; a thread that exits hands its block to the next new thread,
// so totals stay monotonic. Gauges (pool accounts) are process-wide atomics.
//
// Ids come from the X-macro lists `sites.inc` and `counters.inc` and are
// stable across builds, which is what lets the A/B harness compare runs.
#pragma once

#include <array>
#include <atomic>
#include <string>
#include <string_view>

#include "larp/core/base.h"
#include "larp/core/platform.h"

namespace larp::counters {

enum class Site : u16 {
#define LARP_SITE(id, label) id,
#include "larp/core/sites.inc"
#undef LARP_SITE
};
enum class Counter : u16 {
#define LARP_COUNTER(id, label) id,
#include "larp/core/counters.inc"
#undef LARP_COUNTER
};
enum class Gauge : u16 {
#define LARP_GAUGE(id, label) id,
#include "larp/core/counters.inc"
#undef LARP_GAUGE
};

inline constexpr usize kSites = 0
#define LARP_SITE(id, label) +1
#include "larp/core/sites.inc"
#undef LARP_SITE
    ;
inline constexpr usize kCounters = 0
#define LARP_COUNTER(id, label) +1
#include "larp/core/counters.inc"
#undef LARP_COUNTER
    ;
inline constexpr usize kGauges = 0
#define LARP_GAUGE(id, label) +1
#include "larp/core/counters.inc"
#undef LARP_GAUGE
    ;
inline constexpr usize kBuckets = 32;  // bucket b: durations in [2^(b-1), 2^b) ticks

[[nodiscard]] std::string_view name(Site s) noexcept;
[[nodiscard]] std::string_view name(Counter c) noexcept;
[[nodiscard]] std::string_view name(Gauge g) noexcept;

struct Timer {
  u64 count = 0;
  u64 sum = 0;  // ticks
  u64 max = 0;  // ticks
  std::array<u64, kBuckets> buckets{};
};

// One thread's block. Only its owner writes; the reporter reads with relaxed
// atomic loads (atomic_ref), which on x86-64 are plain moves.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)  // padded to the cache line on purpose
#endif
struct alignas(64) Block {
  std::array<u64, kCounters> counts{};
  std::array<Timer, kSites> timers{};
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

// The calling thread's block (registered on first use).
[[nodiscard]] Block& local() noexcept;

namespace detail {
inline void add(u64& slot, u64 n) noexcept {
  std::atomic_ref<u64> r(slot);
  r.store(r.load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
}
inline void raise(u64& slot, u64 v) noexcept {
  std::atomic_ref<u64> r(slot);
  if (v > r.load(std::memory_order_relaxed)) r.store(v, std::memory_order_relaxed);
}
extern std::array<std::atomic<i64>, kGauges> g_gauges;
}  // namespace detail

inline void count(Counter c, u64 n = 1) noexcept {
  detail::add(local().counts[static_cast<usize>(c)], n);
}

[[nodiscard]] constexpr usize bucket_of(u64 ticks) noexcept {
  usize b = 0;
  while (ticks != 0 && b < kBuckets - 1) {
    ticks >>= 1;
    ++b;
  }
  return b;
}

inline void record(Site s, u64 ticks) noexcept {
  Timer& t = local().timers[static_cast<usize>(s)];
  detail::add(t.count, 1);
  detail::add(t.sum, ticks);
  detail::raise(t.max, ticks);
  detail::add(t.buckets[bucket_of(ticks)], 1);
}

inline void gauge_set(Gauge g, i64 v) noexcept {
  detail::g_gauges[static_cast<usize>(g)].store(v, std::memory_order_relaxed);
}
inline void gauge_add(Gauge g, i64 d) noexcept {
  detail::g_gauges[static_cast<usize>(g)].fetch_add(d, std::memory_order_relaxed);
}
[[nodiscard]] inline i64 gauge(Gauge g) noexcept {
  return detail::g_gauges[static_cast<usize>(g)].load(std::memory_order_relaxed);
}

class ScopedTimer {
 public:
  explicit ScopedTimer(Site s) noexcept : site_(s), start_(thread::ticks()) {}
  ~ScopedTimer() { record(site_, thread::ticks() - start_); }
  ScopedTimer(const ScopedTimer&) = delete;
  ScopedTimer& operator=(const ScopedTimer&) = delete;

 private:
  Site site_;
  u64 start_;
};

// Sum of every thread's block, plus the gauges.
struct Snapshot {
  std::array<u64, kCounters> counts{};
  std::array<Timer, kSites> timers{};
  std::array<i64, kGauges> gauges{};
};
[[nodiscard]] Snapshot snapshot() noexcept;
// What happened between two snapshots (gauges and max are taken from `now`).
[[nodiscard]] Snapshot since(const Snapshot& now, const Snapshot& before) noexcept;

struct Stats {
  u64 count;
  double mean_ns, p50_ns, p99_ns, max_ns;
};
// Percentiles are bucket upper bounds, capped at the max.
[[nodiscard]] Stats stats(const Timer& t) noexcept;

// {"sites":{"present":{"count":..,"mean_ns":..,"p50_ns":..,"p99_ns":..,"max_ns":..},..},
//  "counters":{..},"gauges":{..}}; zero sites and counters are left out.
[[nodiscard]] std::string to_json(const Snapshot& s);

}  // namespace larp::counters

#define LARP_COUNT(id, n) ::larp::counters::count(::larp::counters::Counter::id, (n))
#define LARP_TIMED_CAT2(a, b) a##b
#define LARP_TIMED_CAT(a, b) LARP_TIMED_CAT2(a, b)
#define LARP_TIMED(id) \
  ::larp::counters::ScopedTimer LARP_TIMED_CAT(larp_timed_, __LINE__)(::larp::counters::Site::id)
