#include <cstring>
#include "check.h"

namespace check {
std::vector<Case>& cases() { static std::vector<Case> c; return c; }
int failures = 0;
bool stop = false;
}  // namespace check

int main(int argc, char** argv) {
  const char* filter = argc > 1 ? argv[1] : nullptr;
  int run = 0, failed_cases = 0;
  for (const auto& c : check::cases()) {
    if (filter && !std::strstr(c.name, filter)) continue;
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
