// Minimal test harness: TEST(name) registers; CHECK records failures and
// continues; REQUIRE stops the test. No exceptions (the project builds /GR-
// and treats errors as values).
#pragma once
#include <cstdio>
#include <vector>

namespace check {
struct Case { const char* name; void (*fn)(); };
std::vector<Case>& cases();
extern int failures;
extern bool stop;
struct Reg { Reg(const char* n, void (*f)()) { cases().push_back({n, f}); } };
}  // namespace check

#define CHECK_CAT_(a, b) a##b
#define CHECK_CAT(a, b) CHECK_CAT_(a, b)
#define TEST(name)                                           \
  static void name();                                        \
  static ::check::Reg CHECK_CAT(reg_, name)(#name, &name);   \
  static void name()
#define CHECK(c)                                                                  \
  do {                                                                            \
    if (!(c)) {                                                                   \
      std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                  \
      ++::check::failures;                                                        \
    }                                                                             \
  } while (0)
#define REQUIRE(c)          \
  do {                      \
    if (!(c)) {             \
      CHECK(c);             \
      return;               \
    }                       \
  } while (0)
