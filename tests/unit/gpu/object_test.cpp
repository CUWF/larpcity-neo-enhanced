// The GPU object model: ids, counts, answers, private data, names, tables.
#include <cstring>

#include "check.h"
#include "larp/gpu/object.h"

using namespace larp;
namespace ob = larp::gpu::object;

namespace {
std::atomic<int> g_freed{0};
struct Thing {
  ob::Object header;
  int value = 0;
  ~Thing() { g_freed.fetch_add(1); }
};
const auto kThingTable = ob::d3d12_object(ob::missing_table<ob::kResource, 12>());
using Call = ob::Hresult (*)();
bool g_names = true;
}  // namespace

TEST(gpu_object_guid_text_and_is) {
  constexpr auto id = ob::guid(0x6295'9d11, 0xd45f, 0x4884, {0xa0, 0xa3, 0xf7, 0x86, 0x2e, 0xa2, 0x43, 0xae});
  static_assert(id[0] == 0x11 && id[3] == 0x62 && id[4] == 0x5f && id[8] == 0xa0);
  CHECK(ob::guid_text(id) == "62959d11-d45f-4884-a0a3-f7862ea243ae");
  const ob::Iid known[] = {ob::Iid{}, id};
  CHECK(ob::is(&id, known));
  const ob::Iid other = ob::guid(1, 2, 3, {});
  CHECK(!ob::is(&other, known) && !ob::is(nullptr, known));
}

TEST(gpu_object_hand_out_release_and_private_data) {
  const ob::Iid id = ob::guid(7, 7, 7, {});
  const ob::Iid known[] = {id};
  g_freed = 0;
  ob::This out = nullptr;
  // Unknown interface: freed, null out, E_NOINTERFACE.
  const ob::Iid other = ob::guid(8, 8, 8, {});
  CHECK(ob::hand_out(ob::kResource, new Thing{ob::Object(kThingTable.data())}, &other, known, &out) ==
        ob::kNoInterface);
  CHECK(out == nullptr && g_freed == 1);
  // No out: asked whether creation would succeed.
  CHECK(ob::hand_out(ob::kResource, new Thing{ob::Object(kThingTable.data())}, &id, known, nullptr) == ob::kFalse);
  CHECK(g_freed == 2);
  CHECK(ob::hand_out(ob::kResource, new Thing{ob::Object(kThingTable.data()), 5}, &id, known, &out) == ob::kOk);
  REQUIRE(out != nullptr);
  CHECK(out->table() == kThingTable.data() && ob::add_ref(out) == 2);
  // Private data: size query, too small, read back, removal.
  const u8 blob[5] = {1, 2, 3, 4, 5};
  CHECK(ob::set_private_data(out, &id, 5, blob) == ob::kOk);
  u32 size = 0;
  CHECK(ob::get_private_data(out, &id, &size, nullptr) == ob::kOk && size == 5);
  u8 got[8] = {};
  size = 3;
  CHECK(ob::get_private_data(out, &id, &size, got) == ob::kMoreData && size == 5);
  size = 8;
  CHECK(ob::get_private_data(out, &id, &size, got) == ob::kOk && std::memcmp(got, blob, 5) == 0);
  CHECK(ob::get_private_data(out, &other, &size, got) == ob::kNotFound && size == 0);
  CHECK(ob::get_private_data(out, nullptr, &size, got) == ob::kInvalidArg);
  // Last release frees it and its private data.
  CHECK(ob::release_owned<Thing>(out) == 1 && g_freed == 2);
  CHECK(ob::release_owned<Thing>(out) == 0 && g_freed == 3);
  Thing* again = new Thing{ob::Object(kThingTable.data())};
  size = 8;
  CHECK(ob::get_private_data(&again->header, &id, &size, got) == ob::kNotFound);  // even at the same address
  delete again;
}

TEST(gpu_object_static_counts_and_tables) {
  static ob::Object fixed(kThingTable.data());
  CHECK(ob::release(&fixed) == 0);  // never below zero
  CHECK(ob::add_ref(&fixed) == 1 && ob::release(&fixed) == 0);
  // Slots 1 and 2 are add_ref and release; 3, 4, 6 the object methods;
  // the others log once and fail.
  CHECK(kThingTable[1] == reinterpret_cast<ob::Fn>(&ob::add_ref));
  CHECK(kThingTable[6] == reinterpret_cast<ob::Fn>(&ob::set_name));
  CHECK(reinterpret_cast<Call>(kThingTable[9])() == ob::kNotImpl);
  CHECK(reinterpret_cast<Call>(kThingTable[9])() == ob::kNotImpl);
  CHECK(kThingTable[9] != kThingTable[10]);
}

TEST(gpu_object_names_and_parent_device) {
  static ob::Object device(kThingTable.data());
  static ob::Object child(kThingTable.data());
  ob::ObjectHooks hooks;
  hooks.names_on = [] { return g_names; };
  hooks.device = [] { return static_cast<ob::This>(&device); };
  hooks.is_device = [](const ob::Iid* iid) { return iid != nullptr && (*iid)[0] == 0xd0; };
  ob::set_object_hooks(hooks);
  CHECK(ob::set_name(&child, u"shadow map \u00e9") == ob::kOk);
  CHECK(ob::title_name(&child) == std::optional<std::string>("shadow map \xc3\xa9"));
  CHECK(!ob::title_name(&child));  // taken once
  g_names = false;
  CHECK(ob::set_name(&child, u"unseen") == ob::kOk && !ob::title_name(&child));
  ob::Iid dev{};
  dev[0] = 0xd0;
  ob::This out = nullptr;
  CHECK(ob::parent_device(&child, &dev, &out) == ob::kOk && out == &device);
  const ob::Iid not_dev{};
  CHECK(ob::parent_device(&child, &not_dev, &out) == ob::kNoInterface && out == nullptr);
  CHECK(ob::parent_device(&child, &dev, nullptr) == ob::kPointer);
  ob::set_object_hooks({});
  g_names = true;
}

// object.rs's release_boxed_cleans_up_private_data_and_stale_title_name: an
// object freed with its name not taken leaves no name for the next one made
// at its address, and no private data under any id.
TEST(gpu_object_release_forgets_name_and_private_data) {
  ob::ObjectHooks hooks;
  hooks.names_on = [] { return true; };
  ob::set_object_hooks(hooks);
  const ob::Iid id = ob::guid(7, 7, 7, {});
  const ob::Iid id1 = ob::guid(0x11, 0x22, 0x33, {0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44, 0x44});
  const ob::Iid id2 = ob::guid(0x55, 0x66, 0x77, {0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88});
  const ob::Iid low{};
  ob::Iid high;
  high.fill(0xff);
  const ob::Iid known[] = {id};
  ob::This out = nullptr;
  REQUIRE(ob::hand_out(ob::kResource, new Thing{ob::Object(kThingTable.data())}, &id, known, &out) == ob::kOk);
  // A neighbour's entries stay.
  static ob::Object other(kThingTable.data());
  const u8 payload[4] = {1, 2, 3, 4};
  CHECK(ob::set_private_data(&other, &id1, 4, payload) == ob::kOk);
  const ob::Iid* const ids[] = {&id1, &id2, &low, &high};
  for (const ob::Iid* i : ids) CHECK(ob::set_private_data(out, i, 4, payload) == ob::kOk);
  CHECK(ob::set_name(out, u"transient_obj") == ob::kOk);
  u32 len = 4;
  u8 got[4] = {};
  CHECK(ob::get_private_data(out, &id1, &len, got) == ob::kOk && std::memcmp(got, payload, 4) == 0);
  CHECK(ob::release_owned<Thing>(out) == 0);
  CHECK(!ob::title_name(out));
  for (const ob::Iid* i : ids) {
    len = 4;
    CHECK(ob::get_private_data(out, i, &len, got) == ob::kNotFound && len == 0);
  }
  len = 4;
  CHECK(ob::get_private_data(&other, &id1, &len, got) == ob::kOk && len == 4);
  CHECK(ob::set_private_data(&other, &id1, 0, nullptr) == ob::kOk);
  len = 4;
  CHECK(ob::get_private_data(&other, &id1, &len, got) == ob::kNotFound && len == 0);
  ob::set_object_hooks({});
}
