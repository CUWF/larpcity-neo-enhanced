// Port of larp-gpu pipeline/make.rs.
//
// Translating a shader and the host driver's compile take from milliseconds
// to seconds each, and the title draws with any of its 84,000 pipelines with
// no word before: made at the first draw, each held the title's thread for
// its making. So every pipeline is queued for the workers at its creation,
// and those an earlier run listed at the first creation.
//
// Kept alive, each of the 95,000 held its own cache of the driver's code in
// the host's memory for the whole run, for the few thousand a session draws
// with: a graphics pipeline nothing has asked for is made only for its blob
// and released. Compute pipelines are the slowest to make again from a blob,
// and a dispatch dropped meanwhile loses what later passes and frames read:
// they are kept.
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "larp/core/hash.h"
#include "larp/core/log.h"
#include "larp/core/prof.h"
#include "larp/gpu/frame.h"
#include "larp/gpu/pipeline_parts.h"
#include "larp/gpu/pipeline_state.h"

namespace larp::gpu::pipeline::make {
namespace {

using Clock = std::chrono::steady_clock;
using Duration = std::chrono::nanoseconds;
using std::chrono::milliseconds;
using std::chrono::seconds;

constexpr auto kRelaxed = std::memory_order_relaxed;

Duration less(Duration a, Duration b) { return a > b ? a - b : Duration::zero(); }
u64 less(u64 a, u64 b) { return a > b ? a - b : 0; }
Duration since(Clock::time_point began) { return std::chrono::duration_cast<Duration>(Clock::now() - began); }
u64 millis(Duration d) { return static_cast<u64>(std::chrono::duration_cast<milliseconds>(d).count()); }
f64 secs(Duration d) { return std::chrono::duration<f64>(d).count(); }
void fetch_max(std::atomic<u64>& a, u64 v) {
  u64 seen = a.load(kRelaxed);
  while (seen < v && !a.compare_exchange_weak(seen, v, kRelaxed)) {
  }
}

// A stretch of time in which title threads waited for pipelines (wait_for),
// from the first wait to the last one's end with less than a second between
// waits.
struct Episode {
  Clock::time_point began;
  u64 frame = 0;
  // Library loads and compiles so far when it began, and those made by title threads.
  u64 made = 0;
  u64 here = 0;
  u64 waits = 0;
  Duration longest{};
  // When the last wait ended (none while one is under way).
  std::optional<Clock::time_point> ended;
  // When it was last said while under way.
  std::optional<Clock::time_point> told;
};

struct State {
  // Title pipelines by key.
  std::mutex shared_mu;
  std::unordered_map<std::string, std::shared_ptr<Pending>> shared;
  // Queue changes and worker claims happen under the same lock.
  std::mutex queue_mu;
  detail::Queue queue;
  std::condition_variable available;
  // Signalled whenever a worker has made a pipeline.
  std::mutex done_mu;
  std::condition_variable done;
  std::mutex episode_mu;
  std::optional<Episode> episode;
  // The frame the budget belongs to, and what was waited of it (or is taken
  // by a thread waiting now).
  std::mutex spent_mu;
  u64 spent_frame = ~u64{0};
  Duration spent{};
  // The waits past the budget: the frame `lasting_spent` is of; what was
  // taken of it; what is banked and when that was last counted.
  std::mutex lasting_mu;
  u64 lasting_frame = ~u64{0};
  Duration lasting_spent{};
  std::optional<std::pair<Duration, Clock::time_point>> bank;
};
State& state() {
  static State& s = *new State;
  return s;
}

// Graphics pipelines kept for the draws that asked for them, compute
// pipelines (all kept), and the graphics pipelines released as soon as made
// because nothing had asked.
std::atomic<u64> g_kept_for_draws{0}, g_kept_compute{0}, g_released{0};
// Pipelines queued and not made yet.
std::atomic<u64> g_waiting{0};
// The title's watchdog heartbeat (0: not known for this build).
std::atomic<usize> g_heartbeat{0};
// Title threads waiting in wait_for now.
std::atomic<u64> g_in_wait{0};
// Episodes under a second, and their milliseconds.
std::array<std::atomic<u64>, 2> g_short{};
// Pipelines made by the title's threads that waited for them (claim).
std::atomic<u64> g_made_here{0};
// Title threads making a pipeline now, workers making one now, and workers started.
std::atomic<u64> g_here_now{0}, g_busy{0}, g_workers{0};
// Times the watchdog was fed.
std::atomic<u64> g_feeds{0};
// Waits past the frames' budgets that ended with the pipeline made, and
// those that did not; and their milliseconds.
std::array<std::atomic<u64>, 2> g_lasting_kept{};
std::atomic<u64> g_lasting_ms{0};
// Whether `listed` has queued all it had.
std::atomic<bool> g_listed_queued{false};
// Whether the title is kept at its menu.
std::atomic<bool> g_hold{false};
std::atomic<u32> g_hold_empty_ms{kHoldEmptyMs};
// Whether the title stands in wait_until_all_made.
std::atomic<bool> g_at_phases{false};
// Pipelines made of those ever queued (by workers and by title threads).
std::atomic<u64> g_finished{0};
// Title pipelines created (with shaders): graphics and mesh, compute.
std::array<std::atomic<u64>, 2> g_created{};
// The workers' time since the start, in ns: waiting for a pipeline to make,
// and making them.
std::array<std::atomic<u64>, 2> g_worker_ns{};
// The most pipelines waiting at once since the workers last ran out.
std::atomic<u64> g_peak{0};

std::span<const u8> bytes(std::string_view text) { return {reinterpret_cast<const u8*>(text.data()), text.size()}; }

// Library loads and compiles so far.
u64 made_so_far() { return blobs::made() + blobs::loaded(); }

void notify_done() {
  State& s = state();
  std::lock_guard lock(s.done_mu);
  s.done.notify_all();
}

// The workers ran out of work: the "host pipelines: all made" lines, after a
// batch of 10 or more.
void say_drained() {
  if (g_peak.exchange(0, kRelaxed) < 10) return;
  const auto translating = translation_ns();
  const u64 resident = pipeline_hooks().host_private_resident != nullptr ? pipeline_hooks().host_private_resident() : 0;
  LARP_LOG(Debug, "gpu", "host pipelines: all made", log_arg("made", blobs::made()),
           log_arg("loaded", blobs::loaded()), log_arg("made_by_title_threads", g_made_here.load(kRelaxed)),
           log_arg("kept_for_draws", g_kept_for_draws.load(kRelaxed)),
           log_arg("kept_compute", g_kept_compute.load(kRelaxed)),
           log_arg("released_unasked", g_released.load(kRelaxed)));
  LARP_LOG(Debug, "gpu", "host pipelines: all made (the waits)",
           log_arg("not_made_blob_on_disk", blobs::passed_over_count()),
           log_arg("lasting_waits_kept", g_lasting_kept[0].load(kRelaxed)),
           log_arg("lasting_waits_lost", g_lasting_kept[1].load(kRelaxed)),
           log_arg("lasting_wait_ms", g_lasting_ms.load(kRelaxed)),
           log_arg("short_wait_episodes", g_short[0].load(kRelaxed)),
           log_arg("short_wait_episode_ms", g_short[1].load(kRelaxed)));
  LARP_LOG(Debug, "gpu", "host pipelines: all made (the title's creations and the workers)",
           log_arg("created_graphics", g_created[0].load(kRelaxed)),
           log_arg("created_compute", g_created[1].load(kRelaxed)), log_arg("watchdog_feeds", g_feeds.load(kRelaxed)),
           log_arg("resident_gb", static_cast<f64>(resident) / 1e9),
           log_arg("workers_waiting_s", g_worker_ns[0].load(kRelaxed) / 1'000'000'000),
           log_arg("workers_making_s", g_worker_ns[1].load(kRelaxed) / 1'000'000'000));
  LARP_LOG(Debug, "gpu", "host pipelines: all made (the translations)",
           log_arg("translating_s", translating[0] / 1'000'000'000),
           log_arg("waiting_for_translations_s", translating[1] / 1'000'000'000));
}

// One left the queue made.
void finished() {
  g_finished.fetch_add(1, kRelaxed);
  if (g_waiting.fetch_sub(1, kRelaxed) == 1) say_drained();
}

// Takes `p` from the queue for the calling thread to make, if it is queued
// and no worker has taken it (Queue::pop passes it over then); whether it did.
//
// A graphics pipeline no worker has taken yet is made by the title's thread
// that waits for it, within the frame's wait, not behind the queued ones;
// compute pipelines can take a driver many seconds and are left to the
// workers where the wait can end.
bool claim(Pending& p) {
  std::lock_guard lock(state().queue_mu);
  const u8 now = p.queue_state.load(kRelaxed);
  if (now != kQueued && now != kRequested) return false;
  p.queue_state.store(kMaking, kRelaxed);
  return true;
}

// Makes `p` on this thread (claimed): counted as a worker counts it, and the
// last one made says the queue ran out as a worker would.
void make_here(Pending& p) {
  g_here_now.fetch_add(1, kRelaxed);
  p.make();
  g_here_now.fetch_sub(1, kRelaxed);
  g_made_here.fetch_add(1, kRelaxed);
  finished();
}

// Whether the watchdog is fed for the whole run and not only while a title
// thread waits for a pipeline: with GPU-based validation on (LARP_D3D12_GBV
// with the debug layer). Validation patches every shader, and a frame's time
// under validation says nothing the watchdog should judge.
bool feeds_always() {
  static const bool on = pipeline::detail::env("LARP_D3D12_DEBUG").has_value() &&
                         pipeline::detail::env("LARP_D3D12_GBV").has_value();
  return on;
}

// Ends the episode if no wait is under way and the last ended a second ago
// or more: said in a line if it took a second or more.
void end_episode() {
  State& s = state();
  std::lock_guard lock(s.episode_mu);
  if (!s.episode || !s.episode->ended) return;
  const Episode& e = *s.episode;
  if (g_in_wait.load(kRelaxed) != 0 || Clock::now() - *e.ended < seconds(1)) return;
  const Duration took = std::chrono::duration_cast<Duration>(*e.ended - e.began);
  if (took >= seconds(1)) {
    LARP_LOG(Debug, "gpu", "pipelines: title threads waited for pipelines being made",
             log_arg("frames_begun_meanwhile", less(frame::current(), e.frame)), log_arg("first_frame", e.frame),
             log_arg("s", secs(took)), log_arg("pipelines_made_meanwhile", less(made_so_far(), e.made)),
             log_arg("made_by_title_threads", less(g_made_here.load(kRelaxed), e.here)), log_arg("waits", e.waits));
    LARP_LOG(Debug, "gpu", "pipelines: title threads waited for pipelines being made (the longest, what is left)",
             log_arg("longest_s", secs(e.longest)), log_arg("still_being_made", waiting()));
  } else {
    g_short[0].fetch_add(1, kRelaxed);
    g_short[1].fetch_add(millis(took), kRelaxed);
  }
  s.episode.reset();
}

// Says an episode under way every 30 s (its end is said by end_episode): how
// long so far, the pipelines made meanwhile (by anyone: loaded or compiled),
// and who is making what.
void tell_episode() {
  State& s = state();
  std::lock_guard lock(s.episode_mu);
  if (!s.episode) return;
  Episode& e = *s.episode;
  if (Clock::now() - e.told.value_or(e.began) < seconds(30)) return;
  e.told = Clock::now();
  const u64 workers = g_workers.load(kRelaxed);
  const u64 busy = g_busy.load(kRelaxed);
  LARP_LOG(Debug, "gpu", "pipelines: title threads are waiting for pipelines being made (every 30 s while it lasts)",
           log_arg("s", static_cast<u64>(secs(since(e.began)))), log_arg("first_frame", e.frame),
           log_arg("frames_begun_meanwhile", less(frame::current(), e.frame)),
           log_arg("pipelines_made_meanwhile", less(made_so_far(), e.made)),
           log_arg("made_by_title_threads", less(g_made_here.load(kRelaxed), e.here)),
           log_arg("waits_ended", e.waits));
  LARP_LOG(Debug, "gpu", "pipelines: title threads are waiting for pipelines being made (who makes what)",
           log_arg("title_threads_waiting", g_in_wait.load(kRelaxed)),
           log_arg("title_threads_making", g_here_now.load(kRelaxed)), log_arg("workers_making", busy),
           log_arg("workers_idle", less(workers, busy)), log_arg("being_made", waiting()));
}

// Starts, once, the thread that feeds the title's watchdog twice a second
// while pipelines are queued or being made or a title thread waits for one,
// or all the time (feeds_always) (its heartbeat changes, as when the title
// advances: the watchdog ends the title after 30 seconds without a change),
// and ends the wait episodes.
//
// While the queue is not empty, and not only while a title thread waits in
// here: at its start the title maps its memory pool for some hundred frames'
// worth of time without ending a frame, in no call of ours, and that stretch
// grows with what the workers compile beside it.
void feeder() {
  static std::once_flag started;
  std::call_once(started, [] {
    const bool spawned = pipeline::detail::spawn("larp-watchdog-feed", [] {
      bool fed = false;
      for (;;) {
        Sleep(500);
        const usize at = g_heartbeat.load(kRelaxed);
        if (at != 0 && (g_waiting.load(kRelaxed) != 0 || g_in_wait.load(kRelaxed) != 0 || g_at_phases.load(kRelaxed) ||
                        feeds_always())) {
          // The heartbeat of this build of the title, an aligned 8-byte value
          // in its mapped data; the title only stores times there and
          // compares them.
          InterlockedIncrement64(reinterpret_cast<volatile LONG64*>(at));
          g_feeds.fetch_add(1, kRelaxed);
          if (!fed) {
            fed = true;
            if (feeds_always())
              LARP_LOG(Info, "gpu", "title's watchdog: fed for the whole run (GPU-based validation is on)");
            else
              LARP_LOG(Info, "gpu", "title's watchdog: fed while pipelines are being made");
          }
        }
        end_episode();
        tell_episode();
      }
    });
    if (!spawned) LARP_LOG(Warn, "gpu", "title's watchdog: no thread to feed it");
  });
}

// Whether a draw or dispatch whose pipeline is being made waits for it,
// however long that takes: nothing is dropped for a pipeline that is being
// made. On where the title's watchdog can be fed (feed_watchdog_at: this
// build of the title); otherwise the frame's budget (wait) and the waits
// past it (wait_lasting).
//
// Cold runs dropped the first frames of work the title sets up once and then
// carries from frame to frame (hair strands, the sky's and the lights'
// caches), and stayed wrong minutes after every pipeline was made.
bool waits_for_all() {
  static const bool on = [] {
    const bool fed = g_heartbeat.load(kRelaxed) != 0;
    LARP_LOG(Info, "gpu", "pipelines: draws and dispatches wait for every pipeline being made, however long",
             log_arg("on", fed));
    return fed;
  }();
  return on;
}

struct Noted {
  Doing what;
  u64 frame;
  Noted(Doing what_in, u64 frame_in) : what(what_in), frame(frame_in) {
    if (pipeline_hooks().stall_doing != nullptr) pipeline_hooks().stall_doing(what, frame, true);
  }
  ~Noted() {
    if (pipeline_hooks().stall_doing != nullptr) pipeline_hooks().stall_doing(what, frame, false);
  }
  Noted(const Noted&) = delete;
  Noted& operator=(const Noted&) = delete;
};

// Waits for `p` until it is made: on this thread if no worker has taken it,
// else until the worker is done. The watchdog is fed meanwhile.
//
// A compute pipeline is made here too, not put at the front of the queue for
// a worker: with every pipeline queued at creation the workers are all busy,
// and a pipeline put at the front waited for one of them to come free; made
// here, the title's next need is a compiler of its own beside the workers.
void wait_for(const std::shared_ptr<Pending>& p, u64 frame) {
  LARP_ZONE("pipeline: wait until made");
  State& s = state();
  feeder();
  if (g_in_wait.fetch_add(1, kRelaxed) == 0) {
    std::lock_guard lock(s.episode_mu);
    if (s.episode) {
      s.episode->ended.reset();
    } else {
      Episode e;
      e.began = Clock::now();
      e.frame = frame;
      e.made = made_so_far();
      e.here = g_made_here.load(kRelaxed);
      s.episode = e;
    }
  }
  const auto started = Clock::now();
  if (claim(*p)) {
    const Noted noted(Doing::PipelineMake, frame);
    make_here(*p);
  } else {
    const Noted noted(Doing::PipelineWait, frame);
    std::unique_lock held(s.done_mu);
    Duration said = seconds(60);
    while (p->made.get() == nullptr) {
      s.done.wait_for(held, seconds(1));
      if (since(started) >= said) {
        said *= 2;
        LARP_LOG(Warn, "gpu", "pipeline: a draw or dispatch is still waiting for it",
                 log_arg("s", static_cast<u64>(secs(since(started)))), log_arg("being_made", waiting()),
                 log_arg("shaders", named(p->shaders)));
      }
    }
  }
  const Duration waited = since(started);
  std::lock_guard lock(s.episode_mu);
  if (s.episode) {
    ++s.episode->waits;
    s.episode->longest = std::max(s.episode->longest, waited);
    if (g_in_wait.fetch_sub(1, kRelaxed) == 1) s.episode->ended = Clock::now();
  } else {
    g_in_wait.fetch_sub(1, kRelaxed);
  }
}

// Puts `p`, asked for and not taken by a worker yet, at the front of the queue.
void bump(const std::shared_ptr<Pending>& p) {
  State& s = state();
  std::lock_guard lock(s.queue_mu);
  // The entry further back is passed over once a worker has taken it.
  if (p->queue_state.load(kRelaxed) == kRequested) s.queue.push_front_requested(p);
}

// Waits until `p` is made or `left` has passed.
void until_made(const Pending& p, Duration left) {
  State& s = state();
  const auto started = Clock::now();
  std::unique_lock held(s.done_mu);
  while (p.made.get() == nullptr) {
    const Duration rest = less(left, since(started));
    if (rest == Duration::zero()) break;
    s.done.wait_for(held, rest);
  }
}

// Waits on for `p` after the frame's budget (wait) when what its draw or
// dispatch writes would be lost for good: up to kLastingFrameMs for all of a
// frame's such waits together, and what is banked, so no frame is held
// anywhere near the title's watchdog. A compute pipeline is waited for, not
// made here: one can take a driver many seconds, and a wait can end.
//
// The waits past the frame's budget go only to work the title asks for once:
// - Only in the frame a pipeline is first asked for. A program the title
//   runs every frame asks again in the next one and loses one frame's output;
//   one it runs once has no next frame.
// - The pipeline waited for goes to the front of the queue.
// - Waits bank a quarter of the time that passes, up to kLastingBankMs, so
//   later once-work (a character baked as it streams in) still finds some,
//   and frames are held for no more than a quarter of any long stretch.
void wait_lasting(const std::shared_ptr<Pending>& p, u64 frame) {
  LARP_ZONE("pipeline: wait past the frame's budget");
  State& s = state();
  const Duration bank_most = milliseconds(kLastingBankMs);
  Duration left;
  {
    std::lock_guard lock(s.lasting_mu);
    if (s.lasting_frame != frame) {
      s.lasting_frame = frame;
      s.lasting_spent = Duration::zero();
    }
    const auto now = Clock::now();
    const auto [banked, at] = s.bank.value_or(std::pair(bank_most, now));
    const Duration room = std::min(banked + std::chrono::duration_cast<Duration>(now - at) / 4, bank_most);
    left = std::min(less(Duration(milliseconds(kLastingFrameMs)), s.lasting_spent), room);
    s.lasting_spent += left;
    s.bank = std::pair(less(room, left), now);
  }
  if (left == Duration::zero()) return;
  const auto started = Clock::now();
  if (!p->computes() && claim(*p)) {
    make_here(*p);
  } else {
    bump(p);
    until_made(*p, left);
  }
  const Duration waited = std::min(since(started), left);
  {
    std::lock_guard lock(s.lasting_mu);
    if (s.lasting_frame == frame) s.lasting_spent = less(s.lasting_spent, left - waited);
    if (s.bank) s.bank->first = std::min(s.bank->first + (left - waited), bank_most);
  }
  const bool kept = p->made.get() != nullptr;
  static std::once_flag once;
  std::call_once(once, [&] {
    LARP_LOG(Debug, "gpu", "pipeline: a draw or dispatch whose loss would last waited past the frame's budget (first)",
             log_arg("frame", frame), log_arg("ms", millis(waited)), log_arg("kept", kept));
  });
  g_lasting_kept[kept ? 0 : 1].fetch_add(1, kRelaxed);
  g_lasting_ms.fetch_add(millis(waited), kRelaxed);
}

// Waits for `p` while frame `frame` has budget left (kWaitBudgetMs).
//
// The frame's budget is one for all threads together: a thread that waits
// takes what is left of it and gives back what it did not use. Counted only
// when a wait had ended, the budget was one per thread: each of the title's
// five recording threads began its first wait of a frame with nothing counted
// yet and waited the whole half second.
void wait(Pending& p, u64 frame) {
  LARP_ZONE("pipeline: wait in the frame's budget");
  State& s = state();
  Duration left;
  {
    std::lock_guard lock(s.spent_mu);
    if (s.spent_frame != frame) {
      s.spent_frame = frame;
      s.spent = Duration::zero();
    }
    left = less(Duration(milliseconds(kWaitBudgetMs)), s.spent);
    s.spent += left;
  }
  if (left == Duration::zero()) return;
  const auto started = Clock::now();
  // (A graphics pipeline takes a driver well under the budget mostly; one
  // made here can take longer, and the frame's budget is spent then.)
  if (!p.computes() && claim(p))
    make_here(p);
  else
    until_made(p, left);
  const Duration waited = std::min(since(started), left);
  std::lock_guard lock(s.spent_mu);
  // A frame that began meanwhile has its own budget.
  if (s.spent_frame == frame) s.spent = less(s.spent, left - waited);
}

std::shared_ptr<Pending> next() {
  State& s = state();
  std::unique_lock lock(s.queue_mu);
  for (;;) {
    if (auto p = s.queue.pop()) return p;
    s.available.wait(lock);
  }
}

// Starts the workers on first use: three quarters of the logical processors,
// 2 to 24. A worker is busy for the whole of a compile (the driver's
// compiler runs on the calling thread), and the whole set is made while the
// title stands at its menu, where it has little to do itself.
bool workers() {
  static const bool running = [] {
    const unsigned logical = std::thread::hardware_concurrency();
    const usize count = detail::worker_count(logical == 0 ? 4 : logical);
    LARP_LOG(Info, "gpu", "host pipeline workers: started", log_arg("workers", count));
    bool any = false;
    for (usize i = 0; i < count; ++i) {
      const bool spawned = pipeline::detail::spawn(
          "larp-pipelines-" + std::to_string(i),
          [] {
            for (;;) {
              const auto asked = Clock::now();
              const std::shared_ptr<Pending> p = next();
              const auto began = Clock::now();
              g_busy.fetch_add(1, kRelaxed);
              p->make();
              g_busy.fetch_sub(1, kRelaxed);
              g_worker_ns[0].fetch_add(static_cast<u64>(std::chrono::duration_cast<Duration>(began - asked).count()),
                                       kRelaxed);
              g_worker_ns[1].fetch_add(static_cast<u64>(since(began).count()), kRelaxed);
              finished();
            }
          },
          // Below the title's own threads (loading, recording).
          true);
      if (!spawned) {
        LARP_LOG(Warn, "gpu", "host pipeline workers: one not started");
      } else {
        g_workers.fetch_add(1, kRelaxed);
        any = true;
      }
    }
    return any;
  }();
  return running;
}

// Queues `p`, or puts it ahead of the queued for a draw that asks.
void start(const std::shared_ptr<Pending>& p, u8 priority) {
  // An ask looks under the lock (Queue::push): a worker may be about to
  // release the pipeline it is making (Pending::make).
  if (priority != kRequested && p->queue_state.load(kRelaxed) >= priority) return;
  if (!workers()) {
    if (p->queue_state.exchange(kMaking, kRelaxed) == kNotQueued) p->make();
    return;
  }
  State& s = state();
  std::lock_guard lock(s.queue_mu);
  if (const auto is_new = s.queue.push(p, priority)) {
    if (*is_new) fetch_max(g_peak, g_waiting.fetch_add(1, kRelaxed) + 1);
    s.available.notify_one();
  }
}

// Hands `p` to the workers unless it is queued or made, or one of its
// shaders is skipped (LARP_SKIP_PIPELINES).
void enqueue(const std::shared_ptr<Pending>& p) {
  // One made and released already has its blob: its first draw makes it.
  if (p->warmed.load(kRelaxed)) return;
  if (!pipeline::detail::skipped(p->shaders) && !p->shaders.empty()) start(p, kQueued);
}

// Starts the thread that shows the queue's progress across the top of the
// picture while pipelines are being made, a bar and "made / of" for the batch
// since the queue was last empty (while the title is held, and later for a
// batch of 10 or more: a handful made in play would flash the bar), and that
// ends the hold.
void progress() {
  constexpr u64 kShownFrom = 10;
  const bool spawned = pipeline::detail::spawn("larp-pipelines-progress", [] {
    // What was finished when the batch began, and since when the queue is empty.
    u64 batch_from = g_finished.load(kRelaxed);
    std::optional<Clock::time_point> empty_since;
    std::optional<std::pair<u64, u64>> shown;
    for (;;) {
      Sleep(250);
      const u64 queued = g_waiting.load(kRelaxed);
      const u64 made = less(g_finished.load(kRelaxed), batch_from);
      const u64 of = made + queued;
      const bool hold = g_hold.load(kRelaxed);
      if (queued == 0) {
        if (!empty_since) empty_since = Clock::now();
        if (hold && g_listed_queued.load(kRelaxed) &&
            Clock::now() - *empty_since >= milliseconds(g_hold_empty_ms.load(kRelaxed))) {
          g_hold.store(false, kRelaxed);
          LARP_LOG(Info, "gpu", "pipelines: every queued one is made, the title gets its input",
                   log_arg("made", made));
        }
        if (!g_hold.load(kRelaxed)) {
          batch_from = g_finished.load(kRelaxed);
          if (shown.has_value() && pipeline_hooks().overlay_hide_top != nullptr) pipeline_hooks().overlay_hide_top();
          shown.reset();
          continue;
        }
      } else {
        empty_since.reset();
      }
      if ((hold || of >= kShownFrom) && shown != std::optional(std::pair(made, of))) {
        shown = std::pair(made, of);
        if (pipeline_hooks().overlay_show_at_top != nullptr)
          pipeline_hooks().overlay_show_at_top(progress_panel(made, of));
      }
    }
  });
  if (!spawned) {
    LARP_LOG(Warn, "gpu", "pipelines: no thread for their progress, the title is not held at its menu");
    g_hold.store(false, kRelaxed);
  }
}

// Queues every pipeline the list of earlier runs names, on a thread of its
// own, and starts the progress. The title creates its first pipelines in its
// first seconds, before its menu; from then the workers have the whole set,
// the second batch included, which the title itself creates only when its
// world loads.
//
// With each listed pipeline the quad mask variant if it draws to a target
// set a variant was drawn with: which pipelines fade is said only at the
// draw, but a creation says what it draws to.
void listed() {
  g_hold.store(true, kRelaxed);
  const bool spawned = pipeline::detail::spawn("larp-pipelines-listed", [] {
    const auto began = Clock::now();
    const std::vector<created::Listed> list = created::list();
    const auto containers = created::containers();
    const auto with_variant = created::quads();
    std::unordered_set<std::string> target_sets;
    for (const created::Listed& entry : list) {
      if (!with_variant.contains(entry.key())) continue;
      if (const auto graphics = entry.graphics()) target_sets.insert(graphics->target_set());
    }
    u64 queued = 0, variants = 0, without_shader = 0;
    for (const created::Listed& entry : list) {
      Shaders shaders;
      for (const auto& [stage, hash] : entry.shaders) {
        const auto container = containers.find(hash);
        if (container == containers.end()) break;
        shaders.push_back(pipeline::shader(stage, container->second));
      }
      if (shaders.size() != entry.shaders.size()) {
        ++without_shader;
        continue;
      }
      auto graphics = entry.graphics();
      const bool variant = graphics != nullptr && target_sets.contains(graphics->target_set());
      const auto p = shared(std::make_shared<Pending>(std::move(shaders), std::move(graphics)));
      enqueue(p);
      ++queued;
      if (variant) {
        enqueue(shared(Pending::quad_of(p)));
        ++variants;
      }
    }
    LARP_LOG(Info, "gpu", "pipelines: those of the title's creations in earlier runs are queued",
             log_arg("listed", list.size()), log_arg("queued", queued), log_arg("quad_mask_variants", variants),
             log_arg("their_target_sets", target_sets.size()), log_arg("without_a_stored_shader", without_shader),
             log_arg("ms", millis(since(began))));
    g_listed_queued.store(true, kRelaxed);
  });
  if (!spawned) {
    LARP_LOG(Warn, "gpu", "pipelines: no thread to queue the listed ones");
    g_listed_queued.store(true, kRelaxed);
  }
  progress();
}

}  // namespace

std::string key_of(std::span<const std::pair<std::string_view, std::string_view>> shaders,
                   const GraphicsState* graphics) {
  Blake3 key;
  for (const auto& [stage, hash] : shaders) {
    key.update(bytes(stage));
    key.update(bytes(hash));
  }
  const std::string described = graphics != nullptr ? graphics->describe() : std::string();
  key.update(bytes(described));
  return pipeline::detail::hex(std::span<const u8>(key.finish256()).first(16));
}

std::string quad_key(std::string_view key) {
  std::string text(key);
  text += " quad mask";
  return pipeline::detail::hex(std::span<const u8>(blake3_256(bytes(text))).first(16));
}

Pending::Pending(Shaders shaders_in, std::unique_ptr<GraphicsState> graphics_in)
    : shaders(std::move(shaders_in)), graphics(std::move(graphics_in)) {
  std::vector<std::pair<std::string_view, std::string_view>> named_shaders;
  named_shaders.reserve(shaders.size());
  for (const auto& s : shaders) named_shaders.emplace_back(s->stage, s->hash);
  key_ = key_of(named_shaders, graphics.get());
}

std::shared_ptr<Pending> Pending::quad_of(const std::shared_ptr<Pending>& base) {
  std::shared_ptr<Pending> p(new Pending());
  p->shaders = base->shaders;
  p->key_ = quad_key(base->key_);
  p->base = base;
  return p;
}

Pending::~Pending() = default;

bool Pending::computes() const noexcept { return shaders.size() == 1 && shaders[0]->stage == "compute"; }

bool Pending::lasting() const noexcept {
  return computes() || std::ranges::any_of(shaders, [](const auto& s) {
           return std::ranges::find(kBakePixelShaders, std::string_view(s->hash)) != kBakePixelShaders.end();
         });
}

// The choice (kept or released) is made under the queue's lock, where a
// first ask queues it (start): an ask before the choice is seen by it, and
// one after finds the pipeline not queued.
void Pending::make() {
  if (made.get() != nullptr) return;
  State& s = state();
  const auto host = [&]() -> std::unique_ptr<HostPipeline> {
    if (base == nullptr) return HostPipeline::make(shaders, graphics.get(), false);
    auto variant = HostPipeline::make(shaders, base->graphics.get(), true);
    if (variant != nullptr)
      LARP_LOG(Debug, "gpu", "quad mask variant: made", log_arg("shaders", named(shaders)),
               log_arg("pixel_stage_added", variant->quad_stage));
    return variant;
  };
  // Whether nothing has asked: then it is released, and stands as not queued.
  const auto unasked = [&] {
    std::lock_guard lock(s.queue_mu);
    const bool was_asked = asked.load(kRelaxed) != kNotAsked;
    if (!was_asked) {
      warmed.store(true, kRelaxed);
      queue_state.store(kNotQueued, kRelaxed);
    }
    return !was_asked;
  };
  // A graphics pipeline nothing has asked for is made only for its blob
  // (released below), so not at all when its blob is there already
  // (blobs::unless_on_disk): at a start after the first, the listed ones
  // were all read and created from their blobs and released again. A draw
  // asking for it since makes it now; one asking later finds it released.
  const bool warming = !computes() && asked.load(kRelaxed) == kNotAsked;
  auto [host_pipeline, passed] = blobs::unless_on_disk(warming, host);
  if (passed) {
    if (unasked()) {
      notify_done();
      return;
    }
    host_pipeline = host();
  }
  const bool compute = host_pipeline != nullptr && computes();
  const bool keep = host_pipeline == nullptr || compute || !unasked();
  if (keep) {
    if (host_pipeline != nullptr) (compute ? g_kept_compute : g_kept_for_draws).fetch_add(1, kRelaxed);
    (void)made.set(std::move(host_pipeline));
  } else {
    g_released.fetch_add(1, kRelaxed);
    host_pipeline.reset();
  }
  notify_done();
}

std::shared_ptr<Pending> shared(std::shared_ptr<Pending> p) {
  State& s = state();
  std::lock_guard lock(s.shared_mu);
  auto& entry = s.shared[p->key()];
  if (entry == nullptr) entry = std::move(p);
  return entry;
}

std::shared_ptr<Pending> created(std::shared_ptr<Pending> p) {
  static std::once_flag listed_once;
  std::call_once(listed_once, listed);
  g_created[p->computes() ? 1 : 0].fetch_add(1, kRelaxed);
  auto one = shared(std::move(p));
  enqueue(one);
  return one;
}

const HostPipeline* ready(const std::shared_ptr<Pending>& p) {
  const u64 frame = frame::current();
  u64 expected = kNotAsked;
  if (p->asked.load(kRelaxed) == kNotAsked && p->asked.compare_exchange_strong(expected, frame, kRelaxed) &&
      p->base != nullptr) {
    // The next start makes the variant with its pipeline (listed).
    created::note_quad(p->base->key());
  }
  if (p->made.get() == nullptr) {
    start(p, kRequested);
    if (waits_for_all()) {
      wait_for(p, frame);
    } else {
      wait(*p, frame);
      if (p->made.get() == nullptr && p->lasting() && p->asked.load(kRelaxed) == frame) wait_lasting(p, frame);
    }
  }
  const auto* host = p->made.get();
  return host != nullptr ? host->get() : nullptr;
}

u64 waiting() noexcept { return g_waiting.load(kRelaxed); }
u64 making_now() noexcept { return g_busy.load(kRelaxed) + g_here_now.load(kRelaxed); }

void feed_watchdog_at(usize at) {
  g_heartbeat.store(at, kRelaxed);
  feeder();
}

// From its first creation of a pipeline until the workers' queue has been
// empty for kHoldEmptyMs with the listed pipelines queued. The title's menu
// shows and its world does not start; the menu's own first batch is created
// within seconds of the first creation, far faster than the workers make it,
// so a queue that long empty has no more coming before a button is pressed.
// Held once: the pipelines the title creates later are made beside the title.
bool holding_input() noexcept { return g_hold.load(kRelaxed); }

// Called on the title's thread where the title itself waits for all its
// pipeline jobs, at the end of the routine that builds its render phases:
// that routine's constructors create the title's second batch after the
// start is pressed, and then wait with no limit for the console's compiles;
// here a creation returns at once, so that wait would be over at once and
// the world start with the batch still being made.
void wait_until_all_made() {
  const auto began = Clock::now();
  const u64 queued = g_waiting.load(kRelaxed);
  feeder();
  g_at_phases.store(true, kRelaxed);
  while (g_waiting.load(kRelaxed) > 0) Sleep(50);
  g_at_phases.store(false, kRelaxed);
  LARP_LOG(Info, "gpu", "pipelines: the title's render phases are built, it was held until every queued one was made",
           log_arg("queued_at_its_start", queued), log_arg("ms", millis(since(began))));
}

ProgressPanel progress_panel(u64 made, u64 of) {
  ProgressPanel panel;
  panel.count = std::to_string(made) + " / " + std::to_string(of);
  panel.count_column = static_cast<u16>(panel.columns - panel.count.size());
  panel.filled = of == 0 ? u16{0xffff} : static_cast<u16>(made * 0xffff / of);
  return panel;
}

namespace detail {

std::optional<bool> Queue::push(const std::shared_ptr<Pending>& p, u8 priority) {
  const u8 prev = p->queue_state.load(kRelaxed);
  if (prev >= priority) return std::nullopt;
  p->queue_state.store(priority, kRelaxed);
  (priority == kRequested ? requested : queued).push_back(p);
  return prev == kNotQueued;
}

void Queue::push_front_requested(const std::shared_ptr<Pending>& p) { requested.push_front(p); }

std::shared_ptr<Pending> Queue::pop() {
  const auto take = [](std::deque<std::shared_ptr<Pending>>& line, u8 standing) -> std::shared_ptr<Pending> {
    while (!line.empty()) {
      std::shared_ptr<Pending> p = std::move(line.front());
      line.pop_front();
      if (p->queue_state.load(kRelaxed) == standing) return p;
    }
    return nullptr;
  };
  // A requested entry can have been claimed by a title thread (claim).
  std::shared_ptr<Pending> p = take(requested, kRequested);
  // A queued entry can have been asked for since, and claimed.
  if (p == nullptr) p = take(queued, kQueued);
  if (p != nullptr) p->queue_state.store(kMaking, kRelaxed);
  return p;
}

Counts counts() noexcept {
  Counts c;
  c.finished = g_finished.load(kRelaxed);
  c.made_here = g_made_here.load(kRelaxed);
  c.kept_for_draws = g_kept_for_draws.load(kRelaxed);
  c.kept_compute = g_kept_compute.load(kRelaxed);
  c.released = g_released.load(kRelaxed);
  c.created_graphics = g_created[0].load(kRelaxed);
  c.created_compute = g_created[1].load(kRelaxed);
  c.workers = g_workers.load(kRelaxed);
  c.feeds = g_feeds.load(kRelaxed);
  return c;
}

bool listed_queued() noexcept { return g_listed_queued.load(kRelaxed); }

void set_hold_empty_ms(u32 ms) noexcept { g_hold_empty_ms.store(ms, kRelaxed); }

void forget_shared() {
  State& s = state();
  std::lock_guard lock(s.shared_mu);
  s.shared.clear();
}

}  // namespace detail

}  // namespace larp::gpu::pipeline::make

namespace larp::gpu::pipeline {

u64 making() noexcept { return make::waiting(); }

std::array<u64, 4> host_counts() noexcept {
  return {blobs::made(), blobs::loaded(), make::making_now(), make::waiting()};
}

void feed_watchdog_at(usize at) { make::feed_watchdog_at(at); }
bool holding_input() noexcept { return make::holding_input(); }
void wait_until_all_made() { make::wait_until_all_made(); }

}  // namespace larp::gpu::pipeline
