// Port of apps/larp pieces.rs: the title's functions that give a buffer
// object its GPU address or read one, replaced whole at their boundary, the
// title's lines in the title's order, with a piece of the layer's buffers
// where the title had the buffer's memory (larp_gpu::pieces).
//
// On the console a buffer's memory is the GPU's too, and the title gives the
// GPU a buffer's memory address moved from its CPU window to its GPU window.
// Here a buffer whose memory lies in the streaming arena is read by the card
// in a piece, at the piece's address:
// - `gbuf_create_resource` (the one writer of +0x18 and +0x38 for created
//   and placed buffers): +0x38 is the piece's address for memory in the
//   arena, the memory's own otherwise; given a piece's address as the memory
//   (the compute graph's constants, below), +0x18 is the piece's system
//   copy. The resource object, a constant-view record (bind & 4) and every
//   view the title's callers make are made from +0x38. The write-combined
//   heap's events of a creation are told inside.
// - `gctx_set_root_srv`, `cctx_set_root_srv`: the address stored as given
//   (no window move), and passed on with its size (larp_gpu::rootsize).
// - The thirteen loads of +0x18 that feed the two setters read +0x38.
// - `xmem_bvh_title_geometry_from_drawable_q`: the vertex buffer, index
//   buffer and packed index object are taken from +0x38.
// - `gbuf_uav_alias_slot_create_q`: the new buffer's memory is the source
//   object's piece (found by object), in place of its +0x18.
// - `tex_lock`: a buffer with no resource object is pointed at +0x18 (with
//   the offset the title adds), not at +0x38 moved back. Its texture and
//   format-44 paths keep the title's window tests; the write-combined heap's
//   event of a lock that succeeded is told inside.
//
// The table's entries are compared first, and any that differs stops the
// run before anything is written: half of these would bind a piece's address
// where the title reads memory, or memory where a piece is.
#include <intrin.h>

#include <atomic>
#include <cstdlib>

#include "hooks.h"
#include "title.h"

namespace larp::app::title_hooks::pieces {

namespace {

using game::hooks::Function;
using title::address_of;
using title::fn;
using title::get;
using title::put;
using title::say;
using title::why;

// The table of the build and where the image is.
struct At {
  game::hooks::Pieces p{};
  uptr base = 0;

