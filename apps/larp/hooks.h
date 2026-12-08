// Hooks in the title's own code, placed before it runs (port of apps/larp
// hooks.rs, pieces.rs, copyback.rs): the table for the build is
// `game::hooks`, the detours are the loader's, and what a hook learns goes
// to the GPU layer (layer.h).
//
// Each function takes the executable's BLAKE3 in hex and where its image is
// mapped, and is called once, before the title runs, in run.cpp's order
// (the Rust's run.rs). Those that return a text failed in a way that stops
// the run: the text says why.
#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/game/hooks.h"
#include "layer.h"

namespace larp::app::title_hooks {

// ---- hooks.cpp
void constant_uploads(std::string_view blake3_hex, uptr base);
void capacities(std::string_view blake3_hex, uptr base);
// `budget`: the pool budget the launch asked for in the title's place, bytes.
[[nodiscard]] std::optional<std::string> stream_pager(std::string_view blake3_hex, uptr base,
                                                      std::optional<u64> budget);
void streamed_final(std::string_view blake3_hex, uptr base);
// Only in a build that is a profiler's client; nothing otherwise.
void render_phases(std::string_view blake3_hex, uptr base);
void render_phases_create(std::string_view blake3_hex, uptr base);
void reflex(std::string_view blake3_hex, uptr base);
void global_tables(std::string_view blake3_hex, uptr base);
void descriptor_tables(std::string_view blake3_hex, uptr base);
void wcheap_final(std::string_view blake3_hex, uptr base);
void view_pool_free(std::string_view blake3_hex, uptr base);
void stream_band_choice(std::string_view blake3_hex, uptr base);
void settings(std::string_view blake3_hex, uptr base);
void rain_height_range(std::string_view blake3_hex, uptr base);
void video_planes(std::string_view blake3_hex, uptr base);
// For run.cpp's upscaler and ray-tracing builder import hooks (the Rust's
// run.rs `dlss` and `bvh_builder`): each says whether its detours are in.
[[nodiscard]] bool upscaler_mode(uptr base, const game::hooks::UpscalerMode& mode);
[[nodiscard]] bool camera_source(std::string_view blake3_hex, uptr base);
[[nodiscard]] bool bvh_memory(std::string_view blake3_hex, uptr base);

// ---- pieces.cpp, copyback.cpp
namespace pieces {
[[nodiscard]] std::optional<std::string> install(std::string_view blake3_hex, uptr base);
// The write-combined heap's release and unlock are hooked: the lock's event
// is told; with the ring fill hooked too (`creates`), the creation's.
void wcheap_hooked(bool creates) noexcept;
}  // namespace pieces
namespace copyback {
// After the mips' hooks.
[[nodiscard]] std::optional<std::string> install(std::string_view blake3_hex, uptr base);
// For `readback_dest`: whether the item's texture (its resource object) is
// one the card writes, and the block such an item reads; returns its size.
[[nodiscard]] bool card_written(uptr resource);
[[nodiscard]] u64 item_block(uptr item, uptr resource, uptr layout);
}  // namespace copyback

// ---- the layer's settings (larp-hle settings.rs), filled by its port.
// Until `set_settings_calls` is called the settings hooks are not placed
// (the title's settings are its own) and the back-buffer budget is the stock.
struct SettingsCalls {
  // settings::output_size: the run's output size where the environment names it.
  std::optional<std::pair<u32, u32>> (*output_size)() = nullptr;
  // settings::on_output: `f(w, h)` at the title's first settings apply.
  void (*on_output)(void (*f)(u32 w, u32 h)) = nullptr;
  // settings::applying(block), asking(manager), hooked(table, live).
  void (*applying)(u8* settings) = nullptr;
  void (*asking)(uptr manager) = nullptr;
  void (*hooked)(const game::hooks::SettingsManager& table, bool live) = nullptr;
};
void set_settings_calls(const SettingsCalls& calls) noexcept;

// ---- shared with pieces.cpp and copyback.cpp
// A title buffer's fields the write-combined heap's events need
// (`rage_gpu_buffer`: count +8, stride +0xC, bind +0xE, mem_flags +0x10,
// memory +0x18). `resource` is alive for the call.
[[nodiscard]] layer::Resource resource_at(const u8* resource) noexcept;
// A title lock as it is now (`rage_tex_lock`).
[[nodiscard]] layer::Lock lock_at(const u8* lock) noexcept;
// The calling thread's block of the title's static thread-local data.
[[nodiscard]] uptr title_tls_block() noexcept;

// ---- pure parts, for the unit tests
// The back-buffer block's budget for a `w` x `h` output; none at 4K (the stock).
[[nodiscard]] std::optional<u32> backbuffer_budget_for(u32 w, u32 h) noexcept;
// (destination, size) of each physical chunk of a title resource map.
[[nodiscard]] std::vector<std::pair<uptr, usize>> physical_chunks(const u8* map);
// The title's band of a streamed texture less `drop` levels, at least 0.
[[nodiscard]] u32 stream_band_of(float d2, const float* thresholds, u32 n, float scale, u32 drop) noexcept;
// A 7-byte instruction `head` + rel32 at `at` that addresses `to`; none out of reach.
[[nodiscard]] std::optional<std::array<u8, 7>> lea_to(uptr at, std::array<u8, 3> head, uptr to) noexcept;

}  // namespace larp::app::title_hooks
