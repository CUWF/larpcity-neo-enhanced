#include "larp/gpu/device.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <span>

#include "larp/core/log.h"
#include "larp/gpu/descriptor.h"
#include "larp/gpu/dxgi.h"
#include "larp/gpu/fence.h"
#include "larp/gpu/frame.h"
#include "larp/gpu/list.h"
#include "larp/gpu/pipeline.h"
#include "larp/gpu/query.h"
#include "larp/gpu/queue.h"
#include "larp/gpu/resource.h"
#include "larp/gpu/root.h"
#include "larp/gpu/signature.h"

namespace larp::gpu::device {
namespace {

std::atomic<bool> g_newer{false};

// The device, or its DXGI side.
Hresult query_interface(This self, const Iid* iid, This* out) {
  This found = nullptr;
  if (is_device(iid))
    found = self;
  else if (object::is(iid, dxgi::kDeviceIids))
    found = dxgi::device();
  return object::answer(object::kDevice, iid, found, out);
}

u32 node_count(This) { return 1; }

// Feature query 2: the highest of the requested feature levels we support.
struct FeatureLevels {
  u32 count;
  const u32* requested;
  u32 highest;
};

// Feature query 0, what an RDNA 2 GPU reports. The console's layout has one
// field more than PC's (index 11).
constexpr u32 kOptions[16] = {
    1,   // double-precision shader operations
    1,   // output-merger logic operations
    2,   // minimum precision: 16-bit
    3,   // tiled resources tier
    3,   // resource binding tier
    1,   // stencil reference from pixel shaders
    1,   // typed UAV loads of more formats
    1,   // rasterizer-ordered views
    3,   // conservative rasterization tier
    40,  // GPU address bits per resource
    0,   // 64 KiB standard swizzle
    0,   // console-only field
    0,   // cross-node sharing tier
    0,   // cross-adapter row-major textures
    1,   // viewport and render target index from any stage
    2,   // resource heap tier
};

Hresult feature_levels(void* data) {
  auto* q = static_cast<FeatureLevels*>(data);
  if (q->requested == nullptr) return object::kInvalidArg;
  const std::span<const u32> requested(q->requested, q->count);
  u32 best = 0;
  bool any = false;
  for (const u32 l : requested)
    if (l <= kHighestFeatureLevel && (!any || l > best)) {
      best = l;
      any = true;
    }
  if (!any) return kUnsupported;
  q->highest = best;
  return object::kOk;
}

Hresult check_feature_support(This, u32 feature, void* data, u32 size) {
  enum : u32 { kOptionsQuery, kArchitecture, kFeatureLevels, kFormatSupport, kMultisample };
  usize expected;
  switch (feature) {
    case kOptionsQuery: expected = sizeof kOptions; break;
    case kArchitecture: expected = 16; break;
    case kFeatureLevels: expected = sizeof(FeatureLevels); break;
    case kFormatSupport: expected = 12; break;
    case kMultisample: expected = 16; break;
    default:
      LARP_LOG(Warn, "gpu", "device: a feature query not implemented; refused", log_arg("feature", feature),
               log_arg("size", size));
      return object::kNotImpl;
  }
  if (data == nullptr || size != expected) return object::kInvalidArg;
  auto* w = static_cast<u32*>(data);
  switch (feature) {
    case kOptionsQuery: std::memcpy(data, kOptions, sizeof kOptions); return object::kOk;
    case kArchitecture:
      if (w[0] != 0) return object::kInvalidArg;  // one node only
      // Not tile-based; unified, cache-coherent memory.
      w[1] = 0;
      w[2] = 1;
      w[3] = 1;
      return object::kOk;
    case kFormatSupport:
      // shortcut: every use of every format; answer from the host device once there is one.
      w[1] = 0x7fff'ffff;
      w[2] = 0xffff;
      return object::kOk;
    case kMultisample:
      // Format, sample count, flags in; one quality level out for the counts the hardware has.
      w[3] = (w[1] == 1 || w[1] == 2 || w[1] == 4 || w[1] == 8) ? 1 : 0;
      return object::kOk;
    default: return feature_levels(data);
  }
}

// Device methods 0x1c8 and 0x218: the title's fast path into its precompiled
// pipeline library, tried in one burst at the shader load. Both fail here
// with `out` null, and for each pipeline the title falls back to a creation
// method the layer implements.
template <usize Slot>
Hresult unknown_pipeline(This, const u8*, const Iid*, This* out) {
  if (out != nullptr) *out = nullptr;
  return object::kNotImpl;
}

template <class F>
object::Fn fn(F f) {
  return reinterpret_cast<object::Fn>(f);
}

// IUnknown 3, object methods 4, device methods 76 (0x18-0x290), then the
// methods ID3D12Device1 to ID3D12Device8 add (0x298-0x3a0, the console's own
// among them), then those of ID3D12Device9 to 11, whose console layout is
// unknown. Every slot exists so that a call to one not written logs it.
std::array<object::Fn, 160> make_functions() {
  auto f = object::d3d12_object(object::missing_table<object::kDevice, 160>());
  f[0] = fn(&query_interface);       // 0x00
  f[7] = fn(&node_count);            // 0x38
  f[8] = fn(&queue::create);         // 0x40
  f[9] = fn(&list::create_allocator);  // 0x48
  f[10] = fn(&pipeline::create_graphics);  // 0x50
  f[11] = fn(&pipeline::create_compute);   // 0x58
  f[12] = fn(&list::create_list);    // 0x60
  f[13] = fn(&check_feature_support);  // 0x68
  f[14] = fn(&descriptor::create_heap);     // 0x70
  f[15] = fn(&descriptor::increment_size);  // 0x78
  f[16] = fn(&root::create);         // 0x80
  f[17] = fn(&descriptor::create_cbv);  // 0x88
  f[18] = fn(&descriptor::create_srv);  // 0x90
  f[19] = fn(&descriptor::create_uav);  // 0x98
  f[20] = fn(&descriptor::create_rtv);  // 0xa0
  f[21] = fn(&descriptor::create_dsv);  // 0xa8
  f[22] = fn(&descriptor::create_sampler);  // 0xb0
  f[23] = fn(&descriptor::copy);            // 0xb8
  f[24] = fn(&descriptor::copy_simple);     // 0xc0
  f[25] = fn(&resource::allocation_info);         // 0xc8
  f[26] = fn(&resource::custom_heap_properties);  // 0xd0
  f[27] = fn(&resource::create_committed);        // 0xd8
  f[28] = fn(&resource::create_heap);             // 0xe0
  f[29] = fn(&resource::create_placed);           // 0xe8
  f[36] = fn(&fence::create);        // 0x120
  f[38] = fn(&resource::copyable_footprints);     // 0x130
  f[39] = fn(&query::create);        // 0x138
  f[41] = fn(&signature::create);    // 0x148
  f[48] = fn(&queue::create_x);      // 0x180
  f[57] = fn(&unknown_pipeline<0x1c8>);  // 0x1c8
  f[61] = fn(&descriptor::create_sampler_x);  // 0x1e8
  f[62] = fn(&pipeline::create_compute_x);  // 0x1f0
  f[67] = fn(&unknown_pipeline<0x218>);  // 0x218
  f[69] = fn(&object::ignore);       // 0x228 debug error filter
  f[70] = fn(&descriptor::create_placed_srv);  // 0x230
  f[71] = fn(&descriptor::create_placed_uav);  // 0x238
  f[73] = fn(&list::create_list_x);  // 0x248
  f[76] = fn(&resource::create_committed);        // 0x260
  f[78] = fn(&frame::set_interval);  // 0x270
  f[79] = fn(&frame::schedule);      // 0x278
  f[80] = fn(&frame::wait);          // 0x280
  f[81] = fn(&frame::statistics);    // 0x288
  f[86] = fn(&pipeline::create_stream);  // 0x2b0
  f[108] = fn(&resource::allocation_info2);       // 0x360
  f[127] = fn(&resource::create_committed3);      // 0x3f8
  f[133] = fn(&resource::create_at_address);      // 0x428
  // 0x250 RegisterPagePoolX and 0x258 its unregistering: the title's streaming
  // pager calls them, and it does not run; a call is said by the slot's report.
  return f;
}
const auto kFunctions = make_functions();

// One device per process, as on the console.
Device g_device{object::Object(kFunctions.data())};

}  // namespace

bool is_device(const Iid* iid) noexcept {
  return object::is(iid, std::span<const Iid>(&kIid, 1)) || object::is(iid, kLevelIids);
}

This device() noexcept { return &g_device.header; }

bool newer() noexcept { return g_newer.load(std::memory_order_relaxed); }

Hresult create(const void*, const u32* parameters, const Iid* iid, This* out) {
  if (parameters == nullptr || iid == nullptr) return object::kInvalidArg;
  const u32 version = *parameters;
  LARP_LOG(Info, "gpu", "device: D3D12.X device made", log_arg("version", version));
  if (version != kCheckedVersion)
    LARP_LOG(Warn, "gpu", "device: its layouts were checked against another version only",
             log_arg("version", version), log_arg("checked", kCheckedVersion));
  if (!is_device(iid)) {
    LARP_LOG(Warn, "gpu", "device: asked for as an unknown interface; refused", log_arg("iid", object::guid_text(*iid)));
    return object::kNoInterface;
  }
  if (out == nullptr) return object::kFalse;
  if (*iid == kLevelIids[8]) g_newer.store(true, std::memory_order_relaxed);
  return object::answer(object::kDevice, iid, device(), out);
}

Hresult configure_virtual_memory(VirtualMemory* config) {
  if (config == nullptr) return object::kInvalidArg;
  LARP_LOG(Debug, "gpu", "device: the title's graphics virtual memory configuration", log_arg("flags", config->flags),
           log_arg("page_table_pages", config->page_table_pages), log_arg("preserved_bytes", config->preserved_bytes));
  SYSTEM_INFO info{};
  GetSystemInfo(&info);
  config->lowest = reinterpret_cast<u64>(info.lpMinimumApplicationAddress);
  config->highest = reinterpret_cast<u64>(info.lpMaximumApplicationAddress);
  return object::kOk;
}

void install() noexcept {
  object::ObjectHooks h = object::object_hooks();
  h.device = &device;
  h.is_device = &is_device;
  object::set_object_hooks(h);
}

namespace detail {
void reset_newer() noexcept { g_newer.store(false); }
}  // namespace detail

}  // namespace larp::gpu::device
