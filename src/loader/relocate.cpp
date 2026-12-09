#include "larp/loader/relocate.h"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <tuple>

namespace larp::relocate {
namespace {

template <class T>
[[nodiscard]] T rd(uptr at) noexcept {
  T v;
  std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof v);
  return v;
}

struct Layout {
  std::vector<std::pair<u32, u32>> code;       // executable sections
  std::vector<std::pair<u32, u32>> functions;  // function table, sorted
  std::vector<u32> pointers;                   // DIR64 relocation targets
};

bool layout(uptr base, Layout& l) noexcept {
  auto u16_at = [&](usize at) { return rd<u16>(base + at); };
  auto u32_at = [&](usize at) { return rd<u32>(base + at); };
  if (u16_at(0) != 0x5A4D) return false;
  const usize pe = u32_at(0x3C);
  if (u32_at(pe) != 0x4550 || u16_at(pe + 24) != 0x20B) return false;
  const usize sections = u16_at(pe + 6);
  const usize optional = pe + 24;
  const usize first = optional + u16_at(pe + 20);
  auto directory = [&](usize i) {
    return std::pair<u32, u32>{u32_at(optional + 112 + 8 * i), u32_at(optional + 112 + 8 * i + 4)};
  };
  for (usize s = 0; s < sections; ++s) {
    const usize at = first + 40 * s;
    if ((u32_at(at + 36) & 0x20000000u) != 0)
      l.code.emplace_back(u32_at(at + 12), u32_at(at + 12) + u32_at(at + 8));
  }
  const auto [table, tsize] = directory(3);
  for (usize i = 0; i < tsize / 12; ++i) {
    const u32 b = u32_at(table + 12 * i), e = u32_at(table + 12 * i + 4);
    if (b < e) l.functions.emplace_back(b, e);
  }
  std::sort(l.functions.begin(), l.functions.end());
  const auto [relocs, rsize] = directory(5);
  usize at = relocs;
  const usize end = at + rsize;
  while (at + 8 <= end) {
    const u32 page = u32_at(at);
    const usize block = u32_at(at + 4);
    if (block < 8 || at + block > end) break;  // a block may not run past the directory
    for (usize e = at + 8; e < at + block; e += 2) {
      const u16 entry = u16_at(e);
      if ((entry >> 12) == 10) l.pointers.push_back(page + (entry & 0xFFFu));  // IMAGE_REL_BASED_DIR64
    }
    at += block;
  }
  return true;
}

struct Range {
  u32 begin, len;
  usize index;
  auto operator<=>(const Range&) const = default;
};

// The range (sorted by offset) that holds `rva`.
[[nodiscard]] std::optional<usize> holder(std::span<const Range> ranges, u32 rva) noexcept {
  const auto it = std::partition_point(ranges.begin(), ranges.end(), [&](const Range& r) { return r.begin <= rva; });
  if (it == ranges.begin()) return std::nullopt;
  const Range& r = *(it - 1);
  if (rva - r.begin < r.len) return r.index;
  return std::nullopt;
}

struct Dec {
  ZydisDecoder d;
  Dec() noexcept {
    ZydisDecoderInit(&d, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    ZydisDecoderEnableMode(&d, ZYDIS_DECODER_MODE_MPX, ZYAN_FALSE);  // as iced
  }
};
const ZydisDecoder& decoder() noexcept {
  static const Dec dec;
  return dec.d;
}

struct Insn {
  ZydisDecodedInstruction i;
  ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
  u64 ip;
  [[nodiscard]] const ZydisDecodedOperand* memory() const noexcept {
    for (u8 k = 0; k < i.operand_count_visible; ++k)
      if (ops[k].type == ZYDIS_OPERAND_TYPE_MEMORY && ops[k].mem.type != ZYDIS_MEMOP_TYPE_MIB) return &ops[k];
    return nullptr;
  }
};

// Decodes [begin, end) of the image, calling `each` with every instruction;
// int3 padding is skipped, and after bytes that are no instruction decoding
// goes on one byte further.
template <class F>
void decode(uptr base, u32 begin, u32 end, F&& each) {
  const u8* bytes = reinterpret_cast<const u8*>(base + begin);
  const usize len = end - begin;
  usize at = 0;
  Insn x;
  while (at < len) {
    if (bytes[at] == 0xCC) {
      ++at;
      continue;
    }
    usize pos = at, good = 0;
    while (pos < len) {
      if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder(), bytes + pos, len - pos, &x.i, x.ops))) break;
      x.ip = base + begin + pos;
      each(x);
      pos += x.i.length;
      good = pos - at;
    }
    at += std::max<usize>(good, 1);
  }
}

}  // namespace

