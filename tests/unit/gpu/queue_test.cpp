// Command queues through the device's and their own tables: fence waits,
// submissions cut at memory-value waits (with stand-ins for the host and the
// lists), the present, bottom-of-pipe writes.
#include <windows.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "larp/gpu/device.h"
#include "larp/gpu/fence.h"
#include "larp/gpu/queue.h"

using namespace larp;
namespace ob = larp::gpu::object;
namespace fe = larp::gpu::fence;
namespace qu = larp::gpu::queue;

namespace {
template <class F>
F at(ob::This o, usize slot) {
  return reinterpret_cast<F>(o->table()[slot]);
}
using Signal = ob::Hresult (*)(ob::This, ob::This, u64);
using Execute = void (*)(ob::This, u32, const ob::This*);
using Present = ob::Hresult (*)(ob::This, u32, const qu::Plane*, const u8*);
using Release = u32 (*)(ob::This);

ob::This make_fence(u64 initial) {
  ob::This f = nullptr;
  fe::create(nullptr, initial, 0, &fe::kFenceIids[0], &f);
  return f;
}
ob::This make_queue(u32 kind) {
  const ob::This dev = gpu::device::device();
  const qu::Desc desc{kind, 0, 0, 1};
  ob::This q = nullptr;
  at<ob::Hresult (*)(ob::This, const qu::Desc*, const ob::Iid*, ob::This*)>(dev, 8)(dev, &desc, &qu::kQueueIids[0], &q);
  return q;
}
u32 let_go(ob::This o) { return at<Release>(o, 2)(o); }

// What the stand-in host and lists were asked, in order (the watcher's
// thread asks too).
std::mutex g_mu;
std::vector<std::string> g_log;
void said(std::string s) {
  std::lock_guard lock(g_mu);
  g_log.push_back(std::move(s));
}
std::vector<std::string> take_log() {
  std::lock_guard lock(g_mu);
  return std::exchange(g_log, {});
}
bool logged(const std::vector<std::string>& log, std::initializer_list<const char*> want) {
  if (log.size() != want.size()) return false;
  usize i = 0;
  for (const char* w : want)
    if (log[i++] != w) return false;
  return true;
}

// Stand-in lists: an object header each (never called), named by a letter.
struct FakeList {
  ob::Object header{nullptr};
  char name;
  std::vector<qu::ValueWait> waits;
  explicit FakeList(char n) : name(n) {}
};
char name_of(ob::This l) { return reinterpret_cast<const FakeList*>(l)->name; }
std::string names(std::span<const ob::This> lists) {
  std::string s;
  for (const ob::This l : lists) s += name_of(l);
  return s;
}
std::atomic<int> g_dropped{0};
std::atomic<bool> g_host{true}, g_late{false}, g_late_signal{false};
std::optional<std::array<u64, 2>> g_late_met;

qu::Taken taken_of(std::span<const ob::This> lists) {
  std::vector<usize> order(lists.size());
  for (usize i = 0; i < order.size(); ++i) order[i] = i;
  return qu::Taken(new std::string(names(lists)), std::move(order), [](void* p) {
    g_dropped.fetch_add(1);
    delete static_cast<std::string*>(p);
  });
}
std::string consumed(qu::Taken& t) {
  auto* const p = static_cast<std::string*>(t.release());
  std::string s = *p;
  delete p;
  return s;
}

qu::QueueHooks fake_hooks() {
  qu::QueueHooks h;
  h.host = [] { return g_host.load(); };
  h.host_late = [] { return g_late.load(); };
  h.host_execute = [](std::span<const ob::This> lists) { said("execute " + names(lists)); };
  h.host_execute_taken = [](const qu::Taken& t) { said("execute taken " + *static_cast<std::string*>(t.lists())); };
  h.host_execute_late = [](qu::Taken t, u32 kind, std::array<u64, 2> after) {
    said("late " + consumed(t) + " kind " + std::to_string(kind) + " after " + std::to_string(after[0]) + "," +
         std::to_string(after[1]));
  };
  h.host_late_signal = [](uptr, u64 value) {
    if (g_late_signal) said("late signal " + std::to_string(value));
    return g_late_signal.load();
  };
  h.host_late_met = [](const qu::ValueWait&) { return g_late_met; };
  h.list_cut = [](ob::This l) { return !reinterpret_cast<const FakeList*>(l)->waits.empty(); };
  h.list_detach = [](std::span<const ob::This> lists) { return taken_of(lists); };
  h.list_detach_parts = [](std::span<const ob::This> lists) {
    // One entry per run of lists up to the next wait.
    std::vector<qu::Part> parts;
    std::vector<ob::This> run;
    std::vector<qu::ValueWait> waits;
    for (const ob::This l : lists) {
      const auto& w = reinterpret_cast<const FakeList*>(l)->waits;
      if (!w.empty()) {
        if (!run.empty() || !parts.empty() || !waits.empty()) parts.push_back({std::exchange(waits, {}), taken_of(run)});
        run.clear();
        waits = w;
      }
      run.push_back(l);
    }
    parts.push_back({std::move(waits), taken_of(run)});
    return parts;
  };
  h.list_tables_done = [](std::span<const ob::This> lists) { said("tables done " + names(lists)); };
  h.list_recycle = [](qu::Taken t) { said("recycle " + consumed(t)); };
  h.dlssfg_submitted = [](std::span<const ob::This> lists) { said("submitted " + names(lists)); };
  return h;
}

std::atomic<int> g_presents{0};

// The report once no lock was found held (the watcher looks every 100 us).
std::vector<std::string> report_of_held() {
  for (int i = 0;; ++i) {
    auto lines = qu::held_report();
    bool locked = false;
    for (const auto& l : lines) locked = locked || l.find("locked") != std::string::npos;
    if (!locked || i == 1000) return lines;
    Sleep(1);
  }
}
}  // namespace

