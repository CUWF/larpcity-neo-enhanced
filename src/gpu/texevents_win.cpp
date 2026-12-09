#include "larp/gpu/texevents.h"

#include <windows.h>
#include <d3d12.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <tuple>

#include "larp/core/hash.h"
#include "larp/core/log.h"

namespace larp::gpu::texevents {
namespace {

constexpr std::string_view kModule = "larp_gpu::texevents";
constexpr u32 kBuffer = 1;

TexeventsHooks g_hooks;

// Shapes by description key, first level shown and whether the texture is a
// mip handle's; null: the layout library does not know the description.
std::mutex g_shapes_mu;
std::map<std::tuple<resource::Words, u32, bool>, std::shared_ptr<const Shape>> g_shapes;

}  // namespace

void set_texevents_hooks(const TexeventsHooks& hooks) noexcept { g_hooks = hooks; }
const TexeventsHooks& texevents_hooks() noexcept { return g_hooks; }

bool Shape::meets(u64 start, u64 from, u64 to) const noexcept {
  if (runs.size() > 1) {
    for (const auto& [at, run_len] : runs)
      if (start + at < to && start + at + run_len > from) return true;
    return false;
  }
  return start < to && start + (len > 1 ? len : 1) > from;
}

bool takes(const descriptor::View& view) {
  const auto* const p = std::get_if<descriptor::Placed>(&view);
  if (p == nullptr || p->unordered || p->resource[0] == kBuffer) return false;
  const u64 at = detail::address(p->desc);
  return descriptor::mip_is_handle(at) || !resource::object_at(at).has_value();
}

std::shared_ptr<const Shape> shape(const resource::Words& key, u32 first, bool handle) {
  const std::tuple<resource::Words, u32, bool> k{key, first, handle};
  {
    const std::lock_guard lock(g_shapes_mu);
    if (const auto found = g_shapes.find(k); found != g_shapes.end()) return found->second;
  }
  std::shared_ptr<const Shape> made;
  if (auto s = detail::make_shape(key, first, handle)) made = std::make_shared<const Shape>(std::move(*s));
  const std::lock_guard lock(g_shapes_mu);
  g_shapes.insert_or_assign(k, made);
  return made;
}

std::shared_ptr<const Shape> handle_shape(const resource::Words& key, u32 first) { return shape(key, first, true); }

namespace detail {

std::optional<std::vector<std::pair<u64, u64>>> runs(const tex::Layout& layout, u32 first) {
  const tex::Desc& d = layout.desc;
  if (first == 0 || first >= d.mips) return std::vector<std::pair<u64, u64>>{{0, layout.size}};
  if (layout.slices == 1) return std::vector<std::pair<u64, u64>>{{0, layout.bytes_from(first)}};
  if (layout.thick || d.dimension == tex::Dimension::Tex3d || d.samples != 1) return std::nullopt;
  std::optional<u64> most;
  for (usize i = first; i < layout.mips.size(); ++i) {
    const tex::Mip& m = layout.mips[i];
    const u64 end = m.tail ? layout.alignment : m.offset + u64{m.pitch} * u64{m.rows} * u64{d.element_bytes};
    if (!most || end > *most) most = end;
  }
  const u64 end = std::min(most.value_or(layout.slice_size), layout.slice_size);
  std::vector<std::pair<u64, u64>> out;
  out.reserve(layout.slices);
  for (u64 s = 0; s < layout.slices; ++s) out.emplace_back(s * layout.slice_size, end);
  return out;
}

std::vector<std::pair<u64, u64>> union_runs(std::vector<std::pair<u64, u64>> all) {
  std::sort(all.begin(), all.end());
  std::vector<std::pair<u64, u64>> out;
  out.reserve(all.size());
  for (const auto& [at, len] : all) {
    if (!out.empty() && out.back().first + out.back().second >= at)
      out.back().second = std::max(out.back().second, at + len - out.back().first);
    else
      out.emplace_back(at, len);
  }
  return out;
}

std::array<u8, 32> hash_runs(std::span<const u8> bytes, std::span<const std::pair<u64, u64>> runs) {
  if (runs.size() == 1 && runs[0].first == 0) return blake3_256(bytes.first(static_cast<usize>(runs[0].second)));
  // (BLAKE3 of the runs one after another.)
  std::vector<u8> joined;
  for (const auto& [at, len] : runs) {
    const auto piece = bytes.subspan(static_cast<usize>(at), static_cast<usize>(len));
    joined.insert(joined.end(), piece.begin(), piece.end());
  }
  return blake3_256(joined);
}

bool unaligned_blocks() {
  static const bool on = [] {
    ID3D12Device* const device = g_hooks.host_device != nullptr ? g_hooks.host_device() : nullptr;
    if (device == nullptr) return false;
    D3D12_FEATURE_DATA_D3D12_OPTIONS8 o{};
    const bool yes = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS8, &o, sizeof o)) &&
                     o.UnalignedBlockTexturesSupported != FALSE;
    log_text(Level::Debug, kModule,
             std::string("texture events: block-compressed host textures that start at a level smaller than the "
                         "block") +
                 (yes ? " are made with that level on top" : " keep the title's top level") +
                 " unaligned_blocks=" + (yes ? "true" : "false"));
    return yes;
  }();
  return on;
}

