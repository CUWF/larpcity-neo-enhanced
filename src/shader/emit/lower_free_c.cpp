// The free items of emit/lower.rs, third part: whether each host wave may be
// a wave of its own (`wave_local`), where the halves of a console wave meet
// around LDS accesses, and what reads lanes or lane masks.
#include <algorithm>
#include <variant>

#include "lower_impl.h"

namespace larp::shader::emit::lower {

using gfx10::Operand;
using ir::Inst;
using ir::Program;
using ir::Reg;
using ir::Value;
using structure::Atom;
using structure::Bool;
using structure::LaneExit;
using structure::Structured;
namespace fields = gfx10::fields;

namespace {

bool is_mask(const Structured& st, Value v) { return st.masks.contains(v) || st.highs.contains(v); }

// The successors of a block by its lane exit: none for an end or an indirect exit.
std::vector<usize> lane_succ(const Structured& st, usize b) {
  const LaneExit& e = st.exits[b];
  switch (e.kind) {
    case LaneExit::Jump: return {e.taken};
    case LaneExit::Branch: return {e.taken, e.not_taken};
    case LaneExit::End:
    case LaneExit::Indirect: return {};
  }
  return {};
}

bool one_of(std::string_view name, std::initializer_list<std::string_view> names) {
  return std::find(names.begin(), names.end(), name) != names.end();
}

// What a register value holds, for `wave_local`.
struct Wave {
  enum Kind : u8 {
    // Nothing that depends on how the threads are divided into waves.
    Plain,
    // The number of the wave's first lane in a mask (`s_ff1`).
    First,
    // A reduction over the wave's lanes: a count, a sum, a minimum...
    Total,
    // A count or sum over the lanes below this one.
    Prefix,
    // Derived from what a first-lane atomic returned: the slots the wave reserved.
    Base,
    // A mix the idiom does not make.
    Mixed,
  };
  Kind kind = Plain;
  wave::Op op = wave::Op::AddU;  // Total only
  static constexpr Wave total(wave::Op op) noexcept { return {Total, op}; }
  friend constexpr bool operator==(const Wave&, const Wave&) = default;
};

using Kinds = std::map<Value, Wave>;

Wave kind_of(const Kinds& kind, std::optional<Value> v) {
  if (!v) return {Wave::Plain};
  const auto it = kind.find(*v);
  return it == kind.end() ? Wave{Wave::Plain} : it->second;
}
void put(Kinds& kind, Value v, Wave k) {
  if (k.kind == Wave::Plain) {
    kind.erase(v);
  } else {
    kind.insert_or_assign(v, k);
  }
}

}  // namespace

// Whether a console wave64 program may run with each host wave as a wave of its own
// (`with_local_waves`): its wave-wide values are used only as the allocation idiom uses
// them, which does not care how the threads are divided into waves. A first-lane number only
// picks the first lane; a count or sum only goes into that lane's atomic on a shared counter;
// a prefix only goes onto the base that atomic returned; the first lane does nothing else.
// Anything else done with them takes one wave to be the whole thread group (a tile's result,
// say) and is refused, with the offset and what was found.
// Lane masks read as numbers by other instructions and lane reads outside whole-wave sections
// are stopped by the lowering itself.
// shortcut: `v_readfirstlane` of a value that differs between lanes is taken as it is (this
// host wave's first lane), and a guarded write of a plain value over a wave-dependent one is
// the only mix of old and new lanes that is looked at.
std::optional<std::pair<usize, std::string_view>> wave_local(const Program& p, const Structured& st) {
  using wave::Op;
  using wave::Shape;
  static constexpr Why kFirst = "a wave's first-lane number used as data";
  static constexpr Why kTotal = "a count or sum over the wave used as data";
  static constexpr Why kPrefix = "a count or sum over the lanes below used without a reserved base";
  static constexpr Why kMixed = "a value that depends on the wave on some paths only";
  static constexpr Why kEffect = "a write by the wave's first lane other than its reservation";
  // by hash (`by_hash`'s own barriers): the reservation may be on a counter in LDS
  const bool lds_counter = by_hash::current_lowering().own_barriers.has_value();
  const auto wild = [](Wave k) { return !(k.kind == Wave::Plain || k.kind == Wave::Base); };
  const auto why = [](Wave k) -> Why {
    switch (k.kind) {
      case Wave::First: return kFirst;
      case Wave::Total: return kTotal;
      case Wave::Prefix: return kPrefix;
      default: return kMixed;
    }
  };
  // a mask (by its low dword) under which only a wave's first lane runs
  const auto first_mask = [&](const std::set<Value>& firsts, std::optional<Value> m) {
    if (!m) return false;
    const auto b = st.masks.find(*m);
    if (b == st.masks.end()) return false;
    for (const Atom& a : st.bools.support(b->second)) {
      if (a.kind == Atom::Lane && firsts.contains(a.value)) return true;
    }
    return false;
  };
  // One instruction outside a section: the kind of what it writes, and whether it is a
  // first lane's reservation.
  const auto step = [&](const Inst& inst, const Kinds& kind,
                        std::set<Value>& firsts) -> std::expected<std::pair<Wave, bool>, Why> {
    const std::string_view name = inst.name();
    const auto val = [&](const Operand& op) -> std::optional<Value> {
      if (op.kind == Operand::Vector) return inst.read(Reg::v(op.code));
      if (op.kind == Operand::Scalar && op.code != gfx10::kNull) return inst.read(Reg::s(op.code));
      return std::nullopt;
    };
    std::vector<Operand> ops;
    if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields)) {
      ops = v->src;
    } else if (const auto* sop = std::get_if<fields::Sop>(&inst.fields)) {
      ops = sop->src;
      if ((name == "s_addk_i32" || name == "s_mulk_i32") && sop->dst) ops.push_back(*sop->dst);
    } else if (const auto* buffer = std::get_if<fields::Buffer>(&inst.fields);
               buffer != nullptr && (name.contains("_atomic_") || name.contains("_store_"))) {
      if (buffer->data) ops.push_back(*buffer->data);
    } else if (const auto* ds = std::get_if<fields::Ds>(&inst.fields);
               ds != nullptr && name == "ds_add_rtn_u32" && lds_counter) {
      ops = ds->data;
    }
    std::vector<Wave> kinds;
    kinds.reserve(ops.size());
    for (const Operand& o : ops) kinds.push_back(kind_of(kind, val(o)));
    // Everything else it reads (addresses, descriptors, SCC, the high dwords of wide
    // operands) must not depend on the wave. Not EXEC, and not the old value of a VGPR it
    // writes, which only the lanes outside EXEC keep.
    std::vector<Value> named;
    for (const Operand& o : ops) {
      if (const auto v = val(o)) named.push_back(*v);
    }
    for (const auto& [r, v] : inst.reads) {
      bool kept = false;
      if (r.is_v()) {
        for (const auto& w : inst.writes) kept = kept || w.first == r;
      }
      if ((r.is_s() && (r.n() == ir::kExec || r.n() == ir::kExec + 1)) || kept ||
          std::find(named.begin(), named.end(), v) != named.end()) {
        continue;
      }
      const Wave k = kind_of(kind, v);
      if (wild(k)) return std::unexpected(why(k));
    }
    Wave w{Wave::Mixed};
    bool any_wild = false;
    for (Wave k : kinds) {
      if (wild(k)) {
        w = k;
        any_wild = true;
        break;
      }
    }
    const auto sum = [](Wave k) { return k == Wave::total(Op::AddU); };
    const auto is_mask_op = [&](const Operand& o) {
      const auto v = val(o);
      return v && is_mask(st, *v);
    };
    const auto is = [](Wave k, Wave::Kind kind) { return k.kind == kind; };
    const usize nk = kinds.size();
    const bool first_is_mask = !ops.empty() && is_mask_op(ops[0]);
    bool reserved = false;
    Wave out;
    if ((name == "s_ff1_i32_b64" || name == "s_ff1_i32_b32") && first_is_mask) {
      out = {Wave::First};
    } else if ((name == "s_bcnt1_i32_b64" || name == "s_bcnt1_i32_b32") && first_is_mask) {
      out = Wave::total(Op::AddU);
    } else if ((name == "v_mbcnt_lo_u32_b32" || name == "v_mbcnt_hi_u32_b32") && nk == 2) {
      // bits of a mask below the lane; with -1 for the mask, the lane's number
      const bool scalar = ops[0].kind == Operand::Scalar;
      const Wave b = kinds[1];
      if (is(b, Wave::Prefix) || (scalar && (is(b, Wave::Plain) || is(b, Wave::Base)))) {
        out = {Wave::Prefix};
      } else if (!scalar && (is(b, Wave::Plain) || is(b, Wave::Base))) {
        out = {Wave::Plain};
      } else {
        return std::unexpected(why(b));
      }
    } else if (!any_wild) {
      // nothing wave-dependent goes in; what derives from a reserved base stays marked
      const bool derives =
          std::holds_alternative<gfx10::Valu>(inst.fields) || std::holds_alternative<fields::Sop>(inst.fields);
      const bool base = std::find(kinds.begin(), kinds.end(), Wave{Wave::Base}) != kinds.end();
      out = derives && base ? Wave{Wave::Base} : Wave{Wave::Plain};
    } else if ((name == "v_mov_b32" || name == "s_mov_b32") && nk == 1) {
      out = kinds[0];
    } else if (one_of(name, {"v_cmp_eq_i32", "v_cmp_eq_u32", "v_cmpx_eq_i32", "v_cmpx_eq_u32"}) && nk == 2) {
      // the lane whose own number is the first lane's
      const Wave a = kinds[0], b = kinds[1];
      const Operand* lane = nullptr;
      if (is(a, Wave::First) && !wild(b)) {
        lane = &ops[1];
      } else if (is(b, Wave::First) && !wild(a)) {
        lane = &ops[0];
      } else {
        return std::unexpected(why(w));
      }
      if (lane->kind != Operand::Vector) return std::unexpected(kFirst);
      std::optional<Value> mask;
      if (name.starts_with("v_cmpx")) {
        mask = inst.write(Reg::s(ir::kExec));
      } else if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields)) {
        if (v->dst && v->dst->kind == Operand::Scalar) mask = inst.write(Reg::s(v->dst->code));
      }
      if (mask) firsts.insert(*mask);
      out = {Wave::Plain};
    } else if ((name == "v_add_nc_u32" || name == "s_add_i32") && nk == 2) {
      const Wave a = kinds[0], b = kinds[1];
      if ((is(a, Wave::Prefix) && is(b, Wave::Base)) || (is(a, Wave::Base) && is(b, Wave::Prefix))) {
        out = {Wave::Base};
      } else if ((is(a, Wave::Prefix) && (is(b, Wave::Plain) || is(b, Wave::Prefix))) ||
                 (is(a, Wave::Plain) && is(b, Wave::Prefix))) {
        out = {Wave::Prefix};
      } else if (sum(a) && sum(b)) {
        out = a;
      } else {
        return std::unexpected(why(w));
      }
    } else if ((name == "v_sub_nc_u32" || name == "s_sub_i32") && nk == 2) {
      const Wave a = kinds[0], b = kinds[1];
      if (is(a, Wave::Base) && is(b, Wave::Prefix)) {
        out = {Wave::Base};
      } else if (is(a, Wave::Prefix) && is(b, Wave::Plain)) {
        out = {Wave::Prefix};
      } else if (is(a, Wave::Plain) && sum(b) && ops[0].kind == Operand::Const && ops[0].code == 128) {
        out = b;
      } else {
        return std::unexpected(why(w));
      }
    } else if (one_of(name, {"s_mul_i32", "v_mul_lo_u32", "v_mul_u32_u24"}) && nk == 2) {
      const Wave a = kinds[0], b = kinds[1];
      if (is(b, Wave::Plain) && (sum(a) || is(a, Wave::Prefix))) {
        out = a;
      } else if (is(a, Wave::Plain) && (sum(b) || is(b, Wave::Prefix))) {
        out = b;
      } else {
        return std::unexpected(why(w));
      }
    } else if (name == "s_lshl_b32" && nk == 2 && is(kinds[1], Wave::Plain) &&
               (sum(kinds[0]) || is(kinds[0], Wave::Prefix))) {
      out = kinds[0];
    } else if (name == "v_lshlrev_b32" && nk == 2 && is(kinds[0], Wave::Plain) &&
               (sum(kinds[1]) || is(kinds[1], Wave::Prefix))) {
      out = kinds[1];
    } else if (name == "v_lshl_add_u32" && nk == 3 && is(kinds[0], Wave::Prefix) && is(kinds[1], Wave::Plain) &&
               !wild(kinds[2])) {
      out = is(kinds[2], Wave::Base) ? Wave{Wave::Base} : Wave{Wave::Prefix};
    } else if (name == "v_mad_u32_u24" && nk == 3 &&
               ((is(kinds[0], Wave::Prefix) && is(kinds[1], Wave::Plain)) ||
                (is(kinds[0], Wave::Plain) && is(kinds[1], Wave::Prefix))) &&
               !wild(kinds[2])) {
      // The multiply and the add above in one instruction: a prefix times a plain size,
      // onto the reserved base or not. The compiler makes it where every lane takes the
      // same number of slots (the first lane reserves count * size, each lane takes
      // base + prefix * size).
      out = is(kinds[2], Wave::Base) ? Wave{Wave::Base} : Wave{Wave::Prefix};
    } else if (name == "ds_add_rtn_u32" && nk == 1 && kinds[0] == Wave::total(Op::AddU) && lds_counter) {
      // the same on a counter in the group's LDS, which every wave of the group shares
      if (!first_mask(firsts, inst.read(Reg::s(ir::kExec)))) return std::unexpected(kTotal);
      reserved = true;
      out = {Wave::Base};
    } else if (nk == 1 && is(kinds[0], Wave::Total) && name.contains("_atomic_")) {
      // the reservation: the first lane adds its wave's total to a shared counter
      std::string_view want;
      switch (kinds[0].op) {
        case Op::AddU: want = "buffer_atomic_add"; break;
        case Op::MinU: want = "buffer_atomic_umin"; break;
        case Op::MaxU: want = "buffer_atomic_umax"; break;
        case Op::MinI: want = "buffer_atomic_smin"; break;
        case Op::MaxI: want = "buffer_atomic_smax"; break;
        case Op::Or: want = "buffer_atomic_or"; break;
        case Op::And: want = "buffer_atomic_and"; break;
        case Op::Xor: want = "buffer_atomic_xor"; break;
        default: want = ""; break;
      }
      if (name != want || !first_mask(firsts, inst.read(Reg::s(ir::kExec)))) return std::unexpected(kTotal);
      reserved = true;
      out = {Wave::Base};
    } else {
      return std::unexpected(why(w));
    }
    return std::pair{out, reserved};
  };
  std::vector<std::map<usize, wave::Section>> sections;
  sections.reserve(p.blocks.size());
  for (usize b = 0; b < p.blocks.size(); ++b) sections.push_back(wave::sections(p, b));
  const std::vector<usize> order = ir::reverse_postorder(p.blocks);
  using Refusal = std::optional<std::pair<usize, std::string_view>>;
  const auto pass = [&](Kinds& kind, std::set<Value>& firsts, bool check) -> Refusal {
    // Values a guarded write made plain in its own lanes only, with the block and the
    // guard: the lanes outside the guard keep a wave-dependent old value.
    std::map<Value, std::pair<usize, Bool>> own;
    for (usize b : order) {
      const ir::Block& block = p.blocks[b];
      for (const ir::Phi& phi : block.phis) {
        Wave k{Wave::Plain};
        for (usize n = 0; n < phi.args.size(); ++n) {
          const Wave x = kind_of(kind, phi.args[n]);
          const auto low = [](Wave m) { return m.kind == Wave::Base || m.kind == Wave::Prefix; };
          if (n == 0) {
            k = x;
          } else if (k == x) {
            // (the same)
          } else if (k.kind == Wave::Plain && low(x)) {
            k = x;
          } else if (low(k) && x.kind == Wave::Plain) {
            // (stays)
          } else {
            k = {Wave::Mixed};
          }
        }
        put(kind, phi.value, k);
      }
      for (usize i = 0; i < block.insts.size(); ++i) {
        const Inst& inst = block.insts[i];
        // inside a whole-wave section: what the simulation found each value to be
        // (sections of one block do not overlap: at most one holds `i`)
        const wave::Section* sec = nullptr;
        for (const auto& [s, section] : sections[b]) {
          if (i > s && i < section.end) {
            sec = &section;
            break;
          }
        }
        if (sec != nullptr) {
          for (const auto& [r, w] : inst.writes) {
            Wave k{Wave::Mixed};
            const auto found = sec->shapes.find(w);
            if (found != sec->shapes.end()) {
              const Shape& shape = found->second;
              switch (shape.kind) {
                case Shape::K:
                  k = {Wave::Plain};
                  break;
                case Shape::Value:
                case Shape::Masked:
                  k = kind_of(kind, shape.src);
                  break;
                case Shape::Active: {
                  const Wave of = kind_of(kind, shape.src);
                  if (of.kind == Wave::Plain || of.kind == Wave::Base) {
                    k = Wave::total(shape.op);
                  } else if (of == Wave::total(shape.op) && first_mask(firsts, shape.mask)) {
                    // the first lane's own sum of a total is that total
                    k = Wave::total(shape.op);
                  }
                  break;
                }
                case Shape::Prefix:
                  if (shape.op == Op::AddU) {
                    const Wave of = kind_of(kind, shape.src);
                    if (of.kind == Wave::Plain || of.kind == Wave::Base) {
                      k = {Wave::Prefix};
                    } else if (of == Wave::total(Op::AddU) && first_mask(firsts, shape.mask)) {
                      k = {Wave::Prefix};
                    }
                  }
                  break;
                default:
                  break;
              }
            }
            put(kind, w, k);
          }
          continue;
        }
        const std::string_view name = inst.name();
        if (name.starts_with("s_cbranch")) continue;  // with the block's exit, below
        // An instruction under the same guard in the same block reads such a value only
        // in the lanes that hold the plain one (a guard is a function of register
        // values, which one run of a block does not change): plain to it.
        const std::optional<Bool> guard = st.guards[b][i];
        std::vector<Value> held;
        if (guard) {
          for (const auto& r : inst.reads) {
            const Value v = r.second;
            const auto o = own.find(v);
            const auto k = kind.find(v);
            if (o != own.end() && o->second == std::pair{b, *guard} && k != kind.end() &&
                k->second == Wave{Wave::Mixed}) {
              held.push_back(v);
            }
          }
        }
        for (Value v : held) kind.erase(v);
        const auto stepped = step(inst, kind, firsts);
        for (Value v : held) kind.insert_or_assign(v, Wave{Wave::Mixed});
        Wave k{Wave::Mixed};
        bool reserved = false;
        if (stepped) {
          k = stepped->first;
          reserved = stepped->second;
        } else if (check) {
          return std::pair{inst.machine.offset, stepped.error()};
        }
        // the same test as `Lower::inst`'s `effect`
        const bool effect =
            std::holds_alternative<fields::Exp>(inst.fields) ||
            (std::holds_alternative<fields::Flat>(inst.fields) && !name.starts_with("global_load_")) ||
            name.contains("store") || name.contains("atomic") ||
            (std::holds_alternative<fields::Ds>(inst.fields) &&
             !(name.starts_with("ds_read") || name.starts_with("ds_swizzle") || name.contains("permute")));
        if (check && effect && !reserved && first_mask(firsts, inst.read(Reg::s(ir::kExec)))) {
          return std::pair{inst.machine.offset, kEffect};
        }
        for (const auto& [r, w] : inst.writes) {
          Wave kw = k;
          // "some lane is counted" keeps the count's kind; any other SCC is one bit of data
          if (r.is_scc() && !name.starts_with("s_bcnt1")) kw = wild(k) ? Wave{Wave::Mixed} : Wave{Wave::Plain};
          // A guarded write leaves the old value in the lanes outside EXEC: mixed,
          // but plain to what reads it under the same guard (`own`). The compiler
          // reuses a register that held a prefix for the record the lanes store
          // (v4, the count below, becomes a copy of the record under the guard of the
          // store that follows).
          if (guard && r.is_v() && kw == Wave{Wave::Plain}) {
            const std::optional<Value> old = inst.read(r);
            const Wave was = kind_of(kind, old);
            if (was.kind == Wave::First || was.kind == Wave::Total || was.kind == Wave::Prefix ||
                (was.kind == Wave::Mixed && old && own.contains(*old))) {
              kw = {Wave::Mixed};
              own.insert_or_assign(w, std::pair{b, *guard});
            }
          }
          put(kind, w, kw);
        }
      }
      // a branch on "some lane is counted": fine where the structure made it the lane's
      // own bit (the mask is EXEC under a scalar condition)
      if (check && !block.insts.empty()) {
        const Inst& last = block.insts.back();
        if (last.name().starts_with("s_cbranch_scc")) {
          const auto scc = last.read(Reg::scc());
          if (scc && wild(kind_of(kind, scc))) {
            bool own_bit = false;
            const LaneExit& e = st.exits[b];
            if (e.kind == LaneExit::Branch) {
              own_bit = true;
              for (const Atom& a : st.bools.support(e.when)) {
                if (a.kind == Atom::Uniform && a.value == *scc) own_bit = false;
              }
            }
            if (!own_bit) return std::pair{last.machine.offset, kTotal};
          }
        }
      }
    }
    return std::nullopt;
  };
  Kinds kind;
  std::set<Value> firsts;
  // to a fixpoint (values carried around loops), then once more to say what is wrong
  bool settled = false;
  for (int round = 0; round < 16; ++round) {
    const Kinds before = kind;
    const usize first_count = firsts.size();
    if (const Refusal r = pass(kind, firsts, false)) return r;
    if (before == kind && first_count == firsts.size()) {
      settled = true;
      break;
    }
  }
  if (!settled) return std::pair{usize{0}, kMixed};
  return pass(kind, firsts, true);
}

