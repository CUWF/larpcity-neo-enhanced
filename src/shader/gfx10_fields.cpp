#include "larp/shader/gfx10_fields.h"

#include <algorithm>
#include <bit>

namespace larp::shader::gfx10 {
namespace {

constexpr u8 kVcc = 106;
constexpr u8 kExec = 126;

// VOP3-only opcodes that take two sources (the rest take three).
constexpr std::string_view kVop3TwoSources[] = {
    "v_add_f64",         "v_mul_f64",          "v_min_f64",           "v_max_f64",
    "v_ldexp_f64",       "v_mul_lo_u32",       "v_mul_hi_u32",        "v_mul_lo_i32",
    "v_mul_hi_i32",      "v_trig_preop_f64",   "v_lshlrev_b64",       "v_lshrrev_b64",
    "v_ashrrev_i64",     "v_add_nc_u16",       "v_sub_nc_u16",        "v_mul_lo_u16",
    "v_lshrrev_b16",     "v_ashrrev_i16",      "v_max_u16",           "v_max_i16",
    "v_min_u16",         "v_min_i16",          "v_add_nc_i16",        "v_sub_nc_i16",
    "v_add_co_u32",      "v_sub_co_u32",       "v_subrev_co_u32",     "v_pack_b32_f16",
    "v_cvt_pknorm_i16_f16", "v_cvt_pknorm_u16_f16", "v_lshlrev_b16",  "v_interp_p1ll_f16",
    "v_readlane_b32",    "v_writelane_b32",    "v_ldexp_f32",         "v_bfm_b32",
    "v_bcnt_u32_b32",    "v_mbcnt_lo_u32_b32", "v_mbcnt_hi_u32_b32",  "v_cvt_pknorm_i16_f32",
    "v_cvt_pknorm_u16_f32", "v_cvt_pk_u16_u32", "v_cvt_pk_i16_i32",   "v_sub_nc_i32",
    "v_add_nc_i32",
};

// VOP3 opcodes whose bits 14:8 hold a scalar destination instead of abs/opsel.
constexpr std::string_view kVop3b[] = {
    "v_add_co_u32",    "v_sub_co_u32",    "v_subrev_co_u32", "v_add_co_ci_u32", "v_sub_co_ci_u32",
    "v_subrev_co_ci_u32", "v_div_scale_f32", "v_div_scale_f64", "v_mad_u64_u32",   "v_mad_i64_i32",
};

template <usize N>
bool among(std::string_view n, const std::string_view (&list)[N]) {
  return std::ranges::find(list, n) != std::end(list);
}
bool among(std::string_view n, std::initializer_list<std::string_view> list) {
  return std::ranges::find(list, n) != list.end();
}
bool has(std::string_view n, std::string_view part) { return n.find(part) != std::string_view::npos; }

// Calls f on each '_'-separated token, like Rust's str::split('_').
template <class F>
void each_token(std::string_view s, F&& f) {
  usize start = 0;
  for (;;) {
    const usize end = s.find('_', start);
    if (end == std::string_view::npos) {
      f(s.substr(start));
      return;
    }
    f(s.substr(start, end - start));
    start = end + 1;
  }
}
std::string_view last_token(std::string_view s) {
  const usize at = s.rfind('_');
  return at == std::string_view::npos ? s : s.substr(at + 1);
}

constexpr u8 div_ceil(u8 a, u8 b) { return static_cast<u8>((a + b - 1) / b); }
constexpr bool bit(u32 word, u32 n) { return (word >> n & 1) != 0; }

Operand scalar(u8 code, u8 dwords) { return Operand::scalar(code, dwords); }
Operand vector(u32 reg, u8 dwords) { return Operand::vector(reg, dwords); }

// A 9-bit source field (8-bit scalar fields are the same codes below 256).
Operand source(u32 code, u8 dwords, u32 literal) {
  if (code <= 127) return scalar(static_cast<u8>(code), dwords);
  if (code == 255) return Operand::lit(literal);
  if (code >= 256) return vector(code - 256, dwords);
  return Operand::constant(static_cast<u8>(code));
}

// VALU destinations that are SGPRs.
Operand valu_dst(std::string_view name, u32 field, u8 dwords) {
  if (name == "v_readlane_b32" || name == "v_readfirstlane_b32") return scalar(static_cast<u8>(field), 1);
  return vector(field, dwords);
}

// Dwords of a type suffix such as b64 or f32.
u8 type_dwords(std::string_view t) { return (t == "b64" || t == "u64" || t == "i64" || t == "f64") ? 2 : 1; }

struct Salu {
  u8 dst, src0, src1;
};
// (sdst, ssrc0, ssrc1) dwords of a scalar ALU opcode.
Salu salu_dwords(std::string_view name) {
  if (among(name, {"s_lshl_b64", "s_lshr_b64", "s_ashr_i64", "s_bfe_u64", "s_bfe_i64", "s_bitcmp0_b64",
                   "s_bitcmp1_b64"}))
    return {2, 2, 1};
  if (among(name, {"s_bfm_b64", "s_bitset0_b64", "s_bitset1_b64", "s_bitreplicate_b64_b32"})) return {2, 1, 1};
  if (among(name, {"s_bcnt0_i32_b64", "s_bcnt1_i32_b64", "s_ff0_i32_b64", "s_ff1_i32_b64", "s_flbit_i32_b64",
                   "s_flbit_i32_i64"}))
    return {1, 2, 2};
  const u8 n = type_dwords(last_token(name));
  return {n, n, n};
}

struct ValuDwords {
  u8 dst;
  std::array<u8, 3> src;
};
// (vdst, [src0, src1, src2]) dwords of a VALU opcode.
ValuDwords valu_dwords(std::string_view name) {
  if (among(name, {"v_lshlrev_b64", "v_lshrrev_b64", "v_ashrrev_i64"})) return {2, {1, 2, 2}};
  if (among(name, {"v_ldexp_f64", "v_trig_preop_f64", "v_cmp_class_f64", "v_cmpx_class_f64"})) return {2, {2, 1, 2}};
  if (among(name, {"v_mad_u64_u32", "v_mad_i64_i32"})) return {2, {1, 1, 2}};
  if (among(name, {"v_qsad_pk_u16_u8", "v_mqsad_pk_u16_u8"})) return {2, {2, 1, 2}};
  if (name == "v_mqsad_u32_u8") return {4, {2, 1, 4}};
  if (name == "v_frexp_exp_i32_f64") return {1, {2, 2, 2}};
  std::vector<std::string_view> parts;
  each_token(name, [&](std::string_view t) { parts.push_back(t); });
  if (parts.size() == 4 && parts[1] == "cvt") {
    const u8 s = type_dwords(parts[3]);
    return {type_dwords(parts[2]), {s, s, s}};
  }
  const u8 n = type_dwords(parts.back());
  return {n, {n, n, n}};
}

// Dwords of loaded, stored or atomic data, from the opcode name.
u8 data_dwords(std::string_view name) {
  u8 n = 1;
  each_token(name, [&](std::string_view t) {
    if (among(t, {"dwordx2", "x2", "xy", "b64", "u64", "i64", "f64"})) n = 2;
    else if (among(t, {"dwordx3", "xyz", "b96"})) n = 3;
    else if (among(t, {"dwordx4", "xyzw", "b128"})) n = 4;
    else if (t == "dwordx8") n = 8;
    else if (t == "dwordx16") n = 16;
  });
  if (has(name, "cmpswap")) n = static_cast<u8>(n * 2);
  if (has(name, "format_d16")) n = div_ceil(n, 2);
  return n;
}

// Address dwords of an image opcode: offset, bias, compare, derivatives,
// coordinates, then LOD/clamp/mip, packed in pairs with a16.
u8 image_addr_dwords(std::string_view name, u8 dim, bool a16) {
  // (coordinates, derivatives per direction) for 1D 2D 3D CUBE 1D_ARRAY
  // 2D_ARRAY 2D_MSAA 2D_MSAA_ARRAY.
  static constexpr std::array<std::array<u8, 2>, 8> kDims = {
      {{1, 1}, {2, 2}, {3, 3}, {3, 2}, {2, 1}, {3, 2}, {3, 2}, {4, 2}}};
  const auto [coords, grads] = kDims[dim & 7];
  if (name == "image_bvh_intersect_ray") return a16 ? 8 : 11;
  if (name == "image_bvh64_intersect_ray") return a16 ? 9 : 12;
  if (name == "image_get_resinfo") return 1;
  u8 whole = 0, derivs = 0, packed = coords;
  std::optional<std::string_view> rest;
  if (name.starts_with("image_sample")) rest = name.substr(12);
  else if (name.starts_with("image_gather4")) rest = name.substr(13);
  if (rest) {
    each_token(*rest, [&](std::string_view t) {
      if (t == "o" || t == "b" || t == "c") ++whole;
      else if (t == "d" || t == "cd") derivs = grads;
      else if (t == "l" || t == "cl") ++packed;
    });
  } else if (has(name, "_mip")) {
    ++packed;
  }
  if (a16) return static_cast<u8>(whole + 2 * div_ceil(derivs, 2) + div_ceil(packed, 2));
  return static_cast<u8>(whole + 2 * derivs + packed);
}

Cache cache(bool glc, bool slc, bool dlc) { return Cache{glc, slc, dlc}; }

Valu valu(const Instruction& inst, std::string_view name, u8 lanes) {
  // No operands; the console compiler stores a shader hash in their fields.
  if (name == "v_nop" || name == "v_pipeflush" || name == "v_clrexcp") return Valu{};
  const auto w = [&](usize i) -> u32 { return i < inst.words.size() ? inst.words[i] : 0; };
  const u32 w0 = w(0);
  const auto [dst_n, src_n] = valu_dwords(name);
  const bool compare = inst.encoding == Encoding::Vopc || (inst.encoding == Encoding::Vop3 && inst.opcode < 0x100);
  const bool vop3b = among(name, kVop3b);
  const bool carry_in = name.ends_with("_co_ci_u32") || name == "v_cndmask_b32";
  Valu v;
  if (inst.encoding == Encoding::Vop1 || inst.encoding == Encoding::Vop2 || inst.encoding == Encoding::Vopc) {
    const u32 ext = w(1);
    u32 src0 = w0 & 0x1FF;
    const u32 vsrc1 = 256 + (w0 >> 9 & 0xFF);
    u32 src1 = vsrc1;
    if (src0 == 0xF9) {
      const Sdwa sdwa{static_cast<u8>(ext >> 8 & 7), static_cast<u8>(ext >> 11 & 3),
                      {static_cast<u8>(ext >> 16 & 7), static_cast<u8>(ext >> 24 & 7)},
                      static_cast<u8>((ext >> 19 & 1) | (ext >> 26 & 2))};
      // The s0/s1 bits select an SGPR or constant instead of a VGPR.
      src0 = (ext & 0xFF) | ((ext >> 23 & 1) == 0 ? 256u : 0u);
      if (ext >> 31 == 1) src1 = vsrc1 - 256;
      v.neg = static_cast<u8>((ext >> 20 & 1) | (ext >> 27 & 2));
      v.abs = static_cast<u8>((ext >> 21 & 1) | (ext >> 28 & 2));
      if (compare) {
        if ((ext >> 15 & 1) == 1) v.dst = scalar(static_cast<u8>(ext >> 8 & 0x7F), lanes);
        Sdwa s = sdwa;
        s.dst_sel = 6;
        s.dst_unused = 0;
        v.sdwa = s;
      } else {
        v.clamp = (ext >> 13 & 1) == 1;
        v.omod = static_cast<u8>(ext >> 14 & 3);
        v.sdwa = sdwa;
      }
    } else if (src0 == 0xFA) {
      src0 = 256 + (ext & 0xFF);
      v.neg = static_cast<u8>((ext >> 20 & 1) | (ext >> 21 & 2));
      v.abs = static_cast<u8>((ext >> 21 & 1) | (ext >> 22 & 2));
      Dpp d;
      d.kind = Dpp::Row;
      d.ctrl = static_cast<u16>(ext >> 8 & 0x1FF);
      d.row_mask = static_cast<u8>(ext >> 28);
      d.bank_mask = static_cast<u8>(ext >> 24 & 0xF);
      d.bound_ctrl = (ext >> 19 & 1) == 1;
      d.fi = (ext >> 18 & 1) == 1;
      v.dpp = d;
    } else if (src0 == 0xE9 || src0 == 0xEA) {
      Dpp d;
      d.kind = Dpp::Lanes;
      d.sel = ext >> 8;
      d.fi = src0 == 0xEA;
      v.dpp = d;
      src0 = 256 + (ext & 0xFF);
    }
    const Operand op0 = source(src0, src_n[0], ext);
    const Operand op1 = source(src1, src_n[1], ext);
    if (inst.encoding == Encoding::Vopc) {
      const u8 mask = name.starts_with("v_cmpx") ? kExec : kVcc;
      if (!v.dst) v.dst = scalar(mask, lanes);
      v.src = {op0, op1};
    } else if (inst.encoding == Encoding::Vop1) {
      v.dst = valu_dst(name, w0 >> 17 & 0xFF, dst_n);
      v.src = {op0};
    } else {
      v.dst = vector(w0 >> 17 & 0xFF, dst_n);
      if (name.ends_with("mk_f32") || name.ends_with("mk_f16")) v.src = {op0, Operand::lit(ext), op1};
      else if (name.ends_with("ak_f32") || name.ends_with("ak_f16")) v.src = {op0, op1, Operand::lit(ext)};
      else v.src = {op0, op1};
      if (carry_in) v.src.push_back(scalar(kVcc, lanes));
      if (name.ends_with("_co_ci_u32")) v.carry = scalar(kVcc, lanes);
    }
    return v;
  }
  // VOP3 and VOP3P.
  const u32 w1 = w(1);
  const auto field = [&](u32 i) { return w1 >> (9 * i) & 0x1FF; };
  usize count;
  if (inst.encoding == Encoding::Vop3p) {
    count = (name.starts_with("v_pk_") && !has(name, "_fma_") && !has(name, "_mad_")) ? 2 : 3;
  } else if (inst.opcode < 0x100) {
    count = 2;
  } else if (inst.opcode >= 0x100 && inst.opcode < 0x140) {
    count = 2 + (carry_in ? 1 : 0);
  } else if (inst.opcode >= 0x180 && inst.opcode < 0x200) {
    count = 1;
  } else {
    count = among(name, kVop3TwoSources) ? 2 : 3;
  }
  for (usize i = 0; i < count; ++i) {
    const u32 code = field(static_cast<u32>(i));
    if (i == 0 && name.starts_with("v_interp_")) {
      v.src.push_back(Operand::attr(static_cast<u8>(code & 0x3F), static_cast<u8>(code >> 6 & 3), (code >> 8 & 1) == 1));
    } else if (i == 2 && carry_in) {
      v.src.push_back(source(code, lanes, w(2)));
    } else {
      v.src.push_back(source(code, src_n[i], w(2)));
    }
  }
  v.clamp = (w0 >> 15 & 1) == 1;
  v.neg = static_cast<u8>(w1 >> 29);
  if (inst.encoding == Encoding::Vop3p) {
    v.neg_hi = static_cast<u8>(w0 >> 8 & 7);
    v.opsel = static_cast<u8>(w0 >> 11 & 7);
    v.opsel_hi = static_cast<u8>((w1 >> 27 & 3) | (w0 >> 12 & 4));
  } else {
    v.omod = static_cast<u8>(w1 >> 27 & 3);
    if (vop3b) {
      v.carry = scalar(static_cast<u8>(w0 >> 8 & 0x7F), lanes);
    } else {
      v.abs = static_cast<u8>(w0 >> 8 & 7);
      v.opsel = static_cast<u8>(w0 >> 11 & 0xF);
    }
  }
  const u32 vdst = w0 & 0xFF;
  v.dst = compare ? scalar(static_cast<u8>(vdst), lanes) : valu_dst(name, vdst, dst_n);
  return v;
}

}  // namespace

bool ds_pair(std::string_view name) noexcept {
  bool any = false;
  each_token(name, [&](std::string_view t) {
    if (t.starts_with("read2") || t.starts_with("write2") || t.starts_with("wrxchg2")) any = true;
  });
  return any;
}

Fields decode_fields(const Instruction& inst, bool wave64) {
  const std::string_view name = inst.name().value_or("");
  const auto w = [&](usize i) -> u32 { return i < inst.words.size() ? inst.words[i] : 0; };
  const u32 w0 = w(0), w1 = w(1);
  switch (inst.encoding) {
    case Encoding::Sop2:
    case Encoding::Sop1:
    case Encoding::Sopc: {
      const auto [dn, s0, s1] = salu_dwords(name);
      const Operand sdst = scalar(static_cast<u8>(w0 >> 16 & 0x7F), dn);
      const auto ssrc = [&](u32 shift, u8 dwords) { return source(w0 >> shift & 0xFF, dwords, w1); };
      fields::Sop f;
      if (inst.encoding == Encoding::Sop2) {
        f.dst = sdst, f.src = {ssrc(0, s0), ssrc(8, s1)};
      } else if (inst.encoding == Encoding::Sopc) {
        f.src = {ssrc(0, s0), ssrc(8, s1)};
      } else if (name == "s_getpc_b64") {
        f.dst = sdst;
      } else if (name == "s_setpc_b64" || name == "s_rfe_b64") {
        f.src = {ssrc(0, s0)};
      } else {
        f.dst = sdst, f.src = {ssrc(0, s0)};
      }
      return f;
    }
    case Encoding::Sopk: {
      const Operand sdst = scalar(static_cast<u8>(w0 >> 16 & 0x7F), name == "s_call_b64" ? 2 : 1);
      fields::Sop f;
      if (name == "s_setreg_imm32_b32") {
        f.src = {Operand::lit(w1)};
      } else if (name == "s_version") {
      } else if (name.starts_with("s_cmpk_") || name.starts_with("s_waitcnt_") || name == "s_setreg_b32") {
        f.src = {sdst};
      } else {
        f.dst = sdst;
      }
      f.imm = static_cast<u16>(w0);
      return f;
    }
    case Encoding::Sopp: return fields::Sopp{static_cast<u16>(w0)};
    case Encoding::Smem: {
      std::optional<u8> data;
      if (name == "s_gl1_inv" || name == "s_dcache_inv" || name == "s_dcache_wb" ||
          name.starts_with("s_dcache_discard")) {
      } else if (name == "s_memtime" || name == "s_memrealtime") {
        data = u8{2};
      } else {
        data = data_dwords(name);
      }
      const u8 base = name.starts_with("s_buffer_") ? 4 : 2;
      fields::Smem f;
      if (data) f.data = scalar(static_cast<u8>(w0 >> 6 & 0x7F), *data);
      f.base = scalar(static_cast<u8>((w0 & 0x3F) << 1), base);
      f.offset = static_cast<i32>(w1 << 11) >> 11;
      f.soffset = scalar(static_cast<u8>(w1 >> 25), 1);
      f.cache = cache(bit(w0, 16), false, bit(w0, 14));
      return f;
    }
    case Encoding::Vop1:
    case Encoding::Vop2:
    case Encoding::Vopc:
    case Encoding::Vop3:
    case Encoding::Vop3p: return valu(inst, name, wave64 ? 2 : 1);
    case Encoding::Vintrp: {
      const u8 vsrc = static_cast<u8>(w0 & 0xFF);
      return fields::Vintrp{vector(w0 >> 18, 1), name == "v_interp_mov_f32" ? Operand::constant(vsrc) : vector(vsrc, 1),
                            Operand::attr(static_cast<u8>(w0 >> 10 & 0x3F), static_cast<u8>(w0 >> 8 & 3), false)};
    }
    case Encoding::Ds: {
      const u8 ty = data_dwords(name);
      const bool pair = ds_pair(name);
      const bool returns = has(name, "read") || has(name, "_rtn") ||
                           among(name, {"ds_swizzle_b32", "ds_permute_b32", "ds_bpermute_b32", "ds_append",
                                        "ds_consume", "ds_ordered_count"});
      const bool no_addr = name.starts_with("ds_gws") || has(name, "addtid") ||
                           among(name, {"ds_nop", "ds_append", "ds_consume"});
      u32 data;
      if (has(name, "read") || has(name, "src2") ||
          among(name, {"ds_swizzle_b32", "ds_nop", "ds_append", "ds_consume", "ds_ordered_count", "ds_gws_sema_v",
                       "ds_gws_sema_p", "ds_gws_sema_release_all"})) {
        data = 0;
      } else if (pair || has(name, "cmpst") || has(name, "mskor")) {
        data = 2;
      } else {
        data = 1;
      }
      fields::Ds f;
      if (returns) f.dst = vector(w1 >> 24, static_cast<u8>(ty * (pair ? 2 : 1)));
      if (!no_addr) f.addr = vector(w1 & 0xFF, 1);
      for (u32 i = 0; i < data; ++i) f.data.push_back(vector(w1 >> (8 + 8 * i) & 0xFF, ty));
      f.offset0 = static_cast<u8>(w0);
      f.offset1 = static_cast<u8>(w0 >> 8);
      f.gds = bit(w0, 17);
      return f;
    }
    case Encoding::Mubuf:
    case Encoding::Mtbuf: {
      const bool offen = bit(w0, 12), idxen = bit(w0, 13), tfe = bit(w1, 23);
      const bool mtbuf = inst.encoding == Encoding::Mtbuf;
      fields::Buffer f;
      if (!name.ends_with("_inv")) f.data = vector(w1 >> 8 & 0xFF, static_cast<u8>(data_dwords(name) + (tfe ? 1 : 0)));
      f.addr = vector(w1 & 0xFF, (offen && idxen) ? 2 : 1);
      f.rsrc = scalar(static_cast<u8>((w1 >> 16 & 0x1F) << 2), 4);
      f.soffset = source(w1 >> 24, 1, 0);
      f.offset = static_cast<u16>(w0 & 0xFFF);
      f.offen = offen, f.idxen = idxen;
      if (mtbuf) f.format = static_cast<u8>(w0 >> 19 & 0x7F);
      f.lds = !mtbuf && bit(w0, 16);
      f.tfe = tfe;
      f.cache = cache(bit(w0, 14), bit(w1, 22), bit(w0, 15));
      return f;
    }
    case Encoding::Mimg: {
      const u8 dim = static_cast<u8>(w0 >> 3 & 7), dmask = static_cast<u8>(w0 >> 8 & 0xF);
      const bool a16 = bit(w1, 30), d16 = bit(w1, 31);
      const bool r128 = bit(w0, 15), tfe = bit(w0, 16), lwe = bit(w0, 17);
      u8 data = name.starts_with("image_gather4") ? 4 : static_cast<u8>(std::max(std::popcount(dmask), 1));
      if (d16) data = div_ceil(data, 2);
      const u8 count = image_addr_dwords(name, dim, a16);
      fields::Image f;
      if ((w0 >> 1 & 3) == 0) {
        f.addr = {vector(w1 & 0xFF, count)};
      } else {
        // NSA: one VGPR per address, the first in dword 1, the rest in the extra dwords.
        for (usize i = 0; i < count; ++i)
          f.addr.push_back(i == 0 ? vector(w1 & 0xFF, 1)
                                  : vector(w(2 + (i - 1) / 4) >> (8 * ((i - 1) % 4)) & 0xFF, 1));
      }
      const bool sampled =
          name.starts_with("image_sample") || name.starts_with("image_gather4") || name.starts_with("image_get_lod");
      f.data = vector(w1 >> 8 & 0xFF, static_cast<u8>(data + ((tfe || lwe) ? 1 : 0)));
      f.rsrc = scalar(static_cast<u8>((w1 >> 16 & 0x1F) << 2), r128 ? 4 : 8);
      if (sampled) f.sampler = scalar(static_cast<u8>((w1 >> 21 & 0x1F) << 2), 4);
      f.dmask = dmask, f.dim = dim;
      f.unorm = bit(w0, 12);
      f.r128 = r128, f.a16 = a16, f.d16 = d16, f.tfe = tfe, f.lwe = lwe;
      f.cache = cache(bit(w0, 13), bit(w0, 25), bit(w0, 7));
      return f;
    }
    case Encoding::Flat:
    case Encoding::Global:
    case Encoding::Scratch: {
      const u8 saddr = static_cast<u8>(w1 >> 16 & 0x7F);
      const bool glc = bit(w0, 16);
      const u8 n = data_dwords(name);
      const bool load = has(name, "_load_"), atomic = has(name, "_atomic_");
      fields::Flat f;
      if (inst.encoding == Encoding::Flat) f.addr = vector(w1 & 0xFF, 2);
      else if (inst.encoding == Encoding::Global) f.addr = vector(w1 & 0xFF, saddr == kNull ? 2 : 1);
      // With an SGPR base, scratch takes no VGPR.
      else if (saddr == kNull) f.addr = vector(w1 & 0xFF, 1);
      const u8 ret = (atomic && has(name, "cmpswap")) ? static_cast<u8>(n / 2) : n;
      if (load || (atomic && glc)) f.dst = vector(w1 >> 24, ret);
      if (!load) f.data = vector(w1 >> 8 & 0xFF, n);
      if (inst.encoding != Encoding::Flat) f.saddr = scalar(saddr, inst.encoding == Encoding::Global ? 2 : 1);
      f.offset = inst.encoding == Encoding::Flat ? static_cast<i16>(w0 & 0x7FF)
                                                 : static_cast<i16>(static_cast<i16>(static_cast<u16>(w0 << 4)) >> 4);
      f.lds = bit(w0, 13);
      f.cache = cache(glc, bit(w0, 17), bit(w0, 12));
      return f;
    }
    case Encoding::Exp: {
      const bool compr = bit(w0, 10);
      fields::Exp f;
      f.target = static_cast<u8>(w0 >> 4 & 0x3F);
      for (u32 i = 0; i < 4; ++i) {
        const u32 slot = compr ? i / 2 : i;
        if (bit(w0, i)) f.src[i] = vector(w1 >> (8 * slot) & 0xFF, 1);
      }
      f.compr = compr, f.done = bit(w0, 11), f.vm = bit(w0, 12);
      return f;
    }
  }
  return fields::Sopp{};
}

}  // namespace larp::shader::gfx10
