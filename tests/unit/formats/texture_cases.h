// The texture differential test's case generator: layouts, addresses and
// tile/detile of fuzzed texture descriptions, one text line per case.
// The Rust half (refdiff-rs src/texcases.rs, on larp-formats texture.rs)
// draws the same random numbers in the same order and prints the same text.
// Used by `refdiff texture <cases>` and by texture_test.cpp, which pins the
// first cases.
#pragma once

#include <string>
#include <vector>

#include "larp/core/hash.h"
#include "larp/formats/texture.h"

namespace texcases {

using namespace larp;

struct Rng {
  u64 s;
  u64 next() {
    s += 0x9e3779b97f4a7c15ULL;
    return mix64(s);
  }
};

inline void num(std::string& s, u64 v) { s += std::to_string(v); }

inline std::string hex16(std::span<const u8> bytes) {
  const auto h = to_hex(blake3_128(bytes));
  return std::string(h.data(), h.size());
}

inline u32 extent(Rng& rng) {
  const u64 kind = rng.next() % 8;
  if (kind == 0) return static_cast<u32>(rng.next() % 17);
  if (kind <= 4) {
    const u32 p = u32{1} << (rng.next() % 13);
    const u32 adj = static_cast<u32>(rng.next() % 3);
    return p + adj - 1;  // p - 1, p, p + 1
  }
  if (kind <= 6) return static_cast<u32>(rng.next() % 300);
  return static_cast<u32>(rng.next() % 20000);
}

inline tex::Swizzle swizzle(Rng& rng) {
  static constexpr u32 kSwizzles[16] = {0, 1, 2, 5, 6, 9, 10, 17, 18, 21, 22, 23, 24, 25, 26, 27};
  if (rng.next() % 8 == 0) return tex::Swizzle{static_cast<u32>(rng.next() % 32)};
  return tex::Swizzle{kSwizzles[rng.next() % 16]};
}

inline tex::Dimension dimension(u64 v) {
  switch (v % 3) {
    case 0: return tex::Dimension::Tex1d;
    case 1: return tex::Dimension::Tex2d;
    default: return tex::Dimension::Tex3d;
  }
}

inline std::string layout_text(const tex::Layout& l) {
  std::string s = "blk=";
  num(s, l.block[0]);
  s += ',';
  num(s, l.block[1]);
  s += ',';
  num(s, l.block[2]);
  s += " t";
  num(s, l.thick ? 1 : 0);
  s += " sl";
  num(s, l.slices);
  s += " ss";
  num(s, l.slice_size);
  s += " sz";
  num(s, l.size);
  s += " al";
  num(s, l.alignment);
  s += " ft";
  num(s, l.first_tail_mip);
  s += " ad";
  num(s, l.addressable() ? 1 : 0);
  s += " mips=";
  for (const tex::Mip& m : l.mips) {
    const u64 fields[7] = {m.width, m.height, m.depth, m.pitch, m.rows, m.depth_pitch, m.offset};
    for (usize k = 0; k < 7; ++k) {
      if (k != 0) s += ',';
      num(s, fields[k]);
    }
    if (m.tail) {
      s += ',';
      num(s, m.tail->offset);
      s += '/';
      num(s, m.tail->x);
      s += '/';
      num(s, m.tail->y);
      s += '/';
      num(s, m.tail->z);
      s += ';';
    } else {
      s += ",-;";
    }
  }
  return s;
}

template <class Sink>
void texture_case(u64 i, Rng& rng, Sink& sink) {
  tex::TextureDesc desc;
  desc.dimension = dimension(rng.next());
  desc.width = extent(rng);
  desc.height = extent(rng);
  desc.depth_or_array = 1 + static_cast<u32>(rng.next() % 6);
  desc.mips = static_cast<u32>(rng.next() % 16);
  desc.format = static_cast<u32>(rng.next() % 130);
  static constexpr u32 kSamples[6] = {1, 1, 1, 2, 4, 0};
  desc.samples = kSamples[rng.next() % 6];
  desc.swizzle = swizzle(rng);
  std::string line;
  num(line, i);
  line += " tex d";
  num(line, static_cast<u32>(desc.dimension));
  line += ' ';
  num(line, desc.width);
  line += 'x';
  num(line, desc.height);
  line += 'x';
  num(line, desc.depth_or_array);
  line += " m";
  num(line, desc.mips);
  line += " f";
  num(line, desc.format);
  line += " s";
  num(line, desc.samples);
  line += " w";
  num(line, desc.swizzle.value);
  const auto t = tex::Texture::make(desc);
  if (!t) {
    line += " err";
    num(line, t.error().site);
  } else {
    line += " ok sz";
    num(line, t->size);
    line += " al";
    num(line, t->alignment);
    line += " planes=";
    for (const tex::Plane& p : t->planes) {
      line += '[';
      num(line, p.offset);
      line += ' ';
      num(line, p.stencil ? 1 : 0);
      line += ' ';
      line += layout_text(p.layout);
      line += ']';
    }
  }
  sink(line);
}

// Calls sink(const std::string&) with each line: 200 format lines, then one
// per case.
template <class Sink>
void texture_cases(u64 cases, Sink&& sink) {
  Rng rng{0x7e37};
  for (u32 dxgi = 0; dxgi < 200; ++dxgi) {
    std::string line = "fmt ";
    num(line, dxgi);
    if (const auto f = tex::format(dxgi)) {
      line += ' ';
      num(line, f->bytes);
      line += ' ';
      num(line, f->block);
      line += ' ';
      num(line, f->stencil ? 1 : 0);
    } else {
      line += " -";
    }
    sink(line);
  }
  for (u64 i = 0; i < cases; ++i) {
    if (rng.next() % 4 == 0) {
      texture_case(i, rng, sink);
      continue;
    }
    tex::Desc desc;
    desc.dimension = dimension(rng.next());
    desc.width = extent(rng);
    // The second draw happens for 1D only (the Rust's short-circuit &&).
    desc.height = (desc.dimension == tex::Dimension::Tex1d && rng.next() % 4 != 0) ? 1 : extent(rng);
    desc.depth = rng.next() % 4 == 0 ? static_cast<u32>(rng.next() % 40) : 1 + static_cast<u32>(rng.next() % 8);
    desc.mips = static_cast<u32>(rng.next() % 18);
    static constexpr u32 kElementBytes[9] = {1, 2, 4, 8, 16, 1, 4, 3, 0};
    desc.element_bytes = kElementBytes[rng.next() % 9];
    static constexpr u32 kBlock[6] = {1, 1, 1, 4, 4, 2};
    desc.block = kBlock[rng.next() % 6];
    static constexpr u32 kSamples[9] = {1, 1, 1, 1, 2, 4, 8, 0, 3};
    desc.samples = kSamples[rng.next() % 9];
    desc.swizzle = swizzle(rng);
    std::string line;
    num(line, i);
    line += " d";
    num(line, static_cast<u32>(desc.dimension));
    line += ' ';
    num(line, desc.width);
    line += 'x';
    num(line, desc.height);
    line += 'x';
    num(line, desc.depth);
    line += " m";
    num(line, desc.mips);
    line += " e";
    num(line, desc.element_bytes);
    line += " b";
    num(line, desc.block);
    line += " s";
    num(line, desc.samples);
    line += " w";
    num(line, desc.swizzle.value);
    const auto made = tex::Layout::make(desc);
    if (!made) {
      line += " err";
      num(line, made.error().site);
      sink(line);
      continue;
    }
    const tex::Layout& l = *made;
    line += " ok ";
    line += layout_text(l);
    const bool three_d = desc.dimension == tex::Dimension::Tex3d;
    const u32 mip_count = static_cast<u32>(l.mips.size());
    // offset(): two coordinates per mip, and one mip past the end.
    line += " off=";
    for (u32 mip = 0; mip <= mip_count; ++mip) {
      const tex::Mip* m = mip < mip_count ? &l.mips[mip] : nullptr;
      const u32 w = m ? m->width : 1;
      const u32 h = m ? m->height : 1;
      const u32 zd = three_d ? (m ? m->depth : 1) : l.slices;
      for (int k = 0; k < 2; ++k) {
        const u32 x = static_cast<u32>(rng.next() % (u64{w} + 2));
        const u32 y = static_cast<u32>(rng.next() % (u64{h} + 2));
        const u32 z = static_cast<u32>(rng.next() % (u64{zd} + 2));
        const auto v = l.offset(mip, x, y, z);
        if (v) {
          num(line, *v);
        } else {
          line += 'e';
          num(line, v.error().site);
        }
        line += ',';
      }
    }
    line += " sd=";
    for (u32 mip = 0; mip <= mip_count; ++mip) {
      num(line, l.subresource_depth(mip));
      line += ',';
    }
    line += " bf=";
    for (u32 first = 0; first <= l.desc.mips; ++first) {
      num(line, l.bytes_from(first));
      line += ',';
    }
    // detile and tile on textures up to 2 MiB.
    if (l.size <= (u64{2} << 20) && !l.mips.empty()) {
      std::vector<u8> tiled(static_cast<usize>(l.size));
      for (u8& b : tiled) b = static_cast<u8>(rng.next());
      line += " dt=";
      for (int k = 0; k < 3; ++k) {
        const u32 mip = static_cast<u32>(rng.next() % (u64{mip_count} + 1));
        const u32 slice = static_cast<u32>(rng.next() % (u64{l.slices} + 1));
        const tex::Mip* m = mip < mip_count ? &l.mips[mip] : nullptr;
        const usize mw = m ? m->width : 1;
        const usize mh = m ? m->height : 1;
        const usize md = m ? m->depth : 1;
        const usize n = l.desc.element_bytes;
        const usize row_pitch = mw * n + static_cast<usize>(rng.next() % 3) * n;
        const usize depth_pitch = row_pitch * mh + static_cast<usize>(rng.next() % 2) * 64;
        usize need = (md - 1) * depth_pitch + (mh - 1) * row_pitch + mw * n;
        if (rng.next() % 8 == 0 && need > 0) need -= 1;
        std::vector<u8> linear(need, 0);
        num(line, mip);
        line += '/';
        num(line, slice);
        line += ':';
        if (const auto r = l.detile(tiled, mip, slice, linear, row_pitch, depth_pitch)) {
          line += hex16(linear);
        } else {
          line += 'e';
          num(line, r.error().site);
        }
        std::vector<u8> back(static_cast<usize>(l.size), 0);
        line += '/';
        if (const auto r = l.tile(back, mip, slice, linear, row_pitch, depth_pitch)) {
          line += hex16(back);
        } else {
          line += 'e';
          num(line, r.error().site);
        }
        line += ';';
      }
    }
    sink(line);
  }
}

}  // namespace texcases
