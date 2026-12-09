// How a descriptor record names its view (port of the record half of
// larp-gpu descriptor.rs). A record is a tag and two words, `i` and
// `generation` (the host keeps them as one 64-bit key per slot). The top two
// bits of `generation` say what the other 62 bits are: 0, entry `i` of the
// view table at that generation; kConstant, a constant buffer view, whole;
// kPlaced, a view of placed memory: its address and the number of its shape;
// kMip, a view of a mip handle: the handle's record bits (mips.rs) in the
// place of the address, and the number of its shape.
//
// Shapes (a placed view without its address) are numbered once and never
// change: ShapeTable keeps them in pages, read with no lock, and finds a
// shape's number through an open-addressing index, also lock-free; only a
// new shape takes the writer's lock.
#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <memory>
#include <mutex>
#include <optional>

#include "larp/core/base.h"

namespace larp::gpu::descriptor {

inline constexpr u32 kKindShift = 30;
// Table generations stay below the kind bits (and above 0).
inline constexpr u32 kGenerations = (u32{1} << kKindShift) - 1;
inline constexpr u32 kConstant = 1, kPlaced = 2, kMip = 3;
// Bits of a constant buffer view's address in its record: any address a
// program can have. The 15 bits above them are its size.
inline constexpr u32 kConstantAddressBits = 47;
// Bits of a placed view's address in its record: placed memory is title
// memory, which lies below 1 TiB. The 22 bits above them number its shape.
inline constexpr u32 kPlacedAddressBits = 40;
inline constexpr usize kShapes = usize{1} << (62 - kPlacedAddressBits);

using Words = std::array<u32, 2>;

// The two record words of the 62 bits `payload` of kind `kind`.
[[nodiscard]] constexpr Words kind_words(u32 kind, u64 payload) noexcept {
  return {static_cast<u32>(payload), kind << kKindShift | static_cast<u32>(payload >> 32)};
}
// The 62 bits two record words carry beside their kind.
[[nodiscard]] constexpr u64 payload(u32 i, u32 generation) noexcept {
  return u64{generation & kGenerations} << 32 | i;
}
[[nodiscard]] constexpr u32 kind_of(u32 generation) noexcept { return generation >> kKindShift; }

// The record words that name the constant buffer view of `size` bytes at
// `address` whole; none if they cannot: an address past 47 bits, or a size of
// 16 KiB or more that is no multiple of 256 or reaches 4 MiB (the size has
// 15 bits: bytes below 16 KiB, else units of 256 bytes). Such a view is a
// table entry.
[[nodiscard]] constexpr std::optional<Words> constant_words(u64 address, u32 size) noexcept {
  if (address >> kConstantAddressBits != 0) return std::nullopt;
  u64 code;
  if (size < (u32{1} << 14))
    code = size;
  else if (size % 256 == 0 && (size >> 8) < (u32{1} << 14))
    code = u64{1} << 14 | (size >> 8);
  else
    return std::nullopt;
  return kind_words(kConstant, code << kConstantAddressBits | address);
}
// The constant buffer view constant_words named: address and size.
struct ConstantView {
  u64 address;
  u32 size;
  friend constexpr bool operator==(const ConstantView&, const ConstantView&) = default;
};
[[nodiscard]] constexpr ConstantView constant_of(u32 i, u32 generation) noexcept {
  const u64 p = payload(i, generation);
  const u32 code = static_cast<u32>(p >> kConstantAddressBits);
  const u32 size = (code >> 14) == 0 ? code : (code & 0x3fff) << 8;
  return {p & ((u64{1} << kConstantAddressBits) - 1), size};
}

// The record words naming the view of placed memory at `address` with shape
// number `shape` (kPlaced), or of a mip handle's record bits (kMip).
[[nodiscard]] constexpr Words placed_words(u32 shape, u64 address) noexcept {
  return kind_words(kPlaced, u64{shape} << kPlacedAddressBits | address);
}
[[nodiscard]] constexpr Words mip_words(u32 shape, u64 record_bits) noexcept {
  return kind_words(kMip, u64{shape} << kPlacedAddressBits | record_bits);
}
// A placed or mip record's shape number and its low 40 bits (the address, or
// the mip handle's record bits).
struct PlacedBits {
  u32 shape;
  u64 bits;
};
[[nodiscard]] constexpr PlacedBits placed_bits(u32 i, u32 generation) noexcept {
  const u64 p = payload(i, generation);
  return {static_cast<u32>(p >> kPlacedAddressBits), p & ((u64{1} << kPlacedAddressBits) - 1)};
}

// A view of placed memory without its address: whether it is unordered
// access, the resource description, and the view's words but the two that
// hold the address (10 and 11).
struct Shape {
  bool unordered = false;
  std::array<u32, 14> resource{};
  std::array<u32, 14> rest{};
  friend bool operator==(const Shape&, const Shape&) = default;
};
// Zeroes struct padding and unused union tail words in a placed view
// description so uninitialized stack bytes from the title do not create
// distinct shapes for identical views.
[[nodiscard]] std::array<u32, 16> normalize_placed_desc(bool unordered, const std::array<u32, 16>& desc) noexcept;
// A placed view's shape and its address, from its 16 description words: the
// resource description as its key (resource.h's placed_desc_key) and the
// view's normalized.
struct Shaped {
  Shape shape;
  u64 address;
};
[[nodiscard]] Shaped shape_of(bool unordered, const std::array<u32, 14>& resource, const std::array<u32, 16>& desc) noexcept;
// The 16 description words of a shape at `address`.
[[nodiscard]] std::array<u32, 16> desc_of(const Shape& shape, u64 address) noexcept;
// A shape's hash: its low bits place it in a thread's own list, its high bits
// in the index.
[[nodiscard]] u64 shape_hash(const Shape& shape) noexcept;

// The shapes by number, in pages made as the numbers reach them, and an
// index from hash to number with twice as many places as shapes (so a search
// ends). Readers take no lock; `number` takes the lock only for a new shape.
namespace detail {
// Zeroed pages the OS commits only as they are touched (VirtualAlloc), for
// the index; freed with free_pages.
[[nodiscard]] void* zeroed_pages(usize bytes) noexcept;
void free_pages(void* p) noexcept;
}  // namespace detail

template <usize Capacity>
class ShapeTable {
  static_assert(std::has_single_bit(Capacity * 2));
  static constexpr usize kPage = Capacity < 1024 ? Capacity : 1024;

