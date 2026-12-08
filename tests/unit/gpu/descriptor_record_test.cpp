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
  // A placed view's description splits into its shape and address and back.
  std::array<u32, 16> desc{};
  for (u32 i = 0; i < 16; ++i) desc[i] = 100 + i;
  const auto split = ds::shape_of(true, shape(3).resource, desc);
  CHECK(split.address == (u64{111} << 32 | 110));
  CHECK(ds::desc_of(split.shape, split.address) == desc);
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
