// Port of apps/larp hooks.rs (see hooks.h). The title's lines stay in the
// title's order; each replacement's comment names the title function it
// stands for.
//
// Not here: the diagnostics-only hooks of the Rust (the mip counts, the
// speech lines, the watched rings' lock, the settings manager's update
// count), and the render phases' zones, which exist only in a build that is
// a profiler's client (`render_phases` returns at once, as the Rust's does
// without one).
#include "hooks.h"

#include <intrin.h>

#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <mutex>

#include "larp/hle/modules/dstorage.h"
#include "larp/hle/modules/xmem.h"
#include "larp/hle/rainrange.h"
#include "larp/loader/tls.h"
#include "title.h"

namespace larp::app::title_hooks {

namespace {

using game::hooks::Function;
using title::address_of;
using title::detour_at;
using title::fn;
using title::get;
using title::put;
using title::replace_at;
using title::same;
using title::say;
using title::why;

const game::hooks::Hooks* table(std::string_view blake3_hex) noexcept { return game::hooks::hooks(blake3_hex); }

// ------------------------------------------------------------ capacities

// The write-combined heap's size given to the title in place of the
// console's: the most its allocator's u32 offsets hold, on the heap's 2 MiB
// pages.
constexpr u64 kWcHeap = 0xF000'0000;
// The alias pool's pages given to the title in place of the console's
// (2 GiB): the title turns the count into bytes in 32 bits.
constexpr u32 kAliasPages = 0x8000;

// `xmem_extheap_alloc_vfn` and `xmem_extheap_free_vfn` as they were.
std::atomic<uptr> g_wc_heap_alloc{0};
std::atomic<uptr> g_wc_heap_free{0};

// In place of `xmem_extheap_alloc_vfn(allocator, size, align)`: the function
// as it was, then the pages of what it handed out are committed if the
// allocator is the write-combined heap's (larp_gpu::wcdemand).
u64 wc_heap_alloc(u64 allocator, u64 size, u64 align) {
  const u64 at = fn<u64 (*)(u64, u64, u64)>(g_wc_heap_alloc.load(std::memory_order_acquire))(allocator, size, align);
  layer::wcdemand_allocated(allocator, at, size);
  return at;
}

// In place of `xmem_extheap_free_vfn(allocator, address)`: the pages only
// this allocation holds are given back, then the function as it was.
u64 wc_heap_free(u64 allocator, u64 at) {
  layer::wcdemand_freeing(allocator, at);
  return fn<u64 (*)(u64, u64)>(g_wc_heap_free.load(std::memory_order_acquire))(allocator, at);
}

SettingsCalls g_settings;

std::array<game::Tuple3<usize, u8, u32>, 2> g_budget_sites{};
uptr g_budget_base = 0;

std::array<u8, 5> imm32(u8 opcode, u32 n) noexcept {
  std::array<u8, 5> code{opcode, 0, 0, 0, 0};
  std::memcpy(code.data() + 1, &n, 4);
  return code;
}

// The back-buffer block's budget patched for a `w` x `h` output, once a run.
void patch_backbuffer_budget(u32 w, u32 h) {
  static std::atomic<bool> done{false};
  const std::optional<u32> size = backbuffer_budget_for(w, h);
  if (!size) return;
  if (done.exchange(true, std::memory_order_acq_rel)) return;
  usize patched = 0;
  for (const auto& [rva, opcode, stock] : g_budget_sites) {
    // The table is for this exact image; the stock bytes are compared before
    // the write; the back buffers' creation, the only code that runs these,
    // has not run yet.
    if (const auto r = detour::patch(g_budget_base + rva, imm32(opcode, stock), imm32(opcode, *size)); r) {
      ++patched;
    } else {
      say(Level::Warn, "hook: back-buffer budget at title+{:#x} not patched: {}", rva, why(r.error()));
    }
  }
  say(Level::Info,
      "hook: back-buffer block of {:#x} bytes for a {}x{} output (the UI plane at 4K), {} of 2 budgets patched", *size,
      w, h, patched);
}

// The budget of the block the title's back buffers are carved from, sized
// for this run's output where it is not 4K. `tex_backbuffers_create_q` hands
// a budget by console class to an allocation hook, which takes one block of
// that size and carves every back buffer from it; the title then breaks
// unless under 2 MiB of the block is left. So the budget is the use rounded
// up to 2 MiB, not a most. Patched now where the run's size is known (the
// environment), else at the title's first settings apply, which names it
// and comes before the device is made.
void backbuffer_budget(const game::hooks::Capacities& c, uptr base) {
  g_budget_sites = c.backbuffer_budget;
  g_budget_base = base;
  if (g_settings.output_size != nullptr) {
    if (const auto size = g_settings.output_size()) patch_backbuffer_budget(size->first, size->second);
  }
  if (g_settings.on_output != nullptr) g_settings.on_output(&patch_backbuffer_budget);
}

// ------------------------------------------------------- streamed chunks

// The title's functions as they were, for the detours below, and where its
// globals for the pager's windows are.
std::atomic<uptr> g_release{0};
std::atomic<uptr> g_release_map{0};
std::array<std::atomic<uptr>, 3> g_vertex_fills{};
std::array<std::atomic<uptr>, 3> g_window_globals{};

// The pager's windows as the title's globals hold them now.
layer::Windows pager_windows() noexcept {
  const auto read = [](usize i) {
    return *reinterpret_cast<const volatile uptr*>(g_window_globals[i].load(std::memory_order_relaxed));
  };
  return {.cpu = read(0), .size = read(1), .gpu = read(2)};
}

// In place of `xmem_pager_writeback_ranges_if_unaliased_q(map)`, with the
// layer's allocator in the pager's place: the map's physical chunks are
// final. The title's function does nothing else on a console with a GPU.
void chunks_placed(const u8* map) {
  const std::vector<std::pair<uptr, usize>> chunks = physical_chunks(map);
  layer::streamed_placed(pager_windows(), chunks);
}

// In place of `xmem_stream_free_single_chunk_q(address, size, is_physical)`:
// a physical chunk stops being final, then the function gives it back.
u64 chunk_released(u64 address, u64 size, u64 is_physical) {
  // A byte, in the low byte of its register.
  if ((is_physical & 0xff) != 0) layer::streamed_released(pager_windows(), address, size, false);
  return fn<u64 (*)(u64, u64, u64)>(g_release.load(std::memory_order_acquire))(address, size, is_physical);
}

// In place of `xmem_resource_map_release_q(manager, map)`: the map's
// physical chunks that go back other than through
// `xmem_stream_free_single_chunk_q` (under 0x801 bytes, to the tiny slab;
// all of a map with a page count at +2) stop being final, then the function
// releases the map.
u64 map_released(uptr manager, const u8* map) {
  const bool whole = get<u16>(reinterpret_cast<uptr>(map) + 2) != 0;
  const std::vector<std::pair<uptr, usize>> chunks = physical_chunks(map);
  const layer::Windows windows = pager_windows();
  for (const auto& [address, size] : chunks)
    if (address != 0 && (whole || size < 0x801)) layer::streamed_released(windows, address, size, true);
  return fn<u64 (*)(uptr, const u8*)>(g_release_map.load(std::memory_order_acquire))(manager, map);
}

// In place of one of the three functions that write the vertices of a
// vertex-buffer editor copy (`fn(owner, ...)`): the function itself, then
// the bytes of the vertex buffer of the copy the owner now shows are final.
// The buffer has no resource of the API, so its range is read from the
// title's buffer object.
template <usize N>
u64 vertex_copy_filled(u64 owner, u64 b, u64 c, u64 d) {
  const u64 result =
      fn<u64 (*)(u64, u64, u64, u64)>(g_vertex_fills[N].load(std::memory_order_acquire))(owner, b, c, d);
  // The owner's current copy at +32 (null if none was made), the copy's
  // vertex buffer object at +32 (null if its creation failed).
  const uptr copy = get<uptr>(owner + 32);
  const uptr buffer = copy == 0 ? 0 : get<uptr>(copy + 32);
  uptr memory = 0;
  usize len = 0;
  if (buffer != 0) {
    const layer::Resource r = resource_at(reinterpret_cast<const u8*>(buffer));
    memory = r.memory;
    len = r.len;
  }
  layer::streamed_filled(pager_windows(), memory, len);
  return result;
}

// ------------------------------------------------------ the stream pager

// Where the title keeps what the replacements of its pager read.
struct PagerGlobals {
  uptr window_a = 0, window_size = 0, window_b = 0;
  uptr prereserved = 0, prereserved_size = 0;
  game::hooks::ReadbackCalls readback{};
  uptr base = 0;
};
PagerGlobals g_pager;

// In place of `xmem_pager_init(window_size, pool_size)`: the arena of the
// layer's allocator, of the window's size (the prereserved window's, which
// overrides the argument as in the title's code), in the title's window's
// address range (XMem flags 0x21), published as both windows; no pool, no
// pool view, no queue. Beside it the range of the pieces' addresses, of the
// same size: reserved, never backed. 0 if the windows are set already, or
// the arena cannot be reserved (said).
u64 pager_init(u64 window_size, u64 /*pool_size*/) {
  const PagerGlobals& g = g_pager;
  const auto read = [](uptr at) { return *reinterpret_cast<const volatile u64*>(at); };
  if (read(g.window_a) != 0) return 0;
  const u64 pre = read(g.prereserved);
  const u64 pre_size = read(g.prereserved_size);
  const usize size = pre != 0 && pre_size != 0 ? pre_size : window_size;
  constexpr u32 kMemReserve = 0x2000;
  constexpr u32 kPageReadWrite = 4;
  void* const arena = hle::xmem::XMemVirtualAlloc(nullptr, size, kMemReserve, 0x21, kPageReadWrite);
  if (arena == nullptr) {
    layer::pager_not_reserved(size);
    return 0;
  }
  layer::pager_open(reinterpret_cast<uptr>(arena), size);
  void* const pieces = hle::xmem::XMemVirtualAlloc(nullptr, size, kMemReserve, 0x21, kPageReadWrite);
  if (pieces == nullptr) {
    layer::pieces_not_reserved(size);
  } else {
    layer::pieces_open(reinterpret_cast<uptr>(pieces), size);
  }
  // No title thread reads them before the init returns.
  *reinterpret_cast<volatile u64*>(g.window_size) = size;
  *reinterpret_cast<volatile u64*>(g.window_b) = reinterpret_cast<u64>(arena);
  *reinterpret_cast<volatile u64*>(g.window_a) = reinterpret_cast<u64>(arena);
  return 1;
}

// In place of `xmem_pager_alloc_resource_map(cmds, map)`.
u64 pager_alloc_map(uptr /*cmds*/, u8* map) { return layer::pager_alloc_map(map) ? 1 : 0; }

// In place of `xmem_pager_free_resource_map(cmds, map)`.
void pager_free_map(uptr /*cmds*/, u8* map) { layer::pager_free_map(map); }

// In place of `xmem_pager_span_encode(address, size)`: no span of pool
// pages, so every read names its destination by address.
u64 pager_span_encode(u64 /*address*/, u64 /*size*/) { return 0; }

// In place of `xmem_readback_item_alloc_dest_q(item)`: it sizes the item and
// says where the CPU reads the texture, as the title's does with three
// differences. The copy into a block of the general heap is made whenever
// `tex_readback_copy_wanted_q` says so (the title's test that window A is
// not window B is gone); the texture's address is taken as it is; and an
// item over a texture the card writes reads a block of the layer's.
//
// The item (`rage_tex_readback_item`): +8 its descriptor (width +8, height
// +0xA, depth +0xC, dimension +0xE, format +0xF), +0x18 the CPU's source,
// +0x24 the size, +0x30 the texture, +0x38 the getter, +0x40 the mip, +0x48
// the kind, +0x50 the copy's destination, +0x58 the row pitch. The texture
// (`rage_gpu_resource`): +8 the count, +0xC the stride (low 12 bits), +0xE
// the bind flags, +0x10 the memory flags, +0x18 the memory, +0x20 the
// resource, +0x30 the attribute list, +0x38 its descriptor.
u64 readback_dest(u8* item_ptr) {
  const PagerGlobals& g = g_pager;
  const game::hooks::ReadbackCalls& calls = g.readback;
  const uptr item = reinterpret_cast<uptr>(item_ptr);
  const auto substitute = fn<u32 (*)(u32)>(g.base + calls.substitute);
  const auto blocks = fn<u32 (*)(u32, u32, u32)>(g.base + calls.blocks);
  const auto bits = fn<u32 (*)(u32)>(g.base + calls.bits);
  const auto getter = fn<uptr (*)(u8*)>(g.base + calls.getter);
  const auto set_getter = fn<void (*)(u8*, uptr)>(g.base + calls.set_getter);
  const auto copy_wanted = fn<u64 (*)(uptr, u8)>(g.base + calls.copy_wanted);
  const auto new16 = fn<u64 (*)(u64)>(g.base + calls.new16);
  const auto plain_size = fn<u32 (*)(u8*)>(g.base + calls.plain_size);

  u32 format = get<u8>(item + 0xF);
  if ((format <= 0x37 && ((0x0080'0100'0010'0000ull >> format) & 1) != 0) || format == 0x76) {
    format = substitute(format);
    put<u8>(item + 0xF, static_cast<u8>(format));
  }
  const uptr texture = get<uptr>(item + 0x30);
  // Block-compressed formats: a row of blocks is four rows of pixels.
  const bool bc = static_cast<u8>(format - 0x46) < 0xF || static_cast<u8>(format - 0x5E) < 6 ||
                  static_cast<u8>(format - 0x79) < 4;
  const u32 shift = bc ? 2 : 0;
  const u32 width = blocks(get<u16>(item + 8), format, 0);
  const u32 height = blocks(get<u16>(item + 0xA), format, 0);
  // Bits times width, in bytes (per row of blocks for a compressed format),
  // on 256 bytes, at least 256.
  const u32 row = (((bits(format) * width) >> ((shift ^ 3) & 31)) + 0xFF) & 0xFFFF'FF00;
  const u32 pitch = row >= 0x101 ? row : 0x100;
  put<u32>(item + 0x58, pitch);
  const u32 depth = get<u8>(item + 0xE) == 3 ? get<u16>(item + 0xC) : 1;
  put<u32>(item + 0x24, depth * height * (pitch >> shift));
  put<u64>(item + 0x50, 0);
  // A texture the card writes: the item reads a block of the layer's
  // holding the item's level, rows in order at the item's pitch, through
  // the layout of the item's description in the plain layout: swizzle mode
  // (byte 8) 0 and flags byte 0xC without 0x10.
  const uptr resource = get<uptr>(texture + 0x20);
  if (copyback::card_written(resource)) {
    u64 block[4] = {};
    u8* const b = reinterpret_cast<u8*>(block);
    std::memcpy(b, reinterpret_cast<const void*>(item + 8), 14);
    b[8] = 0;
    b[0xC] = static_cast<u8>(b[0xC] & ~0x10);
    b[0xE] = get<u8>(texture + 0x10) & 3;
    put<u32>(reinterpret_cast<uptr>(b) + 0x18, get<u16>(texture + 0xE));
    b[0x1C] = get<u8>(item + 0x48);
    const uptr layout = getter(b);
    set_getter(item_ptr, layout);
    return copyback::item_block(item, resource, layout);
  }
  // The getter's block: the texture's descriptor (its first 14 bytes), the
  // memory flags' low two bits, the item's mip (eight bytes), the bind
  // flags, the kind. The title leaves byte 15 and the last three as its
  // stack held them; here they are 0.
  u64 block[4] = {};
  u8* const b = reinterpret_cast<u8*>(block);
  const uptr ba = reinterpret_cast<uptr>(b);
  put<u64>(ba, get<u64>(texture + 0x38));
  put<u64>(ba + 6, get<u64>(texture + 0x3E));
  b[0xE] = get<u8>(texture + 0x10) & 3;
  put<u64>(ba + 0x10, get<u64>(item + 0x40));
  put<u32>(ba + 0x18, get<u16>(texture + 0xE));
  b[0x1C] = get<u8>(item + 0x48);
  set_getter(item_ptr, getter(b));
  u64 memory = get<u64>(texture + 0x18);
  if (memory == 0) {
    // The resource's GPU address (its vtable's +88).
    const uptr object = get<uptr>(texture + 0x20);
    memory = fn<u64 (*)(uptr)>(get<uptr>(get<uptr>(object) + 88))(object);
  }
  const u32 bytes = static_cast<u32>(get<u16>(texture + 0xC) & 0xFFF) * get<u32>(texture + 8);
  if (copy_wanted(get<uptr>(texture + 0x30), get<u8>(texture + 0x44)) != 0) {
    memory = new16(bytes);
    put<u64>(item + 0x50, memory);
  }
  put<u64>(item + 0x18, memory);
  const u32 size = bytes != 0 ? bytes : plain_size(item_ptr + 8);
  put<u32>(item + 0x24, size);
  return size;
}

// --------------------------------------------------- frames and pipelines

// `frame_render_phases_create` as it was.
std::atomic<uptr> g_phases_create{0};

// In place of `frame_render_phases_create()`: the function, which ends with
// the title's own wait for all its pipeline jobs, then the layer's wait for
// the host pipelines of what it created.
u64 phases_created() {
  const u64 result = fn<u64 (*)()>(g_phases_create.load(std::memory_order_acquire))();
  layer::wait_until_all_made();
  return result;
}

// `frame_game_state_ingame_tick_q` as it was.
std::atomic<uptr> g_ingame_tick{0};

// In place of `frame_game_state_ingame_tick_q(state)`: the function, between
// the driver's sleep with the start of a frame's simulation and that
// simulation's end (larp_gpu::reflex).
uptr ingame_ticking(uptr state) {
  layer::reflex_tick_begin();
  const uptr result = fn<uptr (*)(uptr)>(g_ingame_tick.load(std::memory_order_acquire))(state);
  layer::reflex_tick_end();
  return result;
}

// `frame_post_frame_token` as it was.
std::atomic<uptr> g_post_frame_token{0};

// In place of `frame_post_frame_token(token)`, which the render thread calls
// as it begins a frame: the frame takes its number, a change of upscaler not
// yet taken asks for the title's frame reset, then the function, which posts
// the item the submit thread runs.
u64 frame_token_posting(u64 token) {
  layer::reflex_frame_posted(token);
  layer::dlss_render_frame_begins();
  return fn<u64 (*)(u64)>(g_post_frame_token.load(std::memory_order_acquire))(token);
}

// ---------------------------------------------------------- global tables

// The two functions that bind a global block's shared table, as they were;
// where the title's byte per block is and how many blocks there are; the
// lock one thread holds while a block's table is rewritten; first binds that
// took the lock, and those of them that found another thread holding it.
std::array<std::atomic<uptr>, 2> g_global_table_binds{};
std::array<std::atomic<uptr>, 2> g_global_table_written{};
std::mutex g_global_table_lock;
std::array<std::atomic<u64>, 2> g_global_table_counts{};
// This thread is inside a bind that holds the lock (a block's setter may
// bind another block).
thread_local bool t_global_table_inside = false;

// In place of `desc_global_table_bind_gfx_q(context, block)` and
// `desc_global_table_bind_compute_q(context, block)`: the function, with one
// thread at a time in it while the block's byte says its table is not
// written this frame. The first thread rewrites the table and sets the byte;
// the others wait, find the byte set and bind the address alone, so no
// thread rewrites a table that another already records draws from. A bind
// that finds the byte set takes no lock: the byte is set after the last
// entry is written.
//
// The title takes no lock here: two threads that find the byte clear both
// rewrite the table, and a rewrite first writes the entry of the render
// slot's state as the null view and then puts a view of a fresh copy there.
// The console's card reads the entries when the lists run, after every
// rewrite; the layer reads them as each draw is recorded, where a draw on
// one thread met another thread's rewrite and read that entry as null for
// one frame.
template <usize N>
u64 global_table_bound(u64 context, u64 block) {
  const auto original = fn<u64 (*)(u64, u64)>(g_global_table_binds[N].load(std::memory_order_acquire));
  const usize index = static_cast<u32>(block);
  const bool written =
      index < g_global_table_written[1].load(std::memory_order_relaxed) &&
      (*reinterpret_cast<const volatile u8*>(g_global_table_written[0].load(std::memory_order_relaxed) + index) & 1) !=
          0;
  if (written || t_global_table_inside) return original(context, block);
  std::unique_lock held(g_global_table_lock, std::try_to_lock);
  if (!held.owns_lock()) {
    const u64 waited = g_global_table_counts[1].fetch_add(1, std::memory_order_relaxed) + 1;
    if (std::has_single_bit(waited)) {
      say(Level::Debug,
          "global tables: a frame's first bind found another thread in one {} times so far, of {} first binds", waited,
          g_global_table_counts[0].load(std::memory_order_relaxed) + 1);
    }
    held.lock();
  }
  g_global_table_counts[0].fetch_add(1, std::memory_order_relaxed);
  t_global_table_inside = true;
  const u64 result = original(context, block);
  t_global_table_inside = false;
  return result;
}

// The two fill functions as they were (graphics, async compute).
std::array<std::atomic<uptr>, 2> g_table_fills{};

// In place of a descriptor table fill `fn(binding block, layout, table)`:
// the function fills the table, then the layer is told the table and its
// layout, for the bind that follows on this thread (larp_gpu::tablefill).
template <usize N>
u64 table_filled(u64 block, u64 layout, u64 table_at) {
  const u64 result =
      fn<u64 (*)(u64, u64, u64)>(g_table_fills[N].load(std::memory_order_acquire))(block, layout, table_at);
  layer::tablefill_filled(table_at, layout);
  return result;
}

// -------------------------------------------------- write-combined heap

// The title's functions as they were, for the write-combined heap's detours.
std::atomic<uptr> g_tex_unlock{0};
std::atomic<uptr> g_release_parts{0};
std::atomic<uptr> g_ring_fill{0};
std::atomic<uptr> g_buffer_release{0};
// The functions that make rings whose members are taken, as they were.
std::array<std::atomic<uptr>, 4> g_taken_rings{};
// The functions that make rings whose members are buffer objects, as they were.
std::array<std::atomic<uptr>, 1> g_object_rings{};

// In place of `tex_unlock(lock)`: the end of the write window is told, then
// the function runs with the lock's mode left for the Unmap it makes (the
// texture events take it there: `tex_lock` never passes the mode to the
// API), and the mode is taken back after it.
u64 tex_unlocking(u8* lock) {
  const layer::Lock l = lock_at(lock);
  layer::wcheap_unlocking(l);
  layer::texevents_unlocking(l.mode);
  const u64 result = fn<u64 (*)(u8*)>(g_tex_unlock.load(std::memory_order_acquire))(lock);
  layer::texevents_unlocking(std::nullopt);
  return result;
}

// In place of `gbuf_release(buffer)`: a buffer on borrowed memory is told
// released (one that owns its memory is told by `gbuf_release_parts`, which
// this calls) and a buffer over streamed memory ended, its piece with it
// (this is where the title ends a buffer object's resource, from every
// class's destructor and for an object it makes again); then the function.
u64 buffer_released(const u8* buffer) {
  const layer::Resource resource = resource_at(buffer);
  layer::pieces_ended(reinterpret_cast<uptr>(buffer), resource.memory);
  layer::wcheap_buffer_releasing(resource);
  return fn<u64 (*)(const u8*)>(g_buffer_release.load(std::memory_order_acquire))(buffer);
}

// In place of `gbuf_ring_fill(ring, flags, factory) -> bool`: the buffers
// created while it runs on this thread are ring members.
u64 ring_filled(u8* ring, u32 flags, const u8* factory) {
  layer::wcheap_ring_filling(true);
  const u64 result =
      fn<u64 (*)(u8*, u32, const u8*)>(g_ring_fill.load(std::memory_order_acquire))(ring, flags, factory);
  layer::wcheap_ring_filling(false);
  return result;
}

// In place of function `N` of those that make rings whose members are taken
// (at most three arguments; the four argument registers are passed as
// found): the ring members made while it runs on this thread are the GPU's.
template <usize N>
u64 taken_rings_made(u64 a, u64 b, u64 c, u64 d) {
  layer::wcheap_taken_rings_making(true);
  const u64 result = fn<u64 (*)(u64, u64, u64, u64)>(g_taken_rings[N].load(std::memory_order_acquire))(a, b, c, d);
  layer::wcheap_taken_rings_making(false);
  return result;
}

// In place of function `N` of those that make rings whose members are
// buffer objects despite their bind: the ring members made while it runs on
// this thread are in the CPU-written class.
template <usize N>
u64 object_rings_made(u64 a, u64 b, u64 c, u64 d) {
  layer::wcheap_object_rings_making(true);
  const u64 result = fn<u64 (*)(u64, u64, u64, u64)>(g_object_rings[N].load(std::memory_order_acquire))(a, b, c, d);
  layer::wcheap_object_rings_making(false);
  return result;
}

// In place of `gbuf_release_parts(parts)`: the buffer's memory is told
// released, then the function gives it back.
u64 buffer_parts_released(const u8* parts) {
  const uptr p = reinterpret_cast<uptr>(parts);
  layer::wcheap_released(get<u64>(p + 0x18), get<u8>(p + 0x10));
  return fn<u64 (*)(const u8*)>(g_release_parts.load(std::memory_order_acquire))(parts);
}

// ------------------------------------------------------------ the upscaler

// The title's upscaler pick as it was, and where its caps are.
std::atomic<uptr> g_pick_mode{0};
std::atomic<uptr> g_upscaler_caps{0};

// In place of `frame_upscaler_pick_mode() -> u32`: the function itself, then
// where it picked the title's own upscaler (6) on a device that is not a
// Series S, FidelityFX (7) under the same condition on the caps as its
// Series S branch (0x40), read after the call (it fills them on first use),
// while the settings have DLSS or FSR as the title last took them.
u32 upscaler_mode_picked() {
  const u32 picked = fn<u32 (*)()>(g_pick_mode.load(std::memory_order_acquire))();
  const u8 caps = *reinterpret_cast<const volatile u8*>(g_upscaler_caps.load(std::memory_order_relaxed));
  const u32 answered = picked == 6 && (caps & 0x40) != 0 && layer::dlss_answers() ? 7 : picked;
  layer::dlss_mode_picked(picked, answered);
  return answered;
}

// The title's viewport records, as addresses (`camera_source`).
struct ViewportsAt {
  game::hooks::Viewports v{};
  uptr base = 0;
  u32 tls_index = 0;
  bool set = false;
};
ViewportsAt g_viewports;

// The camera of the frame the calling thread draws, from the title's
// viewport record: the one `pass_postfx_chain_q` takes its upscaler's planes
// and field of view from, picked as it picks it (by the thread's flags).
// For frame generation, which checks it against the dispatch.
bool camera(layer::Camera* out) {
  const ViewportsAt& at = g_viewports;
  if (!at.set) return false;
  const game::hooks::Viewports& v = at.v;
  const uptr array = static_cast<uptr>(__readgsqword(0x58));
  if (array == 0) return false;
  const uptr block = get<uptr>(array + 8 * uptr{at.tls_index});
  if (block == 0) return false;
  const u32 flags = get<u32>(block + v.thread_flags);
  const i32 index =
      *reinterpret_cast<const volatile i32*>(at.base + v.index[(flags & v.thread_mask) != 0 ? 1 : 0]);
  if (index < 0 || index >= 16) return false;
  const uptr record = at.base + v.table + static_cast<usize>(index) * v.record;
  std::memcpy(out->matrix, reinterpret_cast<const void*>(record + v.camera), sizeof out->matrix);
  float perspective[4];
  std::memcpy(perspective, reinterpret_cast<const void*>(record + v.perspective), sizeof perspective);
  out->near_plane = perspective[0];
  out->far_plane = perspective[1];
  out->fov_degrees = perspective[2];
  out->aspect = perspective[3];
  return true;
}

// The FidelityFX object's render size as it was.
std::atomic<uptr> g_fsr_render_size{0};
// The frame reset's callback that sets the sizes, as it was.
std::atomic<uptr> g_reset_sizes{0};

// In place of `frame_reset_cb_output_render_size()`: what the settings ask
// of the upscaler is taken, then the function itself, which asks the
// upscaler's pick and render size, as does every callback of the reset
// after it.
void reset_sizes() {
  layer::dlss_resetting();
  fn<void (*)()>(g_reset_sizes.load(std::memory_order_acquire))();
}

// In place of `frame_upscaler_fsr_render_size`: the function itself, then a
// render size of ours over its results. On a device that is not a Series S
// the function gives the output size, which no state of the title renders
// at and whose render targets the title's write-combined heap has no room
// for. The render size on the path DLSS or FSR answers is the part of the
// output size the settings ask for, on the title's grid.
i32 fsr_render_size(uptr fsr, i32* width, i32* height, i32 out_width, i32 out_height) {
  fn<i32 (*)(uptr, i32*, i32*, i32, i32)>(g_fsr_render_size.load(std::memory_order_acquire))(fsr, width, height,
                                                                                            out_width, out_height);
  const auto [w, h] = layer::dlss_render_size(out_width, out_height);
  *width = w;
  *height = h;
  return h;
}

// `xmem_alloc_wc_256_or_break` and `xmem_free_bvh` as they were.
std::atomic<uptr> g_bvh_alloc{0};
std::atomic<uptr> g_bvh_free{0};

u64 bvh_alloc_as_it_was(void* /*ctx*/, u64 size) {
  return fn<u64 (*)(u64)>(g_bvh_alloc.load(std::memory_order_acquire))(size);
}

// In place of `xmem_alloc_wc_256_or_break(size)`: a host buffer's card
// address (larp_gpu::bvh::structure_block), or what the function as it was
// makes, a block of the write-combined heap.
u64 bvh_alloc(u64 size) { return layer::bvh_structure_block(size, nullptr, &bvh_alloc_as_it_was); }

// In place of `xmem_free_bvh(memory)`: the layer ends what it holds at the
// address, then the function as it was gives the memory back unless it was
// a buffer of the layer's. The function returns nothing, so 0 stands for it
// when it does not run.
u64 bvh_freed(u64 memory) {
  if (!layer::bvh_structure_freed(memory)) return 0;
  return fn<u64 (*)(u64)>(g_bvh_free.load(std::memory_order_acquire))(memory);
}

// -------------------------------------------------------------- view slots

// `desc_view_pool_free` as it was.
std::atomic<uptr> g_view_pool_free{0};

// In place of `desc_view_pool_free(slot)`: the layer is told that the slot
// is no texture's any more; the slot's record is made to read as no view
// and the slot is held back from the title's pool until no list in flight
// can name it, when the function as it was pushes it (larp_gpu::slotfree);
// then the layer is told that the slot holds no view. The function's `rax`
// was its compare-and-exchange's leftover, which no caller reads.
u64 view_pool_freed(u64 slot) {
  layer::view_slot_freeing(slot);
  layer::slotfree_defer(slot);
  // Without a layer nothing pushes the slot later.
  if (!layer::kPresent) fn<u64 (*)(u64)>(g_view_pool_free.load(std::memory_order_acquire))(slot);
  layer::view_slot_freed(slot);
  return 0;
}

// In place of `tex_stream_band_from_thresholds(d2, thresholds, n, scale)`:
// the title's band less the levels the texture detail asks for.
u32 stream_band(float d2, const float* thresholds, u32 n, float scale) {
  return stream_band_of(d2, thresholds, n, scale, layer::cardmem_texture_drop());
}

// ---------------------------------------------------------------- settings

// `frame_settings_mgr_apply` and `frame_settings_mgr_needs_update` as they were.
std::atomic<uptr> g_settings_apply{0};
std::atomic<uptr> g_settings_ask{0};

// In place of `frame_settings_mgr_apply(manager, settings, flag)`: the
// layer's settings go into the block, then the function applies it. Every
// reader of the settings reads them from the block this makes current.
u64 settings_applied(uptr manager, uptr settings_block, u32 flag) {
  if (g_settings.applying != nullptr) g_settings.applying(reinterpret_cast<u8*>(settings_block));
  return fn<u64 (*)(uptr, uptr, u32)>(g_settings_apply.load(std::memory_order_acquire))(manager, settings_block, flag);
}

// In place of `frame_settings_mgr_needs_update(manager)`, the condition of
// the update's node: a change of the layer's settings that takes effect in
// this run goes to the manager's set first, then the condition answers with
// what the set left pending. One argument in rcx; `al` returned.
u64 settings_asked(uptr manager) {
  if (g_settings.asking != nullptr) g_settings.asking(manager);
  return fn<u64 (*)(uptr)>(g_settings_ask.load(std::memory_order_acquire))(manager);
}

// `pass_rain_collision_render_prepare_q` as it was.
std::atomic<uptr> g_rain_prepare{0};

// In place of `pass_rain_collision_render_prepare_q(phase)`: the function
// copies the phase's view for its depth draws, then the layer copies the
// height range that goes with that view (hle::rainrange).
u64 rain_collision_prepared(uptr phase) {
  const u64 result = fn<u64 (*)(uptr)>(g_rain_prepare.load(std::memory_order_acquire))(phase);
  hle::rainrange::prepared(phase);
  return result;
}

// In place of `pass_rain_collision_phase_get()` at the height map build's
// two calls: the load after each reads the copy's top or bottom.
uptr rain_height_range_read() { return hle::rainrange::read(); }

// ------------------------------------------------------------ video planes

// `tex_bink_writeback_frame_planes` as it was, and where its player's fields are.
std::atomic<uptr> g_writeback{0};
game::hooks::VideoPlanes g_video{};

// In place of `tex_bink_writeback_frame_planes(player)`: the function itself
// (it only writes cache lines back), then, as it decides, the present planes
// of the set just decoded are told to the texture events with their
// window-A pointers, or why it did nothing. Wrapped: one argument in rcx;
// the other argument registers are passed on as they come.
u64 planes_written_back(u64 player, u64 b, u64 c, u64 d) {
  const u64 result = fn<u64 (*)(u64, u64, u64, u64)>(g_writeback.load(std::memory_order_acquire))(player, b, c, d);
  const game::hooks::VideoPlanes& v = g_video;
  if (player == 0) return result;
  if (get<u8>(player + v.no_textures_at) != 0) {
    layer::texevents_video_skipped(layer::VideoSkip::NoTextures);
    return result;
  }
  if (get<u8>(player + v.state_at) != v.playing) {
    layer::texevents_video_skipped(layer::VideoSkip::NotPlaying);
    return result;
  }
  const u32 set = get<u32>(player + v.set_at);
  if (set >= v.sets) {
    layer::texevents_video_skipped(layer::VideoSkip::SetIndex);
    return result;
  }
  std::array<layer::VideoPlane, 8> present{};
  usize count = 0;
  for (u32 plane = 0; plane < v.planes && count < present.size(); ++plane) {
    // The set's planes, 16 bytes each.
    const uptr at = player + v.sets_at + v.set_stride * set + v.plane_stride * plane;
    const u64 buffer = get<u64>(at);
    const u32 allocate = get<u32>(at + 8);
    if (allocate != 0 && buffer != 0) present[count++] = {.at = buffer, .plane = plane};
  }
  layer::texevents_video_written(pager_windows(), player, set, std::span(present.data(), count));
  return result;
}

}  // namespace

// ------------------------------------------------------------------ shared

void set_settings_calls(const SettingsCalls& calls) noexcept { g_settings = calls; }

layer::Resource resource_at(const u8* resource) noexcept {
  const uptr r = reinterpret_cast<uptr>(resource);
  const usize count = get<u32>(r + 8);
  const usize stride = get<u16>(r + 0xC) & 0xFFF;
  return {.mem_flags = get<u16>(r + 0x10),
          .bind = get<u16>(r + 0xE),
          .memory = static_cast<uptr>(get<u64>(r + 0x18)),
          .len = count * stride};
}

layer::Lock lock_at(const u8* lock) noexcept {
  const uptr l = reinterpret_cast<uptr>(lock);
  const u8* const resource = reinterpret_cast<const u8*>(get<u64>(l + 0x30));
  layer::Lock out{.ptr = static_cast<uptr>(get<u64>(l)), .size = get<u32>(l + 0x18), .mode = get<u8>(l + 0x3C), .resource = {}};
  if (resource != nullptr) out.resource = resource_at(resource);
  return out;
}

// The title's code reads its block as slot 0 of the thread's TLS array (it
// was built as the process's executable); the loader maps the title as a
// library with a TLS index of its own and redirects those loads, so code of
// ours that does what a title function does takes the block from that
// index. Slot 0 is another module's block.
uptr title_tls_block() noexcept {
  const uptr array = static_cast<uptr>(__readgsqword(0x58));
  const usize index = tls::title_tls_index().value_or(0);
  return get<uptr>(array + index * 8);
}

std::optional<u32> backbuffer_budget_for(u32 w, u32 h) noexcept {
  if ((w == 3840 && h == 2160) || w == 0 || h == 0) return std::nullopt;
  const auto surface = [](u32 sw, u32 sh) { return u64{(sw + 127) / 128} * u64{(sh + 127) / 128} * 0x10000; };
  const u64 use = 2 * surface(3840, 2160) + 2 * surface(w, h);
  const u64 rounded = (use + 0x1F'FFFF) / 0x20'0000 * 0x20'0000;
  if (rounded > 0xFFFF'FFFFull) return std::nullopt;
  return static_cast<u32>(rounded);
}

// The physical chunks of a resource map as the title lays it out: counts of
// virtual and physical chunks at +0 and +1, chunks of 24 bytes {source,
// destination, size} from +16, the physical ones after the virtual ones.
std::vector<std::pair<uptr, usize>> physical_chunks(const u8* map) {
  const uptr m = reinterpret_cast<uptr>(map);
  const usize virtuals = map[0];
  const usize physicals = map[1];
  std::vector<std::pair<uptr, usize>> chunks;
  chunks.reserve(physicals);
  for (usize i = virtuals; i < virtuals + physicals; ++i) {
    const uptr chunk = m + 16 + 24 * i;
    chunks.emplace_back(static_cast<uptr>(get<u64>(chunk + 8)), static_cast<usize>(get<u64>(chunk + 16)));
  }
  return chunks;
}

// The title asks for a texture's levels by band, one mip level a band, 3
// the finest, from its distance against thresholds four times apart. So
// every band less k is every streamed texture asked for k levels coarser at
// every distance. The title drops the levels through its own jobs and sets
// its own views; a texture whose class has fewer levels is capped by the
// title after this, as before.
u32 stream_band_of(float d2, const float* thresholds, u32 n, float scale, u32 drop) noexcept {
  const float x = d2 * scale;
  // With none the title reads nothing (the pointer need not be one).
  u32 i = 0;
  if (n != 0) {
    while (i < n && !(thresholds[i] > x)) ++i;
  }
  const u32 band = i >= 3 ? 0 : 3 - i;
  return drop >= band ? 0 : band - drop;
}

std::optional<std::array<u8, 7>> lea_to(uptr at, std::array<u8, 3> head, uptr to) noexcept {
  const i64 disp = static_cast<i64>(to) - static_cast<i64>(at + 7);
  if (disp < INT32_MIN || disp > INT32_MAX) return std::nullopt;
  const i32 d = static_cast<i32>(disp);
  std::array<u8, 7> code{head[0], head[1], head[2], 0, 0, 0, 0};
  std::memcpy(code.data() + 3, &d, 4);
  return code;
}

// ---------------------------------------------------------------- installs

// Patches the title's constant buffer uploads to allocate on 256 bytes of
// the transient pool, if it is a build we have them for: a table's constant
// view in the fed graphics heap is then on 256 bytes of its card buffer, and
// bound where it is with no copy where no heap view reads it. Without them
// such a view is copied into the list's scratch memory.
void constant_uploads(std::string_view blake3_hex, uptr base) {
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || h->constant_alignments.empty()) {
    say(Level::Warn, "hook: none for this build (constant buffer uploads): tables' constant views are copied");
    return;
  }
  usize placed = 0;
  for (const usize rva : h->constant_alignments) {
    // `mov r8d, 10h` becomes `mov r8d, 100h`.
    static constexpr u8 kOld[] = {0x41, 0xB8, 0x10, 0, 0, 0};
    static constexpr u8 kNew[] = {0x41, 0xB8, 0, 1, 0, 0};
    if (const auto r = detour::patch(base + rva, kOld, kNew); r) {
      ++placed;
    } else {
      say(Level::Warn, "hook: constant alignment at title+{:#x} not patched: {}", rva, why(r.error()));
    }
  }
  say(Level::Debug,
      "hook: {} of {} constant buffer uploads allocate on 256 bytes of the transient pool (bound in place)", placed,
      h->constant_alignments.size());
}

// Gives the title's write-combined heap and its alias pool room past the
// console's, if it is a build we have them for. Both are sized for the
// console's memory, by the model the title sees, and the title stops at a
// break when its render targets do not fit. Here neither size is memory:
// the heap is a reservation committed as the title allocates from it
// (larp_gpu::wcdemand), and the pool's pages are a section never committed.
//
// The pool's page numbers lie in a table in the image with room for 1 GiB
// of pages, so the table moves to memory of ours near the image and the
// four instructions that address it are aimed there; without that the pool
// keeps the console's size.
void capacities(std::string_view blake3_hex, uptr base) {
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->capacities) {
    say(Level::Warn,
        "hook: none for this build (capacities): the write-combined heap and the alias pool are the console's");
    return;
  }
  const game::hooks::Capacities& c = *h->capacities;
  layer::title_wc_heap(base + c.wc_heap_allocator);
  backbuffer_budget(c, base);
  // The heap committed as it is used: both entries hooked, or the heap
  // stays the title's own commit (at the size patched below).
  struct Entry {
    const char* name;
    const Function* f;
    uptr hook;
    std::atomic<uptr>* original;
  };
  const Entry entries[] = {
      {"xmem_extheap_alloc_vfn", &c.wc_heap_alloc, address_of(&wc_heap_alloc), &g_wc_heap_alloc},
      {"xmem_extheap_free_vfn", &c.wc_heap_free, address_of(&wc_heap_free), &g_wc_heap_free},
  };
  const Entry* differs = nullptr;
  for (const Entry& e : entries)
    if (differs == nullptr && !same(base, *e.f)) differs = &e;
  if (differs != nullptr) {
    say(Level::Warn, "hook: {} at title+{:#x} is not the code the table names", differs->name, differs->f->rva);
  } else {
    // The alloc's detour goes first: alone it commits pages that are
    // committed already.
    bool placed = true;
    for (const Entry& e : entries) {
      if (const auto r = detour_at(base, *e.f, e.hook, *e.original); !r) {
        say(Level::Warn, "hook: {} at title+{:#x} not placed: {}", e.name, e.f->rva, why(r.error()));
        placed = false;
        break;
      }
    }
    if (placed) {
      layer::wcdemand_arm(base + c.wc_heap_allocator);
      say(Level::Debug, "hook: write-combined heap reserved, committed as the title allocates from it");
    }
  }
  // Every patch below replaces bytes it compares first with as many.
  usize heap = 0;
  for (const auto& [rva, size] : c.wc_heap) {
    std::array<u8, 8> old{};
    std::array<u8, 8> now{};
    std::memcpy(old.data(), &size, 8);
    std::memcpy(now.data(), &kWcHeap, 8);
    if (const auto r = detour::patch(base + rva, old, now); r) {
      ++heap;
    } else {
      say(Level::Warn, "hook: write-combined heap size at title+{:#x} not patched: {}", rva, why(r.error()));
    }
  }
  say(Level::Debug, "hook: write-combined heap of {:#x} bytes in {} of {} rows of the title's sizes", kWcHeap, heap,
      c.wc_heap.size());

  const detour::Res<uptr> near = detour::near_data(base + c.alias_page_table, usize{kAliasPages} * 8);
  if (!near) {
    say(Level::Warn, "hook: alias pool not enlarged: {}", why(near.error()));
    return;
  }
  const uptr moved_table = *near;
  const uptr image = base + c.alias_page_table;
  usize moved = 0;
  for (const auto& [rva, head] : c.alias_page_table_uses) {
    const auto old = lea_to(base + rva, head, image);
    const auto now = lea_to(base + rva, head, moved_table);
    std::string failed;
    if (old && now) {
      if (const auto r = detour::patch(base + rva, *old, *now); !r) failed = why(r.error());
    } else {
      failed = "the table of ours is out of reach";
    }
    if (!failed.empty()) {
      say(Level::Warn, "hook: alias pool not enlarged: its page table's use at title+{:#x}: {}", rva, failed);
      break;
    }
    ++moved;
  }
  if (moved < c.alias_page_table_uses.size()) {
    // All four or none: the page allocation fills the table the placer reads.
    for (usize i = 0; i < moved; ++i) {
      const auto& [rva, head] = c.alias_page_table_uses[i];
      const auto old = lea_to(base + rva, head, image);
      const auto now = lea_to(base + rva, head, moved_table);
      if (old && now) (void)detour::patch(base + rva, *now, *old);
    }
    return;
  }
  usize pages = 0;
  for (const auto& [rva, opcode, count] : c.alias_pages) {
    if (const auto r = detour::patch(base + rva, imm32(opcode, count), imm32(opcode, kAliasPages)); r) {
      ++pages;
    } else {
      say(Level::Warn, "hook: alias pool page count at title+{:#x} not patched: {}", rva, why(r.error()));
    }
  }
  if (pages > 0) hle::xmem::alias_pool_pages(kAliasPages);
  say(Level::Debug,
      "hook: alias pool of {:#x} pages ({} MiB) in {} of {} console models' counts, its page table moved to {:#x}",
      kAliasPages, kAliasPages >> 4, pages, c.alias_pages.size(), moved_table);
}

// Detours the streaming pager's placement and releases of chunks, if it is
// a build we have them for: what they say makes physical chunks final for
// the host copies (larp_gpu::streamed).
void streamed_final(std::string_view blake3_hex, uptr base) {
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->streamed) {
    say(Level::Warn, "hook: none for this build (streamed chunks): no streamed chunk is final");
    return;
  }
  const game::hooks::StreamedChunks& chunks = *h->streamed;
  g_window_globals[0].store(base + chunks.window_a, std::memory_order_relaxed);
  g_window_globals[1].store(base + chunks.window_size, std::memory_order_relaxed);
  g_window_globals[2].store(base + chunks.window_b, std::memory_order_relaxed);
  // The vertex copies' fills: without them a vertex copy's piece keeps the
  // bytes it had when it was made.
  const std::pair<const char*, uptr> fills[] = {
      {"gbuf_vertex_copy_fill_q", address_of(&vertex_copy_filled<0>)},
      {"gbuf_vertex_copy_fill_from_editor_q", address_of(&vertex_copy_filled<1>)},
      {"gbuf_vertex_copy_fill_b_q", address_of(&vertex_copy_filled<2>)},
  };
  for (usize i = 0; i < 3; ++i) {
    const Function& f = chunks.vertex_copy_fills[i];
    if (const auto r = detour_at(base, f, fills[i].second, g_vertex_fills[i]); r) {
      say(Level::Debug, "hook: {} at title+{:#x} (streamed chunks)", fills[i].first, f.rva);
    } else {
      say(Level::Warn,
          "hook: {} at title+{:#x} not placed: {}; vertex copies it fills keep the bytes they were made with "
          "(streamed chunks)",
          fills[i].first, f.rva, why(r.error()));
    }
  }
  // The releases first: a placement detoured without them would leave
  // ranges final after their release.
  struct Detour {
    const char* name;
    const Function* f;
    uptr hook;
    std::atomic<uptr>* original;
  };
  const Detour detours[] = {
      {"xmem_stream_free_single_chunk_q", &chunks.release, address_of(&chunk_released), &g_release},
      {"xmem_resource_map_release_q", &chunks.release_map, address_of(&map_released), &g_release_map},
  };
  for (const Detour& d : detours) {
    if (const auto r = detour_at(base, *d.f, d.hook, *d.original); r) {
      say(Level::Debug, "hook: {} at title+{:#x} (streamed chunks)", d.name, d.f->rva);
    } else {
      say(Level::Warn, "hook: {} at title+{:#x} not placed: {}; no streamed chunk is final (streamed chunks)", d.name,
          d.f->rva, why(r.error()));
      return;
    }
  }
  const Function& f = chunks.place;
  // The function is replaced for good (its entry is compared first).
  if (const auto r = replace_at(base, f, address_of(&chunks_placed)); r) {
    say(Level::Debug, "hook: xmem_pager_writeback_ranges_if_unaliased_q at title+{:#x} replaced (streamed chunks)",
        f.rva);
  } else {
    say(Level::Warn,
        "hook: xmem_pager_writeback_ranges_if_unaliased_q at title+{:#x} not replaced: {}; no streamed chunk is "
        "final (streamed chunks)",
        f.rva, why(r.error()));
  }
}

// Replaces the streaming pager's entry points with the layer's allocator
// (larp_gpu::pager). All or none: every entry is compared before the first
// is written. The layer serves streamed memory only through the allocator,
// so a build with no table, or an image whose entries are not the code the
// table names, is an error that stops the run. Before `streamed_final`.
std::optional<std::string> stream_pager(std::string_view blake3_hex, uptr base, std::optional<u64> budget) {
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->stream_pager) {
    return "no table of the streaming pager's entry points for this build (stream pager): the layer serves "
           "streamed memory only through its allocator in the pager's place";
  }
  const game::hooks::StreamPager& p = *h->stream_pager;
  struct Replacement {
    const char* name;
    const Function* f;
    uptr hook;
  };
  const Replacement replacements[] = {
      {"xmem_pager_init", &p.init, address_of(&pager_init)},
      {"xmem_pager_alloc_resource_map", &p.alloc_map, address_of(&pager_alloc_map)},
      {"xmem_pager_free_resource_map", &p.free_map, address_of(&pager_free_map)},
      {"xmem_pager_span_encode", &p.span_encode, address_of(&pager_span_encode)},
      {"xmem_readback_item_alloc_dest_q", &p.readback_dest, address_of(&readback_dest)},
  };
  for (const Replacement& r : replacements) {
    if (!same(base, *r.f)) {
      return std::format(
          "{} at title+{:#x} is not the code the table names (stream pager): the layer serves streamed memory only "
          "through its allocator in the pager's place",
          r.name, r.f->rva);
    }
  }
  g_pager = PagerGlobals{.window_a = base + p.window_a,
                         .window_size = base + p.window_size,
                         .window_b = base + p.window_b,
                         .prereserved = base + p.prereserved,
                         .prereserved_size = base + p.prereserved_size,
                         .readback = p.readback_calls,
                         .base = base};
  layer::pager_install(layer::PagerTitle{.lock = base + p.lock,
                                         .lock_fn = base + p.lock_fn,
                                         .unlock_fn = base + p.unlock_fn,
                                         .used = base + p.used,
                                         .budget = base + p.budget,
                                         .starved = base + p.starved,
                                         .peak = base + p.peak,
                                         .categories = base + p.categories},
                       &hle::dstorage::destination_in_flight, budget);
  for (const Replacement& r : replacements) {
    if (const auto done = replace_at(base, *r.f, r.hook); done) {
      say(Level::Debug, "hook: {} at title+{:#x} replaced (stream pager)", r.name, r.f->rva);
    } else {
      // With some replaced and not all, hand-outs and releases would go to
      // two allocators.
      return std::format(
          "{} at title+{:#x} not replaced after its entry was compared: {}; the pager would be half replaced",
          r.name, r.f->rva, why(done.error()));
    }
  }
  return std::nullopt;
}

// The Rust places this only in a build that is a profiler's client
// (`larp_tracy::ON`): there the zones of the card's time are grouped by the
// title's phase. This build is none.
void render_phases(std::string_view /*blake3_hex*/, uptr /*base*/) {}

// Detours the routine that builds the title's render phases, if it is a
// build we have it for: the title then waits there for the host pipelines
// too, and its world does not start before they are made.
void render_phases_create(std::string_view blake3_hex, uptr base) {
  static constexpr std::string_view kWithout = "a first run's world starts while its pipelines are still being made";
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->render_phases_create) {
    say(Level::Warn, "hook: none for this build (frame_render_phases_create): {}", kWithout);
    return;
  }
  const Function& f = *h->render_phases_create;
  if (const auto r = detour_at(base, f, address_of(&phases_created), g_phases_create); r) {
    say(Level::Debug, "hook: frame_render_phases_create at title+{:#x} (held until every pipeline is made)", f.rva);
  } else {
    say(Level::Warn, "hook: frame_render_phases_create at title+{:#x} not placed: {}; {}", f.rva, why(r.error()),
        kWithout);
  }
}

// Detours the title's in-game tick and its render thread's posting of a
// frame's token item, if it is a build we have them for: the driver's low
// latency mode then decides when a frame's simulation starts, the frame's
// number goes with it to its present, and the render thread's frame begin
// is where the upscaler asks for a frame reset.
void reflex(std::string_view blake3_hex, uptr base) {
  const game::hooks::Hooks* const h = table(blake3_hex);
  struct Place {
    const char* name;
    const std::optional<Function>* f;
    uptr hook;
    std::atomic<uptr>* original;
    const char* without;
  };
  static const std::optional<Function> kNone;
  const Place places[] = {
      {"frame_game_state_ingame_tick_q", h != nullptr ? &h->ingame_tick : &kNone, address_of(&ingame_ticking),
       &g_ingame_tick, "Reflex's markers have no simulation and its sleep is not called"},
      {"frame_post_frame_token", h != nullptr ? &h->post_frame_token : &kNone, address_of(&frame_token_posting),
       &g_post_frame_token,
       "no present carries its tick's frame number, and a change of upscaler waits for the next start"},
  };
  for (const Place& p : places) {
    if (!p.f->has_value()) {
      say(Level::Warn, "hook: none for this build ({}): {}", p.name, p.without);
      continue;
    }
    const Function& f = **p.f;
    if (const auto r = detour_at(base, f, p.hook, *p.original); r) {
      say(Level::Debug, "hook: {} at title+{:#x} (Reflex)", p.name, f.rva);
      if (p.original == &g_post_frame_token) layer::dlss_render_thread_hooked();
    } else {
      say(Level::Warn, "hook: {} at title+{:#x} not placed: {}; {}", p.name, f.rva, why(r.error()), p.without);
    }
  }
}

// Detours the two functions that bind a global block's shared table, if it
// is a build we have them for, so that one thread rewrites a block's table
// in a frame and no other thread records from it meanwhile.
void global_tables(std::string_view blake3_hex, uptr base) {
  static constexpr std::string_view kWithout =
      "threads that record may rewrite a shared table of views while another reads it";
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->global_tables) {
    say(Level::Warn, "hook: none for this build (global tables): {}", kWithout);
    return;
  }
  const game::hooks::GlobalTables& tables = *h->global_tables;
  g_global_table_written[0].store(base + tables.written, std::memory_order_relaxed);
  g_global_table_written[1].store(tables.blocks, std::memory_order_relaxed);
  const std::pair<const char*, uptr> binds[] = {
      {"desc_global_table_bind_gfx_q", address_of(&global_table_bound<0>)},
      {"desc_global_table_bind_compute_q", address_of(&global_table_bound<1>)},
  };
  for (usize i = 0; i < 2; ++i) {
    const Function& f = tables.binds[i];
    if (const auto r = detour_at(base, f, binds[i].second, g_global_table_binds[i]); r) {
      say(Level::Debug, "hook: {} at title+{:#x} (global tables)", binds[i].first, f.rva);
    } else {
      say(Level::Warn, "hook: {} at title+{:#x} not placed: {}; {} (global tables)", binds[i].first, f.rva,
          why(r.error()), kWithout);
    }
  }
}

