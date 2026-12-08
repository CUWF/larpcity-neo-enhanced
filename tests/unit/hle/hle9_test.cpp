// xg (the texture computer against formats/texture.h), apu (the command and
// result queue around a decoder given by the test) and the layer's settings
// (the file and the environment into a settings block).
#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.h"
#include "larp/formats/texture.h"
#include "larp/game/settings.h"
#include "larp/hle/modules/apu.h"
#include "larp/hle/modules/xg.h"
#include "larp/hle/registry.h"
#include "larp/hle/settings.h"

using namespace larp;
namespace xg = larp::hle::xg;
namespace apu = larp::hle::apu;
namespace settings = larp::hle::settings;

namespace {

constexpr u32 kRgba8 = 28;  // 4 bytes a texel
constexpr u32 kBc1 = 71;    // 8 bytes a 4x4 block

xg::ResourceDesc desc_2d(u64 width, u32 height, u16 array, u16 mips, u32 format, u32 layout, u32 flags = 0) {
  xg::ResourceDesc d{};
  d.dimension = xg::kTexture2d;
  d.width = width;
  d.height = height;
  d.depth_or_array = array;
  d.mips = mips;
  d.format = format;
  d.samples = 1;
  d.layout = layout;
  d.flags = flags;
  return d;
}

tex::Texture texture_2d(u32 width, u32 height, u32 array, u32 mips, u32 format, tex::Swizzle swizzle) {
  return *tex::Texture::make(tex::TextureDesc{tex::Dimension::Tex2d, width, height, array, mips, format, 1, swizzle});
}

struct Held {
  xg::Computer* c = nullptr;
  ~Held() {
    if (c != nullptr) xg::method<xg::AddRefFn>(c, 1)(c);
  }
};

}  // namespace

TEST(xg_registered_and_suggests) {
  CHECK(hle::lookup("xg_xs.dll", "XGCreateTextureComputer").has_value());
  CHECK(hle::lookup("XG_XS.dll", "XGSuggestSwizzleMode").has_value());
  u32 layout = 0;
  xg::ResourceDesc d = desc_2d(256, 256, 1, 0, kRgba8, 0);
  CHECK(xg::XGSuggestSwizzleMode(&d, 0, &layout) == 0 && layout == (0x100 | tex::Swizzle::k4kbS.value));
  d.flags = xg::kAllowRenderTarget;
  CHECK(xg::XGSuggestSwizzleMode(&d, 0, &layout) == 0 && layout == (0x100 | tex::Swizzle::k64kbRX.value));
  d.flags = xg::kAllowDepthStencil | xg::kAllowRenderTarget;
  CHECK(xg::XGSuggestSwizzleMode(&d, 0, &layout) == 0 && layout == (0x100 | tex::Swizzle::k64kbZX.value));
  d.dimension = xg::kTexture1d;
  CHECK(xg::XGSuggestSwizzleMode(&d, 0, &layout) == 0 && layout == 0x100);
  CHECK(xg::XGSuggestSwizzleMode(nullptr, 0, &layout) != 0);
  CHECK(xg::XGSuggestSwizzleMode(&d, 0, nullptr) != 0);
  // No layout: a dimension that is none, a layout word that is no mode.
  xg::Computer* c = nullptr;
  xg::ResourceDesc bad = desc_2d(64, 64, 1, 1, kRgba8, 0);
  bad.dimension = 1;
  CHECK(xg::XGCreateTextureComputer(&bad, &c) != 0);
  bad = desc_2d(64, 64, 1, 1, kRgba8, 0x205);
  CHECK(xg::XGCreateTextureComputer(&bad, &c) != 0);
  CHECK(xg::XGCreateTextureComputer(nullptr, &c) != 0);
}

