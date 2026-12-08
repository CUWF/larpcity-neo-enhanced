// See larp/hle/modules/audio.h.
//
// Process-wide state here is allocated once and never destroyed: the decoder
// thread and the title's threads may still use it while the process ends.
//
// Log records carry at most six arguments of at most 96 characters, so where
// the Rust logs more fields, related ones share a text argument (`k=v ...`).
#include "larp/hle/modules/audio.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <format>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <span>
#include <string>
#include <vector>

#include <windows.h>

#include "larp/core/log.h"
#include "larp/core/platform.h"
#include "larp/formats/xma.h"
#include "larp/hle/gpu_hooks.h"
#include "larp/hle/modules/xasync.h"

namespace larp::hle::audio {

using xasync::kInvalidArg;
using xgameruntime::kOk;

namespace {

using Clock = std::chrono::steady_clock;

u64 elapsed_us(Clock::time_point since) {
  return static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - since).count());
}

u64 elapsed_ms(Clock::time_point since) {
  return static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count());
}

// `Some(n)` or `None`, as the Rust shows it.
std::string shown(const std::optional<u64>& v) { return v ? std::format("Some({})", *v) : std::string("None"); }

// The APU heap.

struct Block {
  usize size;
  u32 apu;
  // What was allocated on the host (the Rust's layout).
  usize alloc_size;
  usize alloc_align;
};

struct Heap {
  std::mutex lock;
  // By host address.
  std::map<usize, Block> blocks;
  // Host address by device address.
  std::map<u32, usize> by_apu;
  detail::ApuRanges ranges;
};

Heap& heap() {
  static Heap* const h = new Heap;
  return *h;
}

struct Allocation {
  u8* ptr;
  u32 apu;
};

// Zeroed host memory and its device address.
std::optional<Allocation> heap_alloc(usize size, usize align) {
  const usize alloc_size = std::max<usize>(size, 1);
  const usize alloc_align = std::max<usize>(align, 16);
  if (!is_pow2(alloc_align) || alloc_size > static_cast<usize>(PTRDIFF_MAX) - (alloc_align - 1)) return std::nullopt;
  u8* ptr = nullptr;
  u32 apu = 0;
  {
    Heap& h = heap();
    const std::lock_guard guard(h.lock);
    if (alloc_size > UINT32_MAX) return std::nullopt;
    const auto taken = h.ranges.take(static_cast<u32>(alloc_size), static_cast<u32>(align));
    if (!taken) return std::nullopt;
    apu = *taken;
    ptr = static_cast<u8*>(::operator new(alloc_size, std::align_val_t{alloc_align}, std::nothrow));
    if (ptr == nullptr) {
      h.ranges.give_back(apu, apu + static_cast<u32>(alloc_size));
      return std::nullopt;
    }
    std::memset(ptr, 0, alloc_size);
    h.blocks.insert_or_assign(reinterpret_cast<usize>(ptr), Block{size, apu, alloc_size, alloc_align});
    h.by_apu.insert_or_assign(apu, reinterpret_cast<usize>(ptr));
  }
  // The big ones are named in the log: they are the title's audio memory
  // given out of our allocator, which the memory line counts as ours.
  if (size >= (usize{32} << 20)) {
    LARP_LOG(Debug, "audio", "audio memory: given to the title from our allocator", log_arg("mb", size >> 20),
             log_arg("at", static_cast<const void*>(ptr)));
  }
  return Allocation{ptr, apu};
}

void heap_free(u8* ptr) {
  Block block{};
  {
    Heap& h = heap();
    const std::lock_guard guard(h.lock);
    const auto it = h.blocks.find(reinterpret_cast<usize>(ptr));
    if (it == h.blocks.end()) return;
    block = it->second;
    h.blocks.erase(it);
    h.by_apu.erase(block.apu);
    h.ranges.give_back(block.apu, block.apu + static_cast<u32>(block.alloc_size));
  }
  // Allocated by heap_alloc with this alignment.
  ::operator delete(ptr, std::align_val_t{block.alloc_align});
}

// The device address of any byte of a heap block, 0 elsewhere.
u32 heap_map(usize ptr) {
  Heap& h = heap();
  const std::lock_guard guard(h.lock);
  auto it = h.blocks.upper_bound(ptr);
  if (it == h.blocks.begin()) return 0;
  --it;
  const usize start = it->first;
  const Block& block = it->second;
  if (ptr < start + std::max<usize>(block.size, 1)) return block.apu + static_cast<u32>(ptr - start);
  return 0;
}

// The host address of a device address, if a heap block holds it.
u8* heap_unmap(u32 apu) {
  Heap& h = heap();
  const std::lock_guard guard(h.lock);
  auto it = h.by_apu.upper_bound(apu);
  if (it == h.by_apu.begin()) return nullptr;
  --it;
  const u32 start = it->first;
  const usize host = it->second;
  const Block& block = h.blocks.at(host);
  const u64 end = std::min<u64>(u64{start} + static_cast<u32>(std::max<usize>(block.size, 1)), UINT32_MAX);
  if (apu < end) return reinterpret_cast<u8*>(host + (apu - start));
  return nullptr;
}

