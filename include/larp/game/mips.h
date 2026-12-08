// Streamed textures' functions that name memory, by build: the title
// functions replaced whole (each with its first instructions, compared before
// the replacement's jump is written), the title functions the replacements
// call and the title's globals they read. Offsets are for one exact
// executable.
#pragma once

#include <array>
#include <string_view>

#include "larp/core/base.h"
#include "larp/game/builds.h"
#include "larp/game/hooks.h"  // hooks::Function; declares mips::CallSite

namespace larp::game::mips {

using hooks::Function;

/// Where a fill finds its texture.
struct ViewTexture {
  enum class Tag : u8 {
    /// The title's global that holds it (`rva`).
    Global,
    /// A getter of no argument (`call`); `thrice`: called to test, then for
    /// the texture, then for the texture whose swizzle picks the layout.
    Getter,
  };
  Tag tag = Tag::Global;
  usize rva = 0;
  usize call = 0;
  bool thrice = false;

  static constexpr ViewTexture global(usize rva) noexcept {
    ViewTexture t;
    t.tag = Tag::Global;
    t.rva = rva;
    return t;
  }
  static constexpr ViewTexture getter(usize call, bool thrice) noexcept {
    ViewTexture t;
    t.tag = Tag::Getter;
    t.call = call;
    t.thrice = thrice;
    return t;
  }
};

/// The fill's entry of g_tex_cpu_view_layouts_q (10 more for a texture of
/// swizzle mode 9).
struct ViewLayout {
  enum class Tag : u8 {
    /// Entry `entry`.
    Fixed,
    /// Entry `at` for a texture `height` rows high (the view's height then
    /// the constant), else `otherwise`.
    ByHeight,
  };
  Tag tag = Tag::Fixed;
  usize entry = 0;
  u16 height = 0;
  usize at = 0;
  usize otherwise = 0;

