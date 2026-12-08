#include "larp/gpu/descriptor_record.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>

namespace larp::gpu::descriptor {

Shaped shape_of(bool unordered, const std::array<u32, 14>& resource, const std::array<u32, 16>& desc) noexcept {
  Shaped s{};
  s.shape.unordered = unordered;
  s.shape.resource = resource;
  std::copy_n(desc.begin(), 10, s.shape.rest.begin());
  std::copy_n(desc.begin() + 12, 4, s.shape.rest.begin() + 10);
  s.address = u64{desc[10]} | u64{desc[11]} << 32;
  return s;
}

std::array<u32, 16> desc_of(const Shape& shape, u64 address) noexcept {
  std::array<u32, 16> d{};
  std::copy_n(shape.rest.begin(), 10, d.begin());
  d[10] = static_cast<u32>(address);
  d[11] = static_cast<u32>(address >> 32);
  std::copy_n(shape.rest.begin() + 10, 4, d.begin() + 12);
  return d;
}

u64 shape_hash(const Shape& shape) noexcept {
  u64 h = shape.unordered ? 1 : 0;
  const auto mix = [&](u32 word) {
    h = (h ^ word) * 0x9E37'79B9'7F4A'7C15ull;
    h ^= h >> 29;
  };
  for (const u32 w : shape.resource) mix(w);
  for (const u32 w : shape.rest) mix(w);
  return h;
}

namespace detail {

void* zeroed_pages(usize bytes) noexcept {
  void* p = VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (p == nullptr) std::abort();  // 32 MiB of address space: nothing to go on without it
  return p;
}

void free_pages(void* p) noexcept {
  if (p != nullptr) VirtualFree(p, 0, MEM_RELEASE);
}

}  // namespace detail

ShapeTable<kShapes>& shapes() noexcept {
  static ShapeTable<kShapes> table;  // its index: zero pages, touched as used
  return table;
}

}  // namespace larp::gpu::descriptor
