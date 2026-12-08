#include <random>
#include <set>
#include <vector>

#include "check.h"
#include "larp/core/containers/hier_bitset.h"

using namespace larp;

TEST(hier_bitset_matches_std_set) {
  for (usize size : {1u, 63u, 64u, 65u, 4096u, 262144u, 300001u}) {
    HierBitset b(size);
    std::set<usize> ref;
    std::mt19937_64 rng(size);
    CHECK(!b.any() && b.next(0) == size);
    for (int op = 0; op < 20000; ++op) {
      const usize i = rng() % size;
      if (rng() % 3) {
        CHECK(b.set(i) == ref.insert(i).second);
      } else {
        CHECK(b.clear(i) == (ref.erase(i) == 1));
      }
    }
    CHECK(b.count() == ref.size());
    CHECK(b.any() == !ref.empty());
    std::vector<usize> got;
    b.for_each([&](usize i) { got.push_back(i); });
    CHECK(got == std::vector<usize>(ref.begin(), ref.end()));
    // next() from arbitrary points agrees with lower_bound.
    for (int q = 0; q < 2000; ++q) {
      const usize from = rng() % (size + 2);
      auto it = ref.lower_bound(from);
      CHECK(b.next(from) == (it == ref.end() ? size : *it));
    }
  }
}

TEST(hier_bitset_sparse_scan_and_drain) {
  HierBitset b(usize{1} << 24);  // 64 GiB of 4 KiB pages
  b.set(5);
  b.set(usize{1} << 20);
  b.set((usize{1} << 24) - 1);
  b.set_range(1000, 3);
  std::vector<usize> got;
  b.drain([&](usize i) { got.push_back(i); });
  CHECK((got == std::vector<usize>{5, 1000, 1001, 1002, usize{1} << 20, (usize{1} << 24) - 1}));
  CHECK(!b.any() && b.count() == 0 && b.next(0) == b.size());
  // Clearing the last bit of a word clears the summaries: a later scan skips it.
  b.set(64 * 64 * 64 + 1);
  b.clear(64 * 64 * 64 + 1);
  CHECK(!b.any());
}
