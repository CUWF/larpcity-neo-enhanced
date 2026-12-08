// Command signatures (port of larp-gpu signature.rs): the record layout of
// indirect execution, kept for translating it later.
#pragma once

#include <array>
#include <optional>
#include <span>

#include "larp/gpu/object.h"
#include "larp/gpu/pageable.h"

namespace larp::gpu::signature {

using object::Hresult;
using object::Iid;
using object::This;

inline constexpr std::array<Iid, 4> kSignatureIids = {
    object::guid(0xc36a797c, 0xec80, 0x4f0a, {0x89, 0x85, 0xa7, 0xb2, 0x47, 0x50, 0x82, 0xd1}),
    kPageableIids[0],
    kPageableIids[1],
    kPageableIids[2],
};

// D3D12_COMMAND_SIGNATURE_DESC.
struct Desc {
  u32 stride;
  u32 count;
  // Each a type and up to three 32-bit fields.
  const std::array<u32, 4>* arguments;
  u32 nodes;
};
static_assert(sizeof(Desc) == 24);

// Device method (slot 0x148).
Hresult create(This device, const Desc* desc, This root, const Iid* iid, This* out);

struct Layout {
  u32 stride;
  std::span<const std::array<u32, 4>> arguments;
};
// A signature's record stride and arguments (type, then up to three fields each).
[[nodiscard]] std::optional<Layout> layout(This signature);

}  // namespace larp::gpu::signature
