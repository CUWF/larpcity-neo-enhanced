#include "larp/gpu/queue.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <format>
#include <mutex>

#include "larp/core/log.h"
#include "larp/core/platform.h"
#include "larp/core/prof.h"
#include "larp/gpu/device.h"
#include "larp/gpu/fence.h"
#include "larp/gpu/query.h"

namespace larp::gpu::queue {
namespace {

using Clock = std::chrono::steady_clock;

// One thing a waiting queue holds back.
struct Held {
  enum class What : u8 {
    // The queue waits for the fence (its address) to reach the value.
    Wait,
    // A list of the next submission waits for a memory value.
    Value,
    // A submission: the lists' host sides, taken from the title's lists
    // (which it may reset meanwhile), and the order they run in; and per
    // host queue (queues.rs) the fence value from which the card has run
    // what came before the bottom-of-pipe write that met a wait before it
    // (value_met; 0: none).
    Run,
    // A signal of the queue's, due after what it holds before it.
    Signal,
  };
  What what;
  uptr fence = 0;
  u64 value = 0;
  ValueWait wait{};
  Taken taken{};
  std::array<u64, 2> behind{};
};

// The title reads the list type right after the header.
struct Queue {
  object::Object header;
  u32 kind;
  Desc desc;
  // What the queue was given after a wait for a fence that had not been
  // reached, in order; it runs when the fence gets there.
  std::mutex mu;
  std::vector<Held> held;
};
static_assert(offsetof(Queue, kind) == 0x10);

struct State {
  // The queues that hold something (their addresses). A queue is taken off
  // it and freed with this lock and `releasing` held (release): who reads a
  // queue through it holds one of the two.
  std::mutex waiting_mu;
  std::vector<uptr> waiting;
  // One pass of release_held at a time. A queue's own submissions keep
  // their order without it: a pass holds the queue's lock from taking a
  // submission off its front until the submission is sent, so a second pass
  // cannot send the one behind it first. What it orders is the pass's last
  // word, `stands`: each pass says whether a queue is left standing at an
  // unmet memory value, and with two passes at once an older pass's "no"
  // could land after a newer pass's "yes", and the watcher would sleep
  // while a queue stands at the gate. It is held for the whole pass, waits
  // for the card included. It also keeps a queue from being freed while a
  // pass reads it from its copy of `waiting` (release).
  std::mutex releasing;
  // Whether a queue stands at a wait for a memory value that is not met
  // (release_held says so each time it has looked), and the word for the
  // thread that watches such memory (watch_values).
  std::mutex stands_mu;
  bool stands = false;
  std::condition_variable stands_word;
};
// Never destroyed: the watcher reads it until the process ends.
State& state() {
  static State* const s = new State;
  return *s;
}

// Since the last frame-rate line: microseconds spent waiting to take
// `releasing`, by Releaser.
std::atomic<u64> g_release_waited[5];

// Frames presented so far.
std::atomic<u64> g_frames{0};
// What runs after each present.
std::atomic<void (*)()> g_on_present{nullptr};
std::atomic<u64> g_watcher_looks{0};

// The table in use. A replaced one is kept: a call under way may read it.
std::atomic<const QueueHooks*> g_hooks{nullptr};
const QueueHooks& hooks() noexcept {
  static const QueueHooks none{};
  const QueueHooks* const h = g_hooks.load(std::memory_order_acquire);
  return h != nullptr ? *h : none;
}

bool host_there() {
  const auto f = hooks().host;
  return f != nullptr && f();
}
bool host_late() {
  const auto f = hooks().host_late;
  return f != nullptr && f();
}
bool host_late_signal(uptr at, u64 value) {
  const auto f = hooks().host_late_signal;
  return f != nullptr && f(at, value);
}

// framewaits::call: the title's call, timed until this goes.
class Timed {
 public:
  explicit Timed(Call what) : what_(what) {
    const auto f = hooks().framewaits_call;
    on_ = f != nullptr && f(what);
  }
  ~Timed() {
    if (!on_) return;
    if (const auto f = hooks().framewaits_called) f(what_);
  }
  Timed(const Timed&) = delete;
  Timed& operator=(const Timed&) = delete;

