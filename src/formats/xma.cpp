// XMA2 / WMA Pro frame decoder. See include/larp/formats/xma.h.
//
// The frame decoder follows FFmpeg's `wmaprodec.c` (LGPL-2.1-or-later, used
// under GPL-3.0-or-later) restricted to what XMA needs: at most two
// channels, four subframe sizes (512 down to 128), no LFE channel.
//
// This is a 1:1 port of the Rust decoder (xma.rs as released, commit
// 06c7b857). The floating point code keeps the
// exact operation order and operand types (float = f32, double = f64) of the
// original; do not "simplify" it. Every error is Errc::Malformed; the Rust
// message is kept as a comment at each return.

#include "larp/formats/xma.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

// No fused multiply-add: results must match the reference bit for bit.
// (GCC has no pragma for this; build with -ffp-contract=off there.)
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

namespace larp::xma {

namespace {

constexpr usize kPacketBits = kPacketBytes * 8;
constexpr usize kHeaderBits = 32;
constexpr u32 kLengthBits = 15;
// 512 >> 2: the smallest subframe.
constexpr usize kMinSubframe = kSubframeSamples;

using detail::kBlockSizes;
using detail::kMaxBands;
using detail::kMaxSubframes;

struct SymLen {
  u16 sym;
  u8 len;
};

#include "xma_tables.inc"

// Rust release integer arithmetic wraps; these do the same without UB.
constexpr i32 wadd(i32 a, i32 b) noexcept {
  return static_cast<i32>(static_cast<u32>(a) + static_cast<u32>(b));
}
constexpr i32 wsub(i32 a, i32 b) noexcept {
  return static_cast<i32>(static_cast<u32>(a) - static_cast<u32>(b));
}
constexpr i32 wmul(i32 a, i32 b) noexcept {
  return static_cast<i32>(static_cast<u32>(a) * static_cast<u32>(b));
}
constexpr i32 wneg(i32 a) noexcept { return static_cast<i32>(u32{0} - static_cast<u32>(a)); }

// Rust `f64 as f32`: round to nearest even, overflow to infinity, NaN stays
// NaN. Spelled out so that no out-of-range conversion is left to the
// implementation.
float f64_to_f32(double v) noexcept {
  constexpr double kMax = static_cast<double>(std::numeric_limits<float>::max());
  // Halfway between FLT_MAX and 2^128; the tie rounds to even, i.e. infinity.
  constexpr double kHalfway = 0x1.ffffffp+127;
  if (v > kMax) {
    return v >= kHalfway ? std::numeric_limits<float>::infinity()
                         : std::numeric_limits<float>::max();
  }
  if (v < -kMax) {
    return v <= -kHalfway ? -std::numeric_limits<float>::infinity()
                          : -std::numeric_limits<float>::max();
  }
  return static_cast<float>(v);
}

// Rust: (v * 32768.0).round().clamp(-32768.0, 32767.0) as i16.
// round() is half away from zero; clamp keeps NaN; `as i16` maps NaN to 0.
i16 to_i16(float v) noexcept {
  float r = std::round(v * 32768.0f);
  if (std::isnan(r)) return 0;
  if (r < -32768.0f) r = -32768.0f;
  if (r > 32767.0f) r = 32767.0f;
  return static_cast<i16>(r);
}

// Packets.

// Bit positions in a buffer of packets, skipping each packet's header and
// the packets of other streams.
struct Cursor {
  std::span<const u8> data;
  usize pos;

  std::optional<u32> bit() noexcept {
    if (pos % kPacketBits == 0) {
      // Leaving a packet: jump over the other streams' packets.
      const usize previous = pos / kPacketBits;
      if (previous > 0) {
        const std::optional<Packet> p = packet(data, previous - 1);
        if (!p) return std::nullopt;
        pos = (previous + static_cast<usize>(p->skip)) * kPacketBits;
      }
      pos += kHeaderBits;
    }
    const usize at = pos / 8;
    if (at >= data.size()) return std::nullopt;
    const u32 byte = data[at];
    const u32 bit = (byte >> static_cast<u32>(7 - pos % 8)) & 1u;
    pos += 1;
    return bit;
  }

