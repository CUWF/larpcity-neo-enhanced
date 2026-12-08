// The title hooks' parts that need no title (apps/larp hooks.cpp): the
// back-buffer budget, a resource map's physical chunks, the stream band, the
// alias table's instruction, the buffer and lock readers, and the installs'
// answers for a build with no table.
#include <array>
#include <cstring>

#include "../../../apps/larp/hooks.h"
#include "check.h"

using namespace larp;
namespace hooks = larp::app::title_hooks;

TEST(hooks_backbuffer_budget) {
  // The Rust's comment lists these.
  CHECK(hooks::backbuffer_budget_for(1920, 1080) == std::optional<u32>(0x5200000));
  CHECK(hooks::backbuffer_budget_for(2560, 1440) == std::optional<u32>(0x5E00000));
  CHECK(hooks::backbuffer_budget_for(1664, 936) == std::optional<u32>(0x4E00000));
  CHECK(hooks::backbuffer_budget_for(1280, 720) == std::optional<u32>(0x4800000));
  // 4K is the stock; no size is no patch.
  CHECK(!hooks::backbuffer_budget_for(3840, 2160));
  CHECK(!hooks::backbuffer_budget_for(0, 1080));
  CHECK(!hooks::backbuffer_budget_for(1920, 0));
  // Past 32 bits there is no budget to write.
  CHECK(!hooks::backbuffer_budget_for(40000, 40000));
}

TEST(hooks_physical_chunks) {
  // Two virtual chunks, then three physical ones: {source, destination, size}.
  alignas(8) u8 map[16 + 24 * 5] = {};
  map[0] = 2;
  map[1] = 3;
  const auto chunk = [&](usize i, u64 source, u64 destination, u64 size) {
    const u64 c[3] = {source, destination, size};
    std::memcpy(map + 16 + 24 * i, c, sizeof c);
  };
  chunk(0, 1, 0x1000, 0x10);
  chunk(1, 2, 0x2000, 0x20);
  chunk(2, 3, 0x7000'0000'0000, 0x800);
  chunk(3, 4, 0, 0x801);
  chunk(4, 5, 0x7000'0001'0000, 0x20000);
  const auto chunks = hooks::physical_chunks(map);
  REQUIRE(chunks.size() == 3);
  CHECK((chunks[0] == std::pair<uptr, usize>(0x7000'0000'0000, 0x800)));
  CHECK((chunks[1] == std::pair<uptr, usize>(0, 0x801)));
  CHECK((chunks[2] == std::pair<uptr, usize>(0x7000'0001'0000, 0x20000)));
  map[1] = 0;
  CHECK(hooks::physical_chunks(map).empty());
}

TEST(hooks_stream_band) {
  const float t[3] = {4.0F, 16.0F, 64.0F};
  // The first threshold past d2 * scale names the band, 3 the finest.
  CHECK(hooks::stream_band_of(1.0F, t, 3, 1.0F, 0) == 3);
  CHECK(hooks::stream_band_of(4.0F, t, 3, 1.0F, 0) == 2);  // not past it: the next
  CHECK(hooks::stream_band_of(10.0F, t, 3, 1.0F, 0) == 2);
  CHECK(hooks::stream_band_of(10.0F, t, 3, 2.0F, 0) == 1);
  CHECK(hooks::stream_band_of(100.0F, t, 3, 1.0F, 0) == 0);
  // With no thresholds nothing is read.
  CHECK(hooks::stream_band_of(100.0F, nullptr, 0, 1.0F, 0) == 3);
  // The texture detail's levels come off, down to 0.
  CHECK(hooks::stream_band_of(1.0F, t, 3, 1.0F, 1) == 2);
  CHECK(hooks::stream_band_of(1.0F, t, 3, 1.0F, 3) == 0);
  CHECK(hooks::stream_band_of(1.0F, t, 3, 1.0F, 9) == 0);
  CHECK(hooks::stream_band_of(10.0F, t, 3, 1.0F, 1) == 1);
  // More thresholds than bands.
  const float many[5] = {1, 2, 3, 4, 5};
  CHECK(hooks::stream_band_of(4.5F, many, 5, 1.0F, 0) == 0);
}

