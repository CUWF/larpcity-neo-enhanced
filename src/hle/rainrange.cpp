// Port of larp-hle rainrange.rs.
#include "larp/hle/rainrange.h"

#include <atomic>
#include <cstring>

#if defined(LARP_DIAGNOSTICS)
#include "larp/core/log.h"
#include "larp/hle/gpu_hooks.h"
#endif

namespace larp::hle::rainrange {

namespace {

using game::hooks::RainHeightRange;

std::atomic<const RainHeightRange*> g_table{nullptr};

// The top and the bottom as the phase had them at its last prepare (the
// floats' bits), laid out as the phase has them: the title's two loads read
// them here.
std::atomic<u32> g_range[2] = {};
static_assert(sizeof(std::atomic<u32>) == sizeof(u32));
static_assert(sizeof(g_range) == 2 * sizeof(u32));

#if defined(LARP_DIAGNOSTICS)
// Diagnostics: how often the copy differed from the phase's own range at the
// build's reads, which is how often the title would have read a range that
// was not its depth's.

// The phase object, from its prepare.
std::atomic<uptr> g_phase{0};
// The build's reads (two a frame), and those at which the phase's own range
// was not the copy's.
std::atomic<u64> g_reads{0};
std::atomic<u64> g_moved{0};

void count_read(usize range_at) noexcept {
  g_reads.fetch_add(1, std::memory_order_relaxed);
  const uptr phase = g_phase.load(std::memory_order_relaxed);
  if (phase == 0) return;
  // Two floats of the phase object, which lives as long as the title's
  // render phases; the tick may be writing them, and either value is a range
  // it had.
  u32 live[2];
  std::memcpy(live, reinterpret_cast<const volatile u8*>(phase + range_at), sizeof live);
  const u32 copy[2] = {g_range[0].load(std::memory_order_relaxed), g_range[1].load(std::memory_order_relaxed)};
  const bool moved = live[0] != copy[0] || live[1] != copy[1];
  g_moved.fetch_add(moved ? 1 : 0, std::memory_order_relaxed);
}

// The report's line, once the build has run.
void report() noexcept {
  const u64 reads = g_reads.exchange(0, std::memory_order_relaxed);
  const u64 moved = g_moved.exchange(0, std::memory_order_relaxed);
  if (reads == 0) return;
  LARP_LOG(Debug, "rainrange",
           "rain height range since the last report: read `reads` times by the height map's build from the copy "
           "taken at the phase's prepare, `moved` of them after the phase's own range had moved on",
           log_arg("reads", reads), log_arg("moved", moved));
}
#endif

}  // namespace

void hooked(const RainHeightRange& table) noexcept {
  const RainHeightRange* expected = nullptr;
  if (g_table.compare_exchange_strong(expected, &table)) {
#if defined(LARP_DIAGNOSTICS)
    on_report(&report);
#endif
  }
}

void prepared(uptr phase) noexcept {
  const RainHeightRange* const table = g_table.load(std::memory_order_acquire);
  if (table == nullptr) return;
  // Two floats of the phase object (the caller); read as bits.
  u32 pair[2];
  std::memcpy(pair, reinterpret_cast<const void*>(phase + table->range_at), sizeof pair);
  g_range[0].store(pair[0], std::memory_order_relaxed);
  g_range[1].store(pair[1], std::memory_order_relaxed);
#if defined(LARP_DIAGNOSTICS)
  g_phase.store(phase, std::memory_order_relaxed);
#endif
}

uptr read() noexcept {
  const RainHeightRange* const table = g_table.load(std::memory_order_acquire);
  const usize range_at = table != nullptr ? table->range_at : 0;
#if defined(LARP_DIAGNOSTICS)
  count_read(range_at);
#endif
  return reinterpret_cast<uptr>(&g_range[0]) - range_at;
}

}  // namespace larp::hle::rainrange