  std::optional<u32> bits(u32 n) noexcept {
    if (n == 0) return 0;
    // Inside one packet's payload the bits are read at once.
    const usize in_packet = pos % kPacketBits;
    if (n <= 24 && in_packet > 0 && in_packet + n <= kPacketBits && (pos >> 3) <= data.size() &&
        data.size() - (pos >> 3) >= 4) {
      const u8* c = data.data() + (pos >> 3);
      const u32 raw = (u32{c[0]} << 24) | (u32{c[1]} << 16) | (u32{c[2]} << 8) | u32{c[3]};
      const u32 shift = static_cast<u32>(pos & 7);
      pos += n;
      return (raw << shift) >> (32 - n);
    }
    u32 v = 0;
    for (u32 i = 0; i < n; ++i) {
      const std::optional<u32> b = bit();
      if (!b) return std::nullopt;
      v = (v << 1) | *b;
    }
    return v;
  }
};

// Where the frame after the one at `start`..`end` begins: right after it,
// unless it was the last frame to begin in its packet and the rest of that
// packet is padding.
std::optional<usize> next_frame(std::span<const u8> data, usize start, usize end) noexcept {
  const usize index = start / kPacketBits;
  const std::optional<Packet> header = packet(data, index);
  if (!header) return std::nullopt;
  usize at = index * kPacketBits + kHeaderBits + static_cast<usize>(header->first_frame_bit);
  u32 number = 0;
  const usize packet_end = (index + 1) * kPacketBits;
  while (at < start) {
    usize bits;
    if (at + kLengthBits <= packet_end && (at >> 3) <= data.size() && data.size() - (at >> 3) >= 4) {
      const u8* c = data.data() + (at >> 3);
      const u32 raw = (u32{c[0]} << 24) | (u32{c[1]} << 16) | (u32{c[2]} << 8) | u32{c[3]};
      bits = (raw << static_cast<u32>(at & 7)) >> (32 - kLengthBits);
    } else {
      Cursor cursor{data, at};
      const std::optional<u32> len = cursor.bits(kLengthBits);
      if (!len) return std::nullopt;
      bits = *len;
    }
    // The same rule as `read_frame_into`: a length that does not cover its
    // own field is not a frame, and `0x7fff` is the end-of-packet sentinel.
    // A zero length would never move `at`, so a damaged packet would loop
    // here for good.
    if (bits <= kLengthBits || bits == 0x7fff) return std::nullopt;
    at += bits;
    number += 1;
  }
  const bool last = number + 1 >= header->frames;
  const usize end_packet = end / kPacketBits;
  // A frame that ends in a packet where no frame begins (the tail of a
  // frame that crossed packets, then padding) is the last one before the
  // next packet that has frames.
  bool ends_in_packet_without_frames = false;
  if (end_packet != index && end % kPacketBits != 0) {
    const std::optional<Packet> p = packet(data, end_packet);
    if (!p) return std::nullopt;
    ends_in_packet_without_frames = p->frames == 0;
  }
  if (end % kPacketBits == 0 || (last && end_packet == index) || ends_in_packet_without_frames) {
    // The next frame begins in the next packet of this stream that has one;
    // a packet with none (a frame spans all of it) holds no start.
    // `end` is past the frame's length field, so `end - 1` does not wrap.
    const usize last_packet = (end - 1) / kPacketBits;
    usize skip;
    if (last_packet == index) {
      skip = header->skip;
    } else {
      const std::optional<Packet> p = packet(data, last_packet);
      if (!p) return std::nullopt;
      skip = p->skip;
    }
    usize next = last_packet + 1 + skip;
    std::optional<Packet> next_header = packet(data, next);
    if (!next_header) return std::nullopt;
    while (next_header->frames == 0) {
      next += 1 + static_cast<usize>(next_header->skip);
      next_header = packet(data, next);
      if (!next_header) return std::nullopt;
    }
    end = next * kPacketBits + kHeaderBits + static_cast<usize>(next_header->first_frame_bit);
  }
  if (end / 8 < data.size()) return end;
  return std::nullopt;
}

}  // namespace

std::optional<Packet> packet(std::span<const u8> data, usize index) noexcept {
  if (index > std::numeric_limits<usize>::max() / kPacketBytes) return std::nullopt;
  const usize start = index * kPacketBytes;
  if (start > data.size()) return std::nullopt;
  if (data.size() - start < 4) return std::nullopt;
  const u32 h = (static_cast<u32>(data[start]) << 24) | (static_cast<u32>(data[start + 1]) << 16) |
                (static_cast<u32>(data[start + 2]) << 8) | static_cast<u32>(data[start + 3]);
  return Packet{h >> 26, (h >> 11) & 0x7fffu, h & 0xffu};
}

std::optional<FrameMeta> read_frame_into(std::span<const u8> data, usize start, std::vector<u8>& out) {
  out.clear();
  Cursor cursor{data, start};
  const std::optional<u32> len = cursor.bits(kLengthBits);
  if (!len) return std::nullopt;
  const usize bits = *len;
  if (bits <= kLengthBits || bits == 0x7fff) return std::nullopt;
  out.reserve((bits + 7) / 8);
  cursor = Cursor{data, start};
  // Whole bytes, a packet's payload at a time.
  usize rem_bytes = bits / 8;
  while (rem_bytes > 0) {
    if (cursor.pos % kPacketBits == 0) {
      const usize previous = cursor.pos / kPacketBits;
      if (previous > 0) {
        const std::optional<Packet> p = packet(data, previous - 1);
        if (!p) return std::nullopt;
        cursor.pos = (previous + static_cast<usize>(p->skip)) * kPacketBits;
      }
      cursor.pos += kHeaderBits;
    }
    const usize in_packet = cursor.pos % kPacketBits;
    const usize avail_bytes = (kPacketBits - in_packet) / 8;
    if (avail_bytes == 0) {
      const std::optional<u32> byte = cursor.bits(8);
      if (!byte) return std::nullopt;
      out.push_back(static_cast<u8>(*byte));
      rem_bytes -= 1;
      continue;
    }
    const usize n = std::min(rem_bytes, avail_bytes);
    const usize at = cursor.pos / 8;
    const u32 shift = static_cast<u32>(cursor.pos & 7);
    const usize span = shift == 0 ? n : n + 1;
    if (at > data.size() || span > data.size() - at) return std::nullopt;
    const u8* src = data.data() + at;
    if (shift == 0) {
      out.insert(out.end(), src, src + n);
    } else {
      const u32 rshift = 8 - shift;
      for (usize i = 0; i < n; ++i) {
        out.push_back(static_cast<u8>((u32{src[i]} << shift) | (u32{src[i + 1]} >> rshift)));
      }
    }
    cursor.pos += n * 8;
    rem_bytes -= n;
  }
  const u32 tail = static_cast<u32>(bits % 8);
  if (tail != 0) {
    const std::optional<u32> v = cursor.bits(tail);
    if (!v) return std::nullopt;
    out.push_back(static_cast<u8>(*v << (8 - tail)));
  }
  const usize end = cursor.pos;
  return FrameMeta{bits, start, next_frame(data, start, end)};
}

std::optional<Frame> read_frame(std::span<const u8> data, usize start) {
  std::vector<u8> out;
  const std::optional<FrameMeta> meta = read_frame_into(data, start, out);
  if (!meta) return std::nullopt;
  Frame frame;
  frame.data = std::move(out);
  frame.bits = meta->bits;
  frame.start = meta->start;
  frame.next = meta->next;
  return frame;
}

// Bitstream reading inside a frame.

namespace detail {

struct Bits {
  std::span<const u8> data;
  usize pos;
  usize end;

  [[nodiscard]] u32 peek32() const noexcept {
    u64 v = 0;
    const usize byte = pos / 8;
    for (usize i = 0; i < 5; ++i) {
      const usize at = byte + i;
      const u64 x = at < data.size() ? static_cast<u64>(data[at]) : u64{0};
      v = (v << 8) | x;
    }
    return static_cast<u32>((v << static_cast<u32>(24 + pos % 8)) >> 32);
  }

