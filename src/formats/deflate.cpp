#include "larp/formats/deflate.h"

#include <algorithm>
#include <array>

namespace larp::deflate {
namespace {

constexpr int kMaxBits = 15;
constexpr int kFastBits = 9;

// LSB-first bit reader over the packed bytes.
struct Bits {
  std::span<const u8> in;
  usize pos = 0;
  u64 buf = 0;
  int cnt = 0;

  void refill() noexcept {
    while (cnt <= 56 && pos < in.size()) {
      buf |= static_cast<u64>(in[pos++]) << cnt;
      cnt += 8;
    }
  }
  [[nodiscard]] std::optional<u32> get(int n) noexcept {
    if (n == 0) return 0u;
    if (cnt < n) refill();
    if (cnt < n) return std::nullopt;
    const u32 v = static_cast<u32>(buf & ((u64{1} << n) - 1));
    buf >>= n;
    cnt -= n;
    return v;
  }
  void align() noexcept {
    const int drop = cnt % 8;
    buf >>= drop;
    cnt -= drop;
  }
};

enum class Kind { Codes, Lens, Dists };

struct FastEntry {
  u16 sym;
  u8 len;  // 0: not in the fast table (longer code, or unused bits)
};

struct Huff {
  std::array<u16, kMaxBits + 1> count{};
  std::array<u16, 288> sym{};
  std::array<FastEntry, 1u << kFastBits> fast{};
};

[[nodiscard]] u32 reverse(u32 code, int len) noexcept {
  u32 r = 0;
  for (int i = 0; i < len; ++i) {
    r = (r << 1) | (code & 1);
    code >>= 1;
  }
  return r;
}

// Builds the canonical code; false where zlib's inflate_table fails.
[[nodiscard]] bool build(Huff& h, const u8* lens, usize n, Kind kind) noexcept {
  h.count.fill(0);
  h.fast.fill(FastEntry{0, 0});
  for (usize i = 0; i < n; ++i) ++h.count[lens[i]];
  int max = kMaxBits;
  while (max > 0 && h.count[static_cast<usize>(max)] == 0) --max;
  if (max == 0) return true;  // no symbols: accepted, any decode fails
  int left = 1;
  for (int len = 1; len <= kMaxBits; ++len) {
    left <<= 1;
    left -= h.count[static_cast<usize>(len)];
    if (left < 0) return false;  // over-subscribed
  }
  if (left > 0 && (kind == Kind::Codes || max != 1)) return false;  // incomplete
  std::array<u16, kMaxBits + 2> offs{};
  for (int len = 1; len <= kMaxBits; ++len)
    offs[static_cast<usize>(len) + 1] =
        static_cast<u16>(offs[static_cast<usize>(len)] + h.count[static_cast<usize>(len)]);
  std::array<u32, kMaxBits + 2> next{};
  // Canonical first codes (RFC 1951 3.2.2), with count[0] treated as 0.
  u32 code = 0;
  for (int len = 1; len <= kMaxBits; ++len) {
    code = (code + (len > 1 ? h.count[static_cast<usize>(len) - 1] : 0u)) << 1;
    next[static_cast<usize>(len)] = code;
  }
  for (usize s = 0; s < n; ++s) {
    const u8 l = lens[s];
    if (l == 0) continue;
    h.sym[offs[l]++] = static_cast<u16>(s);
    const u32 c = next[l]++;
    if (l <= kFastBits) {
      for (u32 k = reverse(c, l); k < (1u << kFastBits); k += 1u << l)
        h.fast[k] = FastEntry{static_cast<u16>(s), l};
    }
  }
  return true;
}

[[nodiscard]] std::optional<u32> decode(Bits& b, const Huff& h) noexcept {
  if (b.cnt < kMaxBits) b.refill();
  const FastEntry e = h.fast[b.buf & ((1u << kFastBits) - 1)];
  if (e.len != 0 && e.len <= b.cnt) {
    b.buf >>= e.len;
    b.cnt -= e.len;
    return e.sym;
  }
  // Canonical walk, one bit at a time (puff.c).
  int code = 0, first = 0, index = 0;
  for (int len = 1; len <= kMaxBits; ++len) {
    if (len > b.cnt) return std::nullopt;
    code |= static_cast<int>((b.buf >> (len - 1)) & 1);
    const int count = h.count[static_cast<usize>(len)];
    if (code - count < first) {
      b.buf >>= len;
      b.cnt -= len;
      return h.sym[static_cast<usize>(index + (code - first))];
    }
    index += count;
    first += count;
    first <<= 1;
    code <<= 1;
  }
  return std::nullopt;
}

constexpr std::array<u16, 29> kLenBase{3,  4,  5,  6,  7,  8,  9,  10, 11,  13,
                                       15, 17, 19, 23, 27, 31, 35, 43, 51,  59,
                                       67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::array<u8, 29> kLenExtra{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                       2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::array<u16, 30> kDistBase{1,    2,    3,    4,    5,    7,     9,     13,
                                        17,   25,   33,   49,   65,   97,    129,   193,
                                        257,  385,  513,  769,  1025, 1537,  2049,  3073,
                                        4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::array<u8, 30> kDistExtra{0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
constexpr std::array<u8, 19> kClOrder{16, 17, 18, 0, 8, 7, 9, 6, 10, 5,
                                      11, 4,  12, 3, 13, 2, 14, 1, 15};

[[nodiscard]] bool codes(Bits& b, const Huff& lit, const Huff& dist, std::vector<u8>& out,
                         usize expected) {
  for (;;) {
    const auto s = decode(b, lit);
    if (!s) return false;
    if (*s < 256) {
      if (out.size() >= expected) return false;
      out.push_back(static_cast<u8>(*s));
      continue;
    }
    if (*s == 256) return true;
    const u32 li = *s - 257;
    if (li >= 29) return false;
    const auto le = b.get(kLenExtra[li]);
    if (!le) return false;
    const usize len = kLenBase[li] + *le;
    const auto d = decode(b, dist);
    if (!d || *d >= 30) return false;
    const auto de = b.get(kDistExtra[*d]);
    if (!de) return false;
    const usize distance = kDistBase[*d] + *de;
    if (distance > out.size()) return false;
    if (expected - out.size() < len) return false;
    const usize from = out.size() - distance;
    for (usize k = 0; k < len; ++k) out.push_back(out[from + k]);
  }
}

}  // namespace

namespace {

// Decodes a raw DEFLATE stream into `out`, never past `expected` bytes (more
// is an error); the packed bytes used, up to the end of the final block's
// last byte, once it ends.
std::optional<usize> raw(std::span<const u8> packed, usize expected, std::vector<u8>& out) {
  out.reserve(std::min(expected, std::max<usize>(packed.size() * 4, 4096)));
  Bits b{packed};
  Huff lit, dist;
  std::array<u8, 320> lens{};
  for (;;) {
    const auto hdr = b.get(3);
    if (!hdr) return std::nullopt;
    const bool last = (*hdr & 1) != 0;
    const u32 type = *hdr >> 1;
    if (type == 0) {
      b.align();
      const auto len = b.get(16);
      const auto nlen = b.get(16);
      if (!len || !nlen || *len != (~*nlen & 0xffffu)) return std::nullopt;
      if (expected - out.size() < *len) return std::nullopt;
      for (u32 k = 0; k < *len; ++k) {
        const auto byte = b.get(8);
        if (!byte) return std::nullopt;
        out.push_back(static_cast<u8>(*byte));
      }
    } else if (type == 1) {
      std::fill_n(lens.begin(), 144, u8{8});
      std::fill_n(lens.begin() + 144, 112, u8{9});
      std::fill_n(lens.begin() + 256, 24, u8{7});
      std::fill_n(lens.begin() + 280, 8, u8{8});
      if (!build(lit, lens.data(), 288, Kind::Lens)) return std::nullopt;
      std::fill_n(lens.begin(), 32, u8{5});
      if (!build(dist, lens.data(), 32, Kind::Dists)) return std::nullopt;
      if (!codes(b, lit, dist, out, expected)) return std::nullopt;
    } else if (type == 2) {
      const auto hl = b.get(5), hd = b.get(5), hc = b.get(4);
      if (!hl || !hd || !hc) return std::nullopt;
      const usize nlen = *hl + 257, ndist = *hd + 1, ncode = *hc + 4;
      if (nlen > 286 || ndist > 30) return std::nullopt;
      std::array<u8, 19> cl{};
      for (usize k = 0; k < ncode; ++k) {
        const auto v = b.get(3);
        if (!v) return std::nullopt;
        cl[kClOrder[k]] = static_cast<u8>(*v);
      }
      Huff clh;
      if (!build(clh, cl.data(), 19, Kind::Codes)) return std::nullopt;
      usize have = 0;
      while (have < nlen + ndist) {
        const auto s = decode(b, clh);
        if (!s) return std::nullopt;
        if (*s < 16) {
          lens[have++] = static_cast<u8>(*s);
          continue;
        }
        u8 val = 0;
        u32 rep = 0;
        if (*s == 16) {
          if (have == 0) return std::nullopt;
          val = lens[have - 1];
          const auto e = b.get(2);
          if (!e) return std::nullopt;
          rep = 3 + *e;
        } else if (*s == 17) {
          const auto e = b.get(3);
          if (!e) return std::nullopt;
          rep = 3 + *e;
        } else {
          const auto e = b.get(7);
          if (!e) return std::nullopt;
          rep = 11 + *e;
        }
        if (have + rep > nlen + ndist) return std::nullopt;
        for (u32 k = 0; k < rep; ++k) lens[have++] = val;
      }
      if (lens[256] == 0) return std::nullopt;  // missing end-of-block
      if (!build(lit, lens.data(), nlen, Kind::Lens)) return std::nullopt;
      if (!build(dist, lens.data() + nlen, ndist, Kind::Dists)) return std::nullopt;
      if (!codes(b, lit, dist, out, expected)) return std::nullopt;
    } else {
      return std::nullopt;
    }
    if (last) return b.pos - static_cast<usize>(b.cnt / 8);
  }
}

constexpr u32 adler32(std::span<const u8> bytes) noexcept {
  u32 a = 1, s = 0;
  usize i = 0;
  while (i < bytes.size()) {
    const usize n = std::min<usize>(bytes.size() - i, 5552);  // zlib's NMAX
    for (usize k = 0; k < n; ++k) {
      a += bytes[i + k];
      s += a;
    }
    a %= 65521;
    s %= 65521;
    i += n;
  }
  return (s << 16) | a;
}

}  // namespace

std::optional<std::vector<u8>> inflate_exact(std::span<const u8> packed, usize expected) {
  std::vector<u8> out;
  if (!raw(packed, expected, out) || out.size() != expected) return std::nullopt;
  return out;
}

std::optional<usize> zlib_inflate(std::span<const u8> stream, std::span<u8> out) {
  // The header (RFC 1950) as zlib checks it with a 15-bit window: a
  // multiple of 31, method 8, a window of at most 32 KiB, no preset
  // dictionary (zlib asks for one; nothing gives it).
  if (stream.size() < 2) return std::nullopt;
  const u32 cmf = stream[0], flg = stream[1];
  if ((cmf * 256 + flg) % 31 != 0 || (cmf & 15) != 8 || (cmf >> 4) > 7 || (flg & 0x20) != 0) return std::nullopt;
  std::vector<u8> bytes;
  const auto used = raw(stream.subspan(2), out.size(), bytes);
  if (!used) return std::nullopt;
  const usize at = 2 + *used;
  if (stream.size() - at < 4) return std::nullopt;
  const u32 want = u32{stream[at]} << 24 | u32{stream[at + 1]} << 16 | u32{stream[at + 2]} << 8 | stream[at + 3];
  if (adler32(bytes) != want) return std::nullopt;
  std::copy(bytes.begin(), bytes.end(), out.begin());
  return bytes.size();
}

}  // namespace larp::deflate
