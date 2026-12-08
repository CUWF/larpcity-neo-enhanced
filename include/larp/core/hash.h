// larp core: content hashes.
// BLAKE3 (portable implementation) is the identity hash for every persisted
// key (design §5.2: cache keys are content addresses, field-separated so no
// two field lists collide). `fast64` is for in-memory tables only and is
// never persisted.
#pragma once

#include <array>
#include <compare>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

#include "larp/core/base.h"

namespace larp {

struct Key128 {
  u64 lo = 0;
  u64 hi = 0;
  constexpr auto operator<=>(const Key128&) const = default;
};

class Blake3 {
 public:
  Blake3() noexcept;
  Blake3& update(std::span<const u8> bytes) noexcept;
  Blake3& update(const void* p, usize n) noexcept {
    return update(std::span<const u8>(static_cast<const u8*>(p), n));
  }
  template <class T>
    requires std::is_trivially_copyable_v<T>
  Blake3& pod(const T& v) noexcept {
    return update(&v, sizeof(T));
  }
  // Length-prefixed, so ("ab","c") and ("a","bc") differ.
  Blake3& str(std::string_view s) noexcept;

  // Any length of output (the XOF); finishing does not change the state.
  void finish(std::span<u8> out) const noexcept;
  [[nodiscard]] std::array<u8, 32> finish256() const noexcept;
  [[nodiscard]] Key128 finish128() const noexcept;

 private:
  struct ChunkState {
    std::array<u32, 8> cv;
    u64 counter;
    std::array<u8, 64> block;
    u8 block_len;
    u8 blocks_compressed;
  };
  void push_chunk_cv(std::array<u32, 8> cv, u64 total_chunks) noexcept;

  ChunkState chunk_;
  std::array<std::array<u32, 8>, 54> stack_;
  u8 stack_len_ = 0;
};

[[nodiscard]] std::array<u8, 32> blake3_256(std::span<const u8> bytes) noexcept;
[[nodiscard]] Key128 blake3_128(std::span<const u8> bytes) noexcept;

// Fast non-cryptographic 64-bit hash for in-memory tables (wyhash-style
// multiply-fold). Not stable across versions: never persist it.
[[nodiscard]] u64 fast64(std::span<const u8> bytes, u64 seed = 0) noexcept;
[[nodiscard]] constexpr u64 mix64(u64 x) noexcept {  // splitmix64 finaliser
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebULL;
  x ^= x >> 31;
  return x;
}

[[nodiscard]] std::array<char, 32> to_hex(Key128 k) noexcept;
[[nodiscard]] std::optional<Key128> key_from_hex(std::string_view s) noexcept;
[[nodiscard]] std::string_view hex_view(const std::array<char, 32>& h) noexcept;

}  // namespace larp