std::optional<Held> held_levels(const tex::Layout& layout, u32 first, bool handle, bool unaligned_ok) {
  const u32 mips = layout.desc.mips;
  if (layout.desc.swizzle.xor_() || mips == 0) return std::nullopt;
  const bool shown = first > 0 && first < mips;
  const u32 held = shown && (layout.bytes_from(first) < layout.size || handle) ? first : 0;
  const u32 block = layout.desc.block > 1 ? layout.desc.block : 1;
  const auto top = [held](u32 n) { return std::max(n >> held, u32{1}); };
  const bool unaligned = block > 1 && (top(layout.desc.width) % block != 0 || top(layout.desc.height) % block != 0);
  const u32 base = held > 0 && unaligned && !unaligned_ok ? 0 : held;
  return Held{base, held, layout.bytes_from(held)};
}

std::optional<Shape> make_shape(const resource::Words& key, u32 first, bool handle) {
  std::optional<tex::Layout> layout = resource::placed_layout(key);
  if (!layout) return std::nullopt;
  const u32 mips = layout->desc.mips;
  if (layout->desc.swizzle.xor_() || mips == 0) return std::nullopt;
  // (The host is asked only where the answer decides: as the Rust's `&&`.)
  std::optional<Held> held = held_levels(*layout, first, handle, true);
  if (held && held->held > 0 && held_levels(*layout, first, handle, false)->base != held->base && !unaligned_blocks())
    held = held_levels(*layout, first, handle, false);
  if (!held) return std::nullopt;
  Shape s;
  s.base = held->base;
  s.held = held->held;
  s.levels = mips - held->base;
  s.size = static_cast<usize>(held->size);
  s.runs = {{0, held->size}};
  s.len = resource::placed_bytes_from(key, first).value_or(held->size);
  s.desc = resource::placed_desc_from(key, held->base, mips);
  s.layout = std::move(*layout);
  s.footprints_cell = std::make_shared<FootprintsCell>();
  return s;
}

bool from_level(std::array<u32, 10>& w, u32 base, u32 held, u32 levels) noexcept {
  // Where the minimum level clamp is, by view dimension (1D, 1D array, 2D,
  // 2D array, 3D, cube, cube array); the most detailed level and the level
  // count are words 4 and 5 in all of them.
  usize clamp_at = 0;
  switch (w[1]) {
    case 2:
    case 8:
    case 9: clamp_at = 6; break;
    case 3:
    case 10: clamp_at = 8; break;
    case 4: clamp_at = 7; break;
    case 5: clamp_at = 9; break;
    default: return false;
  }
  if (levels < 1) levels = 1;
  const u32 first = w[4], count = w[5];
  const u32 from = std::max(first, held);
  const u32 host_first = std::min(from > base ? from - base : 0, levels - 1);
  if (count != ~u32{0}) {
    const u64 end = std::min<u64>(u64{first} + count, ~u32{0});
    const u64 past_base = end > base ? end - base : 0;
    const u64 shown = past_base > host_first ? past_base - host_first : 0;
    w[5] = static_cast<u32>(std::clamp<u64>(shown, 1, levels - host_first));
  }
  w[4] = host_first;
  f32 clamp = 0;
  std::memcpy(&clamp, &w[clamp_at], 4);
  // (f32::max: the other operand for a NaN.)
  const f32 moved = clamp - static_cast<f32>(base);
  const f32 kept = moved > 0.0f ? moved : 0.0f;
  std::memcpy(&w[clamp_at], &kept, 4);
  return true;
}

bool same_but_place(const resource::Words& old_key, const std::array<u32, 10>& old, const resource::Words& new_key,
                    const std::array<u32, 16>& fresh) noexcept {
  const u32 dimension = fresh[1];
  const bool taken = dimension == 4 || dimension == 5 || dimension == 8 || dimension == 9 || dimension == 10;
  const bool array = dimension == 5 || dimension == 10;
  return old_key == new_key && old[0] == fresh[0] && old[1] == fresh[1] && taken &&
         (!array || (old[6] == fresh[6] && old[7] == fresh[7])) &&
         resource::first_mip(old) == resource::first_mip(fresh);
}

bool same_texture(const resource::Words& old_key, const std::array<u32, 10>& old, const resource::Words& new_key,
                  const std::array<u32, 16>& fresh) noexcept {
  const u32 dimension = fresh[1];
  const bool taken = dimension == 4 || dimension == 5 || dimension == 8 || dimension == 9 || dimension == 10;
  if (old[0] != fresh[0] || old[1] != dimension || !taken) return false;
  // Arrays: the first slice (face) and the count.
  if ((dimension == 5 || dimension == 10) && (old[6] != fresh[6] || old[7] != fresh[7])) return false;
  // The description's words but size and levels: dimension, alignment,
  // format, samples, layout, flags; slices (the low half of word 7).
  static constexpr std::array<usize, 8> kSame = {0, 2, 3, 8, 9, 10, 11, 12};
  for (const usize i : kSame)
    if (old_key[i] != new_key[i]) return false;
  if ((old_key[7] & 0xFFFF) != (new_key[7] & 0xFFFF)) return false;
  if (old_key == new_key) return resource::first_mip(old) != resource::first_mip(fresh);
  const u32 old_levels = old_key[7] >> 16, new_levels = new_key[7] >> 16;
  const bool old_big = old_levels > new_levels;
  const resource::Words& big = old_big ? old_key : new_key;
  const resource::Words& little = old_big ? new_key : old_key;
  const u32 shift = old_big ? old_levels - new_levels : new_levels - old_levels;
  // Width (word 4; word 5 its high half) and height (word 6).
  return shift >= 1 && shift < 16 && big[5] == 0 && little[5] == 0 && std::max(big[4] >> shift, u32{1}) == little[4] &&
         std::max(big[6] >> shift, u32{1}) == little[6];
}

}  // namespace detail

}  // namespace larp::gpu::texevents
