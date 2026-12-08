#include <memory>
#include <thread>

#include "check.h"
#include "larp/core/containers/spsc_ring.h"

using namespace larp;

TEST(spsc_ring_single_thread) {
  SpscRing<int> r(5);
  CHECK(r.capacity() == 8);
  CHECK(!r.pop().has_value());
  for (int i = 0; i < 8; ++i) CHECK(r.push(i));
  CHECK(!r.push(99));  // full
  for (int i = 0; i < 8; ++i) CHECK(r.pop().value() == i);
  CHECK(!r.pop().has_value());
}

TEST(spsc_ring_two_threads_in_order) {
  SpscRing<u64> r(256);
  constexpr u64 kCount = 2'000'000;
  std::thread prod([&] {
    for (u64 i = 0; i < kCount;)
      if (r.push(i)) ++i;
  });
  u64 expect = 0, sum = 0;
  bool ordered = true;
  while (expect < kCount) {
    if (auto v = r.pop()) {
      ordered &= *v == expect;
      sum += *v;
      ++expect;
    }
  }
  prod.join();
  CHECK(ordered);
  CHECK(sum == kCount * (kCount - 1) / 2);
}

TEST(spsc_ring_destroys_leftovers) {
  auto tracker = std::make_shared<int>(0);
  {
    SpscRing<std::shared_ptr<int>> r(4);
    r.push(tracker);
    r.push(tracker);
    CHECK(tracker.use_count() == 3);
  }
  CHECK(tracker.use_count() == 1);
}
