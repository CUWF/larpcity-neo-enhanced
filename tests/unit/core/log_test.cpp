#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

#include "check.h"
#include "larp/core/log.h"

using namespace larp;

namespace {
std::string read_all(const Path& p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}
usize count(const std::string& s, std::string_view needle) {
  usize n = 0;
  for (usize at = s.find(needle); at != std::string::npos; at = s.find(needle, at + 1)) ++n;
  return n;
}
Path fresh(const char* name) {
  const Path dir = std::filesystem::current_path() / "larp-unit";  // the build folder (F:)
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const Path p = dir / name;
  std::filesystem::remove(p, ec);
  return p;
}
}  // namespace

TEST(log_rate_limit_and_suppressed_count) {
  const Path p = fresh("rate.log");
  log_init({.file = p, .cap = Level::Debug, .json = false, .echo_stderr = false});
  for (int i = 0; i < 1000; ++i) LARP_LOG_RATE(Info, 3, 1, "unit", "hot site", log_arg("i", i));
  for (int i = 0; i < 5; ++i) LARP_LOG_ONCE(Warn, "unit", "once only");
  LARP_LOG(Trace, "unit", "above the cap");  // filtered
  log_flush();
  const auto stats = log_stats();
  log_shutdown();
  const std::string s = read_all(p);
  CHECK(count(s, "hot site") == 3);  // the burst, then nothing within the second
  CHECK(count(s, "once only") == 1);
  CHECK(count(s, "above the cap") == 0);
  CHECK(count(s, "i=2") == 1);
  CHECK(stats.written == 4);
}

TEST(log_json_escapes_and_types) {
  const Path p = fresh("json.log");
  log_init({.file = p, .cap = Level::Info, .json = true, .echo_stderr = false});
  const std::string_view quoted = "say \"hi\"\n";
  const double ratio = 0.5;
  const bool ok = true;
  const i32 neg = -42;
  void* ptr = reinterpret_cast<void*>(0x1234);
  LARP_LOG(Info, "unit", "typed", LARP_KV(quoted), LARP_KV(ratio), LARP_KV(ok), LARP_KV(neg), LARP_KV(ptr));
  log_flush();
  log_shutdown();
  const std::string s = read_all(p);
  CHECK(s.find(R"("quoted":"say \"hi\"\n")") != std::string::npos);
  CHECK(s.find(R"("ratio":0.5)") != std::string::npos);
  CHECK(s.find(R"("ok":true)") != std::string::npos);
  CHECK(s.find(R"("neg":-42)") != std::string::npos);
  CHECK(s.find(R"("ptr":"0x1234")") != std::string::npos);
  CHECK(s.find(R"("level":"INFO","module":"unit")") != std::string::npos);
}

TEST(log_many_producers_no_loss_or_tear) {
  const Path p = fresh("mpsc.log");
  log_init({.file = p, .cap = Level::Info, .json = false, .echo_stderr = false, .queue_records = 1 << 16});
  constexpr int kThreads = 8, kEach = 2000;
  std::vector<std::thread> ts;
  for (int t = 0; t < kThreads; ++t)
    ts.emplace_back([t] {
      for (int i = 0; i < kEach; ++i) LARP_LOG_RATE(Info, 1, 0, "unit", "mp", log_arg("t", t), log_arg("i", i));
    });
  for (auto& t : ts) t.join();
  log_flush();
  const auto stats = log_stats();
  char tail[200];
  const usize n = log_tail(tail);
  log_shutdown();
  const std::string s = read_all(p);
  CHECK(stats.dropped_full + stats.written == kThreads * kEach);
  CHECK(count(s, " mp ") == stats.written);
  CHECK(stats.dropped_full == 0);  // the queue is large enough here
  // Every line complete: as many newlines as records.
  CHECK(count(s, "\n") == stats.written);
  CHECK(n > 0 && std::string_view(tail, n).find("mp") != std::string_view::npos);
}

TEST(log_full_queue_drops_not_blocks) {
  const Path p = fresh("full.log");
  log_init({.file = p, .cap = Level::Info, .json = false, .echo_stderr = false, .queue_records = 64});
  for (int i = 0; i < 100000; ++i) LARP_LOG_RATE(Info, 1, 0, "unit", "flood", log_arg("i", i));
  log_flush();
  const auto stats = log_stats();
  log_shutdown();
  CHECK(stats.written + stats.dropped_full == 100000);
  CHECK(stats.written >= 64);
}

namespace {
std::string made(char c) { return std::string(40, c) + "-end"; }
}  // namespace

// A std::string returned by a call, passed straight in: its text must be
// copied before the temporary goes (the macro emits in one full-expression).
TEST(log_temporary_string_arguments_survive) {
  const Path p = fresh("temporary.log");
  log_init({.file = p, .cap = Level::Info, .json = false, .echo_stderr = false});
  LARP_LOG(Info, "unit", "temporaries", log_arg("a", made('a')), log_arg("b", made('b')),
           log_arg("p", Path(L"F:/some/dir").string()));
  LARP_LOG(Info, "unit", "no arguments");
  log_flush();
  log_shutdown();
  const std::string s = read_all(p);
  CHECK(s.find(made('a')) != std::string::npos);
  CHECK(s.find(made('b')) != std::string::npos);
  CHECK(s.find("F:/some/dir") != std::string::npos);
  CHECK(s.find("no arguments") != std::string::npos);
}