TEST(xg_layout_matches_formats) {
  struct Case {
    u32 width, height, array, mips, format;
    tex::Swizzle swizzle;
  };
  const Case cases[] = {
      {256, 256, 1, 0, kRgba8, tex::Swizzle::k4kbS},  {512, 256, 3, 0, kBc1, tex::Swizzle::k64kbS},
      {128, 4, 1, 1, kRgba8, tex::Swizzle::k4kbS},    {1024, 1024, 1, 0, kBc1, tex::Swizzle::k64kbD},
      {100, 60, 2, 4, kRgba8, tex::Swizzle::kLinear},
  };
  for (const Case& k : cases) {
    const tex::Texture want = texture_2d(k.width, k.height, k.array, k.mips, k.format, k.swizzle);
    const u32 layout_word = k.swizzle == tex::Swizzle::kLinear ? xg::kRowMajor : 0x100 | k.swizzle.value;
    const xg::ResourceDesc d =
        desc_2d(k.width, k.height, static_cast<u16>(k.array), static_cast<u16>(k.mips), k.format, layout_word);
    Held held;
    REQUIRE(xg::XGCreateTextureComputer(&d, &held.c) == 0);
    std::vector<xg::LayoutOut> out(1);
    REQUIRE(xg::method<xg::LayoutFn>(held.c, 2)(held.c, out.data()) == 0);
    const xg::LayoutOut& o = out[0];
    const tex::Layout& l = want.planes[0].layout;
    CHECK(o.size == want.size && o.alignment == want.alignment);
    CHECK(o.planes == want.planes.size() && o.mips == l.mips.size() && o.dimension == xg::kTexture2d);
    const xg::PlaneOut& p = o.plane[0];
    CHECK(p.usage == 1 && p.size == l.size && p.slice_size == l.slice_size && p.offset == 0);
    CHECK(p.element_bytes == l.desc.element_bytes);
    CHECK(p.standard_mips == l.first_tail_mip && p.standard_mips + p.tail_mips == o.mips);
    for (usize i = 0; i < l.mips.size(); ++i) {
      const tex::Mip& m = l.mips[i];
      const xg::MipOut& mo = p.mips[i];
      CHECK(mo.elements[0] == m.width && mo.elements[1] == m.height);
      CHECK(mo.padded[0] == m.pitch && mo.padded[1] == m.rows && mo.padded[2] == k.array);
      CHECK(mo.pitch_bytes == m.pitch * l.desc.element_bytes && mo.pitch_texels == m.pitch * l.desc.block);
      CHECK(mo.texels[0] == (k.width >> i > 1 ? k.width >> i : 1));
      CHECK(mo.in_tail == (m.tail ? 1u : 0u));
      if (m.tail) {
        CHECK(mo.offset == m.tail->offset && mo.alignment == 256 && mo.swizzle == tex::Swizzle::k256bS.value + (k.swizzle.display() ? 1 : 0));
      } else {
        CHECK(mo.offset == m.offset && mo.alignment == l.alignment && mo.swizzle == k.swizzle.value);
        CHECK(mo.slice_size == u64{m.pitch} * m.rows * l.desc.element_bytes && mo.size == mo.slice_size);
      }
    }
    // Slot 0x30: an element's offset is the layout's.
    u32 bit = 7;
    const u32 x = l.mips[0].width - 1, y = l.mips[0].height / 2;
    const u64 at = xg::method<xg::ElementOffsetFn>(held.c, 6)(held.c, 0, 0, x, y, 0, 0, &bit);
    CHECK(bit == 0 && at == *l.offset(0, x, y, 0));
    CHECK(xg::method<xg::ElementOffsetFn>(held.c, 6)(held.c, 0, 0, u64{1} << 40, 0, 0, 0, nullptr) == 0);
    CHECK(xg::method<xg::ElementOffsetFn>(held.c, 6)(held.c, 9, 0, 0, 0, 0, 0, nullptr) == 0);
    // A slot the title does not call.
    CHECK(xg::method<xg::UnusedFn>(held.c, 3)(held.c) == static_cast<i32>(0x80004001u));
  }
}