// `len` bytes of title memory at a device address, if one heap block holds
// them all. Inside a live heap block, which the title and the audio hardware
// share like on the console.
std::optional<std::span<u8>> heap_bytes(u32 apu, usize len) {
  Heap& h = heap();
  const std::lock_guard guard(h.lock);
  auto it = h.by_apu.upper_bound(apu);
  if (it == h.by_apu.begin()) return std::nullopt;
  --it;
  const usize offset = apu - it->first;
  const usize host = it->second;
  if (offset + len <= h.blocks.at(host).size) return std::span<u8>(reinterpret_cast<u8*>(host + offset), len);
  return std::nullopt;
}

// SHAPE context arrays.

// Bytes per context: rate conversion, DMA and XMA as fmod clears them; the
// others (not seen yet) get a generous upper bound.
constexpr usize kContextBytes[6] = {32, 256, 256, 16, 64, 256};

struct Contexts {
  std::mutex lock;
  std::optional<std::array<usize, 6>> allocated;
};

Contexts& contexts_state() {
  static Contexts* const c = new Contexts;
  return *c;
}

// The XMA decoder.
//
// An XMA context (16 words in the shared context array) names up to two
// input buffers of 2 KiB packets, a ring of 256-byte output blocks the
// hardware fills with 16-bit PCM, and the read offset the title advances by
// command. Words and bit fields, as titles write them:
// 0: input 0 size in packets (0-11), loop count (12-19, 255 forever), valid
//    inputs (20-21), output size in blocks (22-26), write block (27-31,
//    hardware);
// 1: input 1 size (0-11), loop end subframe (12-13), loop start subframes
//    to skip (17-19), subframes to skip at the start (24-26), sample rate
//    (27-28: 24, 32, 44.1, 48 kHz), stereo (29), output writable (31);
// 2: read position in bits (0-25), error status (26-30), error (31);
// 3: loop start in bits (0-25); 4: loop end in bits (0-25), current input
//    (31); 5, 6: input addresses; 7: output address; 8: overlap buffer;
//    9: read block (0-4).
// Titles read back only the write block, "writable" and the read block, and
// take whatever lies between read and write.
// shortcut: each enabled context decodes from a cold state and the overlap
// buffer is ignored (titles copy it between consecutive contexts of one
// voice); keep decoder state there if a title's seams turn out audible.
//
// Locks. The title sends its commands from its time-critical mixer thread,
// and on the console none of them waits for the decoder, which is hardware.
// Here the decoder is a thread of ordinary priority, and a lock it holds
// while it is preempted holds the mixer for as long. So a context has two
// locks, each held over no more than it guards:
// - `ring`, over the ring's words that both sides write: the read block and
//   "writable" (set) by the read command, the write block and "writable"
//   (cleared) by the decoder. The decoder takes it once a block, when the
//   block's samples are in place, for those words alone. A read command
//   takes no other lock, so it never waits for decoding.
// - `voice`, over the decoding state. The decoder holds it for one output
//   block and then goes on to the next context (`Xma::pump`), so enabling or
//   disabling a context waits for one block's decoding at most, and when
//   many rings are empty at once every voice has its first block before any
//   has its second.
// Where both are held, `voice` is taken first.

using detail::Context;
using detail::kBlockBytes;
using detail::kSamplesPerBlock;

// What a voice did, for the debug log when it is disabled.
struct Trace {
  Clock::time_point since;
  // Samples per channel written to the ring.
  usize produced = 0;
  u32 frames = 0;
  u32 bad_frames = 0;
  // The loudest sample written.
  i16 peak = 0;
  // Milliseconds after enabling when the input ran out.
  std::optional<u64> ended_ms;
  // TEMPORARY (phone audio): the stall line was written for this voice.
  bool stall_said = false;
};

struct Voice {
  std::optional<xma::Decoder> decoder;
  std::deque<i16> pcm;
  // Samples per channel still to drop (start or loop subframe skips).
  usize skip = 0;
  bool ended = false;
  Trace trace;
};

// What the title took from a context's ring since it was enabled, for the
// debug log: blocks (command 18), how often, and how often less than the
// whole ring.
struct Taken {
  usize blocks = 0;
  u32 takes = 0;
  u32 partial_takes = 0;
};

// A context's state on our side, under its two locks (the text above).
struct Slot {
  std::mutex voice_lock;
  // Set while the context is enabled.
  std::optional<Voice> voice;
  // Held over every write of the ring's shared words.
  std::mutex ring_lock;
  Taken taken;
};