// Detours the two functions that fill a transient descriptor table, and
// places the title's array of persistent tables, so that the layer is told
// what each table a draw binds holds. Without them no transient table is
// described and every draw or dispatch that reads one is dropped: the layer
// has no other way to a table's contents.
void descriptor_tables(std::string_view blake3_hex, uptr base) {
  static constexpr std::string_view kWithout =
      "every draw or dispatch that reads a transient descriptor table is dropped";
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->descriptor_tables) {
    say(Level::Error, "hook: none for this build (descriptor table fills): {}", kWithout);
    return;
  }
  const game::hooks::DescriptorTables& tables = *h->descriptor_tables;
  layer::tablefill_persistent_tables(base + tables.objects, tables.count, base + tables.made, tables.layout_at,
                                     tables.table_at);
  const std::pair<const char*, uptr> fills[] = {
      {"descriptor_table_fill", address_of(&table_filled<0>)},
      {"cctx_descriptor_table_fill_impl", address_of(&table_filled<1>)},
  };
  for (usize i = 0; i < 2; ++i) {
    const Function& f = tables.fills[i];
    if (const auto r = detour_at(base, f, fills[i].second, g_table_fills[i]); r) {
      say(Level::Debug, "hook: {} at title+{:#x} (descriptor tables)", fills[i].first, f.rva);
    } else {
      say(Level::Error, "hook: {} at title+{:#x} not placed: {}; {}", fills[i].first, f.rva, why(r.error()), kWithout);
    }
  }
}

