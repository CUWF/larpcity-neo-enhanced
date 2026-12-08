#include "larp/gpu/root.h"

#include <windows.h>

#include <mutex>

#include "larp/core/log.h"

namespace larp::gpu::root {
namespace {

using object::Iid;
using object::Object;
using object::This;

// An export of the host's d3d12.dll in System32, looked up once per name.
template <class F>
F host_export(const char* name) {
  const HMODULE module = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (module == nullptr) return nullptr;
  return reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(module, name)));
}

Desc without_console_flags(Desc desc) {
  if ((desc.flags & kConsoleFlags) != 0)
    LARP_LOG(Debug, "gpu", "root signature: the console's flags dropped", log_arg("flags", desc.flags));
  desc.flags &= ~kConsoleFlags;
  return desc;
}

using Serialize = Hresult(WINAPI*)(const Desc*, u32, void**, void**);
using SerializeVersioned = Hresult(WINAPI*)(const VersionedDesc*, void**, void**);
using Deserialize = Hresult(WINAPI*)(const u8*, usize, const Iid*, void**);

Hresult no_host(std::string_view what) {
  LARP_LOG(Warn, "gpu", "root signatures: no host d3d12.dll", log_arg("to", what));
  return object::kNotImpl;
}

struct RootSignature {
  Object header;
  // The serialized form, kept for translating pipelines later.
  std::vector<u8> blob;
};

Hresult query(This self, const Iid* iid, This* out) {
  return object::answer(object::kRootSignature, iid, object::is(iid, kRootSignatureIids) ? self : nullptr, out);
}
u32 release(This self) { return object::release_owned<RootSignature>(self); }

// IUnknown 3, object 4, device child 1.
const auto kFunctions = [] {
  auto f = object::d3d12_object(object::missing_table<object::kRootSignature, 24>());
  f[0] = reinterpret_cast<object::Fn>(&query);
  f[2] = reinterpret_cast<object::Fn>(&release);
  f[7] = reinterpret_cast<object::Fn>(&object::parent_device);  // 0x38
  return f;
}();

}  // namespace

Hresult serialize(const Desc* desc, u32 version, void** blob, void** error) {
  if (desc == nullptr) return object::kInvalidArg;
  static const auto f = host_export<Serialize>("D3D12SerializeRootSignature");
  if (f == nullptr) return no_host("serialize them");
  const Desc d = without_console_flags(*desc);
  return f(&d, version, blob, error);
}

Hresult serialize_versioned(const VersionedDesc* desc, void** blob, void** error) {
  if (desc == nullptr) return object::kInvalidArg;
  static const auto f = host_export<SerializeVersioned>("D3D12SerializeVersionedRootSignature");
  if (f == nullptr) return no_host("serialize them");
  VersionedDesc d = *desc;
  d.desc = without_console_flags(d.desc);
  return f(&d, blob, error);
}

Hresult create_deserializer(const u8* blob, usize size, const Iid* iid, void** out) {
  if (blob == nullptr || out == nullptr) return object::kInvalidArg;
  static const auto f = host_export<Deserialize>("D3D12CreateRootSignatureDeserializer");
  if (f == nullptr) return no_host("deserialize them");
  return f(blob, size, iid, out);
}

Hresult create(This, u32, const u8* blob, usize size, const Iid* iid, This* out) {
  if (blob == nullptr || size == 0) return object::kInvalidArg;
  LARP_LOG(Debug, "gpu", "root signature: created", log_arg("size", size));
  auto* root = new RootSignature{Object(kFunctions.data()), std::vector<u8>(blob, blob + size)};
  return object::hand_out(object::kRootSignature, root, iid, kRootSignatureIids, out);
}

std::span<const u8> blob_of(This root) {
  if (root == nullptr || root->table() != kFunctions.data()) return {};
  return reinterpret_cast<const RootSignature*>(root)->blob;
}

}  // namespace larp::gpu::root