#if defined(LARP_DIAGNOSTICS)
// Counts for the diagnostics report's line.
namespace count {

std::atomic<u64> enables{0};
std::atomic<u64> disables{0};
std::atomic<u64> reads{0};
// Read commands that left a ring empty while its context had input.
std::atomic<u64> drained{0};
// The longest wait of a command for a context's lock.
std::atomic<u64> wait_us{0};
// The decoder's longest pass, and its longest rest between two passes after
// one that found contexts enabled.
std::atomic<u64> pass_us{0};
std::atomic<u64> rest_us{0};
// Contexts enabled at the decoder's last pass.
std::atomic<u64> active{0};

void fetch_max(std::atomic<u64>& a, u64 v) {
  u64 seen = a.load(std::memory_order_relaxed);
  while (seen < v && !a.compare_exchange_weak(seen, v, std::memory_order_relaxed)) {
  }
}

// The report's line (`on_report`); none while no context is enabled and no
// command came.
void report() {
  const u64 n_enables = enables.exchange(0, std::memory_order_relaxed);
  const u64 n_disables = disables.exchange(0, std::memory_order_relaxed);
  const u64 n_reads = reads.exchange(0, std::memory_order_relaxed);
  const u64 n_drained = drained.exchange(0, std::memory_order_relaxed);
  const u64 wait = wait_us.exchange(0, std::memory_order_relaxed);
  const u64 pass = pass_us.exchange(0, std::memory_order_relaxed);
  const u64 rest = rest_us.exchange(0, std::memory_order_relaxed);
  const u64 n_active = active.load(std::memory_order_relaxed);
  if (n_active + n_enables + n_disables + n_reads == 0) return;
  const std::string commands = std::format("enables={} disables={} reads={}", n_enables, n_disables, n_reads);
  LARP_LOG(Debug, "audio",
           "XMA since the last line (contexts enabled at the decoder's last pass; the title's commands; the longest "
           "wait of one for a context's lock; reads that left a ring empty whose context had input: the title took "
           "all that was decoded; the decoder's longest pass and its longest rest between passes with contexts "
           "enabled, 2000 us asked)",
           log_arg("active", n_active), log_arg("commands", commands), log_arg("wait_us", wait),
           log_arg("drained", n_drained), log_arg("pass_us", pass), log_arg("rest_us", rest));
}

}  // namespace count
#endif

// `m`'s guard for a command of the title's; a diagnostics build keeps the
// longest wait for one (the report's line).
std::unique_lock<std::mutex> lock_for_command(std::mutex& m) {
#if defined(LARP_DIAGNOSTICS)
  const auto at = Clock::now();
#endif
  std::unique_lock<std::mutex> guard(m);
#if defined(LARP_DIAGNOSTICS)
  count::fetch_max(count::wait_us, elapsed_us(at));
#endif
  return guard;
}

void wake_decoder();
bool step(u32 index, Context context, Voice& voice, Slot& slot);

struct Xma {
  // Host address of the context array.
  usize array = 0;
  // One entry per context.
  std::unique_ptr<Slot[]> slots;
  usize count = 0;

  [[nodiscard]] std::optional<Context> context(u32 index) const {
    if (index < count && array != 0) return Context(reinterpret_cast<u32*>(array + usize{index} * 64));
    return std::nullopt;
  }

  void enable(u32 index) const;
  void disable(u32 index) const;
  void advance_read(u32 index, u32 blocks) const;
  u32 pump(std::vector<u32>& busy) const;
};

// Written only when the context arrays are allocated or released.
struct XmaState {
  std::shared_mutex lock;
  Xma xma;
};

XmaState& xma_state() {
  static XmaState* const s = new XmaState;
  return *s;
}

void Xma::enable(u32 index) const {
  const auto context = this->context(index);
  if (!context) return;
  Slot& slot = slots[index];
  auto guard = lock_for_command(slot.voice_lock);
  context->set_field(2, 26, 6, 0);
  {
    // The ten words, space separated, so they fit one text argument.
    char words[96];
    usize at = 0;
    for (usize w = 0; w < 10; ++w) {
      at += static_cast<usize>(std::snprintf(words + at, sizeof words - at, w == 0 ? "%08x" : " %08x", context->get(w)));
    }
    LARP_LOG(Trace, "audio", "XMA voice: enabled", log_arg("index", index),
             log_arg("words", std::string_view(words, at)));
  }
  Voice& voice = slot.voice.emplace();
  voice.skip = static_cast<usize>(context->field(1, 24, 3)) * xma::kSubframeSamples;
  voice.trace.since = Clock::now();
  {
    const std::lock_guard ring(slot.ring_lock);
    slot.taken = Taken{};
  }
  guard.unlock();
#if defined(LARP_DIAGNOSTICS)
  count::enables.fetch_add(1, std::memory_order_relaxed);
#endif
  wake_decoder();
}

void Xma::disable(u32 index) const {
  const auto context = this->context(index);
  if (!context) return;
  Slot& slot = slots[index];
  bool had_voice = false;
  Trace t;
  Taken taken;
  {
    auto guard = lock_for_command(slot.voice_lock);
    if (slot.voice) {
      had_voice = true;
      t = slot.voice->trace;
      slot.voice.reset();
    }
    const std::lock_guard ring(slot.ring_lock);
    taken = slot.taken;
  }
#if defined(LARP_DIAGNOSTICS)
  count::disables.fetch_add(1, std::memory_order_relaxed);
#endif
  if (!had_voice) return;
  const u64 ms = elapsed_ms(t.since);
  // TEMPORARY (phone audio): a voice that decoded bad frames or wrote nothing but zeros.
  {
    static std::atomic<u32> said{0};
    if ((t.bad_frames > 0 || t.peak == 0) && said.fetch_add(1, std::memory_order_relaxed) < 200) {
      const std::string sound = std::format("peak={} input_ended_ms={}", t.peak, shown(t.ended_ms));
      LARP_LOG(Debug, "audio", "XMA voice: disabled with bad frames or no sound", log_arg("index", index),
               log_arg("ms", ms), log_arg("produced", t.produced), log_arg("frames", t.frames),
               log_arg("bad_frames", t.bad_frames), log_arg("sound", sound));
    }
  }
  const std::string taking = std::format("taken={} takes={} partial_takes={}",
                                         taken.blocks * kSamplesPerBlock / context->channels(), taken.takes,
                                         taken.partial_takes);
  const std::string decoding = std::format("frames={} bad_frames={} peak={} input_ended_ms={}", t.frames,
                                           t.bad_frames, t.peak, shown(t.ended_ms));
  const std::string input = std::format("read_bit={} input_bits={}", context->field(2, 0, 26),
                                        context->field(0, 0, 12) * static_cast<u32>(xma::kPacketBytes) * 8);
  LARP_LOG(Trace, "audio", "XMA voice: disabled", log_arg("index", index), log_arg("ms", ms),
           log_arg("produced", t.produced), log_arg("taking", taking), log_arg("decoding", decoding),
           log_arg("input", input));
}

