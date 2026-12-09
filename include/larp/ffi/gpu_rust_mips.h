/* The Rust GPU layer's mip handles (larp_gpu::mips) behind a C ABI: what
 * ffi/larp-gpu-ffi/src/title_mips.rs exports for the app's mip-streaming
 * replacements (apps/larp/mips.cpp). Conventions as larp/ffi/gpu_rust.h;
 * kept in step with the Rust file by hand. */
#ifndef LARP_FFI_GPU_RUST_MIPS_H
#define LARP_FFI_GPU_RUST_MIPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* mips::Range. kind: 0 whole, 1 in place. */
typedef struct larp_rs_mip_range_t {
  uint8_t kind;
  bool cpu_read;
  bool shifted;
  bool has_content;
  uint32_t first;
  uintptr_t texinfo;
  uint64_t klass;
  uint64_t size;
  uint32_t desc[14];
  uint32_t content_path;
  uint32_t content_index;
} larp_rs_mip_range_t;
uint64_t larp_rs_mips_hand_out(const larp_rs_mip_range_t* range);

/* mips::Loaded. */
typedef struct larp_rs_mip_loaded_t {
  uintptr_t texture;
  uintptr_t memory;
  uint64_t size;
  uint32_t desc[14];
  /* The release's row_prefix_len: the start of the placed bytes kept for the
   * title's row reader (larp_rs_mips_placed_row_prefix). */
  size_t row_prefix_len;
} larp_rs_mip_loaded_t;
uint64_t larp_rs_mips_hand_out_loaded(const larp_rs_mip_loaded_t* loaded);

bool larp_rs_mips_is_handle(uint64_t value);
bool larp_rs_mips_is_loaded(uint64_t handle);
void larp_rs_mips_set_levels(uint64_t handle, uint32_t first);
bool larp_rs_mips_wants_reads(uint64_t handle);
void larp_rs_mips_not_read(uint64_t len);
uint8_t* larp_rs_mips_read_into(uint64_t handle, uint64_t offset, uint64_t len);
void larp_rs_mips_issued(uint64_t handle);
bool larp_rs_mips_reads_pending(uint64_t handle);
void larp_rs_mips_release(uint64_t handle);
void larp_rs_mips_field_names(uint64_t handle, bool names);
/* mips::view: the console's resource description (14 dwords), its view
 * description (16 dwords), the title's descriptor slot. */
void larp_rs_mips_view(const uint32_t* resource, const uint32_t* desc, uint64_t slot);

/* Bytes of the layer's and what keeps them: the token goes back once, to
 * larp_rs_mips_bytes_free. The measures are an image's (mips::CpuImage). */
typedef struct larp_rs_mip_bytes_t {
  void* token;
  const uint8_t* at;
  size_t len;
  uint32_t width, height, depth;
  uint32_t row_bytes, rows;
} larp_rs_mip_bytes_t;
/* mips::cpu_image, level_image, memory_start: false for none. */
bool larp_rs_mips_cpu_image(uint64_t handle, larp_rs_mip_bytes_t* out);
bool larp_rs_mips_level_image(uint64_t handle, uint32_t level, larp_rs_mip_bytes_t* out);
bool larp_rs_mips_memory_start(uint64_t handle, size_t len, larp_rs_mip_bytes_t* out);
/* mips::placed_row_prefix (the release's; false with the pinned source). */
bool larp_rs_mips_placed_row_prefix(uint64_t handle, size_t len, larp_rs_mip_bytes_t* out);
void larp_rs_mips_bytes_free(void* token);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LARP_FFI_GPU_RUST_MIPS_H */
