#include "larp/core/counters.h"

#include <cmath>
#include <format>
#include <mutex>
#include <vector>

namespace larp::counters {
namespace detail {
std::array<std::atomic<i64>, kGauges> g_gauges{};
}  // namespace detail

namespace {

constexpr std::array<std::string_view, kSites> kSiteNames{
#define LARP_SITE(id, label) label,
#include "larp/core/sites.inc"
#undef LARP_SITE
};
constexpr std::array<std::string_view, kCounters> kCounterNames{
#define LARP_COUNTER(id, label) label,
#include "larp/core/counters.inc"
#undef LARP_COUNTER
};
constexpr std::array<std::string_view, kGauges> kGaugeNames{
#define LARP_GAUGE(id, label) label,
#include "larp/core/counters.inc"
#undef LARP_GAUGE
};

// Every block ever handed out, and those whose thread has exited.
struct Registry {
  std::mutex mu;
  std::vector<Block*> all;
  std::vector<Block*> free;
};
Registry& registry() {
  static Registry* r = new Registry;  // never destroyed: threads may outlive statics
  return *r;
}

struct Holder {
  Block* block = nullptr;
  ~Holder() {
    if (block == nullptr) return;
    Registry& r = registry();
    std::lock_guard lock(r.mu);
    r.free.push_back(block);
  }
};
thread_local Holder t_holder;

[[nodiscard]] u64 load(const u64& v) noexcept {
  // atomic_ref<const T> is C++26; the object is never const itself.
  return std::atomic_ref<u64>(const_cast<u64&>(v)).load(std::memory_order_relaxed);
}

}  // namespace

std::string_view name(Site s) noexcept { return kSiteNames[static_cast<usize>(s)]; }
std::string_view name(Counter c) noexcept { return kCounterNames[static_cast<usize>(c)]; }
std::string_view name(Gauge g) noexcept { return kGaugeNames[static_cast<usize>(g)]; }

Block& local() noexcept {
  if (t_holder.block != nullptr) return *t_holder.block;
  Registry& r = registry();
  std::lock_guard lock(r.mu);
  if (!r.free.empty()) {
    t_holder.block = r.free.back();
    r.free.pop_back();
  } else {
    t_holder.block = new Block;
    r.all.push_back(t_holder.block);
  }
  return *t_holder.block;
}

Snapshot snapshot() noexcept {
  Snapshot s;
  Registry& r = registry();
  std::lock_guard lock(r.mu);
  for (const Block* b : r.all) {
    for (usize i = 0; i < kCounters; ++i) s.counts[i] += load(b->counts[i]);
    for (usize i = 0; i < kSites; ++i) {
      const Timer& t = b->timers[i];
      Timer& o = s.timers[i];
      o.count += load(t.count);
      o.sum += load(t.sum);
      o.max = std::max(o.max, load(t.max));
      for (usize k = 0; k < kBuckets; ++k) o.buckets[k] += load(t.buckets[k]);
    }
  }
  for (usize i = 0; i < kGauges; ++i) s.gauges[i] = detail::g_gauges[i].load(std::memory_order_relaxed);
  return s;
}

Snapshot since(const Snapshot& now, const Snapshot& before) noexcept {
  Snapshot d = now;
  for (usize i = 0; i < kCounters; ++i) d.counts[i] -= before.counts[i];
  for (usize i = 0; i < kSites; ++i) {
    d.timers[i].count -= before.timers[i].count;
    d.timers[i].sum -= before.timers[i].sum;
    for (usize k = 0; k < kBuckets; ++k) d.timers[i].buckets[k] -= before.timers[i].buckets[k];
  }
  return d;
}

Stats stats(const Timer& t) noexcept {
  Stats s{t.count, 0, 0, 0, thread::ticks_to_ns(t.max)};
  if (t.count == 0) return s;
  s.mean_ns = thread::ticks_to_ns(t.sum) / static_cast<double>(t.count);
  auto pct = [&](double p) {
    const u64 want = static_cast<u64>(std::ceil(p * static_cast<double>(t.count)));
    u64 seen = 0;
    for (usize b = 0; b < kBuckets; ++b) {
      seen += t.buckets[b];
      if (seen >= want) {
        const u64 upper = b == 0 ? 0 : (u64{1} << b) - 1;
        return std::min(thread::ticks_to_ns(upper), s.max_ns);
      }
    }
    return s.max_ns;
  };
  s.p50_ns = pct(0.50);
  s.p99_ns = pct(0.99);
  return s;
}

std::string to_json(const Snapshot& s) {
  std::string out = "{\"sites\":{";
  bool first = true;
  for (usize i = 0; i < kSites; ++i) {
    if (s.timers[i].count == 0) continue;
    const Stats st = stats(s.timers[i]);
    out += std::format("{}\"{}\":{{\"count\":{},\"mean_ns\":{:.0f},\"p50_ns\":{:.0f},\"p99_ns\":{:.0f},\"max_ns\":{:.0f}}}",
                       first ? "" : ",", kSiteNames[i], st.count, st.mean_ns, st.p50_ns, st.p99_ns,
                       st.max_ns);
    first = false;
  }
  out += "},\"counters\":{";
  first = true;
  for (usize i = 0; i < kCounters; ++i) {
    if (s.counts[i] == 0) continue;
    out += std::format("{}\"{}\":{}", first ? "" : ",", kCounterNames[i], s.counts[i]);
    first = false;
  }
  out += "},\"gauges\":{";
  for (usize i = 0; i < kGauges; ++i)
    out += std::format("{}\"{}\":{}", i == 0 ? "" : ",", kGaugeNames[i], s.gauges[i]);
  out += "}}";
  return out;
}

}  // namespace larp::counters
