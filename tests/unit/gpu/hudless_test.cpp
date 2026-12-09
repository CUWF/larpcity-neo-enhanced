// The colour without the interface (hudless.rs): the switch, the composite's
// shaders, and what a present finds when no copy was submitted for it.
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "check.h"
#include "larp/gpu/hudless.h"

using namespace larp;
namespace hl = larp::gpu::hudless;
namespace pl = larp::gpu::pipeline;

namespace {

u32 g_each = 0;

void add_stage(pl::HostPipeline& p, std::string_view stage, const char* hash) {
  pl::Stage s;
  s.shader = std::make_shared<pl::Shader>(stage, std::string(hash), std::vector<u8>{});
  p.stages.push_back(std::move(s));
}

}  // namespace

TEST(gpu_hudless_switch_values) {
  CHECK(!hl::detail::switched_off(std::nullopt));
  for (const char* off : {"0", "off", "false", "no", " 0 ", "off\n"}) CHECK(hl::detail::switched_off(off));
  for (const char* on : {"", "1", "on", "OFF", "No", "00"}) CHECK(!hl::detail::switched_off(on));
}

TEST(gpu_hudless_composite_is_both_shaders) {
  pl::HostPipeline both;
  add_stage(both, "vertex", "0602c2384acbb3b2");
  add_stage(both, "pixel", "a78d088fa55aa495");
  CHECK(hl::detail::is_composite(both));
  pl::HostPipeline swapped;
  add_stage(swapped, "vertex", "a78d088fa55aa495");
  add_stage(swapped, "pixel", "0602c2384acbb3b2");
  CHECK(hl::detail::is_composite(swapped));
  pl::HostPipeline one;
  add_stage(one, "vertex", "0602c2384acbb3b2");
  add_stage(one, "pixel", "0000000000000000");
  CHECK(!hl::detail::is_composite(one));
  const pl::HostPipeline none;
  CHECK(!hl::detail::is_composite(none));
}

TEST(gpu_hudless_present_with_no_copy) {
  hl::detail::reset();
  hl::HudlessHooks hooks;
  hooks.dlssfg_generated_each = [] { return g_each; };
  hl::set_hudless_hooks(hooks);
  // No frame generation: nothing wanted, nothing missed.
  g_each = 0;
  CHECK(!hl::wanted());
  auto* const shown = reinterpret_cast<ID3D12Resource*>(usize{0x1000});
  CHECK(hl::presented(shown) == nullptr);
  CHECK(hl::detail::counts()[2] == 0);
  // With it, a present with no copy is counted as missing one.
  g_each = 1;
  CHECK(hl::wanted());
  CHECK(hl::presented(shown) == nullptr);
  CHECK(hl::detail::counts()[2] == 1);
  CHECK(hl::detail::counts()[1] == 0);
  // A copy id no list recorded is nothing.
  hl::submitted(0);
  hl::submitted(77);
  CHECK(hl::presented(shown) == nullptr);
  hl::set_hudless_hooks({});
  hl::detail::reset();
}
