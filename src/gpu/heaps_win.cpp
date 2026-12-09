#include "larp/gpu/heaps.h"

#include <windows.h>
#include <d3d12.h>

#include <atomic>
#include <iterator>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include "larp/core/log.h"
#include "larp/gpu/object.h"
#include "larp/gpu/residency.h"

namespace larp::gpu::heaps {
namespace {

// A reference to a host object, released when it goes.
template <class T>
class Com {
 public:
  Com() = default;
  // Takes over the caller's reference.
  explicit Com(T* p) noexcept : p_(p) {}
  Com(const Com& o) noexcept : p_(o.p_) {
    if (p_ != nullptr) p_->AddRef();
  }
  Com(Com&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
  Com& operator=(Com o) noexcept {
    std::swap(p_, o.p_);
    return *this;
  }
  ~Com() {
    if (p_ != nullptr) p_->Release();
  }
  [[nodiscard]] T* get() const noexcept { return p_; }
  // Gives the reference to the caller.
  [[nodiscard]] T* detach() noexcept { return std::exchange(p_, nullptr); }

 private:
  T* p_ = nullptr;
};

struct Heap {
  Com<ID3D12Heap> heap;
  // Free pieces: offset to length, none touching another.
  std::map<u64, u64> free;
  // Their bytes.
  u64 free_bytes = 0;

