#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>
#include "check.h"

namespace check {
std::vector<Case>& cases() { static std::vector<Case> c; return c; }
int failures = 0;
bool stop = false;
}  // namespace check

// larp_unit [filter] [--exact] [--reverse] [--shuffle=<seed>] [--list]
//   filter           only the tests whose name contains it (--exact: is it)
//   --reverse        the tests in the reverse of their registered order
//   --shuffle=<seed> in an order made from the seed
//   --list           the names in registered order, nothing run
// The last three are for finding tests that depend on the tests run before them: every test has to pass alone
// and in any order.
int main(int argc, char** argv) {
  const char* filter = nullptr;
  bool exact = false, reverse = false, list = false, shuffle = false;
  unsigned long long seed = 0;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--exact")) exact = true;
    else if (!std::strcmp(argv[i], "--reverse")) reverse = true;
    else if (!std::strcmp(argv[i], "--list")) list = true;
    else if (!std::strncmp(argv[i], "--shuffle=", 10)) shuffle = true, seed = std::strtoull(argv[i] + 10, nullptr, 10);
    else filter = argv[i];
  }
  std::vector<check::Case> order = check::cases();
  if (reverse) std::reverse(order.begin(), order.end());
  if (shuffle) {
    // splitmix64 and a Fisher-Yates pass: the same order for a seed on every machine.
    const auto next = [&seed] {
      unsigned long long z = (seed += 0x9e3779b97f4a7c15ull);
      z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
      z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
      return z ^ (z >> 31);
    };
    for (size_t i = order.size(); i > 1; --i) std::swap(order[i - 1], order[next() % i]);
  }
  if (list) {
    for (const auto& c : order) std::puts(c.name);
    return 0;
  }
  int run = 0, failed_cases = 0;
  for (const auto& c : order) {
    if (filter && (exact ? std::strcmp(c.name, filter) != 0 : !std::strstr(c.name, filter))) continue;
    const int before = check::failures;
    c.fn();
    ++run;
    const bool ok = check::failures == before;
    if (!ok) ++failed_cases;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", c.name);
  }
  std::printf("\n%d tests, %d failed\n", run, failed_cases);
  return failed_cases ? 1 : 0;
}
