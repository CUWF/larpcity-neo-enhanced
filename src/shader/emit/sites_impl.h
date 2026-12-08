// What sites.cpp and sites_plan.cpp share (emit/sites.rs's private helpers).
#pragma once

#include <optional>
#include <span>
#include <vector>

#include "larp/shader/emit/sites.h"

namespace larp::shader::emit::sites::impl {

// Whether the query reads the register's value at E (the value it keeps on a miss).
[[nodiscard]] constexpr bool reads_entry(Meaning m) noexcept {
  return m == Meaning::CommittedTOrEntry || m == Meaning::HitKind || m == Meaning::BaryI || m == Meaning::BaryJ;
}
// A node pointer: read only by the status test and address arithmetic.
[[nodiscard]] constexpr bool pointer(Meaning m) noexcept { return m == Meaning::Hit || m == Meaning::Instance; }
// The bits the query does not give, which no use of the load may keep.
[[nodiscard]] constexpr u32 unknown(Field f) noexcept {
  return f == Field::InstanceId || f == Field::Contribution ? 0xFF00'0000u : f == Field::Geometry ? 1u : 0u;
}

// `regs` without repeats, in order.
[[nodiscard]] std::vector<ir::Reg> dedup(const std::vector<ir::Reg>& regs);
[[nodiscard]] std::optional<Meaning> meaning(const Site& s, ir::Reg r) noexcept;
// Whether `r` is one of the listed outputs.
[[nodiscard]] inline bool output(const Site& s, ir::Reg r) noexcept { return meaning(s, r).has_value(); }
// Whether `r` is one of the body's candidate registers.
[[nodiscard]] bool candidate(const Site& s, ir::Reg r) noexcept;
// The registers the query's trace reads besides EXEC: the ray and t min's register.
[[nodiscard]] std::vector<ir::Reg> ray_inputs(const Site& s);
// The outputs whose value at E the query keeps on a miss.
[[nodiscard]] std::vector<ir::Reg> entry_outputs(const Site& s);
// The registers the query reads besides EXEC: the ray, t min's register, and
// the outputs whose value at E it gives on a miss.
[[nodiscard]] std::vector<ir::Reg> inputs(const Site& s);
// The distinct view loads of a program's sites, in table order.
[[nodiscard]] std::vector<usize> program_views(std::span<const Site> sites);
// The ordinal of the first site of the program with this hash.
[[nodiscard]] u32 first_ordinal(u64 hash) noexcept;

}  // namespace larp::shader::emit::sites::impl
