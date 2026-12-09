// What the runtime (larp-hle) asks of the GPU layer (larp-gpu), as one
// narrow interface, so the runtime builds and runs before the GPU port.
//
// The GPU layer installs its implementation once at start-up with
// `set_gpu_hooks`; until then every call is a no-op that does what the
// Rust does when the GPU layer has nothing to say (writes are not tracked,
// sleeps sleep, frame-thread and report callbacks are kept for later).
#pragma once

#include <functional>
#include <optional>

#include "larp/core/base.h"

namespace larp::hle {

// larp_gpu::mips::Destination: title memory, inside one of the layer's
// transient mip buffers (the token stands for the Rust's hold on it), or no
// memory to write (a handle, or past such a buffer).
struct MipDestination {
  enum class Kind : u8 { Title, Buffer, Refused } kind = Kind::Title;
  u64 token = 0;
};

struct GpuHooks {
  // A kernel call (ReadFile and friends) is about to write title memory
  // [at, at+len) / has written it (larp_gpu::kernel_write_begins / kernel_wrote).
  void (*kernel_write_begins)(uptr at, usize len) = nullptr;
  void (*kernel_wrote)(uptr at, usize len) = nullptr;
  // Waits until no pending GPU change overlaps [at, at+len) and holds that
  // until `title_memory_read_done` (larp_gpu::title_memory_reading's guard).
  void (*title_memory_reading)(uptr at, usize len) = nullptr;
  void (*title_memory_read_done)(uptr at, usize len) = nullptr;
  // A title Sleep at return address `at`; must call `sleep` (larp_gpu::framewaits::title_sleep).
  void (*title_sleep)(uptr at, u32 ms, void (*sleep)(u32 ms)) = nullptr;
  // Whether a message is Alt+Enter in the shown window (larp_gpu::alt_enter).
  bool (*alt_enter)(void* hwnd, u32 message, uptr wparam, iptr lparam) = nullptr;
  // Writes the pipeline cache before the process ends (larp_gpu::pipeline::save_pipeline_cache).
  void (*save_pipeline_cache)() = nullptr;
  // Keys and state the input modules ask of the GPU layer.
  void (*capture_key)() = nullptr;          // larp_gpu::capture::key
  void (*passrec_key)() = nullptr;          // larp_gpu::passrec::key
  bool (*passrec_on)() = nullptr;           // larp_gpu::passrec::on
  void (*overlay_perf_toggle)() = nullptr;  // larp_gpu::overlay::perf::toggle
  bool (*holding_input)() = nullptr;        // larp_gpu::pipeline::holding_input
  u64 (*frame_current)() = nullptr;         // larp_gpu::frame::current
  // Where a DirectStorage read's address destination lies (larp_gpu::mips):
  // asked at enqueue; told when it has run, or dropped unrun (queue closed).
  MipDestination (*mips_destination)(uptr at, usize len) = nullptr;
  void (*mips_landed)(MipDestination into, bool ok) = nullptr;
  void (*mips_dropped)(struct MipDestination into) = nullptr;
  // Callbacks the runtime registers with the GPU layer.
  void (*on_frame_thread)(void (*start)()) = nullptr;
  void (*on_report)(void (*report)()) = nullptr;
  // Title memory as xmem makes and maps it (modules/xmem.h). Appended, so
  // tables filled by position or by name before these came stay valid.
  // larp_gpu::regions::reserved: an XMemVirtualAlloc that succeeded.
  void (*regions_reserved)(uptr base, usize len, u32 kind, u64 flags, u32 protect, bool title_placed) = nullptr;
  // larp_gpu::wcdemand::on_demand / reserved: the write-combined heap committed on demand.
  bool (*wcdemand_on_demand)(u32 kind, u64 flags, u32 protect) = nullptr;
  void (*wcdemand_reserved)(uptr base, usize len, u32 protect) = nullptr;
  // larp_gpu::title_memory_remapping's guard: the mapping of [at, at+len)
  // changes from the first call until the second.
  void (*title_memory_remapping)(uptr at, usize len) = nullptr;
  void (*title_memory_remapping_done)(uptr at, usize len) = nullptr;
  // larp_gpu::title_memory_remapped / _view_again / _view.
  void (*title_memory_remapped)(uptr at, usize len) = nullptr;
  void (*title_memory_view_again)(uptr at, usize len) = nullptr;
  void (*title_memory_view)(uptr at, usize len, uptr section, u64 offset) = nullptr;
  // larp_gpu::regions::mapped_pages_from: how the layer asks xmem which
  // pages [from, to) shows now; `push` is called for each (address, section,
  // place). The layer calls xmem::mapped_pages_c (modules/xmem.h) for it.
  using MappedPagesPush = void (*)(void* ctx, uptr at, uptr section, uptr place);
  using MappedPages = bool (*)(uptr from, uptr to, void* ctx, MappedPagesPush push);
  // larp_gpu::hdr::display_info (the released layer's): the host display's
  // HDR luminance {min, max, max full frame} in nits when `LARP_HDR=1` and
  // the display is in HDR mode; false otherwise.
  bool (*hdr_display_info)(f32 out[3]) = nullptr;
};

// Installs the GPU layer's hooks (once; later calls replace the table).
void set_gpu_hooks(const GpuHooks& hooks) noexcept;
[[nodiscard]] const GpuHooks& gpu_hooks() noexcept;

// The calls the runtime makes; each falls back as described above.
void kernel_write_begins(uptr at, usize len) noexcept;
void kernel_wrote(uptr at, usize len) noexcept;
// RAII form of title_memory_reading.
class TitleMemoryReading {
 public:
  TitleMemoryReading(uptr at, usize len) noexcept;
  ~TitleMemoryReading();
  TitleMemoryReading(const TitleMemoryReading&) = delete;
  TitleMemoryReading& operator=(const TitleMemoryReading&) = delete;

