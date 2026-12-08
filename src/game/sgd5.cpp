#include "larp/game/sgd5.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "larp/formats/deflate.h"

namespace larp::sgd5 {
namespace {

constexpr std::array<u8, 4> kMagic{'S', 'G', 'D', '5'};
constexpr std::array<u8, 4> kMarker{0xE7, 0xDC, 0x0D, 0x00};

[[nodiscard]] usize find(std::span<const u8> hay, usize from, std::span<const u8, 4> needle) {
  if (hay.size() < 4) return hay.size();
  const auto it = std::search(hay.begin() + static_cast<std::ptrdiff_t>(std::min(from, hay.size())),
                              hay.end(), needle.begin(), needle.end());
  return static_cast<usize>(it - hay.begin());
}

[[nodiscard]] u32 rd32(std::span<const u8> f, usize o) noexcept {
  u32 v;
  std::memcpy(&v, f.data() + o, 4);
  return v;
}

[[nodiscard]] bool graphic(u8 b) noexcept { return b >= 0x21 && b <= 0x7E; }

// The printable name that ends at `nul` and follows its length byte.
[[nodiscard]] std::optional<std::string_view> name_before(std::span<const u8> f, usize nul) {
  usize run = 0;
  for (usize k = nul; k-- > 0;) {
    if (!graphic(f[k])) {
      run = k + 1;
      break;
    }
  }
  // From 32 characters on, the length byte is printable too.
  for (usize l = run == 0 ? 0 : run - 1; l < nul; ++l) {
    if (static_cast<usize>(f[l]) == nul - l)
      return std::string_view(reinterpret_cast<const char*>(f.data() + l + 1), nul - l - 1);
  }
  return std::nullopt;
}

[[nodiscard]] std::optional<Record> record(std::span<const u8> f, usize at) {
  if (at < 4 || f.size() < 12 || at > f.size() - 12) return std::nullopt;
  const usize n = rd32(f, at - 4);
  const usize unpacked = rd32(f, at + 8);
  if (rd32(f, at + 4) != n || n < 12 || unpacked > kMaxUnpacked) return std::nullopt;
  if (at < 6) return std::nullopt;
  const usize nul = at - 6;
  if (n > f.size() - at) return std::nullopt;
  return Record{
      .offset = at,
      .name = f[nul] == 0 ? name_before(f, nul) : std::nullopt,
      .kind = f[at - 5],
      .packed = f.subspan(at + 12, n - 12),
      .unpacked_size = unpacked,
  };
}

}  // namespace

std::optional<std::vector<u8>> Record::unpack() const {
  return deflate::inflate_exact(packed, unpacked_size);
}

bool is_sgd5(std::span<const u8> file) noexcept { return find(file, 0, kMagic) < file.size(); }

std::vector<Record> records(std::span<const u8> file) {
  std::vector<Record> out;
  for (usize at = find(file, 0, kMarker); at < file.size(); at = find(file, at + 4, kMarker)) {
    if (auto r = record(file, at)) out.push_back(*r);
  }
  return out;
}

}  // namespace larp::sgd5
