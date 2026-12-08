// Second batch of the runtime: XAsync and task queues, QueryApiImpl, and the
// offline areas (user, package, game ui, networking, speech) through the
// method tables titles call.
#include <cstring>
#include <string>
#include <vector>

#include "check.h"
#include "larp/hle/modules/speech.h"
#include "larp/hle/modules/xasync.h"
#include "larp/hle/modules/xgameruntime.h"
#include "larp/hle/modules/xgameui.h"
#include "larp/hle/modules/xnetworking.h"
#include "larp/hle/modules/xpackage.h"
#include "larp/hle/modules/xuser.h"
#include "larp/hle/registry.h"

namespace {

using namespace larp;
using namespace larp::hle;
using xasync::AsyncBlock;
using xasync::Queue;
using xgameruntime::Guid;
using xgameruntime::Hresult;
using xgameruntime::kOk;
using xgameruntime::Object;

// The method in `slot` of an object's table, as title code calls it.
template <class Fn>
Fn* method(const Object* object, usize slot) {
  return reinterpret_cast<Fn*>(const_cast<void*>(object->vtable[slot]));
}

const Object* query(const Guid& provider, const Guid& iid) {
  void* out = nullptr;
  if (xgameruntime::QueryApiImpl(&provider, &iid, &out) != kOk) return nullptr;
  return static_cast<const Object*>(out);
}

std::vector<int> g_events;

void on_complete(AsyncBlock*) { g_events.push_back(2); }
Hresult do_work(AsyncBlock*) {
  g_events.push_back(1);
  return kOk;
}
void on_monitor(void*, Queue*, u32 port) { g_events.push_back(10 + static_cast<int>(port)); }
Hresult recording_provider(u32 op, const xasync::ProviderData*) {
  g_events.push_back(100 + static_cast<int>(op));
  return kOk;
}
void on_task(void* context, bool canceled) { *static_cast<int*>(context) = canceled ? 2 : 1; }
void on_terminated(void* context) { *static_cast<bool*>(context) = true; }

char g_identity = 0;
char g_other_identity = 0;

}  // namespace

TEST(xasync_run_completes_in_order) {
  g_events.clear();
  Queue* queue = nullptr;
  REQUIRE(xasync::XTaskQueueCreate(0, 0, &queue) == kOk);  // manual, manual
  REQUIRE(queue != nullptr);
  u64 token = 0;
  CHECK(xasync::XTaskQueueRegisterMonitor(queue, nullptr, &on_monitor, &token) == kOk);
  CHECK(token != 0);

  AsyncBlock block{};
  block.queue = queue;
  block.callback = &on_complete;
  CHECK(xasync::XAsyncRun(&block, nullptr) == xasync::kInvalidArg);
  CHECK(xasync::XAsyncRun(&block, &do_work) == kOk);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xasync::kPending);
  // A block in flight cannot begin a second call.
  CHECK(xasync::XAsyncRun(&block, &do_work) == xasync::kInvalidArg);
  // Queued on the work port: the monitor heard of it, nothing ran.
  CHECK(g_events == std::vector<int>({10}));

  CHECK(!xasync::XTaskQueueDispatch(queue, 1, 0));  // nothing on the completion port yet
  CHECK(xasync::XTaskQueueDispatch(queue, 0, 0));
  // The work ran, the call is over, and the completion routine is queued.
  CHECK(g_events == std::vector<int>({10, 1, 11}));
  CHECK(xasync::XAsyncGetStatus(&block, true) == kOk);
  CHECK(!xasync::XTaskQueueDispatch(queue, 0, 0));

  CHECK(xasync::XTaskQueueDispatch(queue, 1, 0));
  CHECK(g_events == std::vector<int>({10, 1, 11, 2}));
  CHECK(!xasync::XTaskQueueDispatch(queue, 1, 0));

  usize size = 99;
  CHECK(xasync::XAsyncGetResultSize(&block, &size) == kOk);
  CHECK(size == 0);

  xasync::XTaskQueueUnregisterMonitor(queue, token);
  xasync::XTaskQueueCloseHandle(queue);
}

