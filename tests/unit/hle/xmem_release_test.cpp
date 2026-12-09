// xmem at the released source (06c7b857): the title's own memory (its
// reservations' committed pages, default-allocator blocks, physical pages),
// the release hook, and the join that spares placeholder ends known already.
// The tests of xmem.rs's own test module.
#include <windows.h>

#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "check.h"
#include "larp/hle/host.h"
#include "larp/hle/modules/xmem.h"
#include "larp/hle/registry.h"

using namespace larp;
namespace xmem = larp::hle::xmem;
namespace xd = larp::hle::xmem::detail;

#define CHECK_MSG(c, what) \
  do { \
    if (!(c)) { \
      std::printf("  FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #c, what); \
      ++::check::failures; \
    } \
  } while (0)

namespace {
constexpr usize kMiB = usize{1} << 20;
constexpr usize kPage = 64 << 10;
constexpr u32 kPages64K = 0x2040'0000;
constexpr u64 kAlloc32Bit = u64{1} << 33;

struct Tracking {
  Tracking() { xd::set_tracking_for_tests(true); }
  ~Tracking() { xd::set_tracking_for_tests(false); }
};

// A complete walk's total.
usize walk(std::map<usize, usize>& reservations) {
  const std::optional<usize> total = xd::committed_private(reservations);
  CHECK(total.has_value());
  return total.value_or(~usize{0});
}

void* virtual_alloc2(void* base, usize size, u32 kind, u32 protect) {
  return LARP_HLE_HOST("kernelbase.dll", "VirtualAlloc2",
                       void*(HANDLE, void*, usize, u32, u32, MEM_EXTENDED_PARAMETER*, u32))(
      nullptr, base, size, kind, protect, nullptr, 0);
}
void* map_view3(HANDLE section, void* base, usize size) {
  return LARP_HLE_HOST("kernelbase.dll", "MapViewOfFile3",
                       void*(HANDLE, HANDLE, void*, u64, usize, u32, u32, MEM_EXTENDED_PARAMETER*, u32))(
      section, GetCurrentProcess(), base, 0, size, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0);
}
i32 unmap_view2(void* base) {
  return LARP_HLE_HOST("kernelbase.dll", "UnmapViewOfFile2", i32(HANDLE, void*, u32))(GetCurrentProcess(), base, 0);
}
}  // namespace

// A query that fails partway gives no total, and the reservation is kept to
// be walked again; one that answers every region gives one.
TEST(xmem_title_memory_walk_with_a_failed_query_gives_no_total) {
  constexpr usize kBase = 0x10'0000'0000;
  const auto region = [](usize at, usize size) { return xd::Region{at, kBase, size, MEM_COMMIT, MEM_PRIVATE}; };
  std::map<usize, usize> reservations{{kBase, 4 * kMiB}};
  // The first 1 MiB answered, then nothing.
  int asked = 0;
  std::optional<usize> total = xd::committed_private_with(reservations, [&](usize at) -> std::optional<xd::Region> {
    ++asked;
    if (at == kBase) return region(at, kMiB);
    return std::nullopt;
  });
  CHECK(!total.has_value());
  CHECK(asked == 2);
  CHECK(reservations.contains(kBase));
  // A region of no size is no answer either.
  total = xd::committed_private_with(
      reservations, [&](usize at) -> std::optional<xd::Region> { return region(at, at == kBase ? kMiB : 0); });
  CHECK(!total.has_value());
  // Every region answered: the whole.
  total = xd::committed_private_with(reservations,
                                     [&](usize at) -> std::optional<xd::Region> { return region(at, kMiB); });
  CHECK(total == std::optional<usize>(4 * kMiB));
}

// A reservation counts what is committed of it.
TEST(xmem_title_memory_counts_committed_pages_of_its_reservations) {
  constexpr usize kSize = 4 * kMiB;
  const usize base = reinterpret_cast<usize>(VirtualAlloc(nullptr, kSize, MEM_RESERVE, PAGE_NOACCESS));
  REQUIRE(base != 0);
  std::map<usize, usize> reservations{{base, kSize}};
  CHECK(walk(reservations) == 0);
  // Two separate committed ranges: 64 KiB at the start, 1 MiB at 2 MiB.
  CHECK(VirtualAlloc(reinterpret_cast<void*>(base), 64 << 10, MEM_COMMIT, PAGE_READWRITE) != nullptr);
  CHECK(VirtualAlloc(reinterpret_cast<void*>(base + 2 * kMiB), kMiB, MEM_COMMIT, PAGE_READWRITE) != nullptr);
  CHECK(walk(reservations) == (64 << 10) + kMiB);
  CHECK(reservations.size() == 1);
  CHECK(VirtualFree(reinterpret_cast<void*>(base), 0, MEM_RELEASE) != 0);
}

// A reservation whose base was reused by a smaller allocation, with another
// allocation right after it, is forgotten: the walk never counts memory of
// another allocation.
TEST(xmem_title_memory_forgets_a_reservation_whose_base_is_reused_smaller) {
  constexpr usize kBase = 0x11'0000'0000, kSize = 4 * kMiB, kSmall = 64 << 10;
  std::map<usize, usize> reservations{{kBase, kSize}};
  const std::optional<usize> total =
      xd::committed_private_with(reservations, [&](usize at) -> std::optional<xd::Region> {
        return xd::Region{at, at < kBase + kSmall ? kBase : kBase + kSmall, kSmall, MEM_COMMIT, MEM_PRIVATE};
      });
  CHECK(total == std::optional<usize>(0));
  CHECK(reservations.empty());
}

// A reservation the title releases is counted until then and forgotten at
// the release.
TEST(xmem_title_memory_forgets_a_reservation_at_its_release) {
  constexpr usize kSize = 4 * kMiB;
  const usize base = reinterpret_cast<usize>(VirtualAlloc(nullptr, kSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  REQUIRE(base != 0);
  xd::record_reservation(base, kSize);
  std::map<usize, usize> one{{base, kSize}};
  CHECK(walk(one) == kSize);
  CHECK(xd::title_virtual_free(reinterpret_cast<void*>(base), 0, MEM_RELEASE) != 0);
  CHECK(!xd::reservation_at(base).has_value());
}

// A release forgets only the entry it found: one recorded at the same base
// by another thread between the release and the forgetting stays. A failed
// release forgets nothing.
TEST(xmem_a_release_forgets_only_the_reservation_it_released) {
  constexpr usize kSize = 4 * kMiB;
  // Addresses no test allocates; `free` stands in for the host.
  constexpr usize kRaced = 0x7d'0000'0000, kPlain = 0x7d'1000'0000, kFailed = 0x7d'2000'0000;
  xd::record_reservation(kRaced, kSize);
  const xd::Reservation first = *xd::reservation_at(kRaced);
  CHECK(xd::release_reservation(kRaced, [&] {
    xd::record_reservation(kRaced, kSize);
    return true;
  }));
  const std::optional<xd::Reservation> after = xd::reservation_at(kRaced);
  CHECK(after.has_value() && !(*after == first));
  xd::record_reservation(kPlain, kSize);
  CHECK(xd::release_reservation(kPlain, [] { return true; }));
  CHECK(!xd::reservation_at(kPlain).has_value());
  xd::record_reservation(kFailed, kSize);
  CHECK(!xd::release_reservation(kFailed, [] { return false; }));
  CHECK(xd::reservation_at(kFailed).has_value());
  xd::forget_reservation_for_tests(kRaced);
  xd::forget_reservation_for_tests(kFailed);
}

// `XMemVirtualAlloc` records a reservation of its own but not a placeholder
// for 64 KiB pages, and the 32-bit default allocator's block is a
// reservation forgotten at `XMemFreeDefault`.
TEST(xmem_records_its_reservations_but_not_placeholders) {
  const Tracking tracking;
  constexpr usize kSize = 4 * kMiB;
  const usize at = reinterpret_cast<usize>(xmem::XMemVirtualAlloc(nullptr, kSize, MEM_RESERVE | MEM_COMMIT, 0, PAGE_READWRITE));
  REQUIRE(at != 0);
  const std::optional<xd::Reservation> recorded = xd::reservation_at(at);
  CHECK(recorded.has_value() && recorded->size == kSize);
  CHECK(xd::title_virtual_free(reinterpret_cast<void*>(at), 0, MEM_RELEASE) != 0);
  CHECK(!xd::reservation_at(at).has_value());
  CHECK(xd::records(MEM_RESERVE) && xd::records(MEM_RESERVE | MEM_COMMIT));
  CHECK(!xd::records(MEM_COMMIT) && !xd::records(MEM_RESERVE | MEM_RESERVE_PLACEHOLDER));
  void* const placeholder = xmem::XMemVirtualAlloc(nullptr, kSize, MEM_RESERVE | kPages64K, 0, PAGE_READWRITE);
  REQUIRE(placeholder != nullptr);
  CHECK(!xd::reservation_at(reinterpret_cast<usize>(placeholder)).has_value());
  void* const block = xmem::XMemAllocDefault(kSize, kAlloc32Bit);
  REQUIRE(block != nullptr);
  CHECK(xd::reservation_at(reinterpret_cast<usize>(block)).has_value());
  xmem::XMemFreeDefault(block, kAlloc32Bit);
  CHECK(!xd::reservation_at(reinterpret_cast<usize>(block)).has_value());
}

// `LARP_TITLE_MEMORY` and what the title is told.
TEST(xmem_the_title_is_told_its_own_memory_only_when_asked_and_known) {
  CHECK(xd::title_mode(std::nullopt) == std::optional<bool>(false));
  CHECK(xd::title_mode("process") == std::optional<bool>(false));
  CHECK(xd::title_mode("") == std::optional<bool>(false));
  CHECK(xd::title_mode(" Title ") == std::optional<bool>(true));
  for (const char* unknown : {"1", "on", "titel"}) CHECK(!xd::title_mode(unknown).has_value());
  CHECK(xd::told(5, 9, true) == 5);
  CHECK(xd::told(5, 9, false) == 9);
  CHECK(xd::told(std::nullopt, 9, true) == 9);
}

// The release hook serves the title's `VirtualFree` from kernel32,
// kernelbase and the memory API set.
TEST(xmem_the_release_hook) {
  const hle::HleModule hook = xmem::release_module();
  CHECK(hook.name == "xmem release");
  REQUIRE(hook.dlls.size() == 3);
  CHECK(hook.dlls[0] == "kernel32.dll" && hook.dlls[1] == "kernelbase.dll" && hook.dlls[2] == "api-ms-win-core-memory-*");
  REQUIRE(hook.exports.size() == 1);
  CHECK(hook.exports[0].name == "VirtualFree");
  CHECK(hook.exports[0].address == reinterpret_cast<uptr>(&xd::title_virtual_free));
  // A decommit goes to the host and forgets nothing.
  const usize base = reinterpret_cast<usize>(VirtualAlloc(nullptr, kMiB, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  REQUIRE(base != 0);
  xd::record_reservation(base, kMiB);
  CHECK(xd::title_virtual_free(reinterpret_cast<void*>(base), kMiB, MEM_DECOMMIT) != 0);
  CHECK(xd::reservation_at(base).has_value());
  CHECK(xd::title_virtual_free(reinterpret_cast<void*>(base), 0, MEM_RELEASE) != 0);
  CHECK(!xd::reservation_at(base).has_value());
}

// The walk of a copy forgets a reservation found released, but not a new
// one recorded at the same base meanwhile (another number).
TEST(xmem_title_memory_walk_forgets_released_but_keeps_one_recorded_since) {
  constexpr usize kSize = 4 * kMiB;
  // An address no test allocates; the walk is told it is free.
  constexpr usize kBase = 0x7e'0000'0000;
  xd::record_reservation(kBase, kSize);
  const xd::Reservation first = *xd::reservation_at(kBase);
  // The walk's copy, and its finding: released.
  const std::vector<std::pair<usize, xd::Reservation>> recorded{{kBase, first}};
  std::map<usize, usize> walked{{kBase, kSize}};
  const auto free = [&](usize at) -> std::optional<xd::Region> { return xd::Region{at, 0, kSize, MEM_FREE, 0}; };
  CHECK(xd::committed_private_with(walked, free) == std::optional<usize>(0));
  CHECK(walked.empty());
  // Meanwhile the title made it again.
  xd::record_reservation(kBase, kSize);
  const xd::Reservation second = *xd::reservation_at(kBase);
  CHECK(!(first == second));
  xd::forget_walked_out(recorded, walked);
  CHECK(xd::reservation_at(kBase) == std::optional<xd::Reservation>(second));
  // Without one made since, the released one is forgotten.
  xd::forget_walked_out({{kBase, second}}, walked);
  CHECK(!xd::reservation_at(kBase).has_value());
}

// Physical pages count from their allocation to their release, a page at a
// time, and a page released twice counts once.
TEST(xmem_title_memory_counts_physical_pages_while_they_are_held) {
  const usize before = xd::physical_bytes();
  usize count = 3;
  usize pages[3] = {};
  CHECK(xmem::XMemAllocatePhysicalPages(0, &count, pages) == 1);
  CHECK(count == 3);
  CHECK(xd::physical_bytes() == before + 3 * kPage);
  CHECK(xmem::XMemFreePhysicalPages(2, pages) == 1);
  CHECK(xd::physical_bytes() == before + kPage);
  // The first again (already released) and the last: only the last counts.
  const usize again[2] = {pages[0], pages[2]};
  CHECK(xmem::XMemFreePhysicalPages(2, again) == 1);
  CHECK(xd::physical_bytes() == before);
  // A failed allocation counts nothing.
  usize none = 0;
  CHECK(xmem::XMemAllocatePhysicalPages(0, &none, pages) == 0);
  CHECK(xd::physical_bytes() == before);
}

// `XMemAllocDefault` blocks count while they live.
TEST(xmem_title_memory_counts_default_allocator_blocks) {
  const usize before = xd::heap_bytes();
  void* const block = xmem::XMemAllocDefault(1000, 0);
  REQUIRE(block != nullptr);
  CHECK(xd::heap_bytes() >= before + 1000);
  xmem::XMemFreeDefault(block, 0);
  CHECK(xd::heap_bytes() == before);
}

namespace {
constexpr usize kPages = 16;
using Spans = std::vector<std::pair<usize, usize>>;

// A reservation of kPages placeholder pages cut at `cuts` (pages from its
// start), with the placeholders `known` (start and length in pages)
// believed, and a view mapped in place of the placeholder that starts at
// page `view`: its base and the beliefs.
usize placeholders_cut(const std::vector<usize>& cuts, const Spans& known, std::optional<usize> view,
                       xd::Placeholders& believed) {
  const usize base =
      reinterpret_cast<usize>(virtual_alloc2(nullptr, kPages * kPage, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS));
  CHECK(base != 0);
  usize from = 0;
  for (const usize cut : cuts) {
    // Splits `[from, cut)` out of the placeholder that is the reservation's rest.
    CHECK(VirtualFree(reinterpret_cast<void*>(base + from * kPage), (cut - from) * kPage,
                        MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) != 0);
    if (view == std::optional<usize>(from)) {
      const usize len = (cut - from) * kPage;
      // A section of our own, mapped in place of the placeholder just split
      // out; the view keeps the section.
      const HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, 0,
                                                static_cast<DWORD>(len), nullptr);
      CHECK(section != nullptr);
      void* const mapped = map_view3(section, reinterpret_cast<void*>(base + from * kPage), len);
      CloseHandle(section);
      CHECK(reinterpret_cast<usize>(mapped) == base + from * kPage);
    }
    from = cut;
  }
  for (const auto& [at, len] : known) believed.known[base + at * kPage] = len * kPage;
  return base;
}

// The placeholders (and a view in place of one) the system has over the
// reservation at `base` (start and length in pages), which are then released.
Spans placeholders_there(usize base) {
  Spans there;
  usize at = base;
  while (at < base + kPages * kPage) {
    MEMORY_BASIC_INFORMATION info{};
    CHECK(VirtualQuery(reinterpret_cast<const void*>(at), &info, sizeof info) != 0);
    CHECK(reinterpret_cast<usize>(info.AllocationBase) == at);  // a placeholder starts where the one before ends
    there.push_back({(at - base) / kPage, info.RegionSize / kPage});
    const bool released = info.Type == MEM_MAPPED ? unmap_view2(reinterpret_cast<void*>(at)) != 0
                                                  : VirtualFree(reinterpret_cast<void*>(at), 0, MEM_RELEASE) != 0;
    CHECK(released);
    at += info.RegionSize;
  }
  return there;
}

bool has(const Spans& spans, std::pair<usize, usize> span) {
  for (const auto& s : spans)
    if (s == span) return true;
  return false;
}
}  // namespace

// The join leaves what it left when it split both ends out every time: the
// same answer, the same placeholders in the system and the same beliefs,
// whether the ends are known, unknown or wrongly believed, and where the
// range cannot be joined (it lies over a mapped view).
TEST(xmem_a_join_that_spares_known_ends_leaves_what_both_splits_left) {
  struct Case {
    const char* what;
    std::vector<usize> cuts;
    Spans known;
    std::pair<usize, usize> range;
    std::optional<usize> view;
  };
  const Case cases[] = {
      {"a page joins the view lifted before it", {2, 6}, {{2, 4}}, {2, 5}, std::nullopt},
      {"a page joins the view lifted after it", {7, 11}, {{7, 4}}, {6, 5}, std::nullopt},
      {"a page between two views lifted", {2, 6, 7, 10}, {{2, 4}, {7, 3}}, {2, 8}, std::nullopt},
      {"nothing known", {}, {}, {3, 5}, std::nullopt},
      {"pages taken away one by one", {4, 5, 6, 7, 8}, {{4, 1}, {5, 1}, {6, 1}, {7, 1}}, {4, 4}, std::nullopt},
      {"a start wrongly believed", {}, {{3, 2}}, {3, 5}, std::nullopt},
      {"an end wrongly believed", {2}, {{2, 6}}, {2, 5}, std::nullopt},
      {"both ends wrongly believed", {}, {{3, 2}, {6, 2}}, {3, 5}, std::nullopt},
      {"a view after the view lifted", {2, 6, 8}, {{2, 4}}, {2, 5}, 6},
      {"a view in a range with nothing known", {4, 6}, {}, {3, 5}, 4},
  };
  for (const Case& c : cases) {
    const auto after = [&](bool spare) {
      xd::Placeholders believed;
      const usize base = placeholders_cut(c.cuts, c.known, c.view, believed);
      const bool joined = xd::join_for_tests(believed, base + c.range.first * kPage, c.range.second * kPage, spare);
      Spans beliefs;
      for (const auto& [start, len] : believed.known) beliefs.push_back({(start - base) / kPage, len / kPage});
      return std::tuple(joined, placeholders_there(base), beliefs);
    };
    const auto spared = after(true), both = after(false);
    CHECK_MSG(spared == both, c.what);
    CHECK_MSG(std::get<0>(spared) == !c.view.has_value(), c.what);
    // Joined: one placeholder of exactly the range, and known to be.
    CHECK_MSG(has(std::get<1>(spared), c.range) == std::get<0>(spared), c.what);
    CHECK_MSG(has(std::get<2>(spared), c.range) == std::get<0>(spared), c.what);
  }
}

// What `Placeholders::starts` and `ends` say of the placeholders known.
TEST(xmem_placeholders_known_to_start_and_end) {
  xd::Placeholders known;
  known.one(4 * kPage, 2 * kPage);
  CHECK(known.starts(4 * kPage) && known.ends(6 * kPage));
  CHECK(!known.starts(5 * kPage) && !known.starts(6 * kPage));
  CHECK(!known.ends(4 * kPage) && !known.ends(5 * kPage) && !known.ends(7 * kPage));
  known.one(6 * kPage, kPage);
  CHECK(known.starts(6 * kPage) && known.ends(6 * kPage) && known.ends(7 * kPage));
}

// The low-4GiB cushion: reserved once, and given up when a 32-bit
// reservation does not fit beside it.
TEST(xmem_low4g_cushion_is_reserved_below_4g) {
  xmem::reserve_low4g_cushion();
  xmem::reserve_low4g_cushion();  // once
  // A 32-bit block still fits (with or without the cushion's release).
  void* const block = xmem::XMemAllocDefault(kMiB, kAlloc32Bit);
  REQUIRE(block != nullptr);
  CHECK(reinterpret_cast<usize>(block) < (usize{1} << 32));
  xmem::XMemFreeDefault(block, kAlloc32Bit);
}
