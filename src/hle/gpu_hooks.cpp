#include "larp/hle/gpu_hooks.h"

#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

namespace larp::hle {
namespace {

struct State {
  std::mutex mu;
  GpuHooks hooks;
  void (*frame_thread)() = nullptr;      // registered before the GPU layer came
  std::vector<void (*)()> reports;       // likewise
};
State& state() {
  static State* s = new State;  // used from title threads until exit
  return *s;
}

}  // namespace

void set_gpu_hooks(const GpuHooks& hooks) noexcept {
  State& s = state();
  void (*frame)() = nullptr;
  std::vector<void (*)()> reports;
  {
    std::lock_guard lock(s.mu);
    s.hooks = hooks;
    frame = std::exchange(s.frame_thread, nullptr);
    reports.swap(s.reports);
  }
  if (frame && hooks.on_frame_thread) hooks.on_frame_thread(frame);
  if (hooks.on_report)
    for (auto r : reports) hooks.on_report(r);
}

const GpuHooks& gpu_hooks() noexcept { return state().hooks; }

void kernel_write_begins(uptr at, usize len) noexcept {
  if (auto f = gpu_hooks().kernel_write_begins) f(at, len);
}
void kernel_wrote(uptr at, usize len) noexcept {
  if (auto f = gpu_hooks().kernel_wrote) f(at, len);
}

TitleMemoryReading::TitleMemoryReading(uptr at, usize len) noexcept : at_(at), len_(len) {
  if (auto f = gpu_hooks().title_memory_reading) f(at, len);
}
TitleMemoryReading::~TitleMemoryReading() {
  if (auto f = gpu_hooks().title_memory_read_done) f(at_, len_);
}

void title_sleep(uptr at, u32 ms, void (*sleep)(u32 ms)) noexcept {
  if (auto f = gpu_hooks().title_sleep) return f(at, ms, sleep);
  sleep(ms);
}

namespace {
std::atomic<WindowInput> g_window_input{nullptr};
std::atomic<void (*)()> g_every_report{nullptr};
std::atomic<void (*)()> g_present{nullptr};
template <class F>
void set_once(std::atomic<F>& slot, F f) noexcept {
  F none = nullptr;
  slot.compare_exchange_strong(none, f, std::memory_order_acq_rel);
}
}  // namespace

void on_window_input(WindowInput f) noexcept { set_once(g_window_input, f); }
std::optional<iptr> window_input(void* hwnd, u32 message, uptr wparam, iptr lparam) noexcept {
  if (const WindowInput f = g_window_input.load(std::memory_order_acquire)) return f(hwnd, message, wparam, lparam);
  return std::nullopt;
}
void on_every_report(void (*report)()) noexcept { set_once(g_every_report, report); }
void on_present(void (*hook)()) noexcept { set_once(g_present, hook); }
void (*registered_every_report() noexcept)() { return g_every_report.load(std::memory_order_acquire); }
void (*registered_present() noexcept)() { return g_present.load(std::memory_order_acquire); }

MipDestination mips_destination(uptr at, usize len) noexcept {
  if (auto f = gpu_hooks().mips_destination) return f(at, len);
  return {};
}
void mips_landed(MipDestination into, bool ok) noexcept {
  if (auto f = gpu_hooks().mips_landed) f(into, ok);
}
void mips_dropped(MipDestination into) noexcept {
  if (auto f = gpu_hooks().mips_dropped) f(into);
}
void capture_key() noexcept {
  if (auto f = gpu_hooks().capture_key) f();
}
void passrec_key() noexcept {
  if (auto f = gpu_hooks().passrec_key) f();
}
bool passrec_on() noexcept {
  auto f = gpu_hooks().passrec_on;
  return f && f();
}
void overlay_perf_toggle() noexcept {
  if (auto f = gpu_hooks().overlay_perf_toggle) f();
}
bool holding_input() noexcept {
  auto f = gpu_hooks().holding_input;
  return f && f();
}
u64 frame_current() noexcept {
  auto f = gpu_hooks().frame_current;
  return f ? f() : 0;
}
bool alt_enter(void* hwnd, u32 message, uptr wparam, iptr lparam) noexcept {
  auto f = gpu_hooks().alt_enter;
  return f && f(hwnd, message, wparam, lparam);
}
void save_pipeline_cache() noexcept {
  if (auto f = gpu_hooks().save_pipeline_cache) f();
}
bool hdr_display_info(f32 out[3]) noexcept {
  auto f = gpu_hooks().hdr_display_info;
  return f && f(out);
}

void on_frame_thread(void (*start)()) noexcept {
  State& s = state();
  std::lock_guard lock(s.mu);
  if (s.hooks.on_frame_thread) return s.hooks.on_frame_thread(start);
  s.frame_thread = start;
}

void on_report(void (*report)()) noexcept {
  State& s = state();
  std::lock_guard lock(s.mu);
  if (s.hooks.on_report) return s.hooks.on_report(report);
  s.reports.push_back(report);
}

}  // namespace larp::hle