  static constexpr ViewLayout fixed(usize entry) noexcept {
    ViewLayout l;
    l.tag = Tag::Fixed;
    l.entry = entry;
    return l;
  }
  static constexpr ViewLayout by_height(u16 height, usize at, usize otherwise) noexcept {
    ViewLayout l;
    l.tag = Tag::ByHeight;
    l.height = height;
    l.at = at;
    l.otherwise = otherwise;
    return l;
  }
};

/// A CPU sampler view's fill: the view (its address: +8 the texels' address,
/// +16 width | height << 32, +24 the layout object), where the fill finds its
/// texture, and which of g_tex_cpu_view_layouts_q it gives the view.
#define LARP_GAME_MIPS_VIEW_FILL_FIELDS(F) \
  F(function, Function)                    \
  F(view, usize)                           \
  F(texture, ViewTexture)                  \
  F(layout, ViewLayout)
LARP_GAME_STRUCT(ViewFill, LARP_GAME_MIPS_VIEW_FILL_FIELDS);

/// Title functions the replacements call, by offset in the image; each
/// signature as read in the database.
#define LARP_GAME_MIPS_CALLS_FIELDS(F)                                        \
  /* xmem_stream_pool_release(bytes): g_mem_stream_pool_used -= bytes      */ \
  /* under the pager's lock.                                               */ \
  F(pool_release, usize)                                                      \
  /* xmem_mip_round_alloc_size(bytes) -> bytes. */                            \
  F(round_size, usize)                                                        \
  /* tex_mip_file_offset_q(texinfo, level entry) -> file offset. */           \
  F(file_offset, usize)                                                       \
  /* tex_mip_file_object_q(file index) -> file. */                            \
  F(file_object, usize)                                                       \
  /* xmem_stream_read_to_address_q(file, file offset, destination,         */ \
  /* destination offset, size).                                            */ \
  F(read, usize)                                                              \
  /* xmem_stream_issued_seq() -> seq. */                                      \
  F(issued_seq, usize)                                                        \
  /* tex_create_thunk(owner, desc, cpu, mapping, placement, bind, gpu,     */ \
  /* clear, packed, existing) -> texture.                                  */ \
  F(create_texture, usize)                                                    \
  /* tex_mip_texinfo_name_hash(texinfo) -> u64. */                            \
  F(name_hash, usize)                                                         \
  /* tex_take_storage_or_release_deferred_q(texture, from). */                \
  F(take_storage, usize)                                                      \
  /* tex_release_ref(texture). */                                             \
  F(release_ref, usize)                                                       \
  /* desc_texture_srv_set_min_mip(texture, mode, first level). */             \
  F(set_min_mip, usize)                                                       \
  /* tex_mip_slot_srv_set_min_mip(slot index, first level). */                \
  F(slot_set_min_mip, usize)                                                  \
  /* tex_mip_class_level_bytes(class key, level entry) -> bytes. */           \
  F(level_bytes, usize)                                                       \
  /* tex_mip_slot_requested_bytes_q(class key, slot index) -> bytes. */       \
  F(requested_bytes, usize)                                                   \
  /* tex_mip_slot_push_free_q(texinfo). */                                    \
  F(push_free, usize)                                                         \
  /* tex_desc_to_d3d_desc_thunk(out, rage_tex_desc, bind, allow swizzle):  */ \
  /* the console's 56-byte resource description.                           */ \
  F(d3d_desc, usize)                                                          \
  /* desc_view_pool_alloc_thunk(&slot). */                                    \
  F(view_alloc, usize)                                                        \
  /* desc_create_srv(resource, view desc, slot). */                           \
  F(create_srv, usize)                                                        \
  /* sub_144ECC890(out, view desc): the view description (40 bytes) as the */ \
  /* console's 16 dwords of device method 0x230.                           */ \
  F(view_desc, usize)                                                         \
  /* desc_create_placed_srv(resource desc, view desc, slot): device method */ \
  /* 0x230, then desc_publish_record(slot, 0).                             */ \
  F(create_placed_srv, usize)                                                 \
  /* desc_publish_record(slot, to the sampler heap). */                       \
  F(publish_record, usize)                                                    \
  /* sub_144E3EE00(dictionary) -> bool: the dictionary is loaded. */          \
  F(dict_ready, usize)                                                        \
  /* tex_mip_slot_texture_by_hash_in_dict_q(dictionary, hash) -> texture. */  \
  F(texture_by_hash, usize)                                                   \
  /* tex_readback_item_create_level0_q(texture) -> item. */                   \
  F(readback_item, usize)                                                     \
  /* sub_141F79130(item): frees the item's copy destination (+0x50). */       \
  F(item_free_dest, usize)                                                    \
  /* sub_1418EF680(item): the item's destructor (vt+8) with delete. */        \
  F(item_free, usize)                                                         \
  /* d3dx_format_bits_per_element_q(format) -> bits. */                       \
  F(bits_per_element, usize)                                                  \
  /* tex_xg_layout_linear_offset_vfn_q: the layout object's vt+24 that a   */ \
  /* readback item's plain-image mode reads rows with.                     */ \
  F(linear_offset, usize)                                                     \
  /* sub_1455DB994(): the calling thread's static TLS block made, where    */ \
  /* its byte +8 is 0.                                                     */ \
  F(tls_init, usize)                                                          \
  /* gbuf_resource_place_base(object, &map). */                               \
  F(place_base, usize)                                                        \
  /* tex_needs_state_track(bind) -> bool. */                                  \
  F(needs_state_track, usize)                                                 \
  /* tex_alloc_state_track(texture, levels, slices, bind). */                 \
  F(alloc_state_track, usize)                                                 \
  /* tex_desc_plain_size_q(rage_tex_desc) -> bytes: every level's bytes,   */ \
  /* times the slices.                                                     */ \
  F(plain_size, usize)                                                        \
  /* tex_create_d3d_resource(texture, placement) -> bool. */                  \
  F(create_resource, usize)                                                   \
  /* tex_view_object_init_q(view): the texture's view object's vtable. */     \
  F(view_init, usize)                                                         \
  /* tex_view_params_clamp(texture, packed out, params). */                   \
  F(view_params_clamp, usize)                                                 \
  /* tex_cpu_address_of_q(memory, resource) -> address. */                    \
  F(cpu_address_of, usize)                                                    \
  /* tex_release_parts(parts). */                                             \
  F(release_parts, usize)                                                     \
  /* gctx_texture_readback_sync_level_q(texture, level, copy out) -> item. */ \
  F(readback_sync_level, usize)                                               \
  /* xmem_new16(bytes) -> memory. */                                          \
  F(new16, usize)                                                             \
  /* tex_readback_item_free_copied_src_q(item): frees +0x18 when the item  */ \
  /* copied out (+0x49).                                                   */ \
  F(item_free_source, usize)                                                  \
  /* array_ptr_reserve_q(array, count): {+0 capacity, +4 count, +8 items}. */ \
  F(array_reserve, usize)                                                     \
  /* The plain image's measures at a level: tex_level_row_pitch_q(width,   */ \
  /* format, level), tex_level_slice_pitch_q(rage_tex_desc, level),        */ \
  /* tex_level_extent_aligned_q(extent, format, level),                    */ \
  /* tex_level_depth_q(depth, dimension, level).                           */ \
  F(row_pitch, usize)                                                         \
  F(slice_pitch, usize)                                                       \
  F(level_extent, usize)                                                      \
  F(level_depth, usize)                                                       \
  /* archetype_drawable_q(archetype) -> drawable: by the archetype's kind  */ \
  /* (+132) and index (+88), from its store; 0 while not loaded.           */ \
  F(archetype_drawable, usize)                                                \
  /* The allocator of the calling thread: sub_144D9C140(alignment, bytes)  */ \
  /* -> memory and j_j_xmem_free_any_allocator_0(memory).                  */ \
  F(alloc_aligned, usize)                                                     \
  F(free, usize)
LARP_GAME_STRUCT(Calls, LARP_GAME_MIPS_CALLS_FIELDS);

/// Title globals, by offset in the image.
#define LARP_GAME_MIPS_GLOBALS_FIELDS(F)                                      \
  /* g_tex_mip_class_table (56-byte classes, the array itself) and         */ \
  /* g_tex_mip_slots (a pointer to the 16-byte slots).                     */ \
  F(classes, usize)                                                           \
  F(slots, usize)                                                             \
  /* g_tex_mip_jobs_pending and g_tex_mip_jobs_reading with its tail. */      \
  F(jobs_pending, usize)                                                      \
  F(jobs_reading, usize)                                                      \
  F(jobs_reading_tail, usize)                                                 \
  /* word_14A943AB8: a texture is tracked (has a resource object of its    */ \
  /* own) when its +0x12 minus 1 is below this u16.                        */ \
  F(tracked, usize)                                                           \
  /* The one mip texture the CPU reads: the done flag (byte), the          */ \
  /* dictionary (u32), the texture and the item (pointers), the table of   */ \
  /* 16-byte texels.                                                       */ \
  F(readback_done, usize)                                                     \
  F(readback_dict, usize)                                                     \
  F(readback_texture, usize)                                                  \
  F(readback_item, usize)                                                     \
  F(readback_table, usize)                                                    \
  /* The name hash the reader finds its texture by (an immediate in its    */ \
  /* code), and TlsIndex, the title's static TLS slot (u32).               */ \
  F(readback_hash, u64)                                                       \
  F(tls_index, usize)                                                         \
  /* The loaded texture's vtable, the view parameters' 16 bytes that show  */ \
  /* every level and slice, the import slot of VirtualFree,                */ \
  /* g_tex_cpu_view_layouts_q (20 pointers) and the XG layout object's     */ \
  /* vtable.                                                               */ \
  F(loaded_vtable, usize)                                                     \
  F(view_params_all, usize)                                                   \
  F(virtual_free, usize)                                                      \
  F(view_layouts, usize)                                                      \
  F(layout_vtable, usize)                                                     \
  /* qword_14999E9E0: the view of the default texture that stands in where */ \
  /* an object's texture is missing.                                       */ \
  F(default_view, usize)                                                      \
  /* g_tex_mip_files: the registered mip files' records (56 bytes; +0 the  */ \
  /* file's texinfos, 8 bytes each; +36 the hash of the file's path), an   */ \
  /* array of pointers indexed by a texinfo's byte +4.                     */ \
  F(files, usize)
LARP_GAME_STRUCT(Globals, LARP_GAME_MIPS_GLOBALS_FIELDS);

/// The replaced functions.
#define LARP_GAME_MIPS_MIPS_FIELDS(F)                                         \
  /* BLAKE3 of the original executable, hex. */                               \
  F(blake3, std::string_view)                                                 \
  /* tex_mip_residency_update_q(job) -> issued seq, with what only it      */ \
  /* calls.                                                                */ \
  F(residency_update, Function)                                               \
  /* tex_mip_release_levels_q(texinfo, entry). */                             \
  F(release_levels, Function)                                                 \
  /* tex_mip_release_ready_q(class key, levels, old memory) -> bool. */       \
  F(release_ready, Function)                                                  \
  /* tex_mip_drop_ready_q(texinfo, levels) -> bool. */                        \
  F(drop_ready, Function)                                                     \
  /* tex_mip_swap_in_levels(texinfo, entry). */                               \
  F(swap_in, Function)                                                        \
  /* tex_mip_slot_free_memory_q(texinfo, &slot.texture) -> texture, with   */ \
  /* tex_mip_free_fresh_range_q.                                           */ \
  F(slot_free_memory, Function)                                               \
  /* tex_get_gpu_address(texture) -> address. */                              \
  F(gpu_address, Function)                                                    \
  /* desc_write_texture_srv(view, texture, params) -> bool. */                \
  F(write_view, Function)                                                     \
  /* desc_rewrite_texture_srv_mip_range(view, first level, mode). */          \
  F(rewrite_view, Function)                                                   \
  /* tex_hashed_texture_readback_once_q(). */                                 \
  F(readback_once, Function)                                                  \
  /* tex_init_loaded_q(texture, &map) -> texture: a loaded texture's place */ \
  /* constructor.                                                          */ \
  F(init_loaded, Function)                                                    \
  /* tex_release(texture). */                                                 \
  F(release, Function)                                                        \
  /* The eight CPU sampler views' fills tex_cpu_view_fill_*_q(). */           \
  F(fills, std::array<ViewFill, 8>)                                           \
  /* tex_bc_readback_sync_level0_q(texture) -> block cache. */                \
  F(bc_level0, Function)                                                      \
  /* tex_wind_entry_level_readbacks_create_q(entry). */                       \
  F(wind_levels, Function)                                                    \
  /* tex_rows_u32_read_from_memory_q(object): the rows of dwords an        */ \
  /* archetype extension object keeps, read from a texture's memory.       */ \
  F(rows_from_memory, Function)                                               \
  /* The two calls inside tex_colour_ramp_sample_cpu_q 0x140779DA0 that    */ \
  /* are made to call the layer: of tex_cpu_address_of_q(memory, resource) */ \
  /* and of tex_xg_layout_create_q(description block).                     */ \
  F(ramp_address, CallSite)                                                   \
  F(ramp_layout, CallSite)                                                    \
  F(calls, Calls)                                                             \
  F(globals, Globals)
LARP_GAME_STRUCT(Mips, LARP_GAME_MIPS_MIPS_FIELDS);

/// The table of the build with this BLAKE3 hash (ASCII case-insensitive), or
/// nullptr if we have none for it.
[[nodiscard]] const Mips* mips(std::string_view blake3_hex) noexcept;

}  // namespace larp::game::mips
