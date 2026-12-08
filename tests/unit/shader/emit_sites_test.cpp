// emit/sites.h's checks and substitution on two small walks (a view load, a
// loop around a 64-bit node test that leaves the hit's node pointer in v7,
// the committed-status test after it; the second with a candidate body), and
// ir::operand_reads and made::partial. The module as a whole is checked
// against the Rust by `refdiff emit sites` and `refdiff emit reads`.
#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "check.h"
#include "larp/shader/emit/made.h"
#include "larp/shader/emit/sites.h"

using namespace larp;
namespace ir = larp::shader::ir;
namespace si = larp::shader::emit::sites;
namespace made = larp::shader::emit::made;

namespace {
std::vector<u8> bytes(std::initializer_list<u32> words) {
  std::vector<u8> b(words.size() * 4);
  std::memcpy(b.data(), words.begin(), b.size());
  return b;
}

larp::shader::NativeProgram native_of(std::vector<u8> code) {
  larp::shader::NativeProgram n;
  n.stage = larp::shader::HwStage::Cs;
  n.vgprs = 64;
  n.layout = {{larp::shader::RootType::Descriptor, 0, 2, 0, 2, 0}};
  n.code = std::move(code);
  return n;
}

// s_load_dwordx4 s[4:7], s[2:3]; v7 = 0; v20, v21 = s4, s5; E (0x14): the node test on v[20:31] into v[32:35],
// v20 += v33, two scalar adds, v7 = v32, again while v35 != 0; X (0x34): v_cmp_eq_u32 vcc, 0, v7 and a select.
const std::initializer_list<u32> kWalk = {0xf4080101, 0xfa000000, 0x7e0e0280, 0x7e280204, 0x7e2a0205, 0xf19c0f01,
                                          0x00022014, 0x4a282921, 0x802f2d2e, 0x802c2e2c, 0x7e0e0320, 0x7d8a4680,
                                          0xbf87fff8, 0x7d840e80, 0x02787d3d, 0xbf810000};

si::Site walk_site() {
  si::Site s;
  s.entry = 0x14;
  s.exit = 0x34;
  s.test = 0x14;
  s.ray = {22, 23, 24, 25, 26, 27, 28};
  s.view = 0;
  s.flags = 0x10;
  s.mask = 0xff;
  s.outputs = {{7, si::Meaning::Hit}};
  return s;
}

// The same with a root load listed (0x8), v8 the candidate's pointer and v10 its kind, and behind
// `v33 != 0` the body from C (0x44): the candidate's geometry word loaded through v8 and masked into the
// decision register v9; J (0x54): v_cmp_ne_u32 vcc, 2, v9 and the select of v8 into v7.
const std::initializer_list<u32> kBody = {
    0xf4080101, 0xfa000000, 0xf4000202, 0xfa000000, 0x7e0e0280, 0x7e0c0280, 0x7e280204, 0x7e2a0205,
    0x802d2d2f, 0xf19c0f01, 0x00022014, 0x4a282921, 0x4a58592f, 0x7e100320, 0x7e140322, 0x7d8a4280,
    0xbf860006, 0xdc308000, 0x287d0008, 0x361250ff, 0xfffffffe, 0x7d8a1282, 0x020e1107, 0x7d8a4680,
    0xbf87fff0, 0x7d840e80, 0x02787d3d, 0x4a767706, 0x7e5c02b6, 0x4a5c5d2f, 0xbf810000};

si::Site body_site() {
  si::Site s;
  s.entry = 0x24;
  s.exit = 0x64;
  s.test = 0x24;
  s.ray = {22, 23, 24, 25, 26, 27, 28};
  s.view = 0;
  s.roots = {0x8};
  s.flags = 1;
  s.mask = 0x80;
  s.outputs = {{7, si::Meaning::Hit}};
  si::Body b;
  b.c = 0x44;
  b.j = 0x54;
  b.decision = 9;
  b.commit = si::Commit::ne(2);
  b.candidates = {{8, si::Meaning::Hit}, {10, si::Meaning::HitKind}};
  b.loads = {{0x44, si::Field::Geometry}};
  s.body = b;
  return s;
}
}  // namespace

