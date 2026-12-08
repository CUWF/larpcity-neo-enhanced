// apps/larp heap_events: the transient pages' marks (a kept page at a kick,
// the release of a batch's freed pages, the retired pages at an enqueue), the
// trim, and the words of a detour's error, on structures of the test's own
// with a feed that records what it is told.
#include <cstddef>
#include <cstring>
#include <vector>

#include "../../../apps/larp/heap_events.h"
#include "check.h"

using namespace larp;
namespace he = larp::app::heap_events;

namespace {

struct Told {
  uptr address;
  usize len;
  he::Event event;
};
std::vector<Told> g_told;

bool feed_on() { return true; }
void feed_written(uptr address, usize len, he::Event event) { g_told.push_back({address, len, event}); }
void feed_cards(std::span<const he::Range>) {}
void feed_regions(std::span<const he::Region>) {}
void feed_pool(uptr, uptr) {}
void feed_nothing() {}

constexpr usize kPageBytes = 256;
constexpr usize kPages = 4;

// The "image": the pool's globals. Offsets as the table below says.
struct Image {
  u64 pool_base;
  u64 pool_size;
  u32 page_count;
  u32 page_size;
};
// A page record: next on the freed chain, the memory, next on the taken chain.
struct Record {
  u64 next;
  u64 memory;
  u64 next_taken;
};
// A batch's entry: the next entry, the freed chain's head, the taken chain's.
struct Entry {
  u64 next;
  u64 freed;
  u64 taken;
};
struct Batch {
  u64 entries;
};
// A context's page state.
struct Cmdbuf {
  u64 page;
  u64 cursor;
  u32 left;
};

game::hooks::HeapEvents table() {
  game::hooks::HeapEvents t{};
  auto& tp = t.transient;
  tp.pool_base = offsetof(Image, pool_base);
  tp.pool_size = offsetof(Image, pool_size);
  tp.page_count = offsetof(Image, page_count);
  tp.page_size = offsetof(Image, page_size);
  tp.batch_entries_at = offsetof(Batch, entries);
  tp.entry_next_at = offsetof(Entry, next);
  tp.entry_freed_at = offsetof(Entry, freed);
  tp.page_next_at = offsetof(Record, next);
  tp.page_memory_at = offsetof(Record, memory);
  tp.entry_taken_at = offsetof(Entry, taken);
  tp.page_next_taken_at = offsetof(Record, next_taken);
  tp.page_at = offsetof(Cmdbuf, page);
  tp.cursor_at = offsetof(Cmdbuf, cursor);
  tp.left_at = offsetof(Cmdbuf, left);
  tp.trim = 16;
  return t;
}

uptr addr(const void* p) { return reinterpret_cast<uptr>(p); }

}  // namespace

