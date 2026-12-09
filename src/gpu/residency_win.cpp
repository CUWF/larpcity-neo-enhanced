#include "larp/gpu/residency.h"

#include <windows.h>
#include <d3d12.h>

#include <atomic>
#include <format>
#include <string>

#include "larp/core/log.h"

namespace larp::gpu::residency {
namespace {

// Calls that set a priority by tier (Critical, Elevated, Low), then failures.
std::atomic<u64> g_counts[4];
// Cleared once the runtime says it has no ID3D12Device1 or no SetResidencyPriority.
std::atomic<bool> g_supported{true};

bool equals_ignore_case(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (usize i = 0; i < a.size(); ++i) {
    const char c = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
    if (c != b[i]) return false;
  }
  return true;
}

// str::trim: what Unicode calls white space, of which a variable's value has
// the ASCII ones.
bool blank(char c) noexcept { return c == ' ' || (c >= '\t' && c <= '\r'); }

constexpr usize bucket(Priority p) noexcept { return static_cast<usize>(p); }

constexpr std::string_view name(Priority p) noexcept {
  switch (p) {
    case Priority::Critical: return "Critical";
    case Priority::Elevated: return "Elevated";
    case Priority::Low: break;
  }
  return "Low";
}

std::string error_text(HRESULT hr) { return std::format("{:#010x}", static_cast<u32>(hr)); }

void set_pageable(ID3D12Device* device, ID3D12Pageable* pageable, Priority priority) {
  ID3D12Device1* device1 = nullptr;
  if (FAILED(device->QueryInterface(__uuidof(ID3D12Device1), reinterpret_cast<void**>(&device1))) ||
      device1 == nullptr) {
    if (g_supported.exchange(false, std::memory_order_relaxed))
      LARP_LOG(Info, "gpu", "residency: ID3D12Device1 unavailable; leaving default residency priorities");
    return;
  }
  ID3D12Pageable* const objects[1] = {pageable};
  const D3D12_RESIDENCY_PRIORITY priorities[1] = {static_cast<D3D12_RESIDENCY_PRIORITY>(raw(priority))};
  const HRESULT hr = device1->SetResidencyPriority(1, objects, priorities);
  device1->Release();
  if (SUCCEEDED(hr)) {
    g_counts[bucket(priority)].fetch_add(1, std::memory_order_relaxed);
  } else if (hr == E_NOTIMPL || hr == E_NOINTERFACE) {
    if (g_supported.exchange(false, std::memory_order_relaxed))
      LARP_LOG(Info, "gpu", "residency: SetResidencyPriority unsupported; leaving default priorities",
               log_arg("error", error_text(hr)));
  } else {
    g_counts[3].fetch_add(1, std::memory_order_relaxed);
    LARP_LOG_ONCE(Debug, "gpu", "residency: SetResidencyPriority failed (said once)",
                  log_arg("error", error_text(hr)), log_arg("priority", name(priority)));
  }
}

template <class T>
void set(ID3D12Device* device, T* object, Priority priority) {
  if (device == nullptr || object == nullptr) return;
  if (!enabled() || !g_supported.load(std::memory_order_relaxed)) return;
  ID3D12Pageable* pageable = nullptr;
  if (FAILED(object->QueryInterface(__uuidof(ID3D12Pageable), reinterpret_cast<void**>(&pageable))) ||
      pageable == nullptr)
    return;
  set_pageable(device, pageable, priority);
  pageable->Release();
}

}  // namespace

static_assert(raw(Priority::Critical) == static_cast<u32>(D3D12_RESIDENCY_PRIORITY_HIGH));
static_assert(raw(Priority::Low) == static_cast<u32>(D3D12_RESIDENCY_PRIORITY_LOW));
static_assert(static_cast<u32>(D3D12_RESIDENCY_PRIORITY_NORMAL) < raw(Priority::Elevated) &&
              raw(Priority::Elevated) < raw(Priority::Critical));

bool flag_on(std::optional<std::string_view> value) noexcept {
  if (!value) return true;
  std::string_view v = *value;
  while (!v.empty() && blank(v.front())) v.remove_prefix(1);
  while (!v.empty() && blank(v.back())) v.remove_suffix(1);
  return v != "0" && !equals_ignore_case(v, "off") && !equals_ignore_case(v, "false") && !equals_ignore_case(v, "no");
}

bool enabled() {
  static const bool on = [] {
    char value[64];
    const DWORD n = GetEnvironmentVariableA("LARP_RESIDENCY_PRIORITY", value, sizeof value);
    // Not set (or set to nothing, which Windows does not tell apart): on. A
    // value too long for the buffer is none of the four that turn it off.
    const bool is_on = n == 0 || n >= sizeof value || flag_on(std::string_view(value, n));
    LARP_LOG(Info, "gpu", "residency: WDDM tiered residency priorities (LARP_RESIDENCY_PRIORITY)",
             log_arg("on", is_on));
    return is_on;
  }();
  return on;
}

void set_resource(ID3D12Device* device, ID3D12Resource* resource, Priority priority) {
  set(device, resource, priority);
}

void set_heap(ID3D12Device* device, ID3D12Heap* heap, Priority priority) { set(device, heap, priority); }

std::array<u64, 4> counts() noexcept {
  return {g_counts[0].load(std::memory_order_relaxed), g_counts[1].load(std::memory_order_relaxed),
          g_counts[2].load(std::memory_order_relaxed), g_counts[3].load(std::memory_order_relaxed)};
}

}  // namespace larp::gpu::residency