TEST(xg_copies_match_formats) {
  const u32 width = 96, height = 40, array = 2, mips = 4;
  const tex::Texture want = texture_2d(width, height, array, mips, kRgba8, tex::Swizzle::k4kbS);
  const tex::Layout& l = want.planes[0].layout;
  const xg::ResourceDesc d = desc_2d(width, height, array, mips, kRgba8, 0x100 | tex::Swizzle::k4kbS.value);
  Held held;
  REQUIRE(xg::XGCreateTextureComputer(&d, &held.c) == 0);
  std::vector<u8> ours(want.size, 0xEE), theirs(want.size, 0xEE);
  for (u32 slice = 0; slice < array; ++slice) {
    for (u32 mip = 0; mip < mips; ++mip) {
      const tex::Mip& m = l.mips[mip];
      // Rows with padding between them.
      const u32 row = m.width * 4 + 12;
      std::vector<u8> linear(usize{row} * m.height);
      for (usize i = 0; i < linear.size(); ++i) linear[i] = static_cast<u8>(i * 7 + mip * 31 + slice * 101);
      const u32 subresource = slice * mips + mip;
      REQUIRE(xg::method<xg::CopyIntoFn>(held.c, 8)(held.c, ours.data(), 0, subresource, linear.data(), row, 0) == 0);
      const usize used = usize{row} * (m.height - 1) + usize{m.width} * 4;
      REQUIRE(l.tile(theirs, mip, slice, std::span<const u8>(linear.data(), used), row, 0).has_value());
      std::vector<u8> back(linear.size(), 0);
      REQUIRE(xg::method<xg::CopyFromFn>(held.c, 9)(held.c, back.data(), 0, subresource, 0, ours.data(), row, 0) == 0);
      bool same = true;
      for (u32 y = 0; y < m.height; ++y)
        same = same && std::memcmp(back.data() + usize{y} * row, linear.data() + usize{y} * row, usize{m.width} * 4) == 0;
      CHECK(same);
    }
  }
  CHECK(ours == theirs);
  // Outside the texture: a plane and a mip it does not have, null memory.
  u8 one[16] = {};
  CHECK(xg::method<xg::CopyIntoFn>(held.c, 8)(held.c, ours.data(), 3, 0, one, 4, 0) != 0);
  CHECK(xg::method<xg::CopyIntoFn>(held.c, 8)(held.c, nullptr, 0, 0, one, 4, 0) != 0);
  CHECK(xg::method<xg::CopyFromFn>(held.c, 9)(held.c, nullptr, 0, 0, 0, ours.data(), 4, 0) != 0);
  // Two references: the first release leaves the computer.
  CHECK(xg::method<xg::AddRefFn>(held.c, 0)(held.c) == 2);
  CHECK(xg::method<xg::AddRefFn>(held.c, 1)(held.c) == 1);
}

TEST(xg_tiling_of_64k_modes) {
  const u32 width = 2048, height = 1024, array = 3;
  const tex::Texture want = texture_2d(width, height, array, 0, kBc1, tex::Swizzle::k64kbS);
  const tex::Layout& l = want.planes[0].layout;
  const xg::ResourceDesc d = desc_2d(width, height, array, 0, kBc1, 0x100 | tex::Swizzle::k64kbS.value);
  Held held;
  REQUIRE(xg::XGCreateTextureComputer(&d, &held.c) == 0);
  const u32 standard = l.first_tail_mip;
  REQUIRE(standard > 0 && standard < l.mips.size());
  u32 tiles = 0;
  xg::PackedMips packed{};
  std::array<u32, 3> shape{};
  std::vector<xg::SubresourceTiling> tilings(64);
  u32 count = static_cast<u32>(tilings.size());
  REQUIRE(xg::method<xg::TilingFn>(held.c, 10)(held.c, &tiles, &packed, &shape, &count, 0, tilings.data()) == 0);
  CHECK(tiles == l.size / 65536);
  CHECK(packed.standard == standard && packed.packed == l.mips.size() - standard && packed.start == 0);
  CHECK(packed.tiles == l.mips[standard - 1].offset / 65536);
  CHECK(shape[0] == l.block[0] * 4 && shape[1] == l.block[1] * 4 && shape[2] == l.block[2]);
  // With a tail: two slices at most, all but the first zeroed.
  REQUIRE(count == standard * 2);
  for (u32 mip = 0; mip < standard; ++mip) {
    const tex::Mip& m = l.mips[mip];
    CHECK(tilings[mip].width == m.pitch / l.block[0] && tilings[mip].height == m.rows / l.block[1]);
    CHECK(tilings[mip].depth == 1 && tilings[mip].start == m.offset / 65536);
    CHECK(tilings[standard + mip].width == 0 && tilings[standard + mip].start == 0);
  }
  // From an index on, into less room.
  count = 1;
  REQUIRE(xg::method<xg::TilingFn>(held.c, 10)(held.c, nullptr, nullptr, nullptr, &count, 1, tilings.data()) == 0);
  CHECK(count == 1 && tilings[0].start == l.mips[1].offset / 65536);
  // Not a 64 KiB mode: fails, as on the console.
  const xg::ResourceDesc small = desc_2d(256, 256, 1, 0, kRgba8, 0x100 | tex::Swizzle::k4kbS.value);
  Held other;
  REQUIRE(xg::XGCreateTextureComputer(&small, &other.c) == 0);
  CHECK(xg::method<xg::TilingFn>(other.c, 10)(other.c, &tiles, nullptr, nullptr, nullptr, 0, nullptr) == xg::kFail);
}