 private:
  Call what_;
  bool on_;
};

// `releasing`, taken for `by`, its wait counted.
std::unique_lock<std::mutex> releasing(Releaser by) {
  const auto waiting = Clock::now();
  std::unique_lock one(state().releasing);
  const auto waited = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - waiting).count();
  g_release_waited[static_cast<usize>(by)].fetch_add(static_cast<u64>(waited), std::memory_order_relaxed);
  return one;
}

// How often the memory of a value wait a queue stands at is read.
constexpr std::chrono::microseconds kValueWatch{100};

// Sleeps as the Rust's thread::sleep does on Windows: a high-resolution
// timer where the system has one, else Sleep with the time rounded up.
void sleep_for(std::chrono::microseconds time) {
  // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
  const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2, TIMER_ALL_ACCESS);
  if (timer != nullptr) {
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(time.count() * 10);
    const bool slept =
        SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) != 0 && WaitForSingleObject(timer, INFINITE) == WAIT_OBJECT_0;
    CloseHandle(timer);
    if (slept) return;
  }
  Sleep(static_cast<DWORD>((time.count() + 999) / 1000));
}

// The thread that reads the memory value a queue stands at, while one does,
// and has the queues looked at once it is met.
//
// A queue's wait for a memory value is the card's on the console: the card
// goes on when the value is there, whoever stored it. The title stores one
// such value with its CPU, with no call of ours behind the store: its CPU
// gate word, by a job that nothing on its CPU waits for. Everything else
// that looks at the queues is a call of the title's or a landing of ours
// (release_held's callers), and the title need not make one: its render
// thread, in a synchronous texture read-back, submits and then spins on its
// fence's memory, the signal of which the queue holds behind the gate's wait.
DWORD WINAPI watch_values(void*) {
  thread::set_name("larp-value-wait");
  if (const auto f = hooks().host_frame_thread) f();
  State& s = state();
  for (;;) {
    {
      std::unique_lock stands(s.stands_mu);
      while (!s.stands) {
        const auto idle = hooks().stall_idle;
        if (idle != nullptr) idle(true);
        s.stands_word.wait(stands);
        if (idle != nullptr) idle(false);
      }
    }
    sleep_for(kValueWatch);
    // Without a wait for a lock a looker holds: it looks itself.
    bool met = false;
    if (std::unique_lock waiting(s.waiting_mu, std::try_to_lock); waiting.owns_lock()) {
      for (const uptr q : s.waiting) {
        // A live queue: one is freed and taken off the list with the list locked (release).
        Queue& that = *reinterpret_cast<Queue*>(q);
        std::unique_lock held(that.mu, std::try_to_lock);
        if (held.owns_lock() && !that.held.empty() && that.held.front().what == Held::What::Value &&
            that.held.front().wait.met()) {
          met = true;
          break;
        }
      }
    }
    if (met) {
      const u64 seen = g_watcher_looks.fetch_add(1, std::memory_order_relaxed) + 1;
      if (seen <= 4 || std::has_single_bit(seen))
        LARP_LOG_RATE(Debug, 1, 0, "gpu",
                      "queues: a memory value a queue stood at was stored with no call behind it; the queues are "
                      "looked at",
                      log_arg("times", seen));
      release_held(false, Releaser::Watcher);
    }
  }
}

// Says whether a queue stands at an unmet wait for a memory value, and
// starts the thread that watches for it.
void stands_at_value(bool stands) {
  State& s = state();
  {
    std::lock_guard now(s.stands_mu);
    if (s.stands == stands) return;
    s.stands = stands;
  }
  if (stands) {
    static std::once_flag watcher;
    std::call_once(watcher, [] {
      const HANDLE watcher_thread = CreateThread(nullptr, 0, &watch_values, nullptr, 0, nullptr);
      if (watcher_thread == nullptr) {
        LARP_LOG(Warn, "gpu", "queues: no thread to watch the memory values they wait for",
                 log_arg("error", static_cast<u32>(GetLastError())));
        return;
      }
      CloseHandle(watcher_thread);
    });
    s.stands_word.notify_one();
  }
}

Queue& queue_of(This self) { return *reinterpret_cast<Queue*>(const_cast<object::Object*>(self)); }

// The queue on the list of those that hold something.
void waits(This self) {
  State& s = state();
  std::lock_guard waiting(s.waiting_mu);
  const uptr q = reinterpret_cast<uptr>(self);
  if (std::ranges::find(s.waiting, q) == s.waiting.end()) s.waiting.push_back(q);
}

// Whether a queue may pass `wait`: memory holds the value, or, with
// submissions sent to the card without a wait (host::late), it will once
// those in the air have run. If it may, per host queue the fence value from
// which the card has run what came before the bottom-of-pipe write that
// meets it (0: none), which the part behind the wait goes behind.
std::optional<std::array<u64, 2>> value_met(const ValueWait& stood_at) {
  if (stood_at.met()) return std::array<u64, 2>{};
  if (!host_late()) return std::nullopt;
  const auto f = hooks().host_late_met;
  return f != nullptr ? f(stood_at) : std::nullopt;
}