// Moves the title's read block on, which frees output space.
void Xma::advance_read(u32 index, u32 blocks) const {
  const auto context = this->context(index);
  if (!context) return;
  Slot& slot = slots[index];
  // The decoder writes "writable" too, and its write block against this
  // read block.
  auto guard = lock_for_command(slot.ring_lock);
  const u32 size = std::max<u32>(context->field(0, 22, 5), 1);
  // The count is the title's: reduced first, so the sum stays small.
  const u32 read = (context->field(9, 0, 5) + blocks % size) % size;
  context->set_field(9, 0, 5, read);
  if (blocks > 0) context->set_field(1, 31, 1, 1);
  slot.taken.blocks += blocks;
  slot.taken.takes += 1;
  slot.taken.partial_takes += blocks < size ? 1u : 0u;
#if defined(LARP_DIAGNOSTICS)
  count::reads.fetch_add(1, std::memory_order_relaxed);
  // Empty (writable, and the write block at the read block) before the input ran out.
  if (context->field(1, 31, 1) == 1 && context->field(0, 27, 5) == read && context->field(2, 31, 1) == 0) {
    count::drained.fetch_add(1, std::memory_order_relaxed);
  }
#endif
  guard.unlock();
  wake_decoder();
}

// Fills every enabled context's output as far as it has room, going round
// the contexts a block at a time (the locks' text above). `busy` is the
// caller's list, kept between calls for its memory. Returns how many
// contexts are enabled.
u32 Xma::pump(std::vector<u32>& busy) const {
  const auto start = Clock::now();
  busy.clear();
  for (u32 i = 0; i < count; ++i) busy.push_back(i);
  u32 active = 0;
  bool first = true;
  // Each round keeps the contexts it wrote a block for.
  while (!busy.empty()) {
    usize kept = 0;
    for (usize i = 0; i < busy.size(); ++i) {
      const u32 index = busy[i];
      bool keep = false;
      if (const auto context = this->context(index)) {
        Slot& slot = slots[index];
        const std::lock_guard guard(slot.voice_lock);
        if (slot.voice) {
          active += first ? 1u : 0u;
          keep = step(index, *context, *slot.voice, slot);
        }
      }
      if (keep) busy[kept++] = index;
    }
    busy.resize(kept);
    first = false;
  }
  const u64 took_us = elapsed_us(start);
  if (took_us / 1000 >= 4) {
    LARP_LOG(Debug, "audio", "XMA decoding: a slow pass", log_arg("active", active), log_arg("ms", took_us / 1000));
  }
#if defined(LARP_DIAGNOSTICS)
  count::fetch_max(count::pass_us, took_us);
  count::active.store(active, std::memory_order_relaxed);
#endif
  return active;
}

i16 saturating_abs(i16 v) { return v == INT16_MIN ? INT16_MAX : static_cast<i16>(v < 0 ? -v : v); }

