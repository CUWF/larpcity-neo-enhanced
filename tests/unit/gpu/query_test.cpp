// Query heaps: answers start "visible", resolve ranges are clipped.
#include "check.h"
#include "larp/gpu/device.h"
#include "larp/gpu/query.h"

using namespace larp;
namespace ob = larp::gpu::object;
namespace qy = larp::gpu::query;

TEST(gpu_query_heap_answers_and_resolve) {
  const ob::This dev = gpu::device::device();
  using Create = ob::Hresult (*)(ob::This, const qy::Desc*, const ob::Iid*, ob::This*);
  const auto create = reinterpret_cast<Create>(dev->table()[39]);
  const qy::Desc desc{qy::kHeapOcclusion, 8, 0};
  ob::This heap = nullptr;
  CHECK(create(dev, &desc, &qy::kHeapIids[0], &heap) == ob::kOk);
  REQUIRE(heap != nullptr);
  CHECK(qy::desc_of(heap)->count == 8);
  // Every answer starts as "a million samples".
  auto r = qy::resolved(heap, qy::kOcclusion, 2, 3);
  REQUIRE(r.has_value());
  CHECK(r->at.size() == 3);
  for (const uptr at : r->at) CHECK(qy::landed(at) == qy::kOld);
  // Past the end: clipped; a huge count saturates.
  CHECK(qy::resolved(heap, qy::kOcclusion, 6, 5)->at.size() == 2);
  CHECK(qy::resolved(heap, qy::kOcclusion, 9, 1)->at.empty());
  CHECK(qy::resolved(heap, qy::kOcclusion, 1, 0xffff'fff0u)->at.size() == 7);
  // A count written into an answer is what lands; the list keeps the answers alive.
  auto answers = qy::occlusion(heap, 4);
  REQUIRE(answers != nullptr);
  reinterpret_cast<std::atomic<u64>*>(answers->answer(4))->store(123);
  CHECK(qy::landed(r->at[2]) == 123);
  CHECK(!qy::occlusion(heap, 8));
  // Not occlusion, or not an occlusion heap: not answered by the layer.
  CHECK(!qy::resolved(heap, qy::kTimestamp, 0, 1));
  const qy::Desc stamps{1 /* timestamp heap */, 4, 0};
  ob::This tsheap = nullptr;
  CHECK(create(dev, &stamps, &qy::kHeapIids[0], &tsheap) == ob::kOk);
  CHECK(!qy::resolved(tsheap, qy::kOcclusion, 0, 1) && !qy::occlusion(tsheap, 0));
  CHECK(!qy::resolved(dev, qy::kOcclusion, 0, 1) && !qy::desc_of(nullptr));
  CHECK(create(dev, nullptr, &qy::kHeapIids[0], &heap) == ob::kInvalidArg);
  // Released heaps: answers held by a list outlive them.
  using Release = u32 (*)(ob::This);
  CHECK(reinterpret_cast<Release>(heap->table()[2])(heap) == 0);
  CHECK(qy::landed(r->at[2]) == 123 && answers.use_count() >= 2);
  CHECK(reinterpret_cast<Release>(tsheap->table()[2])(tsheap) == 0);
}
