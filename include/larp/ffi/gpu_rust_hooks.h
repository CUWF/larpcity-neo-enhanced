/* The Rust GPU layer's functions for the app's title hooks whose arguments
 * are structures (apps/larp hooks.cpp, pieces.cpp, copyback.cpp): the C
 * layouts of the layer's argument types and the functions that take them.
 * The last block of ffi/larp-gpu-ffi/src/lib.rs; kept in step by hand.
 * Conventions as larp/ffi/gpu_rust.h.
 */
#ifndef LARP_FFI_GPU_RUST_HOOKS_H
#define LARP_FFI_GPU_RUST_HOOKS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* pager::Title: addresses in the title's image. */
typedef struct larp_rs_pager_title_t {
  uintptr_t lock, lock_fn, unlock_fn;
  uintptr_t used, budget, starved, peak;
  uintptr_t categories;
} larp_rs_pager_title_t;
/* pager::install: has_budget + budget stand for the Option. */
void larp_rs_pager_install(const larp_rs_pager_title_t* title, bool (*in_flight)(uintptr_t at, size_t len),
                           bool has_budget, uint64_t budget);

/* streamed::Windows. */
typedef struct larp_rs_windows_t {
  uintptr_t cpu;
  size_t size;
  uintptr_t gpu;
} larp_rs_windows_t;
/* streamed::placed: chunks is count pairs {destination, size}. */
void larp_rs_streamed_placed(larp_rs_windows_t windows, const uintptr_t (*chunks)[2], size_t count);
void larp_rs_streamed_filled(larp_rs_windows_t windows, uintptr_t memory, size_t len);
/* streamed::released: in_map false for Release::Chunk, true for InMap. */
void larp_rs_streamed_released(larp_rs_windows_t windows, uintptr_t title, size_t size, bool in_map);

/* wcheap::Resource. */
typedef struct larp_rs_wcheap_resource_t {
  uintptr_t memory;
  size_t len;
  uint16_t mem_flags;
  uint16_t bind;
} larp_rs_wcheap_resource_t;
/* wcheap::Lock: has_resource + resource stand for the Option. */
typedef struct larp_rs_wcheap_lock_t {
  uintptr_t ptr;
  size_t size;
  larp_rs_wcheap_resource_t resource;
  uint8_t mode;
  bool has_resource;
} larp_rs_wcheap_lock_t;
void larp_rs_wcheap_created(larp_rs_wcheap_resource_t resource, bool initial_data);
void larp_rs_wcheap_created_borrowed(larp_rs_wcheap_resource_t resource);
void larp_rs_wcheap_buffer_releasing(larp_rs_wcheap_resource_t resource);
void larp_rs_wcheap_locked(const larp_rs_wcheap_lock_t* lock);
void larp_rs_wcheap_unlocking(const larp_rs_wcheap_lock_t* lock);

/* texevents::video_skipped: 0 NoTextures, 1 NotPlaying, 2 SetIndex. */
void larp_rs_texevents_video_skipped(uint8_t why);
typedef struct larp_rs_video_plane_t {
  uintptr_t at;
  uint32_t plane;
} larp_rs_video_plane_t;
void larp_rs_texevents_video_written(larp_rs_windows_t windows, uintptr_t player, uint32_t set,
                                     const larp_rs_video_plane_t* planes, size_t count);

/* dlssfg::Camera. */
typedef struct larp_rs_camera_t {
  float matrix[4][4];
  float near_plane, far_plane, fov_degrees, aspect;
} larp_rs_camera_t;
/* dlssfg::set_camera_source: source fills *out and returns true, or returns
 * false for None. First call wins. */
void larp_rs_dlssfg_set_camera_source(bool (*source)(larp_rs_camera_t* out));

/* copyback::buffers. A Result: true with the value in *out, or false with
 * the error's text in err (its whole length in *err_len).
 * which: 0 RegionMap, 1 QueryTarget, 2 WaterTarget, 3 Item, 4 ReadMap. */
bool larp_rs_copyback_texture_buffer(uintptr_t resource, uint8_t which, uintptr_t* out, uint8_t* err, size_t cap,
                                     size_t* err_len);
bool larp_rs_copyback_card_written(uintptr_t resource);
bool larp_rs_copyback_item_block(uintptr_t resource, uint32_t level, uint32_t slice, uint32_t pitch, uint32_t size,
                                 uintptr_t* out, uint8_t* err, size_t cap, size_t* err_len);
bool larp_rs_copyback_item_copy(uintptr_t list, uintptr_t block);
bool larp_rs_copyback_item_free(uintptr_t block);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LARP_FFI_GPU_RUST_HOOKS_H */
