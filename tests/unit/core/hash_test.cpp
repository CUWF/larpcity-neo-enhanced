#include <algorithm>
#include <string>
#include <vector>

#include "check.h"
#include "larp/core/hash.h"

using namespace larp;

namespace {
struct Vec { usize n; const char* hex; };
constexpr Vec kVectors[] = {
#include "core/blake3_vectors.inc"
};
std::vector<u8> input(usize n) {
  std::vector<u8> v(n);
  for (usize i = 0; i < n; ++i) v[i] = static_cast<u8>(i % 251);
  return v;
}
std::string hex(std::span<const u8> b) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (u8 x : b) { s += d[x >> 4]; s += d[x & 15]; }
  return s;
}
}  // namespace

TEST(blake3_official_crate_vectors) {
  for (const Vec& v : kVectors) {
    const auto in = input(v.n);
    std::vector<u8> out(131);
    Blake3().update(in).finish(out);
    if (hex(out) != v.hex) std::printf("  blake3 mismatch at n=%zu\n", v.n);
    CHECK(hex(out) == v.hex);
    // 32-byte form is the XOF prefix.
    CHECK(hex(blake3_256(in)) == std::string(v.hex, 64));
  }
}

TEST(blake3_streaming_equals_oneshot) {
  const auto in = input(10000);
  const auto ref = blake3_256(in);
  for (usize step : {1, 7, 63, 64, 65, 1023, 1024, 1025, 4096}) {
    Blake3 h;
    for (usize at = 0; at < in.size(); at += step)
      h.update(std::span<const u8>(in).subspan(at, std::min(step, in.size() - at)));
    CHECK(h.finish256() == ref);
  }
}

// The runs of whole chunks hashed several at a time give what a chunk at a time gives: 64-byte updates never
// take the wide path, the other steps enter it at every alignment of the chunk count.
TEST(blake3_wide_runs_equal_block_at_a_time) {
  for (usize n : {2049u, 5000u, 8192u, 8193u, 16384u, 16385u, 70001u, 131072u}) {
    const auto in = input(n);
    Blake3 narrow;
    for (usize at = 0; at < in.size(); at += 64)
      narrow.update(std::span<const u8>(in).subspan(at, std::min<usize>(64, in.size() - at)));
    const auto ref = narrow.finish256();
    CHECK(blake3_256(in) == ref);
    for (usize step : {1025u, 3000u, 8192u, 9000u, 20000u}) {
      Blake3 h;
      for (usize at = 0; at < in.size(); at += step)
        h.update(std::span<const u8>(in).subspan(at, std::min(step, in.size() - at)));
      CHECK(h.finish256() == ref);
    }
  }
}

TEST(blake3_str_is_field_separated) {
  CHECK(Blake3().str("ab").str("c").finish128() != Blake3().str("a").str("bc").finish128());
}

TEST(key_hex_roundtrip) {
  const Key128 k = blake3_128(input(77));
  const auto h = to_hex(k);
  const auto back = key_from_hex(hex_view(h));
  REQUIRE(back.has_value());
  CHECK(*back == k);
  CHECK(!key_from_hex("xyz"));
  CHECK(!key_from_hex(std::string(32, 'g')));
}

TEST(fast64_distributes) {
  const auto in = input(64);
  CHECK(fast64(in) == fast64(in));
  CHECK(fast64(in, 1) != fast64(in, 2));
  // Every length 0..64 gives a distinct value for this input.
  std::vector<u64> seen;
  for (usize n = 0; n <= 64; ++n) seen.push_back(fast64(std::span<const u8>(in).first(n)));
  std::sort(seen.begin(), seen.end());
  CHECK(std::adjacent_find(seen.begin(), seen.end()) == seen.end());
}
