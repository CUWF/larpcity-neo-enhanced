// Pieces of heaps of ours: the table's rules with stand-in heaps (no memory),
// then placed buffers through the host's d3d12.dll in System32.
#include <windows.h>
#include <d3d12.h>

#include <atomic>
#include <cstdio>
#include <optional>
#include <vector>

#include "check.h"
#include "larp/gpu/heaps.h"
#include "larp/gpu/residency.h"

using namespace larp;
namespace hp = larp::gpu::heaps;

namespace {

// A stand-in for a host heap: IUnknown's three methods and the object
// methods' slots (only the name's may be called).
struct FakeHeap {
  void* const* table;
  std::atomic<u32> refs{1};
};
std::atomic<int> g_alive{0}, g_made{0};
bool g_refuse = false;

HRESULT STDMETHODCALLTYPE fake_query(FakeHeap*, const GUID*, void** out) {
  *out = nullptr;
  return E_NOINTERFACE;
}
ULONG STDMETHODCALLTYPE fake_add_ref(FakeHeap* h) { return h->refs.fetch_add(1) + 1; }
ULONG STDMETHODCALLTYPE fake_release(FakeHeap* h) {
  const u32 left = h->refs.fetch_sub(1) - 1;
  if (left == 0) {
    g_alive.fetch_sub(1);
    delete h;
  }
  return left;
}
HRESULT STDMETHODCALLTYPE fake_ok() { return S_OK; }
void* const kFakeTable[8] = {
    reinterpret_cast<void*>(&fake_query), reinterpret_cast<void*>(&fake_add_ref),
    reinterpret_cast<void*>(&fake_release), reinterpret_cast<void*>(&fake_ok),
    reinterpret_cast<void*>(&fake_ok),      reinterpret_cast<void*>(&fake_ok),
    reinterpret_cast<void*>(&fake_ok),      reinterpret_cast<void*>(&fake_ok),
};
ID3D12Heap* make_fake(ID3D12Device*, hp::Kind) {
  g_made.fetch_add(1);
  if (g_refuse) return nullptr;
  g_alive.fetch_add(1);
  return reinterpret_cast<ID3D12Heap*>(new FakeHeap{kFakeTable});
}

u64 g_heap_bytes[2], g_piece_bytes[2], g_made_bytes;
u64 g_pool_seen;
int g_made_calls;

constexpr u64 kTile = hp::kStep;

}  // namespace

