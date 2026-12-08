// The console's audio decoder, `xapu.dll` (port of larp-hle modules/apu.rs).
#include "larp/hle/modules/apu.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <malloc.h>
#include <mutex>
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
// deactivate. `decoder` is the bridge's, null where none is installed.
struct Stream {
  bool active = false;
  u32 channels = 0;
  void* decoder = nullptr;
  // The table the decoder came from.
  Decoder table{};

  void close() noexcept {
    if (decoder != nullptr && table.destroy != nullptr) table.destroy(decoder);
    decoder = nullptr;
    active = false;
    channels = 0;
  }
};

struct State {
  std::vector<Stream> streams;
  // Results not yet dequeued, per stream.
  std::vector<u32> queued;
  std::deque<ApuResult> results;
  u32 commands = 0;
  u32 dequeued = 0;
};

// TEMPORARY (phone audio): the first few of each kind of Opus command that
// gives the title no sound, which the title is otherwise told only by a
// result's error or length.
void odd(const char* what, usize stream, const std::string& detail) {
  static std::mutex mu;
  static std::vector<std::pair<const char*, u32>> said;
  u32 count = 0;
  {
    std::lock_guard lock(mu);
    auto it = std::find_if(said.begin(), said.end(), [&](const auto& s) { return s.first == what; });
    if (it == said.end()) it = said.insert(said.end(), {what, 0});
    count = ++it->second;
  }
  if (count <= 20 || (count & (count - 1)) == 0) {
    log_text(Level::Debug, "larp_hle::modules::apu",
             std::string(what) + ": " + detail + " stream=" + std::to_string(stream) +
                 " count=" + std::to_string(count));
  }
}

}  // namespace

struct Connection {
  u8* memory = nullptr;
  HANDLE event = nullptr;
  u32 options = 0;
  u32 per_stream = 0;
  std::mutex mu;
  State state;
};

namespace {

// Decodes one packet into the command's output buffer, keeping the frames
// from `first_frame` on, at most `frame_count` of them.
void process(Stream& stream, u32 options, const Process& command, ApuResult& result) {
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
    LARP_LOG_ONCE(Warn, "larp_hle::modules::apu",
                  "Opus stream: no decoder in this build (it comes with the Rust bridge, LARP_RUST_GPU); packets fail");
    result.error = kNotImpl;
    return;
  }
  std::vector<f32> pcm(kMaxFrames * channels);
  // The title's packet in its connection memory.
  const i32 got = stream.table.decode(stream.decoder, input, input_length, pcm.data(), kMaxFrames);
  if (got < 0) {
    odd("Opus stream: packet did not decode", command.id.stream, "bytes=" + std::to_string(input_length));
    result.error = kBadPacket;
    return;
  }
  const usize decoded = static_cast<usize>(got);
  const usize first = std::min<usize>(command.first_frame, decoded);
  const usize frames = std::min({decoded - first, usize{command.frame_count}, usize{output_length} / (4 * channels)});
  const f32* const kept = pcm.data() + first * channels;
  // The title's output buffer holds `output_length` bytes; it need not be
  // aligned for floats.
  if ((options & kDeinterleavedOutput) != 0 && channels == 2) {
    for (usize i = 0; i < frames; ++i) {
      std::memcpy(output + i * 4, &kept[i * 2], 4);
      std::memcpy(output + (frames + i) * 4, &kept[i * 2 + 1], 4);
    }
  } else {
    std::memcpy(output, kept, frames * channels * 4);
  }
  result.frames = static_cast<u32>(frames);
  result.output_length = static_cast<u32>(frames * channels * 4);
  if (frames == 0) {
    odd("Opus stream: packet gave no frames", command.id.stream,
        "decoded=" + std::to_string(decoded) + " first_frame=" + std::to_string(command.first_frame) +
            " frame_count=" + std::to_string(command.frame_count) + " output_bytes=" + std::to_string(output_length));
  }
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
  if (input->process != kDecodeOpus) {
    // shortcut: rate conversion (decode-convert, PCM convert) is not
    // implemented; add a resampler if a title connects for it.
    LARP_LOG(Warn, "larp_hle::modules::apu", "audio decoder: processing kind not implemented",
             log_arg("process", input->process));
    return kNotImpl;
  }
  if (input->frames_per_output != 0) return kInvalidArg;
  u8* const memory = static_cast<u8*>(_aligned_malloc(input->memory, 16));
  if (memory == nullptr) return kOutOfMemory;
  std::memset(memory, 0, input->memory);
  // A plain auto-reset event, no name.
  const HANDLE event = (input->options & kResultEvent) != 0 ? CreateEventW(nullptr, FALSE, FALSE, nullptr) : nullptr;
  const usize streams = input->streams;
  LARP_LOG(Debug, "larp_hle::modules::apu", "audio decoder: connected", LARP_KV(streams),
           log_arg("memory", input->memory), log_arg("options", input->options),
           log_arg("decoder", has_decoder()));
  Connection* const connection = new Connection;
  connection->memory = memory;
  connection->event = event;
  connection->options = input->options;
  connection->per_stream = input->commands_per_stream;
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
      LARP_LOG(Trace, "larp_hle::modules::apu", "Opus stream: activated", LARP_KV(stream), LARP_KV(channels));
      if (s.active) {
        result.error = kAlreadyActive;
      } else if (channels < 1 || channels > 2) {
        odd("Opus stream: activation refused", stream, "channels=" + std::to_string(channels));
        result.error = kInvalidArg;
      } else {
        const Decoder table = has_decoder() ? g_decoder : Decoder{};
        void* const decoder = table.create != nullptr ? table.create(channels) : nullptr;
        if (table.create != nullptr && decoder == nullptr) {
          odd("Opus stream: activation refused", stream, "channels=" + std::to_string(channels));
          result.error = kInvalidArg;
        } else {
          s.active = true;
          s.channels = channels;
          s.decoder = decoder;
          s.table = table;
        }
      }
      break;
    }
    case kDeactivate: s.close(); break;
    case kReset:
      if (s.decoder != nullptr && s.table.reset != nullptr) (void)s.table.reset(s.decoder);
      break;
    case kNotify: break;
    case kProcess: {
      // A process command is this struct.
      Process process_command;
      std::memcpy(&process_command, command, sizeof(process_command));
      if (s.active) {
        process(s, handle->options, process_command, result);
      } else {
        odd("Opus stream: packet for a stream not active", stream, "");
        result.error = kInvalidStream;
      }
      break;
    }
    default: return kInvalidCommand;
  }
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
