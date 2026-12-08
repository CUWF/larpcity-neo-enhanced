// Jump threading for uniform diamonds (port of larp-shader emit/threading.rs).
// One arm can set a flag that fixes the join's next branch. Registers
// recycled on that arm then never reach the other successor, even if an
// ordinary SSA phi joins their values.
#pragma once

#include <optional>
#include <tuple>
#include <vector>

#include "larp/shader/ir.h"
#include "larp/shader/structure.h"

namespace larp::shader::emit::threading {

// (predecessor, join, destination), as ir::thread_edges takes them.
using Edge = std::tuple<usize, usize, usize>;

// The edges into a join whose branch is decided by constants the edge's arm
// (or the fork before it) moved into VGPRs: a join of two edges below a
// uniform fork, made of scalar code and compares only, whose branch
// condition comes out constant when the compares it tests are restricted to
// the edge's values. One edge a join; the other keeps the join as it is.
//
// `st` is the per-lane form of `p`. None where it is not (its guards and
// exits, or the phis' arguments, do not match the blocks): the Rust indexes
// out of range and panics.
[[nodiscard]] std::optional<std::vector<Edge>> constant_edges(const ir::Program& p, const structure::Structured& st);

}  // namespace larp::shader::emit::threading
