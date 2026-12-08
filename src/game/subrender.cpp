// The one build's subrender table (subrender.rs and subrender_table.rs,
// which a script wrote from its scan of the build). Every rva, byte and
// offset is as in the Rust tables; the members are in declaration order.
#include "larp/game/subrender.h"

#include <array>
#include <cstddef>
#include <optional>
#include <span>

#include "larp/core/base.h"
#include "larp/game/builds.h"

// Non-empty static slices (an empty one is `{}`).
#define B(...) (::larp::game::detail::slice<::larp::u8, __VA_ARGS__>())
#define U(...) (::larp::game::detail::slice<::larp::usize, __VA_ARGS__>())
#define U32S(...) (::larp::game::detail::slice<::larp::u32, __VA_ARGS__>())
#define I(...) (::larp::game::detail::slice<std::ptrdiff_t, __VA_ARGS__>())
#define CALL(rva_, ...) \
  CallSite { .rva = rva_, .bytes = {{__VA_ARGS__}} }

namespace larp::game::subrender {
namespace {

constexpr Table t(usize rva, usize len, usize stride, std::span<const usize> rows, By by,
                  Fill fill, u32 sites, std::span<const u32> extra = {},
                  std::span<const Tuple2<u32, i32>> fields = {},
                  std::span<const usize> fix = {}) noexcept {
  return Table{.rva = rva,
               .len = len,
               .stride = stride,
               .rows = rows,
               .by = by,
               .fill = fill,
               .sites = sites,
               .extra = extra,
               .fields = fields,
               .fix = fix};
}

constexpr Site site(usize rva, std::span<const u8> old) noexcept {
  return Site{.rva = rva, .old = old};
}

constexpr Built built(CallSite call, usize stride, By by, Act act,
                      std::span<const std::ptrdiff_t> rows, std::optional<usize> into) noexcept {
  return Built{.call = call, .stride = stride, .by = by, .act = act, .rows = rows, .into = into};
}

constexpr Tuple2<u32, i32> EMBEDDED_U32_FIELDS[] = {
    {0x53755E, 0x1E8},
    {0x4EA6662, 0x1E8},
    {0x55BC90D, 0x1E8},
};

constexpr Table TABLES[] = {
    t(0x75E75A0, 0x30, 8, U(0x0), By::Slot, Fill::Zero, 7),  // slot_staging_srvs
    t(0x78A9C00, 0x1E00, 1280, U(0x0), By::Slot, Fill::Copy, 81, {}, {}, U(0x8, 0x190)),  // slot_state_1280b
    t(0x84A3600, 0x23F0, 1840, U(0x0), By::Worker, Fill::Zero, 11),  // worker_viewports_1484a3600
    t(0x87669C0, 0x38, 8, U(0x0), By::Slot, Fill::Zero, 53),  // slot_viewport_ptrs
    t(0x8767770, 0x23F0, 1840, U(0x0), By::Worker, Fill::Zero, 17),  // worker_viewports_148767770
    t(0x87703E0, 0xDA70, 3728, U(0x0, 0x48D0, 0x91A0), By::Worker, Fill::Copy, 79),  // worker_objs_e90
    t(0x8FEF390, 0x14040, 13664, U(0x0), By::Slot, Fill::Copy, 13),  // slot_state_13664b
    t(0x6891A10, 0x14, 4, U(0x0), By::Worker, Fill::Ones, 4),  // pass_vbuf_buffer_index
    t(0x75EAC00, 0x58, 4, U(0x0, 0x1C, 0x38), By::Slot, Fill::Copy, 17),  // slot_mask_records
    t(0x84DCBA8, 0x14, 4, U(0x0), By::Worker, Fill::Zero, 5, {}, EMBEDDED_U32_FIELDS),  // embedded_u32_1484dcba8
    t(0x9DD8F38, 0x28, 8, U(0x0), By::Worker, Fill::Zero, 0, U32S(0x5338D1A)),  // embedded_qwords_149dd8f38
    t(0x68B6EA0, 0x18, 4, U(0x0), By::Slot, Fill::Copy, 3),  // slot_u32_1468b6ea0
    t(0x6B4D702, 0x5, 1, U(0x0), By::Worker, Fill::Zero, 3),  // worker_bytes_146b4d702
    t(0x75DEFC0, 0x28, 8, U(0x0), By::Thread, Fill::Zero, 12),  // worker_wait_sems
    t(0x75EACC0, 0x14, 4, U(0x0), By::Worker, Fill::Zero, 5),  // pass_vbuf_record_counter
    t(0x75EACE0, 0x14, 4, U(0x0), By::Worker, Fill::Zero, 8),  // pass_vbuf_mode
    t(0x7658960, 0x6, 1, U(0x0), By::Slot, Fill::Copy, 3),  // slot_bytes_147658960
    t(0x77AEBE8, 0x12, 1, U(0x0, 0xC), By::Slot, Fill::Copy, 11),  // slot_flags_a_b
    t(0x84A1030, 0x23F0, 1840, U(0x0), By::Worker, Fill::Zero, 8),  // worker_1840_1484a1030
    t(0x84A3420, 0x28, 8, U(0x0), By::Worker, Fill::Zero, 3),  // worker_qwords_1484a3420
    t(0x85283E0, 0x14, 4, U(0x0), By::Worker, Fill::Zero, 2),  // worker_u32_1485283e0
    t(0x8528400, 0x28, 8, U(0x0), By::Worker, Fill::Zero, 1),  // worker_qwords_148528400
    t(0x8528430, 0x28, 8, U(0x0), By::Worker, Fill::Zero, 2),  // worker_qwords_148528430
    t(0x8528460, 0x50, 16, U(0x0), By::Worker, Fill::Zero, 2),  // worker_16b_148528460
    t(0x855A520, 0x23F0, 1840, U(0x0), By::Worker, Fill::Zero, 6),  // worker_1840_14855a520
    t(0x855D060, 0x23F0, 1840, U(0x0), By::Worker, Fill::Zero, 6),  // worker_1840_14855d060
    t(0x8767740, 0x5, 1, U(0x0), By::Worker, Fill::Zero, 3),  // worker_bytes_148767740
    t(0x8767745, 0x5, 1, U(0x0), By::Worker, Fill::Zero, 3),  // worker_bytes_148767745
    t(0x876FEB0, 0x140, 64, U(0x0), By::Worker, Fill::Zero, 3),  // worker_64b_14876feb0
    t(0x876FFF0, 0x50, 16, U(0x0), By::Worker, Fill::Zero, 3),  // worker_16b_14876fff0
    t(0x8770040, 0x50, 16, U(0x0), By::Worker, Fill::Zero, 25),  // worker_16b_148770040
    t(0x87BAA00, 0x168, 72, U(0x0), By::Worker, Fill::Zero, 19),  // worker_72b_1487baa00
    t(0x8FCA220, 0x300, 128, U(0x0), By::Slot, Fill::Copy, 96),  // skel_draw_constants
    t(0x8FCA520, 0x198, 68, U(0x0), By::Slot, Fill::Copy, 30),  // slot_state_68b
    t(0x8FCA6C0, 0x7F8, 340, U(0x0), By::Slot, Fill::Copy, 28),  // slot_state_340b
    t(0x8FCAEC0, 0x2FE8, 2044, U(0x0), By::Slot, Fill::Copy, 132),  // slot_state_2044b
    t(0x8FCDEB0, 0xF60, 656, U(0x0), By::Slot, Fill::Copy, 83),  // slot_state_656b
    t(0x8FCEE10, 0x48, 12, U(0x0), By::Slot, Fill::Copy, 8),  // slot_state_12b
    t(0x8FCEE60, 0x6C0, 288, U(0x0), By::Slot, Fill::Copy, 78),  // slot_state_288b
    t(0x8FCF520, 0x198, 68, U(0x0), By::Slot, Fill::Copy, 16),  // slot_state_68b_b
    t(0x8FCF880, 0x48, 4, U(0x0, 0x18, 0x30), By::Slot, Fill::Copy, 3251),  // slot_dirty
    t(0x8FCF8D4, 0x6, 1, U(0x0), By::Slot, Fill::Copy, 6),  // slot_bytes_148fcf8d4
    t(0x8FCF8E0, 0x18, 4, U(0x0), By::Slot, Fill::Copy, 12),  // slot_u32_148fcf8e0
    t(0x8FCF900, 0x18, 4, U(0x0), By::Slot, Fill::Copy, 4),  // slot_u32_148fcf900
    t(0x908F660, 0x30, 8, U(0x0), By::Slot, Fill::Copy, 6),  // slot_qwords_14908f660
    t(0x908F690, 0x30, 8, U(0x0), By::Slot, Fill::Copy, 6),  // slot_qwords_14908f690
    t(0x9C3B750, 0x14, 4, U(0x0), By::Worker, Fill::Ones, 4),  // worker_u32_149c3b750
    t(0x9C3B770, 0x14, 4, U(0x0), By::Worker, Fill::Ones, 9),  // worker_u32_149c3b770
    t(0xA942F20, 0x5, 1, U(0x0), By::Worker, Fill::Zero, 17),  // worker_bytes_14a942f20
    t(0xA942F30, 0x50, 16, U(0x0), By::Worker, Fill::Zero, 7),  // worker_16b_14a942f30
    t(0x9C3D670, 0x140, 64, U(0x0), By::Thread, Fill::Zero, 5),  // subrender_workers
    t(0x9C3D7F0, 0x14, 4, U(0x0), By::Rank, Fill::Zero, 8),  // subrender_rank_budget
};

constexpr usize RESET_TABLE = 47;
constexpr usize DIRTY_TABLE = 40;
constexpr usize SEMAPHORE_TABLE = 13;
constexpr usize STAGING_TABLE = 0;
constexpr usize VIEWPORT_POINTERS_TABLE = 3;

constexpr Tuple2<usize, u32> REPLAY[] = {
    {0x206EA0, 0x0}, {0x209050, 0x800}, {0x8CBED0, 0x0}, {0x8CC5D0, 0x0}, {0x978E60, 0x0}, {0xA689C0, 0x0},
    {0xFF0120, 0x410}, {0x1034A30, 0x0}, {0x1181470, 0x0}, {0x11818D0, 0x0}, {0x15BFC30, 0x0}, {0x175E380, 0x0},
    {0x204FEC0, 0x0}, {0x2050590, 0x0}, {0x2053340, 0x0}, {0x2053670, 0x0}, {0x2053D20, 0x0}, {0x20543E0, 0x0},
    {0x2054740, 0x0}, {0x37510C0, 0x0}, {0x37517B0, 0x0}, {0x37521B0, 0x0}, {0x4E35520, 0x0}, {0x4E55390, 0x0},
    {0x4E55600, 0x0}, {0x4E55D80, 0x0}, {0x4E565A0, 0x0}, {0x4E57340, 0x0}, {0x4E7BD10, 0x0}, {0x4E96E50, 0x0},
    {0x4EFBE60, 0x0}, {0x4F192A0, 0x100}, {0x4F19610, 0x100}, {0x4F199D0, 0x100}, {0x4F19DC0, 0x100}, {0x4F4DC10, 0x0},
    {0x4FA7AD0, 0x618}, {0x4FA8650, 0x0}, {0x4FA8840, 0x618}, {0x5004200, 0x800}, {0x5004850, 0x800}, {0x5004C30, 0x800},
    {0x50050D0, 0x0}, {0x5005BC0, 0x800}, {0x50178C0, 0x0}, {0x5095490, 0x0}, {0x5095DE0, 0x0}, {0x5096530, 0x0},
    {0x50CD410, 0x0}, {0x50CF790, 0x0}, {0x50D2200, 0x0}, {0x50D30E0, 0x0}, {0x50D3FC0, 0x0}, {0x50D4700, 0x0},
    {0x50D4DC0, 0x0}, {0x50D54E0, 0x0}, {0x50D6C20, 0x0}, {0x50D75D0, 0x0}, {0x51DA8C0, 0x0}, {0x51FAB80, 0x0},
    {0x5216120, 0x0}, {0x52168A0, 0x0}, {0x525C1F0, 0x0}, {0x525CB20, 0x0}, {0x5339BE0, 0x20}, {0x5339F90, 0x0},
    {0x533A630, 0x0}, {0x533ADA0, 0x0}, {0x533B480, 0x0}, {0x533BB70, 0x0}, {0x533C260, 0x0}, {0x533C970, 0x0},
    {0x533D270, 0x0}, {0x533DB70, 0x0}, {0x533E470, 0x0}, {0x533ED70, 0x0}, {0x533F4A0, 0x0}, {0x533FE70, 0x0},
    {0x5340B70, 0x0}, {0x5341290, 0x0}, {0x53419F0, 0x0}, {0x5342B30, 0x0}, {0x5343C80, 0x0}, {0x53B3B70, 0x0},
    {0x53C8630, 0x0}, {0x53C8F20, 0x0}, {0x53CB980, 0x0}, {0x550DC10, 0x0}, {0x557CD60, 0x0}, {0x557D730, 0x0},
    {0x557DE80, 0x0}, {0x557E540, 0x0}, {0x557EC50, 0x0}, {0x557F310, 0x0}, {0x557F9D0, 0x0}, {0x5580080, 0x0},
    {0x5580730, 0x0}, {0x5580DE0, 0x0}, {0x5581630, 0x0}, {0x5581DC0, 0x0},
};

constexpr Tuple2<usize, usize> PARTICLE_USES[] = {
    {0xC530A, 0},
    {0x4DE565F, 0},
    {0x4F5DD35, 0},
    {0xC5335, 1},
    {0x4AA60D, 1},
    {0x4AA666, 1},
    {0x4AA698, 1},
    {0x4F5DD60, 1},
    {0x5338C0E, 2},
};

constexpr Built BUILT[] = {
    // `frame_viewport_ctor_q` on element 4 of a static array of viewports by
    // worker: a static initialiser's, and three a function builds at its
    // first call on the thread that makes it.
    built(CALL(0x325'219D, 0xE8, 0xFE, 0xF5, 0xF7, 0x01), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x32B'2E09, 0xE8, 0x92, 0xE9, 0xF1, 0x01), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x32B'439B, 0xE8, 0x00, 0xD4, 0xF1, 0x01), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x106'5E98, 0xE8, 0x03, 0xB9, 0x16, 0x04), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x354'C846, 0xE8, 0x55, 0x4F, 0xC8, 0x01), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    // The last write to element 4 where two of them are rewritten at every
    // call of their user.
    built(CALL(0x106'5707, 0xE8, 0x54, 0xAE, 0xED, 0x04), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x1D'C3DE, 0xE8, 0x5D, 0x57, 0xFF, 0x04), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    // The render-phase objects' viewports by worker (post effects, alpha,
    // mirror, and the G-buffer's three arrays): element 4 in the
    // constructor, and in the method that rewrites all of them every frame,
    // where its last call sits on the second array's element.
    built(CALL(0x5D4'48D7, 0xE8, 0xC4, 0xCE, 0x48, 0xFF), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x32B'5CB1, 0xE8, 0xEA, 0xBA, 0xF1, 0x01), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x1D1'8650, 0xE8, 0x0B, 0x7F, 0x22, 0x04), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x5C0'C668, 0xE8, 0x33, 0x51, 0x5C, 0xFF), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x5C0'C6A4, 0xE8, 0xF7, 0x50, 0x5C, 0xFF), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x5C0'C6E0, 0xE8, 0xBB, 0x50, 0x5C, 0xFF), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x200'EC63, 0xE8, 0xE8, 0x6B, 0x34, 0x03), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x557'74CC, 0xE8, 0x7F, 0xE3, 0xDD, 0xFF), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0xCD'FE4D, 0xE8, 0x0E, 0x07, 0x26, 0x05), 0x730, By::Worker, Act::Copy, I(0), std::nullopt),
    built(CALL(0x65'4996, 0xE8, 0xA5, 0xD1, 0xB7, 0x04), 0x730, By::Worker, Act::Copy, I(-0x23F0, 0, 0x23F0), std::nullopt),
    // `desc_view_pool_alloc_thunk(&handle)` for slot 5's staging descriptor:
    // the handle comes back in a temporary.
    built(CALL(0x247'92E5, 0xE8, 0x76, 0x4B, 0xBF, 0xFD), 8, By::Slot, Act::Call, I(0), usize{STAGING_TABLE}),
};

// The four render-phase objects, as long as index byte 25 needs.
constexpr Tuple2<Site, u32> GROWN[] = {
    {site(0x1D8'86E7, B(0xB9, 0x90, 0x2B, 0x00, 0x00)), 0xC260},
    {site(0x32B'0B04, B(0xBA, 0x90, 0x2B, 0x00, 0x00)), 0xC260},
    {site(0x1D8'8669, B(0xB9, 0xE0, 0x2B, 0x00, 0x00)), 0xC2A0},
    {site(0x32B'9E34, B(0xBA, 0xE0, 0x2B, 0x00, 0x00)), 0xC2A0},
    {site(0x1D8'85FF, B(0xB9, 0x60, 0x99, 0x00, 0x00)), 0xC290},
    {site(0x329'B604, B(0xBA, 0x60, 0x99, 0x00, 0x00)), 0xC290},
    {site(0x1D8'81A5, B(0xB9, 0xC0, 0x73, 0x00, 0x00)), 0x1'1510},
    {site(0x329'6154, B(0xBA, 0xC0, 0x73, 0x00, 0x00)), 0x1'1510},
};

}  // namespace

constinit const Subrender SUBRENDER = {
    .tables = TABLES,
    .wait_semaphores = SEMAPHORE_TABLE,
    .semaphore_create = 0x166'2430,
    .replay = REPLAY,
    .dirty_words = DIRTY_TABLE,
    .run_phases = 0x43C'38A0,
    .count = site(0x43C'38DC, B(0xC7, 0x05, 0x7A, 0x9D, 0x87, 0x05, 0x05, 0x00, 0x00, 0x00)),
    .index_store = site(0x43C'41DB, B(0xC6, 0x80, 0x10, 0x11, 0x00, 0x00, 0x01)),
    .tag_index = site(0x3'7A5D, B(0x44, 0x0F, 0xB6, 0x90, 0x94, 0x12, 0x00, 0x00)),
    .rank_bounds = {{
        site(0x55C'C060, B(0x41, 0x83, 0xF9, 0x04)),
        site(0x55C'C066, B(0x41, 0x83, 0xFA, 0x04)),
        site(0x4DE'B657, B(0x48, 0x83, 0xF8, 0x04)),
    }},
    .async_compute = site(0x19F'4F78, B(0xC6, 0x05, 0xDA, 0xE9, 0xF4, 0x08, 0x01)),
    .async_queue = AsyncQueue{
        .alloc = site(0x247'89AC, B(0xB9, 0x60, 0x08, 0x00, 0x00)),
        .free = site(0x248'B607, B(0xBA, 0x60, 0x08, 0x00, 0x00)),
        .size = 0x860,
        .construct = CALL(0x247'89C8, 0xE8, 0xA3, 0x1C, 0x00, 0x00),
        .events_at = 0x830,
        .event_create = 0x19E'CD00,
    },
    .context_slots = site(0x247'0CE4, B(0xC6, 0x05, 0x91, 0xCE, 0x16, 0x05, 0x1F)),
    .track_slots = {{
        site(0x4DB'D74D, B(0x4D, 0x8B, 0x64, 0xFD, 0x00)),
        site(0x4DB'D7E0, B(0x4D, 0x89, 0x64, 0xFD, 0x00)),
        site(0x4DB'D7E9, B(0x49, 0xC7, 0x44, 0xFD, 0x28, 0x00, 0x00, 0x00, 0x00)),
        site(0x4DB'E4EF, B(0x4B, 0x8B, 0x5C, 0xE6, 0x28)),
        site(0x4DB'E572, B(0x4B, 0x89, 0x5C, 0xE6, 0x28)),
        site(0x4DB'E57C, B(0x4B, 0xC7, 0x04, 0xE6, 0x00, 0x00, 0x00, 0x00)),
    }},
    .shadow_views = {{
        site(0x106'4B45, B(0x48, 0x8B, 0x04, 0x10, 0x4C, 0x8B, 0x24, 0xC8)),
        site(0x106'5347, B(0x48, 0x8B, 0x04, 0x10, 0x4C, 0x8B, 0x3C, 0xC8)),
    }},
    .track_made = CALL(0x48'D881, 0xE8, 0xFA, 0x2C, 0xAB, 0x05),
    .built = BUILT,
    .slot_viewports = SlotViewports{
        .table = VIEWPORT_POINTERS_TABLE,
        .create = 0x580'45B0,
        .refresh = 0x249'3310,
        .allocate = 0x4F9'7130,
        .size = 0x730,
    },
    .grown = GROWN,
    .reset = {0x51'1AF0, RESET_TABLE},
    .particles = Particles{
        .alloc = site(0x15E'08D1, B(0xB9, 0xB0, 0xB7, 0x02, 0x00)),
        .free = site(0x4AD'E444, B(0xBA, 0xB0, 0xB7, 0x02, 0x00)),
        .size = 0x2'B7B0,
        .constructor = 0x58A'4210,
        .arrays = {{{0x2'95E8, 4, 0xFF}, {0x2'95FC, 4, 0xFF}, {0x2'9610, 1, 0}}},
        .uses = PARTICLE_USES,
    },
    .flag_at = 0x1110,
    .index_at = 0x1294,
    // Far enough up that an added thread's element lies behind everything of
    // the build's in the arrays that have rows or fields behind them (the
    // dirty words' three rows of six; a phase object's viewports with its
    // other fields after them), and five in a row because rows of five and
    // of six lie back to back: two index bytes 5, 6, 7, 10, 12 or 14 apart
    // would share an element.
    .added = B(21, 22, 23, 24, 25),
};

}  // namespace larp::game::subrender
