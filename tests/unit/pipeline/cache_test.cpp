#include <atomic>
#include <chrono>
#include <thread>
#include <vector>
#include <filesystem>
#include <string_view>

#include "check.h"
#include "larp/pipeline/cache.h"

using namespace larp;

namespace {

struct Upper final : pipeline::Converter {
  std::string_view name;
  u32 ver;
  mutable std::atomic<int> runs{0};
  bool fail = false;
  Upper(std::string_view n, u32 v) : name(n), ver(v) {}
  std::string_view id() const noexcept override { return name; }
  u32 version() const noexcept override { return ver; }
  Result<std::vector<u8>> convert(std::span<const u8> in) const noexcept override {
    ++runs;
    if (fail) return err(Errc::Malformed);
    std::vector<u8> out(in.begin(), in.end());
    for (u8& c : out)
      if (c >= 'a' && c <= 'z') c = static_cast<u8>(c - 32);
    return out;
  }
};

std::span<const u8> bytes(std::string_view s) { return {reinterpret_cast<const u8*>(s.data()), s.size()}; }

}  // namespace

// Keys from the Rust (refdiff-rs `cache-key`), so caches stay shared.
TEST(pipeline_cache_key_matches_rust) {
  CHECK(pipeline::CacheKey::of(Upper("texture.detile", 3), bytes("hello")).hex() ==
        "f7a7f7d3af74c1e4e3f99508d5fe33319b10f50fbf32a1478ad1fa46d73d7db2");
  CHECK(pipeline::CacheKey::of(Upper("a", 0), {}).hex() ==
        "9f44a4c4393e4999cfc64ff3dfbd032abb62cb458978cbd2dfbee74b77161054");
}

TEST(pipeline_cache_converts_once_and_keys_on_version) {
  std::error_code ec;
  // Under the temporary folder: a cache inside a source tree is refused (rule #1), and a build folder may be
  // inside the checkout.
  const Path root = std::filesystem::temp_directory_path(ec) / "larp-pipeline-test";
  std::filesystem::remove_all(root, ec);
  auto cache = pipeline::Cache::open(root);
  REQUIRE(cache.has_value());
  Upper up("t.upper", 1);
  auto a = cache->get_or_convert(up, bytes("abc"));
  REQUIRE(a.has_value());
  auto b = cache->get_or_convert(up, bytes("abc"));
  REQUIRE(b.has_value());
  CHECK(*a == *b && up.runs == 1);
  CHECK(std::filesystem::file_size(*a, ec) == 3);
  CHECK(a->parent_path().filename().string().size() == 2);
  Upper up2("t.upper", 2);
  auto c = cache->get_or_convert(up2, bytes("abc"));
  REQUIRE(c.has_value());
  CHECK(*c != *a && up2.runs == 1);
  Upper bad("t.bad", 1);
  bad.fail = true;
  CHECK(!cache->get_or_convert(bad, bytes("abc")));
  CHECK(!std::filesystem::exists(cache->path_for(pipeline::CacheKey::of(bad, bytes("abc"))), ec));
  std::filesystem::remove_all(root, ec);
}

// cache.rs (release): one conversion for callers that miss on one key at
// once, keys apart convert side by side, a failed conversion can be tried
// again and leaves no flight behind.
TEST(pipeline_cache_concurrent_misses_convert_once) {
  struct Slow final : pipeline::Converter {
    mutable std::atomic<int> runs{0};
    mutable std::atomic<int> inside{0};
    mutable std::atomic<int> most{0};
    mutable std::atomic<bool> fail_once{false};
    std::string_view id() const noexcept override { return "t.slow"; }
    u32 version() const noexcept override { return 1; }
    Result<std::vector<u8>> convert(std::span<const u8> in) const noexcept override {
      ++runs;
      const int now = ++inside;
      int seen = most.load();
      while (now > seen && !most.compare_exchange_weak(seen, now)) {
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      --inside;
      if (fail_once.exchange(false)) return err(Errc::Malformed);
      return std::vector<u8>(in.rbegin(), in.rend());
    }
  };
  std::error_code ec;
  const Path root = std::filesystem::temp_directory_path(ec) / "larp-pipeline-flight-test";
  std::filesystem::remove_all(root, ec);
  auto cache = pipeline::Cache::open(root);
  REQUIRE(cache.has_value());
  Slow slow;
  {
    std::vector<std::thread> workers;
    std::atomic<int> ok{0};
    for (int i = 0; i < 16; ++i) {
      workers.emplace_back([&] {
        const auto p = cache->get_or_convert(slow, bytes("test"));
        if (p && std::filesystem::file_size(*p) == 4) ++ok;
      });
    }
    for (auto& w : workers) w.join();
    CHECK(ok == 16);
    CHECK(slow.runs == 1);
  }
  const Path warm = cache->path_for(pipeline::CacheKey::of(slow, bytes("test")));
  CHECK(!pipeline::detail::in_flight(warm));
  // Two keys: both conversions are inside at the same time.
  slow.most = 0;
  {
    std::thread a([&] { CHECK(cache->get_or_convert(slow, bytes("one")).has_value()); });
    std::thread b([&] { CHECK(cache->get_or_convert(slow, bytes("two")).has_value()); });
    a.join();
    b.join();
  }
  CHECK(slow.most == 2);
  // A failed conversion publishes nothing, leaves no flight, and the next call converts.
  slow.fail_once = true;
  const int before = slow.runs;
  CHECK(!cache->get_or_convert(slow, bytes("retry")));
  const Path retry = cache->path_for(pipeline::CacheKey::of(slow, bytes("retry")));
  CHECK(!pipeline::detail::in_flight(retry));
  CHECK(cache->get_or_convert(slow, bytes("retry")).has_value());
  CHECK(slow.runs == before + 2);
  std::filesystem::remove_all(root, ec);
}
