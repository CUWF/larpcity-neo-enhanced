// emit/sites.rs, its first part: the table, what is asked of it, the
// synthetic instructions and the table's part of by_hash::rules_for. The
// checks and the substitution are sites_plan.cpp.
#include "larp/shader/emit/sites.h"

#include <algorithm>
#include <bit>
#include <cstdio>

#include "sites_impl.h"

namespace larp::shader::emit::sites {

using ir::Reg;

namespace {

#include "sites_table.inc"

// The `v_nop` word and the mark after it: an instruction of ours, never decoded from code.
constexpr u32 kVnop = 0x7E00'0000;
constexpr u32 kMark = 0x5254'4851;

constexpr Kind kKinds[7] = {
    Kind::Query, Kind::Init, Kind::Trace, Kind::Proceed, Kind::Candidate, Kind::Commit, Kind::Committed,
};

// The ordinal of the first site of the program with this hash.
u32 first_ordinal_in_table(u64 hash) noexcept {
  u32 n = 0;
  for (const Entry& e : kTable) {
    if (e.hash == hash) break;
    n += static_cast<u32>(e.sites.size());
  }
  return n;
}

void feed_site(by_hash::Feed& f, const Site& s) {
  const auto at = [](by_hash::Feed& g, const std::optional<usize>& where) {
    if (where) {
      g.u64_(1);
      g.usize_(*where);
    } else {
      g.u64_(0);
    }
  };
  const auto meaning = [](Meaning m) -> u64 {
    switch (m) {
      case Meaning::Hit: return 0;
      case Meaning::Instance: return 1;
      case Meaning::Zero: return 2;
      case Meaning::CommittedTOrEntry: return 3;
      case Meaning::T: return 4;
      case Meaning::HitKind: return 5;
      case Meaning::BaryI: return 6;
      case Meaning::BaryJ: return 7;
    }
    return 0;
  };
  const auto field = [](Field x) -> u64 {
    switch (x) {
      case Field::InstanceId: return 0;
      case Field::Contribution: return 1;
      case Field::Base: return 2;
      case Field::InstanceIndex: return 3;
      case Field::Geometry: return 4;
      case Field::Primitive: return 5;
    }
    return 0;
  };
  const auto outputs = [&](by_hash::Feed& g, const Output& o) {
    g.u8_(o.reg);
    g.u64_(meaning(o.meaning));
  };
  const auto loads = [&](by_hash::Feed& g, const Load& l) {
    g.usize_(l.at);
    g.u64_(field(l.field));
  };
  f.usize_(s.entry);
  f.usize_(s.exit);
  f.usize_(s.test);
  at(f, s.bottom);
  f.list(std::span<const u8>(s.ray), [](by_hash::Feed& g, const u8& r) { g.u8_(r); });
  f.usize_(s.view);
  f.list(s.roots.span(), [](by_hash::Feed& g, const usize& r) { g.usize_(r); });
  f.u32_(s.flags);
  f.u32_(s.mask);
  if (s.tmin.in_register) {
    f.u64_(1);
    f.u8_(s.tmin.reg);
    f.usize_(s.tmin.test);
  } else {
    f.u64_(0);
    f.u32_(std::bit_cast<u32>(s.tmin.value));
  }
  f.list(s.outputs.span(), outputs);
  f.list(s.loads.span(), loads);
  if (s.body) {
    const Body& b = *s.body;
    f.u64_(1);
    f.usize_(b.c);
    f.usize_(b.j);
    f.u8_(b.decision);
    f.u64_(b.commit.kind == Commit::Eq ? 0 : 1);
    f.u32_(b.commit.value);
    f.list(b.candidates.span(), outputs);
    f.list(b.loads.span(), loads);
  } else {
    f.u64_(0);
  }
  at(f, s.pair);
}

u8 add8(u32 a, u32 b) noexcept { return static_cast<u8>(a + b); }

// The spare registers (kSpares from `spare`): the proceed flag and the
// candidate's fields, then the committed hit's.
std::vector<Reg> spares(const Synthetic& s) {
  std::vector<Reg> out;
  for (u8 k = 0; k < kSpares; ++k) out.push_back(Reg::v(add8(s.spare, k)));
  return out;
}

void append(std::vector<Reg>& to, const std::vector<Reg>& from) { to.insert(to.end(), from.begin(), from.end()); }

std::vector<Reg> exec(u8 lanes) {
  std::vector<Reg> out;
  for (u8 i = 0; i < lanes; ++i) out.push_back(Reg::s(add8(ir::kExec, i)));
  return out;
}

}  // namespace

std::string_view name(Meaning m) noexcept {
  switch (m) {
    case Meaning::Hit: return "Hit";
    case Meaning::Instance: return "Instance";
    case Meaning::Zero: return "Zero";
    case Meaning::CommittedTOrEntry: return "CommittedTOrEntry";
    case Meaning::T: return "T";
    case Meaning::HitKind: return "HitKind";
    case Meaning::BaryI: return "BaryI";
    case Meaning::BaryJ: return "BaryJ";
  }
  return "";
}

std::string_view name(Field f) noexcept {
  switch (f) {
    case Field::InstanceId: return "InstanceId";
    case Field::Contribution: return "Contribution";
    case Field::Base: return "Base";
    case Field::InstanceIndex: return "InstanceIndex";
    case Field::Geometry: return "Geometry";
    case Field::Primitive: return "Primitive";
  }
  return "";
}

bool Site::needs_t() const noexcept {
  return std::ranges::any_of(outputs, [](const Output& o) { return o.meaning == Meaning::CommittedTOrEntry; });
}

namespace impl {

std::vector<Reg> dedup(const std::vector<Reg>& regs) {
  std::vector<Reg> out;
  out.reserve(regs.size());
  for (const Reg r : regs)
    if (std::ranges::find(out, r) == out.end()) out.push_back(r);
  return out;
}

std::optional<Meaning> meaning(const Site& s, Reg r) noexcept {
  if (!r.is_v()) return std::nullopt;
  for (const Output& o : s.outputs)
    if (o.reg == r.n()) return o.meaning;
  return std::nullopt;
}

bool candidate(const Site& s, Reg r) noexcept {
  if (!r.is_v() || !s.body) return false;
  return std::ranges::any_of(s.body->candidates, [&](const Output& c) { return c.reg == r.n(); });
}

std::vector<Reg> ray_inputs(const Site& s) {
  std::vector<Reg> regs;
  for (const u8 r : s.ray) regs.push_back(Reg::v(r));
  if (s.tmin.in_register) regs.push_back(Reg::v(s.tmin.reg));
  return dedup(regs);
}

std::vector<Reg> entry_outputs(const Site& s) {
  std::vector<Reg> regs;
  for (const Output& o : s.outputs)
    if (reads_entry(o.meaning)) regs.push_back(Reg::v(o.reg));
  return regs;
}

std::vector<Reg> inputs(const Site& s) {
  std::vector<Reg> regs = ray_inputs(s);
  append(regs, entry_outputs(s));
  return dedup(regs);
}

std::vector<usize> program_views(std::span<const Site> sites) {
  std::vector<usize> views;
  for (const Site& s : sites)
    if (std::ranges::find(views, s.view) == views.end()) views.push_back(s.view);
  return views;
}

u32 first_ordinal(u64 hash) noexcept { return first_ordinal_in_table(hash); }

}  // namespace impl

std::span<const Entry> table() noexcept { return kTable; }
usize programs() noexcept { return std::size(kTable); }

std::optional<CounterSite> counter_site(usize n) noexcept {
  for (const Entry& e : kTable) {
    if (n < e.sites.size()) return CounterSite{e.hash, n, e.sites.size(), e.sites[n].entry};
    n -= e.sites.size();
  }
  return std::nullopt;
}

bool has_body(usize n) noexcept {
  // (the Rust takes the ordinal as a u32)
  const Site* s = site(static_cast<u32>(n));
  return s && s->body.has_value();
}

usize sites_listed() noexcept {
  usize n = 0;
  for (const Entry& e : kTable) n += e.sites.size();
  return n;
}

bool listed(u64 hash) noexcept {
  return std::ranges::any_of(kTable, [&](const Entry& e) { return e.hash == hash; });
}

bool has_bodies(u64 hash) noexcept {
  return std::ranges::any_of(kTable, [&](const Entry& e) {
    return e.hash == hash && std::ranges::any_of(e.sites, [](const Site& s) { return s.body.has_value(); });
  });
}

std::optional<usize> program(u64 hash) noexcept {
  for (usize k = 0; k < std::size(kTable); ++k)
    if (kTable[k].hash == hash) return k;
  return std::nullopt;
}

std::optional<u64> program_hash(usize k) noexcept {
  if (k >= std::size(kTable)) return std::nullopt;
  return kTable[k].hash;
}

const Site* site(u32 n) noexcept {
  usize at = n;
  for (const Entry& e : kTable) {
    if (at < e.sites.size()) return &e.sites[at];
    at -= e.sites.size();
  }
  return nullptr;
}

std::optional<u32> view_slot(u32 n) noexcept {
  u32 first = 0;
  for (const Entry& e : kTable) {
    const u32 len = static_cast<u32>(e.sites.size());
    if (n < first + len) {
      const std::vector<usize> views = impl::program_views(e.sites.span());
      const auto it = std::ranges::find(views, e.sites[n - first].view);
      if (it == views.end()) return std::nullopt;
      return static_cast<u32>(it - views.begin());
    }
    first += len;
  }
  return std::nullopt;
}

bool feed(u64 hash, by_hash::Feed& f) {
  for (const Entry& e : kTable) {
    if (e.hash != hash) continue;
    f.u64_(7);
    f.list(e.sites.span(), feed_site);
    if (counted()) f.u32_(impl::first_ordinal(hash));
    return true;
  }
  return false;
}

std::optional<Synthetic> Synthetic::of(const gfx10::Instruction& inst) noexcept {
  const auto& w = inst.words;
  if (w.size() != 6 || w[0] != kVnop || w[1] != kMark) return std::nullopt;
  if (w[2] >= std::size(kKinds)) return std::nullopt;
  return Synthetic{kKinds[w[2]], w[3], static_cast<u8>(w[4]), static_cast<u8>(w[5])};
}

Reg Synthetic::proceed() const noexcept { return Reg::v(add8(spare, kProceed)); }

std::vector<Reg> Synthetic::candidate_fields() const {
  std::vector<Reg> out;
  for (u8 k = 0; k < kFieldRegs; ++k) out.push_back(Reg::v(add8(u32{spare} + kCandidateFields, k)));
  return out;
}

std::vector<Reg> Synthetic::committed_fields() const {
  std::vector<Reg> out;
  for (u8 k = 0; k < kFieldRegs; ++k) out.push_back(Reg::v(add8(fields, k)));
  return out;
}

std::pair<std::vector<Reg>, std::vector<Reg>> Synthetic::effects(u8 lanes) const {
  const Site* s = sites::site(site);
  if (!s) return {};
  std::vector<Reg> outputs;
  for (const Output& o : s->outputs) outputs.push_back(Reg::v(o.reg));
  std::vector<Reg> candidates;
  if (s->body)
    for (const Output& c : s->body->candidates) candidates.push_back(Reg::v(c.reg));
  append(candidates, candidate_fields());
  std::vector<Reg> committed = outputs;
  append(committed, committed_fields());
  const auto reads_and = [&](const std::vector<Reg>& w) {
    std::vector<Reg> r = operand_reads(lanes);
    append(r, w);
    return r;
  };
  std::vector<Reg> reads, writes;
  switch (kind) {
    case Kind::Query:
      reads = reads_and(outputs);
      writes = outputs;
      break;
    // (at the program's start, in every lane: nothing to keep)
    case Kind::Init: writes = spares(*this); break;
    case Kind::Trace:
    case Kind::Commit: reads = operand_reads(lanes); break;
    case Kind::Proceed:
      reads = reads_and({proceed()});
      writes = {proceed()};
      break;
    case Kind::Candidate:
      reads = reads_and(candidates);
      writes = candidates;
      break;
    case Kind::Committed:
      reads = reads_and(committed);
      writes = committed;
      break;
  }
  return {impl::dedup(reads), std::move(writes)};
}

std::vector<Reg> Synthetic::operand_reads(u8 lanes) const {
  const Site* s = sites::site(site);
  if (!s) return {};
  const auto with_exec = [&](std::vector<Reg> regs) {
    append(regs, exec(lanes));
    return impl::dedup(regs);
  };
  switch (kind) {
    case Kind::Query: return with_exec(impl::inputs(*s));
    case Kind::Init: return {};
    case Kind::Trace: return with_exec(impl::ray_inputs(*s));
    case Kind::Proceed:
    case Kind::Candidate: return exec(lanes);
    case Kind::Commit: {
      std::vector<Reg> regs;
      if (s->body) regs.push_back(Reg::v(s->body->decision));
      return with_exec(std::move(regs));
    }
    case Kind::Committed: return with_exec(impl::entry_outputs(*s));
  }
  return {};
}

ir::Inst Synthetic::inst(usize offset, bool wave64) const {
  u32 k = 0;
  while (kKinds[k] != kind) ++k;
  gfx10::Instruction machine{offset, gfx10::Encoding::Vop1, 0, {kVnop, kMark, k, site, u32{spare}, u32{fields}}};
  gfx10::Fields decoded = gfx10::decode_fields(machine, wave64);
  auto [reads, writes] = effects(static_cast<u8>(1 + (wave64 ? 1 : 0)));
  ir::Inst out{std::move(machine), std::move(decoded), {}, {}};
  for (const Reg r : reads) out.reads.emplace_back(r, ir::kNone);
  for (const Reg w : writes) out.writes.emplace_back(w, ir::kNone);
  return out;
}

std::string_view Plan::mode() const noexcept {
  if (counted() && std::ranges::any_of(sites, [](const Planned& s) { return s.site->body.has_value(); }))
    return "in place of the walks (with candidate bodies; counted)";
  return "in place of the walks";
}

void note(u64 hash, std::string_view what) {
  std::fprintf(stderr, "RT-HOST %016llx: %.*s\n", static_cast<unsigned long long>(hash), static_cast<int>(what.size()),
               what.data());
}

}  // namespace larp::shader::emit::sites
