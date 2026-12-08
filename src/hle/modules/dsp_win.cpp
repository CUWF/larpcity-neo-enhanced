// See larp/hle/modules/dsp.h.
#include "larp/hle/modules/dsp.h"

#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <mutex>
#include <numbers>

#include "larp/core/log.h"
#include "larp/hle/modules/xasync.h"

// The sums below are computed as written (no fused multiply-add), like the
// Rust.
#if defined(_MSC_VER) && !defined(__clang__)
#pragma fp_contract(off)
#else
#pragma STDC FP_CONTRACT OFF
#endif

namespace larp::hle::dsp {

using xasync::kInvalidArg;
using xgameruntime::kOk;

namespace conv {

namespace {

// The transform's size, and the floats in one impulse response partition
// (bins 0..1024, interleaved re/im).
constexpr usize kN = 2 * kBlock;
// The first word of a trailing partition that is not response.
constexpr u32 kMarker = 0xFFFFACE1u;

struct Fft {
  // `(cos, sin)` of 2*pi*k/N for k in 0..N/2.
  std::vector<Complex> twiddles;
  std::vector<u32> reversed;

  // In place, unnormalized: forward with e^(-2 pi i kn/N), inverse with
  // e^(+2 pi i kn/N).
  void run(Complex* buf, bool inverse) const {
    for (usize i = 0; i < kN; ++i) {
      const usize j = reversed[i];
      if (i < j) std::swap(buf[i], buf[j]);
    }
    for (usize len = 2; len <= kN; len *= 2) {
      const usize half = len / 2;
      const usize step = kN / len;
      for (usize start = 0; start < kN; start += len) {
        for (usize j = 0; j < half; ++j) {
          const Complex tw = twiddles[j * step];
          const float wr = tw.re;
          const float wi = inverse ? tw.im : -tw.im;
          const Complex b = buf[start + j + half];
          const Complex t{b.re * wr - b.im * wi, b.re * wi + b.im * wr};
          const Complex a = buf[start + j];
          buf[start + j] = Complex{a.re + t.re, a.im + t.im};
          buf[start + j + half] = Complex{a.re - t.re, a.im - t.im};
        }
      }
    }
  }
};

const Fft& fft() {
  // Never destroyed: title threads may still mix while the process ends.
  static const Fft* const table = [] {
    auto* f = new Fft;
    const u32 bits = static_cast<u32>(std::countr_zero(kN));
    f->twiddles.reserve(kN / 2);
    for (usize k = 0; k < kN / 2; ++k) {
      const double a = 2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(kN);
      f->twiddles.push_back(Complex{static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a))});
    }
    f->reversed.reserve(kN);
    for (u32 i = 0; i < kN; ++i) {
      u32 r = 0;
      for (u32 b = 0; b < bits; ++b) {
        if ((i >> b) & 1u) r |= 1u << (bits - 1 - b);
      }
      f->reversed.push_back(r);
    }
    return f;
  }();
  return *table;
}

}  // namespace

std::optional<Convolver> Convolver::create(std::span<const float> ir) {
  usize partitions = ir.size() / kN;
  if (partitions > 0 && std::bit_cast<u32>(ir[(partitions - 1) * kN]) == kMarker) partitions -= 1;
  if (partitions == 0) return std::nullopt;
  Convolver c;
  c.ir_.assign(ir.begin(), ir.begin() + static_cast<std::ptrdiff_t>(partitions * kN));
  c.ring_.assign(partitions * kN, 0.0f);
  c.pos_ = 0;
  c.partitions_ = partitions;
  c.work_.assign(kN, Complex{});
  c.acc_.assign(kBlock, Complex{});
  return c;
}

void Convolver::process(std::span<const float, kBlock> input, std::array<float, 2> gains, std::span<float> output) {
  LARP_ASSERT(output.size() >= kBlock);
  const Fft& f = fft();
  Complex* work = work_.data();
  for (usize i = 0; i < kBlock; ++i) work[i] = Complex{input[i], 0.0f};
  for (usize i = kBlock; i < kN; ++i) work[i] = Complex{};
  f.run(work, false);
  float* slot = ring_.data() + pos_ * kN;
  for (usize b = 0; b < kBlock; ++b) {
    slot[2 * b] = work[b].re;
    slot[2 * b + 1] = work[b].im;
  }

  for (Complex& a : acc_) a = Complex{};
  for (usize k = 0; k < partitions_; ++k) {
    const usize t = (pos_ + partitions_ - k) % partitions_;
    const float* x = ring_.data() + t * kN;
    const float* h = ir_.data() + k * kN;
    for (usize b = 0; b < kBlock; ++b) {
      const float xr = x[2 * b];
      const float xi = x[2 * b + 1];
      const float hr = h[2 * b];
      const float hi = h[2 * b + 1];
      acc_[b].re += xr * hr - xi * hi;
      acc_[b].im += xr * hi + xi * hr;
    }
  }

  for (usize b = 0; b < kBlock; ++b) work[b] = acc_[b];
  work[kBlock] = Complex{};
  for (usize b = 1; b < kBlock; ++b) work[kN - b] = Complex{acc_[b].re, -acc_[b].im};
  f.run(work, true);

  const float scale = 2.0f / static_cast<float>(kN);
  const float g0 = gains[0];
  const float g1 = gains[1];
  for (usize i = 0; i < kBlock; ++i) {
    const float g = g0 + (g1 - g0) * static_cast<float>(i) / static_cast<float>(kBlock);
    output[i] = work[kBlock + i].re * scale * g;
  }
  pos_ = (pos_ + 1) % partitions_;
}

}  // namespace conv

struct Dsp {
  u32 max_streams = 0;
  std::mutex lock;
  u32 active = 0;
};

