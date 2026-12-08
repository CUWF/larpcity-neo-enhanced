// Loops that count to a literal (port of larp-shader emit/counted.rs): a loop
// whose one back edge is taken on a compare of a counter with a constant,
// where the counter starts at a constant and is stepped by a constant once a
// pass, ends after a number of passes the code states. The lowering leaves
// its iteration limit off such a loop: the limit is for a loop whose end
// depends on data, and it cut these short where the title counts past it
// (three pixel programs that take 1,024 samples a pixel were left after 128).
//
// The shape, on the IR's values: the header has one back edge, from a block
// that ends in `s_cbranch_scc0` or `s_cbranch_scc1`; SCC there is made by
// `s_cmp_*` or `s_cmpk_*` (32 bits) of a value with a constant; that value is
// one of the header's joins plus a constant (through `s_add_*`, `s_sub_*`,
// `s_addk_i32` of constants and plain copies: a loop the title's compiler
// unrolled steps its counter several times a pass), and the join takes a
// constant from every entry and itself plus a constant from the back edge.
// The values are SSA, so each is that function of the join wherever its
// instruction stands in the loop; a scalar instruction runs in every thread
// that reaches it (structure::Structured::guards), so every thread makes the
// same passes.
#pragma once

#include <functional>
#include <optional>
#include <unordered_map>
#include <utility>

#include "larp/shader/ir.h"

namespace larp::shader::emit::counted {

// The most passes a count is followed for. A loop that counts further is not
// told from one that does not end, and keeps the limit.
inline constexpr u32 kFollowed = 1u << 20;

// A program's values by the instruction that makes each. Keeps a pointer to
// the program, which must outlive it.
class Counted {
 public:
  explicit Counted(const ir::Program& p);

  // The passes the loop at `header` makes each time it is entered, if it
  // counts to a literal (see the top). `back` tells the header's predecessors
  // that are back edges. None also for a header or a predecessor that is no
  // block of the program (the Rust panics).
  [[nodiscard]] std::optional<u32> passes(usize header, const std::function<bool(usize)>& back) const;

 private:
  [[nodiscard]] const ir::Inst* inst(ir::Value v) const;
  // `v`, or the value it is a plain copy of (`s_mov_b32` of a register).
  [[nodiscard]] ir::Value source(ir::Value v) const;
  // `v` as a value plus a constant: the value under its constant steps and plain copies.
  [[nodiscard]] std::pair<ir::Value, u32> plus(ir::Value v) const;
  // The constant `v` is, where one instruction says so.
  [[nodiscard]] std::optional<u32> constant(ir::Value v) const;

  const ir::Program* p_;
  std::unordered_map<u32, std::pair<usize, usize>> made_;
};

}  // namespace larp::shader::emit::counted
