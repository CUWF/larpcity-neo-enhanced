// The pure state and layout helpers of larp-gpu host.rs (pc_state,
// texture_state, legal_for) and barriers.rs (the D3D12_BARRIER_LAYOUT
// numbers, WHOLE, side, made_in, state_layout) that resource.rs needs. They
// take nothing from the host device, so they are ported ahead of their
// modules, whose ports take them over.
#pragma once

#include <array>

#include "larp/core/base.h"

namespace larp::gpu::host_states {

// Resource states without the console's own bits (compression hints from
// bit 25 up), which the host rejects.
[[nodiscard]] constexpr u32 pc_state(u32 state) noexcept { return state & 0x01ff'ffffu; }

// A console state as a host texture state: PC bits only, and none of the
// buffer-only ones the console allows on textures (vertex, constant and
// index buffer, stream out, indirect arguments, as in "generic read").
[[nodiscard]] constexpr u32 texture_state(u32 state) noexcept {
  constexpr u32 kBufferOnly = 0x1 | 0x2 | 0x100 | 0x200;
  return pc_state(state) & ~kBufferOnly;
}

// `state` without the bits a host texture's flags `flags` forbid: the
// console lets the title name states its own resources allow (unordered
// access on a depth target, whose host copy cannot have both).
[[nodiscard]] constexpr u32 legal_for(u32 flags, u32 state) noexcept {
  // (flag, set or clear forbids, state bits): render target, unordered
  // access, depth, denied shader resource.
  struct Forbidden {
    u32 flag;
    bool deny;
    u32 bits;
  };
  constexpr Forbidden kForbidden[4] = {
      {0x1, false, 0x4}, {0x4, false, 0x8}, {0x2, false, 0x10 | 0x20}, {0x8, true, 0x40 | 0x80}};
  for (const Forbidden& f : kForbidden)
    if (((flags & f.flag) != 0) == f.deny) state &= ~f.bits;
  return state;
}

}  // namespace larp::gpu::host_states

namespace larp::gpu::barriers {

inline constexpr u32 kSyncNone = 0;
inline constexpr u32 kSyncAll = 0x1;
inline constexpr u32 kSyncCopy = 0x200;
inline constexpr u32 kAccessCommon = 0;
inline constexpr u32 kAccessShaderResource = 0x80;
inline constexpr u32 kAccessCopySource = 0x800;
inline constexpr u32 kAccessNoAccess = 0x8000'0000u;
// D3D12_BARRIER_LAYOUT values; 31 is the console's for a back buffer handed
// to the display.
inline constexpr u32 kLayoutUndefined = 0xffff'ffffu;
inline constexpr u32 kLayoutCommon = 0;
inline constexpr u32 kLayoutGenericRead = 1;
inline constexpr u32 kLayoutRenderTarget = 2;
inline constexpr u32 kLayoutUnorderedAccess = 3;
inline constexpr u32 kLayoutDepthStencilWrite = 4;
inline constexpr u32 kLayoutDepthStencilRead = 5;
inline constexpr u32 kLayoutShaderResource = 6;
inline constexpr u32 kLayoutCopySource = 7;
inline constexpr u32 kLayoutCopyDest = 8;
inline constexpr u32 kLayoutResolveSource = 9;
inline constexpr u32 kLayoutResolveDest = 10;
inline constexpr u32 kLayoutShadingRateSource = 11;
inline constexpr u32 kLayoutDirectGenericRead = 19;
inline constexpr u32 kLayoutDisplayed = 31;

// A texture barrier's first mip level when it names every subresource.
inline constexpr u32 kAllSubresources = 0xffff'ffffu;
// Every subresource of a texture, as a barrier's range (first mip, mips,
// first slice, slices, first plane, planes; or an index with no mip count).
inline constexpr std::array<u32, 6> kWhole = {kAllSubresources, 0, 0, 0, 0, 0};

// One side of a title texture entry on the host: the layout, access and sync
// of the title's (layout, access, sync). `depth_unordered`: the texture is a
// depth texture the title also asks unordered access for.
struct Side {
  u32 layout, access, sync;
  friend constexpr bool operator==(const Side&, const Side&) = default;
};
[[nodiscard]] constexpr Side side(u32 layout, u32 access, u32 sync, bool depth_unordered) noexcept {
  // (ALL names every stage: no other bit goes with it. NONE goes with no access.)
  const auto with_copy = [](u32 s) { return ((s & kSyncAll) != 0 || s == kSyncNone) ? s : (s | kSyncCopy); };
  Side out{layout, access, sync};
  if (layout == kLayoutDisplayed) {
    out = {kLayoutCommon, kAccessCommon, kSyncAll};
  } else if (layout == kLayoutUnorderedAccess && depth_unordered) {
    out = access == kAccessNoAccess ? Side{kLayoutCommon, access, sync}
                                    : Side{kLayoutCommon, kAccessCommon, with_copy(sync)};
  } else if (layout == kLayoutShaderResource || layout == kLayoutGenericRead || layout == kLayoutDirectGenericRead) {
    const u32 l = layout == kLayoutShaderResource ? kLayoutGenericRead : layout;
    out = access != kAccessNoAccess && (access & kAccessShaderResource) != 0
              ? Side{l, access | kAccessCopySource, with_copy(sync)}
              : Side{l, access, sync};
  }
  // The enhanced barriers specification requires NONE to pair with NO_ACCESS
  // and ALL to stand alone. Malformed title scopes are widened.
  if ((out.sync & kSyncAll) != 0 || (out.sync == kSyncNone && out.access != kAccessNoAccess)) out.sync = kSyncAll;
  return out;
}

// The layout a title texture's host texture is made in for the layout the
// title creates it with (side's; a texture the title creates in no layout, a
// member of its alias pool, in the common one: the first barrier that names
// it leaves UNDEFINED, which any layout may be left as).
[[nodiscard]] constexpr u32 made_in(u32 layout, bool depth_unordered) noexcept {
  const u32 l = side(layout, kAccessCommon, kSyncAll, depth_unordered).layout;
  return l == kLayoutUndefined ? kLayoutCommon : l;
}

// A legacy resource state the title creates a texture in, as the layout the
// enhanced barriers specification gives a texture created in it.
[[nodiscard]] constexpr u32 state_layout(u32 state) noexcept {
  const u32 s = host_states::texture_state(state);
  switch (s) {
    case 0: return kLayoutCommon;
    case 0x4: return kLayoutRenderTarget;
    case 0x8: return kLayoutUnorderedAccess;
    case 0x10: return kLayoutDepthStencilWrite;
    case 0x20: return kLayoutDepthStencilRead;
    case 0x40:
    case 0x80:
    case 0xc0: return kLayoutShaderResource;
    case 0x400: return kLayoutCopyDest;
    case 0x800: return kLayoutCopySource;
    case 0x1000: return kLayoutResolveDest;
    case 0x2000: return kLayoutResolveSource;
    case 0x100'0000: return kLayoutShadingRateSource;
    default:
      // Several read states together: with the depth read, the direct
      // queue's (every host queue is one), which holds it.
      return (s & 0x20) != 0 ? kLayoutDirectGenericRead : kLayoutGenericRead;
  }
}

}  // namespace larp::gpu::barriers