// LDS accesses of a console wave run as two host waves, where some sit in blocks that only
// some lanes run (`all` is `all_lane_blocks`): per IR block, whether the host waves meet (a
// group barrier) at its start and before its exit. None if barriers cannot keep the
// console's order.
//
// The console runs the wave's lanes in step, so an LDS write is seen by every later read. Two
// host waves keep that order if they meet between any two accesses of which one writes. A
// barrier must be run by every thread, so it cannot stand in a lane branch's region; but
// every way into and out of such a region passes a block all lanes run, and the waves meet
// there: before the exit of an all-lane block into a region with LDS accesses, and at the
// start of an all-lane block entered from one. Accesses in all-lane blocks get their own
// barrier as before. What that cannot order is a write and a read inside one region (blocks
// joined without an all-lane block between them): refused.
// shortcut: two writes in one region are taken not to hit the same dword from both halves.
//
// `lane`: the lanes' numbers in a thread group that is one console wave (`half_lane`). A
// region that only lanes of one half of the console wave enter (lanes 0..31, or 32..63: one
// host wave) may then read and write: that host wave runs its lanes in step, as the console
// runs the wave, and the other half is not there. Only for a region of one block that an
// all-lane block's branch skips to the block the region ends in (`if (lane < 16) { ... }`):
// the lanes in it run the same instructions in the same order, and the other half goes
// straight from the meeting before the region to the meeting after it.
std::optional<std::vector<Meetings>> lds_meetings(const Program& p, const Structured& st,
                                                  const std::vector<bool>& all, std::optional<Value> lane) {
  const usize n = st.exits.size();
  // regions: blocks not every lane runs, joined by the edges between them
  std::vector<usize> region(n);
  for (usize b = 0; b < n; ++b) region[b] = b;
  const auto find = [&](usize b) {
    while (region[b] != b) {
      region[b] = region[region[b]];
      b = region[b];
    }
    return b;
  };
  for (usize b = 0; b < n; ++b) {
    for (usize t : lane_succ(st, b)) {
      if (!all[b] && !all[t]) {
        const usize x = find(b);
        const usize y = find(t);
        region[x] = y;
      }
    }
  }
  // per region: LDS reads, LDS writes
  std::vector<bool> reads(n, false);
  std::vector<bool> writes(n, false);
  for (usize b = 0; b < p.blocks.size() && b < n; ++b) {
    if (all[b]) continue;
    const usize r = find(b);
    for (const Inst& i : p.blocks[b].insts) {
      const std::string_view name = i.name();
      if (!std::holds_alternative<fields::Ds>(i.fields) || name.starts_with("ds_swizzle") ||
          name.contains("permute")) {
        continue;
      }
      if (name.starts_with("ds_read")) {
        reads[r] = true;
      } else {
        writes[r] = true;
      }
    }
  }
  std::optional<std::pair<std::vector<Atom>, std::vector<Atom>>> halves;
  if (lane) halves = half_atoms(p, *lane);
  HoldsMemo memo;
  for (usize r = 0; r < n; ++r) {
    if (!(reads[r] && writes[r])) continue;
    // the region's one block, between a branch of an all-lane block and that branch's
    // other way
    std::vector<usize> blocks;
    for (usize b = 0; b < n; ++b) {
      if (!all[b] && find(b) == r) blocks.push_back(b);
    }
    bool one_half = false;
    if (blocks.size() == 1 && halves) {
      const usize b = blocks[0];
      bool skipped = false;
      const std::vector<usize>& preds = p.blocks[b].preds;
      if (preds.size() == 1 && st.exits[b].kind == LaneExit::Jump) {
        const usize d = preds[0];
        const usize j = st.exits[b].taken;
        const std::vector<usize> ds = lane_succ(st, d);
        skipped = all[d] && all[j] && std::find(ds.begin(), ds.end(), j) != ds.end();
      }
      const auto only = [&](const std::vector<Atom>& atoms) {
        for (const Atom& a : atoms) {
          if (holds_only_with(st, st.reach[b], a, memo)) return true;
        }
        return false;
      };
      one_half = skipped && (only(halves->first) || only(halves->second));
    }
    if (!one_half) return std::nullopt;
  }
  std::vector<Meetings> meet(n);
  for (usize b = 0; b < n; ++b) {
    for (usize t : lane_succ(st, b)) {
      if (all[b] && !all[t]) {
        const usize r = find(t);
        meet[b].exit = meet[b].exit || reads[r] || writes[r];
        meet[b].exit_writes = meet[b].exit_writes || writes[r];
      } else if (!all[b] && all[t]) {
        const usize r = find(b);
        meet[t].start = meet[t].start || reads[r] || writes[r];
      }
    }
  }
  return meet;
}

