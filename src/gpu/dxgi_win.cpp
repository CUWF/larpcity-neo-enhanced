#include "larp/gpu/dxgi.h"

#include <cstring>

#include "larp/core/log.h"
#include "larp/gpu/console.h"

namespace larp::gpu::dxgi {
namespace {

using object::Hresult;
using object::Iid;
using object::Object;
using object::This;

extern object::Object kDevice, kAdapter, kFactory, kOutput;

// `found` if `iid` is one of `known`.
Hresult query(usize kind, const Iid* iid, std::span<const Iid> known, This found, This* out) {
  return object::answer(kind, iid, object::is(iid, known) ? found : nullptr, out);
}

// The DXGI device also answers for the D3D12 device.
Hresult device_query(This self, const Iid* iid, This* out) {
  if (const This d3d = object::device_for(iid)) return object::answer(object::kDxgiDevice, iid, d3d, out);
  return query(object::kDxgiDevice, iid, kDeviceIids, self, out);
}
Hresult device_parent(This, const Iid* iid, This* out) {
  return query(object::kDxgiDevice, iid, kAdapterIids, &kAdapter, out);
}
Hresult device_adapter(This, This* out) {
  return object::answer(object::kDxgiDevice, &kAdapterIids[0], &kAdapter, out);
}

Hresult adapter_query(This self, const Iid* iid, This* out) {
  return query(object::kAdapter, iid, kAdapterIids, self, out);
}
Hresult adapter_parent(This, const Iid* iid, This* out) {
  return query(object::kAdapter, iid, kFactoryIids, &kFactory, out);
}
Hresult adapter_outputs(This, u32 index, This* out) {
  if (index != 0) return object::kNotFound;
  return object::answer(object::kAdapter, &kOutputIids[0], &kOutput, out);
}

Hresult adapter_description(This, AdapterDescription* out) {
  if (out == nullptr) return object::kInvalidArg;
  AdapterDescription d{};
  constexpr std::u16string_view kName = u"larp console GPU";
  std::memcpy(d.name, kName.data(), kName.size() * sizeof(char16_t));
  // shortcut: memory sizes are the title's split (GPU-optimal, standard),
  // not measured; revisit once memory is emulated.
  const auto [gpu_optimal, standard] = console::title_memory(console::current());
  d.vendor = kAmd;
  d.dedicated_video_memory = gpu_optimal;
  d.shared_system_memory = standard;
  d.luid[0] = 1;
  *out = d;
  return object::kOk;
}

Hresult factory_query(This self, const Iid* iid, This* out) {
  return query(object::kFactory, iid, kFactoryIids, self, out);
}
Hresult factory_adapters(This, u32 index, This* out) {
  if (index != 0) return object::kNotFound;
  return object::answer(object::kFactory, &kAdapterIids[0], &kAdapter, out);
}

Hresult output_query(This self, const Iid* iid, This* out) {
  return query(object::kOutput, iid, kOutputIids, self, out);
}
Hresult output_parent(This, const Iid* iid, This* out) {
  return query(object::kOutput, iid, kAdapterIids, &kAdapter, out);
}

// larp_core::NATIVE_OUTPUT: width in the low half, height in the high; 0 is
// not set. Set once.
std::atomic<u64> g_native_output{0};

// The native mode selected at startup; other profiles keep the console's
// default 4K display. The title enumerates one mode at 60 Hz.
Hresult modes(This, u32, u32, u32* count, Mode* out) {
  if (count == nullptr) return object::kInvalidArg;
  if (out == nullptr) {
    *count = 1;
    return object::kOk;
  }
  if (*count < 1) return object::kMoreData;
  *count = 1;
  const auto [w, h] = native_output().value_or(std::pair<u32, u32>{3840, 2160});
  *out = Mode{w, h, {60, 1}, 0, 1 /* progressive */, 0, 0};
  return object::kOk;
}

template <class F>
object::Fn fn(F f) {
  return reinterpret_cast<object::Fn>(f);
}

// IUnknown 3, object 4, device 5 + 2 + 3.
const auto kDeviceFunctions = [] {
  auto f = object::missing_table<object::kDxgiDevice, 32>();
  f[0] = fn(&device_query);
  f[6] = fn(&device_parent);   // 0x30
  f[7] = fn(&device_adapter);  // 0x38
  return f;
}();

// IUnknown 3, object 4, adapter 3 + 1 + 1.
const auto kAdapterFunctions = [] {
  auto f = object::missing_table<object::kAdapter, 24>();
  f[0] = fn(&adapter_query);
  f[6] = fn(&adapter_parent);       // 0x30
  f[7] = fn(&adapter_outputs);      // 0x38
  f[8] = fn(&adapter_description);  // 0x40
  return f;
}();

// IUnknown 3, object 4, factory 5 + 2 + 11.
const auto kFactoryFunctions = [] {
  auto f = object::missing_table<object::kFactory, 32>();
  f[0] = fn(&factory_query);
  f[7] = fn(&factory_adapters);   // 0x38
  f[12] = fn(&factory_adapters);  // 0x60, the same for version 1
  return f;
}();

// IUnknown 3, object 4, output 15 (12 as on PC, then 3 console ones).
const auto kOutputFunctions = [] {
  auto f = object::missing_table<object::kOutput, 32>();
  f[0] = fn(&output_query);
  f[6] = fn(&output_parent);  // 0x30
  f[21] = fn(&modes);         // 0xa8
  return f;
}();

Object kDevice(kDeviceFunctions.data());
Object kAdapter(kAdapterFunctions.data());
Object kFactory(kFactoryFunctions.data());
Object kOutput(kOutputFunctions.data());

}  // namespace

bool set_native_output(u32 width, u32 height) noexcept {
  u64 none = 0;
  return (width != 0 || height != 0) &&
         g_native_output.compare_exchange_strong(none, u64{width} | u64{height} << 32, std::memory_order_acq_rel);
}

std::optional<std::pair<u32, u32>> native_output() noexcept {
  const u64 v = g_native_output.load(std::memory_order_acquire);
  if (v == 0) return std::nullopt;
  return std::pair<u32, u32>{static_cast<u32>(v), static_cast<u32>(v >> 32)};
}

This device() noexcept { return &kDevice; }

}  // namespace larp::gpu::dxgi
