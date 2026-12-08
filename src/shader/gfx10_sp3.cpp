#include "larp/shader/gfx10_sp3.h"

#include <array>
#include <format>
#include <vector>

namespace larp::shader::gfx10 {
namespace {

std::string scalar_name(u8 code) {
  if (code <= 105) return std::format("s{}", code);
  if (code == 106) return "vcc_lo";
  if (code == 107) return "vcc_hi";
  if (code <= 123) return std::format("ttmp{}", code - 108);
  if (code == 124) return "m0";
  if (code == 125) return "null";
  if (code == 126) return "exec_lo";
  return "exec_hi";
}

std::string const_name(u8 code) {
  if (code >= 128 && code <= 192) return std::to_string(static_cast<int>(code) - 128);
  if (code >= 193 && code <= 208) return std::to_string(192 - static_cast<int>(code));
  switch (code) {
    case 240: return "0.5";
    case 241: return "-0.5";
    case 242: return "1.0";
    case 243: return "-1.0";
    case 244: return "2.0";
    case 245: return "-2.0";
    case 246: return "4.0";
    case 247: return "-4.0";
    case 248: return "0.15915494";
    case 235: return "src_shared_base";
    case 236: return "src_shared_limit";
    case 237: return "src_private_base";
    case 238: return "src_private_limit";
    case 239: return "src_pops_exiting_wave_id";
    case 251: return "src_vccz";
    case 252: return "src_execz";
    case 253: return "src_scc";
    case 254: return "src_lds_direct";
    default: return std::format("<src {}>", code);
  }
}

std::string join(const std::vector<std::string>& ops, std::string_view sep = ", ") {
  std::string out;
  for (usize i = 0; i < ops.size(); ++i) {
    if (i) out += sep;
    out += ops[i];
  }
  return out;
}

// Cache flags; images write dlc first.
void flags(std::string& out, const Cache& c, bool dlc_first) {
  if (dlc_first && c.dlc) out += " dlc";
  if (c.glc) out += " glc";
  if (c.slc) out += " slc";
  if (!dlc_first && c.dlc) out += " dlc";
  if (out.starts_with(' ')) out.erase(0, 1);
}

std::string label(const Instruction& inst, u16 imm) {
  const i64 target = static_cast<i64>(inst.offset) + 4 * static_cast<i64>(inst.words.size()) +
                     4 * static_cast<i64>(static_cast<i16>(imm));
  return std::format("label_{:04X}", static_cast<u64>(target));  // Rust prints negatives as two's complement
}

std::string hwreg(u16 imm) {
  const u32 id = imm & 0x3F, offset = imm >> 6 & 0x1F, size = (imm >> 11 & 0x1F) + 1;
  std::string name;
  switch (id) {
    case 1: name = "HW_REG_MODE"; break;
    case 20: name = "HW_REG_SHADER_FLAT_SCRATCH_LO"; break;
    case 21: name = "HW_REG_SHADER_FLAT_SCRATCH_HI"; break;
    case 25: name = "HW_REG_POPS_PACKER"; break;
    default: name = std::to_string(id);
  }
  if (offset == 0 && size == 32) return std::format("hwreg({})", name);
  return std::format("hwreg({}, {}, {})", name, offset, size);
}

std::string waitcnt(u16 imm) {
  const u32 vm = (imm & 0xF) | (static_cast<u32>(imm) >> 14) << 4;
  const u32 exp = imm >> 4 & 7;
  const u32 lgkm = imm >> 8 & 0x3F;
  std::vector<std::string> parts;
  if (vm != 0x3F) parts.push_back(std::format("vmcnt({})", vm));
  if (exp != 7) parts.push_back(std::format("expcnt({})", exp));
  if (lgkm != 0x3F) parts.push_back(std::format("lgkmcnt({})", lgkm));
  if (parts.empty() || parts.size() == 3) return std::format("0x{:04x}", imm);
  return join(parts, " & ");
}

std::string sendmsg(u16 imm) {
  const u32 msg = imm & 0xF, op = imm >> 4 & 7, stream = imm >> 8 & 3;
  std::string msg_name;
  switch (msg) {
    case 2: msg_name = "MSG_GS"; break;
    case 3: msg_name = "MSG_GS_DONE"; break;
    case 7: msg_name = "MSG_ORDERED_PS_DONE"; break;
    case 9: msg_name = "MSG_GS_ALLOC_REQ"; break;
    default: msg_name = std::to_string(msg);
  }
  static constexpr std::string_view kOps[] = {"GS_OP_NOP", "GS_OP_CUT", "GS_OP_EMIT", "GS_OP_EMIT_CUT"};
  const std::string op_name = op < 4 ? std::string(kOps[op]) : std::to_string(op);
  if (msg == 3 && op == 0) return std::format("sendmsg({}, {})", msg_name, op_name);
  return std::format("sendmsg({}, {}, {})", msg_name, op_name, stream);
}

std::string buffer_format(u8 format) {
  static constexpr std::string_view kNames[78] = {
      "INVALID", "8_UNORM", "8_SNORM", "8_USCALED", "8_SSCALED", "8_UINT", "8_SINT", "16_UNORM", "16_SNORM",
      "16_USCALED", "16_SSCALED", "16_UINT", "16_SINT", "16_FLOAT", "8_8_UNORM", "8_8_SNORM", "8_8_USCALED",
      "8_8_SSCALED", "8_8_UINT", "8_8_SINT", "32_UINT", "32_SINT", "32_FLOAT", "16_16_UNORM", "16_16_SNORM",
      "16_16_USCALED", "16_16_SSCALED", "16_16_UINT", "16_16_SINT", "16_16_FLOAT", "10_11_11_UNORM",
      "10_11_11_SNORM", "10_11_11_USCALED", "10_11_11_SSCALED", "10_11_11_UINT", "10_11_11_SINT", "10_11_11_FLOAT",
      "11_11_10_UNORM", "11_11_10_SNORM", "11_11_10_USCALED", "11_11_10_SSCALED", "11_11_10_UINT", "11_11_10_SINT",
      "11_11_10_FLOAT", "10_10_10_2_UNORM", "10_10_10_2_SNORM", "10_10_10_2_USCALED", "10_10_10_2_SSCALED",
      "10_10_10_2_UINT", "10_10_10_2_SINT", "2_10_10_10_UNORM", "2_10_10_10_SNORM", "2_10_10_10_USCALED",
      "2_10_10_10_SSCALED", "2_10_10_10_UINT", "2_10_10_10_SINT", "8_8_8_8_UNORM", "8_8_8_8_SNORM",
      "8_8_8_8_USCALED", "8_8_8_8_SSCALED", "8_8_8_8_UINT", "8_8_8_8_SINT", "32_32_UINT", "32_32_SINT",
      "32_32_FLOAT", "16_16_16_16_UNORM", "16_16_16_16_SNORM", "16_16_16_16_USCALED", "16_16_16_16_SSCALED",
      "16_16_16_16_UINT", "16_16_16_16_SINT", "16_16_16_16_FLOAT", "32_32_32_UINT", "32_32_32_SINT",
      "32_32_32_FLOAT", "32_32_32_32_UINT", "32_32_32_32_SINT", "32_32_32_32_FLOAT",
  };
  if (format < 78) return std::format("BUF_FMT_{}", kNames[format]);
  return std::to_string(format);
}

std::string valu(std::string_view name, const Valu& v, Encoding encoding) {
  const auto bit = [](u8 mask, usize i) { return (mask >> i & 1) != 0; };
  const bool mix = name.starts_with("v_fma_mix");
  const auto src = [&](usize i) {
    std::string s = operand_text(v.src[i]);
    if (v.sdwa && bit(v.sdwa->sext, i)) s = std::format("sext({})", s);
    if (encoding == Encoding::Vop3p) {
      if (mix) {
        if (bit(v.opsel_hi, i)) s = std::format("{}({})", bit(v.opsel, i) ? "sel_hi" : "sel_lo", s);
        if (bit(v.neg_hi, i)) s = std::format("abs({})", s);
        if (bit(v.neg, i)) s = "-" + s;
      } else {
        if (bit(v.neg, i) && bit(v.neg_hi, i)) s = "-" + s;
        const bool lo = bit(v.opsel, i), hi = bit(v.opsel_hi, i);
        if (!lo && !hi) s = std::format("sel_lo({})", s);
        else if (lo && hi) s = std::format("sel_hi({})", s);
        else if (lo && !hi) s = std::format("sel_hi_lo({})", s);
      }
    } else {
      if (bit(v.abs, i)) s = std::format("abs({})", s);
      if (bit(v.neg, i)) s = "-" + s;
      // v_permlane*: the opsel bits are fi and bound_ctrl.
      if (bit(v.opsel, i) && !name.starts_with("v_permlane")) s = std::format("sel_hi({})", s);
    }
    return s;
  };
  std::vector<std::string> ops;
  if (v.dst) ops.push_back(operand_text(*v.dst));
  if (v.carry) ops.push_back(operand_text(*v.carry));
  std::vector<usize> order;
  for (usize i = 0; i < v.src.size(); ++i) order.push_back(i);
  // dst, i/j, attribute, then the p1 result for p2.
  if (name.starts_with("v_interp_") && order.size() > 1) std::swap(order[0], order[1]);
  for (const usize i : order) ops.push_back(src(i));
  std::string out = join(ops);
  const auto suffix = [&](std::string_view s) {
    out += ' ';
    out += s;
  };
  if (!v.src.empty() && v.src[0].kind == Operand::Attr && v.src[0].high) suffix("high");
  static constexpr std::string_view kOmod[] = {"", "mul:2", "mul:4", "div:2"};
  const std::string_view omod = kOmod[v.omod & 3];
  if (name.starts_with("v_permlane")) {
    if (v.opsel & 1) suffix("fi:1");
    if (v.opsel & 2) suffix("bound_ctrl:1");
  }
  if (v.sdwa) {
    if (v.clamp) suffix("clamp");
    if (!omod.empty()) suffix(omod);
    static constexpr std::string_view kSel[] = {"BYTE_0", "BYTE_1", "BYTE_2", "BYTE_3",
                                                "WORD_0", "WORD_1", "DWORD",  "?"};
    if (v.sdwa->dst_sel != 6) suffix(std::format("dst_sel:{}", kSel[v.sdwa->dst_sel & 7]));
    if (v.sdwa->dst_unused != 0) {
      static constexpr std::string_view kUnused[] = {"UNUSED_PAD", "UNUSED_SEXT", "UNUSED_PRESERVE", "?"};
      suffix(std::format("dst_unused:{}", kUnused[v.sdwa->dst_unused & 3]));
    }
    for (usize i = 0; i < 2; ++i)
      if (v.sdwa->src_sel[i] != 6) suffix(std::format("src{}_sel:{}", i, kSel[v.sdwa->src_sel[i] & 7]));
  } else {
    if (!omod.empty()) suffix(omod);
    if (v.clamp) suffix("clamp");
  }
  if (v.dpp && v.dpp->kind == Dpp::Row) {
    const u32 ctrl = v.dpp->ctrl;
    if (ctrl <= 0xFF) suffix(std::format("quad_perm:[{},{},{},{}]", ctrl & 3, ctrl >> 2 & 3, ctrl >> 4 & 3, ctrl >> 6 & 3));
    else if (ctrl >= 0x101 && ctrl <= 0x10F) suffix(std::format("row_shl:{}", ctrl & 0xF));
    else if (ctrl >= 0x111 && ctrl <= 0x11F) suffix(std::format("row_shr:{}", ctrl & 0xF));
    else if (ctrl >= 0x121 && ctrl <= 0x12F) suffix(std::format("row_ror:{}", ctrl & 0xF));
    else if (ctrl == 0x140) suffix("row_mirror");
    else if (ctrl == 0x141) suffix("row_half_mirror");
    else if (ctrl >= 0x150 && ctrl <= 0x15F) suffix(std::format("row_share:{}", ctrl & 0xF));
    else if (ctrl >= 0x160 && ctrl <= 0x16F) suffix(std::format("row_xmask:{}", ctrl & 0xF));
    else suffix(std::format("dpp_ctrl:0x{:x}", ctrl));
    if (v.dpp->row_mask != 0xF) suffix(std::format("row_mask:0x{:x}", v.dpp->row_mask));
    if (v.dpp->bank_mask != 0xF) suffix(std::format("bank_mask:0x{:x}", v.dpp->bank_mask));
    if (v.dpp->bound_ctrl) suffix("bound_ctrl:1");
    if (v.dpp->fi) suffix("fi:1");
  } else if (v.dpp) {
    std::vector<std::string> lanes;
    for (u32 i = 0; i < 8; ++i) lanes.push_back(std::to_string(v.dpp->sel >> (3 * i) & 7));
    suffix(std::format("dpp8:[{}]", join(lanes, ",")));
    if (v.dpp->fi) suffix("fi:1");
  }
  return out;
}

std::string operands(const Instruction& inst, std::string_view name, const Fields& fields) {
  namespace f = gfx10::fields;
  std::string out;
  if (const auto* x = std::get_if<f::Sop>(&fields)) {
    std::vector<std::string> r;
    if (x->dst) r.push_back(operand_text(*x->dst));
    for (const auto& o : x->src) r.push_back(operand_text(o));
    const std::string regs = join(r);
    if (!x->imm) return regs;
    const u16 imm = *x->imm;
    if (name == "s_getreg_b32") return std::format("{}, {}", regs, hwreg(imm));
    if (name == "s_setreg_b32" || name == "s_setreg_imm32_b32") return std::format("{}, {}", hwreg(imm), regs);
    if (name == "s_call_b64") return std::format("{}, {}", regs, label(inst, imm));
    if (regs.empty()) return std::format("0x{:04x}", imm);
    return std::format("{}, 0x{:04x}", regs, imm);
  }
  if (const auto* x = std::get_if<f::Sopp>(&fields)) {
    for (std::string_view n : {"s_endpgm", "s_barrier", "s_code_end", "s_endpgm_saved", "s_endpgm_ordered_ps_done",
                               "s_wakeup", "s_icache_inv", "s_ttracedata"})
      if (name == n) return {};
    if (name == "s_branch" || name.starts_with("s_cbranch_")) return label(inst, x->imm);
    if (name == "s_waitcnt") return waitcnt(x->imm);
    if (name == "s_sendmsg" || name == "s_sendmsghalt") return sendmsg(x->imm);
    return std::format("0x{:04x}", x->imm);
  }
  if (const auto* x = std::get_if<f::Smem>(&fields)) {
    if (x->data) {
      const bool null = x->soffset.kind == Operand::Scalar && x->soffset.code == kNull;
      std::string off;
      if (x->offset == 0) off = operand_text(x->soffset);
      else if (null) off = std::format("0x{:06x}", x->offset & 0x1F'FFFF);
      else off = std::format("{} offset:0x{:06x}", operand_text(x->soffset), x->offset & 0x1F'FFFF);
      out = std::format("{}, {}, {}", operand_text(*x->data), operand_text(x->base), off);
    }
    flags(out, x->cache, false);
    return out;
  }
  if (const auto* v = std::get_if<Valu>(&fields)) return valu(name, *v, inst.encoding);
  if (const auto* x = std::get_if<f::Vintrp>(&fields)) {
    std::string src;
    if (name == "v_interp_mov_f32" && x->src.kind == Operand::Const) {
      static constexpr std::string_view kP[] = {"p10", "p20", "p0"};
      src = x->src.code < 3 ? std::string(kP[x->src.code]) : "p?";
    } else {
      src = operand_text(x->src);
    }
    return std::format("{}, {}, {}", operand_text(x->dst), src, operand_text(x->attr));
  }
  if (const auto* x = std::get_if<f::Ds>(&fields)) {
    std::vector<std::string> r;
    if (x->dst) r.push_back(operand_text(*x->dst));
    if (x->addr) r.push_back(operand_text(*x->addr));
    for (const auto& o : x->data) r.push_back(operand_text(o));
    out = join(r);
    if (ds_pair(name)) {
      if (x->offset0 != 0) out += std::format(" offset0:{}", x->offset0);
      if (x->offset1 != 0) out += std::format(" offset1:{}", x->offset1);
    } else {
      const u32 offset = static_cast<u32>(x->offset1) << 8 | x->offset0;
      if (offset != 0) out += std::format(" offset:{}", offset);
    }
    if (x->gds) out += " gds";
    return out;
  }
  if (const auto* x = std::get_if<f::Buffer>(&fields)) {
    if (x->data) {
      out = std::format("{}, {}, {}, {}", operand_text(*x->data), operand_text(x->addr), operand_text(x->rsrc),
                        operand_text(x->soffset));
      if (x->idxen) out += " idxen";
      if (x->offen) out += " offen";
      if (x->offset != 0) out += std::format(" offset:{}", x->offset);
      if (x->format) out += std::format(" format:[{}]", buffer_format(*x->format));
    }
    flags(out, x->cache, false);
    if (x->lds) out += " lds";
    if (x->tfe) out += " tfe";
    return out;
  }
  if (const auto* x = std::get_if<f::Image>(&fields)) {
    std::string addr;
    if (x->addr.size() == 1) {
      addr = operand_text(x->addr[0]);
    } else {
      std::vector<std::string> a;
      for (const auto& o : x->addr) a.push_back(operand_text(o));
      addr = "[" + join(a, ",") + "]";
    }
    std::vector<std::string> r{operand_text(x->data), addr, operand_text(x->rsrc)};
    if (x->sampler) r.push_back(operand_text(*x->sampler));
    out = join(r);
    if (x->dmask != 1) out += std::format(" dmask:0x{:x}", x->dmask);
    static constexpr std::string_view kDims[] = {"1D",       "2D",       "3D",      "CUBE",
                                                 "1D_ARRAY", "2D_ARRAY", "2D_MSAA", "2D_MSAA_ARRAY"};
    out += std::format(" dim:SQ_RSRC_IMG_{}", kDims[x->dim & 7]);
    if (x->r128) out += " r128";
    if (x->unorm) out += " unorm";
    flags(out, x->cache, true);
    if (x->a16) out += " a16";
    if (x->d16) out += " d16";
    if (x->tfe) out += " tfe";
    if (x->lwe) out += " lwe";
    return out;
  }
  if (const auto* x = std::get_if<f::Flat>(&fields)) {
    std::vector<std::string> r;
    if (x->dst) r.push_back(operand_text(*x->dst));
    r.push_back(x->addr ? operand_text(*x->addr) : "off");
    if (x->data) r.push_back(operand_text(*x->data));
    if (x->saddr) r.push_back(operand_text(*x->saddr));
    out = join(r);
    if (x->offset != 0) out += std::format(" inst_offset:{}", x->offset);
    flags(out, x->cache, false);
    if (x->lds) out += " lds";
    return out;
  }
  const auto& x = std::get<f::Exp>(fields);
  std::string target;
  const u32 t = x.target;
  if (t <= 7) target = std::format("mrt{}", t);
  else if (t == 8) target = "mrtz";
  else if (t == 9) target = "null";
  else if (t >= 12 && t <= 15) target = std::format("pos{}", t - 12);
  else if (t == 20) target = "prim";
  else if (t >= 32 && t <= 63) target = std::format("param{}", t - 32);
  else target = std::format("<target {}>", t);
  std::vector<std::string> r{target};
  for (const auto& s : x.src) r.push_back(s ? operand_text(*s) : "off");
  out = join(r);
  if (x.done) out += " done";
  if (x.compr) out += " compr";
  if (x.vm) out += " vm";
  return out;
}

}  // namespace

std::string operand_text(const Operand& o) {
  switch (o.kind) {
    case Operand::Scalar:
      if (o.dwords == 1) return scalar_name(o.code);
      if (o.code == 106 && o.dwords == 2) return "vcc";
      if (o.code == 126 && o.dwords == 2) return "exec";
      // u8 arithmetic, wrapping like the Rust release build.
      if (o.code < 106) return std::format("s[{}:{}]", o.code, static_cast<u8>(o.code + o.dwords - 1));
      if (o.code >= 108 && o.code < 124)
        return std::format("ttmp[{}:{}]", o.code - 108, static_cast<u8>(o.code - 108 + o.dwords - 1));
      return scalar_name(o.code);
    case Operand::Vector:
      if (o.dwords == 1) return std::format("v{}", o.code);
      return std::format("v[{}:{}]", o.code, static_cast<u32>(o.code) + o.dwords - 1);
    case Operand::Const: return const_name(o.code);
    case Operand::Literal: return std::format("lit(0x{:08x})", o.literal);
    case Operand::Attr: {
      static constexpr char kChan[] = {'x', 'y', 'z', 'w'};
      return std::format("attr{}.{}", o.code, kChan[o.dwords & 3]);
    }
  }
  return {};
}

std::string text(const Instruction& inst, bool wave64) {
  const std::string_view name = inst.name().value_or("?");
  const std::string ops = operands(inst, name, decode_fields(inst, wave64));
  if (ops.empty()) return std::string(name);
  return std::format("{} {}", name, ops);
}

}  // namespace larp::shader::gfx10
