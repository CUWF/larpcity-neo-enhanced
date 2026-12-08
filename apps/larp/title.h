// What hooks.cpp, pieces.cpp and copyback.cpp share to read and call the
// title: unaligned loads and stores at title addresses, title functions by
// address, a table entry compared with the image, and the log's lines.
#pragma once

#include <atomic>
#include <cstring>
#include <format>
#include <span>
#include <string>
#include <string_view>

#include "larp/core/base.h"
#include "larp/core/log.h"
#include "larp/game/hooks.h"
#include "larp/loader/detour.h"

namespace larp::app::title {

// A value of `T` at `at` (title memory, any alignment), readable for `T`.
template <class T>
[[nodiscard]] inline T get(uptr at) noexcept {
  T v;
  std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof v);
  return v;
}
// `at` is writable for `T`.
template <class T>
inline void put(uptr at, T value) noexcept {
  std::memcpy(reinterpret_cast<void*>(at), &value, sizeof value);
}
// The title's function at `at`, of type `F` (a function pointer type).
template <class F>
[[nodiscard]] inline F fn(uptr at) noexcept {
  return reinterpret_cast<F>(at);
}
// Whether the image holds `bytes` at `at`.
[[nodiscard]] inline bool same(uptr at, std::span<const u8> bytes) noexcept {
  return std::memcmp(reinterpret_cast<const void*>(at), bytes.data(), bytes.size()) == 0;
}
[[nodiscard]] inline bool same(uptr base, const game::hooks::Function& f) noexcept {
  return same(base + f.rva, f.entry);
}

[[nodiscard]] inline std::string why(const detour::Error& e) {
  switch (e.code) {
    case detour::Errc::Length: return std::format("{} bytes are not a length a hook can take", e.at);
    case detour::Errc::Displacement: return std::format("a displacement at offset {} is past the entry", e.at);
    case detour::Errc::OtherCode: return std::format("other code at {:#x} than the table names", e.at);
    case detour::Errc::NoRoom: return std::format("no room for a relay near {:#x}", e.at);
    case detour::Errc::Reach: return std::format("{:#x} is out of a jump's reach", e.at);
    case detour::Errc::Protect: return std::format("the page at {:#x} could not be made writable", e.at);
  }
  return "unknown";
}

// One line of the log, as the Rust's `tracing` lines of the app.
template <class... A>
inline void say(Level level, std::format_string<A...> fmt, A&&... a) {
  if (static_cast<u8>(level) > static_cast<u8>(log_cap())) return;
  log_text(level, "larp::hooks", std::format(fmt, std::forward<A>(a)...));
}

// A detour of the table's function `f` in the image at `base`.
[[nodiscard]] inline detour::Res<> detour_at(uptr base, const game::hooks::Function& f, uptr hook,
                                             std::atomic<uptr>& original) noexcept {
  return detour::detour(base + f.rva, f.entry, f.rip_relative, hook, original);
}
[[nodiscard]] inline detour::Res<> replace_at(uptr base, const game::hooks::Function& f, uptr hook) noexcept {
  return detour::replace(base + f.rva, f.entry, hook);
}
template <class F>
[[nodiscard]] inline uptr address_of(F* f) noexcept {
  return reinterpret_cast<uptr>(f);
}

}  // namespace larp::app::title
