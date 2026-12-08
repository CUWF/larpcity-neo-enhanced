// Whole-wave sections (port of larp-shader emit/wave.rs, decision 0003): code
// between `s_or_saveexec -1` (or `s_nand_saveexec 0`) and the restore of the
// saved mask runs in every lane of the console's wave, the inactive ones
// included, which is how the compiler expands HLSL wave reductions and prefix
// sums (an identity put into the inactive lanes with `v_cndmask`, then DPP,
// `v_permlanex16` and `v_readlane` steps). A host lane that is elsewhere
// cannot run that code, so each section is simulated on the console's lanes
// with symbolic values, and a value it leaves is lowered by what it turned
// out to be: the reduction or prefix of one operation over the lanes'
// (masked) inputs, which DXIL's wave operations compute over the host's
// active lanes. No instruction sequence is matched; any step the simulation
// does not model leaves the values it writes unknown.
//
// The Rust keeps the sections and their shapes in hash maps, which its users
// look up or sort; here both are ordered maps.
#pragma once

#include <map>

#include "larp/shader/ir.h"

namespace larp::shader::emit::wave {

// An associative operation and its identity.
enum class Op : u8 {
  AddU,
  AddF,
  // A sum of 16-bit floats in the low halves (`v_add_f16`), each addition
  // rounded to 16 bits: not associative, so only the balanced tree over the
  // lanes in their order is followed, which is how the compiler sums a wave.
  AddH,
  MinU,
  MaxU,
  MinI,
  MaxI,
  MinF,
  MaxF,
  Or,
  And,
  Xor,
};

// What a value a section leaves holds in every lane.
struct Shape {
  enum Kind : u8 {
    K,      // the constant `ident`
    Value,  // the value `src`
    // The lane's own `mask ? src : ident`.
    Masked,
    // `op` over every lane (of `mask ? src : ident`).
    Active,
    // Low (`!flag`) or high (`flag`) 32 bits of the 64-bit float sum over
    // every lane of `mask ? f64(src, hi) : 0.0`.
    ActiveF64,
    // `op` over the lanes below (`flag`: and including) each lane.
    Prefix,
  };
  Kind kind = K;
  Op op = Op::AddU;  // Active, Prefix
  ir::Value src;     // Value, Masked, Active, Prefix; ActiveF64: the low dword
  ir::Value hi;      // ActiveF64
  ir::Value mask;    // Masked, Active, ActiveF64, Prefix
  u32 ident = 0;     // K: the constant; Masked, Active, Prefix: the identity
  bool flag = false; // ActiveF64: high; Prefix: inclusive

  static constexpr Shape constant(u32 k) noexcept { return {K, Op::AddU, {}, {}, {}, k, false}; }
  static constexpr Shape value(ir::Value v) noexcept { return {Value, Op::AddU, v, {}, {}, 0, false}; }
  static constexpr Shape masked(ir::Value src, ir::Value mask, u32 ident) noexcept {
    return {Masked, Op::AddU, src, {}, mask, ident, false};
  }
  static constexpr Shape active(Op op, ir::Value src, ir::Value mask, u32 ident) noexcept {
    return {Active, op, src, {}, mask, ident, false};
  }
  static constexpr Shape active_f64(ir::Value lo, ir::Value hi, ir::Value mask, bool high) noexcept {
    return {ActiveF64, Op::AddU, lo, hi, mask, 0, high};
  }
  static constexpr Shape prefix(Op op, ir::Value src, ir::Value mask, u32 ident, bool inclusive) noexcept {
    return {Prefix, op, src, {}, mask, ident, inclusive};
  }
  friend constexpr bool operator==(const Shape&, const Shape&) = default;
};

// A section: its restore index and the shapes of the values it writes.
struct Section {
  usize end = 0;
  std::map<ir::Value, Shape> shapes;
  friend bool operator==(const Section&, const Section&) = default;
};

// Every whole-wave section of block `block` of `p`, by start index (the
// index of its saveexec in ir::Block::insts). None for a block `p` does not
// have (the Rust panics).
[[nodiscard]] std::map<usize, Section> sections(const ir::Program& p, usize block);

// Whether the lane sets `a` and `b` are the two halves of one aligned run of
// lanes: lanes 2k and 2k+1, then two such pairs side by side, and so on up to
// the two halves of the wave. Sums joined only that way form the balanced
// tree over the lanes in their order.
[[nodiscard]] bool buddies(u64 a, u64 b) noexcept;

}  // namespace larp::shader::emit::wave