TEST(xasync_cancel) {
  g_events.clear();
  Queue* queue = nullptr;
  REQUIRE(xasync::XTaskQueueCreate(3, 3, &queue) == kOk);  // immediate, immediate

  AsyncBlock block{};
  block.queue = queue;
  block.callback = &on_complete;
  CHECK(xasync::XAsyncBegin(&block, nullptr, &g_identity, nullptr, nullptr) == xasync::kInvalidArg);
  CHECK(xasync::XAsyncBegin(nullptr, nullptr, &g_identity, nullptr, &recording_provider) == xasync::kInvalidArg);
  CHECK(xasync::XAsyncBegin(&block, nullptr, &g_identity, nullptr, &recording_provider) == kOk);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xasync::kPending);
  CHECK(g_events == std::vector<int>({100}));

  xasync::XAsyncCancel(&block);
  // Cancel, then cleanup, then the completion routine (an immediate port).
  CHECK(g_events == std::vector<int>({100, 103, 104, 2}));
  CHECK(xasync::XAsyncGetStatus(&block, true) == xasync::kAbort);
  usize size = 99;
  CHECK(xasync::XAsyncGetResultSize(&block, &size) == xasync::kAbort);
  CHECK(size == 99);
  CHECK(xasync::XAsyncGetResult(&block, &g_identity, 0, nullptr, nullptr) == xasync::kAbort);

  // The call is gone: a second cancel and a late completion change nothing.
  xasync::XAsyncCancel(&block);
  xasync::XAsyncComplete(&block, kOk, 0);
  CHECK(g_events.size() == 4);
  CHECK(xasync::XAsyncGetStatus(&block, false) == xasync::kAbort);

  xasync::XTaskQueueCloseHandle(queue);
}

TEST(xasync_result_size_and_result) {
  AsyncBlock block{};
  const u32 value = 0xDEADBEEFu;
  CHECK(xasync::finished_with(&block, &g_identity, xasync::bytes(value)) == kOk);
  CHECK(xasync::XAsyncGetStatus(&block, true) == kOk);
  usize size = 0;
  CHECK(xasync::XAsyncGetResultSize(&block, &size) == kOk);
  CHECK(size == sizeof(u32));
  CHECK(xasync::XAsyncGetResultSize(&block, nullptr) == xasync::kInvalidArg);
  CHECK(xasync::XAsyncGetResultSize(nullptr, &size) == xasync::kInvalidArg);

  u32 out = 0;
  usize used = 0;
  CHECK(xasync::XAsyncGetResult(&block, &g_other_identity, sizeof out, &out, &used) == xasync::kInvalidArg);
  CHECK(xasync::XAsyncGetResult(&block, &g_identity, 2, &out, &used) == xasync::kNotSufficientBuffer);
  CHECK(xasync::XAsyncGetResult(&block, &g_identity, sizeof out, nullptr, &used) == xasync::kNotSufficientBuffer);
  CHECK(xasync::XAsyncGetResult(&block, &g_identity, sizeof out, &out, &used) == kOk);
  CHECK(out == value);
  CHECK(used == sizeof(u32));
  // The call ended with its result; the block still tells status and size.
  CHECK(xasync::XAsyncGetResult(&block, &g_identity, sizeof out, &out, &used) == xasync::kIllegalMethodCall);
  CHECK(xasync::XAsyncGetStatus(&block, false) == kOk);

  // An error has no data; a success without data reports none used.
  AsyncBlock failed{};
  CHECK(xasync::finished(&failed, &g_identity, xasync::kAbort) == kOk);
  CHECK(xasync::XAsyncGetStatus(&failed, false) == xasync::kAbort);
  AsyncBlock empty{};
  CHECK(xasync::finished(&empty, &g_identity, kOk) == kOk);
  used = 7;
  CHECK(xasync::XAsyncGetResult(&empty, &g_identity, 0, nullptr, &used) == kOk);
  CHECK(used == 0);
}

