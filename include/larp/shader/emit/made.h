// First-lane reads of values made of scalars (port of larp-shader emit/made.rs).
//
// The console compiler does a wave's scalar float arithmetic in VGPRs: it moves the scalars
// in, computes in every lane of EXEC, and takes the result back with `v_readfirstlane` (a
// light's direction normalised, a reciprocal, the bits of a mask still to walk kept across
// a loop). Every lane of EXEC holds the same result, a function of the scalars alone.
//
// A console wave64 program in two host waves of 32 cannot ask "the first lane of EXEC" of
// one host wave: the lane may be in the other one, and where EXEC is a guard (the wave took
// the branch together, structure::structure_wide) a host wave may have no lane in
// EXEC at all. The lowering then makes the halves meet twice per read (who has a lane, then
// its value: four group barriers), and such reads stand inside the loops over lights.
//
// None of that is needed for these values. What the lanes of EXEC hold is what the
// instructions make of the scalars, so every thread can compute it for itself, whether its
// own lane is in EXEC or not: the same instructions on the thread's scalars, without the
// guards. `find` names the values for which that holds and the reads it serves; the
// lowering keeps "what the scalars make" beside the register's value for them
// (`Lower::free`) and gives a read that.
//
// What is proved, per value (nothing is taken from the shape of the code):
//
// - it is written by a plain vector instruction (no DPP, no SDWA, no lane operation, no
//   carry) whose operands are scalars that are not lane masks, constants, and such values
//   again; or by a select (`v_cndmask_b32`) between such operands on the result of a
//   compare of such operands, which is one answer for the wave; or it joins such values;
// - a lane that runs the instruction ran the instructions that made its operands (their
//   guards follow from this one's and from what holds in the block), so in a lane of EXEC
//   the operands are what the scalars made, not what the register held before;
// - at the read, a lane of EXEC ran the instruction that made the value, and the console
//   wave has a lane in EXEC: either the read has no guard (a thread that gets there is such
//   a lane), or it stands where every lane runs, behind the edge of a wave-wide branch
//   that is only taken with some lane of that EXEC. (With EXEC empty the console reads lane
//   0's old register; the read is left to the exchange then.)
//
// A condition that must still hold later is only compared with one made earlier where the
// lane bits it is built from cannot have been written again in between: both instructions
// are dominated by the writers of those bits, and for a value carried around a loop by a
// join the writers must dominate the join.
//
// The Rust's hash maps and sets are only looked up here, but for one walk: the wave-wide
// branches (`Structured::wide`) are asked in the Rust's hash order, here in block order.
// Each is a question to `Bools::meet_seen`, whose answers are kept for later questions, so
// the order could only matter where an answer depends on what was asked before.
#pragma once

#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/shader/ir.h"
#include "larp/shader/structure.h"

namespace larp::shader::emit::made {

// What `find` proved.
struct Made {
  // Values for which the lowering keeps what the scalars make beside the register's value.
  std::set<ir::Value> needed;
  // Compares (block, instruction) of such values that a select among them reads: lowered
  // from what the scalars make of their operands, so that every thread has the answer.
  std::set<std::pair<usize, usize>> compares;
  // The first-lane reads (block, instruction) that are given it.
  std::set<std::pair<usize, usize>> reads;
};

// Whether `name` writes 16 bits of its destination and keeps the rest.
[[nodiscard]] constexpr bool partial(std::string_view name) noexcept {
  if (name.starts_with("v_pk_") || name.starts_with("v_cvt_pk")) return false;
  if (name.find("mixlo") != std::string_view::npos || name.find("mixhi") != std::string_view::npos) return true;
  // the first type in the name is the result's (`v_cvt_f32_f16`: 32 bits)
  for (usize i = 0; i <= name.size();) {
    usize j = name.find('_', i);
    if (j == std::string_view::npos) j = name.size();
    const std::string_view t = name.substr(i, j - i);
    i = j + 1;
    if (t.size() < 2 || !(t[0] == 'f' || t[0] == 'i' || t[0] == 'u' || t[0] == 'b')) continue;
    bool digits = true;
    for (const char c : t.substr(1)) digits = digits && c >= '0' && c <= '9';
    if (digits) return t.ends_with("16") || t.ends_with('8');
  }
  return false;
}

// The registers an instruction reads as operands (ir::operand_reads) and, for
// one that adds into its destination (`v_fmac_f32` and the like), the destination: its old
// value is an operand there, which the lowering reads as one.
[[nodiscard]] std::vector<ir::Reg> operands(const ir::Program& p, const ir::Inst& inst);

// The values made of scalars and the first-lane reads they serve. `all`: per block, whether
// every lane runs it (`lower::all_lane_blocks`).
[[nodiscard]] Made find(const ir::Program& p, const structure::Structured& st, const std::vector<bool>& all);

}  // namespace larp::shader::emit::made
