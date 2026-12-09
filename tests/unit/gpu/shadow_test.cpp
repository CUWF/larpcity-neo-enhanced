// shadow.rs's helpers with no host: its own tests (the snapshot pool, the
// windows, changed_runs against the scalar, window_reach, grid_start) and
// the pieces, ranges, merges, pending ranges and flights.
#include <vector>

#include "check.h"
#include "larp/gpu/shadow.h"

using namespace larp;
namespace sh = larp::gpu::shadow;
namespace sd = larp::gpu::shadow::detail;

#define CK(...) CHECK((__VA_ARGS__))

namespace {

constexpr u64 kLine = u64{1} << 16;

bool on_grid(u64 offset, u64 element, u64 from) {
  const u64 at = sh::kLead + offset;
  return from != sh::kLead && from % kLine == 0 && from <= at && (at - from) % element == 0;
}

using Ranges = std::vector<sh::Range>;

}  // namespace

TEST(gpu_shadow_snapshot_pool_caps_at_kept_and_rejects_oversized_single_buffers) {
  sd::pool_clear();
  std::vector<u8> big;
  big.reserve(sh::kSnapshotPoolKept + 4096);
  sd::give_back(std::move(big));
  CK(sd::pool_capacities().empty());
  for (int i = 0; i < 3; ++i) {
    std::vector<u8> v;
    v.reserve(usize{30} << 20);
    sd::give_back(std::move(v));
  }
  {
    usize total = 0;
    for (const usize c : sd::pool_capacities()) total += c;
    CK(total <= sh::kSnapshotPoolKept && sd::pool_capacities().size() == 2);
  }
  const std::vector<u8> reused = sd::pooled(usize{20} << 20);
  CK(reused.capacity() >= (usize{20} << 20) && reused.empty());
  CK(sd::pool_capacities().size() == 1);
  // One too small or far too large for the ask is not taken.
  CK(sd::pooled(usize{31} << 20).capacity() >= (usize{31} << 20) && sd::pool_capacities().size() == 1);
  CK(sd::pooled(usize{1} << 20).capacity() < (usize{30} << 20) && sd::pool_capacities().size() == 1);
  // At most eight are kept, the largest first.
  sd::pool_clear();
  for (usize i = 1; i <= 10; ++i) {
    std::vector<u8> v;
    v.reserve(i << 10);
    sd::give_back(std::move(v));
  }
  const std::vector<usize> kept = sd::pool_capacities();
  CK(kept.size() == 8 && kept.front() >= (usize{10} << 10) && kept.back() >= (usize{3} << 10) &&
     kept.back() < (usize{4} << 10));
  sd::give_back({});
  CK(sd::pool_capacities().size() == 8);
  sd::pool_clear();
}

TEST(gpu_shadow_windows_are_counted_once_and_by_what_keeps_them) {
  constexpr u64 kMib = u64{1} << 20;
  const sd::WindowHeld windows[] = {
      {0x1000, 4 * kMib, 1, 1}, {0x2000, 4 * kMib, 2, 1}, {0x3000, 8 * kMib, 1, 2},
      {0x4000, 4 * kMib, 3, 5}, {0x1000, 4 * kMib, 1, 1},
  };
  CK(sd::windows_held(windows) == std::array<u64, 6>{4, 20 * kMib, 2, 8 * kMib, 2, 12 * kMib});
  CK(sd::windows_held({}) == std::array<u64, 6>{});
}