// A submission to a queue whose lists are cut at their waits. The lists
// before the first one that waits run at once if the queue holds nothing;
// the rest goes behind what the queue holds, part by part
// (list::detach_parts): the waits of a part, then its host lists.
// release_held runs the queue's line as far as the values are there, now and
// whenever a submission has run.
void submit_cut(This self, std::span<const This> lists) {
  if (!host_there()) return;
  const QueueHooks& h = hooks();
  Queue& that = queue_of(self);
  usize first = 0;
  bool holds_nothing;
  {
    std::lock_guard held(that.mu);
    holds_nothing = that.held.empty();
  }
  if (holds_nothing) {
    first = lists.size();
    for (usize i = 0; i < lists.size(); ++i)
      if (h.list_cut != nullptr && h.list_cut(lists[i])) {
        first = i;
        break;
      }
  }
  if (first > 0 && host_late()) {
    // Sent to the card and not waited for: their host sides are taken from
    // the title's lists (which it may reset before they have run) and come
    // back, with their tables' slots, when they are settled.
    Taken taken = h.list_detach != nullptr ? h.list_detach(lists.first(first)) : Taken();
    if (h.host_execute_late != nullptr) h.host_execute_late(std::move(taken), that.kind, {});
  } else if (first > 0) {
    if (h.host_execute != nullptr) h.host_execute(lists.first(first));
    // They have run: their descriptor tables' slots are free again, as on
    // the path without cuts (execute).
    if (h.list_tables_done != nullptr) h.list_tables_done(lists.first(first));
  }
  // An upscaler dispatch among them is the one the next present's frame
  // generation goes by, whether its list runs now or is held at a wait: the
  // present runs what the queues still hold before it shows anything.
  if (h.dlssfg_submitted != nullptr) h.dlssfg_submitted(lists);
  if (first < lists.size()) {
    std::vector<Part> parts = h.list_detach_parts != nullptr ? h.list_detach_parts(lists.subspan(first)) : std::vector<Part>();
    usize waits_in = 0;
    for (const Part& p : parts) waits_in += p.waits.size();
    LARP_LOG_RATE(Debug, 8, 0xFFFF, "gpu",
                  "queues: a submission is given to its queue part by part (its lists wait for memory values)",
                  log_arg("kind", that.kind), log_arg("lists", lists.size()), log_arg("run_at_once", first),
                  log_arg("parts", parts.size()), log_arg("waits", waits_in));
    {
      std::lock_guard held(that.mu);
      for (Part& part : parts) {
        for (const ValueWait& stood_at : part.waits)
          that.held.push_back(Held{.what = Held::What::Value, .wait = stood_at});
        that.held.push_back(Held{.what = Held::What::Run, .taken = std::move(part.taken)});
      }
    }
    waits(self);
  }
  // What ran may be what another queue waits for, and what was just given to
  // the queue may be free to run already.
  release_held(false, Releaser::Queue);
}

// Adds `what()` to what the queue holds, if it holds anything (it waits for
// a fence): whether it was added.
template <class What>
bool hold(This self, What&& what) {
  if (self == nullptr) return false;
  Queue& that = queue_of(self);
  std::lock_guard held(that.mu);
  if (that.held.empty()) return false;
  that.held.push_back(what());
  return true;
}

Hresult query(This self, const Iid* iid, This* out) {
  return object::answer(object::kQueue, iid, object::is(iid, kQueueIids) ? self : nullptr, out);
}

// The title's release of a queue reference. The last one frees the queue,
// which may still be on the list of waiting queues; whoever reads a queue
// through that list holds `releasing` (a pass of release_held, from its copy
// of the list to its end) or the list's own lock (the memory value watcher,
// the stall report). So the last release takes both, in a pass's order, takes
// the queue off the list and frees it before either is let go: no one finds
// it there freed. A release that leaves a reference takes neither.
u32 release(This self) {
  struct Both {
    std::unique_lock<std::mutex> one, waiting;
  };
  return object::release_held<Queue>(self, [self] {
    State& s = state();
    Both both{releasing(Releaser::Queue), std::unique_lock(s.waiting_mu)};
    std::erase(s.waiting, reinterpret_cast<uptr>(self));
    return both;
  });
}

