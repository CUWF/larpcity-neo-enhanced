// `refdiff emit bitcode|container|sampler|pairs <n>` and `refdiff emit validator`:
// larp-shader's emit leaf modules on cases both harnesses draw from the same
// splitmix64 stream (one stream per case); the C++ half of the Rust
// harness's bitcode_cases.rs, line for line.
//
// bitcode: a random module (types, constants, globals, `dx.op` functions,
// blocks with phis and every instruction, metadata), mostly well formed;
// `chaos` cases add calls the Rust panics on, `cross` cases read values of
// other blocks (a forward reference panics when the module is written).
// Printed: a few values with their types, the bitcode's length and
// blake3-128, and the same after single_latches; `panic` where the Rust
// panics.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/hash.h"
#include "larp/shader/emit/bitcode.h"
#include "larp/shader/emit/container.h"
#include "larp/shader/emit/counted.h"
#include "larp/shader/emit/sampler.h"
#include "larp/shader/emit/threading.h"
#include "larp/shader/emit/validator.h"
#include "larp/shader/emit/wave.h"

using namespace larp;
namespace bc = larp::shader::emit::bitcode;
namespace ct = larp::shader::emit::container;
using bc::V;

namespace {
struct Mix {
  u64 s = 0;
  u64 next() {
    u64 z = (s += 0x9e37'79b9'7f4a'7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58'476d'1ce4'e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d0'49bb'1331'11ebull;
    return z ^ (z >> 31);
  }
  u64 below(u64 n) { return next() % n; }
};

std::string hex(std::span<const u8> b) {
  const auto h = to_hex(blake3_128(b));
  return std::string(h.data(), h.size());
}

enum class K : u8 { I1, I32, F32, P, Agg, Void };

constexpr bc::Bin kBins[12] = {bc::Bin::Add,  bc::Bin::Sub, bc::Bin::Mul,  bc::Bin::UDiv, bc::Bin::SDiv, bc::Bin::URem,
                               bc::Bin::Shl,  bc::Bin::LShr, bc::Bin::AShr, bc::Bin::And,  bc::Bin::Or,   bc::Bin::Xor};
constexpr bc::Rmw kRmws[10] = {bc::Rmw::Xchg, bc::Rmw::Add, bc::Rmw::Sub, bc::Rmw::And,  bc::Rmw::Or,
                               bc::Rmw::Xor,  bc::Rmw::Max, bc::Rmw::Min, bc::Rmw::UMax, bc::Rmw::UMin};
constexpr const char* kNames[8] = {"dx.version", "dx.shaderModel", "dx.entryPoints", "main",
                                   "",           "llvm.ident",     "dx.resources",   "a.b-c_d 0123456789"};
constexpr const char* kGlobals[2] = {"shared", "table.0"};

struct Gen {
  Mix m;
  bc::Module md;
  // What the block being built may read: constants, the entry block's
  // values, its own.
  std::vector<std::pair<V, K>> vals;
  std::vector<std::pair<V, K>> all;
  bool cross = false;
  bool chaos = false;
  bc::Ty i1, i32t, f, arr;
  std::vector<V> globals;
  // Declared `dx.op` functions with their signature (1-5).
  std::vector<std::pair<V, u64>> funcs;

  u64 below(u64 n) { return m.below(n); }
  void add(V v, K k) {
    vals.emplace_back(v, k);
    all.emplace_back(v, k);
  }
  [[nodiscard]] bool has(K k) const {
    for (const auto& x : vals)
      if (x.second == k) return true;
    return false;
  }
  V pick(K k) {
    const bool from_all = cross && below(8) == 0;
    std::vector<V> c;
    for (const auto& x : from_all ? all : vals)
      if (x.second == k) c.push_back(x.first);
    if (c.empty()) return V::constant(0);
    return c[m.below(c.size())];
  }

  void arith(usize b) {
    if (below(4) == 0) {
      const bc::Bin op = kBins[below(3)];
      const V x = pick(K::F32);
      const V y = pick(K::F32);
      add(md.bin(b, op, x, y), K::F32);
    } else {
      const bc::Bin op = kBins[below(12)];
      const V x = pick(K::I32);
      const V y = pick(K::I32);
      add(md.bin(b, op, x, y), K::I32);
    }
  }

  void cast(usize b) {
    K from = K::I1;
    bc::Cast op = bc::Cast::SExt;
    bc::Ty to = i32t;
    K k = K::I32;
    switch (below(7)) {
      case 0:
        op = bc::Cast::ZExt;
        break;
      case 1:
        from = K::I32, op = bc::Cast::Bitcast, to = f, k = K::F32;
        break;
      case 2:
        from = K::F32, op = bc::Cast::Bitcast;
        break;
      case 3:
        from = K::I32, op = bc::Cast::Trunc, to = i1, k = K::I1;
        break;
      case 4:
        from = K::I32, op = below(2) == 0 ? bc::Cast::UiToFp : bc::Cast::SiToFp, to = f, k = K::F32;
        break;
      case 5:
        from = K::F32, op = below(2) == 0 ? bc::Cast::FpToUi : bc::Cast::FpToSi;
        break;
      default:
        break;
    }
    const V x = pick(from);
    add(md.cast(b, op, x, to), k);
  }

  void cmp(usize b) {
    u64 p = 0;
    K k = K::I32;
    if (below(2) == 0) {
      p = 32 + below(10);
    } else {
      p = 1 + below(14);
      k = K::F32;
    }
    const V x = pick(k);
    const V y = pick(k);
    add(md.cmp(b, static_cast<u8>(p), x, y), K::I1);
  }

  void select(usize b) {
    static constexpr K kKinds[3] = {K::I32, K::F32, K::I1};
    const K k = kKinds[below(3)];
    const V c = pick(K::I1);
    const V t = pick(k);
    const V e = pick(k);
    add(md.select(b, c, t, e), k);
  }

  void call(usize b) {
    if (funcs.empty()) return arith(b);
    const auto [fn, sig] = funcs[m.below(funcs.size())];
    std::vector<K> params;
    K ret = K::I1;
    switch (sig) {
      case 1:
        params = {K::I32, K::I32}, ret = K::I32;
        break;
      case 2:
        params = {K::I32}, ret = K::F32;
        break;
      case 3:
        params = {K::I32, K::F32}, ret = K::Void;
        break;
      case 4:
        params = {K::I32, K::I32}, ret = K::Agg;
        break;
      default:
        params = {K::I32, K::I1};
        break;
    }
    std::vector<V> args;
    for (const K k : params) args.push_back(pick(k));
    const V v = md.call(b, fn, std::move(args));
    if (ret == K::Void) {
      all.emplace_back(v, K::Void);
    } else {
      add(v, ret);
    }
  }

  void extract(usize b) {
    if (!has(K::Agg)) return arith(b);
    const V a = pick(K::Agg);
    const u32 index = static_cast<u32>(below(5));
    add(md.extract(b, a, index), K::I32);
  }

  void memory(usize b, u64 r) {
    if (globals.empty()) return arith(b);
    if (r == 11 || !has(K::P)) {
      const V g = globals[m.below(globals.size())];
      const V index = pick(K::I32);
      return add(md.element(b, g, index), K::P);
    }
    const V p = pick(K::P);
    if (r == 12) {
      add(md.load(b, p), K::I32);
    } else if (r == 13) {
      const V x = pick(K::I32);
      md.store(b, p, x);
    } else if (r == 14) {
      const bc::Rmw op = kRmws[below(10)];
      const V x = pick(K::I32);
      add(md.atomic(b, op, p, x), K::I32);
    } else {
      const V e = pick(K::I32);
      const V n = pick(K::I32);
      add(md.cmpxchg(b, p, e, n), K::I32);
    }
  }

