// `xmem.dll`: console memory, served from host memory (port of larp-hle
// modules/xmem.rs). The GPU side works from CPU addresses (unified memory),
// so memory types and bandwidth classes change nothing here; what constrains
// addresses (alignment, 2 MiB pages, address-bit limits) is honoured.
//
// What the Rust tells larp-gpu (regions, wcdemand, the title memory's views
// and their changes) goes through `GpuHooks` (gpu_hooks.h); without a GPU
// layer nothing is told. The diagnostics counters of the mapping calls
// (`mapping_note`, `title_memory_view_short/_call/_cut`, the timed
// `mapping_call`s) are not ported: release no-ops in the Rust.
#pragma once

#include <map>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/hle/registry.h"

namespace larp::hle::xmem {

void* XMemVirtualAlloc(void* base, usize size, u32 kind, u64 flags, u32 protect);

// `MEMORY_BASIC_INFORMATION` (the console's first 0x30 bytes are the same),
// then the XMem flags and tag.
struct BasicInformation {
  u8 host[0x30];
  u64 flags;
  u32 tag_code;
  u8 tag[4];
};
static_assert(sizeof(BasicInformation) == 0x40);

i32 XMemVirtualQuery(void* process, const void* address, BasicInformation* out);

// The title's general allocator, for middleware too: its hook
// (`__XMemAllocationHooks__`, exported by its exe) if it has one, else
// XMemAllocDefault.
void* XMemAlloc(usize size, u64 attributes);
void XMemFree(void* address, u64 attributes);
// The system allocator behind XMemAlloc, and its free (same attributes).
void* XMemAllocDefault(usize size, u64 attributes);
void XMemFreeDefault(void* address, u64 attributes);
// A retail console has no tools memory.
i32 XMemIsToolsMemAvailable();

// The title's alias pool is the allocation of `count` physical pages: a
// reserved section whose views stay uncommitted; an access there all the
// same commits its page, with a warning. Call before the title runs.
void alias_pool_pages(usize count);

// `count` is in and out (pages wanted, pages given); all or nothing here.
i32 XMemAllocatePhysicalPages(u64 flags, usize* count, usize* pages);
// Pages still mapped stay readable through their views until unmapped.
i32 XMemFreePhysicalPages(usize n, const usize* pages);
// Maps `n` pages at `address`, in place of what is mapped there; null
// `pages` unmaps. Returns `address`, or null if a page or the host fails.
void* XMemMapPhysicalPages(void* address, usize n, const usize* pages);
// One page at each address; null `pages`, or a page number 0, unmaps.
i32 XMemMapPhysicalPagesScatter(void* const* addresses, usize n, const usize* pages);

// The oldest layout we know; newer titles pass other flag values and read
// the same leading fields.
struct WorkingSet {
  usize title_limit;
  usize title_used;
  usize tools_limit;
  usize tools_used;
  u32 stack_used;
  u32 physical_pages;
  usize gpu_optimal_limit;
  usize gpu_optimal_used;
  usize tools_gpu_optimal_limit;
  usize tools_gpu_optimal_used;
  u32 kernel_pool_used;
  u32 kernel_pool_limit;
};
static_assert(sizeof(WorkingSet) == 0x50);

i32 XMemGetWorkingSetStatistics(u32 which, WorkingSet* out);
// Hands title memory (standard, in 2 MiB pages) to the system.
i32 XMemTransferMemory(u32 kind, usize size);

// What the GPU layer asks with (the Rust's `regions::mapped_pages_from`
// callback, as `GpuHooks::MappedPages`): each 64 KiB page of `[from, to)` a
// view shows now is pushed as (address, section, place). False, with
// nothing pushed, while a mapping call holds the table.
bool mapped_pages_c(uptr from, uptr to, void* ctx, void (*push)(void* ctx, uptr at, uptr section, uptr place));

[[nodiscard]] HleModule module();

namespace detail {

// The addresses XMem `flags` allow, first and last.
[[nodiscard]] std::pair<usize, usize> address_range(u64 flags) noexcept;
// Size and alignment of the block behind an XMemAllocDefault of `size`
// (the alignment holds our header); false on overflow.
[[nodiscard]] bool layout(usize size, u64 attributes, usize* block, usize* align) noexcept;

// Placeholders known to cover exactly `[start, start + len)`, by start.
struct Placeholders {
  std::map<usize, usize> known;
  [[nodiscard]] bool exact(usize base, usize len) const;
  void forget(usize base, usize len);
  void one(usize base, usize len);
  void split(usize base, usize len);
};

// Each 64 KiB page of `[from, to)` a view shows now: its address, and the
// physical page it shows as (section, place). False, with nothing listed,
// while a mapping call holds the table.
[[nodiscard]] bool mapped_pages(usize from, usize to, std::vector<std::pair<usize, std::pair<usize, usize>>>& out);

}  // namespace detail

}  // namespace larp::hle::xmem