TEST(gpu_queue_tables_descriptions_and_layouts) {
  gpu::device::detail::reset_newer();
  const ob::This dev = gpu::device::device();
  using Create = ob::Hresult (*)(ob::This, const qu::Desc*, const ob::Iid*, ob::This*);
  using CreateX = ob::Hresult (*)(ob::This, const qu::DescX*, const ob::Iid*, ob::This*);
  const qu::Desc desc{2, -1, 3, 4};
  ob::This q = nullptr;
  CHECK(at<Create>(dev, 8)(dev, nullptr, &qu::kQueueIids[0], &q) == ob::kInvalidArg);
  CHECK(at<Create>(dev, 8)(dev, &desc, &fe::kFenceIids[0], &q) == ob::kNoInterface && q == nullptr);
  CHECK(at<Create>(dev, 8)(dev, &desc, &qu::kQueueIids[0], nullptr) == ob::kFalse);
  CHECK(at<Create>(dev, 8)(dev, &desc, &qu::kQueueIids[0], &q) == ob::kOk);
  REQUIRE(q != nullptr);
  // The title reads the list type right after the header.
  CHECK(reinterpret_cast<const u32*>(q)[4] == 2);
  qu::Desc got{};
  at<void (*)(ob::This, qu::Desc*)>(q, 26)(q, &got);
  at<void (*)(ob::This, qu::Desc*)>(q, 26)(q, nullptr);
  CHECK(got.kind == 2 && got.priority == -1 && got.flags == 3 && got.nodes == 4);
  u64 frequency = 0;
  CHECK(at<ob::Hresult (*)(ob::This, u64*)>(q, 16)(q, &frequency) == ob::kOk && frequency == 100'000'000);
  CHECK(at<ob::Hresult (*)(ob::This, u64*)>(q, 16)(q, nullptr) == ob::kInvalidArg);
  at<void (*)(ob::This)>(q, 11)(q);  // markers: nothing
  ob::This same = nullptr, parent = nullptr;
  const auto query = at<ob::Hresult (*)(ob::This, const ob::Iid*, ob::This*)>(q, 0);
  CHECK(query(q, &gpu::kPageableIids[2], &same) == ob::kOk && same == q);
  CHECK(query(q, &fe::kFenceIids[0], &same) == ob::kNoInterface && same == nullptr);
  gpu::device::install();
  CHECK(at<ob::Hresult (*)(ob::This, const ob::Iid*, ob::This*)>(q, 7)(q, &gpu::device::kIid, &parent) == ob::kOk &&
        parent == dev);
  // Signal and Wait refuse a null fence; a slot not written says so.
  CHECK(at<Signal>(q, 14)(q, nullptr, 1) == ob::kInvalidArg && at<Signal>(q, 15)(q, nullptr, 1) == ob::kInvalidArg);
  CHECK(at<ob::Hresult (*)()>(q, 29)() == ob::kNotImpl);
  CHECK(let_go(q) == 1 && let_go(q) == 0);

  // The console's description: created as on PC, one node.
  const qu::DescX x{3, 7, 9, 1};
  ob::This qx = nullptr;
  CHECK(at<CreateX>(dev, 48)(dev, nullptr, &qu::kQueueIids[0], &qx) == ob::kInvalidArg);
  CHECK(at<CreateX>(dev, 48)(dev, &x, &qu::kQueueIids[0], &qx) == ob::kOk);
  REQUIRE(qx != nullptr);
  at<void (*)(ob::This, qu::Desc*)>(qx, 26)(qx, &got);
  CHECK(got.kind == 3 && got.priority == 0 && got.flags == 7 && got.nodes == 1);
  const ob::Fn* const older = qx->table();
  CHECK(let_go(qx) == 0);

  // A device made as ID3D12Device11: queues with two more methods before
  // Signal, every slot from 0x70 on two later.
  const u32 params[1] = {gpu::device::kCheckedVersion};
  ob::This newer_dev = nullptr;
  CHECK(gpu::device::create(nullptr, params, &gpu::device::kLevelIids[8], &newer_dev) == ob::kOk);
  const ob::This qn = make_queue(0);
  REQUIRE(qn != nullptr);
  CHECK(qn->table() != older);
  for (const usize slot : {0u, 2u, 7u, 10u, 11u, 12u, 13u}) CHECK(qn->table()[slot] == older[slot]);
  for (const usize slot : {14u, 15u, 16u, 26u, 30u, 32u, 33u}) CHECK(qn->table()[slot + 2] == older[slot]);
  CHECK(at<ob::Hresult (*)(ob::This, u64*)>(qn, 18)(qn, &frequency) == ob::kOk);
  CHECK(at<ob::Hresult (*)()>(qn, 14)() == ob::kNotImpl && at<ob::Hresult (*)()>(qn, 37)() == ob::kNotImpl);
  CHECK(let_go(qn) == 0);
  gpu::device::detail::reset_newer();
}