// Runs the lists' host lists and waits for them. A queue that waits for a
// fence keeps them until the fence is reached.
void execute(This self, u32 count, const This* lists_at) {
  if (lists_at == nullptr) return;
  const Timed timed(Call::Execute);
  if (host_there()) {
    const QueueHooks& h = hooks();
    // The title passes `count` lists.
    const std::span<const This> lists(lists_at, count);
    LARP_ZONE("the title's ExecuteCommandLists");
    if (self != nullptr) {
      submit_cut(self, lists);
      return;
    }
    const bool kept = hold(self, [&] {
      return Held{.what = Held::What::Run, .taken = h.list_detach != nullptr ? h.list_detach(lists) : Taken()};
    });
    if (kept) return;
    if (h.host_execute != nullptr) h.host_execute(lists);
    if (h.list_tables_done != nullptr) h.list_tables_done(lists);
    // What the lists wrote at the bottom of the pipe may be a fence another
    // queue waits for.
    release_held(false, Releaser::Queue);
    return;
  }
  LARP_LOG_ONCE(Warn, "gpu", "queues: command lists submitted with no host device to run them",
                log_arg("count", count));
}

// Submission tagged with the frame it belongs to `(count, lists, frame
// token, flags)`; frames are paced elsewhere, so it runs as a plain one.
void execute_x(This self, u32 count, const This* lists, u64, u32) { execute(self, count, lists); }

Hresult signal(This self, This target, u64 value) {
  if (target == nullptr) return object::kInvalidArg;
  LARP_ZONE("the title's queue Signal");
  const Timed timed(Call::Signal);
  const uptr at = reinterpret_cast<uptr>(target);
  if (const auto f = hooks().framewaits_signalled) f(at, value);
  // A queue that waits signals after what it holds.
  if (hold(self, [&] { return Held{.what = Held::What::Signal, .fence = at, .value = value}; })) return object::kOk;
  // Behind the submissions sent to the card and not waited for: the fence is
  // set when they are settled.
  if (host_late_signal(at, value)) return object::kOk;
  return fence::signal(target, value);
}

// Signal with sync settings for the top and bottom of the pipe; our
// submissions are complete when they return, so it signals at once.
Hresult signal2_x(This self, This target, u64 value, const u8*, const u8*) { return signal(self, target, value); }

// Markers and events only matter to profilers.
void marker(This) {}

// From here on the queue runs nothing it is given until `fence` reaches
// `value`: how the console orders work between queues (the title's compute
// queue waits for the depth the graphics queue draws). Our submissions run
// when they are made, so a wait for a value already reached is nothing;
// otherwise what the queue is given next is held until a signal or a list's
// bottom-of-pipe write gets the fence there.
Hresult wait(This self, This target, u64 value) {
  if (target == nullptr) return object::kInvalidArg;
  LARP_ZONE("the title's queue Wait");
  const Timed timed(Call::Wait);
  if (self != nullptr) {
    Queue& that = queue_of(self);
    const u64 now = fence::value(target);
    // Whether the title uses this at all (the first calls).
    LARP_LOG_RATE(Debug, 8, 0xFFFF, "gpu", "queues: a queue is told to wait for a fence", log_arg("kind", that.kind),
                  log_arg("now", now), log_arg("value", value));
    bool behind;
    {
      std::lock_guard held(that.mu);
      behind = !that.held.empty() || now < value;
      if (behind) that.held.push_back(Held{.what = Held::What::Wait, .fence = reinterpret_cast<uptr>(target), .value = value});
    }
    if (behind) {
      LARP_LOG_RATE(Debug, 8, 0xFFFF, "gpu", "queues: a queue waits for a fence not reached yet",
                    log_arg("kind", that.kind), log_arg("now", now), log_arg("value", value));
      waits(self);
      // The fence may have got there meanwhile.
      release_held(false, Releaser::Queue);
    }
  }
  return object::kOk;
}

// Ticks per second of GPU timestamps (Written::Kind::GpuTimestamp).
Hresult timestamp_frequency(This, u64* out) {
  if (out == nullptr) return object::kInvalidArg;
  *out = kTimestampFrequency;
  return object::kOk;
}

u64 system_timestamp() {
  LARGE_INTEGER count{};
  QueryPerformanceCounter(&count);
  return static_cast<u64>(count.QuadPart);
}

