// Host ray queries in place of the console compiler's inlined structure
// walks (port of larp-shader emit/sites.rs and its table emit/sites/table.rs).
//
// The title's trace programs are D3D12 inline ray tracing compiled for the
// console: each query is a walk of the console's own structure format,
// inlined into the program. The programs listed here by hash have such a walk
// replaced, at decode time, by synthetic instructions that the lowering turns
// into a host ray query on a host structure the layer builds. Everything else
// of the program is translated as before; a program not listed, or one whose
// code does not pass every check, is translated with its walks.
//
// A site, in the program's console code (byte offsets): E, the block the
// walk's loop is entered at from outside it, and X, the block the walk leaves
// to (W, the blocks reachable from E without passing X, is the walk); the
// node test in W the walk starts at, whose operands name the ray's registers;
// the scalar load of the structure view and the loads outside W of the
// structure's root pointer; the query's flags, instance mask and t min; the
// registers the code after X reads of what W wrote, each with its meaning;
// the loads after X of fields of the committed hit; where the walk runs title
// code for each non-opaque candidate, a candidate body (C, J, the decision
// register and the value that commits, the candidate registers, the body's
// loads); the other site of a pair. The Rust's module notes say in full what
// plan checks before anything is replaced, and what a site becomes.
//
// The table is src/shader/emit/sites_table.inc, written by
// tools/shader-rules.py from the Rust's with its comments.
//
// Two things differ from the Rust, neither for a program that passes:
// - where several listed loads do not take their address from their site,
//   the Rust names whichever its hash map yields first (a different one from
//   run to run); here it is the one at the lowest offset;
// - diagnostics builds (the Rust's `diagnostics` feature) are
//   LARP_SHADER_DIAGNOSTICS here: counted().
#pragma once

#include <array>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/shader/dxbc.h"
#include "larp/shader/emit/by_hash.h"
#include "larp/shader/error.h"
#include "larp/shader/gfx10.h"
#include "larp/shader/ir.h"
#include "larp/shader/native.h"