TEST(gpu_queue_waits_for_fences) {
  gpu::device::detail::reset_newer();
  qu::set_queue_hooks({});
  qu::install();
  const ob::This q = make_queue(0), f = make_fence(3), g = make_fence(0);
  REQUIRE(q != nullptr && f != nullptr && g != nullptr);
  const auto signal = at<Signal>(q, 14), wait = at<Signal>(q, 15);
  // Nothing held: a signal sets the fence at once; a wait for a value reached is nothing.
  CHECK(signal(q, g, 1) == ob::kOk && fe::value(g) == 1);
  CHECK(wait(q, f, 3) == ob::kOk && qu::held_report().empty());
  CHECK(signal(q, g, 2) == ob::kOk && fe::value(g) == 2);
  // A wait for a value not reached: what the queue is given next is held, in order.
  CHECK(wait(q, f, 5) == ob::kOk);
  CHECK(signal(q, g, 7) == ob::kOk && fe::value(g) == 2);
  CHECK(wait(q, g, 7) == ob::kOk);  // reached only by the queue's own signal before it
  CHECK(signal(q, g, 8) == ob::kOk && fe::value(g) == 2);
  const auto report = qu::held_report();
  REQUIRE(report.size() == 1);
  char expected[256];
  std::snprintf(expected, sizeof expected,
                "queue %#zx kind 0 stands at a wait for the fence %#zx to reach 5 (now 3); behind it 2 fence waits, "
                "0 value waits, 0 submissions, 2 signals [\"%#zx to 7 (now 2)\", \"%#zx to 8 (now 2)\"]",
                reinterpret_cast<usize>(q), reinterpret_cast<usize>(f), reinterpret_cast<usize>(g),
                reinterpret_cast<usize>(g));
  CHECK(report[0] == expected);
  // A signal short of the value moves nothing; the title's signal on the fence that gets
  // there runs the line.
  const auto fence_signal = at<ob::Hresult (*)(ob::This, u64)>(f, 10);
  CHECK(fence_signal(f, 4) == ob::kOk && fe::value(g) == 2 && qu::held_report().size() == 1);
  CHECK(fence_signal(f, 5) == ob::kOk && fe::value(g) == 8 && qu::held_report().empty());
  // The layer's own move of a fence (a list's bottom-of-pipe write) is seen at the next look.
  CHECK(wait(q, f, 6) == ob::kOk && signal(q, g, 9) == ob::kOk && fe::value(g) == 8);
  fe::set(f, 6);
  CHECK(fe::value(g) == 8);
  qu::release_held(false, qu::Releaser::Helper);
  CHECK(fe::value(g) == 9);
  // A present runs what a queue still holds, whatever its fence.
  const u64 frames = qu::presented();
  qu::on_present([] { g_presents.fetch_add(1); });
  CHECK(wait(q, f, 100) == ob::kOk && signal(q, g, 10) == ob::kOk && fe::value(g) == 9);
  CHECK(at<Present>(q, 30)(q, 0, nullptr, nullptr) == ob::kOk);
  CHECK(fe::value(g) == 10 && qu::presented() == frames + 1 && g_presents == 1 && qu::held_report().empty());
  // The last release of a queue that holds something takes it off the list.
  CHECK(wait(q, f, 100) == ob::kOk && signal(q, g, 11) == ob::kOk && qu::held_report().size() == 1);
  CHECK(let_go(q) == 0 && qu::held_report().empty() && fe::value(g) == 10);
  const auto waited = qu::release_waited();
  CHECK((waited.size() == 5 && qu::release_waited() == std::array<u64, 5>{}));
  CHECK(let_go(f) == 0 && let_go(g) == 0);
  fe::set_fence_hooks({});
}