 public:
  ShapeTable()
      : index_(static_cast<std::atomic<u32>*>(detail::zeroed_pages(Capacity * 2 * sizeof(std::atomic<u32>)))) {
    static_assert(sizeof(std::atomic<u32>) == 4 && alignof(std::atomic<u32>) == 4);
  }
  ~ShapeTable() { detail::free_pages(index_); }
  ShapeTable(const ShapeTable&) = delete;
  ShapeTable& operator=(const ShapeTable&) = delete;

  // The shape numbered `n`, if there is one.
  [[nodiscard]] const Shape* at(usize n) const noexcept {
    if (n >= Capacity) return nullptr;
    const Page* page = pages_[n / kPage].load(std::memory_order_acquire);
    if (page == nullptr || !page->set[n % kPage].load(std::memory_order_acquire)) return nullptr;
    return &page->shapes[n % kPage];
  }

  // The number of `shape` (hash `h`) if it has one.
  [[nodiscard]] std::optional<u32> find(const Shape& shape, u64 h) const noexcept {
    usize place;
    return indexed(shape, h, place);
  }

  // The number of `shape`, a new one if it has none; none when the table is full.
  std::optional<u32> number(const Shape& shape, u64 h) {
    if (const auto n = find(shape, h)) return n;
    std::lock_guard lock(mu_);
    usize place;
    // Another thread may have numbered it since.
    if (const auto n = indexed(shape, h, place)) return n;
    if (count_ >= Capacity) return std::nullopt;
    const usize at = count_;
    Page* page = pages_[at / kPage].load(std::memory_order_relaxed);
    if (page == nullptr) {
      owned_[at / kPage] = std::make_unique<Page>();
      page = owned_[at / kPage].get();
      pages_[at / kPage].store(page, std::memory_order_release);
    }
    page->shapes[at % kPage] = shape;
    page->set[at % kPage].store(true, std::memory_order_release);
    ++count_;
    index_[place].store(static_cast<u32>(at + 1), std::memory_order_release);
    return static_cast<u32>(at);
  }

  [[nodiscard]] usize size() const {
    std::lock_guard lock(mu_);
    return count_;
  }

 private:
  struct Page {
    std::array<Shape, kPage> shapes{};
    std::array<std::atomic<bool>, kPage> set{};
  };

  std::optional<u32> indexed(const Shape& shape, u64 h, usize& place) const noexcept {
    constexpr u32 kBits = std::countr_zero(Capacity * 2);
    usize i = static_cast<usize>(h >> (64 - kBits));
    for (;;) {
      const u32 n = index_[i].load(std::memory_order_acquire);
      if (n == 0) {
        place = i;
        return std::nullopt;
      }
      if (const Shape* s = at(n - 1); s != nullptr && *s == shape) return n - 1;
      i = (i + 1) % (Capacity * 2);
    }
  }

  mutable std::mutex mu_;
  usize count_ = 0;
  std::array<std::atomic<Page*>, Capacity / kPage> pages_{};
  std::array<std::unique_ptr<Page>, Capacity / kPage> owned_{};
  // Capacity * 2 places; zero pages read as empty places.
  std::atomic<u32>* index_;
};

// The layer's shapes (2^22 of them; the index is 32 MiB of zero pages, taken
// from the OS only as places are used).
[[nodiscard]] ShapeTable<kShapes>& shapes() noexcept;

}  // namespace larp::gpu::descriptor
