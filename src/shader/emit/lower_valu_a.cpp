// lower.rs `impl Lower`, the VALU instructions (1 of 4): `valu` and `dpp`
// (lower.rs 10072 to 10275 at release 06c7b857).
#include <algorithm>

#include "lower_impl.h"

namespace larp::shader::emit::lower {

namespace {

using gfx10::Operand;
using ir::Reg;

// `let Fields::Valu(v) = &inst.fields else { unreachable!() }`
const gfx10::Valu& valu_fields(const ir::Inst& inst) {
  const gfx10::Valu* v = std::get_if<gfx10::Valu>(&inst.fields);
  if (v == nullptr) panic("unreachable: not a VALU instruction");
  return *v;
}

}  // namespace

void Lower::valu(const ir::Inst& inst, usize b, usize i) {
  const gfx10::Valu& v = valu_fields(inst);
  const std::string_view name = inst.name();
  const auto& compares = x_.res.waterfall.compares;
  if (std::find(compares.begin(), compares.end(), resource::Site{b, i}) != compares.end()) {
    // The first lane's dwords of a waterfall loop are each lane's
    // own (see `resource::Waterfall`).
    lane(inst, true);
    return;
  }
  // Whether every VGPR operand of the instruction is a value the scalars made.
  const auto operands_free = [&]() {
    for (const Reg r : made::operands(x_.p, inst)) {
      if (!r.is_v()) continue;
      const std::optional<ir::Value> x = inst.read(r);
      if (!(x && free_.contains(*x))) return false;
    }
    return true;
  };
  std::optional<std::string_view> rest;
  if (name.starts_with("v_cmp_")) {
    rest = name.substr(6);
  } else if (name.starts_with("v_cmpx_")) {
    rest = name.substr(7);
  }
  if (rest) {
    // A compare a select among values made of scalars reads (`made`): from
    // what the scalars make of its operands, so that every thread has its answer
    // (the same answer as from the registers in every lane that runs it).
    const bool free = scalars_.compares.contains({b, i}) && operands_free();
    free_on_ = free;
    const auto r = attempt([&] {
      if (v.dpp) fail("a compare with DPP");
      compare(inst, *rest);
    });
    free_on_ = false;
    if (free && r && v.dst && v.dst->kind == Operand::Scalar) {
      if (const std::optional<ir::Value> lo = inst.write(Reg::s(v.dst->code))) free_bits_.insert(*lo);
    }
    if (!r) {
      const Why why = r.error();
      for (const auto& w : inst.writes) lane_fail_.insert_or_assign(w.second, why);
      fail(why);
    }
    return;
  }
  std::optional<V> g = guard(b, i);
  if (v.dpp) {
    const auto [x, enable] = dpp(inst, *v.dpp);
    if (g && enable) {
      g = s_.m.bin(cur_, Bin::And, *g, *enable);
    } else {
      g = g ? g : enable;
    }
    src0_ = x;
  }
  // A value made of scalars alone (`made`): computed from what the scalars
  // made of its operands, so that every thread has it, not only the lanes of EXEC.
  free_on_ = inst.writes.size() == 1 && inst.writes[0].first.is_v() && scalars_.needed.contains(inst.writes[0].second)
                 ? operands_free()
                 : false;
  const auto r = attempt([&] { valu_op(inst, g); });
  free_on_ = false;
  src0_ = std::nullopt;
  if (!r) fail(r.error());
}

// DPP: src0 as read from another lane, and which lanes write their
// result (none: all).
std::pair<V, std::optional<V>> Lower::dpp(const ir::Inst& inst, gfx10::Dpp dpp) {
  const gfx10::Valu& v = valu_fields(inst);
  if (v.src.empty() || v.src[0].kind != Operand::Vector) fail("a DPP operand");
  const u8 reg = v.src[0].code;
  const ir::Value xv = some_or(inst.read(Reg::v(reg)), "a DPP operand");
  const V x = i32_of(xv);
  // Quad permutations and DPP8 stay in groups the pixel layout shares.
  const bool row = dpp.kind == gfx10::Dpp::Row;
  const bool quad = row && dpp.ctrl <= 0xFF;
  const bool mesh_quad = s_.mesh.has_value() && quad;
  if (!mesh_quad) cross_lane(quad);
  // A pixel program's quad permutation goes through quad operations (`quad_read`).
  std::optional<std::array<u32, 4>> pixel_quad;
  if (row && dpp.ctrl <= 0xFF && s_.pixel) {
    std::array<u32, 4> pick{};
    for (u32 p = 0; p < 4; ++p) pick[p] = (u32{dpp.ctrl} >> (2 * p)) & 3;
    pixel_quad = pick;
  }
  if (pixel_quad && row && dpp.row_mask == 0xF && dpp.bank_mask == 0xF) {
    const V r = quad_read(x, *pixel_quad);
    return {r, std::nullopt};
  }
  const usize c = cur_;
  const V lane = lane_index();
  const auto k = [&](u32 n) { return s_.m.i32_const(n); };
  const V sixteen_mask = k(~u32{15});
  const V low = k(15);
  const V row_base = s_.m.bin(c, Bin::And, lane, sixteen_mask);
  const V pos = s_.m.bin(c, Bin::And, lane, low);
  // Source lane, and whether it lies in the row.
  V src{};
  std::optional<V> inside;
  std::optional<std::pair<u8, u8>> masks;
  bool zero = false;
  if (!row) {
    const V seven = k(7);
    const V not7 = k(~u32{7});
    const V three = k(3);
    const V p = s_.m.bin(c, Bin::And, lane, seven);
    const V sh = s_.m.bin(c, Bin::Mul, p, three);
    const V sel = k(dpp.sel);
    V pick = s_.m.bin(c, Bin::LShr, sel, sh);
    pick = s_.m.bin(c, Bin::And, pick, seven);
    const V base = s_.m.bin(c, Bin::And, lane, not7);
    src = s_.m.bin(c, Bin::Or, base, pick);
  } else {
    const u16 ctrl = dpp.ctrl;
    const u32 n = u32{ctrl} & 15;
    if (ctrl <= 0xFF) {
      const V three = k(3);
      const V one = k(1);
      const V not3 = k(~u32{3});
      const V p = s_.m.bin(c, Bin::And, lane, three);
      const V sh = s_.m.bin(c, Bin::Shl, p, one);
      const V perm = k(u32{ctrl});
      V pick = s_.m.bin(c, Bin::LShr, perm, sh);
      pick = s_.m.bin(c, Bin::And, pick, three);
      const V base = s_.m.bin(c, Bin::And, lane, not3);
      src = s_.m.bin(c, Bin::Or, base, pick);
    } else if ((ctrl >= 0x101 && ctrl <= 0x10F) || (ctrl >= 0x111 && ctrl <= 0x11F)) {
      const V nn = k(n);
      const bool left = ctrl < 0x110;
      const Bin op = left ? Bin::Add : Bin::Sub;
      const u8 p = left ? pred::kIult : pred::kIuge;
      const V s = s_.m.bin(c, op, lane, nn);
      // Left: pos + n < 16; right: pos >= n.
      const V bound = left ? k(16 - n) : nn;
      src = s;
      inside = s_.m.cmp(c, p, pos, bound);
    } else if (ctrl >= 0x121 && ctrl <= 0x12F) {
      const V nn = k(n);
      V t = s_.m.bin(c, Bin::Sub, pos, nn);
      t = s_.m.bin(c, Bin::And, t, low);
      src = s_.m.bin(c, Bin::Or, row_base, t);
    } else if (ctrl == 0x140 || ctrl == 0x141) {
      const V m = k(ctrl == 0x140 ? 15 : 7);
      src = s_.m.bin(c, Bin::Xor, lane, m);
    } else if (ctrl >= 0x150 && ctrl <= 0x15F) {
      const V nn = k(n);
      src = s_.m.bin(c, Bin::Or, row_base, nn);
    } else if (ctrl >= 0x160 && ctrl <= 0x16F) {
      const V nn = k(n);
      src = s_.m.bin(c, Bin::Xor, lane, nn);
    } else {
      fail("a DPP lane pattern");
    }
    if (dpp.row_mask != 0xF || dpp.bank_mask != 0xF) masks = std::pair<u8, u8>{dpp.row_mask, dpp.bank_mask};
    zero = dpp.bound_ctrl;
  }
  V r{};
  if (pixel_quad) {
    r = quad_read(x, *pixel_quad);
  } else if (mesh_quad) {
    r = quad_pick(x, src);
  } else {
    r = read_lane(x, src);
  }
  std::optional<V> enable;
  if (inside) {
    if (zero) {
      const V z = k(0);
      r = s_.m.select(c, *inside, r, z);
    } else {
      enable = *inside;
    }
  }
  if (masks) {
    const auto [rows, banks] = *masks;
    // Row (16 lanes) and bank (4 lanes of a row) write masks.
    const V four = k(4);
    const V two = k(2);
    const V three = k(3);
    V ri = s_.m.bin(c, Bin::LShr, lane, four);
    ri = s_.m.bin(c, Bin::And, ri, three);
    V bi = s_.m.bin(c, Bin::LShr, lane, two);
    bi = s_.m.bin(c, Bin::And, bi, three);
    const V rm = k(u32{rows});
    const V bm = k(u32{banks});
    const V rb = s_.m.bin(c, Bin::LShr, rm, ri);
    const V bb = s_.m.bin(c, Bin::LShr, bm, bi);
    V both = s_.m.bin(c, Bin::And, rb, bb);
    const V one = k(1);
    const V z = k(0);
    both = s_.m.bin(c, Bin::And, both, one);
    const V on = s_.m.cmp(c, pred::kNe, both, z);
    if (enable) {
      enable = s_.m.bin(c, Bin::And, *enable, on);
    } else {
      enable = on;
    }
  }
  return {r, enable};
}

}  // namespace larp::shader::emit::lower
