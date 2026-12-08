/* The Rust GPU layer behind a C ABI (larp/ffi/gpu_rust.h): what the app's
 * heap events (apps/larp/heap_events.cpp) tell the feed beyond the scalar
 * calls declared there (larp_rs_heapfeed_{hooked, on, transient_pool,
 * flipped}, larp_rs_reflex_frame_built).
 *
 * Kept in step by hand with ffi/larp-gpu-ffi/src/heap_events.rs. Same
 * conventions as gpu_rust.h.
 */
#ifndef LARP_FFI_GPU_RUST_HEAP_H
#define LARP_FFI_GPU_RUST_HEAP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* heapfeed::written. event: heapfeed::Event's number in its declaration's
 * order (0 WriteBack, 1 Flip, 2 TransientRelease, 3 TransientKick,
 * 4 TransientRetired, 5 Material, 6 RecordPool, 7 InstanceLists, 8 Layer). */
void larp_rs_heapfeed_written(uintptr_t address, size_t len, uint8_t event);

/* A range [from, to) of title memory. */
typedef struct larp_rs_heap_range_t {
  uintptr_t from;
  uintptr_t to;
} larp_rs_heap_range_t;
/* heapfeed::cards_own. */
void larp_rs_heapfeed_cards_own(const larp_rs_heap_range_t* ranges, size_t count);

/* heapfeed::Region. The name's bytes (UTF-8, no terminator needed) must
 * live as long as the process: the feed keeps the reference. */
typedef struct larp_rs_heap_region_t {
  const uint8_t* name;
  size_t name_len;
  uintptr_t from;
  uintptr_t to;
} larp_rs_heap_region_t;
/* heapfeed::regions (kept only by a diagnostics build of the library). */
void larp_rs_heapfeed_regions(const larp_rs_heap_region_t* regions, size_t count);

/* tableslots::table: only in a diagnostics build of the library (cargo
 * feature `diagnostics`); not linked otherwise. place: 0 the bind, 1 a hit
 * record. */
#ifdef LARP_RUST_GPU_DIAGNOSTICS
void larp_rs_tableslots_table(size_t place, uintptr_t material, uintptr_t table, uint64_t base, const uint32_t* slots,
                              size_t count);
#endif

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LARP_FFI_GPU_RUST_HEAP_H */
