/* What the C++ runtime takes from the Rust static library beside the GPU
 * layer's own interface (larp/ffi/gpu_rust.h; conventions as there):
 * - Opus decoding for `xapu.dll` (hle/modules/apu.h): the `opus-pure` crate
 *   the Rust runtime decodes with (ffi/larp-gpu-ffi/src/opus.rs).
 * - The frame generators' lines for the upscaler import hook
 *   (ffi/larp-gpu-ffi/src/upscale.rs).
 * - The panel in the middle of the output for the settings menu
 *   (ffi/larp-gpu-ffi/src/overlay.rs; hle/settings_menu.h).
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

/* ---- the settings menu's panel (overlay.rs) ---- */

/* A span of a row: len bytes of UTF-8 at text, at a column of the panel's
 * grid. tone: 0 heading, 1 text, 2 dim, 3 value, 4 fixed, 5 now, 6 later. */
typedef struct larp_rs_overlay_span_t {
  const uint8_t* text;
  size_t len;
  uint16_t column;
  uint8_t tone;
} larp_rs_overlay_span_t;
/* A row: count spans. band: 0 plain, 1 the title row, 2 the selected row,
 * 3 a rule. */
typedef struct larp_rs_overlay_row_t {
  const larp_rs_overlay_span_t* spans;
  size_t count;
  uint8_t band;
} larp_rs_overlay_row_t;
/* overlay::show: the panel in the middle of the output from the next present
 * on, in place of the one shown there. The texts are copied. */
void larp_rs_overlay_show(uint16_t columns, const larp_rs_overlay_row_t* rows, size_t count);
/* overlay::hide: no panel in the middle. */
void larp_rs_overlay_hide(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LARP_FFI_GPU_RUST_RUNTIME_H */
