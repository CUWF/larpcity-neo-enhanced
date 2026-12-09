// NVIDIA NVAPI CPU-visible VRAM (CVV) heaps for cards without D3D12 GPU
// upload heaps (port of larp-gpu nvapi.rs).
//
// D3D12_FEATURE_DATA_D3D12_OPTIONS16::GPUUploadHeapSupported requires WDDM
// 3.2 (Windows 11 24H2) on Ampere and later (RTX 30/40/50) and is always
// false on Turing (RTX 20), even when the PCIe BAR1 / Resizable BAR aperture
// exceeds 256 MiB. NVAPI CVV (NvAPI_D3D12_CreateHeap2 with
// NV_D3D12_HEAP_FLAG_CPUVISIBLE_VIDMEM = 1, since driver R465) is an
// independent CPU-visible VRAM path for those NVIDIA configurations.
//
// Opt-in through the F10 menu (`nvapi_cvv = on` in settings.ini, from the
// next start) or LARP_CVV=1 (off by default; when off, nvapi64.dll is not
// loaded and nothing changes).
#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "larp/core/base.h"

struct ID3D12Device;
struct ID3D12Heap;

namespace larp::gpu::nvapi {

// Stock cards without Resizable BAR report 200 to 256 MiB of CVV; CVV is a
// Resizable-BAR-class mapped VRAM pool only when the aperture is larger.
inline constexpr u64 kMinExpandedBarBytes = u64{256} << 20;

// Whether NVAPI CVV is asked for this run (the settings' load, before the
// D3D12 device is made). Off by default.
void ask(bool on) noexcept;

// The probed mapped-card-memory backend's status, for the F10 menu.
void note_status(std::string text);

// The CVV status line the F10 menu shows.
[[nodiscard]] std::string status();

// Whether a reported CVV total is an expanded BAR1 aperture (> 256 MiB).
[[nodiscard]] constexpr bool has_expanded_bar(u64 total) noexcept { return total > kMinExpandedBarBytes; }

// The bytes of NVAPI CPU-visible video memory reported for `device`, asked
// once per process; none where CVV is not asked for or not there.
[[nodiscard]] std::optional<u64> cpu_visible_vidmem(ID3D12Device* device);

// A CPU-visible VRAM heap from NvAPI_D3D12_CreateHeap2 (CUSTOM +
// WRITE_COMBINE + L0, which takes NV_D3D12_HEAP_FLAG_CPUVISIBLE_VIDMEM and
// allows unordered access and COMMON). The HRESULT, and the heap (owned by
// the caller) where it is S_OK.
i32 create_cpu_visible_heap(ID3D12Device* device, u64 size, ID3D12Heap** heap);

namespace detail {
// NV_HEAP_PARAMS_V1 of nvapi.h.
struct NvHeapParams {
  u32 version;
  u32 nv_heap_flags;
};
// MAKE_NVAPI_VERSION(NV_HEAP_PARAMS_V1, 1).
inline constexpr u32 kNvHeapParamsVer1 = static_cast<u32>(sizeof(NvHeapParams)) | (1u << 16);
static_assert(sizeof(NvHeapParams) == 8);
static_assert(kNvHeapParamsVer1 == 0x0001'0008);

[[nodiscard]] std::optional<bool> parse_env_bool(std::string_view value) noexcept;
// A byte size rounded up to D3D12's 64 KiB placement alignment (one unit at
// least); none where that passes 2^64.
[[nodiscard]] constexpr std::optional<u64> heap_size_bytes(u64 size) noexcept {
  constexpr u64 align = 65536;
  const u64 s = size > 1 ? size : 1;
  const u64 rem = s % align;
  if (rem == 0) return s;
  const u64 add = align - rem;
  if (s > ~u64{0} - add) return std::nullopt;
  return s + add;
}
// status() for what was noted (none: nothing yet) and whether CVV is asked.
[[nodiscard]] std::string status_of(const std::optional<std::string>& noted, bool asked);
}  // namespace detail

}  // namespace larp::gpu::nvapi