// ---- apu

namespace {

// A decoder of the test's: a packet's first byte is the frames it gives (in
// tens), its second where the samples start counting; -1 for a first byte
// of 0xFF. Sample `i` of channel `c` is `base + i + c / 2`.
struct Fake {
  u32 channels;
  u32 resets = 0;
};
int g_fakes_alive = 0;
void* fake_create(u32 channels) {
  ++g_fakes_alive;
  return new Fake{channels};
}
void fake_destroy(void* d) {
  --g_fakes_alive;
  delete static_cast<Fake*>(d);
}
bool fake_reset(void* d) {
  ++static_cast<Fake*>(d)->resets;
  return true;
}
i32 fake_decode(void* d, const u8* packet, usize len, f32* pcm, usize max_frames) {
  const Fake& f = *static_cast<Fake*>(d);
  if (len < 2 || packet[0] == 0xFF) return -1;
  const usize frames = usize{packet[0]} * 10;
  if (frames > max_frames) return -1;
  for (usize i = 0; i < frames; ++i)
    for (u32 c = 0; c < f.channels; ++c) pcm[i * f.channels + c] = static_cast<f32>(packet[1] + i) + 0.5f * static_cast<f32>(c);
  return static_cast<i32>(frames);
}
constexpr apu::Decoder kFake{&fake_create, &fake_destroy, &fake_reset, &fake_decode};

apu::CommandId id_of(u32 kind, u32 stream, u32 sequence, u32 options = 0) {
  return apu::CommandId{kind, stream, sequence, options, 0x1122334455667788ull};
}

apu::Connection* connect(u32 streams, u32 per_stream, u32 options, apu::ConnectOutput* out) {
  const apu::ConnectInput in{apu::kDecodeOpus, streams, per_stream, 1 << 16, 0, options};
  apu::Connection* c = nullptr;
  return apu::XApuConnect(&in, out, &c) == 0 ? c : nullptr;
}

apu::ApuResult run(apu::Connection* c, const apu::CommandId* command) {
  apu::ApuResult r{};
  u32 total = 0;
  CHECK(apu::XApuEnqueueCommand(c, command, &total) == 0);
  CHECK(apu::XApuDequeueResult(c, &r) == 0);
  return r;
}

}  // namespace