TEST(heap_events_transient_pages) {
  static game::hooks::HeapEvents t = table();
  static u8 pool[kPageBytes * kPages];
  static Image image;
  image = {addr(pool), sizeof pool, kPages, kPageBytes};
  const uptr p0 = addr(pool), p1 = p0 + kPageBytes, p2 = p1 + kPageBytes;

  he::detail::reset();
  he::set_feed(he::Feed{.on = &feed_on,
                        .written = &feed_written,
                        .cards_own = &feed_cards,
                        .regions = &feed_regions,
                        .transient_pool = &feed_pool,
                        .flipped = &feed_nothing,
                        .hooked = &feed_nothing,
                        .frame_built = &feed_nothing});
  he::detail::set_table(&t, addr(&image));
  g_told.clear();

  // A context with no page: nothing kept.
  Cmdbuf cmdbuf{0, 0, 0};
  CHECK(!he::detail::kept(addr(&cmdbuf), nullptr));
  CHECK(g_told.empty());

  // A kick with the cursor 100 bytes into page 1: from the cursor to the
  // page's end goes up, and the mark is the cursor.
  Record r1{0, p1, 0};
  cmdbuf = {addr(&r1), p1 + 100, 100};
  he::detail::PageState state{};
  REQUIRE(he::detail::kept(addr(&cmdbuf), &state));
  CHECK(state.record == addr(&r1) && state.memory == p1 && state.cursor == p1 + 100 && state.left == 100);
  REQUIRE(g_told.size() == 1);
  CHECK(g_told[0].address == p1 + 100 && g_told[0].len == kPageBytes - 100 &&
        g_told[0].event == he::Event::TransientKick);

  // A second kick lower on the page: only down to the first one's cursor.
  cmdbuf.cursor = p1 + 40;
  cmdbuf.left = 40;
  REQUIRE(he::detail::kept(addr(&cmdbuf), nullptr));
  REQUIRE(g_told.size() == 2);
  CHECK(g_told[1].address == p1 + 40 && g_told[1].len == 60);

  // The batch frees pages 0 (never kicked: whole) and 1 (below its mark).
  Record r0{addr(&r1), p0, 0};
  Entry entry{0, addr(&r0), 0};
  Batch batch{addr(&entry)};
  g_told.clear();
  he::detail::release_freed(addr(&batch));
  REQUIRE(g_told.size() == 2);
  CHECK(g_told[0].address == p0 && g_told[0].len == kPageBytes && g_told[0].event == he::Event::TransientRelease);
  CHECK(g_told[1].address == p1 && g_told[1].len == 40 && g_told[1].event == he::Event::TransientRelease);

  // Released again, page 1 has no mark: whole.
  g_told.clear();
  he::detail::release_freed(addr(&batch));
  REQUIRE(g_told.size() == 2);
  CHECK(g_told[1].address == p1 && g_told[1].len == kPageBytes);

  // An enqueue: the freed pages as above, and a page taken and neither freed
  // nor kept goes up whole as retired; a taken page that is also freed does
  // not go up twice.
  Record r2{0, p2, 0};
  r0.next = 0;
  r0.next_taken = addr(&r2);
  entry = {0, addr(&r0), addr(&r0)};
  g_told.clear();
  he::detail::enqueue_pages(addr(&batch));
  REQUIRE(g_told.size() == 2);
  CHECK(g_told[0].address == p0 && g_told[0].event == he::Event::TransientRelease);
  CHECK(g_told[1].address == p2 && g_told[1].len == kPageBytes && g_told[1].event == he::Event::TransientRetired);

  // A page outside the pool is told whole and counted.
  static u8 elsewhere[kPageBytes];
  Record outside{0, addr(elsewhere), 0};
  entry = {0, addr(&outside), 0};
  g_told.clear();
  const u64 before = he::detail::seen_count(he::detail::kOutside);
  he::detail::release_freed(addr(&batch));
  REQUIRE(g_told.size() == 1);
  CHECK(g_told[0].address == addr(elsewhere) && g_told[0].len == kPageBytes);
  CHECK(he::detail::seen_count(he::detail::kOutside) == before + 1);

  // A cursor outside its page: not kept, counted.
  cmdbuf = {addr(&r1), p1 + kPageBytes + 8, 0};
  CHECK(!he::detail::kept(addr(&cmdbuf), nullptr));
  CHECK(he::detail::seen_count(he::detail::kOutside) == before + 2);

  he::detail::reset();
  he::set_feed(he::Feed{});
}

TEST(heap_events_trim_and_words) {
  const game::hooks::HeapEvents t = table();
  CHECK(he::detail::trimmed(t, {.record = 1, .memory = 0x1000, .cursor = 0x1009, .left = 100}) == 0x1000);
  CHECK(he::detail::trimmed(t, {.record = 1, .memory = 0x1000, .cursor = 0x1009, .left = 4}) == 0x1005);
  CHECK(he::detail::trimmed(t, {.record = 1, .memory = 0x1000, .cursor = 0x1010, .left = 100}) == 0x1010);

  using larp::detour::Errc;
  CHECK(he::detail::error_text({Errc::Length, 3}) ==
        "a detour displaces 5 to 19 bytes and a patch as many as it replaces, not 3");
  CHECK(he::detail::error_text({Errc::Displacement, 17}) == "a displacement at 17 is not inside the displaced bytes");
  CHECK(he::detail::error_text({Errc::OtherCode, 0x140001000}) ==
        "the code at 0x140001000 is not the code the hook was written for");
  CHECK(he::detail::error_text({Errc::NoRoom, 0x1000}) == "no free page near 0x1000");
  CHECK(he::detail::error_text({Errc::Reach, 0x2000}) == "0x2000 is out of reach of a 32-bit displacement");
  CHECK(he::detail::error_text({Errc::Protect, 0x3000}) == "the code at 0x3000 cannot be made writable");
  CHECK(he::detail::seen_line().starts_with("heap events: since the start: page walks stopped at the pool's length 0, "));
}