// Detours the write-combined heap's write windows (`tex_unlock`) and its
// buffers' release, if it is a build we have them for, and has the
// replacements of `tex_lock` and `gbuf_create_resource` tell their events
// (pieces.cpp): what they say makes buffers there final for the host copies
// (larp_gpu::wcheap).
void wcheap_final(std::string_view blake3_hex, uptr base) {
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->wcheap) {
    say(Level::Warn, "hook: none for this build (write-combined heap): nothing in the write-combined heap is final");
    return;
  }
  const game::hooks::WcHeapWrites& writes = *h->wcheap;
  // The ends first: the release (without it a range would stay final over
  // memory handed to another owner), the unlock, then the lock's event and
  // the ring fill, then the creation's event. A failure leaves the rest
  // unplaced, and what is placed makes nothing final without what follows
  // it. The ring fill goes before the creation's event: without it a ring
  // member could not be told apart from a buffer the GPU is given.
  struct Detour {
    const char* name;
    const Function* f;
    uptr hook;
    std::atomic<uptr>* original;
  };
  const Detour detours[] = {
      {"gbuf_release_parts", &writes.release, address_of(&buffer_parts_released), &g_release_parts},
      {"tex_unlock", &writes.unlock, address_of(&tex_unlocking), &g_tex_unlock},
      {"gbuf_ring_fill", &writes.ring_fill, address_of(&ring_filled), &g_ring_fill},
  };
  for (usize i = 0; i < 3; ++i) {
    const Detour& d = detours[i];
    if (const auto r = detour_at(base, *d.f, d.hook, *d.original); r) {
      say(Level::Debug, "hook: {} at title+{:#x} (write-combined heap)", d.name, d.f->rva);
    } else {
      say(Level::Warn,
          "hook: {} at title+{:#x} not placed: {}; the hooks after it are not placed (write-combined heap)", d.name,
          d.f->rva, why(r.error()));
      if (i == 2) pieces::wcheap_hooked(false);
      return;
    }
  }
  pieces::wcheap_hooked(true);
  // The rings whose members are taken: without a hook its rings' members
  // are mirrored ring members, as every other ring's.
  const uptr taken[] = {address_of(&taken_rings_made<0>), address_of(&taken_rings_made<1>),
                        address_of(&taken_rings_made<2>), address_of(&taken_rings_made<3>)};
  for (usize i = 0; i < writes.taken_rings.size(); ++i) {
    const Function& f = writes.taken_rings[i];
    if (const auto r = detour_at(base, f, taken[i], g_taken_rings[i]); r) {
      say(Level::Debug, "hook: a creation of taken rings at title+{:#x} (write-combined heap)", f.rva);
    } else {
      say(Level::Warn,
          "hook: a creation of taken rings at title+{:#x} not placed: {}; its rings' members are mirrored "
          "(write-combined heap)",
          f.rva, why(r.error()));
    }
  }
  // The rings whose members are buffer objects: without a hook its rings'
  // members are mirrored ring members, as every other ring's with a
  // copy-destination bind.
  const uptr objects[] = {address_of(&object_rings_made<0>)};
  for (usize i = 0; i < writes.object_rings.size(); ++i) {
    const Function& f = writes.object_rings[i];
    if (const auto r = detour_at(base, f, objects[i], g_object_rings[i]); r) {
      say(Level::Debug, "hook: a creation of object rings at title+{:#x} (write-combined heap)", f.rva);
    } else {
      say(Level::Warn,
          "hook: a creation of object rings at title+{:#x} not placed: {}; its rings' members are mirrored "
          "(write-combined heap)",
          f.rva, why(r.error()));
    }
  }
  // The release of a buffer on borrowed memory: without it no such buffer
  // is registered, and a piece ends only when its object is made again or
  // the allocator takes its memory back.
  const Function& f = writes.buffer_release;
  if (const auto r = detour_at(base, f, address_of(&buffer_released), g_buffer_release); r) {
    layer::wcheap_borrowed_releases_seen();
    say(Level::Debug, "hook: gbuf_release at title+{:#x} (write-combined heap; a piece's end)", f.rva);
  } else {
    say(Level::Warn,
        "hook: gbuf_release at title+{:#x} not placed: {}; no buffer on borrowed memory is registered "
        "(write-combined heap), and no piece ends with its buffer object",
        f.rva, why(r.error()));
  }
}