// Shows the planes' first resources in our window, the later planes laid
// over the first (planes.rs).
//
// shortcut: every plane whole over the whole window, whatever part and
// placement its parameters give; the sources expected in the common state.
Hresult present(This, u32 planes, const Plane* plane_parameters, const u8*) {
  LARP_ZONE("the title's present");
  const Timed timed(Call::Present);
  const QueueHooks& h = hooks();
  // The present is sent ahead too: what waits for a value a flight will
  // write runs behind that flight, and nothing is settled here; what a queue
  // holds runs in its own order before anything is forced.
  if (host_late()) release_held(false, Releaser::Present);
  // shortcut: what a queue still holds at a present runs now, whatever its
  // fence or memory value: a wait is not kept across frames.
  //
  // On the console the queue that stands at a wait stays there, and the
  // present, posted behind it on the same queue, waits with it. The one wait
  // the title leaves to time is its CPU gate: the frame's graphics lists
  // wait on the GPU for the gate word, which a write-back job stores, and
  // nothing on the title's CPU waits for that job before the present of the
  // same frame is posted. So only time orders the gate's store before the
  // present; on the console the present simply runs once the queue has
  // passed the gate. Serving that faithfully means a present held in the
  // queue behind the wait and made by another thread once the queue reaches
  // it. The layer instead runs, at the present, everything a queue still
  // holds, the wait passed unmet. A run's log shows when it happens: "a wait
  // for a memory value was not met at a present" (each wait passed so, the
  // first 16) and "a queue still held a submission at a present" (once).
  release_held(true, Releaser::Present);
  const u64 frame = g_frames.fetch_add(1, std::memory_order_relaxed) + 1;
  const auto drawn_now = [&] { return h.draw_drawn != nullptr ? h.draw_drawn() : u64{0}; };
  if (std::has_single_bit(frame)) {
    const std::pair<u64, u64> counts = h.list_take_counts != nullptr ? h.list_take_counts() : std::pair<u64, u64>{};
    static std::atomic<u64> last_drawn{0}, last_dispatched{0};
    const auto since = [](std::atomic<u64>& last, u64 now) { return now - last.exchange(now, std::memory_order_relaxed); };
    const u64 drawn = since(last_drawn, drawn_now());
    const u64 dispatched = since(last_dispatched, h.draw_dispatched != nullptr ? h.draw_dispatched() : u64{0});
    LARP_LOG_RATE(Debug, 1, 0, "gpu",
                  "present: draws and dispatches since the last line, and those run on the host",
                  log_arg("frame", frame), log_arg("draws", counts.first), log_arg("drawn", drawn),
                  log_arg("dispatches", counts.second), log_arg("dispatched", dispatched));
    if (frame >= 256) {
      const std::pair<u64, u64> cache = h.shader_cache_counts != nullptr ? h.shader_cache_counts() : std::pair<u64, u64>{};
      LARP_LOG_RATE(Debug, 1, 0, "gpu", "shaders: from the cache and translated so far", log_arg("hits", cache.first),
                    log_arg("misses", cache.second));
    }
  }
  {
    const u64 drawn = drawn_now();
    if (h.capture_frame_drew != nullptr) h.capture_frame_drew(frame, drawn);
  }
  // The title passes `planes` plane descriptions; each lists `count` resources.
  if (planes > 0 && plane_parameters != nullptr && plane_parameters->count > 0 &&
      plane_parameters->resources != nullptr) {
    const This resource = *plane_parameters->resources;
    const HostTexture texture = h.resource_host_side != nullptr ? h.resource_host_side(resource) : HostTexture();
    if (texture != nullptr && host_there()) {
      // The planes after the first, each by its first resource.
      std::vector<HostTexture> over;
      for (usize i = 1; i < planes; ++i) {
        const Plane& plane = plane_parameters[i];
        if (plane.count == 0 || plane.resources == nullptr) continue;
        HostTexture copy = h.resource_host_copy != nullptr ? h.resource_host_copy(*plane.resources) : HostTexture();
        if (copy != nullptr) over.push_back(std::move(copy));
      }
      const u64 reflex = h.reflex_present_begin != nullptr ? h.reflex_present_begin() : u64{0};
      if (h.host_present != nullptr) h.host_present(texture, over, frame);
      if (h.reflex_present_end != nullptr) h.reflex_present_end(reflex);
    }
  }
  if (const auto hook = g_on_present.load(std::memory_order_acquire)) hook();
  // The profiler's frame: from present to present.
  LARP_FRAME_MARK;
  return object::kOk;
}

void desc(This self, Desc* out) {
  if (out != nullptr) *out = queue_of(self).desc;
}

template <class F>
object::Fn fn(F f) {
  return reinterpret_cast<object::Fn>(f);
}

