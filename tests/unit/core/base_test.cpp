#include "check.h"
#include "larp/core/base.h"

using namespace larp;

static Result<int> half(int v) {
  if (v % 2) return err(Errc::Malformed, 7);
  return v / 2;
}
static Result<int> quarter(int v) {
  LARP_TRY_LET(h, half(v));
  LARP_TRY_LET(q, half(h));
  return q;
}
static Result<void> both(int v) {
  LARP_TRY(half(v));
  return {};
}

TEST(base_result_propagates) {
  CHECK(quarter(8).value() == 2);
  auto e = quarter(6);
  REQUIRE(!e);
  CHECK(e.error().code == Errc::Malformed);
  CHECK(e.error().hr == 7);
  CHECK(both(4).has_value());
  CHECK(!both(3).has_value());
}

TEST(base_try_narrow) {
  CHECK(try_narrow<u8>(255).value() == 255);
  CHECK(!try_narrow<u8>(256));
  CHECK(!try_narrow<u32>(-1));
  CHECK(!try_narrow<i8>(200u));
  CHECK(try_narrow<i64>(u32{0xFFFFFFFF}).value() == 0xFFFFFFFFLL);
}

TEST(base_errc_text) {
  CHECK(errc_text(Errc::Truncated) == "input ends early");
  CHECK(errc_text(static_cast<Errc>(9999)) == "unknown error");
}

TEST(base_align) {
  CHECK(align_up(0, 16) == 0);
  CHECK(align_up(1, 16) == 16);
  CHECK(align_up(4096, 4096) == 4096);
  CHECK(is_pow2(64) && !is_pow2(0) && !is_pow2(96));
}
