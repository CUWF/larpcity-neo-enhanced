#include "larp/gpu/object.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "larp/core/log.h"

namespace larp::gpu::object {
namespace {

constexpr std::string_view kKindNames[kKinds] = {
    "device",          "DXGI device",     "adapter",         "factory",     "output",
    "heap",            "resource",        "fence",           "command queue", "command allocator",
    "command list",    "descriptor heap", "root signature",  "query heap",  "command signature",
    "pipeline state",
};

// Private data of every object, by object address and id.
std::mutex g_private_mu;
std::map<std::pair<uptr, Iid>, std::vector<u8>> g_private;
// How many entries it has: read with no lock, so an object with no private
// data (nearly all of them) is released and asked without taking the lock.
std::atomic<usize> g_private_len{0};

// The names the title gave its objects, while host objects are named.
std::mutex g_named_mu;
std::unordered_map<uptr, std::string> g_named;
std::atomic<usize> g_named_len{0};

std::optional<std::string> remove_title_name(uptr at) {
  std::lock_guard lock(g_named_mu);
  const auto it = g_named.find(at);
  if (it == g_named.end()) return std::nullopt;
  std::string name = std::move(it->second);
  g_named.erase(it);
  g_named_len.store(g_named.size(), std::memory_order_release);
  return name;
}

// Which unwritten slots have been reported; each is logged once.
std::atomic<bool> g_reported[kKinds][kMaxSlots];

std::atomic<bool (*)()> g_names_on{nullptr};
std::atomic<This (*)()> g_device{nullptr};
std::atomic<bool (*)(const Iid*)> g_is_device{nullptr};

std::string utf8(std::u16string_view w) {
  if (w.empty()) return {};
  const auto* p = reinterpret_cast<const wchar_t*>(w.data());
  const int n = WideCharToMultiByte(CP_UTF8, 0, p, static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(static_cast<usize>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, p, static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

}  // namespace

std::string guid_text(const Iid& g) {
  u32 a;
  u16 b, c;
  std::memcpy(&a, g.data(), 4);
  std::memcpy(&b, g.data() + 4, 2);
  std::memcpy(&c, g.data() + 6, 2);
  char out[37];
  std::snprintf(out, sizeof out, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", a, b, c, g[8], g[9], g[10],
                g[11], g[12], g[13], g[14], g[15]);
  return out;
}

ObjectHooks object_hooks() noexcept {
  ObjectHooks h;
  h.names_on = g_names_on.load(std::memory_order_acquire);
  h.device = g_device.load(std::memory_order_acquire);
  h.is_device = g_is_device.load(std::memory_order_acquire);
  return h;
}

std::string_view kind_name(usize kind) noexcept { return kind < kKinds ? kKindNames[kind] : "?"; }

void set_object_hooks(const ObjectHooks& h) noexcept {
  g_names_on.store(h.names_on, std::memory_order_release);
  g_device.store(h.device, std::memory_order_release);
  g_is_device.store(h.is_device, std::memory_order_release);
}

u32 add_ref(This self) { return const_cast<Object*>(self)->refs.fetch_add(1, std::memory_order_relaxed) + 1; }

u32 release(This self) {
  auto& refs = const_cast<Object*>(self)->refs;
  u32 n = refs.load(std::memory_order_relaxed);
  while (n != 0 && !refs.compare_exchange_weak(n, n - 1, std::memory_order_relaxed)) {
  }
  return refs.load(std::memory_order_relaxed);
}

Hresult answer(usize kind, const Iid* iid, This found, This* out) {
  if (out == nullptr) return kPointer;
  if (found != nullptr) {
    add_ref(found);
    *out = found;
    return kOk;
  }
  const std::string text = iid != nullptr ? guid_text(*iid) : std::string();
  LARP_LOG(Warn, "gpu", "interface: not known, none is given", log_arg("object", kind_name(kind)),
           log_arg("iid", text));
  *out = nullptr;
  return kNoInterface;
}

bool is(const Iid* iid, std::span<const Iid> known) noexcept {
  return iid != nullptr && std::ranges::find(known, *iid) != known.end();
}

Hresult get_private_data(This self, const Iid* id, u32* size, u8* data) {
  if (id == nullptr || size == nullptr) return kInvalidArg;
  if (g_private_len.load(std::memory_order_acquire) == 0) {
    *size = 0;
    return kNotFound;
  }
  std::lock_guard lock(g_private_mu);
  const auto it = g_private.find({reinterpret_cast<uptr>(self), *id});
  if (it == g_private.end()) {
    *size = 0;
    return kNotFound;
  }
  const u32 len = static_cast<u32>(it->second.size());
  const u32 room = std::exchange(*size, len);
  if (data == nullptr) return kOk;
  if (room < len) return kMoreData;
  std::memcpy(data, it->second.data(), len);
  return kOk;
}

Hresult set_private_data(This self, const Iid* id, u32 size, const u8* data) {
  if (id == nullptr) return kInvalidArg;
  std::lock_guard lock(g_private_mu);
  const std::pair key{reinterpret_cast<uptr>(self), *id};
  if (data == nullptr)
    g_private.erase(key);
  else
    g_private[key].assign(data, data + size);
  g_private_len.store(g_private.size(), std::memory_order_release);
  return kOk;
}

std::optional<std::string> title_name(This self) {
  if (g_named_len.load(std::memory_order_acquire) == 0) return std::nullopt;
  return remove_title_name(reinterpret_cast<uptr>(self));
}

Hresult set_name(This self, const char16_t* name) {
  // Nothing keeps or logs the name: it is not read.
  const auto names_on_hook = g_names_on.load(std::memory_order_acquire);
  const bool names_on = names_on_hook != nullptr && names_on_hook();
  if (!names_on && log_cap() < Level::Trace) return kOk;
  const std::string text = name != nullptr ? utf8(std::u16string_view(name)) : std::string();
  LARP_LOG(Trace, "gpu", "object: named", log_arg("object", static_cast<const void*>(self)), log_arg("name", text));
  if (names_on && !text.empty()) {
    static std::atomic<bool> counted{false};
    if (!counted.exchange(true, std::memory_order_relaxed))
      LARP_LOG(Debug, "gpu", "object names: the title names its objects, the first", log_arg("name", text));
    std::lock_guard lock(g_named_mu);
    g_named[reinterpret_cast<uptr>(self)] = text;
    g_named_len.store(g_named.size(), std::memory_order_release);
  }
  return kOk;
}

This device_for(const Iid* iid) {
  const auto device = g_device.load(std::memory_order_acquire);
  const auto is_device = g_is_device.load(std::memory_order_acquire);
  return device != nullptr && is_device != nullptr && is_device(iid) ? device() : nullptr;
}

Hresult parent_device(This, const Iid* iid, This* out) { return answer(kDevice, iid, device_for(iid), out); }

Hresult ignore() { return kOk; }

namespace detail {

void forget_private_data(This self) {
  const uptr at = reinterpret_cast<uptr>(self);
  if (g_private_len.load(std::memory_order_acquire) != 0) {
    std::lock_guard lock(g_private_mu);
    const auto first = g_private.lower_bound({at, Iid{}});
    auto last = first;
    while (last != g_private.end() && last->first.first == at) ++last;
    if (first != last) {
      g_private.erase(first, last);
      g_private_len.store(g_private.size(), std::memory_order_release);
    }
  }
  // A name nothing took goes with the object: the next one made at its
  // address must not be given it.
  if (g_named_len.load(std::memory_order_acquire) != 0) (void)remove_title_name(at);
}

Hresult missing_slot(usize kind, usize slot, const void* return_address) {
  if (!g_reported[kind][slot].exchange(true, std::memory_order_relaxed)) {
    // The return address as +offset into its module (the title image for title calls).
    HMODULE module = nullptr;
    char caller[40] = {};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(return_address), &module))
      std::snprintf(caller, sizeof caller, "+%#llx",
                    static_cast<unsigned long long>(reinterpret_cast<uptr>(return_address) -
                                                    reinterpret_cast<uptr>(module)));
    else
      std::snprintf(caller, sizeof caller, "%p", return_address);
    char offset[16];
    std::snprintf(offset, sizeof offset, "%#zx", slot * 8);
    LARP_LOG(Warn, "gpu", "method: not implemented", log_arg("object", kind_name(kind)),
             log_arg("slot", std::string_view(offset)), log_arg("caller", std::string_view(caller)));
  }
  return kNotImpl;
}

}  // namespace detail

}  // namespace larp::gpu::object
