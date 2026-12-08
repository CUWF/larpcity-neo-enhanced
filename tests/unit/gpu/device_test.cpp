// The device through its table: creation, queries, feature support.
#include "check.h"
#include "larp/gpu/device.h"
#include "larp/gpu/dxgi.h"
#include "larp/gpu/frame.h"
#include "larp/gpu/pipeline.h"
#include "larp/gpu/root.h"

using namespace larp;
namespace ob = larp::gpu::object;
namespace dv = larp::gpu::device;

namespace {
template <class F>
F at(ob::This o, usize slot) {
  return reinterpret_cast<F>(o->table()[slot]);
}
using Query = ob::Hresult (*)(ob::This, const ob::Iid*, ob::This*);
using Feature = ob::Hresult (*)(ob::This, u32, void*, u32);
}  // namespace

TEST(gpu_device_create_and_query) {
  dv::detail::reset_newer();
  const u32 params[4] = {dv::kCheckedVersion};
  ob::This dev = nullptr;
  CHECK(dv::create(nullptr, params, &dv::kIid, &dev) == ob::kOk && dev == dv::device());
  CHECK(!dv::newer());
  CHECK(dv::create(nullptr, params, &dv::kLevelIids[3], nullptr) == ob::kFalse);
  const ob::Iid unknown = ob::guid(9, 9, 9, {});
  CHECK(dv::create(nullptr, params, &unknown, &dev) == ob::kNoInterface);
  CHECK(dv::create(nullptr, nullptr, &dv::kIid, &dev) == ob::kInvalidArg);
  CHECK(dv::create(nullptr, params, &dv::kLevelIids[8], &dev) == ob::kOk && dv::newer());
  dv::detail::reset_newer();
  // Queries: every level, the DXGI side and back.
  ob::This out = nullptr;
  for (const auto& iid : dv::kLevelIids) CHECK(at<Query>(dev, 0)(dev, &iid, &out) == ob::kOk && out == dev);
  CHECK(at<Query>(dev, 0)(dev, &gpu::dxgi::kDeviceIids[1], &out) == ob::kOk && out == gpu::dxgi::device());
  dv::install();
  CHECK(at<Query>(out, 0)(out, &dv::kLevelIids[0], &out) == ob::kOk && out == dev);
  // A device child's parent is the device.
  CHECK(ob::parent_device(nullptr, &dv::kIid, &out) == ob::kOk && out == dev);
  ob::set_object_hooks({});
  // Slots: node count, the ported creators, missing ones.
  CHECK(at<u32 (*)(ob::This)>(dev, 7)(dev) == 1);
  CHECK(dev->table()[16] == reinterpret_cast<ob::Fn>(&gpu::root::create));
  CHECK(dev->table()[80] == reinterpret_cast<ob::Fn>(&gpu::frame::wait));
  CHECK(dev->table()[10] == reinterpret_cast<ob::Fn>(&gpu::pipeline::create_graphics));
  CHECK(at<ob::Hresult (*)()>(dev, 74)() == ob::kNotImpl);  // 0x250 RegisterPagePoolX: the pager does not run
  ob::This pipeline = reinterpret_cast<ob::This>(1);
  using Unknown = ob::Hresult (*)(ob::This, const u8*, const ob::Iid*, ob::This*);
  CHECK(at<Unknown>(dev, 57)(dev, nullptr, nullptr, &pipeline) == ob::kNotImpl && pipeline == nullptr);
}

TEST(gpu_device_feature_support) {
  const ob::This dev = dv::device();
  const auto check = at<Feature>(dev, 13);
  u32 options[16] = {};
  CHECK(check(dev, 0, options, sizeof options) == ob::kOk && options[9] == 40 && options[15] == 2);
  CHECK(check(dev, 0, options, 60) == ob::kInvalidArg);
  u32 arch[4] = {0, 9, 9, 9};
  CHECK(check(dev, 1, arch, 16) == ob::kOk && arch[1] == 0 && arch[2] == 1 && arch[3] == 1);
  arch[0] = 1;
  CHECK(check(dev, 1, arch, 16) == ob::kInvalidArg);
  struct Levels {
    u32 count;
    const u32* requested;
    u32 highest;
  };
  const u32 asked[] = {0xb000, 0xc100, 0xc200, 0xd000};
  Levels lv{4, asked, 0};
  CHECK(check(dev, 2, &lv, sizeof lv) == ob::kOk && lv.highest == 0xc200);
  const u32 too_high[] = {0xd000};
  lv = {1, too_high, 0};
  CHECK(check(dev, 2, &lv, sizeof lv) == dv::kUnsupported);
  u32 format[3] = {28, 0, 0};
  CHECK(check(dev, 3, format, 12) == ob::kOk && format[1] == 0x7fff'ffff && format[2] == 0xffff);
  u32 ms[4] = {28, 4, 0, 0};
  CHECK(check(dev, 4, ms, 16) == ob::kOk && ms[3] == 1);
  ms[1] = 3;
  CHECK(check(dev, 4, ms, 16) == ob::kOk && ms[3] == 0);
  CHECK(check(dev, 99, ms, 16) == ob::kNotImpl);
  // Virtual memory: all of user space.
  dv::VirtualMemory vm{1, 2, 3, 0, 0};
  CHECK(dv::configure_virtual_memory(&vm) == ob::kOk && vm.lowest > 0 && vm.highest > vm.lowest);
  CHECK(dv::configure_virtual_memory(nullptr) == ob::kInvalidArg);
}
