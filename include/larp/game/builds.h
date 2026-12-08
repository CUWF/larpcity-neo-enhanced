// larp-game root (lib.rs): everything specific to the title — build
// identities and the helpers the per-build tables share.
//
// The tables are plain constant data. Every struct is declared through
// LARP_GAME_STRUCT from one field list, so its members and what the Debug
// printer (debug.h) visits are the same list in the same order (the order of
// the Rust declaration, which is what derive(Debug) prints).
#pragma once

#include <array>
#include <span>
#include <string_view>

#include "larp/core/base.h"
#include "larp/game/prompt_offsets.h"

namespace larp::game {

namespace detail {

constexpr char ascii_lower(char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

// The printed name of a member: a member whose Rust name is a C++ keyword
// carries a trailing underscore (`new_`), dropped here.
constexpr std::string_view field_label(std::string_view member) noexcept {
  if (!member.empty() && member.back() == '_') member.remove_suffix(1);
  return member;
}

// Static storage for a `&'static [T]` of integers: one array per distinct
// list of values, constant-initialized, never dangling. Not for empty lists
// (an empty span is `{}`).
template <class T, T... V>
inline constexpr std::array<T, sizeof...(V)> static_array = {V...};

template <class T, T... V>
constexpr std::span<const T> slice() noexcept {
  return std::span<const T>(static_array<T, V...>);
}

}  // namespace detail

// Rust's str::eq_ignore_ascii_case.
constexpr bool eq_ignore_ascii_case(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (usize i = 0; i < a.size(); ++i) {
    if (detail::ascii_lower(a[i]) != detail::ascii_lower(b[i])) return false;
  }
  return true;
}

// Rust tuples `(A, B)` and `(A, B, C)`; printed as `(a, b)`.
template <class A, class B>
struct Tuple2 {
  A v0;
  B v1;
  friend constexpr bool operator==(const Tuple2&, const Tuple2&) = default;
};

template <class A, class B, class C>
struct Tuple3 {
  A v0;
  B v1;
  C v2;
  friend constexpr bool operator==(const Tuple3&, const Tuple3&) = default;
};

// A field list is a macro `FIELDS(F)` of `F(name, type)` entries (the type
// last, so it may hold commas). LARP_GAME_STRUCT_BODY declares the members
// in that order, `debug_name`, and `debug_fields(visitor)`, which calls
// `visitor(label, member)` for each in the same order.
#define LARP_GAME_FIELD_DECL(name, ...) __VA_ARGS__ name;
#define LARP_GAME_FIELD_VISIT(name, ...) \
  visitor(::larp::game::detail::field_label(#name), name);
#define LARP_GAME_STRUCT_BODY(Name, FIELDS)                \
  FIELDS(LARP_GAME_FIELD_DECL)                             \
  static constexpr std::string_view debug_name{#Name};     \
  template <class Visitor>                                 \
  constexpr void debug_fields(Visitor&& visitor) const {   \
    FIELDS(LARP_GAME_FIELD_VISIT)                          \
  }
#define LARP_GAME_STRUCT(Name, FIELDS) \
  struct Name {                        \
    LARP_GAME_STRUCT_BODY(Name, FIELDS) \
  }

/// A specific build of the title executable we know how to run.
#define LARP_GAME_KNOWN_BUILD_FIELDS(F)             \
  /* Our own label, e.g. "1.0.0 retail". */         \
  F(label, std::string_view)                        \
  /* BLAKE3 of the original executable, hex. */     \
  F(blake3, std::string_view)                       \
  /* Checked offsets for the button prompt hook. */ \
  F(key_prompts, prompts::HookOffsets)
LARP_GAME_STRUCT(KnownBuild, LARP_GAME_KNOWN_BUILD_FIELDS);

/// Builds we support: the released Rust build's list (06c7b857; the pinned
/// reference's is empty).
inline constexpr KnownBuild KNOWN_BUILDS_ALL[] = {
    {.label = "Xbox Series master",
     .blake3 = "b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93",
     .key_prompts = {.movie_address_builder = {0x62f'3388}, .string_assign = {0xeb'ba60}}},
};
inline constexpr std::span<const KnownBuild> KNOWN_BUILDS{KNOWN_BUILDS_ALL};

/// Looks up a build by the BLAKE3 hash of its executable; nullptr for none.
[[nodiscard]] constexpr const KnownBuild* identify(std::string_view blake3_hex) noexcept {
  for (const KnownBuild& b : KNOWN_BUILDS) {
    if (eq_ignore_ascii_case(b.blake3, blake3_hex)) return &b;
  }
  return nullptr;
}

}  // namespace larp::game
