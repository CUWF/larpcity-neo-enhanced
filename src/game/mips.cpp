// The streamed textures' table of each build we know (mips.rs). Every rva,
// byte and offset is as in the Rust table.
#include "larp/game/mips.h"

#include <array>
#include <span>
#include <string_view>

#include "larp/core/base.h"
#include "larp/game/builds.h"

// Non-empty static slices of bytes (an empty one is `{}`).
#define B(...) (::larp::game::detail::slice<::larp::u8, __VA_ARGS__>())
#define CALL(rva_, ...) \
  CallSite { .rva = rva_, .bytes = {{__VA_ARGS__}} }

namespace larp::game::mips {
namespace {

constexpr Function fn(usize rva, std::span<const u8> entry,
                      std::span<const usize> rip_relative = {}) noexcept {
  return Function{.rva = rva, .entry = entry, .rip_relative = rip_relative};
}

constexpr Mips MIPS[] = {Mips{
    .blake3 = "b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93",
    // push r15, r14, r13, r12.
    .residency_update = fn(0x12'2CE0, B(0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54)),
    // push r14, rsi, rdi, rbx; sub rsp, 28h.
    .release_levels = fn(0x12'1C70, B(0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28)),
    // push rsi; sub rsp, 20h; mov rsi, r8.
    .release_ready = fn(0x4FD'2620, B(0x56, 0x48, 0x83, 0xEC, 0x20, 0x4C, 0x89, 0xC6)),
    // push r15, r14, rsi, rdi, rbp, rbx.
    .drop_ready = fn(0x4FD'26E0, B(0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53)),
    // push rsi, rdi, rbp, rbx; movzx eax, word [rcx+6].
    .swap_in = fn(0x43C'4BF0, B(0x56, 0x57, 0x55, 0x53, 0x0F, 0xB7, 0x41, 0x06)),
    // push r15, r14, rsi, rdi, rbx.
    .slot_free_memory = fn(0x516'B5D0, B(0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53)),
    // sub rsp, 28h; mov rax, rcx.
    .gpu_address = fn(0x4EC'C8F0, B(0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xC8)),
    // push r14, rsi, rdi, rbp, rbx.
    .write_view = fn(0x501'F530, B(0x41, 0x56, 0x56, 0x57, 0x55, 0x53)),
    // push r14, rsi, rdi, rbp, rbx.
    .rewrite_view = fn(0x4EC'C510, B(0x41, 0x56, 0x56, 0x57, 0x55, 0x53)),
    // push r15, r14, r12, rsi, rdi, rbp, rbx.
    .readback_once = fn(0x12'3730, B(0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53)),
    // push rsi, rdi, rbp, rbx; sub rsp, 78h.
    .init_loaded = fn(0x32'5090, B(0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x78)),
    // push rsi; sub rsp, 40h.
    .release = fn(0x4FB'0460, B(0x56, 0x48, 0x83, 0xEC, 0x40)),
    // Each: push rsi; sub rsp, 20h; or sub rsp, 28h and the test of the
    // view's address (cmp qword [rip+disp], 0: never run again, so its
    // displacement needs no fixing).
    .fills = {{
        ViewFill{
            // tex_cpu_view_fill_rgba8_256x128_q
            .function = fn(0xB'4670,
                           B(0x48, 0x83, 0xEC, 0x28, 0x48, 0x83, 0x3D, 0x94, 0xBD, 0xE1, 0x07, 0x00)),
            .view = 0x7ED'0408,
            .texture = ViewTexture::global(0x7C8'4470),
            .layout = ViewLayout::fixed(8),
        },
        ViewFill{
            // tex_cpu_view_fill_heightmap_bc7_q
            .function = fn(0xB'46E0, B(0x56, 0x48, 0x83, 0xEC, 0x20)),
            .view = 0x7EC'8948,
            .texture = ViewTexture::getter(0x5CD'6EE0, true),
            .layout = ViewLayout::fixed(0),
        },
        ViewFill{
            // tex_cpu_view_fill_watersystemheightmap_q
            .function = fn(0xB'4760, B(0x56, 0x48, 0x83, 0xEC, 0x20)),
            .view = 0x7ED'03C8,
            .texture = ViewTexture::getter(0x504'3E10, true),
            .layout = ViewLayout::fixed(2),
        },
        ViewFill{
            // tex_cpu_view_fill_efc05bbf_q
            .function = fn(0x1F'2960, B(0x56, 0x48, 0x83, 0xEC, 0x20)),
            .view = 0x7EC'EB48,
            .texture = ViewTexture::getter(0x504'3D40, true),
            .layout = ViewLayout::fixed(3),
        },
        ViewFill{
            // tex_cpu_view_fill_9eaefcc6_q
            .function = fn(0x2D'EC90,
                           B(0x48, 0x83, 0xEC, 0x28, 0x48, 0x83, 0x3D, 0x94, 0x17, 0xBF, 0x07, 0x00)),
            .view = 0x7ED'0428,
            .texture = ViewTexture::global(0x7C8'4480),
            .layout = ViewLayout::fixed(9),
        },
        ViewFill{
            // tex_cpu_view_fill_98d5b7cd_q
            .function = fn(0x2E7'8200,
                           B(0x48, 0x83, 0xEC, 0x28, 0x48, 0x83, 0x3D, 0xC4, 0x1F, 0x05, 0x05, 0x00)),
            .view = 0x7EC'A1C8,
            .texture = ViewTexture::getter(0x504'3D70, false),
            .layout = ViewLayout::by_height(2112, 0, 5),
        },
        ViewFill{
            // tex_cpu_view_fill_f8abfe2d_q
            .function = fn(0x2E7'82A0,
                           B(0x48, 0x83, 0xEC, 0x28, 0x48, 0x83, 0x3D, 0xA4, 0x37, 0x05, 0x05, 0x00)),
            .view = 0x7EC'BA48,
            .texture = ViewTexture::getter(0x504'3CE0, false),
            .layout = ViewLayout::by_height(2112, 1, 6),
        },
        ViewFill{
            // tex_cpu_view_fill_230beef4_q
            .function = fn(0x2E7'8340,
                           B(0x48, 0x83, 0xEC, 0x28, 0x48, 0x83, 0x3D, 0xA4, 0x80, 0x05, 0x05, 0x00)),
            .view = 0x7ED'03E8,
            .texture = ViewTexture::getter(0x504'3D10, false),
            .layout = ViewLayout::by_height(1056, 4, 7),
        },
    }},
    // push rsi, rdi; sub rsp, 28h.
    .bc_level0 = fn(0x56E'1990, B(0x56, 0x57, 0x48, 0x83, 0xEC, 0x28)),
    // push r15, r14, rsi.
    .wind_levels = fn(0x97'82F0, B(0x41, 0x57, 0x41, 0x56, 0x56)),
    // push rbp, r15, r14.
    .rows_from_memory = fn(0x404'D770, B(0x55, 0x41, 0x57, 0x41, 0x56)),
    .ramp_address = CALL(0x77'A75D, 0xE8, 0xDE, 0x81, 0x85, 0x04),
    .ramp_layout = CALL(0x77'A876, 0xE8, 0x45, 0xF3, 0x1F, 0x00),
    .calls = Calls{
        .pool_release = 0x221'C130,
        .round_size = 0x4FD'2840,
        .file_offset = 0x4ED'31E0,
        .file_object = 0x55C'4FE0,
        .read = 0x19'41B0,
        .issued_seq = 0x19'40C0,
        .create_texture = 0x520'4E60,
        .name_hash = 0x50E'2130,
        .take_storage = 0x545'4CA0,
        .release_ref = 0x4FB'0380,
        .set_min_mip = 0x555'EB70,
        .slot_set_min_mip = 0x4EC'C4F0,
        .level_bytes = 0x3BD'D2C0,
        .requested_bytes = 0x43C'5080,
        .push_free = 0x516'B6B0,
        .d3d_desc = 0x4EC'C7F0,
        .view_alloc = 0x6'DE60,
        .create_srv = 0x16'4EE0,
        .view_desc = 0x4EC'C890,
        .create_placed_srv = 0x4EC'C800,
        .publish_record = 0x4EC'C830,
        .dict_ready = 0x4E3'EE00,
        .texture_by_hash = 0x2E'7220,
        .readback_item = 0x5CA'C460,
        .item_free_dest = 0x1F7'9130,
        .item_free = 0x18E'F680,
        .bits_per_element = 0x4D9'F3C0,
        .linear_offset = 0x248'4B50,
        .tls_init = 0x55D'B994,
        .place_base = 0x4EC'5580,
        .needs_state_track = 0x4EC'5500,
        .alloc_state_track = 0x48'D790,
        .plain_size = 0x97'9820,
        .create_resource = 0x193'DE10,
        .view_init = 0x4EC'5540,
        .view_params_clamp = 0x54D'BDA0,
        .cpu_address_of = 0x4FD'2940,
        .release_parts = 0x4FB'0540,
        .readback_sync_level = 0x97'9590,
        .new16 = 0x4F9'7130,
        .item_free_source = 0x97'9E00,
        .array_reserve = 0x579'1040,
        .row_pitch = 0x16F'7250,
        .slice_pitch = 0x16F'7280,
        .level_extent = 0x515'1F10,
        .level_depth = 0x97'9900,
        .archetype_drawable = 0x4E9'1330,
        .alloc_aligned = 0x4D9'C140,
        .free = 0x4D9'C130,
    },
    .globals = Globals{
        .classes = 0x9C3'E1D0,
        .slots = 0x9C3'E108,
        .jobs_pending = 0x9C3'D808,
        .jobs_reading = 0x9C3'D818,
        .jobs_reading_tail = 0x9C3'D820,
        .tracked = 0xA94'3AB8,
        .readback_done = 0x8D4'2B44,
        .readback_dict = 0x8D4'2B40,
        .readback_texture = 0x8D4'2B48,
        .readback_item = 0x8D4'2B50,
        .readback_table = 0x8D4'2B60,
        .readback_hash = 0xC4A9'C59F'29BB'24DD,
        .tls_index = 0x6E0'8B2C,
        .loaded_vtable = 0x61E'0370,
        .view_params_all = 0x615'C120,
        .virtual_free = 0x679'3A70,
        .view_layouts = 0x7EC'88A0,
        .layout_vtable = 0x61E'CEF0,
        .default_view = 0x999'E9E0,
        .files = 0x929'CF20,
    },
}};

}  // namespace

const Mips* mips(std::string_view blake3_hex) noexcept {
  for (const Mips& m : MIPS) {
    if (eq_ignore_ascii_case(m.blake3, blake3_hex)) return &m;
  }
  return nullptr;
}

}  // namespace larp::game::mips