std::expected<Found, MoveError> search(uptr base, std::span<const Moved> moved) {
  Layout l;
  if (!layout(base, l)) return std::unexpected(MoveError{MoveErrc::Headers});
  std::vector<Range> ranges;
  for (usize i = 0; i < moved.size(); ++i) ranges.push_back({moved[i].rva, moved[i].len, i});
  std::sort(ranges.begin(), ranges.end());
  Found out;
  if (ranges.empty()) {
    out.code = l.code;
    return out;
  }
  const u32 lowest = ranges.front().begin, highest = ranges.back().begin + ranges.back().len;

  for (const u32 at : l.pointers) {
    const u64 to = rd<u64>(base + at);
    if (to >= base && to - base <= 0xFFFFFFFFu) {
      if (auto r = holder(ranges, static_cast<u32>(to - base)))
        return std::unexpected(MoveError{MoveErrc::Pointer, *r, at});
    }
  }

  // Candidates: fields that as a RIP-relative displacement (with 0, 1, 2 or
  // 4 immediate bytes behind) or as an offset from the image base land in a range.
  std::vector<u32> candidates;
  for (const auto& [sb, se] : l.code) {
    const u8* code = reinterpret_cast<const u8*>(base + sb);
    const usize n = se - sb;
    for (usize i = 0; i + 4 <= n; ++i) {
      u32 value;
      std::memcpy(&value, code + i, 4);
      const u32 next = sb + static_cast<u32>(i) + 4 + value;
      if (next - (lowest - 4) >= highest - lowest + 4 && value - lowest >= highest - lowest) continue;
      bool hit = holder(ranges, value).has_value();
      for (const u32 tail : {0u, 1u, 2u, 4u}) hit = hit || holder(ranges, next + tail).has_value();
      if (hit) candidates.push_back(sb + static_cast<u32>(i));
    }
  }

  // The instructions around them, function by function.
  std::vector<u32> counts(moved.size(), 0);
  u32 done_until = 0;
  for (const u32 at : candidates) {
    if (at < done_until) continue;
    const auto sec = std::find_if(l.code.begin(), l.code.end(),
                                  [&](const auto& s) { return s.first <= at && at < s.second; });
    if (sec == l.code.end()) continue;
    const auto fi = std::partition_point(l.functions.begin(), l.functions.end(),
                                         [&](const auto& f) { return f.first <= at; });
    u32 begin, end;
    if (fi != l.functions.begin() && at < (fi - 1)->second) {
      begin = (fi - 1)->first;
      end = (fi - 1)->second;
    } else {
      begin = fi == l.functions.begin() ? sec->first : std::max((fi - 1)->second, sec->first);
      end = fi == l.functions.end() ? sec->second : std::min(fi->first, sec->second);
    }
    std::optional<std::pair<u32, usize>> image_relative;
    decode(base, begin, end, [&](const Insn& x) {
      const ZydisDecodedOperand* m = x.memory();
      if (m == nullptr) return;
      const u32 rva = static_cast<u32>(x.ip - base);
      const bool disp32 = x.i.raw.disp.size == 32;
      if (m->mem.base == ZYDIS_REGISTER_RIP || m->mem.base == ZYDIS_REGISTER_EIP) {
        u64 target = x.ip + x.i.length + static_cast<u64>(m->mem.disp.value);
        if (m->mem.base == ZYDIS_REGISTER_EIP) target &= 0xFFFFFFFFu;
        const u64 to = target - base;
        if (to <= 0xFFFFFFFFu) {
          if (auto r = holder(ranges, static_cast<u32>(to)); r && disp32) {
            out.sites.push_back({rva + x.i.raw.disp.offset, *r});
            ++counts[*r];
          }
        }
      } else if (m->mem.base != ZYDIS_REGISTER_NONE || m->mem.index != ZYDIS_REGISTER_NONE) {
        if (disp32) {
          if (auto r = holder(ranges, static_cast<u32>(m->mem.disp.value)); r && !image_relative)
            image_relative = std::pair{rva, *r};
        }
      }
    });
    if (image_relative)
      return std::unexpected(MoveError{MoveErrc::ImageRelative, image_relative->second, image_relative->first});
    done_until = end;
  }

  for (usize i = 0; i < moved.size(); ++i) {
    if (counts[i] != moved[i].sites)
      return std::unexpected(MoveError{MoveErrc::Sites, i, moved[i].rva, counts[i], moved[i].sites});
  }

  // The instructions that reach a range from outside it, as the caller names them.
  std::vector<Site> outside;
  for (usize r = 0; r < moved.size(); ++r) {
    for (const u32 at : moved[r].extra) {
      Insn x;
      const bool ok = ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder(), reinterpret_cast<const void*>(base + at), 15,
                                                          &x.i, x.ops));
      const ZydisDecodedOperand* m = ok ? x.memory() : nullptr;
      if (m == nullptr || (m->mem.base != ZYDIS_REGISTER_RIP && m->mem.base != ZYDIS_REGISTER_EIP) ||
          x.i.raw.disp.size != 32)
        return std::unexpected(MoveError{MoveErrc::Extra, r, at});
      outside.push_back({at + x.i.raw.disp.offset, r});
    }
    for (const auto& [field, value] : moved[r].fields) {
      if (rd<i32>(base + field) != value) return std::unexpected(MoveError{MoveErrc::Extra, r, field});
      outside.push_back({field, r});
    }
  }
  out.sites.insert(out.sites.end(), outside.begin(), outside.end());
  out.lowest = lowest;
  out.highest = highest;
  out.code = std::move(l.code);
  return out;
}