// What an instruction is to the order of LDS accesses (`lds_left_out`).
LdsUse lds_use(const Inst& inst) {
  const std::string_view name = inst.name();
  if (std::holds_alternative<fields::Ds>(inst.fields)) {
    if (name.starts_with("ds_swizzle") || name.contains("permute")) return LdsUse::None;
    // (as `lds_meetings` and `Lower::inst` tell them)
    if (name.starts_with("ds_read")) return LdsUse::Read;
    return LdsUse::Write;
  }
  // (a load into LDS, which the lowering refuses: taken to write all the same)
  if (const auto* buffer = std::get_if<fields::Buffer>(&inst.fields); buffer != nullptr && buffer->lds) {
    return LdsUse::Write;
  }
  if (const auto* flat = std::get_if<fields::Flat>(&inst.fields); flat != nullptr && flat->lds) return LdsUse::Write;
  if (std::holds_alternative<fields::Sopp>(inst.fields) && name == "s_barrier") return LdsUse::Barrier;
  return LdsUse::None;
}

// The LDS meetings of a split program left out:
// a meeting not before a write, where no LDS write lies after the last meeting kept on any way
// from the program's entry. The two host waves met there, or since the entry neither wrote; no
// write lies between that meeting and the next one kept either (a write's own meeting, and the
// one before a region that writes, always stay), so leaving it out joins two stretches between
// meetings that hold only reads, which need no order between the halves.
//
// `all`: the blocks every lane runs, where each LDS access gets its meeting (with `meet` null,
// every block, which then holds all the accesses). `meet`: `lds_meetings`. The program's
// `s_barrier` in such a block counts as a meeting kept; the barriers the lowering adds for its
// own dwords (`group_sync`) do not count.
LdsLeft lds_left_out(const Program& p, const Structured& st, const std::vector<bool>& all,
                     const std::vector<Meetings>* meet) {
  const usize n = std::min({p.blocks.size(), st.exits.size(), all.size()});
  const auto meet_at = [&](usize b) {
    return meet != nullptr && b < meet->size() ? (*meet)[b] : Meetings{};
  };
  // each access in such a block gets its own meeting (`Lower::inst`, `lds_barrier`)
  const auto own = [&](usize b) { return meet == nullptr || all[b]; };
  // the instructions of a whole-wave section past its first, which `Lower::inst` does not
  // lower (no meeting is made for them)
  std::vector<std::set<usize>> inside(n);
  for (usize b = 0; b < n; ++b) {
    for (const auto& [start, sec] : wave::sections(p, b)) {
      for (usize i = start + 1; i < sec.end; ++i) inside[b].insert(i);
    }
  }
  // Through block `b` entered with `dirty` (a write may lie after the last meeting kept): the
  // state at its exit; with `left`, the meetings left out on the way are noted.
  const auto walk = [&](usize b, bool dirty, LdsLeft* left) {
    const Meetings m = meet_at(b);
    if (m.start) {
      if (!dirty && left != nullptr) left->start[b] = true;
      dirty = false;
    }
    const std::vector<Inst>& insts = p.blocks[b].insts;
    for (usize i = 0; i < insts.size(); ++i) {
      const bool lowered = !inside[b].contains(i);
      switch (lds_use(insts[i])) {
        case LdsUse::Write:
          dirty = true;
          break;
        case LdsUse::Read:
          if (lowered && own(b)) {
            if (!dirty && left != nullptr) left->reads.insert({b, i});
            dirty = false;
          }
          break;
        case LdsUse::Barrier:
          if (lowered && all[b]) dirty = false;
          break;
        case LdsUse::None:
          break;
      }
    }
    if (m.exit) {
      if (!dirty && !m.exit_writes && left != nullptr) left->exit[b] = true;
      dirty = false;
    }
    return dirty;
  };
  // to the fixpoint: a block's entry is dirty if the exit of a block before it is
  std::vector<bool> dirty_in(n, false);
  for (;;) {
    bool changed = false;
    for (usize b = 0; b < n; ++b) {
      if (!walk(b, dirty_in[b], nullptr)) continue;
      for (usize t : lane_succ(st, b)) {
        if (t < n && !dirty_in[t]) {
          dirty_in[t] = true;
          changed = true;
        }
      }
    }
    if (!changed) break;
  }
  LdsLeft left;
  left.start.assign(n, false);
  left.exit.assign(n, false);
  for (usize b = 0; b < n; ++b) (void)walk(b, dirty_in[b], &left);
  return left;
}

