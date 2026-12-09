// The console's audio decoder (`xapu.dll`): Opus packets in, float PCM out,
// and its sample-rate converter (Opus decoded then converted, or float PCM
// converted), driven by a pitch that ramps toward a target (port of larp-hle
// modules/apu.rs, synced to the released source 06c7b857).
//
// A title connects once for one kind of processing, gets a block of memory
// for its packets and output, and then queues per-stream commands (activate,
// process, reset, deactivate) and dequeues one result per command. Each
// command is decoded when it is queued, so its result is ready at once; the
// order of results is the order of commands.
//
// The Opus decoder itself is not in this library: the Rust runtime decodes
// with the `opus-pure` crate, and this build reaches the same crate through
// the Rust bridge (larp/ffi/rust_gpu.h installs it with `set_decoder`).
// Without one (a build with LARP_RUST_GPU=OFF, the unit tests) a stream
// activates and every packet's result carries E_NOTIMPL; converting float
// PCM needs none.
//
// Not ported: the `diagnostics` feature's LARP_VOICE_LOG lines (`opus_log`).
#pragma once

#include <deque>
#include <vector>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"
#include "larp/hle/registry.h"

namespace larp::hle::apu {

using xgameruntime::Hresult;

inline constexpr Hresult kNotImpl = static_cast<Hresult>(0x80004001u);      // E_NOTIMPL
inline constexpr Hresult kOutOfMemory = static_cast<Hresult>(0x8007000Eu);  // E_OUTOFMEMORY
inline constexpr Hresult kQueueFull = static_cast<Hresult>(0x8AC81000u);
// No result yet, which titles poll for.
inline constexpr Hresult kPendingResults = static_cast<Hresult>(0x8AC81001u);
inline constexpr Hresult kInvalidCommand = static_cast<Hresult>(0x8AC81002u);
inline constexpr Hresult kInvalidStream = static_cast<Hresult>(0x8AC81003u);
inline constexpr Hresult kAlreadyActive = static_cast<Hresult>(0x8AC81005u);
inline constexpr Hresult kBadPacket = static_cast<Hresult>(0x8AC81008u);

// Processing kinds (`XApuProcessType`).
inline constexpr u32 kDecodeOpus = 1;
inline constexpr u32 kDecodeConvertOpus = 2;
inline constexpr u32 kConvertPcm = 3;

// Command kinds.
inline constexpr u32 kActivate = 1;
inline constexpr u32 kDeactivate = 2;
inline constexpr u32 kProcess = 3;
inline constexpr u32 kNotify = 4;
inline constexpr u32 kReset = 5;

// Command options: signal the connection's event when the result is ready;
// give out converted frames without waiting for a whole output; (with a
// reset) reset the decoder only.
inline constexpr u32 kSignal = 1;
inline constexpr u32 kFlush = 2;
inline constexpr u32 kResetDecoder = 4;
// Connect options.
inline constexpr u32 kDeinterleavedInput = 2;
inline constexpr u32 kDeinterleavedOutput = 4;
inline constexpr u32 kResultEvent = 8;

// The longest Opus packet duration at 48 kHz (120 ms).
inline constexpr usize kMaxFrames = 5760;

// A result's state (`XApuStateOptions`).
inline constexpr u32 kOutputReady = 1;
inline constexpr u32 kNeedMoreInput = 2;
inline constexpr u32 kMoreOutputAvailable = 4;

// The pitches the converter takes (1/8 to 8/1).
inline constexpr f32 kPitchMin = 0.125f;
inline constexpr f32 kPitchMax = 8.0f;

struct ConnectInput {
  u32 process;
  u32 streams;
  u32 commands_per_stream;
  u32 memory;
  u32 frames_per_output;
  u32 options;
};

struct ConnectOutput {
  void* memory;
  void* result_event;
};

#pragma pack(push, 1)
// What every command starts with, and what its result echoes.
struct CommandId {
  u32 kind;
  u32 stream;
  u32 sequence;
  u32 options;
  u64 context;
};

struct Activate {
  CommandId id;
  u32 channels;
  u32 init_length;
  const void* init;
  f32 start_pitch;
  u32 processing_length;
  void* processing;
};

struct Process {
  CommandId id;
  f32 pitch_ramp;
  f32 target_pitch;
  u32 first_frame;
  u32 frame_count;
  u32 input_length;
  const u8* input;
  u32 output_length;
  u8* output;
};

struct ApuResult {
  CommandId id;
  u32 state;
  u64 state_data;
  u64 usec;
  Hresult error;
  u32 frames;
  u32 output_length;
  u8* output;
  f32 pitch;
  u32 input_length;
  const u8* input;
};
#pragma pack(pop)
static_assert(sizeof(CommandId) == 24);
static_assert(sizeof(Activate) == 56);
static_assert(sizeof(Process) == 64);
static_assert(sizeof(ApuResult) == 80);

// An Opus decoder at 48 kHz, as the bridge gives it (the `opus-pure`
// crate's `OpusDecoder`).
struct Decoder {
  // A decoder for 1 or 2 channels; null if it cannot be made.
  void* (*create)(u32 channels) = nullptr;
  void (*destroy)(void* decoder) = nullptr;
  // As a new decoder; false if that failed.
  bool (*reset)(void* decoder) = nullptr;
  // One packet into `pcm` (interleaved, room for `max_frames` frames of the
  // decoder's channels): the frames decoded, or below zero if the packet
  // did not decode.
  i32 (*decode)(void* decoder, const u8* packet, usize len, f32* pcm, usize max_frames) = nullptr;
};

// The decoder streams activated from now on use; before the title runs.
void set_decoder(const Decoder& decoder) noexcept;
// Whether a decoder is installed.
[[nodiscard]] bool has_decoder() noexcept;

namespace detail {

// A stream's sample-rate converter: `pitch` input frames per output frame,
// read between neighbouring input frames (linear), the pitch moving toward
// each command's target by its ramp rate per output frame.
struct Converter {
  usize channels = 1;
  f32 start_pitch = 1.0f;
  f32 pitch = 1.0f;
  // Input frames not used up yet (interleaved, starting at `input_head`),
  // and where in them the next output frame is read.
  std::vector<f32> input;
  usize input_head = 0;
  f64 pos = 0.0;
  // Converted frames not given out yet (interleaved).
  std::deque<f32> output;

  Converter(usize channels, f32 start_pitch);
  void reset();
  [[nodiscard]] usize input_frames() const noexcept { return (input.size() - input_head) / channels; }
  // Converts as far as the input reaches (an output frame needs the input
  // frame after its position); the input frames used up.
  // shortcut: linear interpolation, not the hardware's filter.
  usize run(f32 target, f32 ramp);
  // Gives back the used-up start of `input` without moving it on every
  // command: at once when nothing is left, else once half is used up.
  void compact_input();
};

}  // namespace detail

struct Connection;

Hresult XApuConnect(const ConnectInput* input, ConnectOutput* output, Connection** handle);
Hresult XApuDisconnect(Connection* handle);
Hresult XApuEnqueueCommand(Connection* handle, const CommandId* command, u32* total);
Hresult XApuDequeueResult(Connection* handle, ApuResult* out);
u32 XApuGetResultCount(Connection* handle, u32* total);

[[nodiscard]] HleModule module();

}  // namespace larp::hle::apu