TEST(gpu_shadow_asks_in_one_window_share_its_key) {
  const auto first = sd::window_of(0x4000'1000, 0x4000'1001, sh::kWindow);
  CK(first == std::pair<u64, u64>(0x4000'0000, sh::kWindow));
  CK(sd::window_of(0x403f'ff00, 0x4040'0000, sh::kWindow) == first);
  CK(sd::window_of(0x403f'ff00, 0x4040'0001, sh::kWindow) == std::pair<u64, u64>(0x4000'0000, 2 * sh::kWindow));
  const std::pair<u64, u64> windows[] = {{0, 100}, {50, 100}, {150, 10}, {400, 5}, {402, 1}};
  CK(sd::cover(windows) == 165 && sd::cover({}) == 0);
}

TEST(gpu_shadow_changed_runs_matches_scalar_across_edge_cases_and_fuzz) {
  for (const usize len : {0, 1, 7, 8, 15, 31, 32, 33, 63, 64, 65, 95, 96, 128, 257}) {
    const std::vector<u8> a(len, 0x5A), b(len, 0x5A), c(len, 0xA5);
    CK(sd::changed_runs(a, b) == sd::changed_runs_scalar(a, b));
    CK(sd::changed_runs(a, c) == sd::changed_runs_scalar(a, c));
  }
  // Every alignment of a single flipped byte.
  const std::vector<u8> base(104, 0x11);
  bool single = true;
  for (usize start = 0; start < 32; ++start) {
    const std::span<const u8> a(base.data() + start, 72);
    for (usize pos = 0; pos < 72; ++pos) {
      std::vector<u8> b(a.begin(), a.end());
      b[pos] ^= 0xFF;
      single = single && sd::changed_runs(a, b) == sd::changed_runs_scalar(a, b) &&
               sd::changed_runs(a, b) == Ranges{{pos, 1}};
    }
  }
  CK(single);
  const std::vector<u8> shorter(40, 1), longer(96, 2);
  CK(sd::changed_runs(shorter, longer) == sd::changed_runs_scalar(shorter, longer));
  CK(sd::changed_runs(longer, shorter) == sd::changed_runs_scalar(longer, shorter));
  u64 seed = 0x9E37'79B9'7F4A'7C15ULL;
  const auto next = [&seed] {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
  };
  bool fuzz = true;
  for (usize c = 0; c < 64; ++c) {
    const usize len = 4096 - (c % 33);
    std::vector<u8> a(len);
    for (u8& byte : a) byte = static_cast<u8>(next() & 0xFF);
    std::vector<u8> b = a;
    switch (c % 4) {
      case 0:
        for (int k = 0; k < 12; ++k) {
          const usize off = static_cast<usize>(next()) % len;
          const usize run = 1 + std::min(static_cast<usize>(next()) % 64, len - off);
          for (usize j = off; j < off + run && j < len; ++j) b[j] ^= 1;
        }
        break;
      case 1:
        for (usize j = 0; j < len; j += 4) {
          b[j] ^= 0x0F;
          if (j + 1 < len) b[j + 1] ^= 0xF0;
        }
        break;
      case 2: {
        const usize off = 17 + (c % 31);
        const usize end = std::max(len - 19, off);
        for (usize j = off; j < end; ++j) b[j] = static_cast<u8>(b[j] + 1);
        break;
      }
      default: break;
    }
    fuzz = fuzz && sd::changed_runs(a, b) == sd::changed_runs_scalar(a, b);
    const auto runs = sd::changed_runs_scalar(a, b);
    fuzz = fuzz && sd::first_difference(a, b) == (runs.empty() ? std::nullopt : std::optional<usize>(runs.front().first));
    fuzz = fuzz && sd::last_difference(a, b) ==
                       (runs.empty() ? std::nullopt : std::optional<usize>(runs.back().first + runs.back().second - 1));
  }
  CK(fuzz);
}

TEST(gpu_shadow_window_reach) {
  // A sized ask reads its own range; an unsized one to the window's end; an empty one still a byte.
  CK(sd::window_reach(0x1000, 0x1800, 0x40'0000, false) == std::pair<u64, u64>(0x1000, 0x800));
  CK(sd::window_reach(0x1000, 0x1001, 0x40'0000, true) == std::pair<u64, u64>(0x1000, 0x40'0000 - 0x1000));
  CK(sd::window_reach(0x1000, 0x1000, 0x40'0000, false) == std::pair<u64, u64>(0x1000, 1));
}

TEST(gpu_shadow_grid_start) {
  // First-line views get a buffer from below the copy.
  for (const u64 offset : {u64{30'032}, u64{8'656}}) {
    const auto from = sd::grid_start(offset, 12, sh::kLead);
    REQUIRE(from.has_value());
    CK(*from < sh::kLead && on_grid(offset, 12, *from));
  }
  // Without a lead they have none.
  CK(!sd::grid_start(30'032, 12, 0) && !sd::grid_start(8'656, 12, 0));
  // Later views keep their line above.
  const u64 four_past = 3 * kLine + 4 * 12 + 4 - (3 * kLine) % 12;
  const auto above = sd::grid_start(four_past, 12, sh::kLead);
  REQUIRE(above.has_value());
  CK(*above > sh::kLead && on_grid(four_past, 12, *above));
  const auto unled = sd::grid_start(four_past, 12, 0);
  CK(unled.has_value() && *unled + sh::kLead == *above);
  // Every dword in the first lines is reached.
  bool every = true;
  for (u64 offset = 0; offset < 2 * kLine; offset += 4) {
    if (offset % 12 == 0) continue;
    const auto from = sd::grid_start(offset, 12, sh::kLead);
    every = every && from.has_value() && on_grid(offset, 12, *from);
  }
  CK(every);
  // No element, no grid.
  CK(!sd::grid_start(100, 0, sh::kLead));
}

TEST(gpu_shadow_pieces_of_a_copy) {
  const usize start = 5 * sh::kPiece + 0x100;
  // Piece 0 holds offset 0 up to the next multiple of 64 KiB of title memory.
  CK(sd::piece_at(start, 3 * sh::kPiece, 0) == sh::Range(0, sh::kPiece - 0x100));
  CK(sd::piece_at(start, 3 * sh::kPiece, 1) == sh::Range(sh::kPiece - 0x100, 2 * sh::kPiece - 0x100));
  CK(sd::piece_at(start, 3 * sh::kPiece, 3) == sh::Range(3 * sh::kPiece - 0x100, 3 * sh::kPiece));
  CK(sd::pieces_of(start, 0, 1) == std::pair<usize, usize>(0, 1));
  CK(sd::pieces_of(start, sh::kPiece - 0x101, sh::kPiece - 0xff) == std::pair<usize, usize>(0, 2));
  const sh::CardSpan span = sd::card_span_of(start, sh::kPiece, 2 * sh::kPiece);
  CK(span == sh::CardSpan{static_cast<u32>(sh::kPiece), static_cast<u32>(2 * sh::kPiece), 1, 2, 0x100});
  CK(sd::card_piece_of(start, 3 * sh::kPiece, span, 0) == sh::Range(sh::kPiece, 2 * sh::kPiece - 0x100));
  CK(sd::card_piece_of(start, 3 * sh::kPiece, span, 1) == sh::Range(2 * sh::kPiece - 0x100, 2 * sh::kPiece));
}

TEST(gpu_shadow_ranges_joined_and_cut_out) {
  CK(sh::joined({{30, 40}, {0, 10}, {10, 20}, {35, 50}, {60, 61}}) == Ranges{{0, 20}, {30, 50}, {60, 61}});
  CK(sh::joined({}).empty());
  CK(sh::outside(0, 100, {{40, 50}, {10, 20}, {45, 60}}) == Ranges{{0, 10}, {20, 40}, {60, 100}});
  CK(sh::outside(15, 55, {{40, 50}, {10, 20}, {90, 95}}) == Ranges{{20, 40}, {50, 55}});
  CK(sh::outside(0, 10, {{0, 10}}).empty() && sh::outside(5, 5, {}).empty());
}

TEST(gpu_shadow_merge_keeps_what_the_title_wrote) {
  const std::vector<u8> was = {1, 2, 3, 4, 5, 6, 7, 8};
  // The card changed bytes 1-2 and 6; the title wrote byte 4, and byte 6 as the card did.
  const std::vector<u8> now = {1, 9, 9, 4, 5, 6, 70, 8};
  std::vector<u8> title = {1, 2, 3, 4, 50, 6, 70, 8};
  Ranges runs;
  sd::merge_piece(now, was, title, 1000, runs);
  CK(title == std::vector<u8>{1, 9, 9, 4, 50, 6, 70, 8});
  CK(runs == Ranges{{1001, 2}});
}

TEST(gpu_shadow_pending_ranges_and_flights) {
  sd::Pending pending;
  pending.push({0, 64});
  pending.push({64, 64});
  pending.push({0, 64});
  CK(pending.list() == Ranges{{0, 64}, {64, 64}} && pending.contains({64, 64}) && !pending.contains({64, 65}));
  CK(!pending.closed({64, 64}));
  pending.close({64, 64});
  CK(pending.closed({64, 64}) && !pending.closed({0, 64}));
  pending.retain([](const sh::Range& r) { return r.first != 64; });
  CK(pending.list() == Ranges{{0, 64}} && !pending.contains({64, 64}) && !pending.closed({64, 64}));

  sd::Flights flights;
  // Two submissions declare a range, one of them twice.
  flights.declare({0, 64}, 7);
  flights.declare({0, 64}, 7);
  flights.declare({0, 64}, 8);
  const sh::Range one[] = {{0, 64}, {128, 64}};
  // The first copied back: the range is still another's; one never declared is free.
  CK(flights.done(one) == Ranges{{128, 64}} && flights.size() == 1);
  CK(flights.done(one) == Ranges{{0, 64}, {128, 64}} && flights.size() == 0);
}
