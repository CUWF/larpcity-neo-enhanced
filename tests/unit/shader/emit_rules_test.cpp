// emit/by_hash.h, emit/emit.h and the table of emit/sites.h on small cases:
// the tables' own keys, the digest of the rules that apply to a program, the
// switches' values, and a site's synthetic instructions. The modules as a
// whole are checked against the Rust by `refdiff emit by-hash`.
#include <algorithm>
#include <vector>

#include "check.h"
#include "larp/shader/emit/by_hash.h"
#include "larp/shader/emit/emit.h"
#include "larp/shader/emit/sites.h"

using namespace larp;
namespace bh = larp::shader::emit::by_hash;
namespace em = larp::shader::emit;
namespace si = larp::shader::emit::sites;
namespace ir = larp::shader::ir;

TEST(emit_by_hash_tables) {
  REQUIRE(!bh::codes().empty() && !bh::table().empty() && !bh::whole().empty());
  // Every rule replaces whole words inside its program's code, with no more words than the stretch holds.
  for (const bh::Code& c : bh::codes()) {
    CHECK(c.from % 4 == 0 && c.to % 4 == 0 && c.from < c.to && c.to <= c.len);
    CHECK(c.words.size() * 4 <= c.to - c.from);
  }
  for (const bh::Row& r : bh::table()) {
    CHECK(bh::rules_of(r.key) == r.rules);
    CHECK(r.rules != bh::Rules{});
  }
  for (const bh::Whole& w : bh::whole()) CHECK(bh::rule_of(w.hash) == w.rule);
  for (const bh::OwnBarriers& o : bh::own_barriers()) CHECK(bh::lowering_of(o.hash).own_barriers == o.dwords);
  CHECK(bh::rules_of(std::nullopt) == bh::Rules{} && bh::rules_of(1) == bh::Rules{});
  CHECK(!bh::rule_of(1) && bh::lowering_of(1) == bh::Lowering{} && !bh::idle_lds_reads_of(1) && !bh::stripped_gone_of(1));
  // FNV-1a.
  CHECK(bh::code_key({}) == 0xcbf2'9ce4'8422'2325ull);
  const u8 a[1] = {'a'};
  CHECK(bh::code_key(a) == 0xaf63'dc4c'8601'ec8cull);
}

TEST(emit_by_hash_entered) {
  CHECK(bh::current() == bh::Rules{} && bh::current_hash() == 0 && bh::current_lowering() == bh::Lowering{});
  {
    const bh::Row& row = bh::table().front();
    const bh::Entered a(row.rules);
    const bh::EnteredHash b(42);
    CHECK(bh::current() == row.rules && bh::current_hash() == 42);
    {
      const bh::Entered c(bh::Rules{});
      const bh::EnteredHash d(7);
      CHECK(bh::current() == bh::Rules{} && bh::current_hash() == 7);
    }
    CHECK(bh::current() == row.rules && bh::current_hash() == 42);
  }
  CHECK(bh::current() == bh::Rules{} && bh::current_hash() == 0);
}

TEST(emit_rules_for) {
  // Not a container, and a program no table names: no rules.
  const u8 junk[4] = {1, 2, 3, 4};
  CHECK(em::by_hash::rules_for(junk) == bh::kNoRules);
  CHECK(bh::detail::rules_for_keyed(nullptr, std::nullopt, 1) == bh::kNoRules);
  // Each table's entry gives a digest of its own.
  std::vector<std::array<u8, 32>> seen;
  const auto fresh = [&](const std::array<u8, 32>& d) {
    const bool is = d != bh::kNoRules && std::ranges::find(seen, d) == seen.end();
    seen.push_back(d);
    return is;
  };
  for (const bh::Row& r : bh::table()) CHECK(fresh(bh::detail::rules_for_keyed(nullptr, r.key, 1)));
  // (the digest is of the rule, not of the hash: programs with one rule share it)
  for (const bh::Whole& w : bh::whole()) CHECK(bh::detail::rules_for_keyed(nullptr, std::nullopt, w.hash) != bh::kNoRules);
  for (usize k = 0; k < si::programs(); ++k)
    CHECK(fresh(bh::detail::rules_for_keyed(nullptr, std::nullopt, *si::program_hash(k))));
}

TEST(emit_switch_values) {
  CHECK(em::parse_shader_opt(std::nullopt) == em::kOptAll);
  CHECK(em::parse_shader_opt("0") == 0 && em::parse_shader_opt(" 0x5 ") == 5 && em::parse_shader_opt("0x7f") == 0x7f);
  CHECK(em::parse_shader_opt("zz") == em::kOptAll);
  CHECK(em::parse_loop_limit(std::nullopt) == em::kDefaultLoopLimit);
  CHECK(em::parse_loop_limit("4096") == 4096 && em::parse_loop_limit("x") == em::kDefaultLoopLimit);
  em::set_host_max_wave(64);
  CHECK(!em::host_uses_wave32());
  em::set_host_max_wave(32);
  CHECK(em::host_uses_wave32());
  CHECK(!em::with_lane_pairs([] { return em::host_uses_wave32(); }));
  CHECK(em::host_uses_wave32());
  em::set_host_max_wave(0);
  // The library's sources, in path order, without the tables of the rules by hash.
  const auto sources = larp::shader::sources();
  REQUIRE(sources.size() > 20);
  for (usize i = 0; i < sources.size(); ++i) {
    CHECK(!sources[i].text.empty());
    CHECK(i == 0 || sources[i - 1].path < sources[i].path);
    CHECK(sources[i].path.find("_table") == std::string_view::npos);
  }
}

TEST(emit_sites_table) {
  REQUIRE(si::programs() == si::table().size() && si::sites_listed() > 0);
  usize n = 0;
  for (usize k = 0; k < si::programs(); ++k) {
    const si::Entry& e = si::table()[k];
    CHECK(si::listed(e.hash) && si::program(e.hash) == k && si::program_hash(k) == e.hash);
    for (const si::Site& s : e.sites) {
      REQUIRE(si::site(static_cast<u32>(n)) != nullptr);
      CHECK(si::site(static_cast<u32>(n))->entry == s.entry);
      CHECK(si::has_body(n) == s.body.has_value());
      ++n;
    }
  }
  CHECK(n == si::sites_listed() && si::site(static_cast<u32>(n)) == nullptr && !si::listed(1));
  // A synthetic instruction is told from its words, and reads its site's ray.
  const si::Synthetic s{si::Kind::Query, 0, 64, 70};
  const ir::Inst inst = s.inst(0x40, false);
  const auto back = si::Synthetic::of(inst.machine);
  REQUIRE(back.has_value());
  CHECK(back->kind == si::Kind::Query && back->site == 0 && back->spare == 64 && back->fields == 70);
  const auto [reads, writes] = s.effects(1);
  for (const u8 r : si::table()[0].sites[0].ray) CHECK(std::ranges::find(reads, ir::Reg::v(r)) != reads.end());
  CHECK(!writes.empty());
}
