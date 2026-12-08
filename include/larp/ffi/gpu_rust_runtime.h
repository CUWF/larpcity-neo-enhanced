/* What the C++ runtime takes from the Rust static library beside the GPU
 * layer's own interface (larp/ffi/gpu_rust.h; conventions as there):
 * - Opus decoding for `xapu.dll` (hle/modules/apu.h): the `opus-pure` crate
 *   the Rust runtime decodes with (ffi/larp-gpu-ffi/src/opus.rs).
 * - The frame generators' lines for the upscaler import hook
 *   (ffi/larp-gpu-ffi/src/upscale.rs).
 * Kept in step by hand.
 */
#ifndef LARP_FFI_GPU_RUST_RUNTIME_H
#define LARP_FFI_GPU_RUST_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Opus (opus.rs) ---- */

/* A decoder at 48 kHz for 1 or 2 channels; null if it cannot be made. */
void* larp_rs_opus_new(uint32_t channels);
void larp_rs_opus_free(void* decoder);
/* OpusDecoder::reset_state: false if it failed. */
bool larp_rs_opus_reset(void* decoder);
/* OpusDecoder::decode: one packet into pcm (interleaved floats, room for
 * max_frames frames of the decoder's channels). The frames decoded, or -1 if
 * the packet did not decode. One thread at a time per decoder. */
int32_t larp_rs_opus_decode(void* decoder, const uint8_t* packet, size_t len, float* pcm, size_t max_frames);

/* ---- upscalers (upscale.rs) ---- */

/* dlssfg::prepare: each frame generator's line, joined by '\n'. */
size_t larp_rs_dlssfg_prepare(uint8_t* buf, size_t cap);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LARP_FFI_GPU_RUST_RUNTIME_H */
