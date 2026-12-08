// Where the descriptors of small native programs come from: a table load, a
// descriptor built around a root descriptor's address, an address no root
// parameter gives. The pass as a whole is checked against the Rust by
// `refdiff resource`.
#include <array>
#include <cstring>
#include <vector>

#include "check.h"
#include "larp/shader/resource.h"

using namespace larp;
namespace ir = larp::shader::ir;
namespace rs = larp::shader::resource;
using shader::HwStage;
using shader::RootParam;
using shader::RootType;

namespace {
std::vector<u8> bytes(std::initializer_list<u32> words) {
  std::vector<u8> b(words.size() * 4);
  std::memcpy(b.data(), words.begin(), b.size());
  return b;
}
RootParam param(RootType root, u8 user_data, u32 sgprs, u8 slot) {
  RootParam p;
  p.root = root, p.user_data = user_data, p.sgprs = sgprs, p.slot = slot;
  return p;
}
ir::Value input(const ir::Program& p, ir::Reg reg) {
  for (const auto& [r, v] : p.inputs)
    if (r == reg) return v;
  return ir::kNone;
}
}  // namespace

TEST(resource_table_load) {
  // s_mov_b32 s1, 0; s_load_dwordx4 s[16:19], s[0:1], 0x20; buffer_load_dword v24, v0, s[16:19]; s_endpgm.
  const auto p =
      ir::build(bytes({0xBE81'0380, 0xF408'0400, 0xFA00'0020, 0xE030'0000, 0x8004'1800, 0xBF81'0000}), false, 32);
  REQUIRE(p.has_value());
  REQUIRE(p->blocks.size() == 1 && p->blocks[0].insts.size() == 4);
  const std::array layout{param(RootType::Constants, 1, 1, 0), param(RootType::Table, 0, 1, 1)};
  const auto r = rs::track(*p, layout, HwStage::Ps, nullptr);
  REQUIRE(r.has_value());
  const ir::Value table = input(*p, ir::Reg::s(0));
  REQUIRE(table != ir::kNone);
  CHECK(r->params == (std::vector{rs::Resources::Param{table, 1, 0}}));
  // The load reads the table 0x20 bytes in; the buffer access takes its four dwords.
  CHECK(r->scalar == (std::vector<std::pair<rs::Site, rs::Address>>{{{0, 1}, {1, 0x20, std::nullopt}}}));
  REQUIRE(r->descriptors.size() == 1);
  const rs::Descriptor& d = r->descriptors[0];
  CHECK(d.site == (rs::Site{0, 2}) && d.role == rs::Role::Resource && d.source == rs::Source::loaded({0, 1}, 0));
  CHECK(d.source.leaves() == std::vector<const rs::Source*>{&d.source});
  CHECK(r->root_indexed_views.empty() && r->lane_copied.empty() && r->bvh.empty());
  CHECK(r->waterfall == rs::Waterfall{});

  // The same through the merged stages' user SGPRs (s8 on): s0 is no root parameter there.
  const auto gs = rs::track(*p, layout, HwStage::Gs, nullptr);
  REQUIRE(!gs.has_value());
  CHECK(gs.error() ==
        shader::ShaderError::unsupported(4, "an address in an SGPR that is no root parameter"));
  // A compute program takes such an address as it stands; the descriptor is still the load's.
  const auto cs = rs::track(*p, std::span<const RootParam>(), HwStage::Cs, nullptr);
  REQUIRE(cs.has_value());
  CHECK(cs->params.empty());
  CHECK(cs->scalar == (std::vector<std::pair<rs::Site, rs::Address>>{{{0, 1}, {rs::kMemory, 0, std::nullopt}}}));
  CHECK(cs->descriptors.size() == 1 && cs->descriptors[0].source == rs::Source::loaded({0, 1}, 0));
}

TEST(resource_built_descriptor) {
  // s_mov_b32 s16, s2; s_mov_b32 s17, s3; s_or_b32 s17, s17, 0x100000; s_mov_b32 s18, -1; s_movk_i32 s19, 7;
  // buffer_load_dword v24, v0, s[16:19]; s_endpgm.
  const auto p = ir::build(bytes({0xBE90'0302, 0xBE91'0303, 0x8811'FF11, 0x0010'0000, 0xBE92'03C1, 0xB013'0007,
                                  0xE030'0000, 0x8004'1800, 0xBF81'0000}),
                           false, 32);
  REQUIRE(p.has_value());
  const std::array layout{param(RootType::Table, 0, 1, 0), param(RootType::Descriptor, 2, 2, 1)};
  const auto r = rs::track(*p, layout, HwStage::Vs, nullptr);
  REQUIRE(r.has_value());
  CHECK(r->params.size() == 2 && r->scalar.empty());
  REQUIRE(r->descriptors.size() == 1);
  CHECK(r->descriptors[0].source ==
        rs::Source::built({1, 0, std::nullopt}, 0x0010'0000, {0xFFFF'FFFF, 7}));
  // Without the root descriptor's high half the address is not the parameter's.
  const std::array table{param(RootType::Table, 2, 1, 0)};
  const auto bad = rs::track(*p, table, HwStage::Vs, nullptr);
  REQUIRE(!bad.has_value());
  CHECK(bad.error() == shader::ShaderError::unsupported(0x18, "an address with an untracked high half"));

  CHECK(rs::inline_constant(128) == 0u && rs::inline_constant(192) == 64u && rs::inline_constant(193) == 0xFFFF'FFFFu);
  CHECK(rs::inline_constant(208) == 0xFFFF'FFF0u && rs::inline_constant(242) == 0x3F80'0000u);
  CHECK(rs::inline_constant(248) == 0x3E22'F983u && !rs::inline_constant(209) && !rs::inline_constant(125));
}

TEST(resource_refuses_undefined_values) {
  auto p = ir::build(bytes({0xBE81'0380, 0xF408'0400, 0xFA00'0020, 0xBF81'0000}), false, 32);
  REQUIRE(p.has_value());
  REQUIRE(p->blocks.size() == 1 && p->blocks[0].insts.size() == 3 && !p->blocks[0].insts[1].reads.empty());
  // The load's base as a value nothing defines: the Rust indexes out of range.
  for (auto& read : p->blocks[0].insts[1].reads) read.second = ir::Value{9999};
  const std::array layout{param(RootType::Table, 0, 1, 0)};
  const auto r = rs::track(*p, layout, HwStage::Ps, nullptr);
  REQUIRE(!r.has_value());
  CHECK(r.error() == shader::ShaderError::malformed(rs::kMalformedProgram));
}