TEST(apu_connect_and_queue) {
  CHECK(hle::lookup("xapu.dll", "XApuConnect").has_value());
  CHECK(hle::lookup("xapu.dll", "XApuGetResultCount").has_value());
  apu::ConnectOutput out{};
  apu::Connection* c = nullptr;
  apu::ConnectInput in{apu::kDecodeOpus, 4, 2, 4096, 0, 0};
  CHECK(apu::XApuConnect(nullptr, &out, &c) != 0);
  in.streams = 0;
  CHECK(apu::XApuConnect(&in, &out, &c) != 0);
  in.streams = 501;
  CHECK(apu::XApuConnect(&in, &out, &c) != 0);
  in.streams = 4;
  in.commands_per_stream = 17;
  CHECK(apu::XApuConnect(&in, &out, &c) != 0);
  in.commands_per_stream = 2;
  in.process = 2;
  CHECK(apu::XApuConnect(&in, &out, &c) == apu::kNotImpl);
  in.process = apu::kDecodeOpus;
  in.frames_per_output = 480;
  CHECK(apu::XApuConnect(&in, &out, &c) != 0);

  apu::set_decoder(kFake);
  c = connect(4, 2, apu::kResultEvent, &out);
  REQUIRE(c != nullptr);
  REQUIRE(out.memory != nullptr && out.result_event != nullptr);
  CHECK(reinterpret_cast<uptr>(out.memory) % 16 == 0 && static_cast<const u8*>(out.memory)[4095] == 0);
  apu::ApuResult r{};
  CHECK(apu::XApuDequeueResult(c, &r) == apu::kPendingResults);
  u32 total = 99;
  CHECK(apu::XApuGetResultCount(c, &total) == 0 && total == 0);
  // The order of results is the order of commands; a stream holds two.
  apu::CommandId a = id_of(apu::kNotify, 1, 10, apu::kSignal), b = id_of(apu::kNotify, 3, 11), over = id_of(apu::kNotify, 1, 12);
  CHECK(apu::XApuEnqueueCommand(c, &a, &total) == 0 && total == 1);
  CHECK(WaitForSingleObject(out.result_event, 0) == WAIT_OBJECT_0);
  CHECK(apu::XApuEnqueueCommand(c, &b, &total) == 0 && total == 2);
  CHECK(WaitForSingleObject(out.result_event, 0) == WAIT_TIMEOUT);
  CHECK(apu::XApuEnqueueCommand(c, &over, nullptr) == 0);
  CHECK(apu::XApuEnqueueCommand(c, &over, nullptr) == apu::kQueueFull);
  apu::CommandId wild = id_of(apu::kNotify, 4, 0), odd = id_of(77, 0, 0);
  CHECK(apu::XApuEnqueueCommand(c, &wild, nullptr) == apu::kInvalidStream);
  CHECK(apu::XApuEnqueueCommand(c, &odd, nullptr) == apu::kInvalidCommand);
  CHECK(apu::XApuGetResultCount(c, &total) == 3 && total == 0);
  REQUIRE(apu::XApuDequeueResult(c, &r) == 0);
  CHECK(r.id.sequence == 10 && r.id.stream == 1 && r.id.context == 0x1122334455667788ull && r.error == 0 && r.pitch == 1.0f);
  REQUIRE(apu::XApuDequeueResult(c, &r) == 0);
  CHECK(r.id.sequence == 11 && r.id.stream == 3);
  CHECK(apu::XApuEnqueueCommand(c, &over, nullptr) == 0);
  CHECK(apu::XApuGetResultCount(c, &total) == 2 && total == 2);
  CHECK(apu::XApuDisconnect(c) == 0);
  CHECK(apu::XApuDisconnect(nullptr) != 0);
  apu::set_decoder({});
}