// Decodes the next frame of the current input into `voice.pcm`; false when
// there is nothing left to decode.
bool decode(Context context, Voice& voice) {
  if (voice.ended) return false;
  const usize channels = context.channels();
  u32 current = context.field(4, 31, 1);
  const u32 valid = context.field(0, 20, 2);
  if ((valid & (1u << current)) == 0) {
    if ((valid & (1u << (1 - current))) == 0) {
      // Out of input: the overlap tail, then nothing.
      if (voice.decoder) {
        std::vector<i16> tail;
        voice.decoder->flush(tail);
        voice.pcm.insert(voice.pcm.end(), tail.begin(), tail.end());
      }
      voice.ended = true;
      voice.trace.ended_ms = elapsed_ms(voice.trace.since);
      context.set_field(2, 26, 5, detail::kInputInvalid);
      context.set_field(2, 31, 1, 1);
      return !voice.pcm.empty();
    }
    current = 1 - current;
    context.set_field(4, 31, 1, current);
    context.set_field(2, 0, 26, 0);
  }
  const u32 address = current == 0 ? context.get(5) : context.get(6);
  const u32 packets = current == 0 ? context.field(0, 0, 12) : context.field(1, 0, 12);
  const auto data = heap_bytes(address & ~0x7ffu, static_cast<usize>(packets) * xma::kPacketBytes);
  if (!data) {
    context.set_field(0, 20 + current, 1, 0);
    return true;
  }
  usize at = context.field(2, 0, 26);
  if (at < 32) {
    const auto head = xma::packet(*data, 0);
    at = 32 + (head ? static_cast<usize>(head->first_frame_bit) : 0);
  }
  const auto frame = xma::read_frame(*data, at);
  if (!frame) {
    // This input is used up.
    context.set_field(0, 20 + current, 1, 0);
    return true;
  }
  if (!voice.decoder) {
    static constexpr u32 kRates[4] = {24'000, 32'000, 44'100, 48'000};
    voice.decoder.emplace(channels, kRates[context.field(1, 27, 2)]);
  }
  std::vector<i16> pcm;
  pcm.reserve(xma::kFrameSamples * channels);
  voice.trace.frames += 1;
  if (const auto r = voice.decoder->decode(frame->data, frame->bits, pcm); !r) {
    voice.trace.bad_frames += 1;
    if (voice.trace.bad_frames <= 2) {
      std::string head = "[";
      for (usize i = 0; i < std::min<usize>(frame->data.size(), 8); ++i) {
        if (i != 0) head += ", ";
        head += std::to_string(static_cast<u32>(frame->data[i]));
      }
      head += "]";
      LARP_LOG(Debug, "audio", "XMA frame: did not decode", log_arg("at", at), log_arg("bits", frame->bits),
               log_arg("head", head), log_arg("e", errc_text(r.error().code)));
    }
  }
  usize next = frame->next.value_or(0);
  const u32 loops = context.field(0, 12, 8);
  const usize loop_end = context.field(4, 0, 26);
  const bool ends_loop =
      loop_end != 0 &&
      (frame->start == loop_end || (frame->start < loop_end && (!frame->next || loop_end < *frame->next)));
  // The loop start's skip belongs to the next frame: this frame's own skip is used first.
  std::optional<usize> next_skip;
  if (loops > 0 && ends_loop) {
    const usize keep = (static_cast<usize>(context.field(1, 12, 2)) + 1) * xma::kSubframeSamples * channels;
    if (pcm.size() > keep) pcm.resize(keep);
    next = context.field(3, 0, 26);
    next_skip = static_cast<usize>(context.field(1, 17, 3)) * xma::kSubframeSamples;
    if (loops != 255) context.set_field(0, 12, 8, loops - 1);
  }
  const usize skip = std::min(voice.skip * channels, pcm.size());
  voice.skip -= skip / channels;
  voice.pcm.insert(voice.pcm.end(), pcm.begin() + static_cast<std::ptrdiff_t>(skip), pcm.end());
  if (next_skip) voice.skip = *next_skip;
  if (next == 0) context.set_field(0, 20 + current, 1, 0);
  context.set_field(2, 0, 26, static_cast<u32>(next));
  return true;
}

// Decodes and writes one output block of an enabled context whose ring has
// room; false when it wrote none (the ring full, the input used up, or
// nothing decoded this time).
bool step(u32 index, Context context, Voice& voice, Slot& slot) {
  const u32 size = context.field(0, 22, 5);
  if (size == 0) return false;
  // TEMPORARY (phone audio): the title disables a context once it has taken the samples it
  // expects (`aud_xma_voice_update`); one whose input is used up and that stays enabled was
  // given fewer than that, and its voice never finishes.
  Trace& t = voice.trace;
  if (voice.ended && voice.pcm.empty() && !t.stall_said && t.ended_ms &&
      elapsed_ms(t.since) > *t.ended_ms + 1000) {
    t.stall_said = true;
    usize taken_blocks = 0;
    {
      const std::lock_guard ring(slot.ring_lock);
      taken_blocks = slot.taken.blocks;
    }
    const std::string decoding =
        std::format("frames={} bad_frames={} input_ended_ms={}", t.frames, t.bad_frames, shown(t.ended_ms));
    LARP_LOG(Debug, "audio", "XMA voice: input used up and still enabled 1 s later (expected 0)",
             log_arg("index", index), log_arg("produced", t.produced),
             log_arg("taken", taken_blocks * kSamplesPerBlock / context.channels()), log_arg("decoding", decoding),
             log_arg("read_bit", context.field(2, 0, 26)),
             log_arg("input_bits", context.field(0, 0, 12) * static_cast<u32>(xma::kPacketBytes) * 8));
  }
  // Full. Only the decoder clears "writable", so room seen here without the ring's lock is
  // still there when the block is written.
  if (context.field(1, 31, 1) == 0) return false;
  // One decode step can leave less than a block (a switch of input buffer, a start skip of
  // whole subframes), so it is repeated until a block is there or the stream ends; a tail
  // shorter than a block still goes out. Sixteen steps without a sample give up.
  u32 empty_steps = 0;
  while (voice.pcm.size() < kSamplesPerBlock) {
    const usize before = voice.pcm.size();
    if (!decode(context, voice)) {
      if (voice.pcm.empty()) return false;
      break;
    }
    if (voice.pcm.size() == before) {
      empty_steps += 1;
      if (empty_steps > 16) return false;
    } else {
      empty_steps = 0;
    }
  }
  // The write block is the decoder's alone to move, and the title takes nothing past it:
  // the samples go in before the ring's lock.
  u32 write = context.field(0, 27, 5);
  const usize address = static_cast<usize>(context.get(7)) + static_cast<usize>(write) * kBlockBytes;
  const auto out = heap_bytes(static_cast<u32>(address), kBlockBytes);
  if (!out) return false;
  for (usize i = 0; i < kSamplesPerBlock; ++i) {
    i16 sample = 0;
    if (!voice.pcm.empty()) {
      sample = voice.pcm.front();
      voice.pcm.pop_front();
    }
    voice.trace.peak = std::max(voice.trace.peak, saturating_abs(sample));
    const u16 bits = static_cast<u16>(sample);
    (*out)[2 * i] = static_cast<u8>(bits & 0xff);
    (*out)[2 * i + 1] = static_cast<u8>(bits >> 8);
  }
  voice.trace.produced += kSamplesPerBlock / context.channels();
  write = (write + 1) % size;
  const std::lock_guard ring(slot.ring_lock);
  context.set_field(0, 27, 5, write);
  if (write == context.field(9, 0, 5)) {
    // Full: nothing more until the title advances its read block.
    context.set_field(1, 31, 1, 0);
  }
  return true;
}