// Gives frame generation the title's camera, if this build's viewport
// records are known; false if not.
bool camera_source(std::string_view blake3_hex, uptr base) {
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->viewports) return false;
  const std::optional<u32> tls_index = tls::title_tls_index();
  if (!tls_index) return false;
  if (!g_viewports.set) g_viewports = ViewportsAt{.v = *h->viewports, .base = base, .tls_index = *tls_index, .set = true};
  layer::dlssfg_set_camera_source(&camera);
  return true;
}

// Detours the title's upscaler pick so that the FidelityFX path is taken,
// and that path's render size; false if not placed, which leaves the pick
// as it was.
bool upscaler_mode(uptr base, const game::hooks::UpscalerMode& mode) {
  g_upscaler_caps.store(base + mode.caps, std::memory_order_relaxed);
  const auto not_used = [](std::string_view name, usize rva, const detour::Error& e) {
    const std::string line = std::format("dlss           not used: {} at title+{:#x} not placed: {}\n", name, rva, why(e));
    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fflush(stdout);
    layer::dlss_not_used("a hook of the title's upscaler was not placed");
  };
  // The render size first: the path is not taken without it.
  if (const auto r = detour_at(base, mode.render_size, address_of(&fsr_render_size), g_fsr_render_size); r) {
    say(Level::Debug,
        "hook: frame_upscaler_fsr_render_size at title+{:#x} (LARP_UPSCALER): the settings' part of the output size",
        mode.render_size.rva);
  } else {
    not_used("frame_upscaler_fsr_render_size", mode.render_size.rva, r.error());
    return false;
  }
  if (const auto r = detour_at(base, mode.pick, address_of(&upscaler_mode_picked), g_pick_mode); !r) {
    not_used("frame_upscaler_pick_mode", mode.pick.rva, r.error());
    return false;
  }
  say(Level::Debug,
      "hook: frame_upscaler_pick_mode at title+{:#x} (LARP_UPSCALER): the FidelityFX path, answered by DLSS or FSR",
      mode.pick.rva);
  // The frame reset last: a change of the settings while the title runs
  // needs it, the start does not.
  const Function& f = mode.reset_sizes;
  if (const auto r = detour_at(base, f, address_of(&reset_sizes), g_reset_sizes); r) {
    layer::dlss_reset_hooked(base + mode.reset_request);
    say(Level::Debug,
        "hook: frame_reset_cb_output_render_size at title+{:#x} (LARP_UPSCALER): the settings' upscaler and render "
        "size taken at the title's frame reset",
        f.rva);
  } else {
    say(Level::Warn,
        "upscaler: frame_reset_cb_output_render_size at title+{:#x} not placed: {}; a change of upscaler or its "
        "render size waits for the next start",
        f.rva, why(r.error()));
  }
  return true;
}

