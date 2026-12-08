// apu_smoke <corpus>: the C++ `xapu.dll` (hle/modules/apu.h) decoding through
// the Rust bridge's Opus functions (larp/ffi/gpu_rust_runtime.h), checked bit
// for bit against what the `opus-pure` crate gave the Rust side for the same
// packets.
//
// The corpus is written by the bridge crate's own test (with the wrappers
// checked against the crate there):
//   LARP_APU_CORPUS=<file> cargo test --release --offline -j 4 opus
// in ffi/larp-gpu-ffi. Per stream `channels, packets`; per packet
// `len, bytes, frames, floats` (u32 and f32, little-endian).
//
// Exit code 0 when every packet's frames are the same; each failure is printed.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "larp/ffi/gpu_rust_runtime.h"
#include "larp/hle/modules/apu.h"

namespace {

using namespace larp;
namespace apu = larp::hle::apu;

int g_failed = 0;
void check(bool ok, const char* what, usize stream, usize packet) {
  if (ok) return;
  std::printf("FAIL  stream %zu packet %zu: %s\n", stream, packet, what);
  ++g_failed;
}

void* create(u32 channels) { return larp_rs_opus_new(channels); }
i32 decode(void* decoder, const u8* packet, usize len, f32* pcm, usize max_frames) {
  return larp_rs_opus_decode(decoder, packet, len, pcm, max_frames);
}

struct Reader {
  const std::vector<u8>& bytes;
  usize at = 0;
  bool ok = true;
  u32 word() {
    u32 v = 0;
    if (at + 4 > bytes.size()) {
      ok = false;
      return 0;
    }
    std::memcpy(&v, bytes.data() + at, 4);
    at += 4;
    return v;
  }
  const u8* take(usize n) {
    if (at + n > bytes.size()) {
      ok = false;
      return nullptr;
    }
    const u8* p = bytes.data() + at;
    at += n;
    return p;
  }
};

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: apu_smoke <corpus>\n");
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  const std::vector<u8> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (bytes.empty()) {
    std::printf("FAIL  no corpus at %s\n", argv[1]);
    return 2;
  }
  apu::set_decoder(apu::Decoder{&create, &larp_rs_opus_free, &larp_rs_opus_reset, &decode});

  const apu::ConnectInput input{apu::kDecodeOpus, 8, 4, 1 << 20, 0, 0};
  apu::ConnectOutput output{};
  apu::Connection* connection = nullptr;
  if (apu::XApuConnect(&input, &output, &connection) != 0) {
    std::printf("FAIL  XApuConnect\n");
    return 1;
  }
  u8* const memory = static_cast<u8*>(output.memory);
  u8* const packet_at = memory;
  u8* const pcm_at = memory + (64 << 10);

  Reader r{bytes};
  usize streams = 0, packets = 0, frames_total = 0;
  for (u32 stream = 0; r.at < bytes.size() && r.ok; ++stream, ++streams) {
    const u32 channels = r.word();
    const u32 count = r.word();
    apu::Activate activate{};
    activate.id = apu::CommandId{apu::kActivate, stream, 0, 0, 0};
    activate.channels = channels;
    apu::ApuResult result{};
    check(apu::XApuEnqueueCommand(connection, &activate.id, nullptr) == 0, "activate not queued", stream, 0);
    check(apu::XApuDequeueResult(connection, &result) == 0 && result.error == 0, "activation failed", stream, 0);
    for (u32 n = 0; n < count && r.ok; ++n, ++packets) {
      const u32 len = r.word();
      const u8* const packet = r.take(len);
      const u32 frames = r.word();
      const u8* const want = r.take(usize{frames} * channels * 4);
      if (!r.ok) break;
      std::memcpy(packet_at, packet, len);
      apu::Process process{};
      process.id = apu::CommandId{apu::kProcess, stream, n + 1, 0, n};
      process.frame_count = static_cast<u32>(apu::kMaxFrames);
      process.input = packet_at;
      process.input_length = len;
      process.output = pcm_at;
      process.output_length = static_cast<u32>(apu::kMaxFrames * channels * 4);
      check(apu::XApuEnqueueCommand(connection, &process.id, nullptr) == 0, "packet not queued", stream, n);
      check(apu::XApuDequeueResult(connection, &result) == 0, "no result", stream, n);
      check(result.error == 0, "the packet's result is an error", stream, n);
      check(result.frames == frames, "another number of frames than the Rust's", stream, n);
      check(result.output_length == frames * channels * 4, "another output length", stream, n);
      check(result.frames == frames && std::memcmp(pcm_at, want, usize{frames} * channels * 4) == 0,
            "samples differ from the Rust's", stream, n);
      frames_total += frames;
    }
  }
  if (!r.ok) {
    std::printf("FAIL  the corpus ends inside a record\n");
    ++g_failed;
  }
  apu::XApuDisconnect(connection);
  std::printf("%s  %zu streams, %zu packets, %zu frames through XApu and the bridge, compared with the Rust's output\n",
              g_failed == 0 ? "ok  " : "FAIL", streams, packets, frames_total);
  return g_failed == 0 && packets != 0 ? 0 : 1;
}