// The decoder thread's wake token (Rust's park/unpark).
std::atomic<u32> g_wake{0};

DWORD WINAPI decoder_main(void*) {
  thread::set_name("larp XMA decoder");
#if defined(LARP_DIAGNOSTICS)
  on_report(&count::report);
#endif
  std::vector<u32> busy;
  for (;;) {
    u32 active = 0;
    {
      XmaState& state = xma_state();
      const std::shared_lock guard(state.lock);
      active = state.xma.pump(busy);
    }
#if defined(LARP_DIAGNOSTICS)
    const auto rested = Clock::now();
#endif
    // A 256-byte output block lasts 2.7 ms at 48 kHz mono.
    if (g_wake.exchange(0) == 0) {
      thread::wait_on(g_wake, 0, 2);
      g_wake.store(0);
    }
#if defined(LARP_DIAGNOSTICS)
    if (active > 0) count::fetch_max(count::rest_us, elapsed_us(rested));
#else
    (void)active;
#endif
  }
}

// Starts the decoding thread on the first enabled voice, and has it fill
// rings now: a voice just enabled or read from.
void wake_decoder() {
  static const bool started = [] {
    const HANDLE h = ::CreateThread(nullptr, 0, &decoder_main, nullptr, 0, nullptr);
    if (h != nullptr) ::CloseHandle(h);
    return h != nullptr;
  }();
  (void)started;
  g_wake.store(1);
  thread::wake_one(g_wake);
}

// A command's data: u32 fields, wherever the title put them.
struct Words {
  const void* data;

  std::optional<u32> operator()(usize at) const {
    if (data == nullptr) return std::nullopt;
    u32 v = 0;
    std::memcpy(&v, static_cast<const u8*>(data) + at * 4, sizeof v);
    return v;
  }
};

// Runs an XMA command; false for one this does not know.
bool xma_command(u32 command, const Words& word) {
  XmaState& state = xma_state();
  const std::shared_lock guard(state.lock);
  const Xma& x = state.xma;
  switch (command) {
    case detail::kEnableXma:
      x.enable(word(0).value_or(UINT32_MAX));
      break;
    case detail::kDisableXma:
      x.disable(word(0).value_or(UINT32_MAX));
      break;
    case detail::kEnableXmas:
    case detail::kDisableXmas:
      for (u32 i = 0; i < x.count; ++i) {
        if ((word(i / 32).value_or(0) & (1u << (i % 32))) != 0) {
          if (command == detail::kEnableXmas) {
            x.enable(i);
          } else {
            x.disable(i);
          }
        }
      }
      break;
    case detail::kAdvanceXmaRead:
      x.advance_read(word(0).value_or(UINT32_MAX), word(1).value_or(0));
      break;
    default:
      return false;
  }
  return true;
}

// The audio coprocessor.

// Audio frames of 128 samples at 48 kHz.
constexpr u64 kFramesPerSecond = 375;

struct State {
  bool connected = false;
  // Message kinds the title registered for.
  u32 mask = 0;
  std::deque<Message> messages;
  // Queue size given to `connect`.
  usize capacity = 0;
  // Messages lost to a full queue since the last one queued.
  u32 dropped = 0;
  Clock::time_point since;

  [[nodiscard]] u64 usec() const { return elapsed_us(since); }
  [[nodiscard]] u32 frame() const { return static_cast<u32>(usec() * kFramesPerSecond / 1'000'000); }

  // Queues a registered message; a full queue drops it and counts it in the
  // next one that fits.
  void post(u32 kind, std::span<const u8> data) {
    if ((mask & kind) == 0) return;
    if (messages.size() >= capacity) {
      if (dropped != UINT32_MAX) dropped += 1;
      LARP_LOG(Trace, "audio", "audio coprocessor: message dropped", log_arg("kind", kind),
               log_arg("dropped", dropped));
      return;
    }
    Message message{};
    message.kind = kind;
    message.dropped = dropped;
    dropped = 0;
    message.usec = static_cast<u32>(usec());
    std::memcpy(message.data, data.data(), data.size());
    messages.push_back(message);
  }
};

void put_le(u8* at, u64 value, usize bytes) {
  for (usize i = 0; i < bytes; ++i) at[i] = static_cast<u8>((value >> (8 * i)) & 0xff);
}

}  // namespace