// The value of the lanes' numbers (0..63) in a console wave64 compute program whose thread
// group is one console wave in a row (64 x 1 x 1: the thread id's x on entry, `v0`), where
// `by_hash` asks for it (its half-wave LDS list).
std::optional<Value> half_lane(const Program& p, const NativeProgram& native) {
  const auto* cs = std::get_if<ComputeIo>(&native.io);
  if (cs == nullptr) return std::nullopt;
  if (!by_hash::current_lowering().halves || !native.wave64 || cs->threads != std::array<u32, 3>{64, 1, 1}) {
    return std::nullopt;
  }
  for (const auto& [r, v] : p.inputs) {
    if (r == Reg::v(0)) return v;
  }
  return std::nullopt;
}

// The compares of the lane number `lane` (0..63) with a constant that only lanes of the lower
// half of the console wave pass (0..31), and those only lanes of the upper half pass, as the
// atoms of their results.
std::pair<std::vector<Atom>, std::vector<Atom>> half_atoms(const Program& p, Value lane) {
  std::vector<Atom> lower, upper;
  for (const ir::Block& block : p.blocks) {
    for (const Inst& inst : block.insts) {
      const auto* v = std::get_if<gfx10::Valu>(&inst.fields);
      if (v == nullptr) continue;
      const std::string_view name = inst.name();
      std::string_view rest;
      if (name.starts_with("v_cmpx_")) {
        rest = name.substr(7);
      } else if (name.starts_with("v_cmp_")) {
        rest = name.substr(6);
      } else {
        continue;
      }
      std::string_view test;
      if (rest.ends_with("_u32") || rest.ends_with("_i32")) {
        test = rest.substr(0, rest.size() - 4);
      } else {
        continue;
      }
      if (v->dpp || v->sdwa) continue;
      const auto k = [](const Operand& o) -> std::optional<u32> {
        if (o.kind == Operand::Const) {
          const auto x = resource::inline_constant(o.code);
          return x && *x < 64 ? x : std::nullopt;
        }
        if (o.kind == Operand::Literal && o.literal < 64) return o.literal;
        return std::nullopt;
      };
      const auto is_lane = [&](const Operand& o) {
        return o.kind == Operand::Vector && inst.read(Reg::v(o.code)) == std::optional<Value>(lane);
      };
      // (the lane's number on the left of the test)
      if (v->src.size() != 2) continue;
      const Operand& a = v->src[0];
      const Operand& b = v->src[1];
      u32 c = 0;
      if (is_lane(b)) {
        const auto ka = k(a);
        if (!ka) continue;
        c = *ka;
        if (test == "gt") {
          test = "lt";
        } else if (test == "lt") {
          test = "gt";
        } else if (test == "ge") {
          test = "le";
        } else if (test == "le") {
          test = "ge";
        } else if (test == "eq") {
          test = "eq";
        } else {
          continue;
        }
      } else if (is_lane(a)) {
        const auto kb = k(b);
        if (!kb) continue;
        c = *kb;
      } else {
        continue;
      }
      bool low = false;
      if (test == "lt" && c <= 32) {
        low = true;
      } else if (test == "le" && c <= 31) {
        low = true;
      } else if (test == "eq") {
        low = c <= 31;
      } else if (test == "gt" && c >= 31) {
        low = false;
      } else if (test == "ge" && c >= 32) {
        low = false;
      } else {
        continue;
      }
      for (const auto& [r, w] : inst.writes) {
        if (r.is_s()) (low ? lower : upper).push_back(Atom::lane(w));
      }
    }
  }
  return {std::move(lower), std::move(upper)};
}

