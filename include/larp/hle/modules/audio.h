// The console's audio hardware (`AcpHal.dll`) (port of larp-hle
// modules/audio.rs):
//
// * the APU heap: host memory with 32-bit device addresses;
// * SHAPE context arrays allocated from it;
// * the audio coprocessor's command and message queues, where every command
//   completes at once and is acknowledged as the hardware would;
// * the XMA decoder: enabled XMA contexts are decoded on a thread of ours
//   into their output rings, like the hardware does.
//
// SHAPE's other units (rate conversion, EQ, filters, mixing through
// flowgraphs) are not emulated, so voices that need them stay silent. Mixed
// audio leaves through the host's WASAPI, which titles and middleware reach
// through COM like on PC. fmod's console build sets up the coprocessor
// inside `System_Create` and waits there for its first command to be
// acknowledged; the title uses only XMA contexts.
//
// The Rust's `diagnostics` feature is LARP_DIAGNOSTICS here.
#pragma once

#include <map>
#include <optional>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"
#include "larp/hle/registry.h"

namespace larp::hle::audio {

using xgameruntime::Hresult;

inline constexpr Hresult kFail = static_cast<Hresult>(0x80004005u);         // E_FAIL
inline constexpr Hresult kOutOfMemory = static_cast<Hresult>(0x8007000Eu);  // E_OUTOFMEMORY
// ApuCreateHeap after the heap exists.
inline constexpr Hresult kAlreadyAllocated = static_cast<Hresult>(0x8ACA0001u);

// Device addresses start above 0, which means "none" to titles.
inline constexpr u32 kApuBase = 0x00010000;

// The coprocessor's interface object: its method table, then our state.
struct Acp;

#pragma pack(push, 1)
// Six counts (rate conversion, EQ/compression, filter/volume, DMA, XMA,
// PCM), then the six arrays and their device addresses.
struct ShapeContexts {
  u32 counts[6];
  void* arrays[6];
  u32 apu[6];
};
// A coprocessor message as the title pops it.
struct Message {
  u32 kind;
  u32 dropped;
  u32 usec;
  u8 data[16];
};
#pragma pack(pop)
static_assert(sizeof(ShapeContexts) == 96);
static_assert(sizeof(Message) == 28);

namespace detail {

// Commands.
inline constexpr u32 kLoadFlowgraph = 1;
inline constexpr u32 kRegisterMessages = 2;
inline constexpr u32 kUnregisterMessages = 3;
inline constexpr u32 kEnableXma = 5;
inline constexpr u32 kEnableXmas = 6;
inline constexpr u32 kDisableXma = 7;
inline constexpr u32 kDisableXmas = 8;
inline constexpr u32 kAdvanceXmaRead = 18;

// Message kinds.
inline constexpr u32 kFlowgraphCompleted = 0x02;
inline constexpr u32 kCommandCompleted = 0x10;
inline constexpr u32 kDisconnected = 0x80;

inline constexpr usize kBlockBytes = 256;
inline constexpr usize kSamplesPerBlock = kBlockBytes / 2;
// Error status: the input ran out.
inline constexpr u32 kInputInvalid = 4;

// The heap's device address ranges.
struct ApuRanges {
  // Free ranges, start to end, merged with neighbours.
  std::map<u32, u32> free;
  // Set by `ApuCreateHeap` or the first allocation: the heap exists.
  bool created = false;

  // First fit in the free ranges.
  [[nodiscard]] std::optional<u32> take(u32 size, u32 align);
  void give_back(u32 start, u32 end);
};

// An XMA context's words in title memory (16 words; see the .cpp for the
// fields). The title reads and writes them concurrently, like the
// hardware's.
class Context {
 public:
  explicit Context(u32* words) noexcept : words_(words) {}

  [[nodiscard]] u32 get(usize word) const noexcept { return static_cast<const volatile u32*>(words_)[word]; }
  void set(usize word, u32 value) const noexcept { static_cast<volatile u32*>(words_)[word] = value; }
  [[nodiscard]] u32 field(usize word, u32 shift, u32 bits) const noexcept {
    return (get(word) >> shift) & ((1u << bits) - 1);
  }
  void set_field(usize word, u32 shift, u32 bits, u32 value) const noexcept {
    const u32 mask = ((1u << bits) - 1) << shift;
    set(word, (get(word) & ~mask) | ((value << shift) & mask));
  }
  [[nodiscard]] usize channels() const noexcept { return 1 + static_cast<usize>(field(1, 29, 1)); }

 private:
  u32* words_;
};

// The interface object's method table, as title code calls it.
struct AcpMethods {
  Hresult (*connect)(Acp* self, u32 commands, u32 messages);
  Hresult (*disconnect)(Acp* self);
  Hresult (*submit)(Acp* self, u32 command, u64 id, u32 frame, const void* data, u32 notification);
  bool (*pop_message)(Acp* self, Message* out);
  u32 (*message_count)(Acp* self);
  void (*release)(Acp* self);
};

}  // namespace detail

#if defined(LARP_DIAGNOSTICS)
// With this module's trace log: logs once a second what a `Sleep(1)` takes
// in this process (the title's millisecond waits get the same).
void timing_probe();
#endif

// Sizes the heap once, before anything is allocated from it. The console
// reserves both parts up front; we allocate per block, so the sizes only
// decide whether the call is valid.
Hresult ApuCreateHeap(u32 cached, u32 non_cached);
// The host address of a device address, null outside the heap.
void* ApuMapApuAddress(u32 apu);
Hresult ApuAlloc(void** out, u32* apu, u32 size, u32 align, u32 flags);
void ApuFree(void* ptr);
// The device address of any byte of a heap block, 0 elsewhere.
u32 ApuMapVirtualAddress(const void* ptr);
bool ApuIsVirtualAddressValid(const void* ptr, u32 align);

Hresult AcpHalAllocateShapeContexts(ShapeContexts* contexts);
Hresult AcpHalReleaseShapeContexts();
Hresult AcpHalCreate(Acp** out);

[[nodiscard]] HleModule module();

}  // namespace larp::hle::audio