// The interface object: its method table, then our state. Title code calls
// methods on the object `AcpHalCreate` made, which lives until `release`.
struct Acp {
  const detail::AcpMethods* vtable;
  std::mutex lock;
  State state;
};

namespace {

Hresult acp_connect(Acp* self, u32 commands, u32 messages) {
  if (commands == 0) return kInvalidArg;
  const std::lock_guard guard(self->lock);
  self->state.connected = true;
  self->state.capacity = messages;
  return kOk;
}

Hresult acp_disconnect(Acp* self) {
  const std::lock_guard guard(self->lock);
  if (!self->state.connected) return kFail;
  self->state.post(detail::kDisconnected, {});
  self->state.connected = false;
  return kOk;
}

// Done at once: message registrations take effect, a flowgraph completes
// unprocessed, a command with an id is acknowledged, and its notification
// word is set.
Hresult acp_submit(Acp* self, u32 command, u64 id, u32 /*frame*/, const void* data, u32 notification) {
  static std::atomic<u64> seen{0};
  if (command < 64) {
    const u64 bit = u64{1} << command;
    if ((seen.fetch_or(bit) & bit) == 0) {
      LARP_LOG(Debug, "audio", "audio coprocessor: first command of this kind", log_arg("command", command));
    }
  }
  // The command's data starts with these u32 fields.
  const Words word{data};
  // The state's lock guards the registrations and the message queue, which
  // an XMA command does not touch, so it is not held across one: the title's
  // other calls on the object (its message reads) do not wait behind a
  // context's lock.
  switch (command) {
    case detail::kRegisterMessages: {
      const std::lock_guard guard(self->lock);
      self->state.mask |= word(0).value_or(0);
      break;
    }
    case detail::kUnregisterMessages: {
      const std::lock_guard guard(self->lock);
      self->state.mask &= ~word(0).value_or(0);
      break;
    }
    case detail::kLoadFlowgraph: {
      u8 flowgraph[4];
      put_le(flowgraph, word(1).value_or(0), 4);
      const std::lock_guard guard(self->lock);
      self->state.post(detail::kFlowgraphCompleted, flowgraph);
      break;
    }
    default:
      // shortcut: context updates and the other SHAPE units' commands are
      // acknowledged but not carried out; add them when a title sends them
      // (each kind is logged once above).
      (void)xma_command(command, word);
      break;
  }
  if (id != 0) {
    const std::lock_guard guard(self->lock);
    u8 done[16] = {};
    put_le(done, command, 4);
    put_le(done + 4, id, 8);
    put_le(done + 12, self->state.frame(), 4);
    self->state.post(detail::kCommandCompleted, done);
  }
  if (notification != 0) {
    if (u8* at = heap_unmap(notification)) {
      // A u32 in a heap block, which the title reads as volatile.
      *reinterpret_cast<volatile u32*>(at) = 1;
    }
  }
  return kOk;
}

bool acp_pop_message(Acp* self, Message* out) {
  Message message;
  {
    const std::lock_guard guard(self->lock);
    if (self->state.messages.empty()) return false;
    message = self->state.messages.front();
    self->state.messages.pop_front();
  }
  // The title passes room for one message.
  if (out != nullptr) std::memcpy(out, &message, sizeof message);
  return true;
}

u32 acp_message_count(Acp* self) {
  const std::lock_guard guard(self->lock);
  return static_cast<u32>(self->state.messages.size());
}

void acp_release(Acp* self) {
  // Made by `AcpHalCreate`; released once.
  delete self;
}

constexpr detail::AcpMethods kAcpMethods{
    &acp_connect, &acp_disconnect, &acp_submit, &acp_pop_message, &acp_message_count, &acp_release,
};

#if defined(LARP_DIAGNOSTICS)
LogSite& probe_site() {
  static LogSite site{"audio", "Sleep(1): took", Level::Trace, 20, 0};
  return site;
}

DWORD WINAPI probe_main(void*) {
  thread::set_name("larp timing probe");
  for (;;) {
    ::Sleep(1000);
    const auto at = Clock::now();
    ::Sleep(1);
    const float ms = static_cast<float>(elapsed_us(at)) / 1000.0f;
    if (log_pass(probe_site())) {
      const LogArg args[] = {log_arg("ms", ms)};
      log_emit(probe_site(), args);
    }
  }
}
#endif

constexpr std::string_view kDlls[] = {"acphal.dll"};

}  // namespace

namespace detail {

std::optional<u32> ApuRanges::take(u32 size, u32 align) {
  if (free.empty() && !created) free.emplace(kApuBase, UINT32_MAX);
  created = true;
  if (align == 0) return std::nullopt;
  for (auto it = free.begin(); it != free.end(); ++it) {
    const u64 start = it->first;
    const u64 end = it->second;
    const u64 apu = (start + align - 1) / align * align;
    if (apu > UINT32_MAX || apu + size > UINT32_MAX || apu + size > end) continue;
    free.erase(it);
    if (start < apu) free.insert_or_assign(static_cast<u32>(start), static_cast<u32>(apu));
    if (apu + size < end) free.insert_or_assign(static_cast<u32>(apu + size), static_cast<u32>(end));
    return static_cast<u32>(apu);
  }
  return std::nullopt;
}

void ApuRanges::give_back(u32 start, u32 end) {
  const auto at = free.lower_bound(start);
  if (at != free.begin()) {
    const auto before = std::prev(at);
    if (before->second == start) {
      start = before->first;
      free.erase(before);
    }
  }
  if (const auto after = free.find(end); after != free.end()) {
    end = after->second;
    free.erase(after);
  }
  free.insert_or_assign(start, end);
}

}  // namespace detail