// Detours `xmem_alloc_wc_256_or_break` and `xmem_free_bvh`, both or neither
// (both entries compared first), and gives the layer the structure arena's
// global and the allocation-failure counts. True when both are in place:
// only then may the builder's imports be hooked, so that the title's
// structure memory is the layer's buffers exactly when the layer builds the
// title's structures. Until the imports are hooked the detours run the
// functions as they were.
bool bvh_memory(std::string_view blake3_hex, uptr base) {
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->bvh_alloc || !h->bvh_free || !h->bvh_arena) {
    say(Level::Warn, "hook: none for this build (xmem_alloc_wc_256_or_break, xmem_free_bvh, g_mem_bvh_arena_q)");
    return false;
  }
  struct Place {
    const char* name;
    const Function* f;
    uptr hook;
    std::atomic<uptr>* original;
  };
  const Place places[] = {
      {"xmem_alloc_wc_256_or_break", &*h->bvh_alloc, address_of(&bvh_alloc), &g_bvh_alloc},
      {"xmem_free_bvh", &*h->bvh_free, address_of(&bvh_freed), &g_bvh_free},
  };
  for (const Place& p : places) {
    if (!same(base, *p.f)) {
      say(Level::Warn, "hook: {} at title+{:#x} is not the code the table names", p.name, p.f->rva);
      return false;
    }
  }
  layer::bvh_arena_at(base + *h->bvh_arena,
                      h->bvh_alloc_fail ? std::optional<uptr>(base + *h->bvh_alloc_fail) : std::nullopt);
  for (const Place& p : places) {
    if (const auto r = detour_at(base, *p.f, p.hook, *p.original); r) {
      say(Level::Debug, "hook: {} at title+{:#x} (host ray tracing)", p.name, p.f->rva);
    } else {
      say(Level::Warn, "hook: {} at title+{:#x} not placed: {}", p.name, p.f->rva, why(r.error()));
      return false;
    }
  }
  return true;
}