namespace larp::shader::emit::sites {

// Whether the sites with a candidate body count their lanes, candidates,
// commits and hits and keep samples of the hits (kSlotRtCounts; diagnostics
// builds).
[[nodiscard]] constexpr bool counted() noexcept {
#ifdef LARP_SHADER_DIAGNOSTICS
  return true;
#else
  return false;
#endif
}

// D3D12 ray flags.
inline constexpr u32 kForceOpaque = 0x1;
inline constexpr u32 kForceNonOpaque = 0x2;
inline constexpr u32 kAcceptFirstHitAndEndSearch = 0x4;
inline constexpr u32 kCullBackFacingTriangles = 0x10;
inline constexpr u32 kCullFrontFacingTriangles = 0x20;

// What a register holds: after X, of the committed hit; at a candidate body's
// first instruction, of the candidate.
enum class Meaning : u8 {
  // The walk's committed node pointer, 0 when it enters the walk and a
  // triangle's pointer after a commit: the query gives 1 on a hit, 0 on a
  // miss. A candidate's triangle pointer: 1.
  Hit,
  // The instance's pointer: as Hit.
  Instance,
  // The walk's iteration count, 0 when it enters the walk: 0. A candidate's:
  // the instance's front-counter-clockwise bit: 0.
  Zero,
  // The walk's t max, which each commit shortens to the committed t: the
  // committed t on a hit, else the register's value at E.
  CommittedTOrEntry,
  // A candidate's t.
  T,
  // D3D12's hit kind, 0xFE for a front face and 0xFF for a back face.
  // Committed: the register's value at E on a miss.
  HitKind,
  // The barycentrics: bary.x, bary.y. Committed: the register's value at E on a miss.
  BaryI,
  BaryJ,
};
// The Rust's Debug name.
[[nodiscard]] std::string_view name(Meaning m) noexcept;

// A field of the console's structure a listed load reads, and what the query
// gives for it: of the candidate inside a body, of the committed hit after X.
enum class Field : u8 {
  // Instance +48: InstanceID in bits 0-23; bits 24-31 are 0, and every use of
  // the load must clear them.
  InstanceId,
  // Instance +52: the contribution to the hit group index in bits 0-23.
  Contribution,
  // Instance +56 or +60: only a base for further listed loads; 0.
  Base,
  // Instance +112: InstanceIndex.
  InstanceIndex,
  // Triangle +48: GeometryIndex << 8. Bit 0 is 0, and every use must clear it.
  Geometry,
  // Triangle +52 or +56: PrimitiveIndex.
  Primitive,
};
[[nodiscard]] std::string_view name(Field f) noexcept;

// Field registers per query (field_slot).
inline constexpr u8 kFieldRegs = 5;
// A field's register among a query's field registers; none: a constant.
[[nodiscard]] constexpr std::optional<u8> field_slot(Field f) noexcept {
  switch (f) {
    case Field::InstanceId: return u8{0};
    case Field::Contribution: return u8{1};
    case Field::InstanceIndex: return u8{2};
    case Field::Geometry: return u8{3};
    case Field::Primitive: return u8{4};
    case Field::Base: break;
  }
  return std::nullopt;
}

// Which values of a body's decision register commit the candidate.
struct Commit {
  enum Kind : u8 { Eq, Ne } kind = Eq;  // this value; any value but this one
  u32 value = 0;
  static constexpr Commit eq(u32 v) noexcept { return {Eq, v}; }
  static constexpr Commit ne(u32 v) noexcept { return {Ne, v}; }
  friend constexpr bool operator==(const Commit&, const Commit&) = default;
};

struct Output {
  u8 reg = 0;
  Meaning meaning{};
  friend constexpr bool operator==(const Output&, const Output&) = default;
};
struct Load {
  usize at = 0;
  Field field{};
  friend constexpr bool operator==(const Load&, const Load&) = default;
};

// A candidate body: the title code the walk runs for a non-opaque candidate,
// kept as it is inside a per-lane `Proceed` loop. Offsets are of
// instructions; a block is split where one falls inside it.
struct Body {
  // The body's first instruction.
  usize c = 0;
  // The instruction where the walk takes over again: the select that copies
  // the candidate into the committed registers where the decision register
  // holds the commit value.
  usize j = 0;
  // The decision register (a VGPR) and the values of it that commit.
  u8 decision = 0;
  Commit commit;
  // The candidate registers the body reads, with their meanings.
  List<Output, 6> candidates;
  // The loads through the candidate pointers inside the body.
  List<Load, 12> loads;
};

// The query's t min: a constant, or a VGPR the walk does not write, which the
// walk's triangle test (the instruction at `test`, in W) compares t against:
// its value at E.
struct Tmin {
  bool in_register = false;
  f32 value = 0;
  u8 reg = 0;
  usize test = 0;
  static constexpr Tmin constant(f32 t) noexcept { return {false, t, 0, 0}; }
  static constexpr Tmin in_reg(u8 reg, usize test) noexcept { return {true, 0, reg, test}; }
};

// One query site of a program.
struct Site {
  usize entry = 0;
  usize exit = 0;
  // The node test inside W the walk starts at (the top level's in the 32-bit form).
  usize test = 0;
  // The 32-bit form: the bottom level's node test inside W. None: the 64-bit
  // form, one node test for both levels.
  std::optional<usize> bottom;
  // The ray as the node test names it: t max, origin x y z, direction x y z (VGPRs).
  std::array<u8, 7> ray{};
  // The s_load_dwordx4 of the structure view.
  usize view = 0;
  // The loads of the structure's root pointer outside W.
  List<usize, 4> roots;
  u32 flags = 0;
  u32 mask = 0;
  Tmin tmin;
  List<Output, 8> outputs;
  // The loads of committed fields after X. For a pair, those after both
  // sites, listed with the first.
  List<Load, 12> loads;
  std::optional<Body> body;
  // The other site of a pair (its place in the program): the two write the
  // same field registers, each under its own lanes.
  std::optional<usize> pair;

