// Format tables on known values; stand-in targets by the host's answer.
#include "check.h"
#include "larp/gpu/formats.h"

using namespace larp;
namespace fm = larp::gpu::formats;
using Size = std::pair<u64, u64>;

TEST(gpu_formats_known_values_and_stand_ins) {
  CHECK(fm::element(28) == Size(4, 1));    // R8G8B8A8_UNORM
  CHECK(fm::element(71) == Size(8, 4));    // BC1
  CHECK(fm::element(98) == Size(16, 4));   // BC7
  CHECK(fm::element(119) == Size(3, 1));   // console 16-bit depth + stencil
  CHECK(!fm::element(66) && !fm::element(0));             // 1-bit, unknown
  CHECK(fm::pc_format(119) == 46 && fm::pc_format(28) == 28);
  CHECK(fm::family(29) == 27 && fm::family(87) == 90 && fm::family(200) == 200);
  fm::ResourceDesc d{};
  d.dimension = fm::kTexture2d;
  d.width = 1920;
  d.height = 1080;
  d.depth_or_array_size = 6;
  CHECK(fm::mip_count(d) == 11);  // full chain of 1920
  d.dimension = fm::kTexture3d;
  d.width = 4;
  d.height = 4;
  d.depth_or_array_size = 256;
  CHECK(fm::mip_count(d) == 9);   // depth counts for 3D
  d.mip_levels = 3;
  CHECK(fm::mip_count(d) == 3);
  // The host refuses 86 and 67 for targets (as NVIDIA does 86), allows 115.
  fm::set_refuses([](u32 f) { return f == 86 || f == 67; });
  CHECK(fm::target_format(86) == 28);
  CHECK(fm::target_format(115) == 115);
  CHECK(fm::target_format(67) == 10);
  CHECK(fm::target_format(28) == 28);
  fm::set_refuses(nullptr);
  CHECK(fm::target_format(86) == 28);  // asked once per process
}
