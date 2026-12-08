#include <windows.h>

#include <algorithm>
#include <cstring>

#include "larp/loader/relocate.h"
#include "larp/loader/tls.h"

namespace larp::relocate {

std::expected<std::vector<uptr>, MoveError> move_data(uptr base, std::span<const Moved> moved) {
  auto found = search(base, moved);
  if (!found) return std::unexpected(found.error());
  if (moved.empty()) return std::vector<uptr>{};

  // The block: each range's bytes, zeroes behind them, each range keeping its
  // address modulo 64.
  auto span_of = [](const Moved& m) {
    const usize n = (m.rva & 63u) + std::max(m.room, m.len);
    return (n + 63) / 64 * 64;
  };
  usize total = 0;
  for (const auto& m : moved) total += span_of(m);
  auto block = tls::near_block(base + found->lowest, found->highest - found->lowest, total);
  if (!block) return std::unexpected(MoveError{MoveErrc::NoRoom, 0, static_cast<u32>(total)});
  std::vector<uptr> homes;
  homes.reserve(moved.size());
  uptr next = reinterpret_cast<uptr>(*block);
  for (const auto& m : moved) {
    homes.push_back(next + (m.rva & 63u));
    next += span_of(m);
  }
  std::vector<std::pair<u32, i32>> aimed;
  aimed.reserve(found->sites.size());
  for (const auto& s : found->sites) {
    const i64 delta = static_cast<i64>(homes[s.range]) - static_cast<i64>(base + moved[s.range].rva);
    i32 old;
    std::memcpy(&old, reinterpret_cast<const void*>(base + s.field), 4);
    const i64 v = i64{old} + delta;
    if (v < INT32_MIN || v > INT32_MAX) return std::unexpected(MoveError{MoveErrc::Reach, s.range, s.field});
    aimed.emplace_back(s.field, static_cast<i32>(v));
  }
  // The ranges' bytes first, then the code, section by section.
  for (usize i = 0; i < moved.size(); ++i)
    std::memcpy(reinterpret_cast<void*>(homes[i]), reinterpret_cast<const void*>(base + moved[i].rva), moved[i].len);
  for (const auto& [sb, se] : found->code) {
    void* start = reinterpret_cast<void*>(base + sb);
    const usize len = se - sb;
    DWORD old = 0;
    if (VirtualProtect(start, len, PAGE_EXECUTE_READWRITE, &old) == 0)
      return std::unexpected(MoveError{MoveErrc::Protect, 0, sb});
    for (const auto& [field, value] : aimed)
      if (sb <= field && field < se) std::memcpy(reinterpret_cast<void*>(base + field), &value, 4);
    VirtualProtect(start, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), start, len);
  }
  return homes;
}

}  // namespace larp::relocate