TEST(gpu_queue_submissions_cut_at_value_waits) {
  gpu::device::detail::reset_newer();
  qu::install();
  g_host = true;
  g_late = false;
  g_late_signal = false;
  g_late_met.reset();
  g_dropped = 0;
  FakeList a('A'), b('B'), c('C'), d('D');
  std::atomic<u32> word{0};
  c.waits.push_back({reinterpret_cast<u64>(&word), 3, 1, false});  // until the word is 1
  const ob::This abcd[4] = {&a.header, &b.header, &c.header, &d.header};
  const ob::This q = make_queue(2), g = make_fence(0);
  REQUIRE(q != nullptr && g != nullptr);
  const auto execute = at<Execute>(q, 10);
  const auto signal = at<Signal>(q, 14);

  // No host device: nothing runs.
  qu::set_queue_hooks({});
  execute(q, 2, abcd);
  CHECK(report_of_held().empty());
  qu::set_queue_hooks(fake_hooks());
  take_log();
  execute(q, 2, nullptr);
  CHECK(take_log().empty());

  // Lists without waits run at once and are waited for.
  execute(q, 2, abcd);
  CHECK(logged(take_log(), {"execute AB", "tables done AB", "submitted AB"}));

  // The lists before the first that waits run at once; the rest is held
  // part by part, the queue standing at the value.
  execute(q, 4, abcd);
  CHECK(logged(take_log(), {"execute AB", "tables done AB", "submitted ABCD"}));
  CHECK(signal(q, g, 5) == ob::kOk && fe::value(g) == 0);
  auto report = report_of_held();
  REQUIRE(report.size() == 1);
  CHECK(report[0].find("kind 2 stands at ValueWait { address: " + std::to_string(reinterpret_cast<u64>(&word)) +
                       ", comparison: 3, reference: 1, wide: false } (in memory now: Some(0)); behind it 0 fence "
                       "waits, 1 value waits, 1 submissions, 1 signals") != std::string::npos);
  // What it is given meanwhile goes behind, whole.
  execute(q, 2, abcd);
  CHECK(logged(take_log(), {"submitted AB"}));
  // The value stored with no call behind the store: the watcher has the queues looked at.
  const u64 looks = qu::detail::watcher_looks();
  word = 1;
  for (int i = 0; i < 500 && !report_of_held().empty(); ++i) Sleep(10);
  CHECK(fe::value(g) == 5 && qu::detail::watcher_looks() > looks && report_of_held().empty());
  CHECK(logged(take_log(), {"execute taken CD", "recycle CD", "execute taken AB", "recycle AB"}));
  CHECK(g_dropped == 0);

  // A value not met at a present: passed, the queue runs on.
  word = 0;
  execute(q, 2, abcd + 2);
  CHECK(logged(take_log(), {"submitted CD"}) && report_of_held().size() == 1);
  CHECK(at<Present>(q, 30)(q, 0, nullptr, nullptr) == ob::kOk);
  CHECK(logged(take_log(), {"execute taken CD", "recycle CD"}) && report_of_held().empty());

  // Submissions sent to the card and not waited for: the lists' host sides
  // go with them; a part behind a wait the flights will meet goes behind
  // their marks; signals go behind the flights.
  g_late = true;
  execute(q, 2, abcd);
  CHECK(logged(take_log(), {"late AB kind 2 after 0,0", "submitted AB"}));
  g_late_met = std::array<u64, 2>{3, 4};
  execute(q, 3, abcd + 1);
  CHECK(logged(take_log(), {"late B kind 2 after 0,0", "submitted BCD", "late CD kind 2 after 3,4"}));
  g_late_met.reset();
  g_late_signal = true;
  CHECK(signal(q, g, 6) == ob::kOk && fe::value(g) == 5);
  CHECK(logged(take_log(), {"late signal 6"}));
  // Held behind a wait, the signal joins the flights when the queue gets there.
  execute(q, 2, abcd + 2);
  CHECK(signal(q, g, 7) == ob::kOk);
  CHECK(logged(take_log(), {"submitted CD"}));
  word = 1;
  qu::release_held(false, qu::Releaser::Helper);
  CHECK(logged(take_log(), {"late CD kind 2 after 0,0", "late signal 7"}) && fe::value(g) == 5);
  g_late_signal = false;
  g_late = false;

  // A queue freed with a submission still held lets its lists go.
  word = 0;
  execute(q, 2, abcd + 2);
  CHECK(report_of_held().size() == 1 && g_dropped == 0);
  CHECK(let_go(q) == 0 && g_dropped == 1 && report_of_held().empty());
  take_log();

  // The present shows the first plane's first resource, the later planes over it.
  static std::vector<std::string> shown;
  shown.clear();
  qu::QueueHooks h = fake_hooks();
  h.resource_host_side = [](ob::This r) {
    return name_of(r) == 'A' ? qu::HostTexture(std::make_shared<char>(name_of(r))) : qu::HostTexture();
  };
  h.resource_host_copy = [](ob::This r) {
    return name_of(r) == 'D' ? qu::HostTexture() : qu::HostTexture(std::make_shared<char>(name_of(r)));
  };
  h.reflex_present_begin = []() -> u64 {
    shown.push_back("reflex begins");
    return 77;
  };
  h.reflex_present_end = [](u64 frame) { shown.push_back("reflex ends " + std::to_string(frame)); };
  h.host_present = [](const qu::HostTexture& first, std::span<const qu::HostTexture> over, u64) {
    std::string s = std::string("present ") + *static_cast<const char*>(first.get()) + " over ";
    for (const auto& o : over) s += *static_cast<const char*>(o.get());
    shown.push_back(s);
  };
  h.capture_frame_drew = [](u64, u64 drawn) { shown.push_back("drew " + std::to_string(drawn)); };
  h.draw_drawn = []() -> u64 { return 12; };
  qu::set_queue_hooks(h);
  const ob::This p = make_queue(0);
  REQUIRE(p != nullptr);
  qu::Plane planes[4] = {};
  planes[0] = {1, 1, &abcd[0], nullptr, nullptr, 0, {}};
  planes[1] = {1, 2, &abcd[1], nullptr, nullptr, 0, {}};
  planes[2] = {1, 0, &abcd[2], nullptr, nullptr, 0, {}};  // no resources
  planes[3] = {1, 1, &abcd[3], nullptr, nullptr, 0, {}};  // no host copy
  CHECK(at<Present>(p, 30)(p, 4, planes, nullptr) == ob::kOk);
  CHECK(shown == std::vector<std::string>({"drew 12", "reflex begins", "present A over B", "reflex ends 77"}));
  // A first resource with no host side, or no host device: nothing is shown.
  shown.clear();
  CHECK(at<Present>(p, 30)(p, 3, planes + 1, nullptr) == ob::kOk);
  g_host = false;
  CHECK(at<Present>(p, 30)(p, 4, planes, nullptr) == ob::kOk);
  CHECK(shown == std::vector<std::string>({"drew 12", "drew 12"}));
  g_host = true;
  // A look that finds no queue at a memory value sends the watcher to sleep again.
  CHECK(at<Signal>(p, 15)(p, g, 1000) == ob::kOk && report_of_held().size() == 1);
  CHECK(let_go(p) == 0 && let_go(g) == 0 && report_of_held().empty());
  qu::set_queue_hooks({});
  fe::set_fence_hooks({});
}