 private:
  uptr at_;
  usize len_;
};
void title_sleep(uptr at, u32 ms, void (*sleep)(u32 ms)) noexcept;
// larp_gpu::on_window_input / window_input: the runtime's input module
// registers its handler; window procedures ask it first. Kept here, so it
// works the same before and after the GPU layer comes.
using WindowInput = std::optional<iptr> (*)(void* hwnd, u32 message, uptr wparam, iptr lparam);
void on_window_input(WindowInput f) noexcept;  // first one wins, as OnceLock::set
[[nodiscard]] std::optional<iptr> window_input(void* hwnd, u32 message, uptr wparam, iptr lparam) noexcept;
// Title memory while the GPU layer has no transient buffer (the Rust's
// answer then); the others are no-ops without the layer.
[[nodiscard]] MipDestination mips_destination(uptr at, usize len) noexcept;
void mips_landed(MipDestination into, bool ok) noexcept;
void mips_dropped(MipDestination into) noexcept;
void capture_key() noexcept;
void passrec_key() noexcept;
[[nodiscard]] bool passrec_on() noexcept;
void overlay_perf_toggle() noexcept;
[[nodiscard]] bool holding_input() noexcept;
[[nodiscard]] u64 frame_current() noexcept;
// Set once (first wins, as the Rust's OnceLock); the GPU layer reads them
// with registered_every_report() / registered_present() and calls them.
void on_every_report(void (*report)()) noexcept;
void on_present(void (*hook)()) noexcept;
[[nodiscard]] void (*registered_every_report() noexcept)();
[[nodiscard]] void (*registered_present() noexcept)();
[[nodiscard]] bool alt_enter(void* hwnd, u32 message, uptr wparam, iptr lparam) noexcept;
// False without a layer that presents HDR.
[[nodiscard]] bool hdr_display_info(f32 out[3]) noexcept;
void save_pipeline_cache() noexcept;
// Kept until the GPU layer installs its hooks, then handed over.
void on_frame_thread(void (*start)()) noexcept;
void on_report(void (*report)()) noexcept;

}  // namespace larp::hle
