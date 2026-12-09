// The console's audio decoder and sample-rate converter, `xapu.dll` (port of
// larp-hle modules/apu.rs at the released source 06c7b857).
#include "larp/hle/modules/apu.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <malloc.h>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "larp/core/log.h"
#include "larp/hle/modules/xasync.h"

namespace larp::hle::apu {

namespace {

using xasync::kInvalidArg;
using xgameruntime::kOk;

// Set before the title runs, read by its threads.
Decoder g_decoder{};
std::atomic<bool> g_has_decoder{false};

// One stream of a connection: active from its activate command to its
// deactivate, with its Opus decoder (decoding kinds; the bridge's, null
// where none is installed) and its converter (converting kinds).
struct Stream {
  bool active = false;
  u32 channels = 0;
  // Whether the stream's kind decodes Opus.
  bool decodes = false;
  void* decoder = nullptr;
  // The table the decoder came from.
  Decoder table{};
  std::optional<detail::Converter> converter;

  // `Stream::new`: false if a stream of these channels is not taken.
  bool open(u32 process, u32 channel_count, f32 start_pitch) {
    if (channel_count < 1 || channel_count > 2) return false;
    if (process != kConvertPcm) {
      const Decoder t = has_decoder() ? g_decoder : Decoder{};
      void* const d = t.create != nullptr ? t.create(channel_count) : nullptr;
      if (t.create != nullptr && d == nullptr) return false;
      decodes = true;
      decoder = d;
      table = t;
    }
    if (process != kDecodeOpus) converter.emplace(channel_count, start_pitch);
    active = true;
    channels = channel_count;
    return true;
  }

  void close() noexcept {
    if (decoder != nullptr && table.destroy != nullptr) table.destroy(decoder);
    decoder = nullptr;
    decodes = false;
    converter.reset();
    active = false;
    channels = 0;
  }