// Whether `b` holds only in lanes where `a` does.
bool holds_only_with(const Structured& st, Bool b, Atom a, HoldsMemo& memo) {
  if (b == structure::kFalse) return true;
  const HoldsMemo::key_type key{b.id, static_cast<u8>(a.kind), a.value.id, a.high.id, a.constant};
  if (const auto it = memo.find(key); it != memo.end()) return it->second;
  bool r = false;
  if (const auto node = st.bools.node(b)) {
    const auto& [x, lo, hi] = *node;
    if (x == a) {
      r = lo == structure::kFalse;
    } else {
      r = holds_only_with(st, lo, a, memo) && holds_only_with(st, hi, a, memo);
    }
  }
  memo.insert_or_assign(key, r);
  return r;
}

// Masks held as numbers or constant lane sets in guards or lane branches: the lane tests its
// own bit by its console lane.
bool lane_constant_masks(const Structured& st) {
  std::vector<Bool> work;
  for (const auto& block : st.guards) {
    for (const std::optional<Bool>& g : block) {
      if (g) work.push_back(*g);
    }
  }
  for (const LaneExit& e : st.exits) {
    if (e.kind == LaneExit::Branch) work.push_back(e.when);
  }
  // Through lane-mask joins too: an edge that brings a number or a constant lane set needs
  // the lane's own bit of it.
  // shortcut: masks only selects read (`v_cndmask_b32`, carries in) are not followed; such
  // a program still stops with "a constant lane mask" or "an opaque lane mask".
  std::set<Bool> seen;
  std::set<Value> joins;
  while (!work.empty()) {
    const Bool g = work.back();
    work.pop_back();
    if (!seen.insert(g).second) continue;
    for (const Atom& a : st.bools.support(g)) {
      if (a.kind == Atom::Opaque || a.kind == Atom::Constant) return true;
      if (a.kind == Atom::Phi && joins.insert(a.value).second) {
        if (const auto edges = st.phi_masks.find(a.value); edges != st.phi_masks.end()) {
          work.insert(work.end(), edges->second.begin(), edges->second.end());
        }
      }
    }
  }
  return false;
}