  // Whether the query's committed t is an output.
  [[nodiscard]] bool needs_t() const noexcept;
};

struct Entry {
  u64 hash = 0;
  List<Site, 8> sites;
};
[[nodiscard]] std::span<const Entry> table() noexcept;

// Programs in the table.
[[nodiscard]] usize programs() noexcept;
// Host structure views a program may query: the root SRVs kSlotRtas..+kRtasViews.
inline constexpr u8 kRtasViews = 4;
// The root SRV t<kSlotRtas + k> in the root CBV space: the host top-level
// structure for the structure view `k` of the program (view_slot).
inline constexpr u8 kSlotRtas = 248;
// The root UAV u<kSlotRtCounts>: four dwords per site at the site's ordinal
// times 4 (counter_site), where a site with a candidate body (diagnostics
// builds) counts lanes, candidates, commits and hits.
inline constexpr u8 kSlotRtCounts = 252;
// Dwords of that buffer.
inline constexpr u32 kRtCounts = 4 * 64;
// Spare VGPRs per site with a candidate body.
inline constexpr u8 kSpares = 16;
// The samples of the committed hits, in the kSlotRtCounts buffer from this dword.
inline constexpr u32 kSamplesAt = kRtCounts + 4;
inline constexpr u32 kSampleSites = 16;
inline constexpr u32 kSampleDwords = 16;
inline constexpr u32 kSamplesKept = 16;
inline constexpr u32 kSiteSamples = 1 + kSamplesKept * kSampleDwords;
// Dwords of the samples.
inline constexpr u32 kSamples = kSampleSites * kSiteSamples;
// RootType::Other code: see kSlotRtas.
inline constexpr u32 kUserRtas = 0x105;

// Of the site with ordinal `n` (its counters' place), for the host's report.
struct CounterSite {
  u64 hash = 0;
  usize place = 0;  // among the program's sites
  usize sites = 0;  // the program's number of sites
  usize entry = 0;  // the site's entry offset
  friend constexpr bool operator==(const CounterSite&, const CounterSite&) = default;
};
[[nodiscard]] std::optional<CounterSite> counter_site(usize n) noexcept;
// Whether the site with ordinal `n` has a candidate body.
[[nodiscard]] bool has_body(usize n) noexcept;
// Sites in the table, all programs.
[[nodiscard]] usize sites_listed() noexcept;
// Whether the program with this hash (as logs name it) has sites in the table.
[[nodiscard]] bool listed(u64 hash) noexcept;
// Whether the program with this hash has a site with a candidate body.
[[nodiscard]] bool has_bodies(u64 hash) noexcept;
// The place in the table (below programs()) of the program with this hash.
[[nodiscard]] std::optional<usize> program(u64 hash) noexcept;
// The hash of the program at place `k` in the table.
[[nodiscard]] std::optional<u64> program_hash(usize k) noexcept;
// The site with ordinal `n`.
[[nodiscard]] const Site* site(u32 n) noexcept;
// The structure view of the site with ordinal `n`: the place of its view load
// among the distinct view loads of its program's sites, in table order.
[[nodiscard]] std::optional<u32> view_slot(u32 n) noexcept;
// Whether root SRV `slot` is one of the host structures.
[[nodiscard]] constexpr bool is_rtas_slot(u8 slot) noexcept {
  return slot >= kSlotRtas && u32{slot} < u32{kSlotRtas} + kRtasViews;
}

// Of by_hash::rules_for: the sites of the program with this hash as plan
// finds them, every field, and in diagnostics builds the ordinal of its first
// site. Whether the program is listed.
bool feed(u64 hash, by_hash::Feed& f);

// What a synthetic instruction does.
enum class Kind : u8 {
  // The query, at E: writes the outputs (lanes in EXEC).
  Query,
  // At the program's start (a site with a candidate body): the spare
  // registers 0 in every lane.
  Init,
  // A site with a candidate body, at E: allocates the query and traces the
  // ray in the lanes in EXEC whose ray is valid; writes nothing.
  Trace,
  // At the loop head P: the proceed flag 1 where the query has a candidate
  // (only in lanes that traced), else 0, in every lane.
  Proceed,
  // At P', the edge into the body: the candidate registers and the
  // candidate's field registers.
  Candidate,
  // At J: CommitNonOpaqueTriangleHit where the decision register holds the
  // commit value, under J's guard.
  Commit,
  // At X', the edge out of the loop to X: the committed outputs and the
  // committed field registers.
  Committed,
};

// A site with a candidate body, among its spare registers: the proceed flag,
// then the candidate's field registers, then the committed hit's.
inline constexpr u8 kProceed = 0;
inline constexpr u8 kCandidateFields = 1;
inline constexpr u8 kCommittedFields = kCandidateFields + kFieldRegs;

// A synthetic instruction (Kind) of site `site` (ordinal), with the first of
// its spare registers and the first of the committed field registers it
// writes (its own, or for the second site of a pair the first site's).
struct Synthetic {
  Kind kind{};
  u32 site = 0;
  u8 spare = 0;
  u8 fields = 0;

