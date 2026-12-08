#include "gpu.h"

#include "larp/gpu/device.h"
#include "larp/gpu/root.h"
#include "larp/hle/modules/d3d12x.h"

namespace larp::app {

#if !defined(LARP_RUST_GPU)

namespace {

using gpu::object::Iid;

i32 create_device(const void* adapter, const u32* parameters, const void* iid, void** out) {
  return gpu::device::create(adapter, parameters, static_cast<const Iid*>(iid),
                             static_cast<gpu::object::This*>(static_cast<void*>(out)));
}
i32 configure_virtual_memory(void* config) {
  return gpu::device::configure_virtual_memory(static_cast<gpu::device::VirtualMemory*>(config));
}
i32 serialize(const void* desc, u32 version, void** blob, void** error) {
  return gpu::root::serialize(static_cast<const gpu::root::Desc*>(desc), version, blob, error);
}
i32 serialize_versioned(const void* desc, void** blob, void** error) {
  return gpu::root::serialize_versioned(static_cast<const gpu::root::VersionedDesc*>(desc), blob, error);
}
i32 create_deserializer(const u8* blob, usize size, const void* iid, void** out) {
  return gpu::root::create_deserializer(blob, size, static_cast<const Iid*>(iid), out);
}

}  // namespace

const char* install_gpu() {
  static constexpr char kName[] = "C++ larp_gpu (device, root signatures, fences, queries; the rest not ported)";
  // The device answers queries for itself through the object layer.
  gpu::device::install();
  hle::d3d12x::GpuEntry entry;
  entry.name = kName;
  entry.create_device = &create_device;
  entry.configure_virtual_memory = &configure_virtual_memory;
  entry.serialize_root_signature = &serialize;
  entry.serialize_versioned_root_signature = &serialize_versioned;
  entry.create_root_signature_deserializer = &create_deserializer;
  // Not ported yet, left empty (each is skipped): the resource allocator,
  // the failure report, the shader and pipeline caches, replacement shaders,
  // the watchdog feed, the stall observer, the card budget.
  hle::d3d12x::set_gpu_entry(entry);
  // `hle::set_gpu_hooks` stays as it is: no part of the C++ layer answers
  // the runtime's calls yet, and each falls back as gpu_hooks.h says.
  return kName;
}

void set_window_title(std::wstring_view) {}

#endif  // !LARP_RUST_GPU: the bridge's adapter defines both otherwise

}  // namespace larp::app
