// larp_bench: micro-benchmarks of the CPU paths a title hits while it streams and plays, on fixed seeded
// inputs. The Rust harness's `bench` mode (refdiff-rs src/bench.rs) runs the released Rust on the same inputs
// and prints the same table, so the two can be read side by side (tools/bench-compare.py).
//
//   larp_bench --zlib <bench-zlib.bin> --programs <structure_programs_1500.txt> --scratch <dir>
//              [--reps N] [--only <part of a name>] [--core N]
//
// Method: the thread is pinned to one core at high priority; each benchmark is warmed up for 200 ms, then
// timed N times (25 by default), each time over as many calls as take about 2 ms; the table has the median
// and the 90th percentile in ns per operation and the median as MB/s of the bytes the operation produces.
// `check` is a hash of what the operation made: it must be the same in both programs' tables.
//
// The log benchmarks write their lines to stderr, as the program does: redirect it to a file.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/base.h"
#include "larp/core/crc32.h"
#include "larp/core/hash.h"
#include "larp/core/log.h"
#include "larp/core/perf_log.h"
#include "larp/core/platform.h"
#include "larp/formats/bcpack.h"
#include "larp/formats/deflate.h"
#include "larp/formats/texture.h"
#include "larp/formats/xma.h"
#include "larp/gpu/descriptor_record.h"
#include "larp/hle/modules/dstorage.h"
#include "larp/hle/modules/dstorage/store.h"
#include "larp/hle/modules/files.h"
#include "larp/pipeline/cache.h"
#include "larp/shader/ir.h"
#include "larp/shader/structure.h"

#ifdef _WIN32
#include <windows.h>
#endif

using namespace larp;

