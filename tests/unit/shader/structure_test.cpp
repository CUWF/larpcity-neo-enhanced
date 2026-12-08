// The per-lane form of small native programs: a branch on a compare result
// becomes the lane's own bit, a narrowed EXEC stays as a guard. The pass as a
// whole is checked against the Rust by `refdiff structure`.
#include <array>
#include <cstring>
#include <vector>

#include "check.h"
#include "larp/shader/structure.h"

using namespace larp;
namespace ir = larp::shader::ir;
namespace st = larp::shader::structure;

namespace {
std::vector<u8> bytes(std::initializer_list<u32> words) {
  std::vector<u8> b(words.size() * 4);
  std::memcpy(b.data(), words.begin(), b.size());
  return b;
}
using Conditions = std::array<std::pair<st::Bool, bool>, 2>;
}  // namespace

TEST(structure_branch_on_compare) {
  // v_cmp_gt_f32 vcc, v1, v2; s_cbranch_vccz +1; v_add_f32 v3, v1, v2; s_endpgm (wave32).
  const auto p = ir::build(bytes({0x7C08'0501, 0xBF86'0001, 0x0606'0501, 0xBF81'0000}), false, 32);
  REQUIRE(p.has_value());
  REQUIRE(p->blocks.size() == 3);
  const auto vcc = p->blocks[0].insts[0].write(ir::Reg::s(ir::kVcc));
  const auto exec = p->blocks[0].insts[0].read(ir::Reg::s(ir::kExec));
  REQUIRE(vcc.has_value() && exec.has_value());
  const auto s = st::structure(*p);
  REQUIRE(s.has_value());

  // The lanes whose compare holds go on to the add; the others take the branch.
  const st::Bool set = s->reach[1];
  CHECK(s->reach == (std::vector<st::Bool>{st::kTrue, set, st::kTrue}));
  CHECK(s->bools.node(set) == std::optional(std::tuple{st::Atom::lane(*vcc), st::kFalse, st::kTrue}));
  REQUIRE(s->exits.size() == 3);
  const st::LaneExit& x = s->exits[0];
  CHECK(x.kind == st::LaneExit::Branch && x.taken == 2 && x.not_taken == 1);
  CHECK(s->bools.node(x.when) == std::optional(std::tuple{st::Atom::lane(*vcc), st::kTrue, st::kFalse}));
  CHECK(s->exits[1].kind == st::LaneExit::Jump && s->exits[1].taken == 2 && s->exits[2].kind == st::LaneExit::End);
  CHECK(s->bools.support(x.when) == std::vector{st::Atom::lane(*vcc)});
  CHECK(!s->bools.node(st::kTrue) && st::Atom::lane(*vcc).values() == std::vector{*vcc});
  // EXEC holds every lane throughout: no instruction needs a guard.
  for (const auto& block : s->guards)
    for (const auto& g : block) CHECK(!g);
  CHECK(s->masks == (std::map<ir::Value, st::Bool>{{*exec, st::kTrue}, {*vcc, set}}));
  CHECK(s->active == (std::set<ir::Value>{*exec, *vcc}));
  CHECK(s->mask_bits(*vcc, std::nullopt) == std::optional(set) && !s->mask_bits(*vcc, *vcc));
  CHECK(s->highs.empty() && s->phi_masks.empty() && s->wide.empty() && s->scc_some.empty());
  CHECK(s->left.empty() && s->revived.empty() && s->leaks.empty());
  // s_cbranch_vccz: the console takes it when every lane's `when` holds.
  CHECK(s->wave_any == (std::vector<std::optional<bool>>{false, std::nullopt, std::nullopt}));

  // No lane both reaches the add and takes the branch.
  CHECK(!s->bools.meet(Conditions{{{set, true}, {x.when, true}}}));
  CHECK(s->bools.meet(Conditions{{{set, true}, {x.when, false}}}));
  st::Meets seen;
  CHECK(!s->bools.meet_seen(Conditions{{{set, true}, {x.when, true}}}, seen) && seen.none.size() == 1);

  st::Bools b = s->bools;
  CHECK(b.not_(set) == x.when && b.and_(set, x.when) == st::kFalse && b.or_(set, x.when) == st::kTrue);
  CHECK(b.xor_(set, x.when) == st::kTrue && b.implies(set, set) && !b.implies(st::kTrue, set));
  CHECK(b.var(st::Atom::lane(*vcc)) == std::optional(set) && !b.var(st::Atom::lane(*exec)));
  CHECK(b.compose(x.when, set, st::kTrue) == st::kFalse);
  CHECK(b.forget_where(set, [](usize) { return true; }) == st::kTrue && !b.overflowed());
  st::Reordered r(s->bools);
  const auto there = r.import(s->bools, x.when);
  REQUIRE(there.has_value());
  CHECK(r.node(*there) == std::optional(std::tuple{st::Atom::lane(*vcc), st::kTrue, st::kFalse}));

  // With the branch as the whole wave takes it, a lane learns nothing from the way it went.
  const auto wide = st::structure_wide(*p, {0});
  REQUIRE(wide.has_value());
  CHECK(wide->reach == (std::vector<st::Bool>{st::kTrue, st::kTrue, st::kTrue}) && wide->wide == std::set<usize>{0});
}