  // Back to as activated: the decoder and the converter, or with
  // `XApuCommandOptions::Decoder` the decoder only.
  void reset(bool decoder_only) {
    if (decoder != nullptr && table.reset != nullptr) (void)table.reset(decoder);
    if (converter.has_value() && !decoder_only) converter->reset();
  }
};

struct State {
  std::vector<Stream> streams;
  // Results not yet dequeued, per stream.
  std::vector<u32> queued;
  std::deque<ApuResult> results;
  u32 commands = 0;
  u32 dequeued = 0;
  // The Opus decoding buffer, kept across the connection's commands.
  std::vector<f32> pcm_scratch;
};

void warn_no_decoder() {
  LARP_LOG_ONCE(Warn, "larp_hle::modules::apu",
                "Opus stream: no decoder in this build (it comes with the Rust bridge, LARP_RUST_GPU); packets fail");
}

// The first commands of each outcome are logged: the first packet decoded,
// and the first 16 refused with what they were.
void report(const CommandId& id, u32 process, const ApuResult& result) {
  static std::atomic<bool> decoded{false};
  static std::atomic<u32> refused{0};
  const u32 kind = id.kind;
  const u32 stream = id.stream;
  const Hresult error = result.error;
  const u32 frames = result.frames;
  const u32 bytes = result.input_length;
  const u8* const input = result.input;
  if (error == kOk) {
    if (kind == kProcess && frames > 0 && !decoded.exchange(true, std::memory_order_relaxed)) {
      LARP_LOG(Info, "larp_hle::modules::apu", "audio decoder: first packet decoded", LARP_KV(process),
               LARP_KV(frames), LARP_KV(bytes));
    }
    return;
  }
  if (refused.fetch_add(1, std::memory_order_relaxed) >= 16) return;
  // The title's input in its connection memory, as decoded above; `[4f, 01]`
  // as the Rust's `{:02x?}`.
  std::string head = "[";
  if (input != nullptr && bytes != 0) {
    for (usize i = 0; i < std::min<usize>(bytes, 8); ++i) head += std::format("{}{:02x}", i == 0 ? "" : ", ", input[i]);
  }
  head += "]";
  log_text(Level::Warn, "larp_hle::modules::apu",
           std::format("audio decoder: command refused (the first 16 are logged) kind={} stream={} process={} "
                       "error={:#x} bytes={} head={}",
                       kind, stream, process, static_cast<u32>(error), bytes, head));
}

}  // namespace

struct Connection {
  u8* memory = nullptr;
  HANDLE event = nullptr;
  u32 options = 0;
  u32 per_stream = 0;
  // `XApuProcessType`, and the frames of each converted output.
  u32 process = 0;
  usize chunk = 0;
  std::mutex mu;
  State state;
};

namespace detail {

namespace {
f32 clamp_pitch(f32 v) noexcept { return v < kPitchMin ? kPitchMin : (v > kPitchMax ? kPitchMax : v); }
}  // namespace

Converter::Converter(usize channel_count, f32 start)
    : channels(channel_count), start_pitch(std::isfinite(start) ? clamp_pitch(start) : 1.0f), pitch(start_pitch) {}

void Converter::reset() {
  pitch = start_pitch;
  input.clear();
  input_head = 0;
  pos = 0.0;
  output.clear();
}

usize Converter::run(f32 target_in, f32 ramp_in) {
  const f32* const active = input.data() + input_head;
  const usize frames = (input.size() - input_head) / channels;
  const f32 target = std::isfinite(target_in) ? clamp_pitch(target_in) : pitch;
  const f32 ramp = std::fabs(ramp_in);
  while (static_cast<usize>(pos) + 1 < frames) {
    const usize i = static_cast<usize>(pos);
    const f32 t = static_cast<f32>(pos - static_cast<f64>(i));
    for (usize c = 0; c < channels; ++c) {
      const f32 a = active[i * channels + c];
      const f32 b = active[(i + 1) * channels + c];
      output.push_back(a + (b - a) * t);
    }
    pos += static_cast<f64>(pitch);
    // No ramp: straight to the target.
    if (ramp == 0.0f) {
      pitch = target;
    } else if (pitch < target) {
      pitch = std::min(pitch + ramp, target);
    } else {
      pitch = std::max(pitch - ramp, target);
    }
  }
  const usize used = std::min(static_cast<usize>(pos), frames);
  input_head += used * channels;
  pos -= static_cast<f64>(used);
  compact_input();
  return used;
}

void Converter::compact_input() {
  if (input_head == 0) return;
  const usize remaining = input.size() - input_head;
  if (remaining == 0) {
    input.clear();
    input_head = 0;
  } else if (input_head * 2 >= input.size()) {
    std::memmove(input.data(), input.data() + input_head, remaining * sizeof(f32));
    input.resize(remaining);
    input_head = 0;
  }
}

}  // namespace detail

namespace {

// Decodes one Opus packet into `pcm`, giving the frames asked for (from
// `first_frame` on, at most `max_frames`) as a start and a frame count;
// false on a bad packet.
bool decode_into_scratch(Stream& stream, const u8* packet, usize len, std::vector<f32>& pcm, u32 first_frame,
                         usize max_frames, const f32** kept, usize* kept_frames) {
  const usize channels = stream.channels;
  const usize needed = kMaxFrames * channels;
  if (pcm.size() < needed) pcm.resize(needed, 0.0f);
  const i32 got = stream.table.decode(stream.decoder, packet, len, pcm.data(), kMaxFrames);
  if (got < 0) return false;
  const usize decoded = static_cast<usize>(got);
  const usize first = std::min<usize>(first_frame, decoded);
  *kept = pcm.data() + first * channels;
  *kept_frames = std::min(decoded - first, max_frames);
  return true;
}

// Decodes one packet into the command's output buffer, keeping the frames
// from `first_frame` on, at most `frame_count` of them.
void process(Stream& stream, u32 options, const Process& command, std::vector<f32>& pcm, ApuResult& result) {
  const usize channels = stream.channels;
  const u8* const input = command.input;
  const u32 input_length = command.input_length;
  u8* const output = command.output;
  const u32 output_length = command.output_length;
  result.input = input;
  result.input_length = input_length;
  result.output = output;
  if (input == nullptr || output == nullptr || input_length == 0) {
    result.error = kInvalidArg;
    return;
  }
  if (stream.decoder == nullptr || stream.table.decode == nullptr) {
    warn_no_decoder();
    result.error = kNotImpl;
    return;
  }
  // The title's packet in its connection memory.
  const usize max_frames = std::min<usize>(command.frame_count, usize{output_length} / (4 * channels));
  const f32* kept = nullptr;
  usize frames = 0;
  if (!decode_into_scratch(stream, input, input_length, pcm, command.first_frame, max_frames, &kept, &frames)) {
    result.error = kBadPacket;
    return;
  }
  const usize bytes = frames * channels * 4;
  if (bytes > 0) {
    // `output` holds at least `bytes <= output_length` bytes; written as
    // bytes, it need not be aligned for floats.
    if ((options & kDeinterleavedOutput) != 0 && channels == 2) {
      for (usize i = 0; i < frames; ++i) {
        std::memcpy(output + i * 4, &kept[i * 2], 4);
        std::memcpy(output + (frames + i) * 4, &kept[i * 2 + 1], 4);
      }
    } else {
      std::memcpy(output, kept, bytes);
    }
  }
  result.frames = static_cast<u32>(frames);
  result.output_length = static_cast<u32>(bytes);
}

// One command of a converting kind: its frames (an Opus packet decoded, from
// `first_frame` on and at most `frame_count`, or the title's float PCM) go
// into the converter, and a whole output of converted frames comes out once
// there is one (all there is, with `Flush`).
void convert(Stream& stream, const Connection& connection, const Process& command, std::vector<f32>& pcm,
             ApuResult& result) {
  if (!stream.converter.has_value()) {
    result.error = kInvalidStream;
    return;
  }
  detail::Converter& converter = *stream.converter;
  const usize channels = converter.channels;
  const u8* const input = command.input;
  const u32 input_length = command.input_length;
  u8* const output = command.output;
  const u32 output_length = command.output_length;
  result.input = input;
  result.input_length = input_length;
  result.output = output;
  if (output == nullptr || (input_length > 0 && input == nullptr)) {
    result.error = kInvalidArg;
    return;
  }
  if (input_length > 0) {
    // `input` is in the title's connection memory.
    if (stream.decodes) {
      if (stream.decoder == nullptr || stream.table.decode == nullptr) {
        warn_no_decoder();
        result.error = kNotImpl;
        return;
      }
      const f32* kept = nullptr;
      usize frames = 0;
      if (!decode_into_scratch(stream, input, input_length, pcm, command.first_frame, command.frame_count, &kept,
                               &frames)) {
        result.error = kBadPacket;
        return;
      }
      converter.input.insert(converter.input.end(), kept, kept + frames * channels);
    } else {
      const usize floats = input_length / 4;
      const usize count = floats / channels;
      const auto at = [&](usize i) {
        f32 v;
        std::memcpy(&v, input + i * 4, 4);
        return v;
      };
      converter.input.reserve(converter.input.size() + count * channels);
      if ((connection.options & kDeinterleavedInput) != 0 && channels == 2) {
        for (usize i = 0; i < count; ++i) {
          converter.input.push_back(at(i));
          converter.input.push_back(at(count + i));
        }
      } else {
        for (usize i = 0; i < count * channels; ++i) converter.input.push_back(at(i));
      }
    }
  }
  const usize total_input_frames = converter.input_frames();
  const usize used = converter.run(command.target_pitch, command.pitch_ramp);
  const usize used_here = std::min(used, total_input_frames);

  const usize chunk = connection.chunk;
  const bool deinterleaved = (connection.options & kDeinterleavedOutput) != 0 && channels == 2;
  const usize ready = converter.output.size() / channels;
  const bool flush = (command.id.options & kFlush) != 0;
  usize give = ready >= chunk ? chunk : (flush ? ready : 0);
  // Room: a deinterleaved output has its second channel at `chunk`.
  const usize room = usize{output_length} / 4;
  give = std::min(give, deinterleaved ? std::min(room > chunk ? room - chunk : 0, chunk) : room / channels);
  // Inside the title's output buffer of `output_length` bytes (checked
  // against `room` above), written as bytes: it need not be aligned.
  const auto write = [&](usize at, f32 v) { std::memcpy(output + at * 4, &v, 4); };
  if (deinterleaved) {
    for (usize i = 0; i < give; ++i) {
      write(i, converter.output[2 * i]);
      write(chunk + i, converter.output[2 * i + 1]);
    }
    converter.output.erase(converter.output.begin(), converter.output.begin() + static_cast<std::ptrdiff_t>(give * 2));
  } else {
    for (usize i = 0; i < give * channels; ++i) write(i, converter.output[i]);
    converter.output.erase(converter.output.begin(),
                           converter.output.begin() + static_cast<std::ptrdiff_t>(give * channels));
  }
  const usize left = converter.output.size() / channels;
  result.frames = static_cast<u32>(give);
  result.output_length =
      give == 0 ? 0 : (deinterleaved ? static_cast<u32>((chunk + give) * 4) : static_cast<u32>(give * channels * 4));
  result.pitch = converter.pitch;
  result.state = (give > 0 ? kOutputReady : 0) | (left >= chunk ? kMoreOutputAvailable : kNeedMoreInput);
  // As u16s: converted frames kept, input frames converted by this command,
  // an internal value, input frames kept unconverted.
  const u64 kept_input = converter.input_frames();
  result.state_data = std::min<u64>(left, 0xffff) | (std::min<u64>(used_here, 0xffff) << 16) |
                      (std::min<u64>(kept_input, 0xffff) << 48);
}

constexpr std::string_view kDlls[] = {"xapu.dll"};

}  // namespace

void set_decoder(const Decoder& decoder) noexcept {
  g_decoder = decoder;
  g_has_decoder.store(decoder.create != nullptr && decoder.decode != nullptr, std::memory_order_release);
}

bool has_decoder() noexcept { return g_has_decoder.load(std::memory_order_acquire); }

Hresult XApuConnect(const ConnectInput* input, ConnectOutput* output, Connection** handle) {
  if (input == nullptr || output == nullptr || handle == nullptr) return kInvalidArg;
  if (input->streams < 1 || input->streams > 500 || input->commands_per_stream < 1 ||
      input->commands_per_stream > 16 || input->memory == 0) {
    return kInvalidArg;
  }
  // Converted outputs come in one of these sizes; decoding alone has none.
  const u32 chunk = input->frames_per_output;
  switch (input->process) {
    case kDecodeOpus:
      if (chunk != 0) return kInvalidArg;
      break;
    case kDecodeConvertOpus:
    case kConvertPcm:
      if (chunk != 256 && chunk != 480 && chunk != 512 && chunk != 960 && chunk != 1024) return kInvalidArg;
      break;
    default:
      LARP_LOG(Warn, "larp_hle::modules::apu", "audio decoder: unknown processing kind",
               log_arg("process", input->process));
      return kNotImpl;
  }
  u8* const memory = static_cast<u8*>(_aligned_malloc(input->memory, 16));
  if (memory == nullptr) return kOutOfMemory;
  std::memset(memory, 0, input->memory);
  // A plain auto-reset event, no name.
  HANDLE event = nullptr;
  if ((input->options & kResultEvent) != 0) {
    event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (event == nullptr) {
      _aligned_free(memory);
      return kOutOfMemory;
    }
  }
  const usize streams = input->streams;
  LARP_LOG(Info, "larp_hle::modules::apu", "audio decoder connected", LARP_KV(streams),
           log_arg("memory", input->memory), log_arg("options", input->options),
           log_arg("decoder", has_decoder()));
  Connection* const connection = new Connection;
  connection->memory = memory;
  connection->event = event;
  connection->options = input->options;
  connection->per_stream = input->commands_per_stream;
  connection->process = input->process;
  connection->chunk = chunk;
  connection->state.streams.resize(streams);
  connection->state.queued.assign(streams, 0);
  output->memory = memory;
  output->result_event = event;
  *handle = connection;
  return kOk;
}

Hresult XApuDisconnect(Connection* handle) {
  if (handle == nullptr) return kInvalidArg;
  // Made by XApuConnect; disconnected once.
  if (handle->event != nullptr) CloseHandle(handle->event);
  for (Stream& s : handle->state.streams) s.close();
  _aligned_free(handle->memory);
  delete handle;
  return kOk;
}

Hresult XApuEnqueueCommand(Connection* handle, const CommandId* command, u32* total) {
  if (handle == nullptr || command == nullptr) return kInvalidArg;
  // A connection from XApuConnect; every command starts with an id.
  CommandId id;
  std::memcpy(&id, command, sizeof(id));
  std::lock_guard lock(handle->mu);
  State& state = handle->state;
  const usize stream = id.stream;
  if (stream >= state.streams.size()) return kInvalidStream;
  if (state.queued[stream] >= handle->per_stream) return kQueueFull;
  ApuResult result{};
  result.id = id;
  result.error = kOk;
  result.pitch = 1.0f;
  Stream& s = state.streams[stream];
  switch (id.kind) {
    case kActivate: {
      // An activate command is this struct.
      Activate activate;
      std::memcpy(&activate, command, sizeof(activate));
      const u32 channels = activate.channels;
      const f32 start_pitch = activate.start_pitch;
      const u32 process_kind = handle->process;
      LARP_LOG(Debug, "larp_hle::modules::apu", "audio stream activated", LARP_KV(stream), LARP_KV(channels),
               log_arg("process", process_kind));
      if (s.active) {
        result.error = kAlreadyActive;
      } else if (!s.open(process_kind, channels, start_pitch)) {
        LARP_LOG(Warn, "larp_hle::modules::apu", "audio decoder: a stream of these channels is not taken",
                 LARP_KV(stream), LARP_KV(channels), log_arg("process", process_kind));
        result.error = kInvalidArg;
      }
      break;
    }
    case kDeactivate: s.close(); break;
    case kReset:
      if (s.active) s.reset((id.options & kResetDecoder) != 0);
      break;
    case kNotify: break;
    case kProcess: {
      // A process command is this struct.
      Process process_command;
      std::memcpy(&process_command, command, sizeof(process_command));
      if (!s.active) {
        result.error = kInvalidStream;
      } else if (!s.converter.has_value()) {
        process(s, handle->options, process_command, state.pcm_scratch, result);
      } else {
        convert(s, *handle, process_command, state.pcm_scratch, result);
      }
      break;
    }
    default: return kInvalidCommand;
  }
  report(id, handle->process, result);
  state.queued[stream] += 1;
  state.commands += 1;
  state.results.push_back(result);
  // An optional out parameter.
  if (total != nullptr) *total = state.commands;
  if ((id.options & kSignal) != 0 && handle->event != nullptr) SetEvent(handle->event);
  return kOk;
}

Hresult XApuDequeueResult(Connection* handle, ApuResult* out) {
  if (handle == nullptr || out == nullptr) return kInvalidArg;
  std::lock_guard lock(handle->mu);
  State& state = handle->state;
  if (state.results.empty()) return kPendingResults;
  const ApuResult result = state.results.front();
  state.results.pop_front();
  state.queued[result.id.stream] -= 1;
  state.dequeued += 1;
  // The title passes room for one result.
  std::memcpy(out, &result, sizeof(result));
  return kOk;
}

u32 XApuGetResultCount(Connection* handle, u32* total) {
  if (handle == nullptr) return 0;
  std::lock_guard lock(handle->mu);
  // An optional out parameter.
  if (total != nullptr) *total = handle->state.dequeued;
  return static_cast<u32>(handle->state.results.size());
}

HleModule module() {
  HleModule m;
  m.name = "apu";
  m.dlls = kDlls;
  m.exports = {
      LARP_HLE_EXPORT(XApuConnect),
      LARP_HLE_EXPORT(XApuDisconnect),
      LARP_HLE_EXPORT(XApuEnqueueCommand),
      LARP_HLE_EXPORT(XApuDequeueResult),
      LARP_HLE_EXPORT(XApuGetResultCount),
  };
  return m;
}

}  // namespace larp::hle::apu