// Detours `desc_view_pool_free`, if it is a build we have it for: a view
// slot the title frees is told to the layer, which no device call does.
void view_pool_free(std::string_view blake3_hex, uptr base) {
  static constexpr std::string_view kWithout =
      "a freed view slot is found by the sweep of the buffer views picked by index";
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->view_pool_free) {
    say(Level::Warn, "hook: none for this build (desc_view_pool_free): {}", kWithout);
    return;
  }
  const Function& f = *h->view_pool_free;
  if (const auto r = detour_at(base, f, address_of(&view_pool_freed), g_view_pool_free); r) {
    layer::slotfree_placed(g_view_pool_free.load(std::memory_order_acquire));
    say(Level::Debug, "hook: desc_view_pool_free at title+{:#x} (freed view slots, held back from the pool)", f.rva);
  } else {
    say(Level::Warn, "hook: desc_view_pool_free at title+{:#x} not placed: {}; {}", f.rva, why(r.error()), kWithout);
  }
}

// Replaces the title's band choice of streamed textures, if it is a build
// we have it for: the texture detail of the menu then takes effect.
void stream_band_choice(std::string_view blake3_hex, uptr base) {
  static constexpr std::string_view kWithout = "the texture detail option does nothing";
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->stream_band) {
    say(Level::Warn, "hook: none for this build (tex_stream_band_from_thresholds): {}", kWithout);
    return;
  }
  const Function& f = *h->stream_band;
  if (const auto r = replace_at(base, f, address_of(&stream_band)); r) {
    layer::cardmem_texture_drop_placed();
    say(Level::Debug, "hook: tex_stream_band_from_thresholds at title+{:#x} replaced (texture detail)", f.rva);
  } else {
    say(Level::Warn, "hook: tex_stream_band_from_thresholds at title+{:#x} not replaced: {}; {}", f.rva,
        why(r.error()), kWithout);
  }
}

