// See larp/hle/modules/dsp.h.
#include "larp/hle/modules/dsp.h"

#include <atomic>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <numbers>
#include <string>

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

namespace fft {

const FftPlan& fft_plan() {
  // Never destroyed: title threads may still mix while the process ends.
  static const FftPlan* const plan = [] {
    auto* p = new FftPlan;
    for (usize q = 0; q < kCfftHalf; ++q) {
      u16 r = 0;
      for (u32 b = 0; b < kCfftLog2 - 1; ++b) {
        if ((q >> b) & 1u) r = static_cast<u16>(r | (1u << (kCfftLog2 - 2 - b)));
      }
      p->bit_rev_9[q] = r;
    }
    usize pair_idx = 0;
    for (usize i = 0; i < kCfftSize; ++i) {
      usize j = 0;
      for (u32 b = 0; b < kCfftLog2; ++b) {
        if ((i >> b) & 1u) j |= usize{1} << (kCfftLog2 - 1 - b);
      }
      if (i < j) {
        p->swap_pairs[pair_idx] = {static_cast<u16>(i), static_cast<u16>(j)};
        pair_idx += 1;
      }
    }
    LARP_ASSERT(pair_idx == kSwapPairCount);
    for (u32 stage = 2; stage < kCfftLog2; ++stage) {
      const usize half = usize{1} << stage;
      const double len = static_cast<double>(half << 1);
      for (usize k = 0; k < half; ++k) {
        const double angle = 2.0 * std::numbers::pi * static_cast<double>(k) / len;
        const float c = static_cast<float>(std::cos(angle));
        const float s = static_cast<float>(std::sin(angle));
        p->fwd_twiddles.re[half + k] = c;
        p->fwd_twiddles.im[half + k] = -s;
        p->inv_twiddles.re[half + k] = c;
        p->inv_twiddles.im[half + k] = s;
      }
    }
    for (usize k = 0; k < kCfftHalf; ++k) {
      const double angle = std::numbers::pi * static_cast<double>(k) / static_cast<double>(kCfftSize);
      p->r2c_re[k] = static_cast<float>(-std::sin(angle));
      p->r2c_im[k] = static_cast<float>(-std::cos(angle));
    }
    return p;
  }();
  return *plan;
}

void pack_zero_padded_input(std::span<const float, kBlockSize> input, Spectrum& dst, const FftPlan& plan) {
  for (usize q = 0; q < kCfftHalf; ++q) {
    const usize j = plan.bit_rev_9[q];
    const float even = input[2 * j];
    const float odd = input[2 * j + 1];
    dst.re[2 * q] = even;
    dst.re[2 * q + 1] = even;
    dst.im[2 * q] = odd;
    dst.im[2 * q + 1] = odd;
  }
}

void bit_reverse_swap(Spectrum& buf, const FftPlan& plan) {
  for (const auto& pair : plan.swap_pairs) {
    std::swap(buf.re[pair[0]], buf.re[pair[1]]);
    std::swap(buf.im[pair[0]], buf.im[pair[1]]);
  }
}

void fft1024(Spectrum& buf, const FftPlan& plan, bool inverse, bool skip_stage0) {
  float* const re = buf.re.data();
  float* const im = buf.im.data();
  if (!skip_stage0) {
    for (usize i = 0; i < kCfftSize; i += 2) {
      const float ur = re[i];
      const float tr = re[i + 1];
      const float ui = im[i];
      const float ti = im[i + 1];
      re[i] = ur + tr;
      im[i] = ui + ti;
      re[i + 1] = ur - tr;
      im[i + 1] = ui - ti;
    }
  }

  // Stage 1: half = 2, twiddles = [1, -+i].
  for (usize i = 0; i < kCfftSize; i += 4) {
    const float u0r = re[i];
    const float u0i = im[i];
    const float t0r = re[i + 2];
    const float t0i = im[i + 2];
    re[i] = u0r + t0r;
    im[i] = u0i + t0i;
    re[i + 2] = u0r - t0r;
    im[i + 2] = u0i - t0i;

    const float u1r = re[i + 1];
    const float u1i = im[i + 1];
    const float v1r = re[i + 3];
    const float v1i = im[i + 3];
    const float t1r = inverse ? -v1i : v1i;
    const float t1i = inverse ? v1r : -v1r;
    re[i + 1] = u1r + t1r;
    im[i + 1] = u1i + t1i;
    re[i + 3] = u1r - t1r;
    im[i + 3] = u1i - t1i;
  }

  const Spectrum& tw = inverse ? plan.inv_twiddles : plan.fwd_twiddles;
  for (u32 stage = 2; stage < kCfftLog2; ++stage) {
    const usize half = usize{1} << stage;
    const usize step = half << 1;
    const float* const wr = tw.re.data() + half;
    const float* const wi = tw.im.data() + half;
    for (usize start = 0; start < kCfftSize; start += step) {
      float* const ur = re + start;
      float* const ui = im + start;
      float* const vr = ur + half;
      float* const vi = ui + half;
      for (usize k = 0; k < half; ++k) {
        const float ar = ur[k];
        const float ai = ui[k];
        const float br = vr[k];
        const float bi = vi[k];
        const float cr = wr[k];
        const float ci = wi[k];
        const float tr = br * cr - bi * ci;
        const float ti = br * ci + bi * cr;
        ur[k] = ar + tr;
        ui[k] = ai + ti;
        vr[k] = ar - tr;
        vi[k] = ai - ti;
      }
    }
  }
}

void r2c_unpack(const Spectrum& src, Spectrum& dst, const FftPlan& plan) {
  dst.re[0] = src.re[0] + src.im[0];
  dst.im[0] = 0.0f;
  dst.re[kCfftHalf] = src.re[kCfftHalf];
  dst.im[kCfftHalf] = -src.im[kCfftHalf];
  for (usize k = 1; k < kCfftHalf; ++k) {
    const usize nk = kCfftSize - k;
    const float ar = src.re[k];
    const float ai = src.im[k];
    const float br = src.re[nk];
    const float bi = src.im[nk];
    const float er = 0.5f * (ar + br);
    const float ei = 0.5f * (ai - bi);
    const float dr = 0.5f * (ar - br);
    const float di = 0.5f * (ai + bi);
    const float tr = plan.r2c_re[k];
    const float ti = plan.r2c_im[k];
    const float pr = tr * dr - ti * di;
    const float pi = tr * di + ti * dr;
    dst.re[k] = er + pr;
    dst.im[k] = ei + pi;
    dst.re[nk] = er - pr;
    dst.im[nk] = pi - ei;
  }
}

void c2r_pack(Spectrum& buf, const FftPlan& plan) {
  buf.im[0] = buf.re[0];
  buf.re[kCfftHalf] *= 2.0f;
  buf.im[kCfftHalf] *= -2.0f;
  for (usize k = 1; k < kCfftHalf; ++k) {
    const usize nk = kCfftSize - k;
    const float ar = buf.re[k];
    const float ai = buf.im[k];
    const float br = buf.re[nk];
    const float bi = buf.im[nk];
    const float er = ar + br;
    const float ei = ai - bi;
    const float dr = ar - br;
    const float di = ai + bi;
    const float tr = plan.r2c_re[k];
    const float ti = plan.r2c_im[k];
    const float pr = tr * dr + ti * di;
    const float pi = tr * di - ti * dr;
    buf.re[k] = er + pr;
    buf.im[k] = ei + pi;
    buf.re[nk] = er - pr;
    buf.im[nk] = pi - ei;
  }
}

}  // namespace fft