// Whether an instruction of this name samples with implicit derivatives, which the console
// takes from the lanes of a quad (in a compute program: `Lower::quad_lanes`).
bool implicit_derivatives(std::string_view name) {
  return one_of(name, {"image_sample", "image_sample_o", "image_sample_cl", "image_sample_b", "image_sample_b_cl"});
}

// Whether a `ds_swizzle_b32` of this offset reads within each quad: its 2-bit selectors, or
// and/or/xor masks that keep a lane's quad bits (2..4) and change only the two below.
bool quad_swizzle(u32 offset) {
  return (offset & 0x8000) != 0 || ((offset & 0x1C) == 0x1C && (offset & 0x380) == 0 && (offset >> 10 & 0x1F) < 4);
}

// The instructions of `p` (a program of `stage`) that read other lanes as the console's
// lanes, by kind: a pixel program's reads within its quads (`ds_swizzle` and DPP quad
// permutations: `Lower::quad_read`); a compute program's samples with implicit derivatives
// (`Lower::quad_lanes`); its `ds_bpermute_b32` in a wave of 64 (each half on its own).
std::array<usize, 3> lane_reads(const Program& p, HwStage stage, bool wave64) {
  std::array<usize, 3> n{};
  for (const ir::Block& block : p.blocks) {
    for (const Inst& inst : block.insts) {
      const std::string_view name = inst.name();
      if (stage == HwStage::Ps) {
        if (const auto* ds = std::get_if<fields::Ds>(&inst.fields); ds != nullptr && name == "ds_swizzle_b32") {
          n[0] += quad_swizzle(u32{ds->offset0} | u32{ds->offset1} << 8) ? 1 : 0;
        } else if (const auto* v = std::get_if<gfx10::Valu>(&inst.fields)) {
          n[0] += v->dpp && v->dpp->kind == gfx10::Dpp::Row && v->dpp->ctrl <= 0xFF ? 1 : 0;
        }
      } else if (stage == HwStage::Cs) {
        if (implicit_derivatives(name)) {
          n[1] += 1;
        } else if (wave64 && name == "ds_bpermute_b32") {
          n[2] += 1;
        }
      }
    }
  }
  return n;
}

// Instructions that read a lane mask (not EXEC implicitly, not a lane's
// bit) as a number.
bool reads_mask_as_data(const Structured& st, const Inst& i) {
  const std::vector<Operand>* ops = nullptr;
  if (const auto* sop = std::get_if<fields::Sop>(&i.fields)) {
    // A mask operation (its result a mask) is no data use.
    for (const auto& [r, w] : i.writes) {
      if (r.is_s() && is_mask(st, w)) return false;
    }
    ops = &sop->src;
  } else if (const auto* v = std::get_if<gfx10::Valu>(&i.fields);
             v != nullptr && i.name() != "v_cndmask_b32" && !i.name().contains("_co_ci_")) {
    ops = &v->src;
  } else {
    return false;
  }
  for (const Operand& op : *ops) {
    if (op.kind == Operand::Scalar && op.code != gfx10::kNull) {
      const auto v = i.read(Reg::s(op.code));
      if (v && is_mask(st, *v)) return true;
    }
  }
  return false;
}

}  // namespace larp::shader::emit::lower