// Newer titles' queues have two more methods before Signal, which moved from
// 0x70 to 0x80: every slot from 0x70 on is two later (taken here as starting
// exactly at 0x70, the methods before it kept in place). Inferred from the
// title's calls: Signal 0x80 `(fence, value)`, timestamp frequency 0x90,
// suspend and resume 0xb8/0xc0, PresentX 0x100, the frame-token submission
// 0x118 `(count, lists, token, flags)`.
constexpr usize newer_slot(usize slot) noexcept { return slot >= 14 ? slot + 2 : slot; }

// The queue methods by their slot in older titles' queues (the 2020-era
// layout): IUnknown 3, object 4, device child 1, queue 26 (12 as on PC, then
// console ones). The table has the newer queues' length, 38 methods (to
// 0x128): a call of one we do not have is answered and said, not a jump past
// the table.
std::array<object::Fn, 38> queue_table(bool newer) {
  auto f = object::d3d12_object(object::missing_table<object::kQueue, 38>());
  const std::pair<usize, object::Fn> methods[] = {
      {0, fn(&query)},
      {2, fn(&release)},
      {7, fn(&object::parent_device)},  // 0x38
      {10, fn(&execute)},               // 0x50
      {11, fn(&marker)},                // 0x58 set marker
      {12, fn(&marker)},                // 0x60 begin event
      {13, fn(&marker)},                // 0x68 end event
      {14, fn(&signal)},                // 0x70
      {15, fn(&wait)},                  // 0x78
      {16, fn(&timestamp_frequency)},   // 0x80
      {26, fn(&desc)},                  // 0xd0
      // 29 (0xe8) CopyPageMappingsBatchX: the title's streaming pager calls
      // it, and it does not run (pager.rs); a call is said by the slot's
      // report.
      {30, fn(&present)},               // 0xf0
      {33, fn(&execute_x)},             // 0x108
      {32, fn(&signal2_x)},             // 0x100
  };
  for (const auto& [slot, method] : methods) f[newer ? newer_slot(slot) : slot] = method;
  return f;
}

const auto kFunctions = queue_table(false);
const auto kNewerFunctions = queue_table(true);

// As the Rust's `{:?}` writes a string.
std::string quoted(const std::string& s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out + '"';
}

}  // namespace

bool ValueWait::holds_for(u64 v) const noexcept {
  u64 ref = reference;
  if (!wide) {
    v &= 0xFFFF'FFFF;
    ref &= 0xFFFF'FFFF;
  }
  switch (comparison) {
    case 1: return false;
    case 2: return v < ref;
    case 3: return v == ref;
    case 4: return v <= ref;
    case 5: return v > ref;
    case 6: return v != ref;
    case 7: return v >= ref;
    default: return true;
  }
}

namespace {
// Reads title memory; false if a page of it is not readable (host::read_into).
bool read_into(const u8* from, std::span<u8> into) {
  if (const auto f = hooks().host_read_into) return f(from, into);
  SIZE_T done = 0;
  return ReadProcessMemory(GetCurrentProcess(), from, into.data(), into.size(), &done) != 0;
}
}  // namespace

bool ValueWait::met() const {
  const usize bytes = wide ? 8 : 4;
  if (address == 0) return true;
  // The low `bytes` bytes; the rest stays zero.
  u8 raw[8] = {};
  if (!read_into(reinterpret_cast<const u8*>(static_cast<uptr>(address)), std::span(raw, bytes))) return true;
  u64 v;
  std::memcpy(&v, raw, sizeof v);
  return holds_for(v);
}

std::optional<u64> ValueWait::now() const {
  const usize bytes = wide ? 8 : 4;
  u8 raw[8] = {};
  if (address == 0 || !read_into(reinterpret_cast<const u8*>(static_cast<uptr>(address)), std::span(raw, bytes)))
    return std::nullopt;
  u64 v;
  std::memcpy(&v, raw, sizeof v);
  return v;
}

std::string ValueWait::text() const {
  return std::format("ValueWait {{ address: {}, comparison: {}, reference: {}, wide: {} }}", address, comparison,
                     reference, wide);
}

void set_queue_hooks(const QueueHooks& h) noexcept { g_hooks.store(new QueueHooks(h), std::memory_order_release); }

QueueHooks queue_hooks() noexcept { return hooks(); }

Hresult create(This, const Desc* desc_at, const Iid* iid, This* out) {
  // The title passes a description (null is tolerated).
  if (desc_at == nullptr) return object::kInvalidArg;
  const Desc d = *desc_at;
  LARP_LOG(Debug, "gpu", "queues: command queue made", log_arg("kind", d.kind), log_arg("priority", d.priority),
           log_arg("flags", d.flags), log_arg("nodes", d.nodes));
  auto* const made =
      new Queue{object::Object(device::newer() ? kNewerFunctions.data() : kFunctions.data()), d.kind, d, {}, {}};
  return object::hand_out(object::kQueue, made, iid, kQueueIids, out);
}

