#include "larp/gpu/nvapi.h"

#include <windows.h>
#include <d3d12.h>

#include <atomic>
#include <format>
#include <mutex>

#include "env_win.h"
#include "larp/core/log.h"
#include "larp/core/switch.h"

namespace larp::gpu::nvapi {
namespace {

constexpr std::string_view kModule = "larp_gpu::nvapi";

// Function IDs of NVIDIA's nvapi_interface.h.
constexpr u32 kIdInitialize = 0x0150'E828;
constexpr u32 kIdQueryCpuVisibleVidmem = 0x2632'2BC3;
constexpr u32 kIdCreateHeap2 = 0x924B'E9D6;

// NV_D3D12_HEAP_FLAG_CPUVISIBLE_VIDMEM of nvapi.h.
constexpr u32 kNvD3D12HeapFlagCpuVisibleVidmem = 1;

static_assert(D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT == 65536);

// Whether CVV was asked for through settings.ini / F10 (`nvapi_cvv = on`).
std::atomic<bool> g_asked{false};

// The status line of the F10 settings menu.
std::mutex g_status_lock;
std::optional<std::string> g_status;

using QueryInterfaceFn = void* (__cdecl*)(u32);
using InitializeFn = i32(__cdecl*)();
using QueryCvvFn = i32(__cdecl*)(void*, u64*, u64*);
using CreateHeap2Fn = i32(__cdecl*)(void*, const D3D12_HEAP_DESC*, const detail::NvHeapParams*, const GUID*, void**);

struct NvApi {
  QueryCvvFn query_cvv;
  CreateHeap2Fn create_heap2;
};

bool cvv_asked() {
  if (const auto v = env::var(L"LARP_CVV"))
    if (const auto parsed = detail::parse_env_bool(*v)) return *parsed;
  return g_asked.load(std::memory_order_relaxed);
}

// nvapi64.dll loaded from System32, NVAPI initialised once, and the CVV entry
// points. The module stays loaded for the process's life.
const NvApi* api() {
  static const std::optional<NvApi> loaded = []() -> std::optional<NvApi> {
    const HMODULE dll = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (dll == nullptr) return std::nullopt;
    const auto qi =
        reinterpret_cast<QueryInterfaceFn>(reinterpret_cast<void*>(GetProcAddress(dll, "nvapi_QueryInterface")));
    if (qi == nullptr) return std::nullopt;
    void* const init_raw = qi(kIdInitialize);
    void* const query_raw = qi(kIdQueryCpuVisibleVidmem);
    void* const heap2_raw = qi(kIdCreateHeap2);
    if (init_raw == nullptr || query_raw == nullptr || heap2_raw == nullptr) {
      log_text(Level::Warn, kModule, "nvapi64.dll is missing required CVV entry points");
      return std::nullopt;
    }
    const i32 init_status = reinterpret_cast<InitializeFn>(init_raw)();
    if (init_status != 0) {
      log_text(Level::Warn, kModule, std::format("NvAPI_Initialize failed status={}", init_status));
      return std::nullopt;
    }
    return NvApi{reinterpret_cast<QueryCvvFn>(query_raw), reinterpret_cast<CreateHeap2Fn>(heap2_raw)};
  }();
  return loaded ? &*loaded : nullptr;
}

}  // namespace

void ask(bool on) noexcept { g_asked.store(on, std::memory_order_relaxed); }

void note_status(std::string text) {
  const std::lock_guard lock(g_status_lock);
  g_status = std::move(text);
}

std::string status() {
  {
    const std::lock_guard lock(g_status_lock);
    if (g_status) return *g_status;
  }
  return detail::status_of(std::nullopt, cvv_asked());
}

std::optional<u64> cpu_visible_vidmem(ID3D12Device* device) {
  static const std::optional<u64> total_once = [device]() -> std::optional<u64> {
    if (!cvv_asked()) return std::nullopt;
    const NvApi* const nv = api();
    if (nv == nullptr) return std::nullopt;
    u64 total = 0;
    u64 free_bytes = 0;
    const i32 status = nv->query_cvv(device, &total, &free_bytes);
    if (status != 0 || total == 0) {
      log_text(Level::Warn, kModule,
               std::format("NvAPI_D3D12_QueryCpuVisibleVidmem unavailable status={} total={}", status, total));
      return std::nullopt;
    }
    log_text(Level::Info, kModule,
             std::format("NVAPI CPU-visible vidmem total_mib={} free_mib={}", total >> 20, free_bytes >> 20));
    return total;
  }();
  return total_once;
}

i32 create_cpu_visible_heap(ID3D12Device* device, u64 size, ID3D12Heap** heap) {
  *heap = nullptr;
  const NvApi* const nv = api();
  if (nv == nullptr) return static_cast<i32>(E_FAIL);
  const auto bytes = detail::heap_size_bytes(size);
  if (!bytes) return static_cast<i32>(E_INVALIDARG);
  D3D12_HEAP_DESC desc{};
  desc.SizeInBytes = *bytes;
  desc.Properties.Type = D3D12_HEAP_TYPE_CUSTOM;
  desc.Properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_COMBINE;
  desc.Properties.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
  desc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
  desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
  const detail::NvHeapParams params{detail::kNvHeapParamsVer1, kNvD3D12HeapFlagCpuVisibleVidmem};
  const GUID iid = __uuidof(ID3D12Heap);
  void* raw = nullptr;
  const i32 status = nv->create_heap2(device, &desc, &params, &iid, &raw);
  if (status != 0 || raw == nullptr) {
    log_text(Level::Warn, kModule, std::format("NvAPI_D3D12_CreateHeap2 failed status={} bytes={}", status, *bytes));
    return static_cast<i32>(E_FAIL);
  }
  *heap = static_cast<ID3D12Heap*>(raw);
  return 0;
}

namespace detail {

std::optional<bool> parse_env_bool(std::string_view value) noexcept {
  const std::string_view v = switches::detail::trimmed(value);
  char lower[8];
  if (v.size() > 5) return std::nullopt;
  for (usize i = 0; i < v.size(); ++i) lower[i] = v[i] >= 'A' && v[i] <= 'Z' ? static_cast<char>(v[i] - 'A' + 'a') : v[i];
  const std::string_view word(lower, v.size());
  if (word == "1" || word == "on" || word == "true" || word == "yes") return true;
  if (word == "0" || word == "off" || word == "false" || word == "no") return false;
  return std::nullopt;
}

std::string status_of(const std::optional<std::string>& noted, bool asked) {
  if (noted) return *noted;
  return asked ? "enabled (awaiting GPU probe)" : "off (default)";
}

}  // namespace detail

}  // namespace larp::gpu::nvapi
