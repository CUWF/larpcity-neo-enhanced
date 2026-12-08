// Native programs: the PC layout, a blob that is not XBCH, and the compute
// dispatch arithmetic.
#include <cstring>
#include <vector>

#include "check.h"
#include "larp/shader/native.h"

using namespace larp;
namespace s = larp::shader;

TEST(native_layouts_and_errors) {
  // No XDAT at 0x18: the PC layout, no native programs.
  CHECK(s::native_programs(std::vector<u8>(0x40, 0)).value().empty());
  // One kind 0x0d entry whose blob is not XBCH.
  std::vector<u8> part(0x18, 0);
  part.insert(part.end(), {'X', 'D', 'A', 'T', 1, 0, 0, 0, 0x24, 0, 0, 0});
  part.insert(part.end(), {0x0d, 0, 0, 0, 0x30, 0, 0, 0, 4, 0, 0, 0});
  part.insert(part.end(), {'N', 'O', 'P', 'E'});
  const auto r = s::native_programs(part);
  CHECK(!r && r.error() == s::ShaderError::malformed("native blob lacks XBCH magic"));
}

TEST(native_compute_sgprs) {
  // 4 user SGPRs, group ids x and z, group info, scratch; 2 thread id VGPRs; 3 LDS granules.
  s::ComputeIo cs{4u << 1 | 1u << 7 | 1u << 9 | 1u << 10 | 1u | 1u << 11 | 3u << 15, {64, 1, 1}};
  CHECK(cs.user_sgprs() == 4);
  const auto [ids, info] = cs.system_sgprs();
  CHECK(ids[0] == std::optional<u8>(4) && !ids[1] && ids[2] == std::optional<u8>(5) && info == std::optional<u8>(6));
  CHECK(cs.initialized_sgprs() == 8 && cs.thread_id_vgprs() == 2 && cs.lds_bytes() == 1536);
  CHECK(s::user_sgpr(s::HwStage::Gs, 2) == 10 && s::user_sgpr(s::HwStage::Ps, 2) == 2);
}
