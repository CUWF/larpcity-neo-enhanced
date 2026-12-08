// `xgameruntime.dll`: the console game runtime (XGame*, XUser*, XTaskQueue*...)
// (port of larp-hle modules/xgameruntime.rs).
//
// Titles rarely import it. A stub linked into the title loads the DLL with
// `LoadLibraryExA` (answered with a pseudo handle, see `kernel`), looks up
// the `*ApiImpl` functions and `XErrorReport` with `GetProcAddress`, and
// initialises. Each runtime API call then asks `QueryApiImpl` for a COM-style
// object of its area (provider and interface GUIDs), calls one method and
// releases it. Until an area is implemented its query fails, and the call
// returns that error without touching the object. An area's interface id
// changes when its method table does, so each object answers only the ids
// whose slots we know. Implemented, as an offline retail console with one
// signed-in user: task queues and async blocks (`xasync`), the user
// (`xuser`), networking (`xnetworking`), the package (`xpackage`), system
// dialogs (`xgameui`), speech (`speech`); the other areas (`xsystem`,
// `xgame`, `storage`, `display`, `xgamesave`, `xstore`) come through
// larp/hle/pending.h until they are ported.
//
// Names: the Windows result names (S_OK, E_ABORT...) are macros in the
// Windows headers, so the constants here are spelled kOk, kAbort...
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

#include "larp/core/base.h"
#include "larp/hle/registry.h"

namespace larp::hle::xgameruntime {

// `HRESULT`.
using Hresult = i32;
// `S_OK`.
inline constexpr Hresult kOk = 0;
// `HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)`.
inline constexpr Hresult kNotSupported = static_cast<Hresult>(0x80070032u);

struct Guid {
  u32 data1;
  u16 data2;
  u16 data3;
  u8 data4[8];

  friend constexpr bool operator==(const Guid&, const Guid&) = default;
};
static_assert(sizeof(Guid) == 16);

// `xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx`, lower case.
[[nodiscard]] std::string to_string(const Guid& guid);

// A runtime object as title code calls it: its first word points at the
// method table. Ours are static, so reference counting is a no-op.
struct Object {
  const void* const* vtable;
  // Named in the log when a title calls a method we lack.
  std::string_view area;
};

// An object's method table, by slot (`QueryInterface`, `AddRef`, `Release`,
// then the area's methods from offset 0x18).
template <usize N>
struct Methods {
  const void* slots[N];
};

// A (provider, interface id) pair a title may ask for, and our object.
struct Interface {
  Guid provider;
  Guid iid;
  const Object* object;
};

// `AddRef` and `Release`.
u32 add_ref(const Object* self);

namespace detail {
// `E_INVALIDARG` (xasync::kInvalidArg; that header includes this one).
inline constexpr Hresult kInvalidArg = static_cast<Hresult>(0x80070057u);
// Logs the area and the slot's offset; `E_NOTIMPL`.
Hresult missing_slot(const Object* self, usize slot);
}  // namespace detail

// A slot nobody has needed yet; logged with its area. Wrong for a slot that
// returns `bool` or a value.
template <usize SLOT>
Hresult missing(const Object* self) {
  return detail::missing_slot(self, SLOT);
}

// A method table entry: the function's address.
#define LARP_HLE_SLOT(f) (reinterpret_cast<const void*>(&f))
// A method table entry for a slot we lack.
#define LARP_HLE_MISSING(n)                                                                  \
  (reinterpret_cast<const void*>(                                                            \
      static_cast<::larp::hle::xgameruntime::Hresult (*)(const ::larp::hle::xgameruntime::Object*)>( \
          &::larp::hle::xgameruntime::missing<n>)))

// Writes `value` through `out` if it is non-null.
template <class T>
Hresult put(T* out, std::type_identity_t<T> value) {
  if (out == nullptr) return detail::kInvalidArg;
  *out = value;
  return kOk;
}

// Copies `text` and a NUL into the title's `size`-byte buffer and reports
// the bytes used, as the runtime's string getters do.
Hresult put_string(std::string_view text, usize size, u8* buffer, usize* used);

// The title's NUL-terminated string, if any.
[[nodiscard]] std::optional<std::string> text(const char* s);

// A new registration token for callbacks we never call (events nobody
// raises offline).
[[nodiscard]] u64 token();

Hresult XGameRuntimeInitialize();
void XGameRuntimeUninitialize();
// The arguments identify the title's build of the stub; not checked.
Hresult InitializeApiImpl(u64 version, u64 build);
Hresult InitializeApiImplEx(u64 version, u64 build, u64 flags);
// The stub prefers this one when present. It passes the same three values
// and a pointer to the title's initialisation options, null unless the
// title initialises with options.
Hresult InitializeApiImplEx2(u64 version, u64 build, u64 flags, const void* options);
void UninitializeApiImpl();
// The object for an implemented (provider, interface id); others fail, each
// pair logged once.
Hresult QueryApiImpl(const Guid* provider, const Guid* iid, void** out);
void XErrorReport(Hresult hr, const char* message);

[[nodiscard]] HleModule module();

}  // namespace larp::hle::xgameruntime
