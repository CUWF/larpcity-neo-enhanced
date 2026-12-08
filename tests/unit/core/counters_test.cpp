#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "larp/core/counters.h"
#include "larp/core/prof.h"

using namespace larp;
using namespace larp::counters;

TEST(counters_sum_across_threads_and_survive_exit) {
  const Snapshot before = snapshot();
  std::vector<std::thread> ts;
  for (int t = 0; t < 8; ++t)
    ts.emplace_back([] {
      for (int i = 0; i < 10000; ++i) LARP_COUNT(draws, 1);
      LARP_COUNT(pages_copied, 5);
    });
  for (auto& t : ts) t.join();
  // The threads have exited; their blocks (now free for reuse) still count.
  const Snapshot d = since(snapshot(), before);
  CHECK(d.counts[static_cast<usize>(Counter::draws)] == 80000);
  CHECK(d.counts[static_cast<usize>(Counter::pages_copied)] == 40);
  // A new thread reuses a block and keeps adding to the same totals.
  std::thread([] { LARP_COUNT(draws, 7); }).join();
  CHECK(since(snapshot(), before).counts[static_cast<usize>(Counter::draws)] == 80007);
}

TEST(counters_timers_buckets_and_percentiles) {
  CHECK(bucket_of(0) == 0);
  CHECK(bucket_of(1) == 1);
  CHECK(bucket_of(2) == 2);
  CHECK(bucket_of(3) == 2);
  CHECK(bucket_of(1024) == 11);
  CHECK(bucket_of(~u64{0}) == kBuckets - 1);
  Timer t;
  for (u64 v : {10u, 10u, 10u, 10u, 10u, 10u, 10u, 10u, 10u, 5000u}) {
    ++t.count;
    t.sum += v;
    t.max = std::max(t.max, v);
    ++t.buckets[bucket_of(v)];
  }
  const Stats s = stats(t);
  CHECK(s.count == 10);
  CHECK(s.p50_ns <= s.p99_ns);
  CHECK(s.p99_ns <= s.max_ns);
  CHECK(s.p50_ns < thread::ticks_to_ns(16));  // bucket of 10 ends at 15 ticks
  CHECK(s.p99_ns == s.max_ns);                // the one slow sample
  const Snapshot before = snapshot();
  {
    LARP_TIMED(present);
    LARP_ZONE("compiles to nothing");
  }
  const Snapshot d = since(snapshot(), before);
  CHECK(d.timers[static_cast<usize>(Site::present)].count == 1);
}

TEST(counters_names_gauges_json) {
  CHECK(name(Site::present) == "present");
  CHECK(name(Counter::draws) == "replay.draws");
  gauge_set(Gauge::os_budget, 100);
  gauge_add(Gauge::os_budget, -30);
  CHECK(gauge(Gauge::os_budget) == 70);
  LARP_COUNT(compiles, 3);
  const std::string j = to_json(snapshot());
  CHECK(j.find("\"pso.compiles\":") != std::string::npos);
  CHECK(j.find("\"governor.os_budget\":70") != std::string::npos);
  CHECK(j.front() == '{' && j.back() == '}');
}