  [[nodiscard]] uptr f(usize rva) const noexcept { return base + rva; }
  // A title global's value.
  [[nodiscard]] u64 global(usize rva) const noexcept { return get<u64>(base + rva); }
  // `x` moved from window B to window A where it lies in B, as the title's
  // texture paths of `tex_lock` move it.
  [[nodiscard]] u64 b_to_a(u64 x) const noexcept {
    const u64 a = global(p.globals.window_a);
    const u64 size = global(p.globals.window_size);
    const u64 b = global(p.globals.window_b);
    return x >= b && x < b + size ? x - b + a : x;
  }
  // `rdev_check_hresult_fatal_q(hr)`.
  void check(i32 hr) const { fn<u64 (*)(u64)>(f(p.calls.check_hresult))(static_cast<u32>(hr)); }
};

At g_at;

// Whether the write-combined heap's events of a lock and of a creation are
// told (`hooks::wcheap_final` placed the detours they go with).
std::atomic<bool> g_wcheap_locks{false};
std::atomic<bool> g_wcheap_creates{false};

// The title's `gbuf_create_resource`, with the GPU address taken from where
// it is (a piece's for memory in the arena). `buf` is a live buffer object;
// `init` null or its initial data.
bool create_buffer(uptr buf, uptr init) {
  const At& a = g_at;
  const game::hooks::PiecesCalls& c = a.p.calls;
  const u16 bind = get<u16>(buf + 0xE);
  const u32 size = get<u32>(buf + 8) * static_cast<u32>(get<u16>(buf + 0xC) & 0xFFF);
  const u32 rounded = (bind & 4) != 0 || (bind & 3) != 0 ? (size + 15) & ~u32{15} : size;
  // The description (64 bytes, as the title lays it out): a buffer of
  // `rounded` bytes, one high, deep and mip; the format, samples and layout
  // from the title's qword (twice); its flags from the bind (0x80 unordered
  // access, 0x10 the console's 0x20000).
  alignas(8) u8 desc[64] = {};
  const uptr d = reinterpret_cast<uptr>(desc);
  put<u32>(d, 1);
  put<u64>(d + 16, rounded);
  put<u64>(d + 24, 0x1'0001'0000'0001ull);
  const u64 shape = a.global(a.p.globals.buffer_desc);
  put<u64>(d + 32, shape);
  put<u64>(d + 40, shape);
  const u32 flags = ((u32{bind} >> 5) | (u32{bind} << 13)) & 0x20004;
  put<u32>(d + 48, flags);
  u64 memory = 0;
  if (init == 0 || get<u64>(init + 0x10) == 0) {
    const u8 mem_flags = get<u8>(buf + 0x10);
    // The title's allocator, four integer arguments.
    memory = fn<u64 (*)(u64, u64, u64, u64)>(a.f(c.alloc_gpu_memory))((mem_flags >> 3) & 3, mem_flags & 3, size, 16);
    if (memory == 0) return false;
    put<u8>(buf + 0x10, get<u8>(buf + 0x10) | 4);
    if (init != 0 && get<u64>(init) != 0) {
      std::memcpy(reinterpret_cast<void*>(memory), reinterpret_cast<const void*>(get<u64>(init)),
                  static_cast<usize>(get<u64>(init + 8)));
    }
  } else {
    memory = get<u64>(init + 0x10);
  }
  // Where the GPU reads the bytes, and where the CPU has them.
  std::optional<u64> piece;
  u64 gpu = 0;
  u64 system = 0;
  if (layer::pieces_holds(memory, 1)) {
    gpu = memory;
    system = layer::pieces_system(memory).value_or(memory);
  } else {
    piece = layer::pieces_make(buf, get<uptr>(buf), memory, size, bind);
    gpu = piece.value_or(memory);
    system = memory;
  }
  if ((fn<u64 (*)(uptr)>(a.f(c.wants_d3d_resource))(buf) & 0xff) != 0) {
    const uptr device = a.global(a.p.globals.device);
    // The title's device object; its method +0x428 makes a resource at an
    // address (device, address, description, layout, clear value, interface,
    // out).
    const auto make = fn<i32 (*)(uptr, u64, const u8*, u32, uptr, uptr, uptr)>(get<uptr>(get<uptr>(device) + 0x428));
    const i32 hr = make(device, gpu, desc, ~u32{0}, 0, a.f(a.p.globals.resource_iid), buf + 0x20);
    a.check(hr);
    if (hr < 0) {
      const u16 mem_flags = get<u16>(buf + 0x10);
      if ((mem_flags & 4) != 0) fn<u64 (*)(u64, u64)>(a.f(c.free_gpu_memory))(mem_flags & 3, memory);
      if (piece) layer::pieces_unmade(*piece);
      return false;
    }
  } else {
    put<u64>(buf + 0x20, 0);
  }
  put<u64>(buf + 0x18, system);
  put<u64>(buf + 0x38, gpu);
  if ((bind & 4) != 0) {
    u64 slot[7] = {};
    // The title's pool, one argument (room for its result).
    fn<u64 (*)(u64*)>(a.f(c.view_pool_alloc))(slot);
    const u64 record = slot[0];
    put<u64>(buf + 0x38, record);
    const uptr main = a.global(a.p.globals.device_main);
    if (get<u8>(main + 0x18) != 0) {
      const u64 view[2] = {gpu, rounded};
      // The title's main device; its method +0x88 writes a constant view of
      // {address, size} into the record.
      fn<u64 (*)(uptr, const u64*, u64)>(get<uptr>(get<uptr>(main) + 0x88))(main, view, record);
    } else {
      put<u64>(record, gpu + (u64{1} << 52));
      put<u64>(record + 8, ((u64{rounded} + 15) >> 4) | 0x2'403C'0000'0000ull);
    }
  }
  return true;
}

// In place of `gbuf_create_resource(buf, init) -> byte`.
//
// The buffer (`rage_gpu_buffer`): +8 the count (dword), +0xC the stride (low
// 12 bits), +0xE the bind, +0x10 mem_flags (cpu_kind bits 0-1, owned bit 2,
// gpu_kind bits 3-4), +0x18 the memory, +0x20 the resource object, +0x38 the
// GPU address or record. `init` (`rage_buffer_init_data`): +0 a source, +8
// its bytes, +0x10 memory to make the buffer at.
u64 create(uptr buf, uptr init) {
  const bool wcheap = g_wcheap_creates.load(std::memory_order_relaxed);
  const bool allocates = init == 0 || get<u64>(init + 0x10) == 0;
  const bool data = init != 0 && get<u64>(init) != 0;
  if (wcheap) {
    // Its bind and mem_flags are set before the call.
    const layer::Resource before = resource_at(reinterpret_cast<const u8*>(buf));
    layer::wcheap_creating(before.bind, before.mem_flags, allocates, data);
  }
  const bool ok = create_buffer(buf, init);
  if (wcheap) {
    if (ok) {
      const layer::Resource resource = resource_at(reinterpret_cast<const u8*>(buf));
      if (allocates) {
        layer::wcheap_created(resource, data);
      } else {
        layer::wcheap_created_borrowed(resource);
      }
    }
    layer::wcheap_create_ended(ok);
  }
  return ok ? 1 : 0;
}

// In place of `gctx_set_root_srv(context, address, size) -> size`: the
// context's transient page reference let go, then the address stored as
// given and its size (a dword), the view marked dirty.
u64 graphics_root_view(uptr context, u64 address, u64 size64) {
  const At& a = g_at;
  const game::hooks::Pieces& p = a.p;
  const u64 page = get<u64>(context + p.graphics_page_at);
  put<u64>(context + p.graphics_page_at, 0);
  if (page != 0) fn<u64 (*)(uptr, u64)>(a.f(p.calls.transient_page_release))(context, page);
  const u64 size = static_cast<u32>(size64);
  put<u64>(context + p.graphics_address_at, address);
  put<u64>(context + p.graphics_size_at, size);
  put<u8>(context + p.graphics_dirty_at, get<u8>(context + p.graphics_dirty_at) | 0x10);
  layer::rootsize_learned(false, address, size);
  return size;
}

// In place of `cctx_set_root_srv(context, address, size) -> size`.
u64 compute_root_view(uptr context, u64 address, u64 size64) {
  const game::hooks::Pieces& p = g_at.p;
  const u64 size = static_cast<u32>(size64);
  put<u64>(context + p.compute_address_at, address);
  put<u64>(context + p.compute_size_at, size);
  put<u8>(context + p.compute_dirty_at, get<u8>(context + p.compute_dirty_at) | 0x10);
  layer::rootsize_learned(true, address, size);
  return size;
}

// In place of `xmem_bvh_title_geometry_from_drawable_q(out, geometry,
// opaque, own_format)`: the 48-byte geometry `out` from the drawable's
// `geometry` (+8 the vertex buffer, whose +0x40 is its format; +0x10 the
// index buffer; +0x40 the packed index object, if any, whose +0 is a buffer
// and +0xA its dword index count in the low 23 bits, in triangles).
u64 bvh_geometry(uptr out, uptr geometry, u64 opaque, u64 own_format) {
  const uptr packed = get<uptr>(geometry + 0x40);
  const uptr vb = get<uptr>(geometry + 8);
  const uptr ib = get<uptr>(geometry + 0x10);
  const u32 indices = packed != 0 ? (get<u32>(packed + 0xA) & 0x7F'FFFF) * 3 : get<u32>(ib + 8);
  const uptr format = get<uptr>(vb + 0x40);
  const u8 o = static_cast<u8>(opaque);
  const u8 flags = static_cast<u8>(static_cast<u8>(static_cast<u8>(o + o) | (get<u8>(out) & 0xF8)) + 1);
  put<u8>(out, flags);
  put<u64>(out + 8, get<u64>(vb + 0x38));
  put<u8>(out + 0x18, 6);
  put<u16>(out + 0x1A, 12);
  put<u32>(out + 0x24, get<u32>(format));
  put<u32>(out + 0x1C, get<u32>(format + 0x138) >> 10);
  put<u32>(out + 0x20, indices);
  if (packed != 0 || ib == 0) {
    put<u64>(out + 0x10, 0);
    put<u8>(out + 0x19, 0x39);
  } else {
    put<u64>(out + 0x10, get<u64>(ib + 0x38));
    put<u8>(out + 0x19, (get<u16>(ib + 0xC) & 0xFFF) == 2 ? 0x39 : 0x2A);
  }
  put<u64>(out + 0x28, 0);
  if (static_cast<u8>(own_format) != 0) {
    put<u8>(out + 0x18, get<u8>(format + 0x104));
    put<u16>(out + 0x1A, get<u8>(format + 0xD0));
  }
  if (packed != 0) {
    put<u64>(out + 0x10, get<u64>(get<uptr>(packed) + 0x38));
    put<u8>(out + 0x19, 0x35);
  }
  put<u64>(out + 0x28, 0);
  return 0;
}

// The dword at `at` exchanged for `value`, as the title's `xchg`.
void exchange32(uptr at, u32 value) noexcept {
  _InterlockedExchange(reinterpret_cast<volatile long*>(at), static_cast<long>(value));
}

// In place of `gbuf_uav_alias_slot_create_q(slot, key, source) -> byte`: an
// unordered-access buffer of `source+0x28` bytes (format 57, two bytes an
// element, bind 0x88) over the source's buffer (`source+0x10`), at its
// piece's address, or over a copy of `source+0x18`; its two views in the
// slot (+0x18, +0x20), the slot keyed (+0) and counted (+8) on success.
u64 uav_alias(uptr slot, u64 key, uptr source) {
  const At& a = g_at;
  const game::hooks::PiecesCalls& c = a.p.calls;
  const u32 size = get<u32>(source + 0x28);
  const uptr buffer = get<uptr>(source + 0x10);
  alignas(8) u8 init[0x28] = {};
  const uptr in = reinterpret_cast<uptr>(init);
  if (buffer != 0) {
    const u64 memory = layer::pieces_alias_source(buffer, size).value_or(get<u64>(buffer + 0x18));
    put<u64>(in + 0x10, memory);
    put<u64>(in + 0x18, size);
  } else {
    const u64 from = get<u64>(source + 0x18);
    if (from == 0) return 0;
    put<u64>(in, from);
    put<u64>(in + 8, size);
  }
  const u32 stride = static_cast<u32>(fn<u64 (*)(u64)>(a.f(c.bits_per_element))(0x39)) >> 3;
  const auto new_rw = fn<uptr (*)(u64, u64, u64, const u8*, u64, u64, u64, u64, u64)>(a.f(c.new_rw));
  const uptr made = new_rw(size >> 1, stride, 0, init, 0x88, 0, 0xFF, 0x39, 0);
  put<uptr>(slot + 0x10, made);
  const auto views_release = fn<u64 (*)(uptr)>(a.f(c.alias_views_release));
  if (made == 0) {
    put<u64>(slot, 0);
    exchange32(slot + 8, 0);
    views_release(slot + 0x18);
    put<uptr>(slot + 0x10, 0);
    return 0;
  }
  fn<u64 (*)(uptr, uptr)>(a.f(c.alias_make_views))(slot + 0x18, made);
  if (get<u64>(slot + 0x18) == 0 || get<u64>(slot + 0x20) == 0) {
    views_release(slot + 0x18);
    fn<u64 (*)(uptr)>(a.f(c.buffer_release))(get<uptr>(slot + 0x10));
    put<u64>(slot, 0);
    exchange32(slot + 8, 0);
    put<uptr>(slot + 0x10, 0);
    return 0;
  }
  put<u64>(slot, key);
  exchange32(slot + 8, 1);
  return 1;
}

// The title's `tex_lock`. `lock` is a live lock whose resource (+0x30) is live.
bool lock_resource(uptr lock) {
  const At& a = g_at;
  const uptr r = get<uptr>(lock + 0x30);
  const u16 mem_flags = get<u16>(r + 0x10);
  const u16 kind = mem_flags & 0x1F80;
  const u32 bytes = get<u32>(r + 8) * static_cast<u32>(get<u16>(r + 0xC) & 0xFFF);
  const u64 added = (mem_flags & 0x2040) != 0 ? get<u32>(r + 0x14) : 0;
  // A texture: the subresource's range of its plane's layout, mapped.
  if (kind == 0x980) {
    const u32 sub = get<u32>(lock + 0x38);
    const u32 mips = get<u8>(r + 0x42);
    const uptr resource = get<uptr>(r + 0x20);
    const u32 mip = sub % mips;
    const u8 format = get<u8>(r + 0x3F);
    const u32 planes = format == 0x14 || format == 0x76 ? 2 : 1;
    const u32 slice = sub / mips / planes;
    const u32 arrays = get<u8>(r + 0x3E) != 3 ? get<u16>(r + 0x3C) : 1;
    const u32 plane = sub / (arrays * mips);
    const u16 swizzle = static_cast<u16>((mem_flags & 0xFF00) | (((mem_flags & 0xFF) >> 3) & 3));
    u64 layout[0x6D0 / 8] = {};
    fn<u64 (*)(u64*, uptr, u64, u64, u64)>(a.f(a.p.calls.plane_layout))(layout, r + 0x38, get<u16>(r + 0xE), swizzle,
                                                                       plane);
    const uptr l = reinterpret_cast<uptr>(layout);
    const usize level = 0x38 + 0x70 * usize{mip};
    const u64 offset = u64{slice} * get<u64>(l + 0x10) + get<u64>(l + level + 8);
    const u64 size = get<u64>(l + level);
    const u32 pitch = get<u32>(l + level + 0x1C);
    const u32 slice_pitch = static_cast<u32>(get<u64>(l + level + 0x10));
    const u32 offset32 = static_cast<u32>(offset);
    const u64 range[2] = {offset32, static_cast<u32>(static_cast<u32>(size) + offset32)};
    const auto map = fn<i32 (*)(uptr, u32, const u64*, uptr)>(get<uptr>(get<uptr>(resource) + 0x40));
    const i32 hr = map(resource, 0, range, lock);
    a.check(hr);
    if (hr < 0) return false;
    put<u32>(lock + 8, pitch);
    put<u32>(lock + 0xC, slice_pitch);
    put<u32>(lock + 0x18, static_cast<u32>(size));
    put<uptr>(lock + 0x10, resource);
    put<u64>(lock, a.b_to_a(u64{offset32} + get<u64>(lock)));
    return true;
  }
  // Format 44 with memory: its memory and the subresource's offset.
  if (kind == 0x1600 && get<u64>(r + 0x18) != 0) {
    const u64 memory = a.b_to_a(get<u64>(r + 0x18));
    put<u64>(lock, memory + get<u32>(lock + 0x38));
    put<u64>(lock + 8, 0);
    put<u32>(lock + 0x18, bytes);
    put<u64>(lock + 0x10, 0);
    return true;
  }
  const uptr resource = get<uptr>(r + 0x20);
  // No resource object: its memory, where the CPU has the bytes.
  if (resource == 0) {
    put<u64>(lock, get<u64>(r + 0x18) + added);
    put<u64>(lock + 8, 0);
    put<u32>(lock + 0x18, bytes);
    put<u64>(lock + 0x10, 0);
    return true;
  }
  // A resource object: the whole buffer mapped.
  const u64 range[2] = {0, bytes};
  const auto map = fn<i32 (*)(uptr, u32, const u64*, uptr)>(get<uptr>(get<uptr>(resource) + 0x40));
  const i32 hr = map(resource, get<u32>(lock + 0x38), range, lock);
  a.check(hr);
  if (hr < 0) return false;
  put<u64>(lock + 8, 0);
  put<u32>(lock + 0x18, bytes);
  put<uptr>(lock + 0x10, resource);
  put<u64>(lock, get<u64>(lock) + added);
  return true;
}

// In place of `tex_lock(lock) -> byte`: the title's four paths (a texture, a
// format-44 buffer with memory, a buffer with no resource object, a buffer
// with one), the third pointed at +0x18; a lock that succeeded is told to
// the write-combined heap.
u64 lock(uptr lock_at_address) {
  const bool ok = lock_resource(lock_at_address);
  if (ok && g_wcheap_locks.load(std::memory_order_relaxed))
    layer::wcheap_locked(lock_at(reinterpret_cast<const u8*>(lock_at_address)));
  return ok ? 1 : 0;
}

}  // namespace

void wcheap_hooked(bool creates) noexcept {
  g_wcheap_locks.store(true, std::memory_order_relaxed);
  g_wcheap_creates.store(creates, std::memory_order_relaxed);
}

// Replaces the functions and rewrites the loads of the table for the build,
// all or none: an entry that differs, or no table, stops the run. Reserves
// nothing (the range is reserved with the arena, hooks.cpp `pager_init`).
std::optional<std::string> install(std::string_view blake3_hex, uptr base) {
  const game::hooks::Hooks* const h = game::hooks::hooks(blake3_hex);
  if (h == nullptr || !h->pieces)
    return "no table of the pieces' functions for this build (pieces): streamed buffers cannot be bound";
  const game::hooks::Pieces& p = *h->pieces;
  struct Replacement {
    const char* name;
    const Function* f;
    uptr hook;
  };
  const Replacement replacements[] = {
      {"gbuf_create_resource", &p.create, address_of(&create)},
      {"tex_lock", &p.lock, address_of(&lock)},
      {"gctx_set_root_srv", &p.graphics_root_view, address_of(&graphics_root_view)},
      {"cctx_set_root_srv", &p.compute_root_view, address_of(&compute_root_view)},
      {"xmem_bvh_title_geometry_from_drawable_q", &p.bvh_geometry, address_of(&bvh_geometry)},
      {"gbuf_uav_alias_slot_create_q", &p.uav_alias, address_of(&uav_alias)},
  };
  for (const Replacement& r : replacements)
    if (!title::same(base, *r.f))
      return std::format("{} at title+{:#x} is not the code the table names (pieces)", r.name, r.f->rva);
  for (const game::hooks::Load& l : p.loads)
    if (!title::same(base + l.rva, l.old) || l.new_.size() != l.old.size())
      return std::format("the load at title+{:#x} is not the code the table names (pieces)", l.rva);
  g_at = At{.p = p, .base = base};
  layer::pieces_classes(base + p.globals.placed_vtable, base + p.globals.vertex_vtable);
  for (const game::hooks::Load& l : p.loads) {
    if (const auto r = detour::patch(base + l.rva, l.old, l.new_); !r)
      return std::format("the load at title+{:#x} not rewritten after it was compared: {}", l.rva, why(r.error()));
  }
  say(Level::Debug, "hook: {} loads of a buffer's memory as a root view's address read +0x38 (pieces)", p.loads.size());
  for (const Replacement& r : replacements) {
    if (const auto done = title::replace_at(base, *r.f, r.hook); done) {
      say(Level::Debug, "hook: {} at title+{:#x} replaced (pieces)", r.name, r.f->rva);
    } else {
      return std::format(
          "{} at title+{:#x} not replaced after its entry was compared: {}; the pieces would be half placed", r.name,
          r.f->rva, why(done.error()));
    }
  }
  layer::rootsize_hooked();
  return std::nullopt;
}

}  // namespace larp::app::title_hooks::pieces
