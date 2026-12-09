// What every lane of a console wave holds alike, and where the whole wave
// stands together (port of larp-shader emit/alike.rs).
//
// A console wave64 compute program run as two host waves of 32 is exact only
// if the two halves agree on everything the console has once per wave: its
// scalar registers, and the way it goes at every branch it takes as one. The
// halves can only give each other values where both stand (a group barrier
// must be reached by every thread), so the lowering has to know
//
// - which blocks every lane of the console wave runs together (`Alike::all`):
//   no branch at which lanes may part lies between the entry and the block;
// - which values are the same in every lane of the console wave
//   (`Alike::holds`): a scalar made of such values, a VGPR written lane by
//   lane from them, a load at such an address, a join of them where the lanes
//   arrive together, a value the halves exchange. The compiler keeps
//   wave-uniform data in VGPRs and fetches it with `v_readfirstlane`; of such
//   a value each lane's own copy is the first lane's, and nothing needs
//   exchanging.
//
// The two depend on each other (a branch on values alike in every lane is
// taken by the whole wave; a join is alike only where the lanes arrive
// together), so they are found together as the greatest fixed point:
// everything is taken to be alike and the wave to stay together, and whatever
// a rule does not carry is struck until nothing changes. That is sound
// because each rule only relies on what happened earlier in the wave's run:
// the first instruction to make two lanes differ, or the first branch at
// which lanes part, would have to be one whose rule holds, with everything
// before it alike.
//
// Scalars count too. Structurisation gives every lane its own copy of the
// scalar registers, and trusts a branch on SCC to go one way for the whole
// wave. That is not so for a scalar joined behind a branch lanes take
// differently, or carried out of a loop lanes leave at different rounds, or
// taken from one host wave only (a wave OR that steers a loop over own bits):
// a branch on such a scalar counts as one at which lanes may part, so no
// barrier is put behind it.
//
// Only used for the programs `by_hash` names (the lowering's `alike`).
//
// The Rust's hash maps and sets are only looked up here, but for the sections
// of a block in `makers` and `find`, of which an instruction lies in at most
// one; ordered maps serve.
#pragma once

#include <map>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/shader/ir.h"
#include "larp/shader/structure.h"

namespace larp::shader::emit::alike {

// A natural loop: its blocks, and its blocks that end in a branch with a way out.
struct Loop {
  usize header = 0;
  std::vector<bool> blocks;
  std::vector<usize> exits;
};

struct Alike {
  // Values (scalars, SCC, VGPR dwords) alike in every lane of the console
  // wave where they are written.
  std::set<ir::Value> same;
  // Block writing each value (none: a program input).
  std::map<ir::Value, usize> def;
  std::vector<Loop> loops;
  // Per block: the loops it lies in.
  std::vector<std::vector<usize>> inside;
  // Per loop: every branch out of it is taken by the whole wave.
  std::vector<bool> left_together;
  // Per block closed by a branch: the whole wave goes one way.
  std::vector<bool> together;
  // Per branch block: the blocks only reached one way from it (its region).
  std::vector<std::pair<usize, std::vector<bool>>> regions;
  // Per block: every lane of the console wave that has not ended runs it together.
  std::vector<bool> all;
  // The `v_readfirstlane` results that are the lane's own value (`find`'s `own_reads`).
  std::vector<ir::Value> own;

  // Whether `v` is the same in every lane of the console wave that reads it in block `at`.
  [[nodiscard]] bool holds(ir::Value v, usize at) const;

  // The branches on lane masks (by block) to take by the whole wave next:
  // those at which lanes may part whose regions hold a block of `needs`, and
  // those whose regions hold a place where a scalar that such a region's
  // branch goes by is made (`makers`).
  //
  // A branch on a scalar the lanes do not hold alike is not one the halves
  // can vote on. It may only be so because the wave does not stand together
  // where the scalar is made (a first-lane read behind a branch on a lane
  // mask, a wave OR that steers the loop the branch closes): the branches on
  // lane masks around those places are taken by the wave first, and the
  // branch is looked at again.
  [[nodiscard]] std::optional<std::vector<usize>> branches_around(const ir::Program& p,
                                                                  const structure::Structured& st,
                                                                  std::span<const usize> needs) const;

  // Whether the lanes in block `at` all hold `v` from the same round of
  // every loop around its writer: `at` is in the loop, or the wave leaves the
  // loop together.
  [[nodiscard]] bool one_round(ir::Value v, usize at) const;

  // Marks in `made` the blocks not every lane runs where the wave would have
  // to stand together for `v` to be alike, by the rules `find` judges values
  // with: a value a whole-wave section leaves by its shape (a reduction over
  // the wave: the section's block), any other by `rule`: a first-lane or lane
  // read (the halves give it where both stand), a mask operation whose SCC or
  // number is read as data, the writer of a lane mask a ballot reads, and the
  // blocks a join is reached from. Through the values not alike that `v` is
  // made of: operands, not EXEC (it only masks); for a lane mask as an
  // operand, the lane bits it stands for. What `rule` takes as alike nowhere
  // (and a lane's own first-lane read: a waterfall loop's) marks nothing and
  // is not followed.
  void makers(const ir::Program& p, const structure::Structured& st, ir::Value v, std::vector<bool>& made,
              std::set<ir::Value>& seen) const;
};

// The analysis of `p` as `st` structures it. `own_reads`: `v_readfirstlane`
// results that are the lane's own value by another rule (a waterfall loop's
// descriptor dwords), which differ from lane to lane. None with an indirect exit.
[[nodiscard]] std::optional<Alike> find(const ir::Program& p, const structure::Structured& st,
                                        std::span<const ir::Value> own_reads);

}  // namespace larp::shader::emit::alike
