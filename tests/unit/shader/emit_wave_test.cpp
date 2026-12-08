// emit/wave.h, emit/counted.h and emit/threading.h on small programs: a
// wave32 OR over the active lanes, the lane sets a 16-bit float sum may join,
// a loop that counts to 1,024, and a triangle whose join tests the flag its
// arm sets. The modules as a whole are checked against the Rust by
// `refdiff emit wave|counted|threading`.
#include <cstring>
#include <initializer_list>
#include <vector>

#include "check.h"
#include "larp/shader/emit/counted.h"
#include "larp/shader/emit/threading.h"
#include "larp/shader/emit/wave.h"

using namespace larp;
namespace ir = larp::shader::ir;
namespace st = larp::shader::structure;
namespace wv = larp::shader::emit::wave;
using larp::shader::emit::counted::Counted;
using larp::shader::emit::threading::constant_edges;
using larp::shader::emit::threading::Edge;

namespace {
std::vector<u8> bytes(std::initializer_list<u32> words) {
  std::vector<u8> b(words.size() * 4);
  std::memcpy(b.data(), words.begin(), b.size());
  return b;
}
constexpr u32 sop1(u32 op, u32 d, u32 a) { return 0xBE80'0000u | d << 16 | op << 8 | a; }
constexpr u32 sop2(u32 op, u32 d, u32 a, u32 b) { return 0x8000'0000u | op << 23 | d << 16 | b << 8 | a; }
constexpr u32 sopc(u32 op, u32 a, u32 b) { return 0xBF00'0000u | op << 16 | b << 8 | a; }
constexpr u32 sopk(u32 op, u32 d, u32 imm) { return 0xB000'0000u | op << 23 | d << 16 | imm; }
constexpr u32 vop1(u32 op, u32 d, u32 src) { return 0x7E00'0000u | d << 17 | op << 9 | src; }
constexpr u32 vop2(u32 op, u32 d, u32 a, u32 b) { return op << 25 | d << 17 | b << 9 | a; }
constexpr u32 vopc(u32 op, u32 a, u32 b) { return 0x7C00'0000u | op << 17 | b << 9 | a; }
constexpr u32 branch(u32 op, i32 words) { return 0xBF80'0000u | op << 16 | (static_cast<u32>(words) & 0xFFFF); }
constexpr u32 kEnd = 0xBF81'0000u;
// The DPP16 dword: the source VGPR and the permutation, every row and bank written.
constexpr u32 dpp(u32 src, u32 ctrl) { return src | ctrl << 8 | 0xFFu << 24; }
}  // namespace

TEST(emit_wave_buddies) {
  CHECK(wv::buddies(1, 2) && wv::buddies(2, 1) && wv::buddies(0x3, 0xC) && wv::buddies(0xFF00, 0x00FF));
  CHECK(wv::buddies(0xFFFF'FFFFull, 0xFFFF'FFFF'0000'0000ull));
  // Not the two halves of one aligned run: lanes 1 and 2, lanes 0-1 and 4-5, sets of different sizes.
  CHECK(!wv::buddies(2, 4) && !wv::buddies(0x3, 0x30) && !wv::buddies(1, 6) && !wv::buddies(0x7, 0x38));
  CHECK(!wv::buddies(0, 0) && !wv::buddies(~0ull, ~0ull) && !wv::buddies(1, 1));
}

TEST(emit_wave_or_reduction) {
  // s_or_saveexec_b32 s40, -1; v_cndmask_b32 v8, 0, v0, s40 (VOP3); the four DPP steps of
  // v_or_b32 (pairs, quads, half rows, rows); v_permlanex16_b32 v12, v8, 0, 0; v_or_b32 v8, v12, v8;
  // v_readlane_b32 s51, v8, 31; s_mov_b32 exec_lo, s40; s_endpgm.
  const auto p = ir::build(bytes({sop1(0x3d, 40, 193),
                                  0xD400'0000u | 0x101u << 16 | 8, 128u | 256u << 9 | 40u << 18,
                                  vop2(0x1c, 8, 0xFA, 8), dpp(8, 0xB1),
                                  vop2(0x1c, 8, 0xFA, 8), dpp(8, 0x4E),
                                  vop2(0x1c, 8, 0xFA, 8), dpp(8, 0x141),
                                  vop2(0x1c, 8, 0xFA, 8), dpp(8, 0x140),
                                  0xD400'0000u | 0x378u << 16 | 12, (256u + 8) | 128u << 9 | 128u << 18,
                                  vop2(0x1c, 8, 256 + 12, 8),
                                  0xD400'0000u | 0x360u << 16 | 51, (256u + 8) | (128u + 31) << 9,
                                  sop1(3, 126, 40), kEnd}),
                           false, 32);
  REQUIRE(p.has_value());
  REQUIRE(p->blocks.size() == 1 && p->blocks[0].insts.size() == 11);
  const auto& insts = p->blocks[0].insts;
  const auto found = wv::sections(*p, 0);
  REQUIRE(found.size() == 1 && found.begin()->first == 0);
  const wv::Section& sec = found.begin()->second;
  CHECK(sec.end == 9);
  const auto saved = insts[0].write(ir::Reg::s(40));
  const auto x = insts[1].read(ir::Reg::v(0));
  REQUIRE(saved && x);
  const auto shape_of = [&](usize i, ir::Reg r) -> const wv::Shape* {
    const auto w = insts[i].write(r);
    if (!w) return nullptr;
    const auto it = sec.shapes.find(*w);
    return it != sec.shapes.end() ? &it->second : nullptr;
  };
  // The masked source, the partial ORs (no one shape), then the OR over every lane in v8 and s51.
  const wv::Shape* own = shape_of(1, ir::Reg::v(8));
  REQUIRE(own);
  CHECK(*own == wv::Shape::masked(*x, *saved, 0));
  CHECK(!shape_of(2, ir::Reg::v(8)) && !shape_of(5, ir::Reg::v(8)));
  const wv::Shape all = wv::Shape::active(wv::Op::Or, *x, *saved, 0);
  const wv::Shape* v8 = shape_of(7, ir::Reg::v(8));
  const wv::Shape* s51 = shape_of(8, ir::Reg::s(51));
  REQUIRE(v8 && s51);
  CHECK(*v8 == all && *s51 == all);
  CHECK(wv::sections(*p, 7).empty());

  // A saveexec of anything else starts no section.
  const auto q = ir::build(bytes({sop1(0x3d, 40, 129), sop1(3, 126, 40), kEnd}), false, 32);
  REQUIRE(q.has_value());
  CHECK(wv::sections(*q, 0).empty());
}

TEST(emit_counted_loop) {
  // s_mov_b32 s20, 0; loop: v_add_nc_u32 v1, v1, v2; s_add_i32 s20, s20, 1; s_cmpk_lt_i32 s20, 1024;
  // s_cbranch_scc1 loop; s_endpgm.
  const auto build = [](u32 test) {
    return ir::build(bytes({sop1(3, 20, 128), vop2(0x25, 1, 256 + 1, 2), sop2(2, 20, 20, 129), test, branch(5, -4), kEnd}),
                     false, 32);
  };
  const auto p = build(sopk(3 + 4, 20, 1024));
  REQUIRE(p.has_value());
  REQUIRE(p->blocks.size() == 3 && p->blocks[1].preds.size() == 2);
  const Counted counted(*p);
  const auto later = [](usize q) { return q >= 1; };
  CHECK(counted.passes(1, later) == 1024u);
  // No back edge, both edges back edges, no such block.
  CHECK(!counted.passes(1, [](usize) { return false; }));
  CHECK(!counted.passes(1, [](usize) { return true; }));
  CHECK(!counted.passes(9, later));
  // Compared with a register: the count depends on data.
  const auto q = build(sopc(4, 20, 21));
  REQUIRE(q.has_value());
  CHECK(!Counted(*q).passes(1, later));
  // `s_cmp_lg_u32 s20, 3` never fails from 0 by steps of 2: followed 2^20 passes, then given up.
  const auto r = ir::build(bytes({sop1(3, 20, 128), sop2(2, 20, 20, 130), sopc(7, 20, 131), branch(5, -3), kEnd}), false, 32);
  REQUIRE(r.has_value());
  CHECK(!Counted(*r).passes(1, later));
}

TEST(emit_threading_triangle) {
  // v_mov_b32 v16, 0; s_cmp_eq_u32 s24, s25; s_cbranch_scc0 join; v_mov_b32 v16, 1;
  // join: v_cmp_eq_u32 vcc, 1, v16; s_cbranch_vccnz over; v_mov_b32 v17, 0; over: s_endpgm.
  const auto p = ir::build(bytes({vop1(1, 16, 128), sopc(6, 24, 25), branch(4, 1), vop1(1, 16, 129),
                                  vopc(0xc2, 129, 16), branch(7, 1), vop1(1, 17, 128), kEnd}),
                           false, 32);
  REQUIRE(p.has_value());
  REQUIRE(p->blocks.size() == 5);
  const auto lanes = st::structure(*p);
  REQUIRE(lanes.has_value());
  const auto edges = constant_edges(*p, *lanes);
  REQUIRE(edges.has_value());
  // From the fork the flag is 0: the join's branch is not taken.
  CHECK(*edges == (std::vector<Edge>{{0, 2, 3}}));
  const auto threaded = ir::thread_edges(*p, *edges);
  REQUIRE(threaded.has_value());
  CHECK(threaded->blocks.size() == 6);
  // A per-lane form that is not this program's.
  st::Structured other = *lanes;
  other.guards.clear();
  CHECK(!constant_edges(*p, other).has_value());
}