Hresult create_x(This self, const DescX* desc_at, const Iid* iid, This* out) {
  // The title passes a description (null is tolerated).
  if (desc_at == nullptr) return object::kInvalidArg;
  const DescX x = *desc_at;
  LARP_LOG(Debug, "gpu", "queues: console command queue made", log_arg("kind", x.kind), log_arg("flags", x.flags),
           log_arg("engine_or_pipe", x.engine_or_pipe), log_arg("queue", x.queue));
  const Desc d{x.kind, 0, x.flags, 1};
  return create(self, &d, iid, out);
}

void release_held(bool all, Releaser by) {
  State& s = state();
  {
    std::lock_guard waiting(s.waiting_mu);
    if (s.waiting.empty()) return;
  }
  LARP_ZONE("release_held");
  const std::unique_lock one = releasing(by);
  // Whether a queue is left standing at a memory value: the last pass over
  // the queues says (it moves nothing).
  bool at_value = false;
  for (;;) {
    at_value = false;
    std::vector<uptr> queues;
    {
      std::lock_guard waiting(s.waiting_mu);
      queues = s.waiting;
    }
    bool moved = false;
    for (const uptr q : queues) {
      // A live queue: one is freed and taken off the list only with
      // `releasing` held, which this pass holds (release).
      Queue& that = *reinterpret_cast<Queue*>(q);
      std::lock_guard held_lock(that.mu);
      std::vector<Held>& held = that.held;
      for (;;) {
        if (held.empty()) break;
        std::optional<std::array<u64, 2>> met;
        {
          const Held& first = held.front();
          if (first.what == Held::What::Wait) {
            if (!all && fence::value(reinterpret_cast<This>(first.fence)) < first.value) break;
          } else if (first.what == Held::What::Value) {
            met = value_met(first.wait);
            if (!met && !all) {
              at_value = true;
              break;
            }
          }
        }
        Held item = std::move(held.front());
        held.erase(held.begin());
        switch (item.what) {
          case Held::What::Wait: break;
          case Held::What::Value: {
            // The part behind the wait goes behind the write that meets it,
            // on whichever host queue.
            if (met) {
              const auto run = std::ranges::find(held, Held::What::Run, &Held::what);
              if (run != held.end())
                for (usize i = 0; i < 2; ++i) run->behind[i] = std::max(run->behind[i], (*met)[i]);
            }
            // Passed at a present without being met: what the queue stood at.
            if (all && !met)
              LARP_LOG_RATE(Warn, 16, 0xFFFF, "gpu",
                            "queues: a wait for a memory value was not met at a present; the queue runs on",
                            log_arg("queue", reinterpret_cast<const void*>(q)), log_arg("wait", item.wait.text()));
            break;
          }
          case Held::What::Run: {
            const QueueHooks& h = hooks();
            if (host_late() && host_there()) {
              // Not waited for: the host keeps the lists until they are settled.
              if (h.host_execute_late != nullptr) h.host_execute_late(std::move(item.taken), that.kind, item.behind);
            } else {
              bool ran = false;
              if (host_there()) {
                if (h.host_execute_taken != nullptr) h.host_execute_taken(item.taken);
                ran = true;
              }
              // They have run: their host lists are used again.
              if (ran && h.list_recycle != nullptr) h.list_recycle(std::move(item.taken));
            }
            if (all)
              LARP_LOG_ONCE(Warn, "gpu",
                            "queues: a queue still held a submission at a present; its fence was not reached");
            break;
          }
          // Behind what was sent to the card and not waited for, if anything was.
          case Held::What::Signal:
            if (!host_late_signal(item.fence, item.value)) fence::set(reinterpret_cast<This>(item.fence), item.value);
            break;
        }
        moved = true;
      }
      if (held.empty()) {
        std::lock_guard waiting(s.waiting_mu);
        std::erase(s.waiting, q);
      }
    }
    if (!moved) break;
  }
  stands_at_value(at_value);
}

std::array<u64, 5> release_waited() {
  std::array<u64, 5> out{};
  for (usize i = 0; i < out.size(); ++i) out[i] = g_release_waited[i].exchange(0, std::memory_order_relaxed);
  return out;
}

