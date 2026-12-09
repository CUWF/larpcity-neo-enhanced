// XMA2, the console's hardware audio codec: mono or stereo WMA Pro frames of
// 512 samples per channel, packed into 2048-byte packets.
//
// A packet starts with a 32-bit header (MSB first): the number of frames
// that begin in it (6 bits), the number of bits that finish the previous
// frame before the first new one (15), metadata (3) and how many packets of
// other streams follow before this stream's next packet (8). Every frame
// starts with its length in bits (15) and ends with a "more frames" bit.
//
// The frame decoder follows FFmpeg's `wmaprodec.c` (LGPL-2.1-or-later, used
// under GPL-3.0-or-later) restricted to what XMA needs: at most two
// channels, four subframe sizes (512 down to 128), no LFE channel.
#pragma once

#include <array>
#include <optional>
#include <span>
#include <vector>

#include "larp/core/base.h"

namespace larp::xma {

inline constexpr usize kPacketBytes = 2048;
// Samples per channel in one frame.
inline constexpr usize kFrameSamples = 512;
// Samples per channel in one subframe, the unit of skips and loop ends.
inline constexpr usize kSubframeSamples = 128;

// A packet's header fields.
struct Packet {
  u32 frames;
  u32 first_frame_bit;
  u32 skip;
};

[[nodiscard]] std::optional<Packet> packet(std::span<const u8> data, usize index) noexcept;

// One frame's bits gathered out of its packets.
struct Frame {
  // The frame from its length field on, MSB first.
  std::vector<u8> data;
  usize bits = 0;
  // Bit offset in the buffer where it starts, and where the next frame
  // starts (nullopt when the buffer has no further frame).
  usize start = 0;
  std::optional<usize> next;
};

// What read_frame_into() returns beside the frame's bytes.
struct FrameMeta {
  usize bits = 0;
  // Bit offset in the buffer where it starts, and where the next frame
  // starts (nullopt when the buffer has no further frame).
  usize start = 0;
  std::optional<usize> next;
};

// Reads the frame starting at bit `start` into `out` (cleared and reused),
// returning its length and next-frame offset.
[[nodiscard]] std::optional<FrameMeta> read_frame_into(std::span<const u8> data, usize start, std::vector<u8>& out);

// Reads the frame starting at bit `start` (a frame start inside a packet's
// payload) of `data`, a buffer of whole packets of one stream.
[[nodiscard]] std::optional<Frame> read_frame(std::span<const u8> data, usize start);

// What a Decoder carries from one frame into the next.
struct Carry {
  // Each channel's last block length (unused channels as new).
  std::array<u16, 2> block_len{};
  // Half a frame per channel, interleaved.
  std::vector<i16> samples;

  friend bool operator==(const Carry&, const Carry&) = default;
};

namespace detail {

inline constexpr usize kBlockSizes = 3;
inline constexpr usize kMaxBands = 29;
inline constexpr usize kMaxSubframes = 32;

struct Bits;

struct Channel {
  usize prev_block_len = kFrameSamples;
  bool transmit_coefs = false;
  usize num_subframes = 0;
  std::array<usize, kMaxSubframes> subframe_len{};
  usize cur_subframe = 0;
  usize decoded_samples = 0;
  i32 quant_step = 0;
  bool reuse_sf = false;
  i32 scale_factor_step = 1;
  i32 max_scale_factor = 0;
  std::array<std::array<i32, kMaxBands>, 2> saved_scale_factors{};
  usize scale_factor_idx = 0;
  // Which of the two saved sets is in use for this subframe.
  usize scale_factors = 0;
  usize table_idx = 0;
  usize num_vec_coeffs = 0;
  std::array<float, kFrameSamples> coeffs{};
  // The frame's output, then half a frame of overlap for the next one.
  std::array<float, kFrameSamples + kFrameSamples / 2> out{};
};

}  // namespace detail

// Decodes the frames of one mono or stereo stream.
class Decoder {
 public:
  // What the decoder needs from the stream format: the channel count and
  // the sample rate, which sets the scale factor band layout.
  Decoder(usize channels, u32 sample_rate);

  [[nodiscard]] usize channels() const;

  // Forgets the overlap with earlier frames (a new stream or a seek).
  void reset();

  // Decodes one frame (`frame.data`, `frame.bits`) and appends
  // kFrameSamples interleaved samples per channel to `out` (also on error,
  // in which case they are silence).
  Result<void> decode(std::span<const u8> data, usize bits, std::vector<i16>& out);

  // What this decoder carries into its next frame, for a stream that goes
  // on in another decoder (the console's XMA contexts of one voice chain
  // through an overlap buffer): each channel's last block length and the
  // half frame of overlap still to be added to.
  [[nodiscard]] Carry carry() const;

  // Goes on from what another decoder of the same channels carried
  // (carry()); one of other channels is not taken.
  bool resume(const Carry& carry);

  // The overlap left after the last frame, then silence: half a frame of
  // samples per channel.
  void flush(std::vector<i16>& out);

 private:
  Result<void> frame(detail::Bits& b, usize len);
  Result<usize> subframe_length(detail::Bits& b, usize offset) const;
  Result<void> tile_header(detail::Bits& b);
  Result<void> channel_transform(detail::Bits& b);
  Result<void> coefficients(detail::Bits& b, usize c);
  Result<void> scale_factors(detail::Bits& b);
  Result<void> subframe(detail::Bits& b);
  void inverse_channel_transform();

  usize channels_ = 1;
  std::array<usize, detail::kBlockSizes> num_sfb_{};
  std::array<std::array<usize, detail::kMaxBands + 1>, detail::kBlockSizes> sfb_offsets_{};
  std::array<std::array<std::array<usize, detail::kMaxBands>, detail::kBlockSizes>,
             detail::kBlockSizes>
      sf_offsets_{};
  std::array<detail::Channel, 2> ch_{};
  // Per subframe.
  usize subframe_len_ = kFrameSamples;
  usize channels_for_cur_subframe_ = 0;
  std::array<usize, 2> channel_indexes_{0, 1};
  usize num_bands_ = 0;
  usize table_idx_ = 0;
  u32 esc_len_ = 0;
  bool transmit_num_vec_coeffs_ = false;
  bool transform_ = false;
  std::array<bool, detail::kMaxBands> transform_band_{};
  bool parsed_all_subframes_ = false;
};

}  // namespace larp::xma
