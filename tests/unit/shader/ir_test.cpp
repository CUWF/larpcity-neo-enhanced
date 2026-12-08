// The SSA form of small native programs: value numbering, the old-value read
// of a masked VGPR write, a parked scalar's move, a branch to the entry.
// The transforms are checked against the Rust by `refdiff ir`.
#include <cstring>
#include <vector>

#include "check.h"
#include "larp/shader/ir.h"

using namespace larp;
namespace ir = larp::shader::ir;

namespace {
std::vector<u8> bytes(std::initializer_list<u32> words) {
  std::vector<u8> b(words.size() * 4);
  std::memcpy(b.data(), words.begin(), b.size());
  return b;
}
using Access = ir::Access;
}  // namespace

TEST(ir_build_straight_line) {
  // s_mov_b32 s17, exec_lo; v_readlane_b32 s13, v31, 3; v_add_f32 v29, v10, v12;
  // s_add_u32 s1, s13, s20; s_mov_b32 s10, exec_lo; s_endpgm (wave64, 35 VGPRs).
  const auto p = ir::build(
      bytes({0xBE91'037E, 0xD760'000D, 0x0001'071F, 0x063A'190A, 0x8001'140D, 0xBE8A'037E, 0xBF81'0000}), true, 35);
  REQUIRE(p.has_value());
  CHECK(p->wave64 && p->vgprs == 35);
  REQUIRE(p->blocks.size() == 1);
  const auto& b = p->blocks[0];
  CHECK(b.offset == 0 && b.preds.empty() && b.phis.empty() && b.exit == ir::Exit::end());
  REQUIRE(b.insts.size() == 6);
  // Registers read before any write, in register order; v31 is not one: its lane 3 is a
  // parked scalar, which got the first trap temporary's code (108).
  CHECK(p->inputs == (Access{{ir::Reg::s(20), {0}},
                             {ir::Reg::s(108), {1}},
                             {ir::Reg::s(126), {2}},
                             {ir::Reg::s(127), {3}},
                             {ir::Reg::v(10), {4}},
                             {ir::Reg::v(12), {5}},
                             {ir::Reg::v(29), {6}}}));
  CHECK(b.insts[0].name() == "s_mov_b32");
  CHECK(b.insts[0].reads == (Access{{ir::Reg::s(126), {2}}}) && b.insts[0].writes == (Access{{ir::Reg::s(17), {7}}}));
  // The restore of the parked scalar is a scalar move.
  CHECK(b.insts[1].name() == "s_mov_b32" && b.insts[1].machine.offset == 4);
  CHECK(b.insts[1].reads == (Access{{ir::Reg::s(108), {1}}}) && b.insts[1].writes == (Access{{ir::Reg::s(13), {8}}}));
  // A vector instruction reads EXEC and the old value of the VGPR it writes.
  CHECK(b.insts[2].name() == "v_add_f32");
  CHECK(b.insts[2].reads == (Access{{ir::Reg::v(10), {4}},
                                    {ir::Reg::v(12), {5}},
                                    {ir::Reg::s(126), {2}},
                                    {ir::Reg::s(127), {3}},
                                    {ir::Reg::v(29), {6}}}));
  CHECK(b.insts[2].writes == (Access{{ir::Reg::v(29), {9}}}));
  CHECK(b.insts[2].read(ir::Reg::v(12)) == std::optional(ir::Value{5}));
  CHECK(!b.insts[2].read(ir::Reg::v(11)) && b.insts[2].write(ir::Reg::v(29)) == std::optional(ir::Value{9}));
  // s_add_u32 writes SCC.
  CHECK(b.insts[3].writes == (Access{{ir::Reg::s(1), {10}}, {ir::Reg::scc(), {11}}}));
  CHECK(b.insts[5].name() == "s_endpgm" && b.insts[5].reads.empty() && b.insts[5].writes.empty());
  CHECK(!ir::without_early_outs(*p) && !ir::without_skips(*p, true) && ir::left(*p).empty());
  CHECK(ir::ways(*p) == std::vector<std::optional<ir::Way>>(1));
}

TEST(ir_build_branch_to_entry) {
  // s_branch -1: the entry would need a phi for what the hardware set up.
  const auto p = ir::build(bytes({0xBF82'FFFF}), false, 32);
  REQUIRE(!p.has_value());
  CHECK(p.error() == shader::ShaderError::unsupported(0, "a branch to the program entry"));
}