  [[nodiscard]] bool empty() const noexcept { return free_bytes == kHeap; }
};

struct PoolTable {
  // By number; none: released, the number free for the next heap made.
  std::vector<std::optional<Heap>> heaps;
  // Said once: no more heaps of this kind can be made.
  bool refused = false;
};

struct Pools {
  std::mutex mu;
  PoolTable pools[4];
};
// Never destroyed: pieces come back from the host's threads until the end.
Pools& pools() {
  static Pools* const p = new Pools;
  return *p;
}

// Buffers placed, buffers given back, pieces lost (a buffer that took no
// private data), heaps released.
std::atomic<u64> g_count[4];

std::atomic<void (*)(const char*, u64, const std::source_location&)> g_made_at{nullptr};
std::atomic<void (*)(Place, u64)> g_heap_of_pieces{nullptr}, g_heap_of_pieces_gone{nullptr};
std::atomic<void (*)(Pool, Place, u64)> g_piece{nullptr}, g_piece_back{nullptr};
std::atomic<detail::MakeHeap> g_make_heap{nullptr};

// Where a kind's heaps lie, for hostmem.
Place place_of(Kind kind) noexcept { return kind == Kind::Card ? Place::Card : Place::Pc; }

void count_piece(Pool pool, Place place, u64 bytes) {
  if (const auto f = g_piece.load(std::memory_order_acquire)) f(pool, place, bytes);
}
void count_piece_back(Pool pool, Place place, u64 bytes) {
  if (const auto f = g_piece_back.load(std::memory_order_acquire)) f(pool, place, bytes);
}

ID3D12Heap* make_heap(ID3D12Device* device, Kind kind) {
  if (const auto make = g_make_heap.load(std::memory_order_acquire)) return make(device, kind);
  D3D12_HEAP_DESC desc{};
  desc.SizeInBytes = kHeap;
  switch (kind) {
    case Kind::Card: desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT; break;
    case Kind::Upload: desc.Properties.Type = D3D12_HEAP_TYPE_UPLOAD; break;
    case Kind::ReadBack: desc.Properties.Type = D3D12_HEAP_TYPE_READBACK; break;
    case Kind::Shared:
      desc.Properties.Type = D3D12_HEAP_TYPE_CUSTOM;
      desc.Properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
      desc.Properties.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
      break;
  }
  desc.Alignment = 0;
  desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
  ID3D12Heap* heap = nullptr;
  const HRESULT made = device->CreateHeap(&desc, __uuidof(ID3D12Heap), reinterpret_cast<void**>(&heap));
  if (FAILED(made)) {
    if (heap != nullptr) heap->Release();
    return nullptr;
  }
  return heap;
}

struct Took {
  Com<ID3D12Heap> heap;
  usize number;
  u64 at;
};

// A piece of `len` bytes of a heap of `kind`: the heap, its number and the
// offset. Taken from the fullest heap with a free piece that long, first fit
// within it; a heap is made when none has room.
//
// The lock protects the table only: the heap is made with no lock held, so
// that a creation (a driver call of 128 MiB) never holds up the buffers the
// host gives back (put_back) or another take that finds room. The made heap
// is then installed under the lock, in a free number looked for again (one
// may have been released meanwhile), with its first piece cut from it. A heap
// is in the table only once installed, so nothing cuts from it or releases it
// before. Two takes short of room at once make a heap each; one that empties
// goes by the rule for empty heaps, as any other.
std::optional<Took> take(ID3D12Device* device, Kind kind, u64 len, const std::source_location& caller) {
  Pools& all = pools();
  {
    std::lock_guard lock(all.mu);
    PoolTable& pool = all.pools[static_cast<usize>(kind)];
    // The first of the heaps with the fewest free bytes that have room.
    bool found = false;
    u64 least = 0, at = 0, n = 0;
    usize number = 0;
    for (usize i = 0; i < pool.heaps.size(); ++i) {
      if (!pool.heaps[i]) continue;
      const Heap& h = *pool.heaps[i];
      for (const auto& [offset, length] : h.free) {
        if (length < len) continue;
        if (!found || h.free_bytes < least) {
          found = true;
          least = h.free_bytes;
          number = i;
          at = offset;
          n = length;
        }
        break;
      }
    }
    if (found) {
      Heap& h = *pool.heaps[number];
      h.free.erase(at);
      if (n > len) h.free.emplace(at + len, n - len);
      h.free_bytes -= len;
      return Took{h.heap, number, at};
    }
    if (pool.refused) return std::nullopt;
  }
  Com<ID3D12Heap> heap(make_heap(device, kind));
  if (heap.get() == nullptr) {
    std::lock_guard lock(all.mu);
    PoolTable& pool = all.pools[static_cast<usize>(kind)];
    if (!pool.refused) {
      pool.refused = true;
      LARP_LOG(Warn, "gpu", "no heap for placed buffers: buffers of this kind are committed from now on",
               log_arg("kind", static_cast<usize>(kind)));
    }
    return std::nullopt;
  }
  if (const auto f = g_made_at.load(std::memory_order_acquire)) f("heap of placed buffers", kHeap, caller);
  if (const auto f = g_heap_of_pieces.load(std::memory_order_acquire)) f(place_of(kind), kHeap);
  residency::set_heap(device, heap.get(), kind == Kind::Card ? residency::Priority::Critical : residency::Priority::Low);
  if (const auto names_on = object::object_hooks().names_on; names_on != nullptr && names_on())
    (void)heap.get()->SetName(L"a heap of placed buffers");
  Heap made;
  made.heap = heap;
  if (kHeap > len) made.free.emplace(len, kHeap - len);
  made.free_bytes = kHeap - len;
  std::lock_guard lock(all.mu);
  PoolTable& pool = all.pools[static_cast<usize>(kind)];
  usize number = 0;
  while (number < pool.heaps.size() && pool.heaps[number]) ++number;
  if (number < pool.heaps.size())
    pool.heaps[number] = std::move(made);
  else
    pool.heaps.emplace_back(std::move(made));
  return Took{std::move(heap), number, 0};
}

// A piece free again: joined with the free pieces beside it. A heap it leaves
// empty is released unless it is its kind's spare.
void put_back(usize kind, usize heap, u64 at, u64 len) {
  std::optional<Heap> released;
  {
    Pools& all = pools();
    std::lock_guard lock(all.mu);
    PoolTable& pool = all.pools[kind];
    if (heap >= pool.heaps.size() || !pool.heaps[heap]) return;
    Heap& h = *pool.heaps[heap];
    h.free_bytes += len;
    if (auto next = h.free.lower_bound(at); next != h.free.begin()) {
      const auto before = std::prev(next);
      if (before->first + before->second == at) {
        at = before->first;
        len += before->second;
        h.free.erase(before);
      }
    }
    if (const auto after = h.free.find(at + len); after != h.free.end()) {
      len += after->second;
      h.free.erase(after);
    }
    h.free.insert_or_assign(at, len);
    if (h.empty()) {
      bool other_empty = false;
      for (usize i = 0; i < pool.heaps.size() && !other_empty; ++i)
        other_empty = i != heap && pool.heaps[i] && pool.heaps[i]->empty();
      if (other_empty) released = std::exchange(pool.heaps[heap], std::nullopt);
    }
  }
  // Let go outside the lock: the host's release of the heap.
  if (released) {
    const Place place = kind == static_cast<usize>(Kind::Card) ? Place::Card : Place::Pc;
    if (const auto f = g_heap_of_pieces_gone.load(std::memory_order_acquire)) f(place, kHeap);
    g_count[3].fetch_add(1, std::memory_order_relaxed);
    released.reset();
  }
}

// Gives a placed buffer's piece back, counted.
void give(usize kind, usize heap, u64 at, u64 len) {
  put_back(kind, heap, at, len);
  g_count[1].fetch_add(1, std::memory_order_relaxed);
}

// The piece a placed buffer lies in, given back when the host destroys the
// buffer: private data of the buffer, a minimal COM object (its first field
// the table of IUnknown's three methods). Its bytes are counted in `pool`
// (hostmem) while it is taken.
struct Methods {
  HRESULT(STDMETHODCALLTYPE* query)(void* self, const GUID* iid, void** out);
  ULONG(STDMETHODCALLTYPE* add_ref)(void* self);
  ULONG(STDMETHODCALLTYPE* release)(void* self);
};

struct Piece {
  const Methods* methods;
  std::atomic<u32> refs;
  Pool pool;
  Kind kind;
  usize heap;
  u64 at;
  u64 len;
};

ULONG STDMETHODCALLTYPE piece_add_ref(void* self) {
  return static_cast<Piece*>(self)->refs.fetch_add(1, std::memory_order_relaxed) + 1;
}

HRESULT STDMETHODCALLTYPE piece_query(void* self, const GUID* iid, void** out) {
  if (out == nullptr) return E_POINTER;
  if (iid != nullptr && IsEqualGUID(*iid, __uuidof(IUnknown)) != 0) {
    piece_add_ref(self);
    *out = self;
    return S_OK;
  }
  *out = nullptr;
  return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE piece_release(void* self) {
  auto* const piece = static_cast<Piece*>(self);
  const u32 left = piece->refs.fetch_sub(1, std::memory_order_acq_rel) - 1;
  if (left == 0) {
    // The last reference: made by `new` in buffer.
    count_piece_back(piece->pool, place_of(piece->kind), piece->len);
    give(static_cast<usize>(piece->kind), piece->heap, piece->at, piece->len);
    delete piece;
  }
  return left;
}

constexpr Methods kMethods{&piece_query, &piece_add_ref, &piece_release};

// The key of a Piece in a buffer's private data.
constexpr GUID kKey{0x8f3a2c51, 0x6d0b, 0x4e7a, {0x9c, 0x14, 0x5b, 0x2e, 0x71, 0xd8, 0xa6, 0xf3}};

// u64::next_multiple_of as a release build of the Rust computes it (it wraps).
constexpr u64 next_multiple_of(u64 value, u64 of) noexcept {
  const u64 rest = value % of;
  return rest == 0 ? value : value + (of - rest);
}

}  // namespace

void set_heaps_hooks(const HeapsHooks& h) noexcept {
  g_made_at.store(h.made_at, std::memory_order_release);
  g_heap_of_pieces.store(h.heap_of_pieces, std::memory_order_release);
  g_heap_of_pieces_gone.store(h.heap_of_pieces_gone, std::memory_order_release);
  g_piece.store(h.piece, std::memory_order_release);
  g_piece_back.store(h.piece_back, std::memory_order_release);
}

ID3D12Resource* buffer(ID3D12Device* device, Kind kind, Pool pool, u64 size, u32 state, u32 flags,
                       const std::source_location& caller) {
  const u64 width = size > 1 ? size : 1;
  const u64 len = next_multiple_of(width, kStep);
  if (len > kMost) return nullptr;
  const std::optional<Took> took = take(device, kind, len, caller);
  if (!took) return nullptr;
  D3D12_RESOURCE_DESC desc{};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = width;
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.SampleDesc.Quality = 0;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  desc.Flags = static_cast<D3D12_RESOURCE_FLAGS>(flags);
  ID3D12Resource* made = nullptr;
  // A heap of ours and a piece of it nothing else lies in.
  const HRESULT placed =
      device->CreatePlacedResource(took->heap.get(), took->at, &desc, static_cast<D3D12_RESOURCE_STATES>(state),
                                   nullptr, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&made));
  if (FAILED(placed) || made == nullptr) {
    if (made != nullptr) made->Release();
    give(static_cast<usize>(kind), took->number, took->at, len);
    LARP_LOG_ONCE(Warn, "gpu", "a buffer could not be placed in a heap of ours: committed instead (said once)",
                  log_arg("error", static_cast<u32>(placed)), log_arg("size", size),
                  log_arg("kind", static_cast<usize>(kind)));
    return nullptr;
  }
  auto* const piece = new Piece{&kMethods, 1, pool, kind, took->number, took->at, len};
  // A COM object of ours, its first field its method table. The host takes a
  // reference of its own, and releases it when it destroys the buffer.
  const bool kept = SUCCEEDED(made->SetPrivateDataInterface(kKey, reinterpret_cast<IUnknown*>(piece)));
  // Not kept: the piece would be given back when our reference goes, right
  // here; it stays out of the heap instead, so that nothing else is placed in
  // it while this buffer lives.
  if (!kept) g_count[2].fetch_add(1, std::memory_order_relaxed);
  // Counted while taken; a lost piece stays counted, as it stays taken.
  count_piece(pool, place_of(kind), len);
  g_count[0].fetch_add(1, std::memory_order_relaxed);
  if (kept) piece_release(piece);
  return made;
}

Tiles::Tiles(Tiles&& o) noexcept
    : heap_(std::exchange(o.heap_, nullptr)), number_(o.number_), at_(o.at_), len_(o.len_), kind_(o.kind_),
      pool_(o.pool_) {}

Tiles& Tiles::operator=(Tiles&& o) noexcept {
  if (this != &o) {
    give_back();
    heap_ = std::exchange(o.heap_, nullptr);
    number_ = o.number_;
    at_ = o.at_;
    len_ = o.len_;
    kind_ = o.kind_;
    pool_ = o.pool_;
  }
  return *this;
}

Tiles::~Tiles() { give_back(); }

void Tiles::give_back() noexcept {
  if (heap_ == nullptr) return;
  count_piece_back(pool_, place_of(kind_), len_);
  put_back(static_cast<usize>(kind_), number_, at_, len_);
  std::exchange(heap_, nullptr)->Release();
}

std::optional<Tiles> tiles(ID3D12Device* device, Kind kind, Pool pool, u64 len) {
  if (len == 0 || len % kStep != 0 || len > kMost) return std::nullopt;
  std::optional<Took> took = take(device, kind, len, std::source_location::current());
  if (!took) return std::nullopt;
  count_piece(pool, place_of(kind), len);
  return Tiles(took->heap.detach(), took->number, took->at, len, kind, pool);
}

std::array<u64, 5> counts() {
  u64 held = 0;
  {
    Pools& all = pools();
    std::lock_guard lock(all.mu);
    for (const PoolTable& p : all.pools)
      for (const auto& h : p.heaps) held += h ? 1 : 0;
  }
  return {g_count[0].load(std::memory_order_relaxed), g_count[1].load(std::memory_order_relaxed),
          g_count[2].load(std::memory_order_relaxed), held, g_count[3].load(std::memory_order_relaxed)};
}

namespace detail {

void set_make_heap(MakeHeap make) noexcept { g_make_heap.store(make, std::memory_order_release); }

void reset() {
  std::vector<std::optional<Heap>> gone;
  {
    Pools& all = pools();
    std::lock_guard lock(all.mu);
    for (PoolTable& p : all.pools) {
      for (auto& h : p.heaps) gone.push_back(std::move(h));
      p.heaps.clear();
      p.refused = false;
    }
  }
  gone.clear();
  for (auto& c : g_count) c.store(0, std::memory_order_relaxed);
}

}  // namespace detail

}  // namespace larp::gpu::heaps