TEST(apu_streams_decode) {
  apu::set_decoder(kFake);
  apu::ConnectOutput out{};
  apu::Connection* c = connect(2, 4, apu::kDeinterleavedOutput, &out);
  REQUIRE(c != nullptr);
  u8* const memory = static_cast<u8*>(out.memory);
  u8* const packet = memory;
  u8* const output = memory + 256 + 1;  // not aligned for floats
  // A packet for a stream not active.
  apu::Process p{};
  p.id = id_of(apu::kProcess, 0, 1);
  p.first_frame = 0;
  p.frame_count = 1000;
  p.input = packet;
  p.input_length = 2;
  p.output = output;
  p.output_length = 4096;
  packet[0] = 3;
  packet[1] = 100;
  CHECK(run(c, &p.id).error == apu::kInvalidStream);
  // Activation: 1 or 2 channels, once.
  apu::Activate act{};
  act.id = id_of(apu::kActivate, 0, 2);
  act.channels = 3;
  CHECK(run(c, &act.id).error != 0);
  act.channels = 2;
  CHECK(run(c, &act.id).error == 0);
  CHECK(run(c, &act.id).error == apu::kAlreadyActive);
  act.id.stream = 1;
  act.channels = 1;
  CHECK(run(c, &act.id).error == 0);
  CHECK(g_fakes_alive == 2);
  // Stereo, deinterleaved: 30 frames decoded, 20 kept from the 5th on.
  p.first_frame = 5;
  p.frame_count = 20;
  apu::ApuResult r = run(c, &p.id);
  CHECK(r.error == 0 && r.frames == 20 && r.output_length == 20 * 2 * 4);
  CHECK(r.output == output && r.input == packet && r.input_length == 2);
  f32 left[20], right[20];
  std::memcpy(left, output, sizeof left);
  std::memcpy(right, output + sizeof left, sizeof right);
  CHECK(left[0] == 105.0f && right[0] == 105.5f && left[19] == 124.0f && right[19] == 124.5f);
  // The output's room bounds the frames.
  p.first_frame = 0;
  p.frame_count = 1000;
  p.output_length = 8 * 7 + 3;
  r = run(c, &p.id);
  CHECK(r.error == 0 && r.frames == 7 && r.output_length == 56);
  // Mono: interleaved is the only order.
  p.id.stream = 1;
  p.output_length = 4096;
  r = run(c, &p.id);
  CHECK(r.error == 0 && r.frames == 30);
  std::memcpy(left, output, sizeof left);
  CHECK(left[0] == 100.0f && left[19] == 119.0f);
  // A packet that does not decode, one with nothing, and null buffers.
  packet[0] = 0xFF;
  CHECK(run(c, &p.id).error == apu::kBadPacket);
  packet[0] = 3;
  p.first_frame = 500;
  r = run(c, &p.id);
  CHECK(r.error == 0 && r.frames == 0 && r.output_length == 0);
  p.input = nullptr;
  CHECK(run(c, &p.id).error != 0);
  p.input = packet;
  // Reset keeps the stream, deactivation ends it.
  apu::CommandId reset = id_of(apu::kReset, 1, 9), off = id_of(apu::kDeactivate, 1, 10);
  CHECK(run(c, &reset).error == 0);
  CHECK(run(c, &off).error == 0);
  CHECK(g_fakes_alive == 1);
  CHECK(run(c, &p.id).error == apu::kInvalidStream);
  CHECK(apu::XApuDisconnect(c) == 0);
  CHECK(g_fakes_alive == 0);
  apu::set_decoder({});
}

TEST(apu_without_a_decoder) {
  apu::set_decoder({});
  CHECK(!apu::has_decoder());
  apu::ConnectOutput out{};
  apu::Connection* c = connect(1, 4, 0, &out);
  REQUIRE(c != nullptr);
  u8* const memory = static_cast<u8*>(out.memory);
  apu::Activate act{};
  act.id = id_of(apu::kActivate, 0, 1);
  act.channels = 2;
  CHECK(run(c, &act.id).error == 0);
  apu::Process p{};
  p.id = id_of(apu::kProcess, 0, 2);
  p.frame_count = 960;
  p.input = memory;
  p.input_length = 8;
  p.output = memory + 1024;
  p.output_length = 8192;
  const apu::ApuResult r = run(c, &p.id);
  CHECK(r.error == apu::kNotImpl && r.frames == 0 && r.output_length == 0);
  CHECK(apu::XApuDisconnect(c) == 0);
}

// ---- settings

namespace {

struct Asked {
  int reflex = -1;
  int texture_drop = -1;
  bool upscaler_has = true;
  double scale = -1.0;
};
Asked g_asked;
u32 g_output[2] = {0, 0};
int g_output_calls = 0;

void write_field(u8* block, usize at, u32 v) { std::memcpy(block + at, &v, 4); }
u32 read_field(const u8* block, usize at) {
  u32 v;
  std::memcpy(&v, block + at, 4);
  return v;
}

}  // namespace