  // n is at most 31 everywhere; the mask mirrors Rust's release shift.
  u32 read(u32 n) noexcept {
    if (n == 0) return 0;
    const u32 v = peek32() >> ((32u - n) & 31u);
    pos += n;
    return v;
  }

  bool bit() noexcept { return read(1) != 0; }

  i32 read_signed(u32 n) noexcept {
    const u32 shift = (32u - n) & 31u;
    return static_cast<i32>(read(n) << shift) >> shift;
  }

  [[nodiscard]] usize consumed() const noexcept { return pos; }

  [[nodiscard]] bool overread() const noexcept { return pos > end; }
};

}  // namespace detail

namespace {

using detail::Bits;
using detail::Channel;

// A prefix code built like FFmpeg's `ff_vlc_init_from_lengths`: codes are
// handed out in table order, each the next free one of its length.
// Left-aligned code, length, symbol; sorted by code.
struct VlcEntry {
  u32 code;
  u8 len;
  i32 symbol;
};

template <usize N>
using Vlc = std::array<VlcEntry, N>;

template <usize N>
constexpr Vlc<N> vlc_pairs(const std::array<SymLen, N>& t, i32 offset) noexcept {
  Vlc<N> out{};
  u64 code = 0;
  for (usize i = 0; i < N; ++i) {
    out[i] = VlcEntry{static_cast<u32>(code), t[i].len, static_cast<i32>(t[i].sym) + offset};
    code += u64{1} << (32u - static_cast<u32>(t[i].len));
  }
  return out;
}

template <usize N>
constexpr Vlc<N> vlc_split(const std::array<u16, N>& syms, const std::array<u8, N>& lens,
                           i32 offset) noexcept {
  Vlc<N> out{};
  u64 code = 0;
  for (usize i = 0; i < N; ++i) {
    out[i] = VlcEntry{static_cast<u32>(code), lens[i], static_cast<i32>(syms[i]) + offset};
    code += u64{1} << (32u - static_cast<u32>(lens[i]));
  }
  return out;
}

i32 vlc_read(std::span<const VlcEntry> codes, Bits& bits) noexcept {
  const u32 v = bits.peek32();
  // partition_point(|c| c.0 <= v): the number of codes not above v.
  usize lo = 0;
  usize hi = codes.size();
  while (lo < hi) {
    const usize mid = lo + (hi - lo) / 2;
    if (codes[mid].code <= v) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  // The first code is 0, so lo >= 1.
  const VlcEntry& e = codes[lo - 1];
  bits.pos += e.len;
  return e.symbol;
}

struct Codes {
  Vlc<121> scale;
  Vlc<120> scale_rl;
  Vlc<272> coef0;
  Vlc<244> coef1;
  Vlc<127> vec4;
  Vlc<137> vec2;
  Vlc<101> vec1;
};

const Codes& codes() noexcept {
  static const Codes kCodes = {
      vlc_pairs(kScale, -60),
      vlc_pairs(kScaleRl, 0),
      vlc_split(kCoef0Syms, kCoef0Lens, 0),
      vlc_pairs(kCoef1, 0),
      vlc_split(kVec4Syms, kVec4Lens, -1),
      vlc_pairs(kVec2, -1),
      vlc_pairs(kVec1, 0),
  };
  return kCodes;
}

// `ff_wma_get_large_val`.
u32 large_value(Bits& bits) noexcept {
  u32 n = 8;
  if (bits.bit()) {
    n += 8;
    if (bits.bit()) {
      n += 8;
      if (bits.bit()) {
        n += 7;
      }
    }
  }
  return bits.read(n);
}

u32 log2u(usize v) noexcept {
  return static_cast<u32>(std::bit_width(v < 1 ? usize{1} : v) - 1);
}

// The inverse transform.

// Everything imdct_half() needs for one size `n` that does not depend on
// the coefficients: the pre-rotation `exp(-i pi k/n)` and post-rotation
// `exp(-i pi (4k+1)/4n)` of each of the n/2 FFT points, the FFT's
// bit-reversed order and its butterfly rotations. Each value is computed
// with the same expression (for the butterflies the same running product)
// the transform used to work out on every call, so it gives the same bits.
struct Rotations {
  std::vector<double> pre_re;
  std::vector<double> pre_im;
  std::vector<double> post_re;
  std::vector<double> post_im;
  // Where the bit-reversal permutation puts each point.
  std::vector<u16> reversed;
  // The butterfly rotations of every stage, the stage of length `len`
  // starting at `len / 2 - 1`.
  std::vector<double> twiddle_re;
  std::vector<double> twiddle_im;

  explicit Rotations(usize n) {
    const usize m = n / 2;
    for (usize k = 0; k < m; ++k) {
      const double angle = (-std::numbers::pi * static_cast<double>(k)) / static_cast<double>(n);
      pre_im.push_back(std::sin(angle));
      pre_re.push_back(std::cos(angle));
    }
    for (usize k = 0; k < m; ++k) {
      const double angle = (-std::numbers::pi * static_cast<double>(4 * k + 1)) / static_cast<double>(4 * n);
      post_im.push_back(std::sin(angle));
      post_re.push_back(std::cos(angle));
    }
    // The swaps of the in-place bit-reversal, applied to the identity.
    reversed.resize(m);
    for (usize i = 0; i < m; ++i) reversed[i] = static_cast<u16>(i);
    usize j = 0;
    for (usize i = 1; i < m; ++i) {
      usize bit = m >> 1;
      while ((j & bit) != 0) {
        j ^= bit;
        bit >>= 1;
      }
      j |= bit;
      if (i < j) std::swap(reversed[i], reversed[j]);
    }
    usize len = 2;
    while (len <= m) {
      const double angle = (-2.0 * std::numbers::pi) / static_cast<double>(len);
      const double ws = std::sin(angle);
      const double wc = std::cos(angle);
      double cr = 1.0;
      double ci = 0.0;
      for (usize k = 0; k < len / 2; ++k) {
        twiddle_re.push_back(cr);
        twiddle_im.push_back(ci);
        const double next_cr = cr * wc - ci * ws;
        const double next_ci = cr * ws + ci * wc;
        cr = next_cr;
        ci = next_ci;
      }
      len <<= 1;
    }
  }

  // The butterfly stages of an in-place radix-2 forward DFT
  // (`exp(-2 pi i nk/N)`) on points already in bit-reversed order.
  void butterflies(std::span<double> re, std::span<double> im) const noexcept {
    const usize m = std::min(re.size(), im.size());
    if (m < 2) return;
    // Stage len = 2 (half = 1): the rotation is (1.0, 0.0), not multiplied.
    for (usize at = 0; at + 2 <= m; at += 2) {
      const double ar = re[at];
      const double br = re[at + 1];
      const double ai = im[at];
      const double bi = im[at + 1];
      re[at] = ar + br;
      re[at + 1] = ar - br;
      im[at] = ai + bi;
      im[at + 1] = ai - bi;
    }
    for (usize len = 4; len <= m; len <<= 1) {
      const usize half = len / 2;
      const double* wr = twiddle_re.data() + (half - 1);
      const double* wi = twiddle_im.data() + (half - 1);
      for (usize start = 0; start + len <= m; start += len) {
        for (usize k = 0; k < half; ++k) {
          const usize a = start + k;
          const usize b = start + k + half;
          const double ar = re[a];
          const double ai = im[a];
          const double br = re[b];
          const double bi = im[b];
          const double cr = wr[k];
          const double ci = wi[k];
          const double tr = br * cr - bi * ci;
          const double ti = br * ci + bi * cr;
          re[b] = ar - tr;
          im[b] = ai - ti;
          re[a] = ar + tr;
          im[a] = ai + ti;
        }
      }
    }
  }
};

// Rotations for subframes of 128, 256 and 512 samples.
const std::array<Rotations, 3>& rotations() {
  static const std::array<Rotations, 3> kRotations{Rotations(128), Rotations(256), Rotations(512)};
  return kRotations;
}

// Half-length inverse MDCT as FFmpeg defines it (`av_tx` MDCT, inverse):
// `n` coefficients to the middle `n` samples of the 2n-sample window,
// negated and scaled by `scale`. Computed as a DCT-IV through an
// n/2-point complex FFT. `n` is at most kFrameSamples.
//
// The rotations come from Rotations, built once per subframe size, so a
// subframe costs no sines or cosines.
void imdct_half(std::span<const float> input, std::span<float> out, float scale) {
  const usize n = input.size();
  if (n < 2) return;
  const usize m = n / 2;
  std::optional<Rotations> built;
  const Rotations* r = nullptr;
  const usize index = static_cast<usize>(log2u(n)) - 7;  // wraps for small n, as the Rust's wrapping_sub
  if (index < 3 && rotations()[index].pre_re.size() == m) {
    r = &rotations()[index];
  } else {
    built.emplace(n);
    r = &*built;
  }
  std::array<double, kFrameSamples / 2> re_buf{};
  std::array<double, kFrameSamples / 2> im_buf{};
  const std::span<double> re = std::span<double>(re_buf).first(m);
  const std::span<double> im = std::span<double>(im_buf).first(m);
  // Pre-rotation, each point stored at its bit-reversed place, which is
  // where the FFT's input permutation would move it.
  for (usize k = 0; k < m; ++k) {
    const double a = static_cast<double>(input[2 * k]);
    const double b = static_cast<double>(input[n - 1 - 2 * k]);
    const double c = r->pre_re[k];
    const double s = r->pre_im[k];
    const usize to = r->reversed[k];
    re[to] = a * c - b * s;
    im[to] = a * s + b * c;
  }
  r->butterflies(re, im);
  for (usize k = 0; k < m; ++k) {
    const double c = r->post_re[k];
    const double s = r->post_im[k];
    const double wr = re[k] * c - im[k] * s;
    const double wi = re[k] * s + im[k] * c;
    // DCT-IV: c[2k] = Re, c[n-1-2k] = -Im; output j is c[n-1-j].
    out[n - 1 - 2 * k] = f64_to_f32(wr) * scale;
    out[2 * k] = (-f64_to_f32(wi)) * scale;
  }
}

// 10^(exp / 20) for the quantizer steps -64..255, computed as a subframe
// used to on every band.
inline constexpr i32 kQuantMin = -64;
inline constexpr usize kQuantLen = 320;
const std::array<float, kQuantLen>& quant_table() noexcept {
  static const std::array<float, kQuantLen> kQuant = [] {
    std::array<float, kQuantLen> q{};
    for (usize i = 0; i < kQuantLen; ++i) {
      q[i] = std::powf(10.0f, static_cast<float>(static_cast<i32>(i) + kQuantMin) / 20.0f);
    }
    return q;
  }();
  return kQuant;
}

// `ff_sine_windows`: the rising half of a sine window of length N.
template <usize N>
void sine_window(std::array<float, N>& w) noexcept {
  for (usize i = 0; i < N; ++i) {
    w[i] = f64_to_f32(std::sin(((static_cast<double>(i) + 0.5) * std::numbers::pi) /
                               (2.0 * static_cast<double>(N))));
  }
}

// Sine windows for blocks of 128, 256 and 512 samples.
struct Windows {
  std::array<float, 128> w128{};
  std::array<float, 256> w256{};
  std::array<float, 512> w512{};

  [[nodiscard]] std::span<const float> get(usize index) const noexcept {
    switch (index) {
      case 0:
        return w128;
      case 1:
        return w256;
      default:
        return w512;
    }
  }
};

const Windows& windows() noexcept {
  static const Windows kWindows = [] {
    Windows w;
    sine_window(w.w128);
    sine_window(w.w256);
    sine_window(w.w512);
    return w;
  }();
  return kWindows;
}

// FFmpeg's `vector_fmul_window` in place: the first half of `block` holds
// the previous block's tail, the second half the current block's head.
void window_overlap(std::span<float> block, std::span<const float> window) noexcept {
  const usize len = block.size() / 2;
  for (usize k = 0; k < len; ++k) {
    const usize i = k;
    const usize j = 2 * len - 1 - k;
    const float s0 = block[i];
    const float s1 = block[j];
    const float wi = window[i];
    const float wj = window[j];
    block[i] = s0 * wj - s1 * wi;
    block[j] = s0 * wi + s1 * wj;
  }
}

}  // namespace

// The frame decoder.

Decoder::Decoder(usize channels, u32 sample_rate) {
  channels_ = std::clamp<usize>(channels, 1, 2);
  usize rate = 24'000;
  if (sample_rate > 44'100) {
    rate = 48'000;
  } else if (sample_rate > 32'000) {
    rate = 44'100;
  } else if (sample_rate > 24'000) {
    rate = 32'000;
  }
  for (usize i = 0; i < kBlockSizes; ++i) {
    const usize subframe_len = kFrameSamples >> i;
    auto& offsets = sfb_offsets_[i];
    usize band = 1;
    for (usize f = 0; f < kMaxBands - 1 && f < kCriticalFreq.size(); ++f) {
      const usize freq = kCriticalFreq[f];
      if (offsets[band - 1] >= subframe_len) break;
      const usize offset = ((subframe_len * 2 * freq) / rate + 2) & ~usize{3};
      if (offset > offsets[band - 1]) {
        offsets[band] = offset;
        band += 1;
      }
      if (offset >= subframe_len) break;
    }
    offsets[band - 1] = subframe_len;
    num_sfb_[i] = band - 1;
  }
  for (usize i = 0; i < kBlockSizes; ++i) {
    for (usize b = 0; b < num_sfb_[i]; ++b) {
      const usize offset = ((sfb_offsets_[i][b] + sfb_offsets_[i][b + 1] - 1) << i) >> 1;
      for (usize x = 0; x < kBlockSizes; ++x) {
        usize v = 0;
        while (v + 1 < kMaxBands && (sfb_offsets_[x][v + 1] << x) < offset) {
          v += 1;
        }
        sf_offsets_[i][x][b] = v;
      }
    }
  }
}

usize Decoder::channels() const { return channels_; }

void Decoder::reset() {
  ch_[0] = detail::Channel{};
  ch_[1] = detail::Channel{};
}

Result<void> Decoder::decode(std::span<const u8> data, usize bits, std::vector<i16>& out) {
  // Past the data there are only zeros to read. A count beyond it would
  // never let a stereo tile header overread, and its loop takes no subframe
  // on zero bits, so it would spin for good.
  const usize data_bits =
      data.size() > std::numeric_limits<usize>::max() / 8 ? std::numeric_limits<usize>::max() : data.size() * 8;
  detail::Bits b{data, 0, std::min(bits, data_bits)};
  const usize len = b.read(kLengthBits);
  const Result<void> result = frame(b, len);
  if (!result) {
    // Whatever the frame held is lost; keep the stream's timing.
    for (usize c = 0; c < channels_; ++c) {
      ch_[c].out.fill(0.0f);
    }
  }
  for (usize i = 0; i < kFrameSamples; ++i) {
    for (usize c = 0; c < channels_; ++c) {
      out.push_back(to_i16(ch_[c].out[i]));
    }
  }
  for (usize c = 0; c < channels_; ++c) {
    // copy_within(FRAME_SAMPLES.., 0): the tail keeps its old contents.
    auto& o = ch_[c].out;
    std::copy(o.begin() + static_cast<std::ptrdiff_t>(kFrameSamples), o.end(), o.begin());
  }
  return result;
}

Carry Decoder::carry() const {
  Carry c;
  c.samples.reserve(kFrameSamples / 2 * channels_);
  for (usize i = 0; i < kFrameSamples / 2; ++i) {
    for (usize ch = 0; ch < channels_; ++ch) {
      c.samples.push_back(to_i16(ch_[ch].out[i]));
    }
  }
  c.block_len = {static_cast<u16>(ch_[0].prev_block_len), static_cast<u16>(ch_[1].prev_block_len)};
  return c;
}

bool Decoder::resume(const Carry& carry) {
  if (carry.samples.size() != kFrameSamples / 2 * channels_) return false;
  for (usize c = 0; c < channels_; ++c) {
    const usize len = carry.block_len[c];
    if (len < kMinSubframe || len > kFrameSamples || !std::has_single_bit(len)) return false;
  }
  reset();
  for (usize c = 0; c < channels_; ++c) {
    ch_[c].prev_block_len = carry.block_len[c];
    for (usize i = 0; i < kFrameSamples / 2; ++i) {
      ch_[c].out[i] = static_cast<float>(carry.samples[i * channels_ + c]) / 32768.0f;
    }
  }
  return true;
}

void Decoder::flush(std::vector<i16>& out) {
  for (usize i = 0; i < kFrameSamples / 2; ++i) {
    for (usize c = 0; c < channels_; ++c) {
      out.push_back(to_i16(ch_[c].out[i]));
    }
  }
  reset();
}

Result<void> Decoder::frame(detail::Bits& b, usize len) {
  LARP_TRY(tile_header(b));
  // Post-processing transform.
  if (channels_ > 1 && b.bit() && b.bit()) {
    b.read(static_cast<u32>(channels_ * channels_ * 4));
  }
  // Dynamic range compression gain, unused.
  b.read(8);
  if (b.bit()) {
    // Trim at start and end, which only WMA Pro files apply.
    if (b.bit()) {
      b.read(log2u(kFrameSamples * 2));
    }
    if (b.bit()) {
      b.read(log2u(kFrameSamples * 2));
    }
  }
  parsed_all_subframes_ = false;
  for (usize c = 0; c < channels_; ++c) {
    detail::Channel& ch = ch_[c];
    ch.decoded_samples = 0;
    ch.cur_subframe = 0;
    ch.reuse_sf = false;
  }
  while (!parsed_all_subframes_) {
    LARP_TRY(subframe(b));
  }
  // FFmpeg flags `len != consumed + 2` but keeps the samples; so do we.
  if (b.overread() || b.consumed() > len) {
    return err(Errc::Malformed);  // "frame overread"
  }
  return {};
}

Result<usize> Decoder::subframe_length(detail::Bits& b, usize offset) const {
  if (offset == kFrameSamples - kMinSubframe) {
    return kMinSubframe;
  }
  // Four subframe sizes: a 1-bit "not maximal", then 1 bit of shift.
  const u32 shift = b.bit() ? 1u + b.read(1) : 0u;
  const usize len = kFrameSamples >> shift;
  if (len < kMinSubframe) {
    return err(Errc::Malformed);  // "subframe length"
  }
  return len;
}

Result<void> Decoder::tile_header(detail::Bits& b) {
  std::array<usize, 2> num_samples{};
  std::array<bool, 2> contains{};
  usize channels_for_cur_subframe = channels_;
  usize min_channel_len = 0;
  for (usize c = 0; c < channels_; ++c) {
    ch_[c].num_subframes = 0;
  }
  const bool fixed = b.bit();
  for (;;) {
    for (usize c = 0; c < channels_; ++c) {
      contains[c] = num_samples[c] == min_channel_len &&
                    (fixed || channels_for_cur_subframe == 1 ||
                     min_channel_len == kFrameSamples - kMinSubframe || b.bit());
    }
    LARP_TRY_LET(sub_len, subframe_length(b, min_channel_len));
    min_channel_len += sub_len;
    for (usize c = 0; c < channels_; ++c) {
      detail::Channel& ch = ch_[c];
      if (contains[c]) {
        if (ch.num_subframes >= kMaxSubframes) {
          return err(Errc::Malformed);  // "too many subframes"
        }
        ch.subframe_len[ch.num_subframes] = sub_len;
        num_samples[c] += sub_len;
        ch.num_subframes += 1;
        if (num_samples[c] > kFrameSamples) {
          return err(Errc::Malformed);  // "channel longer than a frame"
        }
      } else if (num_samples[c] <= min_channel_len) {
        if (num_samples[c] < min_channel_len) {
          channels_for_cur_subframe = 0;
          min_channel_len = num_samples[c];
        }
        channels_for_cur_subframe += 1;
      }
    }
    if (min_channel_len >= kFrameSamples || b.overread()) {
      break;
    }
  }
  if (b.overread()) {
    return err(Errc::Malformed);  // "tile header"
  }
  return {};
}

Result<void> Decoder::channel_transform(detail::Bits& b) {
  transform_ = false;
  if (channels_ == 1) {
    return {};
  }
  if (b.bit()) {
    return err(Errc::Malformed);  // "channel transform bit"
  }
  // One group holding every channel of the subframe.
  if (channels_for_cur_subframe_ == 2) {
    if (b.bit()) {
      if (b.bit()) {
        return err(Errc::Malformed);  // "channel transform type"
      }
    } else {
      transform_ = true;
    }
  }
  if (transform_) {
    if (!b.bit()) {
      for (usize i = 0; i < num_bands_; ++i) {
        transform_band_[i] = b.bit();
      }
    } else {
      transform_band_.fill(true);
    }
  }
  return {};
}

Result<void> Decoder::coefficients(detail::Bits& b, usize c) {
  const Codes& cd = codes();
  const usize table = b.bit() ? 1 : 0;
  const std::span<const u16> run =
      table == 1 ? std::span<const u16>(kCoef1Run) : std::span<const u16>(kCoef0Run);
  const std::span<const float> level =
      table == 1 ? std::span<const float>(kCoef1Level) : std::span<const float>(kCoef0Level);
  const std::span<const VlcEntry> coef =
      table == 1 ? std::span<const VlcEntry>(cd.coef1) : std::span<const VlcEntry>(cd.coef0);
  const usize subframe_len = subframe_len_;
  detail::Channel& ch = ch_[c];
  bool rl_mode = false;
  usize cur = 0;
  usize num_zeros = 0;
  // num_vec_coeffs never exceeds subframe_len (<= kFrameSamples), so `cur`
  // stays inside `coeffs`.
  while ((transmit_num_vec_coeffs_ || !rl_mode) && cur + 3 < ch.num_vec_coeffs) {
    std::array<u32, 4> vals{};
    const i32 idx = vlc_read(cd.vec4, b);
    if (idx < 0) {
      for (usize i = 0; i < 4; i += 2) {
        const i32 idx2 = vlc_read(cd.vec2, b);
        if (idx2 < 0) {
          for (usize j = i; j < i + 2; ++j) {
            u32 x = static_cast<u32>(vlc_read(cd.vec1, b));
            if (static_cast<usize>(x) == kVec1.size() - 1) {
              x += large_value(b);
            }
            vals[j] = x;
          }
        } else {
          vals[i] = static_cast<u32>(idx2 >> 4);
          vals[i + 1] = static_cast<u32>(idx2 & 0xf);
        }
      }
    } else {
      vals[0] = static_cast<u32>(idx >> 12);
      vals[1] = static_cast<u32>((idx >> 8) & 0xf);
      vals[2] = static_cast<u32>((idx >> 4) & 0xf);
      vals[3] = static_cast<u32>(idx & 0xf);
    }
    for (const u32 v : vals) {
      if (v != 0) {
        const bool negative = !b.bit();
        ch.coeffs[cur] = negative ? -static_cast<float>(v) : static_cast<float>(v);
        num_zeros = 0;
      } else {
        ch.coeffs[cur] = 0.0f;
        num_zeros += 1;
        rl_mode = rl_mode || (num_zeros > (subframe_len >> 8));
      }
      cur += 1;
    }
    if (b.overread()) {
      return err(Errc::Malformed);  // "vector coefficients"
    }
  }
  if (cur < subframe_len) {
    for (usize y = cur; y < subframe_len; ++y) {
      ch.coeffs[y] = 0.0f;
    }
    // `ff_wma_run_level_decode`, version 1.
    const usize mask = subframe_len - 1;
    usize offset = cur;
    while (offset < subframe_len) {
      const i32 code = vlc_read(coef, b);
      if (code > 1) {
        offset += run[static_cast<usize>(code)];
        const bool negative = !b.bit();
        const float v = level[static_cast<usize>(code)];
        ch.coeffs[offset & mask] = negative ? -v : v;
      } else if (code == 1) {
        break;
      } else {
        const i32 value = static_cast<i32>(large_value(b));
        if (b.bit()) {
          if (b.bit()) {
            if (b.bit()) {
              // A broken escape ends the channel's coefficients, as in
              // FFmpeg.
              break;
            }
            offset += static_cast<usize>(b.read(esc_len_)) + 4;
          } else {
            offset += static_cast<usize>(b.read(2)) + 1;
          }
        }
        const bool negative = !b.bit();
        ch.coeffs[offset & mask] = static_cast<float>(negative ? wneg(value) : value);
      }
      if (b.overread()) {
        return err(Errc::Malformed);  // "run level coefficients"
      }
      offset += 1;
    }
  }
  return {};
}

Result<void> Decoder::scale_factors(detail::Bits& b) {
  const Codes& cd = codes();
  for (usize i = 0; i < channels_for_cur_subframe_; ++i) {
    const usize c = channel_indexes_[i];
    const std::array<usize, kMaxBands> sf_offsets = sf_offsets_[table_idx_][ch_[c].table_idx];
    detail::Channel& ch = ch_[c];
    const usize target = 1 - ch.scale_factor_idx;
    ch.scale_factors = target;
    if (ch.reuse_sf) {
      const std::array<i32, kMaxBands> from = ch.saved_scale_factors[ch.scale_factor_idx];
      for (usize band = 0; band < num_bands_ && band < kMaxBands; ++band) {
        ch.saved_scale_factors[target][band] = from[sf_offsets[band]];
      }
    }
    if (ch.cur_subframe == 0 || b.bit()) {
      if (!ch.reuse_sf) {
        ch.scale_factor_step = static_cast<i32>(b.read(2)) + 1;
        i32 val = 45 / ch.scale_factor_step;
        for (usize band = 0; band < num_bands_; ++band) {
          val = wadd(val, vlc_read(cd.scale, b));
          ch.saved_scale_factors[target][band] = val;
        }
      } else {
        usize band = 0;
        while (band < num_bands_) {
          const i32 idx = vlc_read(cd.scale_rl, b);
          u32 skip = 0;
          i32 val = 0;
          bool negative = false;
          if (idx == 0) {
            const u32 code = b.read(14);
            skip = (code & 0x3fu) >> 1;
            val = static_cast<i32>(code >> 6);
            negative = (code & 1u) == 0;
          } else if (idx == 1) {
            break;
          } else {
            skip = kScaleRlRun[static_cast<usize>(idx)];
            val = kScaleRlLevel[static_cast<usize>(idx)];
            negative = !b.bit();
          }
          band += skip;
          if (band >= num_bands_) {
            return err(Errc::Malformed);  // "scale factor run"
          }
          ch.saved_scale_factors[target][band] =
              wadd(ch.saved_scale_factors[target][band], negative ? wneg(val) : val);
          band += 1;
        }
      }
      ch.scale_factor_idx = target;
      ch.table_idx = table_idx_;
      ch.reuse_sf = true;
    }
    const std::array<i32, kMaxBands>& sf = ch.saved_scale_factors[ch.scale_factors];
    i32 max_sf = 0;
    if (num_bands_ > 0) {
      max_sf = sf[0];
      for (usize band = 1; band < num_bands_; ++band) {
        max_sf = std::max(max_sf, sf[band]);
      }
    }
    ch.max_scale_factor = max_sf;
  }
  return {};
}

Result<void> Decoder::subframe(detail::Bits& b) {
  usize offset = kFrameSamples;
  usize subframe_len = kFrameSamples;
  usize total_samples = kFrameSamples * channels_;
  for (usize c = 0; c < channels_; ++c) {
    const detail::Channel& ch = ch_[c];
    if (offset > ch.decoded_samples) {
      offset = ch.decoded_samples;
      subframe_len = ch.subframe_len[std::min(ch.cur_subframe, kMaxSubframes - 1)];
    }
  }
  channels_for_cur_subframe_ = 0;
  for (usize c = 0; c < channels_; ++c) {
    detail::Channel& ch = ch_[c];
    total_samples -= ch.decoded_samples;
    if (offset == ch.decoded_samples && ch.cur_subframe < ch.num_subframes &&
        subframe_len == ch.subframe_len[ch.cur_subframe]) {
      total_samples -= subframe_len;
      ch.decoded_samples += subframe_len;
      channel_indexes_[channels_for_cur_subframe_] = c;
      channels_for_cur_subframe_ += 1;
    }
  }
  if (channels_for_cur_subframe_ == 0) {
    return err(Errc::Malformed);  // "no channel in subframe"
  }
  if (total_samples == 0) {
    parsed_all_subframes_ = true;
  }
  // A channel that takes part has a subframe length the tile header wrote
  // (128, 256 or 512), so these cannot fail; Rust would panic if they did.
  if (subframe_len == 0 || subframe_len > kFrameSamples) {
    return err(Errc::Malformed);
  }
  table_idx_ = log2u(kFrameSamples / subframe_len);
  if (table_idx_ >= kBlockSizes) {
    return err(Errc::Malformed);
  }
  num_bands_ = num_sfb_[table_idx_];
  subframe_len_ = subframe_len;
  esc_len_ = log2u(subframe_len - 1) + 1;

  // Extended header: fill bits.
  if (b.bit()) {
    usize fill = b.read(2);
    if (fill == 0) {
      const u32 len = b.read(4);
      fill = static_cast<usize>(b.read(len)) + 1;
    }
    b.pos += fill;
  }
  if (b.bit()) {
    return err(Errc::Malformed);  // "reserved bit"
  }
  LARP_TRY(channel_transform(b));

  bool transmit_coeffs = false;
  for (usize i = 0; i < channels_for_cur_subframe_; ++i) {
    const usize c = channel_indexes_[i];
    ch_[c].transmit_coefs = b.bit();
    transmit_coeffs = transmit_coeffs || ch_[c].transmit_coefs;
  }
  if (transmit_coeffs) {
    transmit_num_vec_coeffs_ = b.bit();
    if (transmit_num_vec_coeffs_) {
      const u32 num_bits = log2u((subframe_len + 3) / 4) + 1;
      for (usize i = 0; i < channels_for_cur_subframe_; ++i) {
        const usize c = channel_indexes_[i];
        const usize n = static_cast<usize>(b.read(num_bits) << 2);
        if (n > subframe_len) {
          return err(Errc::Malformed);  // "vector coefficient count"
        }
        ch_[c].num_vec_coeffs = n;
      }
    } else {
      for (usize i = 0; i < channels_for_cur_subframe_; ++i) {
        ch_[channel_indexes_[i]].num_vec_coeffs = subframe_len;
      }
    }
    // Quantisation step (16-bit samples: 90 * 16 >> 4).
    i32 quant_step = 90;
    i32 step = b.read_signed(6);
    quant_step = wadd(quant_step, step);
    if (step == -32 || step == 31) {
      const bool negative = step == -32;
      i32 quant = 0;
      while (b.pos + 5 < b.end) {
        step = static_cast<i32>(b.read(5));
        if (step != 31) {
          break;
        }
        quant = wadd(quant, 31);
      }
      quant_step = wadd(quant_step, negative ? wneg(wadd(quant, step)) : wadd(quant, step));
    }
    if (channels_for_cur_subframe_ == 1) {
      ch_[channel_indexes_[0]].quant_step = quant_step;
    } else {
      const u32 modifier_len = b.read(3);
      for (usize i = 0; i < channels_for_cur_subframe_; ++i) {
        const usize c = channel_indexes_[i];
        ch_[c].quant_step = quant_step;
        if (b.bit()) {
          const i32 modifier = modifier_len > 0 ? static_cast<i32>(b.read(modifier_len)) + 1 : 1;
          ch_[c].quant_step = wadd(ch_[c].quant_step, modifier);
        }
      }
    }
    LARP_TRY(scale_factors(b));
  }

  for (usize i = 0; i < channels_for_cur_subframe_; ++i) {
    const usize c = channel_indexes_[i];
    if (ch_[c].transmit_coefs && b.pos < b.end) {
      LARP_TRY(coefficients(b, c));
    } else {
      for (usize y = 0; y < subframe_len; ++y) {
        ch_[c].coeffs[y] = 0.0f;
      }
    }
  }

  // Where this subframe's samples go in the channel output.
  const usize at = offset + kFrameSamples / 2;
  constexpr usize kOutLen = kFrameSamples + kFrameSamples / 2;
  if (at > kOutLen || subframe_len > kOutLen - at) {
    return err(Errc::Malformed);  // Unreachable; Rust would panic on the slice.
  }
  if (transmit_coeffs) {
    inverse_channel_transform();
    // Output in [-1, 1] for 16-bit streams.
    const float scale = 2.0f / static_cast<float>(subframe_len) / 32768.0f;
    const std::array<usize, kMaxBands + 1>& sfb = sfb_offsets_[table_idx_];
    std::array<float, kFrameSamples> tmp{};
    const std::array<float, kQuantLen>& quants = quant_table();
    for (usize i = 0; i < channels_for_cur_subframe_; ++i) {
      detail::Channel& ch = ch_[channel_indexes_[i]];
      const std::array<i32, kMaxBands> sf = ch.saved_scale_factors[ch.scale_factors];
      for (usize band = 0; band < num_bands_; ++band) {
        const usize end = std::min(sfb[band + 1], subframe_len);
        const i32 e = wsub(ch.quant_step,
                           wmul(wsub(ch.max_scale_factor, sf[band]), ch.scale_factor_step));
        const usize qi = static_cast<usize>(static_cast<i64>(wsub(e, kQuantMin)));
        const float quant = qi < kQuantLen ? quants[qi] : std::powf(10.0f, static_cast<float>(e) / 20.0f);
        for (usize y = sfb[band]; y < end; ++y) {
          tmp[y] = ch.coeffs[y] * quant;
        }
      }
      imdct_half(std::span<const float>(tmp).first(subframe_len),
                 std::span<float>(ch.out).subspan(at, subframe_len), scale);
    }
  } else {
    for (usize i = 0; i < channels_for_cur_subframe_; ++i) {
      detail::Channel& ch = ch_[channel_indexes_[i]];
      for (usize y = at; y < at + subframe_len; ++y) {
        ch.out[y] = 0.0f;
      }
    }
  }

  // Window and overlap-add with the previous block.
  for (usize i = 0; i < channels_for_cur_subframe_; ++i) {
    detail::Channel& ch = ch_[channel_indexes_[i]];
    usize winlen = ch.prev_block_len;
    usize start = at - winlen / 2;
    if (subframe_len < winlen) {
      start += (winlen - subframe_len) / 2;
      winlen = subframe_len;
    }
    const u32 lg = log2u(winlen);
    if (lg < 7 || lg - 7 >= kBlockSizes || start > kOutLen || winlen > kOutLen - start) {
      return err(Errc::Malformed);  // Unreachable; Rust would panic here.
    }
    const std::span<const float> window = windows().get(lg - 7);
    if (window.size() < winlen) {
      return err(Errc::Malformed);  // Unreachable; Rust would panic here.
    }
    window_overlap(std::span<float>(ch.out).subspan(start, winlen), window);
    ch.prev_block_len = subframe_len;
  }

  for (usize i = 0; i < channels_for_cur_subframe_; ++i) {
    detail::Channel& ch = ch_[channel_indexes_[i]];
    if (ch.cur_subframe >= ch.num_subframes) {
      return err(Errc::Malformed);  // "subframe overrun"
    }
    ch.cur_subframe += 1;
  }
  if (b.overread()) {
    return err(Errc::Malformed);  // "subframe overread"
  }
  return {};
}

void Decoder::inverse_channel_transform() {
  if (!transform_ || channels_for_cur_subframe_ != 2) {
    return;
  }
  constexpr float kRotate = 181.0f / 128.0f;
  const std::array<usize, kMaxBands + 1>& sfb = sfb_offsets_[table_idx_];
  detail::Channel& left = ch_[0];
  detail::Channel& right = ch_[1];
  for (usize band = 0; band < num_bands_; ++band) {
    const usize lo = sfb[band];
    const usize hi = std::min(sfb[band + 1], subframe_len_);
    if (transform_band_[band]) {
      for (usize y = lo; y < hi; ++y) {
        const float l = left.coeffs[y];
        const float r = right.coeffs[y];
        left.coeffs[y] = l - r;
        right.coeffs[y] = l + r;
      }
    } else {
      for (usize y = lo; y < hi; ++y) {
        left.coeffs[y] *= kRotate;
        right.coeffs[y] *= kRotate;
      }
    }
  }
}

}  // namespace larp::xma
