#include "larp/gpu/pix.h"

#include <atomic>

namespace larp::gpu::pix {
namespace {

// The table in use. A replaced one is kept: a call under way may read it.
std::atomic<const PixHooks*> g_hooks{nullptr};
const PixHooks& hooks() noexcept {
  static const PixHooks none{};
  const PixHooks* const h = g_hooks.load(std::memory_order_acquire);
  return h != nullptr ? *h : none;
}

}  // namespace

void set_pix_hooks(const PixHooks& h) noexcept { g_hooks.store(new PixHooks(h), std::memory_order_release); }

PixHooks pix_hooks() noexcept { return hooks(); }

bool capturing() {
  const auto f = hooks().capturing;
  return f != nullptr && f();
}

bool enabled() {
  const auto f = hooks().enabled;
  return f != nullptr && f();
}

bool forward_enabled() {
  const auto f = hooks().forward_enabled;
  return f != nullptr && f();
}

std::optional<DecodedMarker> decode_marker_ptr(EventKind default_kind, u32 metadata, const void* data, u32 size) {
  const auto f = hooks().decode_marker_ptr;
  return f != nullptr ? f(default_kind, metadata, data, size) : std::nullopt;
}

std::optional<DecodedMarker> decode_gpu_marker_ptr(u8 opcode, const void* data, u32 size) {
  const auto f = hooks().decode_gpu_marker_ptr;
  return f != nullptr ? f(opcode, data, size) : std::nullopt;
}

void log_marker(std::string_view source, const DecodedMarker& marker) {
  if (const auto f = hooks().log_marker) f(source, marker);
}

void log_timing_marker(std::string_view source, u8 opcode) {
  if (const auto f = hooks().log_timing_marker) f(source, opcode);
}

}  // namespace larp::gpu::pix