std::vector<std::string> held_report() {
  State& s = state();
  const std::unique_lock waiting(s.waiting_mu, std::try_to_lock);
  if (!waiting.owns_lock()) return {"queues: the list of waiting queues is locked"};
  std::vector<std::string> lines;
  for (const uptr q : s.waiting) {
    // A live queue: one is freed and taken off the list with the list locked (release).
    Queue& that = *reinterpret_cast<Queue*>(q);
    const std::unique_lock held_lock(that.mu, std::try_to_lock);
    if (!held_lock.owns_lock()) {
      lines.push_back(std::format("queue {:#x} kind {}: what it holds is locked", q, that.kind));
      continue;
    }
    const std::vector<Held>& held = that.held;
    std::string stands = "nothing";
    if (!held.empty()) {
      const Held& first = held.front();
      switch (first.what) {
        case Held::What::Wait:
          stands = std::format("a wait for the fence {:#x} to reach {} (now {})", first.fence, first.value,
                               fence::value(reinterpret_cast<This>(first.fence)));
          break;
        case Held::What::Value: {
          const std::optional<u64> now = first.wait.now();
          stands = std::format("{} (in memory now: {})", first.wait.text(),
                               now ? std::format("Some({})", *now) : std::string("None"));
          break;
        }
        case Held::What::Run: stands = std::format("a submission of {} lists", first.taken.order().size()); break;
        case Held::What::Signal:
          stands = std::format("a signal of the fence {:#x} to {}", first.fence, first.value);
          break;
      }
    }
    usize count[4] = {};
    std::string signals = "[";
    usize said = 0;
    for (const Held& h : held) {
      ++count[static_cast<usize>(h.what)];
      if (h.what != Held::What::Signal || said == 4) continue;
      if (said++ > 0) signals += ", ";
      signals += quoted(
          std::format("{:#x} to {} (now {})", h.fence, h.value, fence::value(reinterpret_cast<This>(h.fence))));
    }
    signals += ']';
    lines.push_back(std::format(
        "queue {:#x} kind {} stands at {}; behind it {} fence waits, {} value waits, {} submissions, {} signals {}", q,
        that.kind, stands, count[static_cast<usize>(Held::What::Wait)], count[static_cast<usize>(Held::What::Value)],
        count[static_cast<usize>(Held::What::Run)], count[static_cast<usize>(Held::What::Signal)], signals));
  }
  return lines;
}

void Written::write(u8* at, usize bytes) const {
  // The layer's own words (query's answers): an aligned atomic qword held
  // while the list that writes it is.
  const auto own = [at]() -> std::atomic<u64>& { return *reinterpret_cast<std::atomic<u64>*>(at); };
  const auto qword_at = [](u64 from) {
    return *reinterpret_cast<const volatile u64*>(static_cast<uptr>(from));
  };
  u64 v = 0;
  switch (kind) {
    case Kind::Own: own().store(value, std::memory_order_relaxed); return;
    case Kind::Add:
      // A qword of a mapping the list keeps.
      own().fetch_add(qword_at(value), std::memory_order_relaxed);
      return;
    case Kind::Value: v = value; break;
    case Kind::GpuTimestamp: {
      static const Clock::time_point start = Clock::now();
      const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
      v = static_cast<u64>(elapsed) / (1'000'000'000 / kTimestampFrequency);
      break;
    }
    case Kind::SystemTimestamp: v = system_timestamp(); break;
    // A mapped buffer the list keeps until its reset.
    case Kind::Mapped: v = qword_at(value); break;
    case Kind::Answer: v = query::landed(static_cast<uptr>(value)); break;
  }
  // The title names writable GPU memory (unified with ours).
  if (bytes == 4) {
    const u32 low = static_cast<u32>(v);
    std::memcpy(at, &low, sizeof low);
  } else {
    std::memcpy(at, &v, sizeof v);
  }
  // Into the heap fed in the card's memory: the piece there does not see it.
  if (const auto f = hooks().heapfeed_layer_wrote) f(reinterpret_cast<uptr>(at), bytes);
}

void on_present(void (*hook)()) {
  void (*none)() = nullptr;
  g_on_present.compare_exchange_strong(none, hook, std::memory_order_acq_rel);
}

u64 presented() noexcept { return g_frames.load(std::memory_order_relaxed); }

void install() noexcept {
  fence::FenceHooks h = fence::fence_hooks();
  h.queue_release_held = [] { release_held(false, Releaser::Fence); };
  fence::set_fence_hooks(h);
}

namespace detail {
u64 watcher_looks() noexcept { return g_watcher_looks.load(std::memory_order_relaxed); }
}  // namespace detail

}  // namespace larp::gpu::queue
