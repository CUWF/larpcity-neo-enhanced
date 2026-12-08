#include "larp/core/hash.h"

#include <bit>
#include <cstring>

namespace larp {

namespace {

constexpr std::array<u32, 8> kIv = {0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
                                    0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19};
constexpr std::array<u8, 16> kPerm = {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8};
constexpr u32 kChunkStart = 1, kChunkEnd = 2, kParent = 4, kRoot = 8;
constexpr usize kBlockLen = 64, kChunkLen = 1024;

inline u32 load32(const u8* p) noexcept {
  u32 v;
  std::memcpy(&v, p, 4);
  if constexpr (std::endian::native == std::endian::big) v = std::byteswap(v);
  return v;
}

inline void g(std::array<u32, 16>& s, int a, int b, int c, int d, u32 mx, u32 my) noexcept {
  s[a] = s[a] + s[b] + mx;
  s[d] = std::rotr(s[d] ^ s[a], 16);
  s[c] = s[c] + s[d];
  s[b] = std::rotr(s[b] ^ s[c], 12);
  s[a] = s[a] + s[b] + my;
  s[d] = std::rotr(s[d] ^ s[a], 8);
  s[c] = s[c] + s[d];
  s[b] = std::rotr(s[b] ^ s[c], 7);
}

std::array<u32, 16> compress(const std::array<u32, 8>& cv, const std::array<u32, 16>& block_words, u64 counter,
                             u32 block_len, u32 flags) noexcept {
  std::array<u32, 16> s = {cv[0],  cv[1],  cv[2],  cv[3],  cv[4],  cv[5],
                           cv[6],  cv[7],  kIv[0], kIv[1], kIv[2], kIv[3],
                           static_cast<u32>(counter), static_cast<u32>(counter >> 32), block_len, flags};
  std::array<u32, 16> m = block_words;
  for (int round = 0; round < 7; ++round) {
    g(s, 0, 4, 8, 12, m[0], m[1]);
    g(s, 1, 5, 9, 13, m[2], m[3]);
    g(s, 2, 6, 10, 14, m[4], m[5]);
    g(s, 3, 7, 11, 15, m[6], m[7]);
    g(s, 0, 5, 10, 15, m[8], m[9]);
    g(s, 1, 6, 11, 12, m[10], m[11]);
    g(s, 2, 7, 8, 13, m[12], m[13]);
    g(s, 3, 4, 9, 14, m[14], m[15]);
    if (round < 6) {
      std::array<u32, 16> p;
      for (int i = 0; i < 16; ++i) p[i] = m[kPerm[i]];
      m = p;
    }
  }
  for (int i = 0; i < 8; ++i) {
    s[i] ^= s[i + 8];
    s[i + 8] ^= cv[i];
  }
  return s;
}

std::array<u32, 16> words(const u8* block) noexcept {
  std::array<u32, 16> w;
  for (int i = 0; i < 16; ++i) w[i] = load32(block + 4 * i);
  return w;
}

std::array<u32, 8> first8(const std::array<u32, 16>& s) noexcept {
  std::array<u32, 8> o;
  std::memcpy(o.data(), s.data(), 32);
  return o;
}

// An output node: enough to make the chaining value or the root bytes.
struct Output {
  std::array<u32, 8> cv;
  std::array<u32, 16> block;
  u64 counter;
  u32 block_len;
  u32 flags;

  std::array<u32, 8> chaining_value() const noexcept { return first8(compress(cv, block, counter, block_len, flags)); }