namespace convolution {

namespace {

using fft::kCfftHalf;
using fft::kFftSize;
using fft::kHalfBins;
using fft::kIfftScale;
using fft::Spectrum;

// The first word of a trailing partition that is not response.
constexpr u32 kIrSentinel = 0xFFFFACE1u;

// The ring index `delay` partitions behind `head` (0 <= delay < len).
usize ring_slot(usize head, usize len, usize delay) noexcept {
  return head >= delay ? head - delay : head + len - delay;
}

usize ring_next(usize head, usize len) noexcept { return head + 1 == len ? 0 : head + 1; }

}  // namespace

std::optional<ConvolutionState> ConvolutionState::from_desc(const StreamDesc& desc) {
  const u32 kind = desc.kind;
  const u32 frames = desc.frames;
  const u32 channels = desc.channels;
  const u32 ir_floats = desc.ir_floats;
  const float* const ir = desc.ir;
  if (kind != kConvolution || channels != 1 || frames != kBlockSize || ir == nullptr) return std::nullopt;
  usize num_partitions = static_cast<usize>(ir_floats) / kFftSize;
  if (num_partitions == 0) return std::nullopt;
  // num_partitions * kFftSize floats of the title's, per StreamDesc.
  if (std::bit_cast<u32>(ir[(num_partitions - 1) * kFftSize]) == kIrSentinel) num_partitions -= 1;
  if (num_partitions == 0) return std::nullopt;
  ConvolutionState c;
  c.ir_partitions_.resize(num_partitions);
  for (usize p = 0; p < num_partitions; ++p) {
    const float* const part = ir + p * kFftSize;
    Spectrum& spec = c.ir_partitions_[p];
    for (usize b = 0; b < kHalfBins; ++b) {
      spec.re[b] = part[2 * b];
      spec.im[b] = part[2 * b + 1];
    }
  }
  c.num_partitions_ = num_partitions;
  c.ring_.resize(num_partitions);
  c.ring_head_ = 0;
  c.fft_buf_ = std::make_unique<Spectrum>();
  return c;
}

void ConvolutionState::process(std::span<const float> input, std::span<float> output, std::array<float, 2> gains) {
  LARP_ASSERT(input.size() >= kBlockSize && output.size() >= kBlockSize);
  const fft::FftPlan& plan = fft::fft_plan();
  Spectrum& buf = *fft_buf_;
  fft::pack_zero_padded_input(input.first<kBlockSize>(), buf, plan);
  fft::fft1024(buf, plan, false, true);
  fft::r2c_unpack(buf, ring_[ring_head_], plan);

  const usize n = num_partitions_;
  const usize head = ring_head_;
  {
    const Spectrum& x0 = ring_[head];
    const Spectrum& h0 = ir_partitions_[0];
    for (usize b = 0; b < kHalfBins; ++b) {
      buf.re[b] = x0.re[b] * h0.re[b] - x0.im[b] * h0.im[b];
      buf.im[b] = x0.re[b] * h0.im[b] + x0.im[b] * h0.re[b];
    }
  }
  for (usize k = 1; k < n; ++k) {
    const Spectrum& x_part = ring_[ring_slot(head, n, k)];
    const Spectrum& ir_part = ir_partitions_[k];
    for (usize b = 0; b < kHalfBins; ++b) {
      buf.re[b] += x_part.re[b] * ir_part.re[b] - x_part.im[b] * ir_part.im[b];
      buf.im[b] += x_part.re[b] * ir_part.im[b] + x_part.im[b] * ir_part.re[b];
    }
  }
  ring_head_ = ring_next(head, n);

  fft::c2r_pack(buf, plan);
  fft::bit_reverse_swap(buf, plan);
  fft::fft1024(buf, plan, true, false);

  const float gain_start = gains[0];
  const float gain_step = (gains[1] - gains[0]) / static_cast<float>(kBlockSize);
  for (usize j = 0; j < kCfftHalf; ++j) {
    const usize i0 = 2 * j;
    const usize i1 = i0 + 1;
    const float g0 = gain_start + gain_step * static_cast<float>(i0);
    const float g1 = gain_start + gain_step * static_cast<float>(i1);
    output[i0] = buf.re[kCfftHalf + j] * kIfftScale * g0;
    output[i1] = buf.im[kCfftHalf + j] * kIfftScale * g1;
  }
}

}  // namespace convolution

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
  std::optional<convolution::ConvolutionState> convolution;
};

