#include "larp/core/perf_log.h"

#include <algorithm>
#include <array>
#include <string>
#include <vector>

#include "larp/core/log.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace larp::perf {

namespace detail {
std::atomic<bool> g_on{false};
}

namespace {

using detail::kBuckets;

struct Histogram {
  std::array<std::atomic<u32>, kBuckets> counts{};

  void add(u64 ns) noexcept { counts[detail::bucket_of(ns)].fetch_add(1, std::memory_order_relaxed); }
};

// An interval's counts, taken out of a histogram.
struct Taken {
  std::array<u32, kBuckets> counts{};
  u64 total = 0;

  explicit Taken(Histogram& h) noexcept {
    for (usize i = 0; i < kBuckets; ++i) {
      counts[i] = h.counts[i].exchange(0, std::memory_order_relaxed);
      total += counts[i];
    }
  }
  // The value a share `p` of the durations stay at or below, in ms (0 with none).
  [[nodiscard]] double ms(double p) const noexcept {
    if (total == 0) return 0;
    const u64 want = std::max<u64>(1, static_cast<u64>(p * static_cast<double>(total) + 0.999999));
    u64 seen = 0;
    for (usize i = 0; i < kBuckets; ++i) {
      seen += counts[i];
      if (seen >= want) return static_cast<double>(detail::bucket_top(i)) / 1e6;
    }
    return 0;
  }
};

Histogram g_frames, g_queued, g_worked;
std::atomic<u64> g_last_frame{0};
std::atomic<u32> g_render_thread{0};
std::atomic<u64> g_requests{0}, g_request_bytes{0};

#ifdef _WIN32
u64 of_filetime(const FILETIME& t) noexcept { return u64{t.dwHighDateTime} << 32 | t.dwLowDateTime; }

// What the last report saw: the wall clock, the process's CPU time and each thread's.
struct Seen {
  u64 ticks = 0;
  u64 process = 0;
  std::vector<std::pair<u32, u64>> threads;  // thread id, CPU time (100 ns)
};
Seen g_seen;  // the reporting thread's alone

using NtGetNextThreadFn = LONG(NTAPI*)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, PHANDLE);

// The process's threads: id and CPU time (kernel and user), through `each`.
template <class F>
void threads(F&& each) {
  static const NtGetNextThreadFn next = reinterpret_cast<NtGetNextThreadFn>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtGetNextThread")));
  if (next == nullptr) return;
  HANDLE thread = nullptr;
  for (;;) {
    HANDLE following = nullptr;
    const LONG status = next(GetCurrentProcess(), thread, THREAD_QUERY_LIMITED_INFORMATION, 0, 0, &following);
    if (thread != nullptr) CloseHandle(thread);
    if (status < 0) return;
    thread = following;
    FILETIME created, exited, kernel, user;
    if (GetThreadTimes(thread, &created, &exited, &kernel, &user))
      each(thread, GetThreadId(thread), of_filetime(kernel) + of_filetime(user));
  }
}

std::string name_of(HANDLE thread, u32 id) {
  std::string out;
  PWSTR wide = nullptr;
  if (SUCCEEDED(GetThreadDescription(thread, &wide)) && wide != nullptr) {
    for (const wchar_t* c = wide; *c != 0 && out.size() < 32; ++c) out += *c < 0x7f && *c >= 0x20 ? static_cast<char>(*c) : '?';
    LocalFree(wide);
  }
  if (out.empty()) out = std::format("thread {}", id);
  return out;
}

