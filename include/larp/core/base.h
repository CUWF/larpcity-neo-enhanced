// larp core: integer types, errors, Result, narrowing and fatal paths.
// Design: design/ARCHITECTURE.md §1.4 (no exceptions on any path; errors are
// trivially copyable values) and §10.2 file 1.
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <string_view>
#include <type_traits>
#include <utility>

namespace larp {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i8 = std::int8_t;
using i16 = std::int16_t;
using i32 = std::int32_t;
using i64 = std::int64_t;
using usize = std::size_t;
using uptr = std::uintptr_t;
using iptr = std::intptr_t;
using f32 = float;
using f64 = double;
static_assert(sizeof(f32) == 4 && sizeof(f64) == 8);

// Error codes, one per failure kind. Kept stable: they appear in logs.
enum class Errc : u16 {
#define LARP_ERRC(name, text) name,
#include "larp/core/errors.inc"
#undef LARP_ERRC
};

std::string_view errc_text(Errc code) noexcept;

// A failure: what kind, the platform result where there is one (HRESULT,
// errno, NTSTATUS), and the call site id for the log (0 when unknown).
struct Error {
  Errc code;
  i32 hr = 0;
  u16 site = 0;

  friend constexpr bool operator==(const Error&, const Error&) = default;
};
static_assert(std::is_trivially_copyable_v<Error>);

template <class T>
using Result = std::expected<T, Error>;

[[nodiscard]] constexpr std::unexpected<Error> err(Errc code, i32 hr = 0, u16 site = 0) noexcept {
  return std::unexpected<Error>(Error{code, hr, site});
}

// Propagation without statement expressions (MSVC has none).
#define LARP_TRY(expr)                                                  \
  do {                                                                  \
    if (auto larp_r_ = (expr); !larp_r_) return std::unexpected(larp_r_.error()); \
  } while (0)

#define LARP_CONCAT_(a, b) a##b
#define LARP_CONCAT(a, b) LARP_CONCAT_(a, b)
#define LARP_TRY_LET(var, expr)                                         \
  auto LARP_CONCAT(var, _r_) = (expr);                                  \
  if (!LARP_CONCAT(var, _r_)) return std::unexpected(LARP_CONCAT(var, _r_).error()); \
  auto& var = *LARP_CONCAT(var, _r_)

// Terminates after writing the message to stderr (and, once the log exists,
// the crash report). Never returns.
[[noreturn]] void fatal_message(u16 site, std::string_view message) noexcept;

template <class... A>
[[noreturn]] void fatal(u16 site, std::format_string<A...> fmt, A&&... args) noexcept {
  fatal_message(site, std::format(fmt, std::forward<A>(args)...));
}

// Integer conversion that must not lose information. Debug builds check;
// release builds trust the caller (the hot paths use it on proven ranges).
template <class To, class From>
constexpr To narrow(From v) noexcept {
  static_assert(std::is_integral_v<To> && std::is_integral_v<From>);
  const To out = static_cast<To>(v);
#ifndef NDEBUG
  if (static_cast<From>(out) != v || ((out < To{}) != (v < From{}))) {
    fatal_message(0, "narrow: value does not fit");
  }
#endif
  return out;
}

// Checked conversion for untrusted input (file parsers): no fatal, an error.
template <class To, class From>
constexpr Result<To> try_narrow(From v) noexcept {
  const To out = static_cast<To>(v);
  if (static_cast<From>(out) != v || ((out < To{}) != (v < From{}))) return err(Errc::Overflow);
  return out;
}

#if defined(__clang__) || defined(__GNUC__)
#define LARP_HOT [[gnu::hot]]
#define LARP_COLD [[gnu::cold, gnu::noinline]]
#define LARP_LIKELY(x) __builtin_expect(!!(x), 1)
#define LARP_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define LARP_HOT
#define LARP_COLD __declspec(noinline)
#define LARP_LIKELY(x) (x)
#define LARP_UNLIKELY(x) (x)
#endif

#ifndef NDEBUG
#define LARP_ASSERT(c) \
  do {                 \
    if (!(c)) ::larp::fatal_message(0, "assertion failed: " #c); \
  } while (0)
#else
#define LARP_ASSERT(c) ((void)0)
#endif

constexpr u64 align_up(u64 v, u64 align) noexcept { return (v + align - 1) & ~(align - 1); }
constexpr bool is_pow2(u64 v) noexcept { return v != 0 && (v & (v - 1)) == 0; }

}  // namespace larp