TEST(hooks_lea_to) {
  const std::array<u8, 3> head{0x48, 0x8D, 0x0D};
  const auto near = hooks::lea_to(0x1'4000'1000, head, 0x1'4000'2000);
  REQUIRE(near.has_value());
  // rel32 from the instruction's end (7 bytes on).
  const std::array<u8, 7> want{0x48, 0x8D, 0x0D, 0xF9, 0x0F, 0x00, 0x00};
  CHECK(*near == want);
  const auto back = hooks::lea_to(0x1'4000'1000, head, 0x1'4000'0000);
  REQUIRE(back.has_value());
  i32 disp = 0;
  std::memcpy(&disp, back->data() + 3, 4);
  CHECK(disp == -0x1007);
  CHECK(!hooks::lea_to(0x1'4000'1000, head, 0x3'4000'1000));
  CHECK(!hooks::lea_to(0x3'4000'1000, head, 0x1'4000'1000));
}

TEST(hooks_resource_and_lock) {
  // rage_gpu_buffer: count +8, stride +0xC (low 12 bits), bind +0xE,
  // mem_flags +0x10, memory +0x18.
  alignas(8) u8 buffer[0x40] = {};
  const u32 count = 100;
  const u16 stride = 0xF000 | 24;
  const u16 bind = 0x88;
  const u16 mem_flags = 0x985;
  const u64 memory = 0x1234'5678'9000;
  std::memcpy(buffer + 8, &count, 4);
  std::memcpy(buffer + 0xC, &stride, 2);
  std::memcpy(buffer + 0xE, &bind, 2);
  std::memcpy(buffer + 0x10, &mem_flags, 2);
  std::memcpy(buffer + 0x18, &memory, 8);
  const app::layer::Resource r = hooks::resource_at(buffer);
  CHECK(r.len == 2400);
  CHECK(r.bind == 0x88);
  CHECK(r.mem_flags == 0x985);
  CHECK(r.memory == memory);
  // rage_tex_lock: ptr +0, size +0x18, resource +0x30, mode +0x3C.
  alignas(8) u8 lock[0x40] = {};
  const u64 ptr = 0x7000'0000;
  const u32 size = 0x400;
  std::memcpy(lock, &ptr, 8);
  std::memcpy(lock + 0x18, &size, 4);
  lock[0x3C] = 4;
  app::layer::Lock l = hooks::lock_at(lock);
  CHECK(l.ptr == ptr);
  CHECK(l.size == 0x400);
  CHECK(l.mode == 4);
  CHECK(!l.resource);
  const u64 at = reinterpret_cast<u64>(&buffer[0]);
  std::memcpy(lock + 0x30, &at, 8);
  l = hooks::lock_at(lock);
  REQUIRE(l.resource.has_value());
  CHECK(l.resource->len == 2400);
}

TEST(hooks_unknown_build) {
  // No table for a build: the three that the layer cannot run without say
  // so and write nothing; the others only warn.
  const std::string_view none = "0000000000000000000000000000000000000000000000000000000000000000";
  const auto pager = hooks::stream_pager(none, 0, std::nullopt);
  REQUIRE(pager.has_value());
  CHECK(pager->find("stream pager") != std::string::npos);
  const auto pieces = hooks::pieces::install(none, 0);
  REQUIRE(pieces.has_value());
  CHECK(pieces->find("pieces") != std::string::npos);
  const auto copies = hooks::copyback::install(none, 0);
  REQUIRE(copies.has_value());
  CHECK(copies->find("copies back") != std::string::npos);
  hooks::constant_uploads(none, 0);
  hooks::capacities(none, 0);
  hooks::streamed_final(none, 0);
  hooks::render_phases_create(none, 0);
  hooks::reflex(none, 0);
  hooks::global_tables(none, 0);
  hooks::descriptor_tables(none, 0);
  hooks::wcheap_final(none, 0);
  hooks::view_pool_free(none, 0);
  hooks::stream_band_choice(none, 0);
  hooks::settings(none, 0);
  hooks::rain_height_range(none, 0);
  hooks::video_planes(none, 0);
  CHECK(!hooks::camera_source(none, 0));
  CHECK(!hooks::bvh_memory(none, 0));
}