  void root_bytes(std::span<u8> out) const noexcept {
    u64 n = 0;
    usize at = 0;
    while (at < out.size()) {
      const auto s = compress(cv, block, n++, block_len, flags | kRoot);
      for (int i = 0; i < 16 && at < out.size(); ++i) {
        u32 w = s[i];
        for (int b = 0; b < 4 && at < out.size(); ++b) {
          out[at++] = static_cast<u8>(w);
          w >>= 8;
        }
      }
    }
  }
};

Output parent_output(const std::array<u32, 8>& left, const std::array<u32, 8>& right) noexcept {
  std::array<u32, 16> block;
  std::memcpy(block.data(), left.data(), 32);
  std::memcpy(block.data() + 8, right.data(), 32);
  return Output{kIv, block, 0, kBlockLen, kParent};
}

}  // namespace

Blake3::Blake3() noexcept : chunk_{kIv, 0, {}, 0, 0} {}

void Blake3::push_chunk_cv(std::array<u32, 8> cv, u64 total_chunks) noexcept {
  // Merge completed subtrees: one parent per trailing zero bit of the count.
  while ((total_chunks & 1) == 0) {
    cv = parent_output(stack_[--stack_len_], cv).chaining_value();
    total_chunks >>= 1;
  }
  stack_[stack_len_++] = cv;
}

Blake3& Blake3::update(std::span<const u8> in) noexcept {
  const u8* p = in.data();
  usize n = in.size();
  while (n > 0) {
    // A full chunk with more input after it is finished (never the root).
    const usize chunk_used = usize{chunk_.blocks_compressed} * kBlockLen + chunk_.block_len;
    if (chunk_used == kChunkLen) {
      const u32 start = chunk_.blocks_compressed == 0 ? kChunkStart : 0;
      const Output o{chunk_.cv, words(chunk_.block.data()), chunk_.counter, chunk_.block_len,
                     start | kChunkEnd};
      const u64 total = chunk_.counter + 1;
      push_chunk_cv(o.chaining_value(), total);
      chunk_ = ChunkState{kIv, total, {}, 0, 0};
    }
    // Within the chunk: compress a full block only when more input follows.
    if (chunk_.block_len == kBlockLen) {
      const u32 start = chunk_.blocks_compressed == 0 ? kChunkStart : 0;
      chunk_.cv = first8(compress(chunk_.cv, words(chunk_.block.data()), chunk_.counter, kBlockLen, start));
      ++chunk_.blocks_compressed;
      chunk_.block_len = 0;
      chunk_.block = {};
    }
    const usize room_chunk = kChunkLen - (usize{chunk_.blocks_compressed} * kBlockLen + chunk_.block_len);
    usize take = kBlockLen - chunk_.block_len;
    if (take > room_chunk) take = room_chunk;
    if (take > n) take = n;
    std::memcpy(chunk_.block.data() + chunk_.block_len, p, take);
    chunk_.block_len = static_cast<u8>(chunk_.block_len + take);
    p += take;
    n -= take;
  }
  return *this;
}

Blake3& Blake3::str(std::string_view s) noexcept {
  const u64 len = s.size();
  pod(len);
  return update(s.data(), s.size());
}

void Blake3::finish(std::span<u8> out) const noexcept {
  const u32 start = chunk_.blocks_compressed == 0 ? kChunkStart : 0;
  Output o{chunk_.cv, words(chunk_.block.data()), chunk_.counter, chunk_.block_len, start | kChunkEnd};
  for (int i = stack_len_ - 1; i >= 0; --i) o = parent_output(stack_[i], o.chaining_value());
  o.root_bytes(out);
}

std::array<u8, 32> Blake3::finish256() const noexcept {
  std::array<u8, 32> out;
  finish(out);
  return out;
}

Key128 Blake3::finish128() const noexcept {
  std::array<u8, 16> b;
  finish(b);
  Key128 k;
  std::memcpy(&k.lo, b.data(), 8);
  std::memcpy(&k.hi, b.data() + 8, 8);
  return k;
}

std::array<u8, 32> blake3_256(std::span<const u8> bytes) noexcept { return Blake3().update(bytes).finish256(); }
Key128 blake3_128(std::span<const u8> bytes) noexcept { return Blake3().update(bytes).finish128(); }

u64 fast64(std::span<const u8> bytes, u64 seed) noexcept {
  constexpr u64 k0 = 0xa0761d6478bd642fULL, k1 = 0xe7037ed1a0b428dbULL;
  auto mum = [](u64 a, u64 b) noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
    u64 hi;
    const u64 lo = _umul128(a, b, &hi);
    return lo ^ hi;
#else
    const unsigned __int128 r = static_cast<unsigned __int128>(a) * b;
    return static_cast<u64>(r) ^ static_cast<u64>(r >> 64);
#endif
  };
  const u8* p = bytes.data();
  usize n = bytes.size();
  u64 h = seed ^ mum(seed ^ k0, n ^ k1);
  while (n >= 16) {
    u64 a, b;
    std::memcpy(&a, p, 8);
    std::memcpy(&b, p + 8, 8);
    h = mum(a ^ k1 ^ h, b ^ k0);
    p += 16;
    n -= 16;
  }
  u64 a = 0, b = 0;
  if (n >= 8) {
    std::memcpy(&a, p, 8);
    std::memcpy(&b, p + n - 8, 8);
  } else if (n > 0) {
    std::memcpy(&a, p, n);
  }
  return mix64(mum(a ^ k1 ^ h, b ^ k0 ^ bytes.size()));
}

std::array<char, 32> to_hex(Key128 k) noexcept {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::array<char, 32> out;
  u8 b[16];
  std::memcpy(b, &k.lo, 8);
  std::memcpy(b + 8, &k.hi, 8);
  for (int i = 0; i < 16; ++i) {
    out[2 * i] = kDigits[b[i] >> 4];
    out[2 * i + 1] = kDigits[b[i] & 15];
  }
  return out;
}

std::string_view hex_view(const std::array<char, 32>& h) noexcept { return {h.data(), h.size()}; }

std::optional<Key128> key_from_hex(std::string_view s) noexcept {
  if (s.size() != 32) return std::nullopt;
  u8 b[16];
  for (int i = 0; i < 16; ++i) {
    auto nib = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      if (c >= 'A' && c <= 'F') return c - 'A' + 10;
      return -1;
    };
    const int h = nib(s[2 * i]), l = nib(s[2 * i + 1]);
    if (h < 0 || l < 0) return std::nullopt;
    b[i] = static_cast<u8>(h << 4 | l);
  }
  Key128 k;
  std::memcpy(&k.lo, b, 8);
  std::memcpy(&k.hi, b + 8, 8);
  return k;
}

}  // namespace larp