TEST(gpu_queue_value_waits_and_bottom_of_pipe_writes) {
  // The comparison functions, value against reference; 32-bit waits look at the low half.
  const auto holds = [](u32 comparison, u64 value, u64 reference, bool wide) {
    return qu::ValueWait{8, comparison, reference, wide}.holds_for(value);
  };
  CHECK(!holds(1, 5, 5, true) && holds(8, 5, 6, true) && holds(0, 5, 6, true) && holds(99, 5, 6, true));
  CHECK(holds(2, 4, 5, true) && !holds(2, 5, 5, true) && holds(3, 5, 5, true) && !holds(3, 4, 5, true));
  CHECK(holds(4, 5, 5, true) && !holds(4, 6, 5, true) && holds(5, 6, 5, true) && !holds(5, 5, 5, true));
  CHECK(holds(6, 4, 5, true) && !holds(6, 5, 5, true) && holds(7, 5, 5, true) && !holds(7, 4, 5, true));
  CHECK(holds(3, 0x1'0000'0005, 0x2'0000'0005, false) && !holds(3, 0x1'0000'0005, 0x2'0000'0005, true));
  // Memory: read through the kernel; no address or no memory counts as met.
  u64 word = 0x1'0000'0002;
  const u64 at_word = reinterpret_cast<u64>(&word);
  CHECK((qu::ValueWait{at_word, 3, 2, false}.met() && !qu::ValueWait{at_word, 3, 2, true}.met()));
  CHECK((qu::ValueWait{at_word, 3, 2, false}.now() == 2 && qu::ValueWait{at_word, 3, 2, true}.now() == word));
  CHECK((qu::ValueWait{0, 1, 0, true}.met() && !qu::ValueWait{0, 1, 0, true}.now()));
  void* const reserved = VirtualAlloc(nullptr, 0x1000, MEM_RESERVE, PAGE_NOACCESS);
  REQUIRE(reserved != nullptr);
  const qu::ValueWait nowhere{reinterpret_cast<u64>(reserved), 1, 0, true};
  CHECK((nowhere.met() && !nowhere.now() && nowhere.place() == std::pair<uptr, usize>(reinterpret_cast<uptr>(reserved), 8)));
  VirtualFree(reserved, 0, MEM_RELEASE);
  // host::read_into, where it is there.
  qu::QueueHooks h;
  h.host_read_into = [](const u8*, std::span<u8> into) {
    into[0] = 9;
    return true;
  };
  static uptr wrote_at;
  static usize wrote_len;
  h.heapfeed_layer_wrote = [](uptr at_, usize len) {
    wrote_at = at_;
    wrote_len = len;
  };
  qu::set_queue_hooks(h);
  CHECK((qu::ValueWait{at_word, 3, 9, false}.met() && qu::ValueWait{at_word, 3, 9, false}.now() == 9));

  using W = qu::Written;
  u8 title[16];
  std::memset(title, 0xee, sizeof title);
  W{W::Kind::Value, 0x1122'3344'5566'7788}.write(title + 1, 4);
  CHECK(title[0] == 0xee && title[1] == 0x88 && title[4] == 0x55 && title[5] == 0xee);
  CHECK(wrote_at == reinterpret_cast<uptr>(title + 1) && wrote_len == 4);
  W{W::Kind::Value, 0x1122'3344'5566'7788}.write(title + 3, 8);
  CHECK(title[3] == 0x88 && title[10] == 0x11 && title[11] == 0xee && wrote_len == 8);
  const u64 mapped = 0xabcd'0000'1234;
  u64 out = 0;
  W{W::Kind::Mapped, reinterpret_cast<u64>(&mapped)}.write(reinterpret_cast<u8*>(&out), 8);
  CHECK(out == mapped);
  std::atomic<u64> answer{41};
  W{W::Kind::Answer, reinterpret_cast<u64>(&answer)}.write(reinterpret_cast<u8*>(&out), 8);
  CHECK(out == 41);
  // The layer's own words: stored whole, or added to, and not announced.
  wrote_len = 0;
  W{W::Kind::Own, 7}.write(reinterpret_cast<u8*>(&answer), 4);
  CHECK(answer == 7);
  W{W::Kind::Add, reinterpret_cast<u64>(&mapped)}.write(reinterpret_cast<u8*>(&answer), 8);
  CHECK(answer == mapped + 7 && wrote_len == 0);
  // The clocks: the GPU's at 100 MHz from its first use, the CPU's counter.
  u64 t0 = 0, t1 = 0, cpu = 0;
  W{W::Kind::GpuTimestamp, 0}.write(reinterpret_cast<u8*>(&t0), 8);
  Sleep(20);
  W{W::Kind::GpuTimestamp, 0}.write(reinterpret_cast<u8*>(&t1), 8);
  CHECK(t1 - t0 >= 1'500'000 && t1 - t0 < 100'000'000);
  LARGE_INTEGER before{}, after{};
  QueryPerformanceCounter(&before);
  W{W::Kind::SystemTimestamp, 0}.write(reinterpret_cast<u8*>(&cpu), 8);
  QueryPerformanceCounter(&after);
  CHECK(cpu >= static_cast<u64>(before.QuadPart) && cpu <= static_cast<u64>(after.QuadPart));
  qu::set_queue_hooks({});
}