TEST(gpu_heaps_pieces_gather_and_heaps_go_back) {
  hp::detail::reset();
  hp::detail::set_make_heap(&make_fake);
  g_alive = 0;
  g_made = 0;
  g_refuse = false;
  g_heap_bytes[0] = g_heap_bytes[1] = g_piece_bytes[0] = g_piece_bytes[1] = g_made_bytes = g_pool_seen = 0;
  g_made_calls = 0;
  hp::HeapsHooks hooks;
  hooks.made_at = [](const char*, u64 bytes, const std::source_location&) {
    g_made_bytes += bytes;
    ++g_made_calls;
  };
  hooks.heap_of_pieces = [](hp::Place p, u64 n) { g_heap_bytes[static_cast<usize>(p)] += n; };
  hooks.heap_of_pieces_gone = [](hp::Place p, u64 n) { g_heap_bytes[static_cast<usize>(p)] -= n; };
  hooks.piece = [](hp::Pool pool, hp::Place p, u64 n) {
    g_pool_seen = pool;
    g_piece_bytes[static_cast<usize>(p)] += n;
  };
  hooks.piece_back = [](hp::Pool, hp::Place p, u64 n) { g_piece_bytes[static_cast<usize>(p)] -= n; };
  hp::set_heaps_hooks(hooks);
  const auto card = [](u64 len) { return hp::tiles(nullptr, hp::Kind::Card, 5, len); };

  // Not whole tiles, nothing, or more than the largest piece: none, and no heap.
  CHECK(!card(0) && !card(kTile + 1) && !card(hp::kMost + kTile) && g_made == 0);

  // First fit within a heap; pieces given back join their neighbours.
  auto t1 = card(kTile);
  auto t2 = card(2 * kTile);
  auto t3 = card(kTile);
  REQUIRE(t1 && t2 && t3);
  CHECK(t1->at() == 0 && t2->at() == kTile && t3->at() == 3 * kTile && g_made == 1 && g_alive == 1);
  CHECK(t1->heap() == t2->heap() && t1->heap() != nullptr);
  CHECK(g_made_calls == 1 && g_made_bytes == hp::kHeap && g_heap_bytes[0] == hp::kHeap && g_pool_seen == 5);
  CHECK(g_piece_bytes[0] == 4 * kTile && g_piece_bytes[1] == 0);
  t2.reset();
  auto t4 = card(kTile);
  REQUIRE(t4.has_value());
  CHECK(t4->at() == kTile);  // the hole's start
  t1.reset();
  auto t5 = card(2 * kTile);
  REQUIRE(t5.has_value());
  CHECK(t5->at() == 4 * kTile);  // neither one-tile hole fits
  t4.reset();                    // [0, 1) + [1, 2) + [2, 3) are one piece again
  auto t6 = card(3 * kTile);
  REQUIRE(t6.has_value());
  CHECK(t6->at() == 0);
  // A moved piece is given back once.
  {
    hp::Tiles moved = std::move(*t6);
    t6.reset();
    CHECK(g_piece_bytes[0] == (3 + 1 + 2) * kTile);
  }
  CHECK(g_piece_bytes[0] == 3 * kTile);
  t3.reset();
  t5.reset();
  CHECK(g_piece_bytes[0] == 0 && hp::counts()[3] == 1 && g_alive == 1);  // the one heap stays, as the spare

  // A heap is made when none has room; the fullest with room is cut from.
  std::vector<hp::Tiles> first;
  for (int i = 0; i < 4; ++i) {
    auto t = card(hp::kMost);
    REQUIRE(t.has_value());
    first.push_back(std::move(*t));
  }
  CHECK(g_made == 1);
  ID3D12Heap* const heap0 = first[0].heap();
  auto second = card(hp::kMost);
  REQUIRE(second.has_value());
  CHECK(g_made == 2 && second->heap() != heap0 && second->at() == 0 && hp::counts()[3] == 2);
  first.pop_back();  // heap 0: 32 MiB free; heap 1: 96 MiB free
  auto little = card(kTile);
  REQUIRE(little.has_value());
  CHECK(little->heap() == heap0 && little->at() == 3 * hp::kMost);
  // Heap 1 empties: no other is empty, so it stays, the spare.
  second.reset();
  CHECK(hp::counts()[3] == 2 && hp::counts()[4] == 0 && g_alive == 2);
  // Heap 0 empties with the spare there: released, after its last piece's own hold.
  little.reset();
  first.clear();
  CHECK(hp::counts()[3] == 1 && hp::counts()[4] == 1 && g_alive == 1 && g_heap_bytes[0] == hp::kHeap);
  // The next heaps: the spare first, then one in the number that was freed.
  for (int i = 0; i < 5; ++i) {
    auto t = card(hp::kMost);
    REQUIRE(t.has_value());
    first.push_back(std::move(*t));
  }
  CHECK(g_made == 3 && hp::counts()[3] == 2 && first[0].heap() != first[4].heap());
  first.clear();
  CHECK(hp::counts()[3] == 1 && hp::counts()[4] == 2);

  // Kinds have heaps of their own, counted where they lie; a kind refused
  // once is not asked for again, and the others go on.
  auto up = hp::tiles(nullptr, hp::Kind::Upload, 9, kTile);
  REQUIRE(up.has_value());
  CHECK(up->at() == 0 && g_made == 4 && g_heap_bytes[1] == hp::kHeap && g_piece_bytes[1] == kTile);
  g_refuse = true;
  CHECK(!hp::tiles(nullptr, hp::Kind::ReadBack, 9, kTile) && g_made == 5);
  CHECK(!hp::tiles(nullptr, hp::Kind::ReadBack, 9, kTile) && g_made == 5);
  CHECK(card(kTile).has_value() && g_made == 5);  // room in a heap it has
  g_refuse = false;
  CHECK(!hp::tiles(nullptr, hp::Kind::ReadBack, 9, kTile) && g_made == 5);
  up.reset();
  CHECK(g_piece_bytes[0] == 0 && g_piece_bytes[1] == 0);
  CHECK(hp::counts()[0] == 0 && hp::counts()[1] == 0 && hp::counts()[2] == 0);  // no buffers here

  hp::detail::reset();
  CHECK(g_alive == 0 && hp::counts()[3] == 0);
  hp::detail::set_make_heap(nullptr);
  hp::set_heaps_hooks({});
}