TEST(xtaskqueue_terminate_and_handles) {
  Queue* queue = nullptr;
  CHECK(xasync::XTaskQueueCreate(4, 0, &queue) == xasync::kInvalidArg);
  CHECK(xasync::XTaskQueueCreate(0, 0, nullptr) == xasync::kInvalidArg);
  REQUIRE(xasync::XTaskQueueCreate(0, 3, &queue) == kOk);  // manual work, immediate completion

  Queue* twin = nullptr;
  CHECK(xasync::XTaskQueueDuplicateHandle(queue, &twin) == kOk);
  CHECK(twin == queue);
  xasync::XTaskQueueCloseHandle(twin);

  void* port = nullptr;
  CHECK(xasync::XTaskQueueGetPort(queue, 2, &port) == xasync::kInvalidArg);
  CHECK(xasync::XTaskQueueGetPort(queue, 0, &port) == kOk);
  CHECK(port != nullptr);

  int immediate = 0;
  CHECK(xasync::XTaskQueueSubmitDelayedCallback(queue, 1, 0, &immediate, &on_task) == kOk);
  CHECK(immediate == 1);
  CHECK(!xasync::XTaskQueueDispatch(queue, 1, 0));  // not a manual port
  CHECK(xasync::XTaskQueueSubmitDelayedCallback(queue, 2, 0, &immediate, &on_task) == xasync::kInvalidArg);
  CHECK(xasync::XTaskQueueSubmitDelayedCallback(queue, 0, 0, &immediate, nullptr) == xasync::kInvalidArg);

  int queued = 0;
  CHECK(xasync::XTaskQueueSubmitDelayedCallback(queue, 0, 0, &queued, &on_task) == kOk);
  CHECK(queued == 0);
  bool terminated = false;
  CHECK(xasync::XTaskQueueTerminate(queue, false, &terminated, &on_terminated) == kOk);
  CHECK(queued == 2);  // cancelled
  CHECK(terminated);
  CHECK(xasync::XTaskQueueSubmitDelayedCallback(queue, 0, 0, &queued, &on_task) == xasync::kAbort);
  CHECK(!xasync::XTaskQueueDispatch(queue, 0, 0xFFFF'FFFFu));  // ends at once: nothing can come
  xasync::XTaskQueueCloseHandle(queue);
}

TEST(query_api_impl_finds_objects) {
  CHECK(query(xasync::kProvider, xasync::kProvider) == &xasync::object);
  CHECK(query(xuser::kProvider, xuser::kIid) == &xuser::object);
  CHECK(query(xuser::kProvider, xuser::kProvider) == &xuser::object);
  CHECK(query(xuser::kProvider, xuser::kGamertagIid) == &xuser::gamertag_object);
  CHECK(query(xuser::kDeviceProvider, xuser::kDeviceIid) == &xuser::device_object);
  CHECK(query(xnetworking::kProvider, xnetworking::kProvider) == &xnetworking::object);
  CHECK(query(xnetworking::kProvider, xnetworking::kIid2026) == &xnetworking::object);
  CHECK(query(xpackage::kProvider, xpackage::kIid2026) == &xpackage::object);
  CHECK(query(xgameui::kProvider, xgameui::kIid2026) == &xgameui::object);
  CHECK(query(speech::kProvider, speech::kIid) == &speech::object);

  // A known provider with an interface id we do not know, an unknown pair,
  // null arguments: not supported, and the out pointer is left alone.
  int marker = 0;
  void* out = &marker;
  CHECK(xgameruntime::QueryApiImpl(&xpackage::kProvider, &xpackage::kProvider, &out) == xgameruntime::kNotSupported);
  CHECK(out == &marker);
  const Guid unknown{0x12345678, 0x1234, 0x5678, {1, 2, 3, 4, 5, 6, 7, 8}};
  CHECK(xgameruntime::QueryApiImpl(&unknown, &unknown, &out) == xgameruntime::kNotSupported);
  CHECK(xgameruntime::QueryApiImpl(nullptr, &unknown, &out) == xgameruntime::kNotSupported);
  CHECK(xgameruntime::QueryApiImpl(&unknown, nullptr, &out) == xgameruntime::kNotSupported);
  CHECK(xgameruntime::QueryApiImpl(&xasync::kProvider, &xasync::kProvider, nullptr) == xgameruntime::kNotSupported);
  static_assert(xgameruntime::kNotSupported == static_cast<Hresult>(0x80070032u));

  CHECK(xgameruntime::to_string(xasync::kProvider) == "073b7dcb-1fcf-4030-94be-e3c9eb623428");

  // Objects are static: AddRef and Release answer 1; an unset slot E_NOTIMPL.
  const Object* object = &speech::object;
  CHECK(method<u32(const Object*)>(object, 1)(object) == 1);
  CHECK(method<u32(const Object*)>(object, 2)(object) == 1);
  CHECK(method<Hresult(const Object*)>(object, 0)(object) == xasync::kNotImpl);
  CHECK(object->area == "accessibility");
}

TEST(xgameruntime_module_and_helpers) {
  const HleModule module = xgameruntime::module();
  CHECK(module.name == "xgameruntime");
  CHECK(module.serves("xgameruntime.dll"));
  CHECK(module.exports.size() == 8);
  bool has_query = false;
  for (const HleExport& e : module.exports) {
    if (e.name == "QueryApiImpl") has_query = e.address == reinterpret_cast<uptr>(&xgameruntime::QueryApiImpl);
  }
  CHECK(has_query);
  CHECK(xgameruntime::XGameRuntimeInitialize() == kOk);
  CHECK(xgameruntime::InitializeApiImplEx2(1, 2, 3, nullptr) == kOk);

  u8 buffer[8] = {};
  usize used = 0;
  CHECK(xgameruntime::put_string("abc", 3, buffer, &used) == xasync::kNotSufficientBuffer);
  CHECK(xgameruntime::put_string("abc", 4, buffer, &used) == kOk);
  CHECK(used == 4);
  CHECK(std::memcmp(buffer, "abc", 4) == 0);
  CHECK(xgameruntime::put<u32>(nullptr, 1) == xasync::kInvalidArg);
  CHECK(!xgameruntime::text(nullptr).has_value());
  CHECK(xgameruntime::text("x") == std::string("x"));
  const u64 first = xgameruntime::token();
  CHECK(xgameruntime::token() == first + 1);
}

TEST(xuser_offline_user) {
  const Object* o = query(xuser::kProvider, xuser::kIid);
  REQUIRE(o != nullptr);
  using Handle = const xuser::User*;

  // Adding a user completes at once with the one handle.
  AsyncBlock block{};
  CHECK(method<Hresult(const Object*, u32, AsyncBlock*)>(o, 7)(o, 0, &block) == kOk);
  CHECK(xasync::XAsyncGetStatus(&block, true) == kOk);
  Handle user = nullptr;
  CHECK(method<Hresult(const Object*, AsyncBlock*, Handle*)>(o, 8)(o, &block, &user) == kOk);
  REQUIRE(user != nullptr);

  u64 id = 0;
  CHECK(method<Hresult(const Object*, Handle, u64*)>(o, 11)(o, user, &id) == kOk);
  CHECK(id == xuser::kXuid);
  CHECK(method<Hresult(const Object*, Handle, u64*)>(o, 9)(o, user, &id) == kOk);
  CHECK(id == xuser::kLocalId);

  Handle found = nullptr;
  CHECK(method<Hresult(const Object*, u64, Handle*)>(o, 12)(o, xuser::kXuid, &found) == kOk);
  CHECK(found == user);
  CHECK(method<Hresult(const Object*, u64, Handle*)>(o, 12)(o, 5, &found) == xuser::kUserNotFound);
  CHECK(method<i32(const Object*, Handle, Handle)>(o, 5)(o, user, found) == 0);
  CHECK(method<i32(const Object*, Handle, Handle)>(o, 5)(o, user, nullptr) == 1);

  bool guest = true;
  CHECK(method<Hresult(const Object*, Handle, bool*)>(o, 13)(o, user, &guest) == kOk);
  CHECK(!guest);
  u32 state = 9;
  CHECK(method<Hresult(const Object*, Handle, u32*)>(o, 14)(o, user, &state) == kOk);
  CHECK(state == 0);
  u32 age = 0;
  CHECK(method<Hresult(const Object*, Handle, u32*)>(o, 19)(o, user, &age) == kOk);
  CHECK(age == 3);

  bool has = false;
  u32 reason = 9;
  CHECK(method<Hresult(const Object*, Handle, u32, u32, bool*, u32*)>(o, 20)(o, user, 0, 254, &has, &reason) == kOk);
  CHECK(has);
  CHECK(reason == 0);

  // The gamertag, through the main object and the gamertag interface.
  using Gamertag = Hresult(const Object*, Handle, u32, usize, u8*, usize*);
  u8 name[16] = {};
  usize used = 0;
  CHECK(method<Gamertag>(o, 15)(o, user, 0, sizeof name, name, &used) == kOk);
  CHECK(used == 7);
  CHECK(std::memcmp(name, "Player", 7) == 0);
  const Object* g = query(xuser::kProvider, xuser::kGamertagIid);
  REQUIRE(g != nullptr);
  CHECK(method<Gamertag>(g, 3)(g, user, 2, sizeof name, name, &used) == kOk);  // modern suffix: none
  CHECK(used == 1);
  CHECK(name[0] == 0);
  CHECK(method<Gamertag>(g, 3)(g, user, 1, 6, name, &used) == xasync::kNotSufficientBuffer);

  // Tokens come from the service.
  AsyncBlock token{};
  using TokenAsync = Hresult(const Object*, Handle, u32, const char*, const char*, usize, const void*, usize,
                             const void*, AsyncBlock*);
  CHECK(method<TokenAsync>(o, 23)(o, user, 0, "GET", "https://example.invalid/", 0, nullptr, 0, nullptr, &token) ==
        kOk);
  CHECK(xasync::XAsyncGetStatus(&token, true) == xuser::kFailedToGetToken);
  usize size = 0;
  CHECK(method<Hresult(const Object*, AsyncBlock*, usize*)>(o, 24)(o, &token, &size) == xuser::kFailedToGetToken);

  // No device belongs to the user; change events register and never fire.
  const Object* d = query(xuser::kDeviceProvider, xuser::kDeviceIid);
  REQUIRE(d != nullptr);
  CHECK(method<Hresult(const Object*, const void*, Handle*)>(d, 3)(d, nullptr, &found) == xuser::kUserNotFound);
  u64 registration = 0;
  CHECK(method<Hresult(const Object*, const void*, void*, const void*, u64*)>(o, 33)(o, nullptr, nullptr, nullptr,
                                                                                     &registration) == kOk);
  CHECK(registration != 0);
  CHECK(method<bool(const Object*, u64, bool)>(o, 34)(o, registration, true));
}

TEST(xpackage_own_installation) {
  const Object* o = query(xpackage::kProvider, xpackage::kIid2026);
  REQUIRE(o != nullptr);
  const std::string ours = xpackage::identifier();
  CHECK(ours.size() == 8);

  u8 buffer[33] = {};
  CHECK(method<Hresult(const Object*, usize, u8*)>(o, 3)(o, sizeof buffer, buffer) == kOk);
  CHECK(ours == reinterpret_cast<const char*>(buffer));
  CHECK(method<Hresult(const Object*, usize, u8*)>(o, 3)(o, 8, buffer) == xasync::kNotSufficientBuffer);
  CHECK(method<bool(const Object*)>(o, 4)(o));

  using Availability = Hresult(const Object*, const char*, u32, const void*, u32*);
  u32 availability = 9;
  CHECK(method<Availability>(o, 12)(o, ours.c_str(), 0, nullptr, &availability) == kOk);
  CHECK(availability == 0);
  CHECK(method<Availability>(o, 12)(o, "SOMETHINGELSE", 0, nullptr, &availability) == xpackage::kNoPackage);
  CHECK(method<Availability>(o, 12)(o, nullptr, 0, nullptr, &availability) == xpackage::kNoPackage);

  using Monitor = Hresult(const Object*, const char*, u32, const void*, u32, const void*, const void**);
  const void* monitor = nullptr;
  CHECK(method<Monitor>(o, 5)(o, ours.c_str(), 0, nullptr, 0, nullptr, &monitor) == kOk);
  CHECK(monitor != nullptr);
  xpackage::Progress progress{1, 2, 3, false, false};
  method<void(const Object*, const void*, xpackage::Progress*)>(o, 7)(o, monitor, &progress);
  CHECK(progress.launchable);
  CHECK(progress.completed);
  CHECK(progress.total_bytes == progress.installed_bytes);
  CHECK(progress.total_bytes == progress.launch_bytes);

  // Installing chunks is done at once; the result is the monitor.
  using Install = Hresult(const Object*, const char*, u32, const void*, u32, bool, AsyncBlock*);
  AsyncBlock install{};
  CHECK(method<Install>(o, 16)(o, ours.c_str(), 0, nullptr, 0, true, &install) == kOk);
  const void* installed = nullptr;
  CHECK(method<Hresult(const Object*, AsyncBlock*, const void**)>(o, 17)(o, &install, &installed) == kOk);
  CHECK(installed == monitor);

  u64 bytes = 9;
  bool confirm = true;
  using Estimate = Hresult(const Object*, const char*, u32, const void*, u64*, bool*);
  CHECK(method<Estimate>(o, 18)(o, ours.c_str(), 0, nullptr, &bytes, &confirm) == kOk);
  CHECK(bytes == 0);
  CHECK(!confirm);

  // No other package: mounting fails, uninstalling is refused, none listed.
  AsyncBlock mount{};
  CHECK(method<Hresult(const Object*, const char*, AsyncBlock*)>(o, 37)(o, "DLC", &mount) == kOk);
  CHECK(xasync::XAsyncGetStatus(&mount, true) == xpackage::kNoPackage);
  const void* mounted = nullptr;
  CHECK(method<Hresult(const Object*, AsyncBlock*, const void**)>(o, 38)(o, &mount, &mounted) == xpackage::kNoPackage);
  CHECK(!method<bool(const Object*, const char*)>(o, 34)(o, "DLC"));
  CHECK(method<Hresult(const Object*, u32, u32, void*, const void*)>(o, 39)(o, 1, 0, nullptr, nullptr) == kOk);
  CHECK(method<Hresult(const Object*, const void*, usize, u8*)>(o, 25)(o, nullptr, sizeof buffer, buffer) ==
        xasync::kInvalidArg);
}

TEST(xgameui_profile_card_and_limit) {
  const Object* o = query(xgameui::kProvider, xgameui::kIid2026);
  REQUIRE(o != nullptr);
  AsyncBlock block{};
  CHECK(method<Hresult(const Object*, AsyncBlock*, const void*, u64)>(o, 7)(o, &block, nullptr, xuser::kXuid) == kOk);
  CHECK(xasync::XAsyncGetStatus(&block, true) == kOk);
  CHECK(method<Hresult(const Object*, AsyncBlock*)>(o, 8)(o, &block) == kOk);

  CHECK(xgameui::detail::limit("hello", 0) == "hello");
  CHECK(xgameui::detail::limit("hello", 3) == "hel");
  CHECK(xgameui::detail::limit("hello", 9) == "hello");
  // Characters, not bytes: "h", e-acute (two bytes), "l".
  CHECK(xgameui::detail::limit("h\xc3\xa9l", 2) == "h\xc3\xa9");
}

TEST(xnetworking_offline) {
  const Object* o = query(xnetworking::kProvider, xnetworking::kIid2026);
  REQUIRE(o != nullptr);
  u16 port = 0;
  CHECK(method<Hresult(const Object*, u16*)>(o, 3)(o, &port) == kOk);
  CHECK(port == 3074);
  CHECK(method<Hresult(const Object*, u16*)>(o, 3)(o, nullptr) == xasync::kInvalidArg);

  AsyncBlock block{};
  CHECK(method<Hresult(const Object*, AsyncBlock*)>(o, 4)(o, &block) == kOk);
  port = 0;
  CHECK(method<Hresult(const Object*, AsyncBlock*, u16*)>(o, 5)(o, &block, &port) == kOk);
  CHECK(port == 3074);

  xnetworking::ConnectivityHint hint{};
  CHECK(method<Hresult(const Object*, xnetworking::ConnectivityHint*)>(o, 15)(o, &hint) == kOk);
  CHECK((hint == xnetworking::ConnectivityHint{1, 0, 0, true, false, false, false}));

  AsyncBlock security{};
  CHECK(method<Hresult(const Object*, const char*, AsyncBlock*)>(o, 8)(o, "https://example.invalid/", &security) ==
        kOk);
  CHECK(xasync::XAsyncGetStatus(&security, true) == xnetworking::kUnreachable);
  usize size = 0;
  CHECK(method<Hresult(const Object*, AsyncBlock*, usize*)>(o, 9)(o, &security, &size) == xnetworking::kUnreachable);
  CHECK(method<Hresult(const Object*, void*, const void*)>(o, 14)(o, nullptr, nullptr) == xnetworking::kUnreachable);

  u64 registration = 0;
  CHECK(method<Hresult(const Object*, const void*, void*, const void*, u64*)>(o, 16)(o, nullptr, nullptr, nullptr,
                                                                                     &registration) == kOk);
  CHECK(registration != 0);
  CHECK(method<bool(const Object*, u64, bool)>(o, 17)(o, registration, false));
}

TEST(speech_is_silent) {
  const Object* o = query(speech::kProvider, speech::kIid);
  REQUIRE(o != nullptr);
  CHECK(method<Hresult(const Object*, void*, const void*)>(o, 8)(o, nullptr, nullptr) == kOk);
  const u8* synthesizer = nullptr;
  CHECK(method<Hresult(const Object*, const u8**)>(o, 9)(o, &synthesizer) == kOk);
  REQUIRE(synthesizer != nullptr);
  CHECK(method<Hresult(const Object*, const u8*)>(o, 11)(o, synthesizer) == kOk);

  using CreateStream = Hresult(const Object*, const u8*, const char*, const u8**);
  const u8* stream = nullptr;
  CHECK(method<CreateStream>(o, 13)(o, synthesizer, "hello", &stream) == kOk);
  REQUIRE(stream != nullptr);
  CHECK(stream != synthesizer);
  const u8* ssml = nullptr;
  CHECK(method<CreateStream>(o, 21)(o, synthesizer, "<speak>hello</speak>", &ssml) == kOk);
  CHECK(ssml == stream);

  usize size = 0;
  CHECK(method<Hresult(const Object*, const u8*, usize*)>(o, 15)(o, stream, &size) == kOk);
  CHECK(size == 44);

  using StreamData = Hresult(const Object*, const u8*, usize, u8*, usize*);
  u8 wave[64] = {};
  usize used = 0;
  CHECK(method<StreamData>(o, 16)(o, stream, 43, wave, &used) == xasync::kNotSufficientBuffer);
  CHECK(method<StreamData>(o, 16)(o, stream, sizeof wave, nullptr, &used) == xasync::kNotSufficientBuffer);
  CHECK(method<StreamData>(o, 16)(o, stream, sizeof wave, wave, &used) == kOk);
  CHECK(used == 44);
  CHECK(std::memcmp(wave, "RIFF\x24\0\0\0WAVEfmt ", 16) == 0);
  CHECK(std::memcmp(wave + 36, "data\0\0\0\0", 8) == 0);
  CHECK(wave[24] == 0x80 && wave[25] == 0x3e);  // 16,000 Hz

  CHECK(method<Hresult(const Object*, const u8*)>(o, 14)(o, stream) == kOk);
  CHECK(method<Hresult(const Object*, const u8*)>(o, 10)(o, synthesizer) == kOk);
}
