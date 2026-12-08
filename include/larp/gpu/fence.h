// Fences (port of larp-gpu fence.rs): a 64-bit value and the events waiting
// for it. Only signals (the title's, later our queues') move one.
//
// What a fence asks of unported parts (host's late submissions, frame-wait
// statistics, the queue's held work) goes through FenceHooks.
#pragma once

#include <array>

#include "larp/gpu/object.h"
#include "larp/gpu/pageable.h"

namespace larp::gpu::fence {

using object::Hresult;
using object::Iid;
using object::This;

inline constexpr std::array<Iid, 4> kFenceIids = {
    object::guid(0x0a753dcf, 0xc4d8, 0x4b91, {0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76}),
    kPageableIids[0],
    kPageableIids[1],
    kPageableIids[2],
};

struct FenceHooks {
  bool (*host_late)() = nullptr;                     // larp_gpu::host::late
  void (*host_settle_for_fence)() = nullptr;         // larp_gpu::host::settle_for_fence
  void (*reached)(uptr fence, u64 value) = nullptr;  // larp_gpu::framewaits::reached
  void (*queue_release_held)() = nullptr;            // queue::release_held(false, Releaser::Fence)
};
void set_fence_hooks(const FenceHooks& hooks) noexcept;
[[nodiscard]] FenceHooks fence_hooks() noexcept;

// Device method (slot 0x120).
Hresult create(This device, u64 initial, u32 flags, const Iid* iid, This* out);

// The value, for the layer's own looks.
[[nodiscard]] u64 value(This fence);
// Moves the fence to `value` and sets the events that waited for it.
void set(This fence, u64 value);
// The queue's and the title's Signal: set, then a queue that waited for it
// runs what it held.
Hresult signal(This fence, u64 value);

}  // namespace larp::gpu::fence
