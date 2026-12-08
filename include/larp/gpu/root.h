// Root signatures (port of larp-gpu root.rs).
//
// Serializing goes to the host's D3D12SerializeRootSignature (or its
// versioned form): the description is laid out as on PC, and the blob it
// returns works as the console's, whose two methods sit in the same slots.
// The console's own flags (bit 24 and up) are dropped first.
#pragma once

#include <array>
#include <cstddef>
#include <span>
#include <vector>

#include "larp/gpu/object.h"
#include "larp/gpu/pageable.h"

namespace larp::gpu::root {

using gpu::kPageableIids;

inline constexpr std::array<object::Iid, 3> kRootSignatureIids = {
    object::guid(0xc54a6b66, 0x72df, 0x4ee8, {0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14}),
    kPageableIids[1],
    kPageableIids[2],
};

inline constexpr u32 kConsoleFlags = 0xff00'0000;

// D3D12_ROOT_SIGNATURE_DESC (every version's description starts so).
struct Desc {
  u32 parameter_count;
  const void* parameters;
  u32 sampler_count;
  const void* samplers;
  u32 flags;
};
static_assert(sizeof(Desc) == 40 && offsetof(Desc, flags) == 32);

// D3D12_VERSIONED_ROOT_SIGNATURE_DESC's head.
struct VersionedDesc {
  u32 version;
  Desc desc;
};
static_assert(offsetof(VersionedDesc, desc) == 8);

using object::Hresult;

// d3d12_xs!D3D12SerializeRootSignature.
Hresult serialize(const Desc* desc, u32 version, void** blob, void** error);
// d3d12_xs!D3D12SerializeVersionedRootSignature.
Hresult serialize_versioned(const VersionedDesc* desc, void** blob, void** error);
// d3d12_xs!D3D12CreateRootSignatureDeserializer: our blobs are the host's
// serialization, so the host's deserializer reads them, and its object
// (IUnknown, then the description getter) is laid out as the console's.
Hresult create_deserializer(const u8* blob, usize size, const object::Iid* iid, void** out);

// Device method: a root signature object keeping its serialized form.
Hresult create(object::This device, u32 nodes, const u8* blob, usize size, const object::Iid* iid,
               object::This* out);

// The serialized form of a root signature `create` made.
[[nodiscard]] std::span<const u8> blob_of(object::This root);

}  // namespace larp::gpu::root