TEST(emit_sites_walk) {
  const auto code = bytes(kWalk);
  const auto p = ir::build(code, false, 64);
  REQUIRE(p.has_value());
  const auto native = native_of(code);
  const si::Site site = walk_site();
  const auto plan = si::plan_sites(1, {&site, 1}, native, *p);
  REQUIRE(plan.has_value());
  REQUIRE(plan->len() == 1);
  CHECK(plan->sites[0].spare == 64 && plan->sites[0].fields == 70 && !plan->sites[0].body && !plan->sites[0].vcc);
  CHECK(plan->sites[0].e == 1 && plan->sites[0].x == 2);
  // The walk is one query, which goes on to X.
  const auto q = si::apply(*plan, *p);
  REQUIRE(q.has_value());
  REQUIRE(q->blocks.size() == 3 && q->blocks[1].insts.size() == 1);
  const auto query = si::Synthetic::of(q->blocks[1].insts[0].machine);
  REQUIRE(query.has_value());
  CHECK(query->kind == si::Kind::Query && query->spare == 64);
  CHECK(q->blocks[1].exit.kind == ir::Exit::Jump && q->blocks[1].exit.taken == 2);
  CHECK(si::detail::loops_kept(native, *p, *q));
  // The query's operands are its synthetic instruction's (those of the table's site with its ordinal).
  CHECK(ir::operand_reads(*q, q->blocks[1].insts[0]) == query->operand_reads(1));
  // An instruction of the program's own: v_add_nc_u32 v20, v33, v20 reads both, and the node test its address.
  const auto add = ir::operand_reads(*p, p->blocks[1].insts[1]);
  CHECK(std::ranges::find(add, ir::Reg::v(33)) != add.end() && std::ranges::find(add, ir::Reg::v(20)) != add.end());
  const auto test = ir::operand_reads(*p, p->blocks[1].insts[0]);
  CHECK(std::ranges::find(test, ir::Reg::v(22)) != test.end() && std::ranges::find(test, ir::Reg::v(32)) == test.end());

  // What the checks refuse.
  si::Site bad = site;
  bad.ray = {23, 22, 24, 25, 26, 27, 28};
  auto refused = si::plan_sites(1, {&bad, 1}, native, *p);
  REQUIRE(!refused.has_value());
  CHECK(refused.error() == "site 0 (E 0x14): ray: the node test names other registers than the listed ones");
  bad = site;
  bad.outputs = {{7, si::Meaning::Hit}, {7, si::Meaning::Zero}};
  refused = si::plan_sites(1, {&bad, 1}, native, *p);
  REQUIRE(!refused.has_value());
  CHECK(refused.error() == "site 0 (E 0x14): meanings: an output listed twice");
  bad = site;
  bad.outputs = {{7, si::Meaning::Zero}};
  refused = si::plan_sites(1, {&bad, 1}, native, *p);
  REQUIRE(!refused.has_value());
  CHECK(refused.error() == "site 0 (E 0x14): not exactly one hit output");
  const auto wide = ir::build(code, true, 64);
  REQUIRE(wide.has_value());
  refused = si::plan_sites(1, {&site, 1}, native, *wide);
  REQUIRE(!refused.has_value());
  CHECK(refused.error() == "a wave64 program (the sites are read for wave32)");
  // No table entry has this hash.
  CHECK(!si::plan(1, native, *p).has_value());
}

TEST(emit_sites_body) {
  const auto code = bytes(kBody);
  const auto p = ir::build(code, false, 64);
  REQUIRE(p.has_value());
  const auto native = native_of(code);
  const si::Site site = body_site();
  const auto plan = si::plan_sites(1, {&site, 1}, native, *p);
  REQUIRE(plan.has_value());
  REQUIRE(plan->len() == 1 && plan->sites[0].body.has_value());
  const si::Range& body = *plan->sites[0].body;
  CHECK(body.c.first == 2 && body.c.second == 0 && body.j.first == 2 && body.j.second == 2);
  CHECK(body.contains(2, 1) && !body.contains(2, 2) && !body.contains(1, 0));
  // The walk writes VCC itself: nothing keeps it around the loop.
  CHECK(!plan->sites[0].vcc);
  const auto q = si::apply(*plan, *p);
  REQUIRE(q.has_value());
  CHECK(q->blocks.size() == 8);
  // The spare registers are set at the program's start, and every kind of the loop is there once.
  REQUIRE(!q->blocks[0].insts.empty());
  const auto init = si::Synthetic::of(q->blocks[0].insts[0].machine);
  REQUIRE(init.has_value());
  CHECK(init->kind == si::Kind::Init);
  u32 seen[7] = {};
  for (const auto& b : q->blocks)
    for (const auto& i : b.insts)
      if (const auto s = si::Synthetic::of(i.machine)) ++seen[static_cast<usize>(s->kind)];
  CHECK(seen[static_cast<usize>(si::Kind::Query)] == 0);
  for (const si::Kind k : {si::Kind::Init, si::Kind::Trace, si::Kind::Proceed, si::Kind::Candidate, si::Kind::Commit,
                           si::Kind::Committed})
    CHECK(seen[static_cast<usize>(k)] == 1);
  // The table's commit value must be the code's.
  si::Site bad = site;
  bad.body->commit = si::Commit::eq(2);
  const auto refused = si::plan_sites(1, {&bad, 1}, native, *p);
  REQUIRE(!refused.has_value());
  CHECK(refused.error() ==
        "site 0 (E 0x24): commit: the walk commits where the decision register is Ne(2), the table says Eq(2)");
}

TEST(emit_made_partial) {
  CHECK(made::partial("v_add_u16") && made::partial("v_fmac_f16") && made::partial("v_mixlo_f16"));
  CHECK(!made::partial("v_cvt_f32_f16") && made::partial("v_cvt_f16_f32"));
  CHECK(!made::partial("v_pk_fmac_f16") && !made::partial("v_cvt_pknorm_i16_f32") && !made::partial("v_add_nc_u32"));
  CHECK(!made::partial("v_mov_b32") && !made::partial(""));
}