#if defined(LARP_DIAGNOSTICS)
void timing_probe() {
  // Only with the trace log on.
  if (!log_pass(probe_site())) return;
  const HANDLE h = ::CreateThread(nullptr, 0, &probe_main, nullptr, 0, nullptr);
  if (h != nullptr) ::CloseHandle(h);
}
#endif

// shortcut: the cached and non-cached sizes are not enforced as limits;
// enforce them if a title relies on running out.
Hresult ApuCreateHeap(u32 cached, u32 /*non_cached*/) {
  if (cached == 0) return kInvalidArg;
  Heap& h = heap();
  const std::lock_guard guard(h.lock);
  if (h.ranges.created) return kAlreadyAllocated;
  h.ranges.created = true;
  h.ranges.free.insert_or_assign(kApuBase, UINT32_MAX);
  return kOk;
}

void* ApuMapApuAddress(u32 apu) { return heap_unmap(apu); }

Hresult ApuAlloc(void** out, u32* apu, u32 size, u32 align, u32 /*flags*/) {
  if (out == nullptr || size == 0 || align < 4 || !is_pow2(align)) return kInvalidArg;
  const auto made = heap_alloc(size, align);
  if (!made) return kOutOfMemory;
  *out = made->ptr;
  if (apu != nullptr) *apu = made->apu;
  return kOk;
}

void ApuFree(void* ptr) { heap_free(static_cast<u8*>(ptr)); }

u32 ApuMapVirtualAddress(const void* ptr) { return heap_map(reinterpret_cast<usize>(ptr)); }

bool ApuIsVirtualAddressValid(const void* ptr, u32 align) {
  const u32 apu = heap_map(reinterpret_cast<usize>(ptr));
  return apu != 0 && (align == 0 || apu % align == 0);
}

Hresult AcpHalAllocateShapeContexts(ShapeContexts* contexts) {
  if (contexts == nullptr) return kInvalidArg;
  Contexts& state = contexts_state();
  const std::lock_guard guard(state.lock);
  if (state.allocated) return kFail;
  // The title passes its request; packed fields are copied out.
  u32 counts[6];
  std::memcpy(counts, contexts->counts, sizeof counts);
  void* arrays[6] = {};
  u32 addresses[6] = {};
  for (usize i = 0; i < 6; ++i) {
    if (counts[i] == 0) continue;
    const auto made = heap_alloc(static_cast<usize>(counts[i]) * kContextBytes[i], 256);
    if (!made) {
      for (void* p : arrays) heap_free(static_cast<u8*>(p));
      return kOutOfMemory;
    }
    arrays[i] = made->ptr;
    addresses[i] = made->apu;
  }
  std::memcpy(contexts->arrays, arrays, sizeof arrays);
  std::memcpy(contexts->apu, addresses, sizeof addresses);
  std::array<usize, 6> kept{};
  for (usize i = 0; i < 6; ++i) kept[i] = reinterpret_cast<usize>(arrays[i]);
  state.allocated = kept;
  XmaState& xs = xma_state();
  const std::unique_lock write(xs.lock);
  xs.xma.array = kept[4];
  xs.xma.slots = std::make_unique<Slot[]>(counts[4]);
  xs.xma.count = counts[4];
  return kOk;
}

Hresult AcpHalReleaseShapeContexts() {
  Contexts& state = contexts_state();
  const std::lock_guard guard(state.lock);
  if (!state.allocated) return kFail;
  const std::array<usize, 6> arrays = *state.allocated;
  state.allocated.reset();
  {
    XmaState& xs = xma_state();
    const std::unique_lock write(xs.lock);
    xs.xma.array = 0;
    xs.xma.slots.reset();
    xs.xma.count = 0;
  }
  for (const usize p : arrays) heap_free(reinterpret_cast<u8*>(p));
  return kOk;
}

Hresult AcpHalCreate(Acp** out) {
  if (out == nullptr) return kInvalidArg;
  auto* acp = new Acp;
  acp->vtable = &kAcpMethods;
  acp->state.since = Clock::now();
  *out = acp;
  return kOk;
}

HleModule module() {
  HleModule m;
  m.name = "audio";
  m.dlls = kDlls;
  m.exports = {
      LARP_HLE_EXPORT(AcpHalAllocateShapeContexts),
      LARP_HLE_EXPORT(AcpHalReleaseShapeContexts),
      LARP_HLE_EXPORT(AcpHalCreate),
      LARP_HLE_EXPORT(ApuAlloc),
      LARP_HLE_EXPORT(ApuCreateHeap),
      LARP_HLE_EXPORT(ApuFree),
      LARP_HLE_EXPORT(ApuIsVirtualAddressValid),
      LARP_HLE_EXPORT(ApuMapApuAddress),
      LARP_HLE_EXPORT(ApuMapVirtualAddress),
  };
  return m;
}

}  // namespace larp::hle::audio