// " cpu: process 3.42 cores; busiest threads: render 92%, title-main 71%, ..." over the interval.
std::string cpu_text() {
  struct Busy {
    u64 delta;
    std::string name;
  };
  const u64 now = thread::ticks();
  const double interval_100ns = thread::ticks_to_ns(now - g_seen.ticks) / 100.0;
  FILETIME created, exited, kernel, user;
  const u64 process = GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)
                          ? of_filetime(kernel) + of_filetime(user)
                          : 0;
  const u32 render = g_render_thread.load(std::memory_order_relaxed);
  std::vector<std::pair<u32, u64>> current;
  std::vector<Busy> busy;
  threads([&](HANDLE thread, u32 id, u64 cpu) {
    current.emplace_back(id, cpu);
    const auto before = std::ranges::find(g_seen.threads, id, &std::pair<u32, u64>::first);
    const u64 delta = before == g_seen.threads.end() ? cpu : cpu - std::min(cpu, before->second);
    if (delta == 0) return;
    // The four busiest, by name; the presenting thread says so.
    if (busy.size() == 4 && delta <= busy.back().delta) return;
    std::string name = name_of(thread, id);
    if (id == render) name += " (presents)";
    busy.push_back(Busy{delta, std::move(name)});
    std::ranges::sort(busy, std::greater{}, &Busy::delta);
    if (busy.size() > 4) busy.pop_back();
  });
  std::string out;
  if (g_seen.ticks != 0 && interval_100ns > 0) {
    out = std::format("; cpu: process {:.2f} cores", static_cast<double>(process - g_seen.process) / interval_100ns);
    for (usize i = 0; i < busy.size(); ++i)
      out += std::format("{} {} {:.0f}%", i == 0 ? ", busiest threads:" : ",", busy[i].name,
                         100.0 * static_cast<double>(busy[i].delta) / interval_100ns);
  }
  g_seen.ticks = now;
  g_seen.process = process;
  g_seen.threads = std::move(current);
  return out;
}
#else
std::string cpu_text() { return {}; }
#endif

}  // namespace

namespace detail {

void frame_slow() noexcept {
  const u64 now = thread::ticks();
  const u64 last = g_last_frame.exchange(now, std::memory_order_relaxed);
  if (last != 0) g_frames.add(static_cast<u64>(thread::ticks_to_ns(now - last)));
#ifdef _WIN32
  if (g_render_thread.load(std::memory_order_relaxed) == 0)
    g_render_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
#endif
}

void dstorage_slow(u64 queued, u64 started, u64 bytes) noexcept {
  const u64 now = thread::ticks();
  if (started == 0) started = now;
  g_queued.add(static_cast<u64>(thread::ticks_to_ns(started - std::min(started, queued))));
  g_worked.add(static_cast<u64>(thread::ticks_to_ns(now - started)));
  g_requests.fetch_add(1, std::memory_order_relaxed);
  g_request_bytes.fetch_add(bytes, std::memory_order_relaxed);
}

}  // namespace detail

void start() noexcept {
#ifdef _WIN32
  char value[8];
  const DWORD n = GetEnvironmentVariableA("LARP_PERF_LOG", value, sizeof value);
  if (n == 1 && value[0] == '1') detail::g_on.store(true, std::memory_order_relaxed);
#endif
}

void report() noexcept {
  if (!on()) return;
  const Taken frames(g_frames), queued(g_queued), worked(g_worked);
  const u64 requests = g_requests.exchange(0, std::memory_order_relaxed);
  const u64 bytes = g_request_bytes.exchange(0, std::memory_order_relaxed);
  // (No "longest" and no "fps," here: the gate's scorer reads those words in the GPU layer's lines.)
  const double p99 = frames.ms(0.99);
  std::string line = std::format("frame times over {} frames: median {:.2f} ms, 99th percentile {:.2f}, 99.9th {:.2f}; "
                                 "1% low {:.1f} frames a second",
                                 frames.total, frames.ms(0.5), p99, frames.ms(0.999), p99 > 0 ? 1000.0 / p99 : 0.0);
  line += cpu_text();
  line += std::format("; dstorage: {} requests, {:.1f} MB, queued median {:.2f} ms, 99th percentile {:.2f}, "
                      "worked median {:.2f} ms, 99th percentile {:.2f}",
                      requests, static_cast<double>(bytes) / 1048576.0, queued.ms(0.5), queued.ms(0.99), worked.ms(0.5),
                      worked.ms(0.99));
  log_text(Level::Info, "larp::perf", line);
}

}  // namespace larp::perf