TEST(gpu_heaps_buffers_placed_by_the_host) {
  hp::detail::reset();
  const HMODULE d3d12 = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  REQUIRE(d3d12 != nullptr);
  using Create = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
  const auto create = reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(d3d12, "D3D12CreateDevice")));
  REQUIRE(create != nullptr);
  ID3D12Device* device = nullptr;
  if (FAILED(create(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void**>(&device))) ||
      device == nullptr) {
    std::printf("  (no host D3D12 device: placed buffers not tested)\n");
    return;
  }
  // Larger than a piece may be: the caller's to commit, and no heap is made.
  CHECK(hp::buffer(device, hp::Kind::Card, 1, hp::kMost + 1, D3D12_RESOURCE_STATE_COMMON, 0) == nullptr);
  CHECK(hp::counts()[3] == 0);
  const auto priorities = gpu::residency::counts();

  ID3D12Resource* const a = hp::buffer(device, hp::Kind::Card, 1, 100'000, D3D12_RESOURCE_STATE_COMMON,
                                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  ID3D12Resource* const b = hp::buffer(device, hp::Kind::Card, 1, 0, D3D12_RESOURCE_STATE_COMMON, 0);
  REQUIRE(a != nullptr && b != nullptr);
  const D3D12_RESOURCE_DESC da = a->GetDesc(), db = b->GetDesc();
  CHECK(da.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && da.Width == 100'000 &&
        da.Flags == D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS && db.Width == 1);
  D3D12_HEAP_PROPERTIES props{};
  D3D12_HEAP_FLAGS flags{};
  CHECK(SUCCEEDED(a->GetHeapProperties(&props, &flags)) && props.Type == D3D12_HEAP_TYPE_DEFAULT);
  CHECK(a->GetGPUVirtualAddress() != b->GetGPUVirtualAddress());
  CHECK((hp::counts() == std::array<u64, 5>{2, 0, 0, 1, 0}));
  // The heap of card buffers made for them is kept resident ahead of the
  // rest (residency::Priority::Critical), where priorities are set.
  if (gpu::residency::enabled()) {
    const auto now = gpu::residency::counts();
    CHECK(now[0] == priorities[0] + 1 && now[2] == priorities[2] && now[3] == priorities[3]);
  }
  // A piece with no buffer, of the same heap: behind the two buffers' pieces.
  {
    const auto t = hp::tiles(device, hp::Kind::Card, 1, hp::kStep);
    REQUIRE(t.has_value());
    CHECK(t->at() == 3 * hp::kStep && t->heap()->GetDesc().SizeInBytes == hp::kHeap &&
          (t->heap()->GetDesc().Flags & D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS) != 0);
  }
  // The host destroys a buffer: its piece comes back, and is the next one taken.
  CHECK(a->Release() == 0);
  for (int i = 0; i < 200 && hp::counts()[1] == 0; ++i) Sleep(10);
  CHECK(hp::counts()[1] == 1 && hp::counts()[2] == 0);
  {
    const auto t = hp::tiles(device, hp::Kind::Card, 1, 2 * hp::kStep);
    REQUIRE(t.has_value());
    CHECK(t->at() == 0);
  }
  CHECK(b->Release() == 0);
  for (int i = 0; i < 200 && hp::counts()[1] == 1; ++i) Sleep(10);
  CHECK((hp::counts() == std::array<u64, 5>{2, 2, 0, 1, 0}));
  hp::detail::reset();
  device->Release();
}
