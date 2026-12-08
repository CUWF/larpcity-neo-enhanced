// Root signatures through the host's d3d12.dll (in System32 on every
// Windows 10+): the console's flags are dropped, the blob reads back.
#include <windows.h>
#include <d3d12.h>

#include <cstring>

#include "check.h"
#include "larp/gpu/root.h"

using namespace larp;
namespace ob = larp::gpu::object;
namespace rt = larp::gpu::root;

namespace {
// One root constant and one static sampler, with console flag bits set.
struct Built {
  D3D12_ROOT_PARAMETER param{};
  D3D12_STATIC_SAMPLER_DESC sampler{};
  rt::Desc desc{};
  Built() {
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    param.Constants.Num32BitValues = 4;
    param.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    desc = {1, &param, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT | 0x0300'0000u};
  }
};
static_assert(sizeof(rt::Desc) == sizeof(D3D12_ROOT_SIGNATURE_DESC));

u32 flags_of(const u8* blob, usize size) {
  ID3D12RootSignatureDeserializer* de = nullptr;
  const auto iid = __uuidof(ID3D12RootSignatureDeserializer);
  if (rt::create_deserializer(blob, size, reinterpret_cast<const ob::Iid*>(&iid), reinterpret_cast<void**>(&de)) != 0)
    return ~0u;
  const u32 flags = de->GetRootSignatureDesc()->Flags;
  const u32 params = de->GetRootSignatureDesc()->NumParameters;
  de->Release();
  return params == 1 ? flags : ~0u;
}
}  // namespace

TEST(gpu_root_signature_serialize_drops_console_flags) {
  Built b;
  ID3DBlob* blob = nullptr;
  ID3DBlob* error = nullptr;
  REQUIRE(rt::serialize(&b.desc, D3D_ROOT_SIGNATURE_VERSION_1, reinterpret_cast<void**>(&blob),
                        reinterpret_cast<void**>(&error)) == 0);
  REQUIRE(blob != nullptr);
  const auto* bytes = static_cast<const u8*>(blob->GetBufferPointer());
  const usize size = blob->GetBufferSize();
  CHECK(flags_of(bytes, size) == D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);
  // The versioned form too.
  rt::VersionedDesc v{D3D_ROOT_SIGNATURE_VERSION_1_0, b.desc};
  ID3DBlob* blob2 = nullptr;
  CHECK(rt::serialize_versioned(&v, reinterpret_cast<void**>(&blob2), nullptr) == 0);
  if (blob2 != nullptr) {
    CHECK(flags_of(static_cast<const u8*>(blob2->GetBufferPointer()), blob2->GetBufferSize()) ==
          D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);
    blob2->Release();
  }
  CHECK(rt::serialize(nullptr, 1, nullptr, nullptr) == ob::kInvalidArg);
  CHECK(rt::create_deserializer(nullptr, 0, nullptr, nullptr) == ob::kInvalidArg);

  // The device method keeps the blob; the object answers its ids and frees on release.
  ob::This root = nullptr;
  CHECK(rt::create(nullptr, 0, bytes, size, &rt::kRootSignatureIids[0], &root) == ob::kOk);
  REQUIRE(root != nullptr);
  CHECK(rt::blob_of(root).size() == size && std::memcmp(rt::blob_of(root).data(), bytes, size) == 0);
  using Query = ob::Hresult (*)(ob::This, const ob::Iid*, ob::This*);
  ob::This same = nullptr;
  CHECK(reinterpret_cast<Query>(root->table()[0])(root, &rt::kPageableIids[2], &same) == ob::kOk && same == root);
  CHECK(reinterpret_cast<Query>(root->table()[0])(root, &rt::kPageableIids[0], &same) == ob::kNoInterface);
  using Release = u32 (*)(ob::This);
  CHECK(reinterpret_cast<Release>(root->table()[2])(root) == 1);
  CHECK(reinterpret_cast<Release>(root->table()[2])(root) == 0);
  CHECK(rt::create(nullptr, 0, bytes, 0, &rt::kRootSignatureIids[0], &root) == ob::kInvalidArg);
  CHECK(rt::blob_of(nullptr).empty());
  blob->Release();
}
