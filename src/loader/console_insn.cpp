#include "larp/loader/console_insn.h"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <bit>
#include <optional>
#include <format>

namespace larp::console_insn {
namespace {

constexpr u64 kClwbMin = 4, kClwbMax = 15;

struct Dec {
  ZydisDecoder d;
  Dec() noexcept {
    ZydisDecoderInit(&d, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    // As iced-x86's default (and a Zen 2): 0F 1A/1B are hint NOPs.
    ZydisDecoderEnableMode(&d, ZYDIS_DECODER_MODE_MPX, ZYAN_FALSE);
  }
};
const ZydisDecoder& decoder() noexcept {
  static const Dec dec;
  return dec.d;
}

// One decode: ok, or ran out of bytes (iced's NoMoreBytes), or invalid.
struct Insn {
  ZydisDecodedInstruction i;
  ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
  bool ok = false;
  bool no_more = false;
};
void decode(std::span<const u8> b, Insn& out) noexcept {
  const ZyanStatus s = ZydisDecoderDecodeFull(&decoder(), b.data(), b.size(), &out.i, out.ops);
  out.ok = ZYAN_SUCCESS(s);
  out.no_more = s == ZYDIS_STATUS_NO_MORE_DATA;
}

[[nodiscard]] bool is_reg(const Insn& x, u8 k) noexcept {
  return k < x.i.operand_count_visible && x.ops[k].type == ZYDIS_OPERAND_TYPE_REGISTER;
}
[[nodiscard]] ZydisRegister reg(const Insn& x, u8 k) noexcept { return x.ops[k].reg.value; }

[[nodiscard]] std::optional<usize> gpr_number(ZydisRegister r) noexcept {
  if (ZydisRegisterGetClass(r) != ZYDIS_REGCLASS_GPR64) return std::nullopt;
  return static_cast<usize>(ZydisRegisterGetId(r));
}
[[nodiscard]] std::optional<usize> xmm_number(ZydisRegister r) noexcept {
  if (ZydisRegisterGetClass(r) != ZYDIS_REGCLASS_XMM) return std::nullopt;
  const auto id = static_cast<usize>(ZydisRegisterGetId(r));
  if (id >= 16) return std::nullopt;
  return id;
}

[[nodiscard]] bool has_mandatory_prefix(const Insn& x) noexcept {
  for (u8 k = 0; k < x.i.raw.prefix_count; ++k) {
    const u8 v = x.i.raw.prefixes[k].value;
    if (v == 0x66 || v == 0xF2 || v == 0xF3) return true;
  }
  return false;
}

[[nodiscard]] u64 branch_target(const Insn& x, u64 ip) noexcept {
  return ip + x.i.length + static_cast<u64>(x.i.raw.imm[0].value.s);
}

enum class Tail { Loop, Not, Short };

// Whether the instructions after the clzero at `at` (`rest` starts after it)
// are the rest of the zeroing loop.
Tail zero_loop(std::span<const u8> rest, u64 ip, u64 at, usize& limit, u64& end) noexcept {
  Insn x;
  decode(rest, x);
  if (x.no_more) return Tail::Short;
  // add rax, 40h: 48 83 /0 ib, 48 81 /0 id or 48 05 id.
  const bool adds = x.ok && x.i.mnemonic == ZYDIS_MNEMONIC_ADD && x.i.operand_width == 64 &&
                    is_reg(x, 0) && reg(x, 0) == ZYDIS_REGISTER_RAX &&
                    x.i.operand_count_visible == 2 && x.ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
                    static_cast<u64>(x.ops[1].imm.value.s) == kLine &&
                    (x.i.opcode == 0x83 || x.i.opcode == 0x81 || x.i.opcode == 0x05);
  if (!adds) return Tail::Not;
  ip += x.i.length;
  rest = rest.subspan(x.i.length);
  decode(rest, x);
  if (x.no_more) return Tail::Short;
  // cmp rax, r64: 48 39 /r or 48 3B /r, both registers, the limit not RAX.
  if (!(x.ok && x.i.mnemonic == ZYDIS_MNEMONIC_CMP && x.i.operand_width == 64 &&
        (x.i.opcode == 0x39 || x.i.opcode == 0x3B) && is_reg(x, 0) && is_reg(x, 1) &&
        reg(x, 0) == ZYDIS_REGISTER_RAX && reg(x, 1) != ZYDIS_REGISTER_RAX))
    return Tail::Not;
  const auto lim = gpr_number(reg(x, 1));
  if (!lim) return Tail::Not;
  ip += x.i.length;
  rest = rest.subspan(x.i.length);
  decode(rest, x);
  if (x.no_more) return Tail::Short;
  if (x.ok && x.i.mnemonic == ZYDIS_MNEMONIC_JB && branch_target(x, ip) == at) {
    limit = *lim;
    end = ip + x.i.length;
    return Tail::Loop;
  }
  return Tail::Not;
}

}  // namespace

Decoded classify(std::span<const u8> bytes, u64 ip) noexcept {
  Insn x;
  decode(bytes, x);
  Decoded d;
  d.short_ = x.no_more;
  if (!x.ok) return d;
  d.next = ip + x.i.length;
  auto set = [&](Op op) {
    d.has_op = true;
    d.op = op;
  };
  switch (x.i.mnemonic) {
    case ZYDIS_MNEMONIC_CLZERO:
      if (x.i.address_width == 64) {
        usize limit = 0;
        u64 end = 0;
        switch (zero_loop(bytes.subspan(x.i.length), d.next, ip, limit, end)) {
          case Tail::Loop:
            set(Op{.kind = OpKind::ZeroLoop, .limit = limit});
            d.next = end;
            return d;
          case Tail::Not:
            set(Op{.kind = OpKind::Clzero, .addr32 = false});
            return d;
          case Tail::Short:
            set(Op{.kind = OpKind::Clzero, .addr32 = false});
            d.short_ = true;
            return d;
        }
      } else if (x.i.address_width == 32) {
        set(Op{.kind = OpKind::Clzero, .addr32 = true});
      }
      break;
    case ZYDIS_MNEMONIC_RDPRU:
      // 66/F2/F3 0F 01 FD are not rdpru (F3: RMPQUERY, SEV-SNP); Zydis 4.1 reads
      // them as rdpru with an ignored prefix, iced and the processor do not.
      if (!has_mandatory_prefix(x)) set(Op{.kind = OpKind::Rdpru});
      break;
    case ZYDIS_MNEMONIC_RDPID:
      if (is_reg(x, 0)) {
        if (auto r = gpr_number(reg(x, 0))) set(Op{.kind = OpKind::Rdpid, .reg = *r});
      }
      break;
    case ZYDIS_MNEMONIC_MONITORX: set(Op{.kind = OpKind::Monitorx}); break;
    case ZYDIS_MNEMONIC_MWAITX: set(Op{.kind = OpKind::Mwaitx}); break;
    case ZYDIS_MNEMONIC_CLWB:
      if (x.i.operand_count_visible >= 1 && x.ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY) {
        const bool plain =
            (bytes.size() >= 3 && bytes[0] == 0x66 && bytes[1] == 0x0F && bytes[2] == 0xAE) ||
            (bytes.size() >= 4 && bytes[0] == 0x66 && (bytes[1] & 0xF0) == 0x40 && bytes[2] == 0x0F &&
             bytes[3] == 0xAE);
        set(Op{.kind = OpKind::Clwb, .plain = plain});
      }
      break;
    case ZYDIS_MNEMONIC_EXTRQ: {
      const auto dst = is_reg(x, 0) ? xmm_number(reg(x, 0)) : std::nullopt;
      if (x.i.operand_count_visible == 3) {  // xmm, imm8, imm8
        if (dst)
          set(Op{.kind = OpKind::Extrq, .dst = *dst,
                 .field = {.len = static_cast<u8>(x.i.raw.imm[0].value.u),
                           .index = static_cast<u8>(x.i.raw.imm[1].value.u)}});
      } else if (is_reg(x, 1)) {
        const auto src = xmm_number(reg(x, 1));
        if (dst && src)
          set(Op{.kind = OpKind::Extrq, .dst = *dst, .field = {.from_register = true, .reg = *src}});
      }
      break;
    }
    case ZYDIS_MNEMONIC_INSERTQ: {
      const auto dst = is_reg(x, 0) ? xmm_number(reg(x, 0)) : std::nullopt;
      const auto src = is_reg(x, 1) ? xmm_number(reg(x, 1)) : std::nullopt;
      if (dst && src) {
        if (x.i.operand_count_visible == 4)
          set(Op{.kind = OpKind::Insertq, .dst = *dst, .src = *src,
                 .field = {.len = static_cast<u8>(x.i.raw.imm[0].value.u),
                           .index = static_cast<u8>(x.i.raw.imm[1].value.u)}});
        else
          set(Op{.kind = OpKind::Insertq, .dst = *dst, .src = *src,
                 .field = {.from_register = true, .reg = *src}});
      }
      break;
    }
    case ZYDIS_MNEMONIC_JMP:
      if (x.i.length == 2 && x.i.opcode == 0xEB) {
        const u64 to = branch_target(x, ip) - ip;
        if (to >= kClwbMin && to <= kClwbMax) set(Op{.kind = OpKind::Replaced});
      }
      break;
    default: break;
  }
  return d;
}

std::pair<const char*, u32> kind(OpKind k) noexcept {
  switch (k) {
    case OpKind::Clzero: return {"clzero", 1u << 0};
    case OpKind::ZeroLoop: return {"clzero loop", 1u << 1};
    case OpKind::Rdpru: return {"rdpru", 1u << 2};
    case OpKind::Rdpid: return {"rdpid", 1u << 3};
    case OpKind::Monitorx: return {"monitorx", 1u << 4};
    case OpKind::Mwaitx: return {"mwaitx", 1u << 5};
    case OpKind::Clwb: return {"clwb", 1u << 6};
    case OpKind::Extrq: return {"extrq", 1u << 7};
    case OpKind::Insertq: return {"insertq", 1u << 8};
    case OpKind::Replaced: return {"replaced clwb", 1u << 9};
  }
  return {"?", 0};
}

u32 cmp_flags(u64 a, u64 b) noexcept {
  const u64 r = a - b;
  u32 f = 0;
  if (a < b) f |= kCF;
  if (std::popcount(static_cast<u8>(r)) % 2 == 0) f |= kPF;
  if (((a ^ b ^ r) & 0x10) != 0) f |= kAF;
  if (r == 0) f |= kZF;
  if ((r >> 63) != 0) f |= kSF;
  if ((((a ^ b) & (a ^ r)) >> 63) != 0) f |= kOF;
  return f;
}

Run zero_loop_run(u64 rax, u64 limit, u64 max) noexcept {
  // As the Rust (u128): the iteration whose cmp first finds RAX not below,
  // counted without wrapping; RAX can only wrap at it.
  const u64 gap = limit > rax ? limit - rax : 0;
  u64 until_end = gap / kLine + (gap % kLine != 0 ? 1 : 0);
  if (until_end == 0) until_end = 1;
  const u64 iterations = std::min(until_end, max == 0 ? 1 : max);
  const u64 after = rax + kLine * iterations;  // wraps as the Rust `as u64` truncation
  return Run{iterations, after, cmp_flags(after, limit), after < limit};
}

std::string debug(const Op& op) {
  auto field = [](const Field& f) {
    return f.from_register ? std::format("Register({})", f.reg)
                           : std::format("Immediate {{ len: {}, index: {} }}", f.len, f.index);
  };
  switch (op.kind) {
    case OpKind::Clzero: return std::format("Clzero {{ addr32: {} }}", op.addr32);
    case OpKind::ZeroLoop: return std::format("ZeroLoop {{ limit: {} }}", op.limit);
    case OpKind::Rdpru: return "Rdpru";
    case OpKind::Rdpid: return std::format("Rdpid {{ reg: {} }}", op.reg);
    case OpKind::Monitorx: return "Monitorx";
    case OpKind::Mwaitx: return "Mwaitx";
    case OpKind::Clwb: return std::format("Clwb {{ plain: {} }}", op.plain);
    case OpKind::Extrq: return std::format("Extrq {{ dst: {}, field: {} }}", op.dst, field(op.field));
    case OpKind::Insertq:
      return std::format("Insertq {{ dst: {}, src: {}, field: {} }}", op.dst, op.src, field(op.field));
    case OpKind::Replaced: return "Replaced";
  }
  return "?";
}

}  // namespace larp::console_insn