// Detours the rain collision phase's prepare and retargets the height map
// build's two reads of the phase's height range, if it is a build we have
// them for: the build then turns a frame's depth into heights with the
// range that depth was drawn with, not with what the next tick has made of
// it (hle::rainrange).
void rain_height_range(std::string_view blake3_hex, uptr base) {
  static constexpr std::string_view kWithout =
      "the height map's build reads the range as the tick leaves it (heights off for a frame when it changes)";
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->rain_height_range) {
    say(Level::Warn, "hook: none for this build (rain height range): {}", kWithout);
    return;
  }
  const game::hooks::RainHeightRange& r = *h->rain_height_range;
  for (const game::hooks::CallSite& site : r.reads) {
    if (!same(base + site.rva, site.bytes)) {
      say(Level::Warn, "hook: the height map build's call at title+{:#x} is not the code the table names: {}",
          site.rva, kWithout);
      return;
    }
  }
  hle::rainrange::hooked(r);
  const Function& f = r.prepare;
  if (const auto placed = detour_at(base, f, address_of(&rain_collision_prepared), g_rain_prepare); placed) {
    say(Level::Debug,
        "hook: pass_rain_collision_render_prepare_q at title+{:#x} (the height range copied with the view)", f.rva);
  } else {
    say(Level::Warn, "hook: pass_rain_collision_render_prepare_q at title+{:#x} not placed: {}; {}", f.rva,
        why(placed.error()), kWithout);
    return;
  }
  for (const game::hooks::CallSite& site : r.reads) {
    if (const auto done = detour::call_site(base + site.rva, site.bytes, address_of(&rain_height_range_read)); done) {
      say(Level::Debug, "hook: the height map build's call at title+{:#x} reads the copied height range", site.rva);
    } else {
      // Its two reads would be of different ranges.
      say(Level::Error,
          "the height map build's call at title+{:#x} not changed after it was compared: {}; its two reads would be "
          "of different ranges",
          site.rva, why(done.error()));
      log_flush();
      std::abort();
    }
  }
}