namespace {

struct Rng {
  u64 s;
  u64 next() {
    s += 0x9e3779b97f4a7c15ULL;
    return mix64(s);
  }
};

std::vector<u8> fill(u64 seed, usize n) {
  Rng rng{seed};
  std::vector<u8> out(n);
  for (auto& b : out) b = static_cast<u8>(rng.next());
  return out;
}

// FNV-1a over 64-bit words (and the tail's bytes): the table's `check`.
u64 check_of(std::span<const u8> bytes) {
  u64 h = 0xcbf29ce484222325ULL;
  usize i = 0;
  for (; i + 8 <= bytes.size(); i += 8) {
    u64 w;
    std::memcpy(&w, bytes.data() + i, 8);
    h = (h ^ w) * 0x100000001b3ULL;
  }
  for (; i < bytes.size(); ++i) h = (h ^ bytes[i]) * 0x100000001b3ULL;
  return h;
}

struct Options {
  std::string zlib, programs, scratch, only;
  usize reps = 25;
  unsigned core = 4;
};
Options g_opt;

double now_ns() {
  return static_cast<double>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// One benchmark: `op` does `items` operations that make `bytes` bytes in all (0: no MB/s) and returns its check.
// `after`, if any, runs untimed after every call.
void bench(std::string_view name, u64 bytes, u64 items, const std::function<u64()>& op,
           const std::function<void()>& after = {}) {
  if (!g_opt.only.empty() && name.find(g_opt.only) == std::string_view::npos) return;
  auto timed = [&](usize calls) {
    double total = 0;
    for (usize i = 0; i < calls; ++i) {
      const double t0 = now_ns();
      (void)op();
      total += now_ns() - t0;
      if (after) after();
    }
    return total;
  };
  const u64 check = op();
  if (after) after();
  // Warm-up: 200 ms, three calls at least; its last calls size a sample.
  double spent = 0, one = 0;
  for (usize i = 0; i < 3 || spent < 200e6; ++i) {
    one = timed(1);
    spent += one;
  }
  const usize calls = std::clamp<usize>(static_cast<usize>(2e6 / std::max(one, 1.0)), 1, usize{1} << 20);
  std::vector<double> samples(g_opt.reps);
  for (auto& s : samples) s = timed(calls) / static_cast<double>(calls) / static_cast<double>(items);
  std::ranges::sort(samples);
  const double median = samples[samples.size() / 2];
  const double p90 = samples[std::min(samples.size() - 1, samples.size() * 9 / 10)];
  std::string rate = "-";
  if (bytes != 0) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.0f", static_cast<double>(bytes) / static_cast<double>(items) / median * 1e9 / 1048576.0);
    rate = buf;
  }
  std::printf("| %.*s | %.1f | %.1f | %s | %016llx |\n", static_cast<int>(name.size()), name.data(), median, p90,
              rate.c_str(), static_cast<unsigned long long>(check));
  std::fflush(stdout);
}

// ---- textures ----

void texture_benches() {
  struct Case {
    const char* name;
    u32 width, height, element_bytes, block;
    tex::Swizzle swizzle;
  };
  const Case cases[] = {
      {"rgba8 1024x1024 64KB_S", 1024, 1024, 4, 1, tex::Swizzle::k64kbS},
      {"bc7 2048x2048 64KB_S", 2048, 2048, 16, 4, tex::Swizzle::k64kbS},
      {"bc1 2048x2048 4KB_S", 2048, 2048, 8, 4, tex::Swizzle::k4kbS},
      {"rgba8 1024x1024 64KB_D", 1024, 1024, 4, 1, tex::Swizzle::k64kbD},
  };
  u64 seed = 0x7e01;
  for (const Case& c : cases) {
    const tex::Desc desc{tex::Dimension::Tex2d, c.width, c.height, 1, 1, c.element_bytes, c.block, 1, c.swizzle};
    const auto layout = tex::Layout::make(desc);
    if (!layout || !layout->addressable()) {
      std::fprintf(stderr, "texture %s: no layout\n", c.name);
      continue;
    }
    const usize row_pitch = usize{c.width / c.block} * c.element_bytes;
    const usize rows = c.height / c.block;
    const std::vector<u8> tiled = fill(seed++, static_cast<usize>(layout->size));
    std::vector<u8> linear(row_pitch * rows);
    bench(std::string("tex.detile ") + c.name, linear.size(), 1, [&] {
      if (!layout->detile(tiled, 0, 0, linear, row_pitch, row_pitch * rows)) return u64{0};
      return check_of(linear);
    });
    std::vector<u8> back(tiled.size());
    bench(std::string("tex.tile ") + c.name, linear.size(), 1, [&] {
      if (!layout->tile(back, 0, 0, linear, row_pitch, row_pitch * rows)) return u64{0};
      return check_of(back);
    });
  }
}

// ---- BCPack ----

// A stream has no header and nearly any bytes decode, so a seeded 64 KiB stream stands for a request's: of
// seeds 0 to 7, the one that decodes the most blocks (a power of two of them).
void bcpack_benches() {
  const auto tables = bcpack::builtin();
  if (!tables) return;
  for (const u8 bc : {u8{1}, u8{3}, u8{5}, u8{7}}) {
    const usize block = (bc == 1 || bc == 4) ? 8 : 16;
    std::vector<u8> best_src;
    usize best_blocks = 0;
    for (u64 seed = 0; seed < 8; ++seed) {
      const std::vector<u8> src = fill(0xbc00 + bc * 16 + seed, 64 << 10);
      for (usize blocks = usize{1} << 17; blocks > best_blocks; blocks >>= 1) {
        std::vector<u8> dst(blocks * block);
        if (bcpack::decode(bc, src, dst, **tables)) {
          best_blocks = blocks;
          best_src = src;
          break;
        }
      }
    }
    if (best_blocks == 0) continue;
    std::vector<u8> dst(best_blocks * block);
    bench("bcpack.decode bc" + std::to_string(bc) + " 64 KiB stream", dst.size(), 1, [&] {
      if (!bcpack::decode(bc, best_src, dst, **tables)) return u64{0};
      return check_of(dst);
    });
  }
}

// ---- zlib ----

std::vector<u8> read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<u8>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void zlib_benches() {
  const std::vector<u8> c = read_file(g_opt.zlib);
  if (c.size() < 4) {
    std::fprintf(stderr, "zlib corpus missing (--zlib, tools/bench-corpus.py)\n");
    return;
  }
  auto u32at = [&](usize p) {
    u32 v;
    std::memcpy(&v, c.data() + p, 4);
    return v;
  };
  static constexpr const char* kNames[] = {"blocks", "dense", "sparse"};
  const u32 n = u32at(0);
  usize p = 4;
  for (u32 i = 0; i < n && i < 3; ++i) {
    const usize out_len = u32at(p), len = u32at(p + 4);
    const auto src = std::span<const u8>(c).subspan(p + 8, len);
    p += 8 + len;
    std::vector<u8> out(out_len);
    bench(std::string("zlib.inflate ") + kNames[i] + " 64 KiB stream", out_len, 1, [&] {
      const auto w = deflate::zlib_inflate(src, out);
      return w ? check_of(std::span<const u8>(out).first(*w)) : u64{0};
    });
  }
}

// ---- XMA ----

// Seeded frames a new decoder decodes without an error: 64 stereo ones, then decoded in a row.
void xma_benches() {
  for (const usize channels : {usize{2}, usize{1}}) {
    Rng rng{0x0a0a + channels};
    std::vector<std::vector<u8>> frames;
    while (frames.size() < 64) {
      std::vector<u8> data(1500);
      for (auto& b : data) b = static_cast<u8>(rng.next());
      xma::Decoder d(channels, 48000);
      std::vector<i16> out;
      if (d.decode(data, data.size() * 8, out)) frames.push_back(std::move(data));
    }
    xma::Decoder d(channels, 48000);
    std::vector<i16> out;
    const u64 bytes = frames.size() * xma::kFrameSamples * channels * 2;
    bench(channels == 2 ? "xma.decode stereo frame" : "xma.decode mono frame", bytes, frames.size(), [&] {
      d.reset();
      out.clear();
      u64 ok = 0;
      for (const auto& f : frames) ok += d.decode(f, f.size() * 8, out) ? 1 : 0;
      return check_of(std::span<const u8>(reinterpret_cast<const u8*>(out.data()), out.size() * 2)) ^ ok;
    });
  }
}

// ---- CRC-32 and BLAKE3 ----

void hash_benches() {
  const std::vector<u8> data = fill(0xc3c, 512 << 10);
  bench("crc32 512 KiB (a stored result's check)", data.size(), 1, [&] { return u64{crc32(0, data)}; });
  bench("crc32 68 B (an index record)", 68, 1, [&] { return u64{crc32(0, std::span<const u8>(data).first(68))}; });

  struct Shader final : pipeline::Converter {
    [[nodiscard]] std::string_view id() const noexcept override { return "shader.dxil"; }
    [[nodiscard]] u32 version() const noexcept override { return 7; }
    [[nodiscard]] Result<std::vector<u8>> convert(std::span<const u8>) const noexcept override { return std::vector<u8>{}; }
  };
  const Shader converter;
  for (const usize len : {usize{256}, usize{4096}, usize{65536}}) {
    bench("blake3 cache key " + std::to_string(len) + " B", len, 1, [&] {
      const auto key = pipeline::CacheKey::of(converter, std::span<const u8>(data).first(len));
      u64 v;
      std::memcpy(&v, key.hash.data(), 8);
      return v;
    });
  }
}

// ---- the DirectStorage result store ----

namespace st = hle::dstorage::store;

st::FileId fake_file(std::string_view path) {
  st::FileId id;
  id.path = path;
  id.path_hash = st::detail::fnv(std::span<const u8>(reinterpret_cast<const u8*>(id.path.data()), id.path.size()));
  id.size = 123'456;
  id.time = 789'012;
  return id;
}

hle::dstorage::Request fake_request(u64 offset, usize len) {
  hle::dstorage::Request r{};
  r.options = hle::dstorage::kBcpack;
  r.destination_size = static_cast<u32>(len);
  r.offset = offset;
  r.source_size = static_cast<u32>(len / 2);
  return r;
}

void store_benches() {
  const Path dir = Path(g_opt.scratch) / "bench-store-cpp";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  {
    st::detail::Private store(dir, u64{4} << 30);
    if (!store.load()) {
      std::fprintf(stderr, "store: cannot open %s\n", dir.string().c_str());
      return;
    }
    const st::FileId file = fake_file("g:\\data\\bench.rpf");
    // 20,000 small entries for the index, as a session's store has, then the two read back.
    const std::vector<u8> small = fill(0x5701, 64);
    for (u64 i = 0; i < 20'000; ++i) (void)store.append(file, fake_request(0x100'0000 + i * 64, 64), small);
    const std::vector<u8> big = fill(0x5702, 512 << 10), chunk = fill(0x5703, 64 << 10);
    (void)store.append(file, fake_request(0x1000, big.size()), big);
    (void)store.append(file, fake_request(0x2000, chunk.size()), chunk);

    Rng rng{0x5704};
    bench("dstore.lookup key + index (hit)", 0, 1024, [&] {
      u64 found = 0;
      for (usize i = 0; i < 1024; ++i)
        found += store.holds(file, fake_request(0x100'0000 + (rng.next() % 20'000) * 64, 64)) ? 1 : 0;
      return found;
    });
    bench("dstore.lookup key + index (miss)", 0, 1024, [&] {
      u64 found = 0;
      for (usize i = 0; i < 1024; ++i)
        found += store.holds(file, fake_request(0x900'0000 + (rng.next() % 20'000) * 64, 64)) ? 1 : 0;
      return found;
    });
    bench("dstore.get 512 KiB (read + check)", big.size(), 1, [&] {
      const auto got = store.get(file, fake_request(0x1000, big.size()));
      return got ? check_of(got->bytes().first(64)) : u64{0};
    });
    bench("dstore.get 64 KiB (read + check)", chunk.size(), 1, [&] {
      const auto got = store.get(file, fake_request(0x2000, chunk.size()));
      return got ? check_of(got->bytes().first(64)) : u64{0};
    });
    u64 next = 0;
    bench("dstore.put 64 KiB (append)", chunk.size(), 1, [&] {
      return static_cast<u64>(store.append(file, fake_request(0x4000'0000 + (next++) * 0x10000, chunk.size()), chunk));
    });
    st::detail::forget_reader_for_tests();
  }
  std::filesystem::remove_all(dir, ec);
}

// ---- descriptor records ----

// What follows `G:` in a title's path: two to five folders and a file. `dotted` gives it `/`, `.` and `..`.
std::wstring title_tail(Rng& rng, bool dotted) {
  static constexpr std::wstring_view kWords[10] = {L"data", L"levels",   L"common", L"x64", L"audio",
                                                   L"sfx",  L"textures", L"update", L"dlc", L"patch"};
  std::wstring tail;
  const u64 depth = 2 + rng.next() % 4;
  for (u64 i = 0; i < depth; ++i) {
    tail.push_back(dotted && i % 2 == 1 ? L'/' : L'\\');
    tail += kWords[rng.next() % 10];
    if (dotted && i == 0) tail += L"\\.";
    if (dotted && i == 1) tail += L"\\..";
  }
  tail += L"\\f" + std::to_wstring(rng.next() % 100'000) + L".rpf";
  return tail;
}

u64 path_check(u64 acc, const std::wstring* path) {
  if (path != nullptr)
    for (const wchar_t unit : *path) acc = (acc ^ u64{static_cast<u16>(unit)}) * 0x100000001b3ULL;
  // The released functions count the NUL they end the path with.
  return (acc ^ (path != nullptr ? path->size() + 1 : 0)) * 0x100000001b3ULL;
}

// The virtual-drive path rewrite: every file the title opens goes through translate.
void files_benches() {
  namespace f = hle::files;
  const std::wstring root = L"D:\\Games\\Title";
  f::mount_at('G', Path(root));
  Rng rng{0xf11e};
  std::vector<std::wstring> plain(256), dotted(256), mounted(256), host(256);
  for (auto& t : plain) t = title_tail(rng, false);
  for (auto& t : dotted) t = title_tail(rng, true);
  for (auto& t : mounted) t = L"G:" + title_tail(rng, false);
  for (auto& t : host) t = L"C:\\Users\\Public" + title_tail(rng, false);
  bench("files.rewrite_with_root (a title path to its host path)", 0, 256, [&] {
    u64 acc = 0;
    for (const auto& tail : plain) {
      const std::wstring out = f::detail::rewrite_with_root(root, false, tail);
      acc = path_check(acc, &out);
    }
    return acc;
  });
  bench("files.rewrite_with_root verbatim (/, . and .. resolved)", 0, 256, [&] {
    u64 acc = 0;
    for (const auto& tail : dotted) {
      const std::wstring out = f::detail::rewrite_with_root(root, true, tail);
      acc = path_check(acc, &out);
    }
    return acc;
  });
  bench("files.translate G:\\... (a mounted drive)", 0, 256, [&] {
    u64 acc = 0;
    for (const auto& path : mounted) {
      const auto out = f::translate(path);
      acc = path_check(acc, out ? &*out : nullptr);
    }
    return acc;
  });
  bench("files.translate C:\\... (a host path, left alone)", 0, 256, [&] {
    u64 acc = 0;
    for (const auto& path : host) {
      const auto out = f::translate(path);
      acc = path_check(acc, out ? &*out : nullptr);
    }
    return acc;
  });
}

void descriptor_benches() {
  namespace d = gpu::descriptor;
  struct Placed {
    bool unordered;
    std::array<u32, 14> resource;
    std::array<u32, 16> desc;
  };
  Rng rng{0xde5c};
  std::vector<Placed> views(4096);
  for (Placed& v : views) {
    v.unordered = rng.next() % 4 == 0;
    for (u32& w : v.resource) w = static_cast<u32>(rng.next());
    for (u32& w : v.desc) w = static_cast<u32>(rng.next());
    v.desc[1] = static_cast<u32>(rng.next() % 12);
  }
  bench("descriptor.shape normalize + key + hash", 0, views.size(), [&] {
    u64 acc = 0;
    for (const Placed& v : views) {
      const d::Shaped s = d::shape_of(v.unordered, v.resource, v.desc);
      acc = (acc ^ d::shape_hash(s.shape) ^ s.address) * 0x100000001b3ULL;
    }
    return acc;
  });
  std::vector<std::pair<u64, u32>> constants(4096);
  for (auto& [address, size] : constants) {
    address = rng.next() >> 17;
    size = static_cast<u32>(rng.next() % (rng.next() % 2 ? 4096 : 5 << 20));
  }
  bench("descriptor.constant record words", 0, constants.size(), [&] {
    u64 acc = 0;
    for (const auto& [address, size] : constants) {
      const auto w = d::constant_words(address, size);
      acc = (acc ^ (w ? u64{(*w)[0]} | u64{(*w)[1]} << 32 : 1)) * 0x100000001b3ULL;
    }
    return acc;
  });
}

// ---- shader passes ----

void shader_benches() {
  namespace ir = shader::ir;
  std::ifstream in(g_opt.programs);
  if (!in) {
    std::fprintf(stderr, "shader programs missing (--programs)\n");
    return;
  }
  struct Source {
    bool wave64;
    u16 vgprs;
    std::vector<u8> code;
  };
  std::vector<Source> sources;
  std::vector<ir::Program> programs;
  std::string line;
  u64 bytes = 0;
  while (std::getline(in, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    Source s{};
    usize at = 0, field = 0;
    while (at <= line.size()) {
      usize end = line.find(' ', at);
      if (end == std::string::npos) end = line.size();
      const std::string part = line.substr(at, end - at);
      if (field == 0) {
        s.wave64 = part == "1";
      } else if (field == 1) {
        s.vgprs = static_cast<u16>(std::strtoul(part.c_str(), nullptr, 10));
      } else {
        const u32 w = static_cast<u32>(std::strtoul(part.c_str(), nullptr, 16));
        for (u32 k = 0; k < 4; ++k) s.code.push_back(static_cast<u8>(w >> (8 * k)));
      }
      ++field;
      at = end + 1;
    }
    // Only the programs both passes take, so no call ends in an error (the Rust's would be a caught panic).
    auto built = ir::build(s.code, s.wave64, s.vgprs);
    if (!built || !shader::structure::structure(*built)) continue;
    bytes += s.code.size();
    programs.push_back(std::move(*built));
    sources.push_back(std::move(s));
  }
  bench("shader.ir build (" + std::to_string(sources.size()) + " programs)", bytes, sources.size(), [&] {
    u64 blocks = 0;
    for (const Source& s : sources) {
      const auto p = ir::build(s.code, s.wave64, s.vgprs);
      blocks += p ? p->blocks.size() : 0;
    }
    return blocks;
  });
  bench("shader.structure (" + std::to_string(programs.size()) + " programs)", bytes, programs.size(), [&] {
    u64 exits = 0;
    for (const ir::Program& p : programs) {
      const auto s = shader::structure::structure(p);
      exits += s ? s->exits.size() : 0;
    }
    return exits;
  });
}

// ---- the log ----

void log_benches() {
  log_init(LogOptions{});
  constexpr usize kLines = 1000;
  const u64 frames = 250;
  const double median_ms = 16.6;
  const std::string_view card = "busy";
  auto emit = [&] {
    for (usize i = 0; i < kLines; ++i)
      LARP_LOG_RATE(Info, 1, 0, "larp_gpu::host", "times between presents", LARP_KV(frames), LARP_KV(median_ms),
                    LARP_KV(card));
  };
  // The calling thread's share (the writer thread formats and writes), then the whole line.
  bench("log.line on the calling thread", 0, kLines, [&] {
    emit();
    return u64{kLines};
  }, [] { log_flush(); });
  bench("log.line written", 0, kLines, [&] {
    emit();
    log_flush();
    return u64{kLines};
  });
  // A line of the GPU layer's, formatted there and written by the caller (log_text).
  const std::string text = "times between presents over 250 frames: shortest 2.4 ms, median 16.6, 95th percentile 18.2";
  bench("log.text written (a GPU layer line)", 0, kLines, [&] {
    for (usize i = 0; i < kLines; ++i) log_text(Level::Info, "larp_gpu::host", text);
    return u64{kLines};
  });
  // The LARP_PERF_LOG hooks (C++ only): what a present and a DirectStorage request pay while it is off, and
  // while it is on; then the interval's line itself (the process's threads walked, one line written).
  auto hooks = [] {
    u64 acc = 0;
    for (usize i = 0; i < 1000; ++i) {
      perf::frame();
      const u64 submitted = perf::stamp(), started = perf::stamp();
      perf::dstorage_done(submitted, started, 65536);
      acc += submitted != 0;
    }
    return acc;
  };
  bench("perf hooks off: a present + a request", 0, 1000, hooks);
#ifdef _WIN32
  SetEnvironmentVariableA("LARP_PERF_LOG", "1");
#endif
  perf::start();
  bench("perf hooks on: a present + a request", 0, 1000, hooks);
  bench("perf report line (every 5 s when on)", 0, 1, [&] {
    (void)hooks();
    perf::report();
    return u64{1};
  });
  log_shutdown();
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string_view key = argv[i];
    if (key == "--zlib") g_opt.zlib = argv[i + 1];
    else if (key == "--programs") g_opt.programs = argv[i + 1];
    else if (key == "--scratch") g_opt.scratch = argv[i + 1];
    else if (key == "--only") g_opt.only = argv[i + 1];
    else if (key == "--reps") g_opt.reps = std::max<usize>(3, std::strtoull(argv[i + 1], nullptr, 10));
    else if (key == "--core") g_opt.core = static_cast<unsigned>(std::strtoul(argv[i + 1], nullptr, 10));
  }
  if (g_opt.scratch.empty()) g_opt.scratch = ".";
#ifdef _WIN32
  SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR{1} << g_opt.core);
  SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif
  std::printf("| benchmark | median ns/op | p90 ns/op | MB/s | check |\n|---|---:|---:|---:|---|\n");
  texture_benches();
  bcpack_benches();
  zlib_benches();
  xma_benches();
  hash_benches();
  store_benches();
  files_benches();
  descriptor_benches();
  shader_benches();
  log_benches();
  return 0;
}
