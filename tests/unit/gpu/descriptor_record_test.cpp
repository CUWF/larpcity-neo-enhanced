// Descriptor records: codecs on edge values, and the lock-free shape table.
#include <atomic>
#include <thread>
#include <vector>

#include "check.h"
#include "larp/gpu/descriptor_record.h"

using namespace larp;
namespace ds = larp::gpu::descriptor;

namespace {
ds::Shape shape(u32 seed) {
  ds::Shape s;
  s.unordered = (seed & 1) != 0;
  for (u32 i = 0; i < 14; ++i) s.resource[i] = seed * 31 + i;
  for (u32 i = 0; i < 14; ++i) s.rest[i] = seed ^ (i << 8);
  return s;
}
}  // namespace

TEST(gpu_descriptor_record_codecs) {
  // Sizes below 16 KiB in bytes; above, in 256-byte units below 4 MiB.
  for (const u32 size : {0u, 1u, 16383u, 16384u, 65536u, (4u << 20) - 256}) {
    const auto w = ds::constant_words(0x1234'5678'9000ull, size);
    REQUIRE(w.has_value());
    CHECK(ds::kind_of((*w)[1]) == ds::kConstant);
    CHECK(ds::constant_of((*w)[0], (*w)[1]) == (ds::ConstantView{0x1234'5678'9000ull, size}));
  }
  CHECK(!ds::constant_words(0, 16385));      // not a multiple of 256
  CHECK(!ds::constant_words(0, 4u << 20));   // reaches 4 MiB
  CHECK(!ds::constant_words(u64{1} << 47, 16));  // past 47 bits
  CHECK(ds::constant_words((u64{1} << 47) - 1, 16).has_value());
  // Placed and mip records carry a 22-bit shape and 40 bits.
  const auto p = ds::placed_words((1u << 22) - 1, (u64{1} << 40) - 1);
  CHECK(ds::kind_of(p[1]) == ds::kPlaced);
  const auto b = ds::placed_bits(p[0], p[1]);
  CHECK(b.shape == (1u << 22) - 1 && b.bits == (u64{1} << 40) - 1);
  CHECK(ds::kind_of(ds::mip_words(5, 77)[1]) == ds::kMip && ds::placed_bits(ds::mip_words(5, 77)[0], ds::mip_words(5, 77)[1]).bits == 77);
  // A table entry's generation never reaches the kind bits.
  CHECK(ds::payload(7, ds::kGenerations | (ds::kConstant << ds::kKindShift)) == (u64{ds::kGenerations} << 32 | 7));
  // A placed view's description splits into its shape and address and back,
  // but for what the title leaves as its stack held it: the resource
  // description's words 1 and 13, and the view's console words 12 to 15 (of
  // a view of no known dimension all 10 view words are kept).
  std::array<u32, 16> desc{};
  for (u32 i = 0; i < 16; ++i) desc[i] = 100 + i;
  const auto split = ds::shape_of(true, shape(3).resource, desc);
  CHECK(split.address == (u64{111} << 32 | 110));
  std::array<u32, 16> kept = desc;
  kept[12] = kept[13] = kept[14] = kept[15] = 0;
  CHECK(ds::desc_of(split.shape, split.address) == kept);
  std::array<u32, 14> key = shape(3).resource;
  key[1] = key[13] = 0;
  CHECK(split.shape.resource == key);
}

