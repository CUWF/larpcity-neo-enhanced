// The console's audio DSP (`chad.dll`): streams that convolve blocks of
// float samples with an impulse response (reverb), or run other block
// transforms, on a coprocessor (port of larp-hle modules/dsp.rs).
//
// A title connects once with a memory block for the DSP, activates streams,
// and submits one command per block (gains, an input and an output buffer).
// Activation hands back a status block whose second word is the ticket of
// the last completed command and whose fourth is its result; the title
// checks it one block later and treats a late command as an overrun.
// Commands complete when submitted here.
//
// Mono convolutions of 1024-frame blocks are computed on the CPU (`conv`):
// the only streams the title activates. The impulse response is the title's
// wave asset as stored, in the coprocessor's own layout: 2048-float
// partitions of interleaved complex bins (a last partition starting with
// the word 0xFFFFACE1 is a marker, not response), convolved with a ring of
// the input blocks' spectra. The layout is read off the assets, not off the
// title's code, which computes no transform.
//
// shortcut: stereo and 512-frame convolutions, and the other block
// transforms, are not computed (the title activates none); their outputs
// are zeros. A command is computed where it is submitted, on the title's
// mixer thread.
#pragma once

#include <array>
#include <optional>
#include <span>
#include <vector>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"
#include "larp/hle/registry.h"

namespace larp::hle::dsp {

using xgameruntime::Hresult;

inline constexpr Hresult kPointer = static_cast<Hresult>(0x80004003u);      // E_POINTER
inline constexpr Hresult kOutOfMemory = static_cast<Hresult>(0x8007000Eu);  // E_OUTOFMEMORY

inline constexpr u32 kConvolution = 1;
// Option bits that need a stereo stream, and one convolution refuses.
inline constexpr u32 kStereoOptions = 2 | 8;
inline constexpr u32 kNotForConvolution = 4;

// A connection and a stream, as the title holds them (opaque).
struct Dsp;
struct Stream;

// What activation describes.
#pragma pack(push, 1)
struct StreamDesc {
  u32 kind;
  u32 options;
  u32 frames;
  u32 channels;
  u32 ir_floats;
  const float* ir;
};
#pragma pack(pop)
static_assert(sizeof(StreamDesc) == 28);

// The status block a stream's owner polls.
struct Status {
  u32 submitted;
  u32 completed;
  u32 reserved;
  Hresult result;
};
static_assert(sizeof(Status) == 16);

// One block of work.
struct Command {
  float gains[2];
  const float* input;
  float* output;
  u64 reserved;
};
static_assert(sizeof(Command) == 32);

// CPU convolution of mono 1024-frame blocks with a partitioned
// frequency-domain impulse response.
namespace conv {

// Frames in one block.
inline constexpr usize kBlock = 1024;

struct Complex {
  float re = 0.0f;
  float im = 0.0f;
};

class Convolver {
 public:
  // From the title's impulse response; none if it holds no whole partition
  // of response.
  [[nodiscard]] static std::optional<Convolver> create(std::span<const float> ir);

  // One block: `output` (at least kBlock samples) gets the convolution's
  // newest 1024 samples, scaled by the gain ramping from gains[0] to
  // gains[1].
  void process(std::span<const float, kBlock> input, std::array<float, 2> gains, std::span<float> output);

  [[nodiscard]] usize partitions() const noexcept { return partitions_; }

 private:
  Convolver() = default;

  // The response's partitions, 2048 floats each.
  std::vector<float> ir_;
  // The last `partitions_` input spectra (bins 0..1024, interleaved), the
  // newest at `pos_`.
  std::vector<float> ring_;
  usize pos_ = 0;
  usize partitions_ = 0;
  std::vector<Complex> work_;
  std::vector<Complex> acc_;
};

}  // namespace conv

namespace detail {
// Whether a stream description is one the DSP accepts.
[[nodiscard]] bool valid(const StreamDesc& desc) noexcept;
}  // namespace detail

Hresult XDspConnectWithMaximumStreamLimit(void* base, u32 base_length, u32 ir_seconds, u32 max_streams,
                                          u32 max_channels, Dsp** out);
Hresult XDspDisconnect(Dsp* dsp);
Hresult XDspActivate(Dsp* dsp, const StreamDesc* desc, const Status** status, Stream** stream);
Hresult XDspDeactivate(Stream* stream);
// Completes the command at once: a mono 1024-frame convolution's output is
// computed (`conv`); any other stream's is silence.
Hresult XDspSubmitCommand(Stream* stream, const Command* command, u32* ticket);

[[nodiscard]] HleModule module();

}  // namespace larp::hle::dsp
