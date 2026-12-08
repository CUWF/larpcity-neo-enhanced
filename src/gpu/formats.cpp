#include "larp/gpu/formats.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <mutex>

#include "larp/core/log.h"

namespace larp::gpu::formats {
namespace {

constexpr std::array<std::pair<u32, u32>, 3> kStandIns = {{{86, 28}, {115, 28}, {67, 10}}};

std::atomic<bool (*)(u32)> g_refuses{nullptr};
std::once_flag g_asked;
bool g_refused[3] = {};

}  // namespace

std::optional<std::pair<u64, u64>> element(u32 f) noexcept {
  using P = std::pair<u64, u64>;
  if (f >= 1 && f <= 4) return P{16, 1};
  if (f >= 5 && f <= 8) return P{12, 1};
  if (f >= 9 && f <= 22) return P{8, 1};
  if ((f >= 23 && f <= 47) || f == 67 || (f >= 87 && f <= 93) || f == 116 || f == 117 || f == 189 || f == 191)
    return P{4, 1};
  if (f >= 118 && f <= 120) return P{3, 1};
  if ((f >= 48 && f <= 59) || f == 68 || f == 69 || f == 85 || f == 86 || f == 115) return P{2, 1};
  if ((f >= 60 && f <= 65) || f == 190) return P{1, 1};
  if ((f >= 70 && f <= 72) || (f >= 79 && f <= 81)) return P{8, 4};
  if ((f >= 73 && f <= 78) || (f >= 82 && f <= 84) || (f >= 94 && f <= 99)) return P{16, 4};
  return std::nullopt;
}

u32 pc_format(u32 f) noexcept {
  switch (f) {
    case 118: return 45;
    case 119: return 46;
    case 120: return 47;
    default: return f;
  }
}

u32 family(u32 f) noexcept {
  static constexpr std::pair<u32, u32> kFamilies[22] = {
      {1, 4},   {5, 8},   {9, 14},  {15, 18}, {19, 22}, {23, 25}, {27, 32}, {33, 38},
      {39, 43}, {44, 47}, {48, 52}, {53, 59}, {60, 65}, {70, 72}, {73, 75}, {76, 78},
      {79, 81}, {82, 84}, {90, 91}, {92, 93}, {94, 96}, {97, 99},
  };
  if (f == 87) return 90;
  if (f == 88) return 92;
  for (const auto& [first, last] : kFamilies)
    if (f >= first && f <= last) return first;
  return f;
}

void set_refuses(bool (*refuses)(u32)) noexcept { g_refuses.store(refuses, std::memory_order_release); }

u32 target_format(u32 f) noexcept {
  const auto it = std::ranges::find_if(kStandIns, [&](const auto& p) { return p.first == f; });
  if (it == kStandIns.end()) return f;
  std::call_once(g_asked, [] {
    const auto refuses = g_refuses.load(std::memory_order_acquire);
    for (usize i = 0; i < kStandIns.size(); ++i) {
      g_refused[i] = refuses != nullptr && refuses(kStandIns[i].first);
      if (g_refused[i])
        LARP_LOG(Debug, "gpu",
                 "formats: the host does not render to this one: another stands in (28: 8-bit RGBA, 10: 16-bit float "
                 "RGBA)",
                 log_arg("format", kStandIns[i].first), log_arg("stand_in", kStandIns[i].second));
    }
  });
  const usize i = static_cast<usize>(it - kStandIns.begin());
  return g_refused[i] ? kStandIns[i].second : f;
}

u32 mip_count(const ResourceDesc& d) noexcept {
  if (d.mip_levels != 0) return d.mip_levels;
  const u64 depth = d.dimension == kTexture3d ? u64{d.depth_or_array_size} : 1;
  const u64 m = std::max({d.width, u64{d.height}, depth, u64{1}});
  return 64 - static_cast<u32>(std::countl_zero(m));
}

}  // namespace larp::gpu::formats
