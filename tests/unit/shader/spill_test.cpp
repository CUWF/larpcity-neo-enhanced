// The spilled user-data table of a compute program: its loads become entry
// values, what formed the pointer goes, and programs without such a table
// are left alone. The rewrite is checked against the Rust by `refdiff spill`.
#include <cstring>
#include <vector>

#include "check.h"
#include "larp/shader/spill.h"

using namespace larp;
namespace ir = larp::shader::ir;
namespace spill = larp::shader::spill;

namespace {
std::vector<u8> bytes(std::initializer_list<u32> words) {
  std::vector<u8> b(words.size() * 4);
  std::memcpy(b.data(), words.begin(), b.size());
  return b;
}
using Access = ir::Access;

// s_and_b32 s1, s1, 0xff; s_load_dwordx2 s[8:9], s[0:1], 4; s_add_u32 s2, s8, s9; s_endpgm:
// a compute program with 16 user SGPRs whose layout has `dwords` dwords from user data 16 on.
shader::NativeProgram program(u32 dwords) {
  shader::NativeProgram native;
  native.stage = shader::HwStage::Cs;
  native.vgprs = 4;
  native.layout.push_back({shader::RootType::Constants, 0, dwords, 0, 16, 0});
  native.io = shader::ComputeIo{16 << 1, {1, 1, 1}};
  native.code = bytes({0x8701'FF01, 0x0000'00FF, 0xF404'0200, 0xFA00'0004, 0x8002'0908, 0xBF81'0000});
  return native;
}
}  // namespace

TEST(spill_loads_become_inputs) {
  const shader::NativeProgram native = program(4);
  CHECK(spill::is_spilled(native));
  auto p = ir::build(native.code, native.wave64, native.vgprs);
  REQUIRE(p.has_value());
  REQUIRE(p->blocks.size() == 1 && p->blocks[0].insts.size() == 4);
  CHECK(p->inputs == (Access{{ir::Reg::s(0), {0}}, {ir::Reg::s(1), {1}}}));
  const ir::Program before = *p;

  CHECK(spill::user_data(*p, native) == 1);
  // The table's dwords 1 and 2 are user data 17 and 18; the pointer's registers are no inputs any more.
  CHECK(p->inputs == (Access{{ir::Reg::s(17), {8}}, {ir::Reg::s(18), {9}}}));
  const auto& insts = p->blocks[0].insts;
  REQUIRE(insts.size() == 2);
  CHECK(insts[0].name() == "s_add_u32" && insts[1].name() == "s_endpgm");
  CHECK(insts[0].reads == (Access{{ir::Reg::s(8), {8}}, {ir::Reg::s(9), {9}}}));
  // Nothing is left to rewrite.
  const ir::Program after = *p;
  CHECK(spill::user_data(*p, native) == 0 && *p == after);

  const auto built = spill::build(native);
  REQUIRE(built.has_value());
  CHECK(*built == after && !(*built == before));
}

TEST(spill_left_alone) {
  // A dword the program reads is in no layout entry: the load stays.
  {
    const shader::NativeProgram native = program(2);
    CHECK(spill::is_spilled(native));
    auto p = ir::build(native.code, native.wave64, native.vgprs);
    REQUIRE(p.has_value());
    const ir::Program before = *p;
    CHECK(spill::user_data(*p, native) == 0 && *p == before);
  }
  // Not a spilled table: another stage, no stage data, one register only, a table that starts elsewhere.
  for (int which = 0; which < 4; ++which) {
    shader::NativeProgram native = program(4);
    if (which == 0) native.stage = shader::HwStage::Ps;
    if (which == 1) native.io = std::monostate{};
    if (which == 2) native.io = shader::ComputeIo{1 << 1, {1, 1, 1}};
    if (which == 3) native.layout[0].user_data = 17;
    CHECK(!spill::is_spilled(native));
    auto p = ir::build(native.code, native.wave64, native.vgprs);
    REQUIRE(p.has_value());
    const ir::Program before = *p;
    CHECK(spill::user_data(*p, native) == 0 && *p == before);
  }
  // A pixel program's export patches go into the code; one past it is an error.
  {
    shader::NativeProgram native = program(4);
    native.stage = shader::HwStage::Ps;
    shader::PsIo ps;
    ps.patches.push_back({0, 4, {0x8003'0908}});  // s_add_u32 s3, s8, s9
    native.io = ps;
    const auto built = spill::build(native);
    REQUIRE(built.has_value());
    REQUIRE(built->blocks[0].insts.size() == 4);
    CHECK(built->blocks[0].insts[2].write(ir::Reg::s(3)).has_value());
    ps.patches.push_back({1, 6, {0xBF81'0000}});
    native.io = ps;
    const auto failed = spill::build(native);
    REQUIRE(!failed.has_value());
    CHECK(failed.error().reason == spill::kPatchPastCode);
  }
}