  // A call the lowering never makes; most fail, here or in `write`.
  void chaos_op(usize b) {
    switch (below(12)) {
      case 0: {
        const V v = pick(K::I32);
        md.load(b, v);
        break;
      }
      case 1: {
        const V v = pick(K::I32);
        md.extract(b, v, 0);
        break;
      }
      case 2: {
        const V c = pick(K::I32);
        md.call(b, c, {});
        break;
      }
      case 3: {
        const V a = pick(K::I32);
        md.bin(b, bc::Bin::Add, V::inst(100'000), a);
        break;
      }
      case 4:
        add(md.cast(b, bc::Cast::Bitcast, V::inst(100'000), f), K::F32);
        break;
      case 5:
        add(md.cast(b, bc::Cast::Bitcast, V::constant(100'000), f), K::F32);
        break;
      case 6:
        add(md.cast(b, bc::Cast::Bitcast, V::global(0), i32t), K::I32);
        break;
      case 7: {
        const V v = pick(K::I32);
        md.aggregate(arr, std::array{v});
        break;
      }
      case 8:
        if (has(K::Agg)) {
          const V a = pick(K::Agg);
          md.extract(b, a, 7);
        }
        break;
      case 9: {
        const V v = pick(K::I32);
        const V x = pick(K::I32);
        md.set_phi(v, {{x, b}});
        break;
      }
      case 10:
        md.terminate(99, bc::Term::ret());
        break;
      default: {
        std::vector<V> voids;
        for (const auto& x : all)
          if (x.second == K::Void) voids.push_back(x.first);
        if (!voids.empty()) {
          const V x = voids[m.below(voids.size())];
          const V a = pick(K::I32);
          add(md.bin(b, bc::Bin::Add, a, x), K::I32);
        }
        break;
      }
    }
  }

  void op(usize b) {
    if (chaos && below(12) == 0) return chaos_op(b);
    const u64 r = below(16);
    if (r <= 3) return arith(b);
    if (r == 4) return cast(b);
    if (r <= 6) return cmp(b);
    if (r == 7) return select(b);
    if (r <= 9) return call(b);
    if (r == 10) return extract(b);
    memory(b, r);
  }
};

std::string fmt_v(V v) {
  static constexpr const char* kKind[4] = {"Global", "Func", "Const", "Inst"};
  return std::string(kKind[v.kind]) + "(" + std::to_string(v.index) + ")";
}

std::string written(const bc::Module& md) {
  const auto b = md.write();
  if (!b) return "panic";
  return std::to_string(b->size()) + ":" + hex(*b);
}

// Builds the case's module; its summary.
std::string build(Gen& g) {
  if (g.below(2) == 0) g.md.void_ty();
  if (g.below(3) == 0) {
    g.md.double_ty();
    g.md.int_ty(64);
    g.md.int_ty(16);
  }
  const bc::Ty i8t = g.md.int_ty(8);
  const bc::Ty void_t = g.md.void_ty();
  const u32 n_arr = 1 + static_cast<u32>(g.below(8));
  g.arr = g.md.array(n_arr, g.i32t);
  const bc::Ty i32t = g.i32t;
  const bc::Ty ret = g.md.named_struct("dx.types.ResRet.i32", std::vector<bc::Ty>(5, i32t));
  const bc::Ty p8 = g.md.ptr(i8t);
  g.md.named_struct("dx.types.Handle", {p8});
  const bc::Ty main_ty = g.md.func_ty(void_t, {});
  const bool main_first = g.below(2) == 0;
  if (main_first) g.md.function("main", main_ty, std::nullopt, true);
  std::vector<V> with_ptr;
  for (u64 sig = 1; sig <= 5; ++sig) {
    if (g.below(4) == 0) continue;
    const char* name = "dx.op.e";
    bc::Ty ty;
    switch (sig) {
      case 1:
        name = "dx.op.a", ty = g.md.func_ty(i32t, {i32t, i32t});
        break;
      case 2:
        name = "dx.op.b", ty = g.md.func_ty(g.f, {i32t});
        break;
      case 3:
        name = "dx.op.c", ty = g.md.func_ty(void_t, {i32t, g.f});
        break;
      case 4:
        name = "dx.op.d", ty = g.md.func_ty(ret, {i32t, i32t});
        break;
      default:
        ty = g.md.func_ty(g.i1, {i32t, g.i1});
        break;
    }
    static constexpr std::optional<bc::Attr> kAttrs[5] = {std::nullopt, bc::Attr::ReadNone, bc::Attr::NoUnwind,
                                                          bc::Attr::ReadOnly, bc::Attr::NoDuplicate};
    const std::optional<bc::Attr> attr = kAttrs[g.below(5)];
    const V v = g.md.function(name, ty, attr, false);
    if (g.below(8) != 0) {
      g.md.ptr(ty);
      with_ptr.push_back(v);
    }
    g.funcs.emplace_back(v, sig);
  }
  if (g.below(6) == 0) g.md.function("dx.op.a", main_ty, bc::Attr::NoUnwind, false);
  if (!main_first) g.md.function("main", main_ty, std::nullopt, true);

  const u64 nk = 2 + g.below(6);
  for (u64 i = 0; i < nk; ++i) {
    const u32 x = g.below(2) == 0 ? static_cast<u32>(g.below(6)) : static_cast<u32>(g.m.next());
    g.add(g.md.i32_const(x), K::I32);
  }
  const u64 nf = 1 + g.below(3);
  for (u64 i = 0; i < nf; ++i) {
    const u32 x = static_cast<u32>(g.m.next());
    g.add(g.md.f32_const(x), K::F32);
  }
  g.add(g.md.bool_const(false), K::I1);
  g.add(g.md.bool_const(true), K::I1);
  if (g.below(3) == 0) g.add(g.md.undef(i32t), K::I32);
  if (g.below(3) == 0) g.add(g.md.undef(g.f), K::F32);
  if (g.below(4) == 0) {
    const i64 x = static_cast<i64>(g.m.next());
    g.add(g.md.int_const(i32t, x), K::I32);
  }
  if (g.below(4) == 0) {
    const u8 x = static_cast<u8>(g.m.next());
    g.md.i8_const(x);
  }
  if (g.below(8) == 0) g.add(g.md.int_const(g.i1, std::numeric_limits<i64>::min()), K::I1);

  const usize ng = g.below(3);
  for (usize gi = 0; gi < ng; ++gi) {
    if (g.below(2) == 0) {
      const u32 space = static_cast<u32>(g.below(3));
      g.globals.push_back(g.md.global(kGlobals[gi], g.arr, space));
    } else {
      std::vector<V> fields;
      for (u32 i = 0; i < n_arr; ++i) {
        const u32 x = static_cast<u32>(g.below(100));
        fields.push_back(g.md.i32_const(x));
      }
      const V a = g.md.aggregate(g.arr, fields);
      g.globals.push_back(g.md.constant_global(kGlobals[gi], a));
    }
  }

  const usize nb = 1 + g.below(7);
  for (usize b = 0; b < nb; ++b) g.md.new_block();
  usize keep = g.vals.size();
  struct Phi {
    usize block;
    V v;
    K k;
  };
  std::vector<Phi> phis;
  // Per block: where it goes.
  std::vector<std::vector<usize>> terms(nb);
  for (usize b = 0; b < nb; ++b) {
    g.vals.resize(keep);
    const bool empty = b > 0 && g.below(4) == 0;
    if (!empty) {
      const u64 np = g.below(3);
      for (u64 i = 0; i < np; ++i) {
        static constexpr K kKinds[4] = {K::I32, K::I32, K::I1, K::F32};
        const K k = kKinds[g.below(4)];
        const bc::Ty ty = k == K::I32 ? g.i32t : k == K::I1 ? g.i1 : g.f;
        const V v = g.md.phi(b, ty);
        g.add(v, k);
        phis.push_back({b, v, k});
      }
      const u64 n = g.below(7) + (b == 0 ? 1 : 0);
      for (u64 i = 0; i < n; ++i) g.op(b);
    }
    if (b == 0) keep = g.vals.size();
    if (g.chaos && g.below(10) == 0) continue;
    const auto any = [&] { return static_cast<usize>(g.below(nb)); };
    const u64 r = g.below(20);
    bc::Term t = bc::Term::ret();
    const auto cond = [&](bool next_first) {
      const V c = g.pick(K::I1);
      const usize x = any();
      if (next_first) return g.below(2) == 0 ? bc::Term::cond_br(c, b + 1, x) : bc::Term::cond_br(c, x, b + 1);
      const usize y = any();
      return bc::Term::cond_br(c, x, y);
    };
    if (empty && r < 13) {
      t = bc::Term::br(static_cast<usize>(g.below(b)));
    } else if (b == nb - 1) {
      if (r <= 14) {
        t = bc::Term::ret();
      } else if (r <= 17) {
        t = bc::Term::br(any());
      } else {
        t = cond(false);
      }
    } else if (r <= 8) {
      t = bc::Term::br(b + 1);
    } else if (r <= 13) {
      t = cond(true);
    } else if (r <= 15) {
      t = bc::Term::br(any());
    } else if (r <= 17) {
      t = bc::Term::ret();
    } else {
      t = cond(false);
    }
    if (t.kind == bc::Term::Br) {
      terms[b].push_back(t.taken);
    } else if (t.kind == bc::Term::CondBr) {
      terms[b].push_back(t.taken);
      terms[b].push_back(t.other);
    }
    g.md.terminate(b, t);
  }
  g.vals.resize(keep);
  for (const Phi& phi : phis) {
    const bool same = g.below(6) == 0;
    const V first = g.pick(phi.k);
    std::vector<std::pair<V, usize>> incoming;
    for (usize p = 0; p < nb; ++p) {
      if (std::ranges::find(terms[p], phi.block) == terms[p].end()) continue;
      const V x = same ? first : g.pick(phi.k);
      incoming.emplace_back(x, p);
    }
    if (incoming.empty() && g.below(2) == 0) {
      const usize p = g.below(nb);
      incoming.emplace_back(first, p);
    }
    if (g.below(10) != 0) g.md.set_phi(phi.v, std::move(incoming));
  }

  const u64 nm = g.below(7);
  std::vector<bc::Md> mds;
  for (u64 i = 0; i < nm; ++i) {
    switch (g.below(4)) {
      case 0: {
        const char* s = kNames[g.below(8)];
        mds.push_back(g.md.md_str(s));
        break;
      }
      case 1: {
        V v;
        if (!with_ptr.empty() && g.below(3) == 0) {
          v = with_ptr[g.m.below(with_ptr.size())];
        } else if (g.chaos && !g.funcs.empty() && g.below(3) == 0) {
          v = g.funcs[g.m.below(g.funcs.size())].first;
        } else {
          v = g.pick(K::I32);
        }
        mds.push_back(g.md.md_value(v));
        break;
      }
      case 2: {
        const u64 n = g.below(5);
        std::vector<std::optional<bc::Md>> ops;
        for (u64 k = 0; k < n; ++k) {
          if (mds.empty() || g.below(4) == 0) {
            ops.emplace_back(std::nullopt);
          } else {
            ops.emplace_back(mds[g.m.below(mds.size())]);
          }
        }
        mds.push_back(g.md.md_node(std::move(ops)));
        break;
      }
      default: {
        const u64 n = g.below(4);
        std::vector<bc::Md> nodes;
        for (u64 k = 0; k < n; ++k)
          if (!mds.empty()) nodes.push_back(mds[g.m.below(mds.size())]);
        const char* s = kNames[g.below(8)];
        g.md.named_md(s, std::move(nodes));
        break;
      }
    }
  }
  if (g.below(8) == 0) {
    const V a = g.pick(K::I32);
    const V b = g.pick(K::I32);
    g.md.replace_const(a, b);
  }

  std::string s;
  for (int i = 0; i < 3; ++i) {
    const V v = g.all[g.m.below(g.all.size())].first;
    s += fmt_v(v) + ":Ty(" + std::to_string(g.md.type_of(v).id) + ")";
    if (const auto x = g.md.int_value(v)) s += "=" + std::to_string(*x);
    s += ",";
  }
  const usize b = g.below(nb);
  const auto t = g.md.term(b);
  if (!t) {
    s += "-";
  } else if (t->kind == bc::Term::Br) {
    s += "br" + std::to_string(t->taken);
  } else if (t->kind == bc::Term::CondBr) {
    s += "cbr" + fmt_v(t->cond) + "," + std::to_string(t->taken) + "," + std::to_string(t->other);
  } else {
    s += "ret";
  }
  return s;
}

int bitcode_cases(u64 n) {
  for (u64 c = 0; c < n; ++c) {
    Gen g;
    g.m = Mix{0x18a0'0000'0000ull + c * 0x1'0000'0001ull};
    g.cross = g.m.below(5) == 0;
    g.chaos = g.m.below(24) == 0;
    g.i1 = g.md.int_ty(1);
    g.i32t = g.md.int_ty(32);
    g.f = g.md.float_ty();
    g.arr = g.i32t;
    const std::string summary = build(g);
    if (g.md.failed()) {
      std::printf("%llu panic\n", static_cast<unsigned long long>(c));
      continue;
    }
    const std::string a = written(g.md);
    std::string b = "-";
    if (g.below(4) != 0) {
      g.md.single_latches();
      b = g.md.failed() ? "panic" : written(g.md);
    }
    std::printf("%llu %s a=%s b=%s\n", static_cast<unsigned long long>(c), summary.c_str(), a.c_str(), b.c_str());
  }
  return 0;
}

// `refdiff emit opt <n>`: the modules of `bitcode` through the passes of
// bitcode's opt (src/shader/emit/opt.cpp), each setting on a module built
// anew (every third case after single_latches): the bitcode written and what
// `usage` finds.
int opt_cases(u64 n) {
  constexpr u32 kSettings[11] = {95, 0, 1, 2, 4, 8, 16, 64, 3, 6, 31};
  for (u64 c = 0; c < n; ++c) {
    std::string out = std::to_string(c);
    for (const u32 passes : kSettings) {
      Gen g;
      g.m = Mix{0x18a0'0000'0000ull + c * 0x1'0000'0001ull};
      g.cross = g.m.below(5) == 0;
      g.chaos = g.m.below(24) == 0;
      g.i1 = g.md.int_ty(1);
      g.i32t = g.md.int_ty(32);
      g.f = g.md.float_ty();
      g.arr = g.i32t;
      (void)build(g);
      if (g.md.failed()) {
        out += " panic";
        break;
      }
      if (c % 3 == 1) g.md.single_latches();
      g.md.optimise(passes);
      const bc::opt::Usage u = g.md.usage();
      if (g.md.failed()) {
        out += " p" + std::to_string(passes) + "=panic";
        continue;
      }
      std::string flags;
      for (const bool b : {u.wave_ops, u.int64, u.typed_uav_loads, u.heap_views, u.heap_samplers, u.atomic64})
        flags += b ? '1' : '0';
      out += " p" + std::to_string(passes) + "=" + written(g.md) + " u=" + flags;
    }
    std::printf("%s\n", out.c_str());
  }
  return 0;
}

// ---- emit pairs ----
//
// pairs: a module of structured code (statement runs, if/else with joined
// phis, do-while loops) over wave and thread `dx.op` calls, each declared as
// the lowering declares it, mostly one pair_lanes takes; rare draws add what
// it refuses (unknown operations, reductions it does not combine, ballot reads
// by other than dwords 0 and 1, stores to group memory, a lane leaving in a
// branch), `cross` cases read values out of scope and `wild` cases branch
// anywhere. Every fourth case is a `bitcode` module instead. Printed: the
// module's bitcode before, what pair_lanes returns, the bitcode after.
enum class Q : u8 { I1, I32, F32, F64, Ballot };

// Operations the pairing refuses: name, attribute, code, shape (0: no
// operand, 1: an i1, 2: an i32, 3: an i32 and no result).
struct Refused {
  const char* name;
  bc::Attr attr;
  u32 code;
  u32 shape;
};
constexpr Refused kRefused[11] = {
    {"dx.op.waveIsFirstLane", bc::Attr::ReadOnly, 110, 0},   {"dx.op.waveGetLaneCount", bc::Attr::ReadOnly, 112, 0},
    {"dx.op.waveAllEqual.i32", bc::Attr::NoUnwind, 115, 2},  {"dx.op.quadReadLaneAt.i32", bc::Attr::NoUnwind, 122, 2},
    {"dx.op.quadOp.i32", bc::Attr::NoUnwind, 123, 2},        {"dx.op.waveAllOp", bc::Attr::NoUnwind, 135, 1},
    {"dx.op.wavePrefixOp", bc::Attr::NoUnwind, 136, 1},      {"dx.op.threadId.i32", bc::Attr::ReadNone, 93, 2},
    {"dx.op.barrier", bc::Attr::NoDuplicate, 80, 3},         {"dx.op.waveMystery", bc::Attr::ReadOnly, 200, 2},
    {"dx.op.threadIdInGroup.i32", bc::Attr::ReadNone, 95, 2},
};

struct PGen {
  Mix m;
  bc::Module md;
  // What the code being built may read.
  std::vector<std::pair<V, Q>> vals;
  std::vector<std::pair<V, Q>> all;
  bool cross = false;
  bool wild = false;
  // How many branch arms deep.
  u32 inner = 0;
  usize nb = 0;
  bc::Ty i1, i32t, f, d, void_t, four;
  std::vector<V> globals;

  using Incoming = std::vector<std::pair<V, usize>>;

  u64 below(u64 n) { return m.below(n); }
  bool rare() { return below(40) == 0; }
  void add(V v, Q q) {
    vals.emplace_back(v, q);
    all.emplace_back(v, q);
  }
  [[nodiscard]] bool has(Q q) const {
    for (const auto& x : vals)
      if (x.second == q) return true;
    return false;
  }
  V pick(Q q) {
    const bool from_all = cross && below(8) == 0;
    std::vector<V> c;
    for (const auto& x : from_all ? all : vals)
      if (x.second == q) c.push_back(x.first);
    if (c.empty()) return V::constant(0);
    return c[m.below(c.size())];
  }
  [[nodiscard]] bc::Ty ty(Q q) const {
    switch (q) {
      case Q::I1:
        return i1;
      case Q::I32:
        return i32t;
      case Q::F32:
        return f;
      case Q::F64:
        return d;
      default:
        return four;
    }
  }
  usize block() {
    ++nb;
    return md.new_block();
  }

  // A function taking the code and `params`.
  V dx(std::string_view name, std::optional<bc::Attr> attr, bc::Ty ret, std::initializer_list<bc::Ty> params) {
    std::vector<bc::Ty> types{i32t};
    types.insert(types.end(), params.begin(), params.end());
    const bc::Ty fty = md.func_ty(ret, std::move(types));
    md.ptr(fty);
    return md.function(name, fty, attr, false);
  }

  void call(usize b, V g, u32 code, std::initializer_list<V> args, std::optional<Q> ret) {
    std::vector<V> operands{md.i32_const(code)};
    operands.insert(operands.end(), args.begin(), args.end());
    if (below(100) == 0) operands.resize(below(operands.size()));
    if (below(100) == 0 && !operands.empty()) operands[0] = pick(Q::I32);
    const V v = md.call(b, g, std::move(operands));
    if (ret) add(v, *ret);
  }

  void lane_index(usize b) {
    const V g = dx("dx.op.waveGetLaneIndex", bc::Attr::ReadOnly, i32t, {});
    call(b, g, 111, {}, Q::I32);
  }

  void wave(usize b) {
    const bc::Ty i8t = md.int_ty(8);
    u64 r = below(40);
    if (inner > 0 && r >= 7 && r <= 34 && below(4) != 0) {
      static constexpr u64 kInner[4] = {0, 5, 35, 37};
      r = kInner[below(4)];
    }
    static constexpr Q kKinds[8] = {Q::I32, Q::I32, Q::I32, Q::F32, Q::F32, Q::F32, Q::I32, Q::F64};
    const Q q = kKinds[below(8)];
    const std::string sfx = q == Q::I32 ? "i32" : q == Q::F32 ? "f32" : "f64";
    const bc::Ty t = q == Q::I32 ? i32t : q == Q::F32 ? f : d;
    if (r <= 4) {
      lane_index(b);
    } else if (r <= 6) {
      const V g = dx("dx.op.flattenedThreadIdInGroup.i32", bc::Attr::ReadNone, i32t, {});
      call(b, g, 96, {}, Q::I32);
    } else if (r <= 12) {
      const V g = dx(r <= 9 ? "dx.op.waveAnyTrue" : "dx.op.waveAllTrue", bc::Attr::NoUnwind, i1, {i1});
      const V x = pick(Q::I1);
      call(b, g, r <= 9 ? 113 : 114, {x}, Q::I1);
    } else if (r <= 16) {
      const V g = dx("dx.op.waveActiveBallot", bc::Attr::NoUnwind, four, {i1});
      const V x = pick(Q::I1);
      call(b, g, 116, {x}, Q::Ballot);
    } else if (r <= 19) {
      const V g = dx("dx.op.waveReadLaneAt." + sfx, bc::Attr::NoUnwind, t, {t, i32t});
      const V x = pick(q);
      const V lane = pick(Q::I32);
      call(b, g, 117, {x, lane}, q);
    } else if (r <= 22) {
      const V g = dx("dx.op.waveReadLaneFirst." + sfx, bc::Attr::NoUnwind, t, {t});
      const V x = pick(q);
      call(b, g, 118, {x}, q);
    } else if (r <= 27) {
      const V g = dx("dx.op.waveActiveOp." + sfx, bc::Attr::NoUnwind, t, {t, i8t, i8t});
      const V x = pick(q);
      static constexpr u8 kOdd[2] = {1, 7};
      static constexpr u8 kOps[4] = {0, 0, 2, 3};
      const u8 code = rare() ? kOdd[below(2)] : kOps[below(4)];
      const V op = md.i8_const(code);
      const u8 sign_bit = static_cast<u8>(below(2));
      const V sign = md.i8_const(sign_bit);
      call(b, g, 119, {x, op, sign}, q);
    } else if (r <= 30) {
      const V g = dx("dx.op.waveActiveBit.i32", bc::Attr::NoUnwind, i32t, {i32t, i8t});
      const V x = pick(Q::I32);
      const u8 code = rare() ? u8{3} : static_cast<u8>(below(3));
      const V op = md.i8_const(code);
      call(b, g, 120, {x, op}, Q::I32);
    } else if (r <= 33) {
      const V g = dx("dx.op.wavePrefixOp." + sfx, bc::Attr::NoUnwind, t, {t, i8t, i8t});
      const V x = pick(q);
      const u8 code = rare() ? u8{1} : u8{0};
      const V op = md.i8_const(code);
      const u8 sign_bit = static_cast<u8>(below(2));
      const V sign = md.i8_const(sign_bit);
      call(b, g, 121, {x, op, sign}, q);
    } else if (r == 34) {
      if (below(3) != 0) return lane_index(b);
      const Refused& e = kRefused[below(11)];
      if (e.shape == 0) {
        const V g = dx(e.name, e.attr, i32t, {});
        call(b, g, e.code, {}, Q::I32);
      } else if (e.shape == 1) {
        const V g = dx(e.name, e.attr, i32t, {i1});
        const V x = pick(Q::I1);
        call(b, g, e.code, {x}, Q::I32);
      } else if (e.shape == 2) {
        const V g = dx(e.name, e.attr, i32t, {i32t});
        const V x = pick(Q::I32);
        call(b, g, e.code, {x}, Q::I32);
      } else {
        const V g = dx(e.name, e.attr, void_t, {i32t});
        const V x = pick(Q::I32);
        call(b, g, e.code, {x}, std::nullopt);
      }
    } else if (r <= 36) {
      const V g = dx("dx.op.bufferStore.i32", std::nullopt, void_t, {i32t, i32t});
      const V x = pick(Q::I32);
      const V y = pick(Q::I32);
      call(b, g, 69, {x, y}, std::nullopt);
    } else if (r == 37) {
      const V g = dx("dx.op.bufferLoad.i32", bc::Attr::ReadOnly, i32t, {i32t});
      const V x = pick(Q::I32);
      call(b, g, 68, {x}, Q::I32);
    } else if (r == 38) {
      const V g = dx("dx.op.unary.f32", bc::Attr::ReadNone, f, {f});
      const V x = pick(Q::F32);
      call(b, g, 6, {x}, Q::F32);
    } else {
      const V g = dx("waveOther", std::nullopt, i32t, {i32t});
      const V x = pick(Q::I32);
      call(b, g, 111, {x}, Q::I32);
    }
  }

  void op(usize b) {
    const u64 r = below(20);
    if (r <= 3) {
      const bc::Bin code = kBins[below(12)];
      const V x = pick(Q::I32);
      const V y = pick(Q::I32);
      add(md.bin(b, code, x, y), Q::I32);
    } else if (r == 4) {
      const bc::Bin code = kBins[below(3)];
      const V x = pick(Q::F32);
      const V y = pick(Q::F32);
      add(md.bin(b, code, x, y), Q::F32);
    } else if (r <= 6) {
      const u64 p = 32 + below(10);
      const V x = pick(Q::I32);
      const V y = pick(Q::I32);
      add(md.cmp(b, static_cast<u8>(p), x, y), Q::I1);
    } else if (r == 7) {
      const u64 p = 1 + below(14);
      const V x = pick(Q::F32);
      const V y = pick(Q::F32);
      add(md.cmp(b, static_cast<u8>(p), x, y), Q::I1);
    } else if (r == 8) {
      static constexpr Q kKinds[3] = {Q::I32, Q::F32, Q::I1};
      const Q q = kKinds[below(3)];
      const V c = pick(Q::I1);
      const V t = pick(q);
      const V e = pick(q);
      add(md.select(b, c, t, e), q);
    } else if (r == 9) {
      Q from = Q::I32;
      bc::Cast code = bc::Cast::Bitcast;
      bc::Ty to = f;
      Q q = Q::F32;
      switch (below(5)) {
        case 0:
          from = Q::I1, code = bc::Cast::ZExt, to = i32t, q = Q::I32;
          break;
        case 1:
          code = bc::Cast::SiToFp;
          break;
        case 2:
          code = bc::Cast::Trunc, to = i1, q = Q::I1;
          break;
        case 3:
          from = Q::F32, code = bc::Cast::FpToSi, to = i32t, q = Q::I32;
          break;
        default:
          break;
      }
      const V x = pick(from);
      add(md.cast(b, code, x, to), q);
    } else if (r <= 16) {
      wave(b);
    } else if (r == 17) {
      if (!has(Q::Ballot)) return wave(b);
      if (rare()) {
        const V c = pick(Q::I1);
        const V x = pick(Q::Ballot);
        const V y = pick(Q::Ballot);
        add(md.select(b, c, x, y), Q::Ballot);
      } else {
        const V a = pick(Q::Ballot);
        const u64 index = rare() ? 2 + below(2) : below(2);
        add(md.extract(b, a, static_cast<u32>(index)), Q::I32);
      }
    } else if (r == 18) {
      if (globals.empty()) return wave(b);
      const V g = globals[m.below(globals.size())];
      const V index = pick(Q::I32);
      const V p = md.element(b, g, index);
      if (below(8) == 0) {
        const V x = pick(Q::I32);
        md.store(b, p, x);
      } else {
        add(md.load(b, p), Q::I32);
      }
    } else {
      const V x = pick(Q::F64);
      const V y = pick(Q::F64);
      add(md.bin(b, bc::Bin::Add, x, y), Q::F64);
    }
  }

  // Statements from block `cur` on; the block they end in.
  usize seq(usize cur, u32 depth) {
    const u64 n = 1 + below(4);
    for (u64 s = 0; s < n; ++s) {
      const u64 r = below(10);
      if (r < 6 || depth >= 3 || nb >= 14) {
        const u64 k = 1 + below(4);
        for (u64 o = 0; o < k; ++o) op(cur);
      } else if (r < 9) {
        cur = branch(cur, depth);
      } else {
        cur = repeat(cur, depth);
      }
    }
    return cur;
  }

  // The end of one arm of a branch joining in `j`, with what the join's phis
  // take from it.
  void arm_end(usize end, usize j, const std::vector<Q>& kinds, std::vector<Incoming>& inc) {
    if (below(12) == 0) return md.terminate(end, bc::Term::ret());
    if (wild && below(4) == 0) {
      const usize to = below(nb);
      return md.terminate(end, bc::Term::br(to));
    }
    md.terminate(end, bc::Term::br(j));
    for (usize k = 0; k < kinds.size(); ++k) {
      const V v = pick(kinds[k]);
      inc[k].emplace_back(v, end);
    }
  }

  // An `if` with or without an `else` behind block `cur`; its join.
  usize branch(usize cur, u32 depth) {
    const V c = pick(Q::I1);
    const bool both = below(2) == 0;
    const usize t = block();
    const usize e = both ? block() : 0;
    const usize j = block();
    const usize np = below(3);
    std::vector<Q> kinds;
    static constexpr Q kKinds[4] = {Q::I32, Q::I32, Q::I1, Q::F32};
    for (usize k = 0; k < np; ++k) kinds.push_back(kKinds[below(4)]);
    std::vector<Incoming> inc(np);
    const usize other = both ? e : j;
    const bool flip = below(2) == 0;
    md.terminate(cur, flip ? bc::Term::cond_br(c, other, t) : bc::Term::cond_br(c, t, other));
    if (!both) {
      for (usize k = 0; k < np; ++k) {
        const V v = pick(kinds[k]);
        inc[k].emplace_back(v, cur);
      }
    }
    const usize keep = vals.size();
    ++inner;
    const usize end = seq(t, depth + 1);
    arm_end(end, j, kinds, inc);
    vals.resize(keep, {V{}, Q::I1});
    if (both) {
      const usize end2 = seq(e, depth + 1);
      arm_end(end2, j, kinds, inc);
      vals.resize(keep, {V{}, Q::I1});
    }
    --inner;
    for (usize k = 0; k < np; ++k) {
      const V v = md.phi(j, ty(kinds[k]));
      md.set_phi(v, inc[k]);
      add(v, kinds[k]);
    }
    return j;
  }

  // A do-while loop behind block `cur`; the block behind it.
  usize repeat(usize cur, u32 depth) {
    const usize h = block();
    md.terminate(cur, bc::Term::br(h));
    const V init = pick(Q::I32);
    const V i = md.phi(h, i32t);
    add(i, Q::I32);
    const usize end = seq(h, depth + 1);
    const V next = pick(Q::I32);
    const V c = pick(Q::I1);
    const usize x = block();
    const bool flip = below(2) == 0;
    md.terminate(end, flip ? bc::Term::cond_br(c, x, h) : bc::Term::cond_br(c, h, x));
    md.set_phi(i, {{init, cur}, {next, end}});
    return x;
  }

  // Builds the case's module; the counter to pair it with.
  std::optional<bc::Module::Counter> build() {
    const bc::Ty main_ty = md.func_ty(void_t, {});
    md.function("main", main_ty, std::nullopt, true);
    const u64 nk = 2 + below(4);
    for (u64 k = 0; k < nk; ++k) {
      const u32 x = below(2) == 0 ? static_cast<u32>(below(70)) : static_cast<u32>(m.next());
      add(md.i32_const(x), Q::I32);
    }
    const u64 nf = 1 + below(2);
    for (u64 k = 0; k < nf; ++k) {
      const u32 x = static_cast<u32>(m.next());
      add(md.f32_const(x), Q::F32);
    }
    add(md.bool_const(false), Q::I1);
    add(md.bool_const(true), Q::I1);
    add(md.undef(d), Q::F64);
    std::optional<V> lds;
    std::optional<V> table;
    const u64 r = below(8);
    if (r == 0 || r == 2) {
      const bc::Ty arr = md.array(4, i32t);
      lds = md.global("lds", arr, 3);
      globals.push_back(*lds);
    }
    if (r == 1 || r == 2) {
      const bc::Ty arr = md.array(3, i32t);
      std::vector<V> fields;
      for (int k = 0; k < 3; ++k) {
        const u32 x = static_cast<u32>(below(100));
        fields.push_back(md.i32_const(x));
      }
      const V a = md.aggregate(arr, fields);
      table = md.constant_global("table.0", a);
      globals.push_back(*table);
    }
    const usize entry = block();
    const usize end = seq(entry, 0);
    md.terminate(end, bc::Term::ret());
    const u64 r2 = below(8);
    if (r2 == 7) {
      V v = V::func(0);
      switch (below(4)) {
        case 0:
          v = V::constant(0);
          break;
        case 1:
          v = table.value_or(V::constant(1));
          break;
        case 2:
          v = V::global(7);
          break;
        default:
          break;
      }
      return bc::Module::Counter{v, 0, 2};
    }
    if (!lds || r2 == 0) return std::nullopt;
    const u32 slot = static_cast<u32>(below(4));
    const u32 mode = static_cast<u32>(below(3));
    return bc::Module::Counter{*lds, slot, mode};
  }
};

int pairs_cases(u64 n) {
  for (u64 c = 0; c < n; ++c) {
    Mix m{0x18e0'0000'0000ull + c * 0x1'0000'0001ull};
    bc::Module md;
    std::optional<bc::Module::Counter> counter;
    if (c % 4 == 3) {
      Gen g;
      g.i1 = g.md.int_ty(1);
      g.i32t = g.md.int_ty(32);
      g.f = g.md.float_ty();
      g.arr = g.i32t;
      g.cross = m.below(5) == 0;
      g.chaos = m.below(24) == 0;
      g.m = m;
      build(g);
      md = std::move(g.md);
    } else {
      PGen g;
      g.i1 = g.md.int_ty(1);
      g.i32t = g.md.int_ty(32);
      g.f = g.md.float_ty();
      g.cross = m.below(8) == 0;
      g.wild = m.below(10) == 0;
      g.d = g.md.double_ty();
      g.void_t = g.md.void_ty();
      g.four = g.md.named_struct("dx.types.fouri32", std::vector<bc::Ty>(4, g.i32t));
      g.m = m;
      counter = g.build();
      md = std::move(g.md);
    }
    if (md.failed()) {
      std::printf("%llu panic\n", static_cast<unsigned long long>(c));
      continue;
    }
    // (a module that cannot be written is still paired, as in the Rust)
    const std::string a = written(bc::Module(md));
    const char* why = md.pair_lanes(counter);
    std::string r = "ok";
    if (md.failed()) {
      r = "panic";
    } else if (why != nullptr) {
      r = std::string("err[") + why + "]";
    }
    const std::string b = md.failed() ? "-" : written(md);
    std::printf("%llu a=%s %s b=%s\n", static_cast<unsigned long long>(c), a.c_str(), r.c_str(), b.c_str());
  }
  return 0;
}

ct::SigElement element(Mix& m) {
  static constexpr const char* kSemantics[6] = {"TEXCOORD", "COLOR", "SV_Position", "A", "", "NORMAL"};
  static constexpr u8 kKinds[24] = {0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 10, 12, 13, 14, 15, 16, 17, 18, 19, 20, 28, 30, 9};
  static constexpr u8 kComps[5] = {1, 4, 5, 9, 0};
  ct::SigElement e;
  e.name = kSemantics[m.below(6)];
  e.index = m.below(16) == 0 ? static_cast<u32>(m.next()) : static_cast<u32>(m.below(4));
  e.kind = kKinds[m.below(24)];
  e.comp = kComps[m.below(5)];
  e.interp = static_cast<u8>(m.below(8));
  const u64 r = m.below(50);
  if (r == 0) {
    e.row = 0xffff'ffffu;
  } else if (r > 9) {
    e.row = static_cast<u32>(m.below(12));
  }
  e.col = m.below(20) == 0 ? static_cast<u8>(m.next()) : static_cast<u8>(m.below(4));
  e.cols = m.below(20) == 0 ? static_cast<u8>(m.next()) : static_cast<u8>(1 + m.below(4));
  e.usage = m.below(20) == 0 ? static_cast<u8>(m.next()) : static_cast<u8>(m.below(16));
  e.half = m.below(2) == 0;
  return e;
}

std::vector<ct::SigElement> elements(Mix& m, u64 most) {
  const u64 n = m.below(most);
  std::vector<ct::SigElement> v;
  for (u64 i = 0; i < n; ++i) v.push_back(element(m));
  return v;
}

std::vector<u8> bytes(Mix& m, u64 n) {
  std::vector<u8> v;
  for (u64 i = 0; i < n; ++i) v.push_back(static_cast<u8>(m.next()));
  return v;
}

int container_cases(u64 n) {
  for (u64 c = 0; c < n; ++c) {
    Mix m{0x18b0'0000'0000ull + c * 0x1'0000'0001ull};
    const auto inputs = elements(m, 6);
    const auto outputs = elements(m, 6);
    const auto prims = elements(m, 3);
    const auto sig_in = ct::signature(inputs, true);
    const auto sig_out = ct::signature(outputs, false);
    u64 shift = m.below(32);
    const u32 max_vertices = static_cast<u32>(m.next()) >> shift;
    shift = m.below(32);
    const u32 max_primitives = static_cast<u32>(m.next()) >> shift;
    const u64 mesh_bytes = ct::mesh_output_bytes(outputs, prims, max_vertices, max_primitives);
    static constexpr u8 kStages[5] = {0, 1, 2, 5, 13};
    ct::Psv p;
    p.stage = kStages[m.below(5)];
    p.flag = m.below(2) == 0;
    p.inputs = inputs;
    p.outputs = outputs;
    p.prims = prims;
    if (m.below(4) == 0) {
      shader::emit::Mesh mesh;
      mesh.max_vertices = static_cast<u32>(m.below(300));
      mesh.max_primitives = static_cast<u32>(m.below(70'000));
      mesh.topology = static_cast<u8>(1 + m.below(2));
      const u32 shared = static_cast<u32>(m.next());
      p.mesh = std::pair{mesh, shared};
    }
    if (m.below(6) == 0) p.geometry = static_cast<u32>(m.below(70'000));
    const u64 nb = m.below(4);
    std::vector<ct::Binding> bindings;
    for (u64 i = 0; i < nb; ++i) {
      static constexpr u32 kKinds[4] = {1, 2, 4, 7};
      static constexpr u32 kDxil[4] = {13, 14, 11, 12};
      ct::Binding b;
      b.kind = kKinds[m.below(4)];
      b.space = static_cast<u32>(m.below(3));
      b.reg = static_cast<u32>(m.below(40));
      b.dxil_kind = kDxil[m.below(4)];
      bindings.push_back(b);
    }
    p.bindings = bindings;
    for (u32& t : p.threads) t = static_cast<u32>(m.below(65));
    const u64 wave = m.below(3);
    if (wave != 0) p.wave_size = wave == 1 ? 32u : 64u;
    const auto psv = ct::psv(p);
    u64 len = m.below(40);
    const auto flags = bytes(m, len);
    len = m.below(300);
    const auto program = bytes(m, len);
    std::vector<ct::Part> parts;
    const std::pair<const char*, const std::vector<u8>*> kAll[5] = {
        {"SFI0", &flags}, {"ISG1", &sig_in}, {"OSG1", &sig_out}, {"PSV0", &psv}, {"DXIL", &program}};
    for (const auto& [fourcc, data] : kAll) {
      if (m.below(4) == 0) continue;
      ct::Part part;
      std::memcpy(part.fourcc.data(), fourcc, 4);
      part.data = *data;
      parts.push_back(part);
    }
    const auto dxbc = ct::build(parts);
    len = m.below(200);
    const auto data = bytes(m, len);
    const auto md5 = ct::hash(data);
    std::string md5_hex;
    for (const u8 x : md5) {
      char two[3];
      std::snprintf(two, sizeof two, "%02x", x);
      md5_hex += two;
    }
    std::printf("%llu in=%zu:%s out=%zu:%s mesh=%llu psv=%zu:%s dxbc=%zu:%s md5=%s\n", static_cast<unsigned long long>(c),
                sig_in.size(), hex(sig_in).c_str(), sig_out.size(), hex(sig_out).c_str(),
                static_cast<unsigned long long>(mesh_bytes), psv.size(), hex(psv).c_str(), dxbc.size(), hex(dxbc).c_str(),
                md5_hex.c_str());
  }
  return 0;
}

int sampler_cases(u64 n) {
  using shader::emit::StaticSampler;
  Mix m{0x18c};
  for (u64 c = 0; c < n; ++c) {
    std::array<u32, 4> w{};
    for (u32& x : w) x = static_cast<u32>(m.next());
    if (m.below(4) == 0) {
      // Few bits set.
      for (u32& x : w) {
        const u32 a = static_cast<u32>(m.next());
        const u32 b = static_cast<u32>(m.next());
        x &= a & b;
      }
    }
    const StaticSampler s = StaticSampler::from_words(w);
    const bool same = s == StaticSampler::from_words({w[0], w[1], w[2], w[3] ^ (u32{1} << (c % 32))});
    std::printf("%llu %x [%u, %u, %u] %08x %u %u %u %08x %08x %s\n", static_cast<unsigned long long>(c), s.filter,
                s.address[0], s.address[1], s.address[2], std::bit_cast<u32>(s.mip_lod_bias), s.max_anisotropy,
                s.comparison, s.border, std::bit_cast<u32>(s.min_lod), std::bit_cast<u32>(s.max_lod),
                same ? "true" : "false");
  }
  return 0;
}

// NULs and other control characters as `\xNN`, so the text is one line.
std::string escaped(std::string_view s) {
  std::string out;
  for (const char ch : s) {
    const u8 b = static_cast<u8>(ch);
    if (b >= 0x20 && b < 0x7f) {
      out.push_back(ch);
    } else {
      char four[5];
      std::snprintf(four, sizeof four, "\\x%02x", b);
      out += four;
    }
  }
  return out;
}

std::string narrow(std::wstring_view s) {
  // The paths here are ASCII.
  std::string out;
  for (const wchar_t ch : s) out.push_back(static_cast<char>(ch));
  return out;
}

// `refdiff emit validator`: this machine's dxil.dll on three buffers it
// rejects. Not a golden: the text depends on the SDK installed.
int validator_cases() {
  using shader::emit::Validator;
  const auto path = Validator::default_path();
  std::printf("path %s\n", path ? escaped(narrow(*path)).c_str() : "none");
  if (const auto missing = Validator::load(L"C:\\no-such-folder\\dxil.dll")) {
    std::printf("missing ok\n");
  } else {
    std::printf("missing err %s\n", escaped(missing.error()).c_str());
  }
  auto v = Validator::load(path ? std::optional<std::wstring_view>(*path) : std::nullopt);
  if (!v) {
    std::printf("load err %s\n", escaped(v.error()).c_str());
    return 0;
  }
  std::printf("load ok\n");
  Mix m{0x18d};
  bc::Module md;
  const bc::Ty void_t = md.void_ty();
  const bc::Ty main_ty = md.func_ty(void_t, {});
  md.function("main", main_ty, std::nullopt, true);
  const usize b = md.new_block();
  md.terminate(b, bc::Term::ret());
  const std::vector<u8> code = md.write().value_or(std::vector<u8>{});
  std::vector<u8> program;
  for (const u32 x : {0x0005'0060u, 6 + static_cast<u32>(code.size()) / 4, 0x4c49'5844u, 0x100u, 16u, static_cast<u32>(code.size())})
    for (u32 k = 0; k < 4; ++k) program.push_back(static_cast<u8>(x >> (8 * k)));
  program.insert(program.end(), code.begin(), code.end());
  const std::array<u8, 8> zero{};
  const ct::Part parts[2] = {{{'S', 'F', 'I', '0'}, zero}, {{'D', 'X', 'I', 'L'}, program}};
  std::vector<u8> buffers[3] = {bytes(m, 64), ct::build({}), ct::build(parts)};
  for (usize i = 0; i < 3; ++i) {
    const auto r = v->validate(buffers[i]);
    if (r) {
      std::printf("%zu ok %s\n", i, hex(buffers[i]).c_str());
    } else {
      std::printf("%zu err %s %s\n", i, hex(buffers[i]).c_str(), escaped(r.error()).c_str());
    }
  }
  return 0;
}
// `refdiff emit wave|counted|threading <file> [n]`: what emit/wave.h,
// emit/counted.h and emit/threading.h make of each program of the file (one
// a line, `wave64 vgprs words...`, as `refdiff ir` reads it; the first n if
// given), line for line the Rust harness's emit_cases.rs. wave: every
// section of every block with the shapes of its values; counted: the passes
// of every loop header, its back edges told by reverse postorder (as the
// lowering asks) and then by code order; threading: the constant edges and
// the size of the program threaded along them.
namespace program_cases {
namespace ir = larp::shader::ir;
namespace st = larp::shader::structure;
namespace wv = larp::shader::emit::wave;

std::string wave_line(const ir::Program& p) {
  std::string out;
  for (usize b = 0; b < p.blocks.size(); ++b) {
    for (const auto& [start, sec] : wv::sections(p, b)) {
      out += " " + std::to_string(b) + "." + std::to_string(start) + "-" + std::to_string(sec.end) + "[";
      bool first = true;
      for (const auto& [v, sh] : sec.shapes) {
        if (!first) out += ",";
        first = false;
        char text[96];
        const unsigned op = static_cast<unsigned>(sh.op);
        switch (sh.kind) {
          case wv::Shape::K: std::snprintf(text, sizeof text, "K%x", sh.ident); break;
          case wv::Shape::Value: std::snprintf(text, sizeof text, "V%u", sh.src.id); break;
          case wv::Shape::Masked: std::snprintf(text, sizeof text, "M%u.%u.%x", sh.src.id, sh.mask.id, sh.ident); break;
          case wv::Shape::Active:
            std::snprintf(text, sizeof text, "A%u.%u.%u.%x", op, sh.src.id, sh.mask.id, sh.ident);
            break;
          case wv::Shape::ActiveF64:
            std::snprintf(text, sizeof text, "D%u.%u.%u.%u", sh.src.id, sh.hi.id, sh.mask.id, sh.flag ? 1u : 0u);
            break;
          case wv::Shape::Prefix:
            std::snprintf(text, sizeof text, "P%u.%u.%u.%x.%u", op, sh.src.id, sh.mask.id, sh.ident, sh.flag ? 1u : 0u);
            break;
        }
        out += std::to_string(v.id) + "=" + text;
      }
      out += "]";
    }
  }
  return out.empty() ? " -" : out;
}

std::string counted_line(const ir::Program& p) {
  const usize n = p.blocks.size();
  const std::vector<usize> order = ir::reverse_postorder(p.blocks);
  constexpr usize kNone = ~usize{0};
  std::vector<usize> index(n, kNone);
  for (usize i = 0; i < order.size(); ++i) index[order[i]] = i;
  const larp::shader::emit::counted::Counted counted(p);
  std::string out;
  const auto show = [&](usize b, std::optional<u32> r) {
    out += " " + std::to_string(b) + ":" + (r ? std::to_string(*r) : std::string("-"));
  };
  // As the lowering asks: the back edges by reverse postorder.
  for (usize b = 0; b < n; ++b) {
    if (index[b] == kNone) continue;
    const auto back = [&](usize q) { return index[q] != kNone && index[b] <= index[q]; };
    if (std::ranges::any_of(p.blocks[b].preds, back)) show(b, counted.passes(b, back));
  }
  // And with the blocks from `b` on in code order as the back edges.
  out += " |";
  for (usize b = 0; b < n; ++b) {
    const auto back = [&](usize q) { return q >= b; };
    if (std::ranges::any_of(p.blocks[b].preds, back)) show(b, counted.passes(b, back));
  }
  return out;
}

std::string threading_line(const ir::Program& p) {
  const auto lanes = st::structure(p);
  if (!lanes) return " -";
  const auto edges = larp::shader::emit::threading::constant_edges(p, *lanes);
  if (!edges) return " panic";
  if (edges->empty()) return " none";
  std::string out;
  for (const auto& [pred, join, to] : *edges)
    out += " " + std::to_string(pred) + ">" + std::to_string(join) + ">" + std::to_string(to);
  out += " | ";
  (void)ir::detail::rename_failed();
  const auto q = ir::thread_edges(p, *edges);
  if (q) {
    usize insts = 0, phis = 0;
    for (const ir::Block& b : q->blocks) insts += b.insts.size(), phis += b.phis.size();
    out += std::to_string(q->blocks.size()) + " blocks " + std::to_string(insts) + " insts " + std::to_string(phis) +
           " phis";
  } else if (q.error().reason == ir::kUnreachableJoin) {
    out += "panic";
  } else {
    out += "err " + q.error().message();
  }
  return out;
}

int run(const char* what, const char* path, u64 limit) {
  std::FILE* in = std::fopen(path, "rb");
  if (!in) return 2;
  std::string text;
  char chunk[1 << 16];
  for (usize got; (got = std::fread(chunk, 1, sizeof chunk, in)) != 0;) text.append(chunk, got);
  std::fclose(in);
  const int mode = std::strcmp(what, "wave") == 0 ? 0 : std::strcmp(what, "counted") == 0 ? 1 : 2;
  usize at = 0;
  for (u64 c = 0; c < limit && at < text.size(); ++c) {
    usize end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    std::string_view line(text.data() + at, end - at);
    at = end + 1;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    // `wave64 vgprs` and the code's words in hex.
    std::vector<u32> fields;
    for (usize i = 0, k = 0; i <= line.size(); ++k) {
      usize j = line.find(' ', i);
      if (j == std::string_view::npos) j = line.size();
      fields.push_back(static_cast<u32>(std::strtoul(std::string(line.substr(i, j - i)).c_str(), nullptr, k < 2 ? 10 : 16)));
      i = j + 1;
    }
    if (fields.size() < 2) return 2;
    std::vector<u8> code;
    for (usize i = 2; i < fields.size(); ++i)
      for (u32 k = 0; k < 4; ++k) code.push_back(static_cast<u8>(fields[i] >> (8 * k)));
    (void)ir::detail::rename_failed();
    const auto p = ir::build(code, fields[0] == 1, static_cast<u16>(fields[1]));
    if (!p) {
      std::printf("%llu x\n", static_cast<unsigned long long>(c));
      continue;
    }
    const std::string out = mode == 0 ? wave_line(*p) : mode == 1 ? counted_line(*p) : threading_line(*p);
    std::printf("%llu%s\n", static_cast<unsigned long long>(c), out.c_str());
  }
  return 0;
}
}  // namespace program_cases
}  // namespace

// tools/refdiff_rules.cpp.
int rules_run(const char* what, const char* path, u64 limit);

int emit_run(int argc, char** argv) {
  const char* what = argc > 2 ? argv[2] : "";
  if (std::strcmp(what, "by-hash") == 0 || std::strcmp(what, "sites") == 0 || std::strcmp(what, "reads") == 0 ||
      std::strcmp(what, "key") == 0) {
    if (argc < 4) return 2;
    return rules_run(what, argv[3], argc > 4 ? std::strtoull(argv[4], nullptr, 10) : ~0ull);
  }
  if (std::strcmp(what, "wave") == 0 || std::strcmp(what, "counted") == 0 || std::strcmp(what, "threading") == 0) {
    if (argc < 4) return 2;
    return program_cases::run(what, argv[3], argc > 4 ? std::strtoull(argv[4], nullptr, 10) : ~0ull);
  }
  const u64 n = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 0;
  if (std::strcmp(what, "bitcode") == 0) return bitcode_cases(n);
  if (std::strcmp(what, "opt") == 0) return opt_cases(n);
  if (std::strcmp(what, "container") == 0) return container_cases(n);
  if (std::strcmp(what, "sampler") == 0) return sampler_cases(n);
  if (std::strcmp(what, "pairs") == 0) return pairs_cases(n);
  if (std::strcmp(what, "validator") == 0) return validator_cases();
  std::fprintf(stderr, "usage: refdiff emit bitcode|container|sampler|pairs <n> | emit validator | emit wave|counted|threading <file> [n]\n");
  return 2;
}