// Detours the title's settings apply and its settings manager's update
// condition, if it is a build we have them for: the layer's settings (the
// settings file and the menu, among them the frame-rate cap) reach the
// title at its own points. After the settings are loaded.
void settings(std::string_view blake3_hex, uptr base) {
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->settings) {
    say(Level::Warn, "hook: none for this build (frame_settings_mgr_apply): the title's settings are not changed");
    return;
  }
  if (g_settings.applying == nullptr) {
    say(Level::Warn,
        "hook: frame_settings_mgr_apply not placed: the layer's settings are not in this build; the title's settings "
        "are not changed");
    return;
  }
  const game::hooks::SettingsManager& m = *h->settings;
  if (const auto r = detour_at(base, m.apply, address_of(&settings_applied), g_settings_apply); r) {
    say(Level::Debug, "hook: frame_settings_mgr_apply at title+{:#x} (settings)", m.apply.rva);
  } else {
    say(Level::Warn,
        "settings: frame_settings_mgr_apply at title+{:#x} not placed: {}; the title's settings are not changed",
        m.apply.rva, why(r.error()));
    return;
  }
  bool live = false;
  if (const auto r = detour_at(base, m.needs_update, address_of(&settings_asked), g_settings_ask); r) {
    say(Level::Debug, "hook: frame_settings_mgr_needs_update at title+{:#x} (settings changed while the title runs)",
        m.needs_update.rva);
    live = true;
  } else {
    say(Level::Warn,
        "settings: frame_settings_mgr_needs_update at title+{:#x} not placed: {}; every change waits for the next "
        "start",
        m.needs_update.rva, why(r.error()));
  }
  if (g_settings.hooked != nullptr) g_settings.hooked(m, live);
}

// Detours the video player's write-back of a decoded frame's planes, if it
// is a build we have it for and the pager's windows are known
// (`streamed_final` placed its detours: the plane pointers are window-A
// addresses): each plane of the set just decoded goes up whole into the
// host textures at its window-B address. After `streamed_final`.
void video_planes(std::string_view blake3_hex, uptr base) {
  const game::hooks::Hooks* const h = table(blake3_hex);
  if (h == nullptr || !h->video_planes) {
    say(Level::Warn,
        "hook: none for this build (video planes): video planes get no statement of their write-back (texture "
        "events)");
    return;
  }
  if (g_window_globals[0].load(std::memory_order_relaxed) == 0) {
    say(Level::Warn,
        "hook: tex_bink_writeback_frame_planes not placed: the pager's windows are not known; video planes get no "
        "statement of their write-back (texture events)");
    return;
  }
  g_video = *h->video_planes;
  const Function& f = g_video.writeback;
  if (const auto r = detour_at(base, f, address_of(&planes_written_back), g_writeback); r) {
    say(Level::Debug, "hook: tex_bink_writeback_frame_planes at title+{:#x} (texture events)", f.rva);
  } else {
    say(Level::Warn,
        "hook: tex_bink_writeback_frame_planes at title+{:#x} not placed: {}; video planes get no statement of "
        "their write-back (texture events)",
        f.rva, why(r.error()));
  }
}

}  // namespace larp::app::title_hooks
