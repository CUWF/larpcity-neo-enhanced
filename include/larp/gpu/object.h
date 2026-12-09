// What every console graphics object starts with (port of larp-gpu
// object.rs): a function table pointer, bookkeeping bits and a reference
// count. Tables begin with IUnknown's three slots. Static objects are never
// destroyed; objects made per call are freed at their last release.
//
// The device (device.rs) and the host's naming switch (host.rs) are not
// ported yet: ObjectHooks stands in for them.
#pragma once

#include <array>
#include <cstddef>
#include <atomic>
#include <optional>
#include <span>
#include <string>
#include <utility>

#if defined(_MSC_VER)
#include <intrin.h>
#pragma intrinsic(_ReturnAddress)
#endif

#include "larp/core/base.h"

namespace larp::gpu::object {

using Hresult = i32;
inline constexpr Hresult kOk = 0;
inline constexpr Hresult kFalse = 1;
inline constexpr Hresult kNotImpl = static_cast<Hresult>(0x8000'4001u);
inline constexpr Hresult kNoInterface = static_cast<Hresult>(0x8000'4002u);
inline constexpr Hresult kPointer = static_cast<Hresult>(0x8000'4003u);
inline constexpr Hresult kInvalidArg = static_cast<Hresult>(0x8007'0057u);
inline constexpr Hresult kOutOfMemory = static_cast<Hresult>(0x8007'000Eu);
// What D3D and DXGI return for a missing item (adapter, output, private data).
inline constexpr Hresult kNotFound = static_cast<Hresult>(0x887A'0002u);
inline constexpr Hresult kMoreData = static_cast<Hresult>(0x887A'0003u);

// An interface id, in memory order.
using Iid = std::array<u8, 16>;

// An interface id from its text form's fields.
[[nodiscard]] constexpr Iid guid(u32 a, u16 b, u16 c, std::array<u8, 8> d) noexcept {
  return {static_cast<u8>(a),      static_cast<u8>(a >> 8), static_cast<u8>(a >> 16), static_cast<u8>(a >> 24),
          static_cast<u8>(b),      static_cast<u8>(b >> 8), static_cast<u8>(c),       static_cast<u8>(c >> 8),
          d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]};
}
[[nodiscard]] std::string guid_text(const Iid& g);

using Fn = const void*;

struct Object {
  const Fn* functions;
  // Device index (bits 0-2) and bookkeeping bits; all zero.
  u32 bits = 0;
  std::atomic<u32> refs{0};

  explicit constexpr Object(const Fn* table) noexcept : functions(table) {}
  // The object's function table: which kind of object it is.
  [[nodiscard]] const Fn* table() const noexcept { return functions; }
};
static_assert(sizeof(Object) == 16 && offsetof(Object, refs) == 12);

using This = const Object*;

// Object kinds, for messages.
enum Kind : usize {
  kDevice, kDxgiDevice, kAdapter, kFactory, kOutput, kHeap, kResource, kFence, kQueue, kAllocator, kList,
  kDescriptorHeap, kRootSignature, kQueryHeap, kCommandSignature, kPipeline, kKinds
};
[[nodiscard]] std::string_view kind_name(usize kind) noexcept;

inline constexpr usize kMaxSlots = 160;

u32 add_ref(This self);
// Never below zero.
u32 release(This self);

// Answers an interface query (or any call handing out an object): a new
// reference to `found`, or null and E_NOINTERFACE.
Hresult answer(usize kind, const Iid* iid, This found, This* out);
// Whether `iid` is one of `known`.
[[nodiscard]] bool is(const Iid* iid, std::span<const Iid> known) noexcept;

// Release for objects made by hand_out: the last reference frees it, after
// `hold` (a callable returning a guard, kept until the object is freed: the
// locks under which others that list the object by address read it).
template <class T, class Hold>
u32 release_held(This self, Hold&& hold);
template <class T>
u32 release_owned(This self) {
  return release_held<T>(self, [] { return 0; });
}

// Hands a new object to the title as one of `known`, or frees it. `T` starts
// with its Object; its table's release slot is release_owned<T>.
template <class T>
Hresult hand_out(usize kind, T* object, const Iid* iid, std::span<const Iid> known, This* out) {
  static_assert(offsetof(T, header) == 0, "T starts with its Object, named header");
  if (!is(iid, known)) {
    delete object;
    return answer(kind, iid, nullptr, out);
  }
  if (out == nullptr) {
    // Asked only whether creation would succeed.
    delete object;
    return kFalse;
  }
  return answer(kind, iid, &object->header, out);
}

// The D3D12 object methods (private data and name), for slots 3, 4 and 6.
Hresult get_private_data(This self, const Iid* id, u32* size, u8* data);
// Null data removes the entry.
Hresult set_private_data(This self, const Iid* id, u32 size, const u8* data);
// Names reach our log, and the host copy made after it where host objects are
// named; with neither (no host names, no trace lines) the name is not read.
Hresult set_name(This self, const char16_t* name);
// The name the title gave `self`, once (taken; an object that ends with its
// name still here loses it at its release, so that the next one made at its
// address is not given it).
[[nodiscard]] std::optional<std::string> title_name(This self);
// The device-child method: the device that made the object, as any of the
// interfaces the device answers to.
Hresult parent_device(This self, const Iid* iid, This* out);
// The D3D12 device if `iid` is one of its interfaces (device.rs's
// is_device / device, through ObjectHooks), else null.
[[nodiscard]] This device_for(const Iid* iid);
// Accepts and ignores (debug-only settings).
Hresult ignore();

struct ObjectHooks {
  bool (*names_on)() = nullptr;                // larp_gpu::host::names_on
  This (*device)() = nullptr;                  // larp_gpu::device::device
  bool (*is_device)(const Iid* iid) = nullptr;  // larp_gpu::device::is_device
};
void set_object_hooks(const ObjectHooks& hooks) noexcept;
[[nodiscard]] ObjectHooks object_hooks() noexcept;

namespace detail {
// What a freed object leaves behind: its private data and a name not taken.
void forget_private_data(This self);
// Logs a slot nobody filled, once per kind and slot, with the caller's offset
// in its module. Returns E_NOTIMPL.
Hresult missing_slot(usize kind, usize slot, const void* return_address);
template <usize K, usize S>
Hresult missing() {
  return missing_slot(K, S, _ReturnAddress());
}
template <usize K, usize... S>
constexpr std::array<Fn, sizeof...(S)> missing_slots(std::index_sequence<S...>) {
  return {reinterpret_cast<Fn>(&missing<K, S>)...};
}
}  // namespace detail

// A table of N slots that log and fail, with add_ref and release in slots 1
// and 2; callers fill in what they have. Tables are made longer than the
// interfaces we know, so that a method a newer title adds logs instead of
// jumping into whatever follows the table.
template <usize Kind, usize N>
std::array<Fn, N> missing_table() {
  static_assert(N <= kMaxSlots && Kind < kKinds);
  auto t = detail::missing_slots<Kind>(std::make_index_sequence<N>{});
  t[1] = reinterpret_cast<Fn>(&add_ref);
  t[2] = reinterpret_cast<Fn>(&release);
  return t;
}

// Fills a D3D12 table's object methods: private data and name (setting an
// interface as private data stays unwritten).
template <usize N>
std::array<Fn, N> d3d12_object(std::array<Fn, N> f) {
  static_assert(N > 6);
  f[3] = reinterpret_cast<Fn>(&get_private_data);
  f[4] = reinterpret_cast<Fn>(&set_private_data);
  f[6] = reinterpret_cast<Fn>(&set_name);
  return f;
}

template <class T, class Hold>
u32 release_held(This self, Hold&& hold) {
  auto& refs = const_cast<Object*>(self)->refs;
  u32 n = refs.load(std::memory_order_acquire);
  do {
    if (n == 0) return 0;
  } while (!refs.compare_exchange_weak(n, n - 1, std::memory_order_acq_rel, std::memory_order_acquire));
  if (n != 1) return n - 1;
  auto held = hold();
  detail::forget_private_data(self);
  delete reinterpret_cast<T*>(const_cast<Object*>(self));
  (void)held;  // dropped after the object
  return 0;
}

}  // namespace larp::gpu::object
