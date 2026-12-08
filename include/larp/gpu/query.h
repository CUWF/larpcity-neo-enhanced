// Query heaps (port of the heap half of larp-gpu query.rs). A title heap keeps
// one answer per query (Answers); occlusion answers start at kOld, "visible
// to every test", until the host counts them.
//
// Not ported yet: the recording half (host occlusion queries in segments on
// host lists: begin/end/drawn/close...) and its counters' report, which need
// host.rs's lists.
#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <vector>

#include "larp/gpu/object.h"
#include "larp/gpu/pageable.h"

namespace larp::gpu::query {

using object::Hresult;
using object::Iid;
using object::This;

inline constexpr std::array<Iid, 4> kHeapIids = {
    object::guid(0x0d9658ae, 0xed45, 0x469e, {0xa6, 0x1d, 0x97, 0x0e, 0xc5, 0x83, 0xca, 0xb4}),
    kPageableIids[0],
    kPageableIids[1],
    kPageableIids[2],
};

// D3D12 query types.
inline constexpr u32 kOcclusion = 0;
inline constexpr u32 kBinaryOcclusion = 1;
inline constexpr u32 kTimestamp = 2;
inline constexpr u32 kPipelineStatistics = 3;
// D3D12's occlusion heap type.
inline constexpr u32 kHeapOcclusion = 0;

// The answer of an occlusion query the host did not count: a million
// samples, visible to every test.
inline constexpr u64 kOld = u64{1} << 20;

// D3D12_QUERY_HEAP_DESC.
struct Desc {
  u32 kind;
  u32 count;
  u32 nodes;
};

// A heap's answers, one per query: the answer, then a word that is not 0
// from the recording of the query's End until the list that ended it has
// run (diagnostics). Held by the heap and by every host list whose steps
// name them.
class Answers {
 public:
  explicit Answers(u32 count);
  // The address of query `index`'s answer (what the resolving list stores from).
  [[nodiscard]] uptr answer(u32 index) const noexcept;
  [[nodiscard]] std::atomic<u64>& pending(u32 index) noexcept { return words_[index][1]; }
  [[nodiscard]] u32 count() const noexcept { return static_cast<u32>(words_.size()); }

 private:
  std::vector<std::array<std::atomic<u64>, 2>> words_;
};

// Device method (slot 0x138).
Hresult create(This device, const Desc* desc, const Iid* iid, This* out);

// The heap's description, if `heap` is one of ours.
[[nodiscard]] std::optional<Desc> desc_of(This heap);
// The occlusion heap's answers if the layer answers query `index` in it (an
// occlusion heap, `index` inside it).
[[nodiscard]] std::shared_ptr<Answers> occlusion(This heap, u32 index);

// The title's ResolveQueryData(heap, kind, first, n) with the queries
// answered: the heap's answers (to be held by the resolving list) and the
// address of each answer of first..first+n inside the heap (the rest are not
// resolved). None: not one the layer answers (not occlusion, not ours).
struct Resolved {
  std::shared_ptr<Answers> answers;
  std::vector<uptr> at;
};
[[nodiscard]] std::optional<Resolved> resolved(This heap, u32 kind, u32 first, u32 n);

// The answer at `at` (one of Answers'), as the resolving list's landing
// stores it into the title's buffer.
[[nodiscard]] u64 landed(uptr at) noexcept;

}  // namespace larp::gpu::query
