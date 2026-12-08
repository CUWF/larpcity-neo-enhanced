// XMA against the Rust decoder: the first 200 refdiff cases, recorded from
// crates/larp-formats. Each line is the exact text the Rust harness printed.
#include <cstdio>
#include <string>
#include <vector>

#include "check.h"
#include "larp/core/hash.h"
#include "larp/formats/xma.h"

using namespace larp;

namespace {
const char* kGolden[] = {
#include "formats_xma_golden.inc"
};
}  // namespace

TEST(xma_matches_rust_decoder) {
  u64 s = 0x0a0a;
  auto next = [&] { s += 0x9e3779b97f4a7c15ULL; return mix64(s); };
  usize i = 0;
  for (const char* want : kGolden) {
    const usize channels = 1 + static_cast<usize>(next() % 2);
    const usize len = static_cast<usize>(next() % 3000);
    std::vector<u8> data(len);
    for (auto& b : data) b = static_cast<u8>(next());
    usize bits = len == 0 ? 0 : static_cast<usize>(next()) % (len * 8 + 1);
    const usize start = len == 0 ? 0 : static_cast<usize>(next()) % (len * 8);
    auto fr = xma::read_frame(data, start);
    std::string frame = "-";
    if (fr) {
      frame = std::to_string(fr->start) + "/" + std::to_string(fr->bits) + "/" +
              (fr->next ? "Some(" + std::to_string(*fr->next) + ")" : std::string("None")) + "/" +
              std::to_string(fr->data.size());
      data = fr->data;
      bits = fr->bits;
    }
    xma::Decoder d(channels, 48000);
    std::vector<i16> out;
    auto r = d.decode(data, bits, out);
    d.flush(out);
    const auto h = to_hex(blake3_128(std::span<const u8>(reinterpret_cast<const u8*>(out.data()), out.size() * 2)));
    char line[256];
    std::snprintf(line, sizeof line, "%zu ch%zu %zu %zu frame=%s %s n=%zu %.32s", i, channels, len, bits, frame.c_str(),
                  r ? "ok" : "err", out.size(), h.data());
    if (std::string(line) != want) std::printf("  case %zu:\n    got  %s\n    want %s\n", i, line, want);
    CHECK(std::string(line) == want);
    ++i;
  }
  CHECK(i == 200);
}
