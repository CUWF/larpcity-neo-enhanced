// WDDM video-memory residency priorities (port of larp-gpu residency.rs;
// ID3D12Device1::SetResidencyPriority).
//
// By default every D3D12 heap and committed resource has the priority NORMAL.
// On cards of 6 to 12 GiB under memory pressure the video memory manager then
// treats render targets, depth buffers, frame generation surfaces and the
// heaps of working buffers as it does cold streamed textures and staging
// buffers in system memory, and frames stall when hot resources are paged out.
//
// Four tiers, all inside D3D12's guaranteed range (LOW to HIGH; MAXIMUM is
// not guaranteed everywhere):
//  - Critical (D3D12_RESIDENCY_PRIORITY_HIGH, 0xA0010000): committed render
//    targets, depth textures and depth twins, frame generation and sharpening
//    surfaces, the heaps of card buffers (heaps::Kind::Card);
//  - Elevated (0x90000000, midway between NORMAL and HIGH): committed
//    unordered-access textures, shader-writable card buffers, CPU-visible
//    video memory;
//  - NORMAL (0x78000000), untouched: read-only streamed and sampled textures,
//    which are trimmed before the hot targets;
//  - Low (D3D12_RESIDENCY_PRIORITY_LOW, 0x50000000): upload, read-back and
//    shared staging heaps and buffers in system memory.
//
// D3D12 takes a priority for a committed resource or for a heap, never for a
// placed resource.
//
// On by default; LARP_RESIDENCY_PRIORITY=0 (or off / false / no) turns it off.
#pragma once

#include <array>
#include <optional>
#include <string_view>

#include "larp/core/base.h"

struct ID3D12Device;
struct ID3D12Heap;
struct ID3D12Resource;

namespace larp::gpu::residency {

enum class Priority : u8 {
  // Render targets, depth buffers, frame generation and sharpening surfaces,
  // heaps of card buffers.
  Critical,
  // Unordered-access textures, card buffers shaders write, CPU-visible video
  // memory: above NORMAL, below Critical.
  Elevated,
  // Upload, read-back and shared staging memory.
  Low,
};

// The D3D12_RESIDENCY_PRIORITY of a tier.
[[nodiscard]] constexpr u32 raw(Priority p) noexcept {
  switch (p) {
    case Priority::Critical: return 0xA001'0000u;
    case Priority::Elevated: return 0x9000'0000u;
    case Priority::Low: break;
  }
  return 0x5000'0000u;
}

// Whether the variable's value (none: not set) leaves the priorities on:
// anything but 0, off, false, no (any case, blanks around ignored).
[[nodiscard]] bool flag_on(std::optional<std::string_view> value) noexcept;

// Whether priorities are set (LARP_RESIDENCY_PRIORITY, read once; on by default).
[[nodiscard]] bool enabled();

// The tier of a committed texture by its D3D12_RESOURCE_FLAGS (1 render
// target, 2 depth-stencil, 4 unordered access); none leaves a read-only or
// streamed texture at NORMAL.
[[nodiscard]] constexpr std::optional<Priority> for_texture_flags(u32 flags) noexcept {
  if ((flags & (1u | 2u)) != 0) return Priority::Critical;
  if ((flags & 4u) != 0) return Priority::Elevated;
  return std::nullopt;
}

// Sets the priority of a committed resource (never a placed one: set its
// heap's).
void set_resource(ID3D12Device* device, ID3D12Resource* resource, Priority priority);
// Sets the priority of a heap, which covers every resource placed in it.
void set_heap(ID3D12Device* device, ID3D12Heap* heap, Priority priority);

// Calls that set a priority, by tier (Critical, Elevated, Low), then failures.
[[nodiscard]] std::array<u64, 4> counts() noexcept;

}  // namespace larp::gpu::residency