TEST(settings_file_and_environment_into_a_block) {
  using game::settings::Kind;
  using game::settings::Setting;
  using Tag = game::settings::Target::Tag;
  // Whatever the test's environment has: none of the options' variables.
  const Setting* frame_rate = nullptr;
  const Setting* resolution = nullptr;
  const Setting* field = nullptr;  // a u32 field of the file, with no variable
  for (const Setting& s : game::settings::SETTINGS) {
    if (s.env) _putenv_s(std::string(*s.env).c_str(), "");
    if (s.key == "frame_rate") frame_rate = &s;
    if (s.target.tag == Tag::OutputSize) resolution = &s;
    if (field == nullptr && !s.env && s.target.tag == Tag::Field && s.target.kind == Kind::U32 && s.choices.size() > 1)
      field = &s;
  }
  REQUIRE(frame_rate != nullptr && resolution != nullptr && field != nullptr);
  REQUIRE(frame_rate->target.tag == Tag::Field);
  const game::settings::Choice& choice = field->choices.back();

  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("larp_settings_test_" + std::to_string(GetCurrentProcessId()));
  std::filesystem::create_directories(dir);
  const std::filesystem::path path = dir / "settings.ini";
  std::filesystem::remove(path);

  settings::detail::reset_for_test();
  settings::set_layer(settings::Layer{
      .reflex_set = [](u8 mode) { g_asked.reflex = mode; },
      .dlssfg_ask = nullptr,
      .dlss_ask_upscaler = [](bool has, u32) { g_asked.upscaler_has = has; },
      .dlss_ask_scale = [](double scale) { g_asked.scale = scale; },
      .sharpen_ask = nullptr,
      .dlssfg_ask_generator = nullptr,
      .cardmem_ask_texture_drop = [](u32 levels) { g_asked.texture_drop = static_cast<int>(levels); },
  });
  settings::on_output([](u32 w, u32 h) {
    g_output[0] = w;
    g_output[1] = h;
    ++g_output_calls;
  });

  // No file: written with its defaults; nothing of ours goes into a block.
  settings::load(path);
  CHECK(std::filesystem::exists(path));
  CHECK(!settings::output_size().has_value());
  CHECK(g_asked.reflex == 1 && g_asked.texture_drop == 0 && !g_asked.upscaler_has && g_asked.scale == 0.5);
  std::vector<u8> block(game::settings::BLOCK_SIZE, 0);
  write_field(block.data(), resolution->target.width_at, 3840);
  write_field(block.data(), resolution->target.height_at, 2160);
  write_field(block.data(), frame_rate->target.at, 30);
  write_field(block.data(), field->target.at, 0xABCD);
  block[0x638] = 1;
  const std::vector<u8> before = block;
  settings::applying(block.data());
  // At 4K the UI plane goes off; the rest is the title's.
  CHECK(block[0x638] == 0);
  block[0x638] = 1;
  CHECK(block == before);
  CHECK(g_output_calls == 1 && g_output[0] == 3840 && g_output[1] == 2160);

  // The file's values and the environment's.
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << "; a comment\n[picture]\n"
        << std::string(field->key) << " = " << std::string(choice.text) << "\n"
        << "reflex = boost\ntexture_detail = 2\nnot_a_key = 1\nstray line\n";
  }
  _putenv_s("LARP_FRAME_RATE", "48");
  _putenv_s("LARP_RESOLUTION", std::string(resolution->choices.front().text).c_str());
  settings::detail::reset_for_test();
  settings::load(path);
  const auto size = game::settings::size_of(resolution->choices.front().value);
  REQUIRE(settings::output_size().has_value());
  CHECK(settings::output_size()->first == size.v0 && settings::output_size()->second == size.v1);
  CHECK(g_asked.reflex == 2 && g_asked.texture_drop == 2);
  block = before;
  settings::applying(block.data());
  CHECK(read_field(block.data(), frame_rate->target.at) == 48);
  CHECK(read_field(block.data(), field->target.at) == static_cast<u32>(choice.value));
  CHECK(read_field(block.data(), resolution->target.width_at) == size.v0);
  CHECK(read_field(block.data(), resolution->target.height_at) == size.v1);
  if (size.v0 != 3840) {
    CHECK(block[0x638] == 1 && read_field(block.data(), 0x63C) == 3840 && read_field(block.data(), 0x640) == 2160);
  }
  // First call wins: the function was already called for the first load's run.
  CHECK(g_output_calls == 2 && g_output[0] == size.v0);
  // A later apply of a block the title made puts ours in again.
  block = before;
  settings::applying(block.data());
  CHECK(read_field(block.data(), frame_rate->target.at) == 48 && g_output_calls == 2);
  // Nothing waits for the manager: asking touches nothing (no manager read).
  settings::asking(0);

  _putenv_s("LARP_FRAME_RATE", "");
  _putenv_s("LARP_RESOLUTION", "");
  settings::set_layer({});
  settings::detail::reset_for_test();
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}
