#include "larp/gpu/signature.h"

#include <vector>

#include "larp/core/log.h"

namespace larp::gpu::signature {
namespace {

struct Signature {
  object::Object header;
  u32 stride;
  std::vector<std::array<u32, 4>> arguments;
};

Hresult query(This self, const Iid* iid, This* out) {
  return object::answer(object::kCommandSignature, iid, object::is(iid, kSignatureIids) ? self : nullptr, out);
}
u32 release(This self) { return object::release_owned<Signature>(self); }

// IUnknown 3, object 4, device child 1.
const auto kFunctions = [] {
  auto f = object::d3d12_object(object::missing_table<object::kCommandSignature, 24>());
  f[0] = reinterpret_cast<object::Fn>(&query);
  f[2] = reinterpret_cast<object::Fn>(&release);
  f[7] = reinterpret_cast<object::Fn>(&object::parent_device);  // 0x38
  return f;
}();

}  // namespace

Hresult create(This, const Desc* desc, This, const Iid* iid, This* out) {
  if (desc == nullptr) return object::kInvalidArg;
  if (desc->arguments == nullptr && desc->count > 0) return object::kInvalidArg;
  std::vector<std::array<u32, 4>> arguments;
  if (desc->count > 0) arguments.assign(desc->arguments, desc->arguments + desc->count);
  LARP_LOG(Debug, "gpu", "command signature: created", log_arg("stride", desc->stride),
           log_arg("arguments", arguments.size()), log_arg("first_type", arguments.empty() ? 0u : arguments[0][0]));
  auto* s = new Signature{object::Object(kFunctions.data()), desc->stride, std::move(arguments)};
  return object::hand_out(object::kCommandSignature, s, iid, kSignatureIids, out);
}

std::optional<Layout> layout(This self) {
  if (self == nullptr) return std::nullopt;
  const auto* s = reinterpret_cast<const Signature*>(self);
  return Layout{s->stride, s->arguments};
}

}  // namespace larp::gpu::signature
