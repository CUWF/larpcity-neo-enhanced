// Console GPU texture layouts. Ported from larp-formats texture.rs; the
// algorithm follows AMD's address library (addrlib, MIT), whose notice is
// kept in larp/formats/texture.h.
//
// Integer arithmetic mirrors the Rust release build: plain +, -, * and
// shifts on unsigned types (wrapping), checked where the Rust uses
// checked_*. Where the Rust could panic (an index out of bounds), the
// comment says so and an Error with site kSiteInternal comes back instead.
#include "larp/formats/texture.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <utility>

namespace larp::tex {

namespace {

constexpr std::unexpected<Error> fail(TexError e) noexcept {
  switch (e) {
    case TexError::Invalid: return err(Errc::Malformed, 0, static_cast<u16>(e));
    case TexError::Unsupported: return err(Errc::Unsupported, 0, static_cast<u16>(e));
    case TexError::TooSmall: break;
  }
  return err(Errc::OutOfRange, 0, static_cast<u16>(TexError::TooSmall));
}

constexpr std::unexpected<Error> fail_internal() noexcept { return err(Errc::OutOfRange, 0, kSiteInternal); }

// Rust's u32::div_ceil and next_multiple_of; `b` is never 0 here (element
// blocks are 1 or 4, alignments and block dimensions are powers of two).
constexpr u32 div_ceil(u32 a, u32 b) noexcept { return a / b + (a % b != 0 ? 1u : 0u); }
constexpr u32 next_multiple_of(u32 v, u32 m) noexcept {
  const u32 r = v % m;
  return r == 0 ? v : v + (m - r);
}
constexpr u64 next_multiple_of64(u64 v, u64 m) noexcept {
  const u64 r = v % m;
  return r == 0 ? v : v + (m - r);
}

// Elements along one side of mip `mip`, as data and copies see it: texels
// halve rounding down (to at least 1), then round up to whole elements.
// `mip` is below 16 (kMaxMips).
constexpr u32 dim(u32 texels, u32 mip, u32 block) noexcept {
  return div_ceil(std::max(texels >> (mip & 31), u32{1}), block);
}

// Elements along one side of mip `mip` for placement (padding, tail,
// offsets): addrlib halves mip 0's elements rounding up, which can be one
// more than dim() for odd sizes.
constexpr u32 padded_dim(u32 texels, u32 mip, u32 block) noexcept {
  return div_ceil(div_ceil(std::max(texels, u32{1}), block), u32{1} << (mip & 31));
}

// Micro tile (256 bytes) patterns by log2 of the element size: for each
// address bit, the element coordinate bit it takes (`x0`, `y1`, `z0`...),
// `--` for the bits inside an element. Thin `S`, thin `D`, thick `S`
// (also the `D` 3D modes). From addrlib's `GFX10_SW_256_S_RBPLUS`,
// `GFX10_SW_256_D_RBPLUS` and `GFX10_SW_4K_S3_RBPLUS` patterns; the larger
// blocks add bits Y, X (thin) or Y, X, Z (thick) in turn.
constexpr char kMicro[3][5][17] = {
    {
        "x0x1x2x3y0y1y2y3",
        "--x0x1x2y0y1y2x3",
        "----x0x1y0y1y2x2",
        "------x0y0y1x1x2",
        "--------y0y1x0x1",
    },
    {
        "x0x1x2y1y0y2x3y3",
        "--x0x1x2y0y1y2x3",
        "----x0x1y0y1x2y2",
        "------x0y0x1x2y1",
        "--------x0y0x1y1",
    },
    {
        "x0x1z0y0z1y1x2z2",
        "--x0z0y0z1y1x1z2",
        "----x0y0z0y1x1z1",
        "------x0z0y0x1z1",
        "--------z0y0x0z1",
    },
};

// For each axis, the address bit each coordinate bit lands on.
// `kind` is below 3 and `element_log2` below 5 (the callers' tables).
std::array<std::vector<u32>, 3> pattern(usize kind, u32 element_log2, u32 block_log2) {
  std::array<std::vector<u32>, 3> axes;
  const char* micro = kMicro[kind][element_log2];
  for (u32 bit = 0; bit < 8; ++bit) {
    const char axis_name = micro[2 * bit];
    if (axis_name != 'x' && axis_name != 'y' && axis_name != 'z') continue;
    const usize axis = static_cast<usize>(axis_name - 'x');
    const usize index = static_cast<usize>(micro[2 * bit + 1] - '0');
    std::vector<u32>& to = axes[axis];
    if (to.size() <= index) to.resize(index + 1, 0);
    to[index] = bit;
  }
  static constexpr usize kOrder[3] = {1, 0, 2};
  const usize order_len = kind == 2 ? 3 : 2;
  usize k = 0;
  for (u32 bit = 8; bit < block_log2; ++bit, ++k) axes[kOrder[k % order_len]].push_back(bit);
  return axes;
}

// Byte offsets inside a block for coordinates 0..2^bits of one axis.
std::vector<u32> spread(const std::vector<u32>& bits) {
  const u32 count = u32{1} << bits.size();  // at most 8 + 8 bits
  std::vector<u32> out(count);
  for (u32 c = 0; c < count; ++c) {
    u32 sum = 0;
    for (usize i = 0; i < bits.size(); ++i) sum += ((c >> i) & 1) << bits[i];
    out[c] = sum;
  }
  return out;
}

constexpr u32 kMaxMips = 16;

// The largest width, height and depth (or array size) accepted, in texels.
// GFX10's image descriptors hold at most 16384 texels per side, so no
// texture the GPU can use is refused. The bound also keeps every size
// computed below within u64 (and its u32 steps), which unchecked values
// from a title would otherwise overflow.
constexpr u32 kMaxExtent = u32{1} << 14;

// 256-byte micro tile dimensions by log2 element size, 2D and 3D.
constexpr u32 kBlock256_2d[5][2] = {{16, 16}, {16, 8}, {8, 8}, {8, 4}, {4, 4}};
constexpr u32 kBlock256_3d[5][3] = {{8, 4, 8}, {4, 4, 8}, {4, 4, 4}, {4, 2, 4}, {2, 2, 4}};
constexpr u32 kBlock1k_3d[5][3] = {{16, 8, 8}, {8, 8, 8}, {8, 8, 4}, {8, 4, 4}, {4, 4, 4}};

constexpr bool in_range(u32 v, u32 lo, u32 hi) noexcept { return v >= lo && v <= hi; }

constexpr std::optional<usize> checked_mul(usize a, usize b) noexcept {
  if (a != 0 && b > std::numeric_limits<usize>::max() / a) return std::nullopt;
  return a * b;
}
constexpr std::optional<usize> checked_add(usize a, usize b) noexcept {
  if (b > std::numeric_limits<usize>::max() - a) return std::nullopt;
  return a + b;
}

struct Run {
  usize tiled;
  usize linear;
  usize len;
};

// One contiguous copy. The Rust indexes slices here and panics when a
// range leaves its buffer; this returns false instead and copies nothing.
bool copy_run(bool detile, std::span<const u8> src, std::span<u8> dst, usize tiled, usize linear,
              usize len) noexcept {
  const usize from = detile ? tiled : linear;
  const usize to = detile ? linear : tiled;
  if (from > src.size() || len > src.size() - from) return false;
  if (to > dst.size() || len > dst.size() - to) return false;
  if (len != 0) std::memmove(dst.data() + to, src.data() + from, len);
  return true;
}

bool copy_runs(bool detile, std::span<const u8> src, std::span<u8> dst, std::span<const Run> runs,
               usize tiled_row, usize linear_row) noexcept {
  for (const Run& r : runs) {
    // usize sums wrap as in the Rust release build; copy_run checks them.
    if (!copy_run(detile, src, dst, tiled_row + r.tiled, linear_row + r.linear, r.len)) return false;
  }
  return true;
}

// A row of equal runs of N bytes is contiguous in linear memory, and each
// run is one aligned N-byte chunk of tiled memory: fixed-size copies. The
// same bytes move as with copy_runs (the Rust's as_chunks path).
template <usize N>
bool copy_chunks(bool detile, std::span<const u8> src, std::span<u8> dst, std::span<const Run> runs,
                 usize tiled_row, usize linear_row) noexcept {
  const std::span<const u8> lin_bound = detile ? std::span<const u8>(dst) : src;
  const usize tiled_len = detile ? src.size() : dst.size();
  if (linear_row > lin_bound.size() || runs.size() > (lin_bound.size() - linear_row) / N) return false;
  const u8* s = src.data();
  u8* d = dst.data();
  usize linear = linear_row;
  for (const Run& r : runs) {
    const usize tiled = tiled_row + r.tiled;
    if (tiled > tiled_len || N > tiled_len - tiled) return false;  // the Rust panics here
    u8 chunk[N];
    std::memcpy(chunk, s + (detile ? tiled : linear), N);
    std::memcpy(d + (detile ? linear : tiled), chunk, N);
    linear += N;
  }
  return true;
}

}  // namespace

Result<Layout> Layout::make(const Desc& desc) {
  const Desc d = desc;
  const std::optional<u32> block_log2 = d.swizzle.block_log2();
  if (!block_log2) return fail(TexError::Invalid);
  const u32 sw = d.swizzle.value;
  const bool valid =
      in_range(d.width, 1, kMaxExtent) && in_range(d.height, 1, kMaxExtent) && in_range(d.depth, 1, kMaxExtent) &&
      in_range(d.mips, 1, kMaxMips) && std::has_single_bit(d.element_bytes) && d.element_bytes <= 16 &&
      (d.block == 1 || d.block == 4) && std::has_single_bit(d.samples) && d.samples <= 8 &&
      (d.samples == 1 || (d.dimension == Dimension::Tex2d && d.mips == 1)) &&
      (d.dimension != Dimension::Tex1d || d.height == 1) &&
      (d.dimension != Dimension::Tex3d || sw == 0 || sw == 5 || sw == 9 || sw == 17 || sw == 21 ||
       in_range(sw, 24, 27));
  if (!valid) return fail(TexError::Invalid);
  if (*block_log2 == 0) return Layout::make_linear(d);
  return Layout::make_tiled(d, *block_log2);
}

// `HwlComputeSurfaceInfoLinear`: rows aligned to 256 bytes, mips packed
// smallest first, a 3D texture's depth slices each hold the chain.
Layout Layout::make_linear(const Desc& d) {
  const u64 bpe = d.element_bytes;
  const u32 align = 256 / d.element_bytes;
  const bool three_d = d.dimension == Dimension::Tex3d;
  Layout l;
  l.mips.reserve(d.mips);
  u64 at = 0;
  for (u32 i = d.mips; i-- > 0;) {
    const u32 h = padded_dim(d.height, i, d.block);
    const u32 pitch = next_multiple_of(padded_dim(d.width, i, d.block), align);
    l.mips.push_back(Mip{
        .width = dim(d.width, i, d.block),
        .height = dim(d.height, i, d.block),
        .depth = three_d ? dim(d.depth, i, 1) : 1,
        .pitch = pitch,
        .rows = h,
        .depth_pitch = three_d ? d.depth : 1,
        .offset = at,
        .tail = std::nullopt,
    });
    at += u64{pitch} * u64{h} * bpe;
  }
  std::reverse(l.mips.begin(), l.mips.end());
  l.desc = d;
  l.block = {align, 1, 1};
  l.thick = false;
  l.slices = d.depth;
  l.slice_size = at;
  l.size = at * u64{d.depth};
  l.alignment = 256;
  l.first_tail_mip = d.mips;
  return l;
}

Result<Layout> Layout::make_tiled(const Desc& d, u32 block_log2) {
  const u32 element_log2 = static_cast<u32>(std::countr_zero(d.element_bytes));  // 0..4
  const u64 bpe = d.element_bytes;
  const u64 block_bytes = u64{1} << block_log2;
  const bool three_d = d.dimension == Dimension::Tex3d;
  const bool is_thick = three_d && (d.swizzle.standard() || d.swizzle.display());
  std::array<u32, 3> blk;
  if (is_thick) {
    // ComputeThickBlockDimension. Thick modes have 4 KiB or 64 KiB blocks,
    // so block_log2 - 10 does not wrap.
    const u32 amp = (block_log2 - 10) / 3;
    const u32 rest = (block_log2 - 10) % 3;
    const u32* b = kBlock1k_3d[element_log2];
    blk = {b[0] << amp, b[1] << (amp + rest / 2), b[2] << (amp + (rest != 0 ? 1u : 0u))};
  } else {
    // ComputeThinBlockDimension. At least 2 elements: 256 bytes, 16-byte
    // elements, 8 samples.
    const u32 samples_log2 = static_cast<u32>(std::countr_zero(d.samples));
    const u32 elements_log2 = block_log2 - element_log2 - samples_log2;
    const bool wide = (samples_log2 & 1) == 0 || (block_log2 & 1) != 0;
    const u32 w = (elements_log2 + (wide ? 1u : 0u)) / 2;
    blk = {u32{1} << w, u32{1} << (elements_log2 - w), 1};
  }
  u32 n_slices = next_multiple_of(d.depth, blk[2]);
  // Mip depths placed by a thick layout (thin ones store depth as slices).
  const auto mip_depth = [&](u32 i) { return is_thick ? padded_dim(d.depth, i, 1) : u32{1}; };
  const auto depth_of = [&](u32 i) { return three_d ? dim(d.depth, i, 1) : u32{1}; };
  const auto width = [&](u32 i) { return dim(d.width, i, d.block); };
  const auto height = [&](u32 i) { return dim(d.height, i, d.block); };

  Layout l;
  std::vector<Mip>& out = l.mips;
  out.reserve(d.mips);
  u32 tail_first = d.mips;
  u64 chain = 0;
  if (d.mips == 1) {
    out.push_back(Mip{
        .width = width(0),
        .height = height(0),
        .depth = depth_of(0),
        .pitch = next_multiple_of(width(0), blk[0]),
        .rows = next_multiple_of(height(0), blk[1]),
        .depth_pitch = three_d ? n_slices : 1,
        .offset = 0,
        .tail = std::nullopt,
    });
    chain = u64{out[0].pitch} * u64{out[0].rows} * bpe * u64{d.samples};
  } else {
    // GetMipTailDim: the largest mip the tail takes.
    std::array<u32, 3> tail_max = blk;
    if (is_thick) {
      switch (block_log2 % 3) {
        case 0: tail_max[1] >>= 1; break;
        case 1: tail_max[0] >>= 1; break;
        default: tail_max[2] >>= 1; break;
      }
    } else {
      tail_max[0] >>= 1;
    }
    // GetMaxNumMipsInTail; 256-byte blocks have no tail
    // (`ComputeSurfaceInfoMicroTiled`).
    const u32 effective = is_thick ? block_log2 - (block_log2 - 8) / 3 : block_log2;
    u32 max_in_tail;
    if (effective == 8) max_in_tail = 0;
    else if (effective >= 9 && effective <= 11) max_in_tail = 1 + (u32{1} << (effective - 9));
    else max_in_tail = effective - 4;
    // dsMipmapHtileFix: 8- and 16-bit depth enter the tail as 32-bit.
    std::array<u32, 3> fixed = tail_max;
    if (d.swizzle.z_order() && element_log2 <= 1) {
      const u32* b = kBlock256_2d[element_log2];
      fixed[0] /= b[0] / kBlock256_2d[2][0];
      fixed[1] /= b[1] / kBlock256_2d[2][1];
    }
    std::vector<u64> sizes;
    sizes.reserve(d.mips);
    for (u32 i = 0; i < d.mips; ++i) {
      const u32 w = padded_dim(d.width, i, d.block);
      const u32 h = padded_dim(d.height, i, d.block);
      if (w <= fixed[0] && h <= fixed[1] && d.mips - i <= max_in_tail) {
        tail_first = i;
        chain += block_bytes / u64{blk[2]};
        break;
      }
      const u32 pitch = next_multiple_of(w, blk[0]);
      const u32 rows = next_multiple_of(h, blk[1]);
      const u32 depth = next_multiple_of(mip_depth(i), blk[2]);
      const u64 one = u64{pitch} * u64{rows} * bpe;
      chain += one;
      sizes.push_back(one * u64{blk[2]});
      out.push_back(Mip{
          .width = width(i),
          .height = height(i),
          .depth = depth_of(i),
          .pitch = pitch,
          .rows = rows,
          .depth_pitch = three_d ? depth : 1,
          .offset = 0,
          .tail = std::nullopt,
      });
    }
    // Standard mips from the smallest up, after the tail block. `mips` and
    // `sizes` hold tail_first entries each here.
    u64 at = tail_first < d.mips ? block_bytes : 0;
    for (usize i = tail_first; i-- > 0;) {
      out[i].offset = at;
      at += sizes[i];
    }
    const u32 micro[2] = {is_thick ? kBlock256_3d[element_log2][0] : kBlock256_2d[element_log2][0],
                          is_thick ? kBlock256_3d[element_log2][1] : kBlock256_2d[element_log2][1]};
    u32 pitch = tail_max[0];
    u32 rows = tail_max[1];
    for (u32 i = tail_first; i < d.mips; ++i) {
      // A tail starts at a mip with mips - i <= max_in_tail, so this does
      // not wrap, and m is at most 11.
      const u32 m = max_in_tail - 1 - (i - tail_first);
      const u32 offset_in_tail = m > 6 ? u32{16} << m : m << 8;
      // Address bits 8.. of the offset, odd ones x, even ones y.
      const auto bits = [&](u32 from) {
        u32 sum = 0;
        for (u32 b = 0; b < 6; ++b) sum += ((offset_in_tail >> (from + 2 * b)) & 1) << b;
        return sum;
      };
      u32 x = bits(9);
      u32 y = bits(8);
      if ((block_log2 & 1) != 0) {
        std::swap(x, y);
        if ((element_log2 & 1) != 0) {
          y = (y << 1) | (x & 1);
          x >>= 1;
        }
      }
      out.push_back(Mip{
          .width = width(i),
          .height = height(i),
          .depth = depth_of(i),
          .pitch = pitch,
          .rows = rows,
          .depth_pitch = is_thick ? next_multiple_of(mip_depth(i), kBlock256_3d[element_log2][2]) : 1,
          .offset = 0,
          .tail = Tail{.offset = offset_in_tail, .x = x * micro[0], .y = y * micro[1]},
      });
      pitch = std::max(pitch >> 1, micro[0]);
      rows = std::max(rows >> 1, micro[1]);
    }
  }
  // Thick layouts store each depth slab's chain together.
  const u64 slab = is_thick ? u64{blk[2]} : 1;
  chain *= slab;
  n_slices /= blk[2];
  const bool can_address = !d.swizzle.xor_() && d.samples == 1;
  if (can_address) {
    const usize kind = is_thick ? 2 : (d.swizzle.display() ? 1 : 0);
    const std::array<std::vector<u32>, 3> bits = pattern(kind, element_log2, block_log2);
    for (usize axis = 0; axis < 3; ++axis) {
      l.pattern_[axis] = spread(bits[axis]);
      // row() and column() index the pattern with a coordinate modulo the
      // block dimension, which the Rust bounds-checks (a panic). The micro
      // patterns and the block dimensions agree for every mode, so this
      // never fails; it is what makes those lookups safe.
      if (l.pattern_[axis].size() != blk[axis]) return fail_internal();
    }
  }
  l.desc = d;
  l.block = blk;
  l.thick = is_thick;
  l.slices = n_slices;
  l.slice_size = chain;
  l.size = chain * u64{n_slices};
  l.alignment = block_bytes;
  l.first_tail_mip = tail_first;
  return l;
}

// The slice and the depth inside it for `z` (an array slice or a 3D depth
// slice).
Layout::Split Layout::split(u32 z) const noexcept {
  if (thick) return {z / block[2], z % block[2]};
  return {z, 0};
}

Result<u64> Layout::offset(u32 mip, u32 x, u32 y, u32 z) const noexcept {
  if (mip >= mips.size()) return fail(TexError::Invalid);
  const Mip& m = mips[mip];
  const u32 depth = desc.dimension == Dimension::Tex3d ? m.depth : slices;
  const bool inside = x < m.width && y < m.height && z < depth;
  if (!inside || !addressable()) return fail(inside ? TexError::Unsupported : TexError::Invalid);
  const Split s = split(z);
  const u64 base = u64{s.slice} * slice_size + m.offset;
  if (desc.swizzle == Swizzle::kLinear) {
    const u64 r = u64{y} * u64{m.pitch} + u64{x};
    return base + r * u64{desc.element_bytes};
  }
  return base + row(m, y, s.z) + column(m, x);
}

// The part of an address that depends on the row (and depth in a thick
// block). Only for addressable tiled layouts: pattern_[axis] then has
// block[axis] entries (checked in make_tiled()), and `z` is below block[2].
u64 Layout::row(const Mip& m, u32 y, u32 z) const noexcept {
  const u32 bw = block[0];
  const u32 bh = block[1];
  const u32 shift = static_cast<u32>(std::countr_zero(alignment));
  // In the tail the pattern of the shifted position gives the mip's
  // offset inside the tail block.
  const u32 ty = y + (m.tail ? m.tail->y : 0);
  const u64 blocks = u64{ty / bh} * u64{m.pitch / bw};
  return (blocks << shift) + u64{pattern_[1][ty % bh] | pattern_[2][z]};
}

// The part of an address that depends on the column.
u64 Layout::column(const Mip& m, u32 x) const noexcept {
  const u32 bw = block[0];
  const u32 tx = x + (m.tail ? m.tail->x : 0);
  return (u64{tx / bw} << std::countr_zero(alignment)) + u64{pattern_[0][tx % bw]};
}

u32 Layout::subresource_depth(u32 mip) const noexcept { return mip < mips.size() ? mips[mip].depth : 0; }

u64 Layout::bytes_from(u32 first) const noexcept {
  const bool whole = first == 0 || slices != 1 || thick || desc.dimension == Dimension::Tex3d ||
                     desc.samples != 1 || first >= desc.mips;
  // mips.size() equals desc.mips; the second test keeps the loop in bounds
  // whatever a caller did to the public fields.
  if (whole || first >= mips.size()) return size;
  u64 most = 0;
  for (usize i = first; i < mips.size(); ++i) {
    const Mip& m = mips[i];
    const u64 end = m.tail ? alignment : m.offset + u64{m.pitch} * u64{m.rows} * u64{desc.element_bytes};
    most = std::max(most, end);
  }
  return std::min(most, size);
}

Result<void> Layout::detile(std::span<const u8> tiled, u32 mip, u32 slice, std::span<u8> linear,
                            usize row_pitch, usize depth_pitch) const {
  return walk(true, tiled, linear, mip, slice, row_pitch, depth_pitch);
}

Result<void> Layout::tile(std::span<u8> tiled, u32 mip, u32 slice, std::span<const u8> linear, usize row_pitch,
                          usize depth_pitch) const {
  return walk(false, linear, tiled, mip, slice, row_pitch, depth_pitch);
}

// Copies contiguous runs in one direction between the two layouts.
Result<void> Layout::walk(bool to_linear, std::span<const u8> src, std::span<u8> dst, u32 mip, u32 slice,
                          usize row_pitch, usize depth_pitch) const {
  if (mip >= mips.size()) return fail(TexError::Invalid);
  const Mip& m = mips[mip];
  const u32 depth = m.depth;
  u32 first = slice;
  if (desc.dimension == Dimension::Tex3d) {
    if (slice != 0) return fail(TexError::Invalid);
    first = 0;
  }
  if (first >= slices) return fail(TexError::Invalid);
  if (!addressable()) return fail(TexError::Unsupported);
  const usize n = desc.element_bytes;
  const usize bytes = usize{m.width} * n;
  // A mip's depth and height are at least 1 (dim() gives no 0), so the
  // subtractions do not wrap.
  const std::optional<usize> depth_offset = checked_mul(usize{depth} - 1, depth_pitch);
  const std::optional<usize> row_offset = checked_mul(usize{m.height} - 1, row_pitch);
  if (!depth_offset || !row_offset) return fail(TexError::TooSmall);
  const std::optional<usize> rows_end = checked_add(*depth_offset, *row_offset);
  if (!rows_end) return fail(TexError::TooSmall);
  const std::optional<usize> need = checked_add(*rows_end, bytes);
  if (!need) return fail(TexError::TooSmall);
  const usize tiled_len = to_linear ? src.size() : dst.size();
  const usize linear_len = to_linear ? dst.size() : src.size();
  if (u64{tiled_len} < bytes_from(mip) || linear_len < *need || row_pitch < bytes) {
    return fail(TexError::TooSmall);
  }
  const bool is_linear = desc.swizzle == Swizzle::kLinear;
  // The row and depth contribute one common base to every column, so the
  // same contiguous runs repeat on every row, including mip tails.
  std::vector<Run> runs;
  if (!is_linear) {
    usize first_linear = 0;
    usize first_tiled = static_cast<usize>(column(m, 0));
    for (u32 x = 1; x < m.width; ++x) {
      const usize col = static_cast<usize>(column(m, x));
      const usize at = usize{x} * n;
      if (col != first_tiled + (at - first_linear)) {
        runs.push_back(Run{first_tiled, first_linear, at - first_linear});
        first_tiled = col;
        first_linear = at;
      }
    }
    runs.push_back(Run{first_tiled, first_linear, bytes - first_linear});
  }
  // A mip can end partway through the last run. Check the other runs once
  // so each row can copy them as fixed-size chunks.
  const std::span<const Run> all(runs);
  const usize body_len = runs.empty() ? 0 : runs.size() - 1;
  const std::span<const Run> body = all.first(body_len);
  const std::span<const Run> last = all.subspan(body_len);
  usize chunk_size = 0;  // 0: runs differ
  if (!body.empty()) {
    const usize len0 = body[0].len;  // never 0: runs hold whole elements
    const bool same = std::all_of(body.begin(), body.end(),
                                  [&](const Run& r) { return r.len == len0 && r.tiled % len0 == 0; });
    if (same) chunk_size = len0;
  }
  for (u32 z = 0; z < depth; ++z) {
    const Split s = split(first + z);
    const u64 base = u64{s.slice} * slice_size + m.offset;
    for (u32 y = 0; y < m.height; ++y) {
      const usize linear_row = usize{z} * depth_pitch + usize{y} * row_pitch;
      bool ok;
      if (is_linear) {
        const u64 tiled_row = base + u64{y} * u64{m.pitch} * u64{n};
        ok = copy_run(to_linear, src, dst, static_cast<usize>(tiled_row), linear_row, bytes);
      } else {
        const usize tiled_row = static_cast<usize>(base + row(m, y, s.z));
        if (chunk_size == 8 && tiled_row % 8 == 0) {
          ok = copy_chunks<8>(to_linear, src, dst, body, tiled_row, linear_row);
        } else if (chunk_size == 16 && tiled_row % 16 == 0) {
          ok = copy_chunks<16>(to_linear, src, dst, body, tiled_row, linear_row);
        } else if (chunk_size == 32 && tiled_row % 32 == 0) {
          ok = copy_chunks<32>(to_linear, src, dst, body, tiled_row, linear_row);
        } else {
          ok = copy_runs(to_linear, src, dst, body, tiled_row, linear_row);
        }
        ok = ok && copy_runs(to_linear, src, dst, last, tiled_row, linear_row);
      }
      // The Rust panics (slice index out of range) where a copy would
      // leave a buffer; rows already copied stay copied.
      if (!ok) return fail_internal();
    }
  }
  return {};
}

std::optional<Format> format(u32 dxgi) noexcept {
  const auto in = [dxgi](u32 lo, u32 hi) { return dxgi >= lo && dxgi <= hi; };
  if (in(1, 4)) return Format{16, 1, false};
  if (in(9, 18)) return Format{8, 1, false};
  if (in(19, 22) || in(44, 47)) return Format{4, 1, true};
  if (in(23, 43) || dxgi == 67 || in(87, 93) || dxgi == 116 || dxgi == 117) return Format{4, 1, false};
  if (in(48, 59) || dxgi == 85 || dxgi == 86 || dxgi == 115) return Format{2, 1, false};
  if (in(118, 120)) return Format{2, 1, true};
  if (in(60, 65)) return Format{1, 1, false};
  if (in(70, 72) || in(79, 81)) return Format{8, 4, false};
  if (in(73, 78) || in(82, 84) || in(94, 99)) return Format{16, 4, false};
  return std::nullopt;
}

Result<Texture> Texture::make(const TextureDesc& desc) {
  const std::optional<Format> f = format(desc.format);
  if (!f) return fail(TexError::Invalid);
  const u32 depth3d = desc.dimension == Dimension::Tex3d ? desc.depth_or_array : 1;
  const u32 largest = std::max(std::max(std::max(desc.width, desc.height), depth3d), u32{1});
  const u32 mips = desc.mips == 0 ? 32 - static_cast<u32>(std::countl_zero(largest)) : desc.mips;
  const auto plane = [&](u32 bytes) {
    return Desc{
        .dimension = desc.dimension,
        .width = desc.width,
        .height = desc.height,
        .depth = desc.depth_or_array,
        .mips = mips,
        .element_bytes = bytes,
        .block = f->block,
        .samples = std::max(desc.samples, u32{1}),
        .swizzle = desc.swizzle,
    };
  };
  Texture t;
  {
    Result<Layout> color = Layout::make(plane(f->bytes));
    if (!color) return std::unexpected(color.error());
    t.planes.push_back(Plane{.offset = 0, .stencil = false, .layout = std::move(*color)});
  }
  if (f->stencil) {
    Result<Layout> stencil = Layout::make(plane(1));
    if (!stencil) return std::unexpected(stencil.error());
    // Alignments are 256 bytes or a block size, never 0.
    const u64 offset = next_multiple_of64(t.planes[0].layout.size, stencil->alignment);
    t.planes.push_back(Plane{.offset = offset, .stencil = true, .layout = std::move(*stencil)});
  }
  const Plane& last = t.planes.back();
  t.size = last.offset + last.layout.size;
  for (const Plane& p : t.planes) t.alignment = std::max(t.alignment, p.layout.alignment);
  return t;
}

}  // namespace larp::tex