struct Stream {
  Dsp* dsp = nullptr;
  u32 frames = 0;
  u32 channels = 0;
  // The stream is on the heap and never moves, so the title's pointer to
  // this stays good until deactivation.
  Status status{};
  // A mono convolution of 1024-frame blocks, computed here; none for every
  // other stream, whose output is silence.
  std::optional<conv::Convolver> conv;
};

namespace detail {

bool valid(const StreamDesc& desc) noexcept {
  const u32 kind = desc.kind;
  const u32 options = desc.options;
  const u32 frames = desc.frames;
  const u32 channels = desc.channels;
  bool shape = false;
  if (kind == kConvolution) {
    shape = channels >= 1 && channels <= 2 && (frames == 0x200 || frames == 0x400) &&
            (options & kNotForConvolution) == 0;
  } else {
    shape = channels == 1 && (frames == 0x200 || frames == 0x400 || frames == 0x800);
  }
  return shape && ((options & kStereoOptions) == 0 || channels == 2);
}

}  // namespace detail

Hresult XDspConnectWithMaximumStreamLimit(void* base, u32 base_length, u32 ir_seconds, u32 max_streams,
                                          u32 max_channels, Dsp** out) {
  if (base == nullptr || base_length < 0x10000 || base_length > 0x1F400000 || ir_seconds > 0x80 ||
      max_streams > 0x100 || max_channels > 2) {
    return kInvalidArg;
  }
  if (out == nullptr) return kPointer;
  LARP_LOG(Debug, "dsp", "audio DSP: connected", log_arg("base_length", base_length),
           log_arg("ir_seconds", ir_seconds), log_arg("max_streams", max_streams),
           log_arg("max_channels", max_channels));
  auto* dsp = new Dsp;
  dsp->max_streams = max_streams;
  *out = dsp;
  return kOk;
}

Hresult XDspDisconnect(Dsp* dsp) {
  if (dsp == nullptr) return kInvalidArg;
  // Made by XDspConnectWithMaximumStreamLimit; disconnected once, after its
  // streams.
  delete dsp;
  return kOk;
}

Hresult XDspActivate(Dsp* dsp, const StreamDesc* desc, const Status** status, Stream** stream) {
  if (status == nullptr || stream == nullptr) return kPointer;
  if (dsp == nullptr || desc == nullptr) return kInvalidArg;
  if (!detail::valid(*desc)) return kInvalidArg;
  const u32 kind = desc->kind;
  const u32 options = desc->options;
  const u32 frames = desc->frames;
  const u32 channels = desc->channels;
  LARP_LOG(Trace, "dsp", "audio DSP stream: activated", log_arg("kind", kind), log_arg("options", options),
           log_arg("frames", frames), log_arg("channels", channels));
  {
    const std::lock_guard guard(dsp->lock);
    if (dsp->active >= dsp->max_streams) return kOutOfMemory;
    dsp->active += 1;
  }
  auto* made = new Stream;
  made->dsp = dsp;
  made->frames = frames;
  made->channels = channels;
  made->status = Status{0, 0, 0, kOk};
  if (kind == kConvolution && channels == 1 && frames == conv::kBlock) {
    const float* ir = desc->ir;
    const u32 ir_floats = desc->ir_floats;
    // The title's impulse response, `ir_floats` floats, read (copied) here
    // at activation as the hardware takes it.
    if (ir != nullptr && ir_floats != 0) made->conv = conv::Convolver::create(std::span<const float>(ir, ir_floats));
  }
  *status = &made->status;
  *stream = made;
  return kOk;
}

Hresult XDspDeactivate(Stream* stream) {
  if (stream == nullptr) return kInvalidArg;
  // Made by XDspActivate; deactivated once. The connection outlives its
  // streams.
  Dsp* dsp = stream->dsp;
  delete stream;
  const std::lock_guard guard(dsp->lock);
  dsp->active -= 1;
  return kOk;
}

Hresult XDspSubmitCommand(Stream* stream, const Command* command, u32* ticket) {
  if (stream == nullptr || command == nullptr) return kInvalidArg;
  if (command->output != nullptr) {
    if (stream->conv.has_value() && command->input != nullptr) {
      // The title's input and output buffers each hold one block of the
      // stream (1024 mono frames) and are apart.
      stream->conv->process(std::span<const float, conv::kBlock>(command->input, conv::kBlock),
                            std::array<float, 2>{command->gains[0], command->gains[1]},
                            std::span<float>(command->output, conv::kBlock));
    } else {
      const usize samples = static_cast<usize>(stream->frames * stream->channels);
      // The title's output buffer holds one block of the stream.
      std::memset(command->output, 0, samples * sizeof(float));
    }
  }
  // The output is written before the status says the command completed.
  std::atomic_thread_fence(std::memory_order_release);
  Status& status = stream->status;
  const u32 next = status.submitted + 1;
  // The status block is read by title code on other threads.
  *static_cast<volatile u32*>(&status.submitted) = next;
  *static_cast<volatile Hresult*>(&status.result) = kOk;
  *static_cast<volatile u32*>(&status.completed) = next;
  if (ticket != nullptr) *ticket = next;
  return kOk;
}

namespace {
constexpr std::string_view kDlls[] = {"chad.dll"};
}  // namespace

HleModule module() {
  HleModule m;
  m.name = "dsp";
  m.dlls = kDlls;
  m.exports = {
      LARP_HLE_EXPORT(XDspConnectWithMaximumStreamLimit),
      LARP_HLE_EXPORT(XDspDisconnect),
      LARP_HLE_EXPORT(XDspActivate),
      LARP_HLE_EXPORT(XDspDeactivate),
      LARP_HLE_EXPORT(XDspSubmitCommand),
  };
  return m;
}

}  // namespace larp::hle::dsp