  // The synthetic instruction `inst` is, if it is one.
  [[nodiscard]] static std::optional<Synthetic> of(const gfx10::Instruction& inst) noexcept;
  // The proceed flag of a site with a candidate body.
  [[nodiscard]] ir::Reg proceed() const noexcept;
  // The candidate's field registers.
  [[nodiscard]] std::vector<ir::Reg> candidate_fields() const;
  // The committed hit's field registers.
  [[nodiscard]] std::vector<ir::Reg> committed_fields() const;
  // Registers read and written (the IR's effects; a VGPR written is read
  // too, for the lanes that keep it).
  [[nodiscard]] std::pair<std::vector<ir::Reg>, std::vector<ir::Reg>> effects(u8 lanes) const;
  // ir::operand_reads: its reads without the old value of a register it only writes.
  [[nodiscard]] std::vector<ir::Reg> operand_reads(u8 lanes) const;
  // The instruction itself, at `offset` (values unset).
  [[nodiscard]] ir::Inst inst(usize offset, bool wave64) const;
};

// A body's instructions in the program as built: from C (block, index) up to
// J, which is not one of them.
struct Range {
  std::pair<usize, usize> c;
  std::pair<usize, usize> j;
  // The blocks holding body instructions (C's and J's among them).
  std::vector<bool> blocks;

  [[nodiscard]] bool contains(usize b, usize i) const noexcept {
    return blocks[b] && (b != c.first || i >= c.second) && (b != j.first || i < j.second);
  }
  // Whether the phis of block `b` are the body's: C's block is entered from the walk.
  [[nodiscard]] bool phis(usize b) const noexcept { return blocks[b] && b != c.first; }
};

// One site as plan verified it.
struct Planned {
  u32 ordinal = 0;
  const Site* site = nullptr;
  // The first of its spare registers.
  u8 spare = 0;
  // The first committed field register it writes: its own, or for the second
  // site of a pair the first site's.
  u8 fields = 0;
  // Its E and X blocks and its body, in the program as decoded.
  usize e = 0;
  usize x = 0;
  std::optional<Range> body;
  // The scalar register that keeps VCC from E to X'.
  std::optional<u8> vcc;

  [[nodiscard]] Synthetic synthetic(Kind kind) const noexcept { return {kind, ordinal, spare, fields}; }
};

// What plan verified: the sites to substitute.
struct Plan {
  std::vector<Planned> sites;

  // Sites substituted.
  [[nodiscard]] usize len() const noexcept { return sites.size(); }
  // How the sites are substituted, for the log line.
  [[nodiscard]] std::string_view mode() const noexcept;
};

// The sites of the program with this hash, checked against `p` (the program
// as decoded, without substitution, whose resources `native` describes): none
// when the program is not listed; otherwise the plan, or the name of the
// first check that failed.
[[nodiscard]] std::optional<std::expected<Plan, std::string>> plan(u64 hash, const NativeProgram& native,
                                                                   const ir::Program& p);
// plan for sites given: those of a program with this hash (which places their
// ordinals), checked against `p`. The table's entries go through this.
[[nodiscard]] std::expected<Plan, std::string> plan_sites(u64 hash, std::span<const Site> sites,
                                                          const NativeProgram& native, const ir::Program& p);

// `p` with the substitution plan verified on it, in SSA form anew.
[[nodiscard]] std::expected<ir::Program, ShaderError> apply(const Plan& plan, const ir::Program& p);

// `p`, the program in `c`, with its sites substituted when it is listed and
// every check passes; the outcome is logged by program.
[[nodiscard]] std::optional<ir::Program> substituted(const Container& c, const NativeProgram& native,
                                                     const ir::Program& p);

// What a failed plan says where the Rust panics (an index out of range on
// sites no table entry has).
inline constexpr std::string_view kPanicked = "panic";

// One line about program `hash` in the log (stderr).
void note(u64 hash, std::string_view what);

namespace detail {
// For tests, what the checks read of an instruction: the VGPRs whose old
// value it reads in the lanes it writes; its operands with those; whether it
// reads other lanes' registers (no per-lane resource loop proven) or makes a
// lane's value from other lanes'; the registers whose values its results
// carry as data (none: not an ALU instruction).
[[nodiscard]] std::vector<ir::Reg> old_reads(const ir::Inst& inst);
[[nodiscard]] std::vector<ir::Reg> reads_of(const ir::Program& p, const ir::Inst& inst);
[[nodiscard]] bool other_lanes(const ir::Inst& inst);
[[nodiscard]] bool across_lanes(const ir::Inst& inst);
[[nodiscard]] std::optional<std::vector<ir::Reg>> data_sources(const ir::Inst& inst);
// Whether every per-lane resource loop proven on `p` is proven on `q`, `p`
// with its sites substituted.
[[nodiscard]] bool loops_kept(const NativeProgram& native, const ir::Program& p, const ir::Program& q);
}  // namespace detail

}  // namespace larp::shader::emit::sites