namespace {

// Whether the CPU convolution reverb is on. Read once, so the command path
// does not ask the process environment for every block.
bool reverb_enabled() {
  static const bool enabled = [] {
    const char* const value = std::getenv("LARP_DSP_REVERB");
    const bool on =
        detail::reverb_enabled_value(value != nullptr ? std::optional<std::string_view>(value) : std::nullopt);
    if (!on) LARP_LOG(Info, "dsp", "audio DSP: CPU convolution reverb disabled; passing dry input through");
    return on;
  }();
  return enabled;
}

}  // namespace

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

bool reverb_enabled_value(std::optional<std::string_view> value) noexcept {
  if (!value.has_value()) return true;
  // As str::trim and to_ascii_lowercase.
  std::string_view v = *value;
  const auto space = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
  while (!v.empty() && space(v.front())) v.remove_prefix(1);
  while (!v.empty() && space(v.back())) v.remove_suffix(1);
  std::string lower(v);
  for (char& c : lower) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return !(lower == "0" || lower == "off" || lower == "false" || lower == "no");
}

void dry_passthrough(std::span<const float> input, std::span<float> output, std::array<float, 2> gains) {
  const float gain_step = (gains[1] - gains[0]) / static_cast<float>(kBlockSize);
  for (usize i = 0; i < kBlockSize; ++i) output[i] = input[i] * (gains[0] + gain_step * static_cast<float>(i));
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
  made->convolution = convolution::ConvolutionState::from_desc(*desc);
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
    if (stream->convolution.has_value() && command->input != nullptr) {
      // A mono 1024-sample convolution stream: the title gives one block of
      // input and one of output.
      const std::span<const float> input(command->input, kBlockSize);
      const std::span<float> output(command->output, kBlockSize);
      const std::array<float, 2> gains{command->gains[0], command->gains[1]};
      if (reverb_enabled()) {
        stream->convolution->process(input, output, gains);
      } else {
        detail::dry_passthrough(input, output, gains);
      }
    } else {
      const usize samples = static_cast<usize>(stream->frames * stream->channels);
      // The title's output buffer holds one block of the stream.
      std::memset(command->output, 0, samples * sizeof(float));
    }
  }
  Status& status = stream->status;
  const u32 next = status.submitted + 1;
  // The status block is read by title code on other threads; the fence makes
  // the output samples visible before `completed`.
  *static_cast<volatile u32*>(&status.submitted) = next;
  *static_cast<volatile Hresult*>(&status.result) = kOk;
  std::atomic_thread_fence(std::memory_order_release);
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
