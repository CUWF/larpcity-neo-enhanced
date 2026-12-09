// The DXGI objects through their tables, as a title walks them.
#include <string_view>

#include "check.h"
#include "larp/gpu/console.h"
#include "larp/gpu/dxgi.h"

using namespace larp;
namespace ob = larp::gpu::object;
namespace dx = larp::gpu::dxgi;

namespace {
template <class F>
F at(ob::This o, usize slot) {
  return reinterpret_cast<F>(o->table()[slot]);
}
using Query = ob::Hresult (*)(ob::This, const ob::Iid*, ob::This*);
using Index = ob::Hresult (*)(ob::This, u32, ob::This*);
}  // namespace

TEST(gpu_dxgi_walk_device_adapter_factory_output) {
  const ob::This dev = dx::device();
  ob::This out = nullptr;
  // Each base interface answers with the same object.
  for (const auto& iid : dx::kDeviceIids) CHECK(at<Query>(dev, 0)(dev, &iid, &out) == ob::kOk && out == dev);
  const ob::Iid unknown = ob::guid(1, 1, 1, {});
  CHECK(at<Query>(dev, 0)(dev, &unknown, &out) == ob::kNoInterface && out == nullptr);
  // Device -> adapter (GetParent and GetAdapter).
  ob::This adapter = nullptr;
  CHECK(at<Query>(dev, 6)(dev, &dx::kAdapterIids[2], &adapter) == ob::kOk && adapter != nullptr);
  ob::This adapter2 = nullptr;
  CHECK(at<ob::Hresult (*)(ob::This, ob::This*)>(dev, 7)(dev, &adapter2) == ob::kOk && adapter2 == adapter);
  // Adapter -> factory -> adapter 0 only (EnumAdapters and EnumAdapters1).
  ob::This factory = nullptr;
  CHECK(at<Query>(adapter, 6)(adapter, &dx::kFactoryIids[1], &factory) == ob::kOk);
  CHECK(at<Index>(factory, 7)(factory, 0, &out) == ob::kOk && out == adapter);
  CHECK(at<Index>(factory, 12)(factory, 0, &out) == ob::kOk && out == adapter);
  CHECK(at<Index>(factory, 7)(factory, 1, &out) == ob::kNotFound);
  // Adapter -> output 0; output's parent is the adapter.
  ob::This output = nullptr;
  CHECK(at<Index>(adapter, 7)(adapter, 0, &output) == ob::kOk && output != nullptr);
  CHECK(at<Index>(adapter, 7)(adapter, 1, &out) == ob::kNotFound);
  CHECK(at<Query>(output, 6)(output, &dx::kAdapterIids[0], &out) == ob::kOk && out == adapter);
  // The description.
  dx::AdapterDescription d{};
  using Describe = ob::Hresult (*)(ob::This, dx::AdapterDescription*);
  CHECK(at<Describe>(adapter, 8)(adapter, &d) == ob::kOk);
  CHECK(std::u16string_view(d.name) == u"larp console GPU" && d.vendor == dx::kAmd && d.luid[0] == 1);
  const auto [gpu, standard] = gpu::console::title_memory(gpu::console::current());
  CHECK(d.dedicated_video_memory == gpu && d.shared_system_memory == standard);
  CHECK(at<Describe>(adapter, 8)(adapter, nullptr) == ob::kInvalidArg);
  // The mode list: count, too little room, the 4K 60 Hz mode.
  using Modes = ob::Hresult (*)(ob::This, u32, u32, u32*, dx::Mode*);
  u32 count = 0;
  CHECK(at<Modes>(output, 21)(output, 0, 0, &count, nullptr) == ob::kOk && count == 1);
  dx::Mode mode{};
  count = 0;
  CHECK(at<Modes>(output, 21)(output, 0, 0, &count, &mode) == ob::kMoreData);
  count = 4;
  CHECK(at<Modes>(output, 21)(output, 0, 0, &count, &mode) == ob::kOk && count == 1);
  CHECK(mode.width == 3840 && mode.height == 2160 && mode.refresh[0] == 60 && mode.refresh[1] == 1 &&
        mode.scanlines == 1);
  CHECK(at<Modes>(output, 21)(output, 0, 0, nullptr, &mode) == ob::kInvalidArg);
  // The native output selected at startup (larp_core::NATIVE_OUTPUT) is the
  // mode's size from then on; it is set once. (Last in this test: it stays set.)
  CHECK(!dx::native_output());
  CHECK(dx::set_native_output(3440, 1440) && !dx::set_native_output(5120, 1440));
  const auto native = dx::native_output();
  CHECK(native && native->first == 3440 && native->second == 1440);
  count = 1;
  CHECK(at<Modes>(output, 21)(output, 0, 0, &count, &mode) == ob::kOk && count == 1);
  CHECK(mode.width == 3440 && mode.height == 1440 && mode.refresh[0] == 60 && mode.refresh[1] == 1);
}

TEST(gpu_dxgi_device_answers_for_the_d3d12_device) {
  static ob::Object d3d(dx::device()->table());
  ob::ObjectHooks hooks;
  hooks.device = [] { return static_cast<ob::This>(&d3d); };
  hooks.is_device = [](const ob::Iid* iid) { return iid != nullptr && (*iid)[0] == 0xdd; };
  ob::set_object_hooks(hooks);
  ob::Iid d3d_iid{};
  d3d_iid[0] = 0xdd;
  ob::This out = nullptr;
  const ob::This dev = dx::device();
  CHECK(at<Query>(dev, 0)(dev, &d3d_iid, &out) == ob::kOk && out == &d3d);
  ob::set_object_hooks({});
}
