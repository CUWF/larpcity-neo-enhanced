// Fences and command signatures through the device's table.
#include <windows.h>

#include <atomic>

#include "check.h"
#include "larp/gpu/device.h"
#include "larp/gpu/fence.h"
#include "larp/gpu/signature.h"

using namespace larp;
namespace ob = larp::gpu::object;
namespace fe = larp::gpu::fence;
namespace sg = larp::gpu::signature;

namespace {
template <class F>
F at(ob::This o, usize slot) {
  return reinterpret_cast<F>(o->table()[slot]);
}
bool signaled(HANDLE e) { return WaitForSingleObject(e, 0) == WAIT_OBJECT_0; }
std::atomic<int> g_held{0}, g_settled{0};
std::atomic<u64> g_reached{0};
ob::This g_settle_fence = nullptr;
}  // namespace

TEST(gpu_fence_values_events_and_signals) {
  const ob::This dev = gpu::device::device();
  using Create = ob::Hresult (*)(ob::This, u64, u32, const ob::Iid*, ob::This*);
  ob::This f = nullptr;
  CHECK(at<Create>(dev, 36)(dev, 5, 3, &fe::kFenceIids[0], &f) == ob::kOk);
  REQUIRE(f != nullptr);
  fe::FenceHooks hooks;
  hooks.queue_release_held = [] { g_held.fetch_add(1); };
  hooks.reached = [](uptr, u64 v) { g_reached.store(v); };
  fe::set_fence_hooks(hooks);
  const auto completed = at<u64 (*)(ob::This)>(f, 8);
  const auto on_completion = at<ob::Hresult (*)(ob::This, u64, HANDLE)>(f, 9);
  const auto signal = at<ob::Hresult (*)(ob::This, u64)>(f, 10);
  CHECK(completed(f) == 5 && at<u32 (*)(ob::This)>(f, 11)(f) == 3);
  // The GPU address is where the value lives: titles read it there.
  CHECK(*reinterpret_cast<const u64*>(at<u64 (*)(ob::This)>(f, 12)(f)) == 5);
  // Already reached: set at once.
  const HANDLE now = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  CHECK(on_completion(f, 4, now) == ob::kOk && signaled(now));
  // Later values: set when a signal reaches them, in any order.
  const HANDLE at7 = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  const HANDLE at9 = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  CHECK(on_completion(f, 9, at9) == ob::kOk && on_completion(f, 7, at7) == ob::kOk);
  CHECK(!signaled(at7) && !signaled(at9));
  CHECK(signal(f, 8) == ob::kOk);
  CHECK(signaled(at7) && !signaled(at9) && completed(f) == 8 && g_reached == 8 && g_held == 1);
  fe::set(f, 9);  // the layer's own move: no queue release
  CHECK(signaled(at9) && fe::value(f) == 9 && g_held == 1);
  // A blocking wait (no event) for a value not reached: refused, unless the
  // host's late submissions reach it when settled.
  CHECK(on_completion(f, 9, nullptr) == ob::kOk);
  CHECK(on_completion(f, 10, nullptr) == ob::kNotImpl);
  g_settle_fence = f;
  hooks.host_late = [] { return true; };
  hooks.host_settle_for_fence = [] {
    g_settled.fetch_add(1);
    fe::set(g_settle_fence, 10);
  };
  fe::set_fence_hooks(hooks);
  CHECK(on_completion(f, 10, nullptr) == ob::kOk && g_settled == 1);
  CHECK(on_completion(f, 11, nullptr) == ob::kNotImpl && g_settled == 2);
  fe::set_fence_hooks({});
  // Queries and release.
  ob::This same = nullptr;
  CHECK(at<ob::Hresult (*)(ob::This, const ob::Iid*, ob::This*)>(f, 0)(f, &gpu::kPageableIids[1], &same) == ob::kOk);
  CHECK(at<u32 (*)(ob::This)>(f, 2)(f) == 1 && at<u32 (*)(ob::This)>(f, 2)(f) == 0);
  for (const HANDLE h : {now, at7, at9}) CloseHandle(h);
}

TEST(gpu_command_signature_keeps_its_layout) {
  const ob::This dev = gpu::device::device();
  using Create = ob::Hresult (*)(ob::This, const sg::Desc*, ob::This, const ob::Iid*, ob::This*);
  const std::array<u32, 4> args[2] = {{5, 0, 0, 0}, {1, 0, 0, 0}};  // root constants, then a draw
  const sg::Desc desc{32, 2, args, 0};
  ob::This s = nullptr;
  CHECK(at<Create>(dev, 41)(dev, &desc, nullptr, &sg::kSignatureIids[0], &s) == ob::kOk);
  const auto l = sg::layout(s);
  REQUIRE(l.has_value());
  CHECK(l->stride == 32 && l->arguments.size() == 2 && l->arguments[0][0] == 5 && l->arguments[1][0] == 1);
  CHECK(!sg::layout(nullptr));
  const sg::Desc bad{32, 1, nullptr, 0};
  CHECK(at<Create>(dev, 41)(dev, &bad, nullptr, &sg::kSignatureIids[0], &s) == ob::kInvalidArg);
  CHECK(at<Create>(dev, 41)(dev, nullptr, nullptr, &sg::kSignatureIids[0], &s) == ob::kInvalidArg);
  const sg::Desc none{16, 0, nullptr, 0};
  ob::This empty = nullptr;
  CHECK(at<Create>(dev, 41)(dev, &none, nullptr, &sg::kSignatureIids[3], &empty) == ob::kOk);
  CHECK(sg::layout(empty)->arguments.empty());
  CHECK(at<u32 (*)(ob::This)>(s, 2)(s) == 0 && at<u32 (*)(ob::This)>(empty, 2)(empty) == 0);
}
