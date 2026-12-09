// The address destinations of the reads the storage queues hold, indexed
// (port of larp-hle modules/dstorage/destinations.rs, release 06c7b857).
//
// The streaming pager asks while holding its allocator lock: thousands of
// queued reads are not walked under the storage scheduler's lock for each
// block it tries to reuse. Overlaps, duplicates and adjacent requests are
// distinct; a read stays indexed until its destination has landed.
#pragma once

#include <array>
#include <bit>
#include <map>
#include <optional>
#include <utility>

#include "larp/core/base.h"

namespace larp::hle::dstorage {

class Destinations {
 public:
  using Range = std::optional<std::pair<uptr, usize>>;

  void add(const Range& dest) {
    if (!dest) return;
    const auto [klass, key] = key_of(*dest);
    ++ranges_[klass][key];
    nonempty_ |= u32{1} << klass;
  }

  void remove(const Range& dest) {
    if (!dest) return;
    const auto [klass, key] = key_of(*dest);
    auto& range = ranges_[klass];
    if (const auto it = range.find(key); it != range.end() && --it->second == 0) range.erase(it);
    if (range.empty()) nonempty_ &= ~(u32{1} << klass);
  }

  // Whether an indexed destination meets `[at, at + len)` (a length of 0
  // counts as one byte, on both sides).
  [[nodiscard]] bool meets(uptr at, usize len) const {
    const uptr end = saturating_add(at, len == 0 ? 1 : len);
    for (u32 active = nonempty_; active != 0; active &= active - 1) {
      const usize klass = static_cast<usize>(std::countr_zero(active));
      const usize max_len = (usize{1} << (klass + 1)) - 1;
      const uptr first = at >= max_len - 1 ? at - (max_len - 1) : 0;
      const auto& range = ranges_[klass];
      const auto low = range.lower_bound({first, 0});
      for (auto it = range.lower_bound({end, 0}); it != low;) {
        --it;
        if (at < it->first.second) return true;
      }
    }
    return false;
  }

  [[nodiscard]] bool empty() const noexcept { return nonempty_ == 0; }

 private:
  [[nodiscard]] static uptr saturating_add(uptr a, usize b) noexcept { return a + b < a ? ~uptr{0} : a + b; }

  // The size class (a destination has a u32 byte length; within a class
  // only starts within one maximum length of the query can meet it) and the
  // range's start and end.
  [[nodiscard]] static std::pair<usize, std::pair<uptr, uptr>> key_of(std::pair<uptr, usize> dest) noexcept {
    const usize len = dest.second == 0 ? 1 : dest.second;
    const usize klass = static_cast<usize>(std::bit_width(len) - 1);
    return {klass < 32 ? klass : 31, {dest.first, saturating_add(dest.first, len)}};
  }

  std::array<std::map<std::pair<uptr, uptr>, usize>, 32> ranges_;
  u32 nonempty_ = 0;
};

}  // namespace larp::hle::dstorage