std::vector<std::optional<u32>> function_ends(uptr base, std::span<const u32> starts) {
  Layout l;
  if (!layout(base, l)) return std::vector<std::optional<u32>>(starts.size());
  std::vector<std::optional<u32>> out;
  out.reserve(starts.size());
  for (const u32 start : starts) {
    const auto fi = std::partition_point(l.functions.begin(), l.functions.end(),
                                         [&](const auto& f) { return f.first < start; });
    if (fi != l.functions.end() && fi->first == start) {
      out.push_back(fi->second);
      continue;
    }
    // A leaf has no entry: it ends with its first ret, if no function of the
    // table lies in between.
    std::optional<u32> end;
    const u32 cap = start > 0xFFFFFFFFu - 256 ? 0xFFFFFFFFu : start + 256;
    const u32 limit = std::min(fi == l.functions.end() ? 0xFFFFFFFFu : fi->first, cap);
    const bool clear = fi == l.functions.begin() || (fi - 1)->second <= start;
    if (clear) {
      const u8* bytes = reinterpret_cast<const u8*>(base + start);
      const usize len = limit - start;
      ZydisDecodedInstruction i;
      ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
      for (usize pos = 0; pos < len;) {
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder(), bytes + pos, len - pos, &i, ops))) break;
        pos += i.length;
        if (i.mnemonic == ZYDIS_MNEMONIC_RET && i.meta.branch_type != ZYDIS_BRANCH_TYPE_FAR) {
          end = start + static_cast<u32>(pos);
          break;
        }
      }
    }
    out.push_back(end);
  }
  return out;
}

}  // namespace larp::relocate