TEST(structure_guard_under_saved_exec) {
  // v_cmp_gt_f32 vcc, v1, v2; s_and_saveexec_b64 s0, vcc; v_add_f32 v3, v1, v2; s_endpgm (wave64).
  const auto p = ir::build(bytes({0x7C08'0501, 0xBE80'246A, 0x0606'0501, 0xBF81'0000}), true, 32);
  REQUIRE(p.has_value());
  REQUIRE(p->blocks.size() == 1 && p->blocks[0].insts.size() == 4);
  const auto& insts = p->blocks[0].insts;
  const auto vcc = insts[0].write(ir::Reg::s(ir::kVcc));
  const auto saved = insts[1].write(ir::Reg::s(0)), saved_hi = insts[1].write(ir::Reg::s(1));
  const auto narrowed = insts[1].write(ir::Reg::s(ir::kExec)), narrowed_hi = insts[1].write(ir::Reg::s(ir::kExec + 1));
  REQUIRE(vcc && saved && saved_hi && narrowed && narrowed_hi);
  const auto s = st::structure(*p);
  REQUIRE(s.has_value());
  // Every lane reaches the add, but only those of the compare run it.
  CHECK(s->reach == std::vector{st::kTrue});
  REQUIRE(s->guards.size() == 1 && s->guards[0].size() == 4);
  const auto guard = s->guards[0][2];
  REQUIRE(guard.has_value());
  CHECK(!s->guards[0][0] && !s->guards[0][1] && !s->guards[0][3]);
  CHECK(s->bools.node(*guard) == std::optional(std::tuple{st::Atom::lane(*vcc), st::kFalse, st::kTrue}));
  // The saved EXEC is all lanes, the new one the compare's.
  CHECK(s->mask_bits(*saved, std::nullopt) == std::optional(st::kTrue));
  CHECK(s->mask_bits(*narrowed, *narrowed_hi) == guard && !s->mask_bits(*narrowed, *saved_hi));
  CHECK(s->highs.at(*saved_hi) == *saved && s->highs.at(*narrowed_hi) == *narrowed);
  CHECK(s->active.contains(*narrowed) && s->active.contains(*vcc) && s->active.contains(*saved));
  // SCC of the saveexec is "some lane is left".
  const auto scc = insts[1].write(ir::Reg::scc());
  REQUIRE(scc.has_value());
  CHECK(s->scc_some == (std::map<ir::Value, st::Bool>{{*scc, *guard}}));
  CHECK(st::live_quad_sources(*p).empty());
}

TEST(structure_refuses_mismatched_blocks) {
  auto p = ir::build(bytes({0x7C08'0501, 0xBF86'0001, 0x0606'0501, 0xBF81'0000}), false, 32);
  REQUIRE(p.has_value());
  p->blocks[1].exit = ir::Exit::jump(7);
  const auto s = st::structure(*p);
  REQUIRE(!s.has_value());
  CHECK(s.error() == shader::ShaderError::isa(0, st::kMalformedProgram));
}
