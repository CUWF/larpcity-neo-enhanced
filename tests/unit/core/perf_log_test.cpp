#include "check.h"
#include "larp/core/perf_log.h"

using namespace larp;
using namespace larp::perf::detail;

static_assert(bucket_of(0) == 0 && bucket_of(7) == 7 && bucket_of(8) == 8 && bucket_of(15) == 15 && bucket_of(16) == 16);
static_assert(bucket_top(8) == 8 && bucket_top(16) == 17 && bucket_top(17) == 19);
static_assert(bucket_of(~u64{0}) < kBuckets);

TEST(perf_log_buckets_hold_their_values_within_an_eighth) {
  u64 x = 1;
  for (int i = 0; i < 4000; ++i) {
    x = x * 6364136223846793005ULL + 1442695040888963407ULL;
    const u64 ns = x >> (x % 60);
    const usize b = bucket_of(ns);
    REQUIRE(b < kBuckets);
    CHECK(bucket_top(b) >= ns);
    CHECK(bucket_top(b) - ns <= ns / 8);
    if (b > 0) CHECK(bucket_top(b - 1) < ns);
  }
}

TEST(perf_log_is_off_without_the_switch) {
  // Nothing set LARP_PERF_LOG for the tests: the hooks read no clock and the report writes nothing.
  CHECK(!perf::on());
  CHECK(perf::stamp() == 0);
  perf::frame();
  perf::dstorage_done(0, 0, 123);
  perf::report();
}
