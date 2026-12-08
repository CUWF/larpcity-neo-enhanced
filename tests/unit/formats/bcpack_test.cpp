// BCPack against the Rust decoder: the first 300 cases of the refdiff
// generator, results recorded from crates/larp-formats (see design/PROGRESS.md).
#include <vector>

#include "check.h"
#include "larp/core/hash.h"
#include "larp/formats/bcpack.h"

using namespace larp;

namespace {
struct Golden { u64 index; bool ok; const char* hash; };
constexpr Golden kGolden[] = {
#include "formats_bcpack_golden.inc"
};
}  // namespace

TEST(bcpack_matches_rust_decoder) {
  auto t = bcpack::builtin();
  REQUIRE(t.has_value());
  const u8 formats[] = {1, 3, 4, 5, 6, 7};
  u64 s = 0x1181;
  auto next = [&] { s += 0x9e3779b97f4a7c15ULL; return mix64(s); };
  usize checked = 0;
  for (const Golden& g : kGolden) {
    const u8 bc = formats[next() % 6];
    const usize block = (bc == 1 || bc == 4) ? 8 : 16;
    const usize blocks = 1 + static_cast<usize>(next() % 96);
    const usize len = static_cast<usize>(next() % 6000);
    const bool small = next() % 4 == 0;
    std::vector<u8> src(len);
    for (auto& b : src) { const u8 v = static_cast<u8>(next()); b = small ? static_cast<u8>(v & 0x0F) : v; }
    std::vector<u8> dst(blocks * block, 0);
    auto r = bcpack::decode(bc, src, dst, **t);
    CHECK(r.has_value() == g.ok);
    if (r && g.ok) CHECK(hex_view(to_hex(blake3_128(dst))) == g.hash);
    ++checked;
  }
  CHECK(checked == 300);
}

TEST(bcpack_rejects_bad_tables_and_format) {
  std::vector<u8> wrong(100);
  CHECK(!bcpack::parse(wrong).has_value());
  auto t = bcpack::builtin();
  REQUIRE(t.has_value());
  std::vector<u8> src(64, 0), dst(16, 0);
  CHECK(!bcpack::decode(2, src, dst, **t).has_value());  // BC2 is not supported
}