// descriptor.rs's normalize_placed_desc_preserves_tex1d_array_srv_min_lod_clamp.
TEST(gpu_descriptor_placed_description_normalized) {
  std::array<u32, 16> a;
  a.fill(0xDEAD'BEEF);
  a[0] = 28;           // DXGI_FORMAT_R8G8B8A8_UNORM
  a[1] = 3;            // D3D12_SRV_DIMENSION_TEXTURE1DARRAY
  a[2] = 0x1688;       // Shader4ComponentMapping
  a[3] = 0xCAFE'BABE;  // alignment padding (must be zeroed)
  a[4] = 0;            // MostDetailedMip
  a[5] = 4;            // MipLevels
  a[6] = 1;            // FirstArraySlice
  a[7] = 2;            // ArraySize
  a[8] = std::bit_cast<u32>(2.0f);  // ResourceMinLODClamp (must survive)
  a[9] = 0xBAAD'F00D;  // union tail padding (must be zeroed)
  a[10] = 0x1111'2222;  // placed address lo
  a[11] = 0x0000'0001;  // placed address hi
  // a[12..16] stay 0xDEADBEEF (console trailing fields, must be zeroed)
  const auto norm_a = ds::normalize_placed_desc(false, a);
  CHECK(norm_a[3] == 0);
  CHECK(norm_a[8] == std::bit_cast<u32>(2.0f));
  CHECK(norm_a[9] == 0);
  CHECK(norm_a[10] == a[10] && norm_a[11] == a[11]);
  CHECK(norm_a[12] == 0 && norm_a[13] == 0 && norm_a[14] == 0 && norm_a[15] == 0);

  auto b = a;
  b[8] = std::bit_cast<u32>(3.0f);
  const std::array<u32, 14> resource{};
  // Views with another ResourceMinLODClamp have distinct shapes.
  CHECK(!(ds::shape_of(false, resource, a).shape == ds::shape_of(false, resource, b).shape));
  auto a_dirty = a;
  a_dirty[3] = 0x1234'5678;
  a_dirty[9] = 0x8765'4321;
  a_dirty[12] = 0xAAAA'BBBB;
  // The same view with other padding and tail garbage has the same shape.
  CHECK(ds::shape_of(false, resource, a).shape == ds::shape_of(false, resource, a_dirty).shape);
  // And so with other filler in the resource description's words 1 and 13.
  std::array<u32, 14> filler{};
  filler[1] = 0x1357;
  filler[13] = 0x2468;
  CHECK(ds::shape_of(false, resource, a).shape == ds::shape_of(false, filler, a).shape);

  // UAV Texture1DArray uses 5 words (0..5); words 5..10 remain zeroed.
  std::array<u32, 16> uav;
  uav.fill(0xDEAD'BEEF);
  uav[0] = 28;
  uav[1] = 3;  // D3D12_UAV_DIMENSION_TEXTURE1DARRAY
  uav[2] = 0;  // MipSlice
  uav[3] = 1;  // FirstArraySlice
  uav[4] = 2;  // ArraySize
  uav[10] = 0x3333'4444;
  uav[11] = 0x0000'0002;
  const auto norm_uav = ds::normalize_placed_desc(true, uav);
  for (usize i = 0; i < 5; ++i) CHECK(norm_uav[i] == uav[i]);
  for (usize i = 5; i < 10; ++i) CHECK(norm_uav[i] == 0);
  CHECK(norm_uav[10] == uav[10] && norm_uav[11] == uav[11]);
  for (usize i = 12; i < 16; ++i) CHECK(norm_uav[i] == 0);
}

TEST(gpu_descriptor_shape_table_numbers_once) {
  ds::ShapeTable<64> table;
  const auto a = shape(1), b = shape(2);
  CHECK(!table.find(a, ds::shape_hash(a)));
  CHECK(table.number(a, ds::shape_hash(a)) == std::optional<u32>(0));
  CHECK(table.number(b, ds::shape_hash(b)) == std::optional<u32>(1));
  CHECK(table.number(a, ds::shape_hash(a)) == std::optional<u32>(0));  // the same number again
  CHECK(table.find(b, ds::shape_hash(b)) == std::optional<u32>(1));
  CHECK(*table.at(1) == b && table.at(2) == nullptr && table.at(1000) == nullptr);
  // Colliding hashes still find their own shapes (open addressing).
  const auto c = shape(3);
  CHECK(table.number(c, ds::shape_hash(a)) == std::optional<u32>(2));
  CHECK(table.find(c, ds::shape_hash(a)) == std::optional<u32>(2));
  CHECK(table.find(a, ds::shape_hash(a)) == std::optional<u32>(0));
  // Full: no number (the view becomes a table entry).
  for (u32 i = 10; table.size() < 64; ++i) CHECK(table.number(shape(i), ds::shape_hash(shape(i))).has_value());
  CHECK(!table.number(shape(999), ds::shape_hash(shape(999))));
  CHECK(table.number(b, ds::shape_hash(b)) == std::optional<u32>(1));  // known ones still answer
}

TEST(gpu_descriptor_shape_table_threads_agree) {
  ds::ShapeTable<1024> table;
  constexpr u32 kThreads = 8, kKinds = 300;
  std::vector<std::vector<u32>> got(kThreads, std::vector<u32>(kKinds));
  std::atomic<bool> go{false};
  std::vector<std::thread> threads;
  for (u32 t = 0; t < kThreads; ++t)
    threads.emplace_back([&, t] {
      while (!go.load()) std::this_thread::yield();
      for (u32 k = 0; k < kKinds; ++k) {
        const u32 i = (k * 7 + t * 13) % kKinds;  // each thread in its own order
        got[t][i] = table.number(shape(i), ds::shape_hash(shape(i))).value_or(~0u);
      }
    });
  go = true;
  for (auto& th : threads) th.join();
  CHECK(table.size() == kKinds);
  for (u32 t = 1; t < kThreads; ++t) CHECK(got[t] == got[0]);
  for (u32 i = 0; i < kKinds; ++i) CHECK(got[0][i] < kKinds && *table.at(got[0][i]) == shape(i));
  // The layer's own table exists, one for the process: the tests run before this one may have numbered
  // shapes in it, so its count is only bounded here.
  CHECK(&ds::shapes() == &ds::shapes() && ds::shapes().size() <= ds::kShapes);
}
