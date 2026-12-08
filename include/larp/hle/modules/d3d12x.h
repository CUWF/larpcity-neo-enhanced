// `d3d12_xs.dll`: virtual memory setup, device creation, root signature
// serialization (port of larp-hle modules/d3d12x.rs). The device and
// everything it creates live in the GPU layer.
//
// This is the one switch point between the runtime and whichever GPU layer
// the program is built with: the layer hands its entry points over with
// `set_gpu_entry` before the title's imports are bound (the C++ `larp_gpu`,
// or the Rust `larp-gpu` behind its C interface). The title's imports are
// bound to the functions below, which pass each call on. An entry nobody
// filled logs its name once and fails with E_NOTIMPL, so a title started
// without a GPU layer stops at a failed call it can report, not in a jump
// to nothing.
#pragma once

#include <string>

#include "larp/core/base.h"
#include "larp/core/platform.h"
#include "larp/hle/registry.h"

namespace larp::hle::d3d12x {

inline constexpr i32 kNotImpl = static_cast<i32>(0x8000'4001u);
// What a host GPU failure ends the process with (DXGI_ERROR_DEVICE_REMOVED).
inline constexpr u32 kDeviceRemoved = 0x887A'0005u;

using AllocRoutine = void* (*)(usize size, u64 attributes);
using FreeRoutine = void (*)(void* address, u64 attributes);

// The GPU layer's entry points, by the Rust names they stand for.
struct GpuEntry {
  // What is behind the table, for the log ("C++ larp_gpu").
  const char* name = nullptr;
  // larp_gpu::device::create (`D3D12XboxCreateDevice`).
  i32 (*create_device)(const void* adapter, const u32* parameters, const void* iid, void** out) = nullptr;
  // larp_gpu::device::configure_virtual_memory (`D3D12ConfigureVirtualMemoryX`).
  i32 (*configure_virtual_memory)(void* config) = nullptr;
  // larp_gpu::root::serialize / serialize_versioned / create_deserializer.
  i32 (*serialize_root_signature)(const void* desc, u32 version, void** blob, void** error) = nullptr;
  i32 (*serialize_versioned_root_signature)(const void* desc, void** blob, void** error) = nullptr;
  i32 (*create_root_signature_deserializer)(const u8* blob, usize size, const void* iid, void** out) = nullptr;
  // larp_gpu::resource::use_allocator: the title's general allocator
  // (`XMemAlloc`, which honours the title's hooks) for resource memory;
  // called before each device creation.
  void (*use_allocator)(AllocRoutine alloc, FreeRoutine free) = nullptr;
  // larp_gpu::on_failure: `report` ends the process; `what` is `len` bytes.
  void (*on_failure)(void (*report)(const char* what, usize len)) = nullptr;
  // larp_gpu::shader_cache::use_shader_cache and pipeline::use_pipeline_cache.
  void (*use_shader_cache)(const wchar_t* dir) = nullptr;
  void (*use_pipeline_cache)(const wchar_t* dir) = nullptr;
  // larp_gpu::shader_replace::open: our replacement shaders, before the
  // title starts. False with `error` filled (NUL-terminated) when refused.
  bool (*shader_replace_open)(char* error, usize error_len) = nullptr;
  // larp_gpu::pipeline::feed_watchdog_at / stacks_at_stall.
  void (*feed_watchdog_at)(uptr at) = nullptr;
  void (*stacks_at_stall)(void (*dump)()) = nullptr;
  // larp_gpu::cardmem::ask: the card budget asked for, in bytes (0: none).
  void (*cardmem_ask)(bool given, u64 bytes) = nullptr;
};

// Installs the GPU layer's entry points (replaces the table). Before the
// title runs.
void set_gpu_entry(const GpuEntry& entry) noexcept;
[[nodiscard]] const GpuEntry& gpu_entry() noexcept;

// Keeps the host's translations of the title's shaders in `dir` (a folder
// of the cache) across runs, and its compiled pipelines beside it
// (`pipelines`).
void use_shader_cache(const Path& dir);
// Our replacement shaders; the error is the text to show.
[[nodiscard]] bool shader_replace_open(std::string* error);
// The title's watchdog heartbeat is at `at`: it is fed while the title's
// threads wait for pipelines.
void feed_watchdog_at(uptr at);
void stacks_at_stall(void (*dump)());
void cardmem_ask(bool given, u64 bytes);

// The title's imports.
i32 D3D12ConfigureVirtualMemoryX(void* config);
i32 D3D12XboxCreateDevice(const void* adapter, const u32* parameters, const void* iid, void** out);
i32 D3D12SerializeRootSignature(const void* desc, u32 version, void** blob, void** error);
i32 D3D12SerializeVersionedRootSignature(const void* desc, void** blob, void** error);
i32 D3D12CreateRootSignatureDeserializer(const u8* blob, usize size, const void* iid, void** out);
// A data import: the title reads the device's interface id at this address.
extern const u8 IID_ID3D12Device[16];

[[nodiscard]] HleModule module();

namespace detail {
// How many entries were called with nobody behind them (tests).
[[nodiscard]] u64 missing_calls() noexcept;
}  // namespace detail

}  // namespace larp::hle::d3d12x
