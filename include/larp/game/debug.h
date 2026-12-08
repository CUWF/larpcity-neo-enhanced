// Rust's derive(Debug) compact format (`{:?}`) for the larp-game tables, and
// the dump of every public table and lookup that is diffed against the Rust
// build's.
#pragma once

#include <array>
#include <concepts>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

#include "larp/core/base.h"
#include "larp/game/builds.h"
#include "larp/game/hooks.h"
#include "larp/game/mips.h"
#include "larp/game/settings.h"
#include "larp/game/subrender.h"

namespace larp::game {

// A struct declared with LARP_GAME_STRUCT / LARP_GAME_STRUCT_BODY.
template <class T>
concept DebugStruct = requires {
  { T::debug_name } -> std::convertible_to<std::string_view>;
};

// Appends values to a string as Rust's `{:?}` prints them.
class DebugWriter {
 public:
  explicit DebugWriter(std::string& out) noexcept : out_(&out) {}

  // Text as it is.
  void raw(std::string_view text) { out_->append(text); }

  // bool: `true` / `false`.
  void write(bool v);
  // f64: shortest digits that read back the same; `.0` on integral values;
  // `NaN`, `inf`, `-inf`; exponential (`1e20`, `1.5e-7`) when the magnitude
  // is >= 1e16 or (not zero and) < 1e-4; `-0.0`.
  void write(double v);
  // &str: quoted, with str's escape_debug (`"`, `\`, `\n`, `\r`, `\t`, `\0`,
  // other control characters as `\u{..}`; `'` as it is).
  void write(std::string_view v);

  // Enums with data.
  void write(const mips::ViewTexture& v);
  void write(const mips::ViewLayout& v);
  void write(const settings::Target& v);
  void write(const settings::When& v);
  // The prompt hook's offsets: `PointerOffset(1)`, `CodeOffset(2)` and the
  // struct of both.
  void write(const prompts::PointerOffset& v);
  void write(const prompts::CodeOffset& v);
  void write(const prompts::HookOffsets& v);

  // Integers, in decimal.
  template <std::integral T>
  void write(T v) {
    if constexpr (std::is_signed_v<T>) {
      write_i64(static_cast<i64>(v));
    } else {
      write_u64(static_cast<u64>(v));
    }
  }

  // Unit enums: the variant's name (`debug_name`, found by ADL).
  template <class T>
    requires std::is_enum_v<T>
  void write(T v) {
    raw(debug_name(v));
  }

  // Slices and arrays: `[a, b]`, `[]`.
  template <class T, usize N>
  void write(std::span<T, N> v) {
    write_list(v.begin(), v.end());
  }
  template <class T, usize N>
  void write(const std::array<T, N>& v) {
    write_list(v.begin(), v.end());
  }

  // Option: `Some(x)` / `None`; a nullable pointer to a struct is
  // `Option<&T>`.
  template <class T>
  void write(const std::optional<T>& v) {
    if (v.has_value()) {
      raw("Some(");
      write(*v);
      raw(")");
    } else {
      raw("None");
    }
  }
  template <DebugStruct T>
  void write(const T* v) {
    if (v != nullptr) {
      raw("Some(");
      write(*v);
      raw(")");
    } else {
      raw("None");
    }
  }

  // Tuples: `(a, b)`.
  template <class A, class B>
  void write(const Tuple2<A, B>& v) {
    raw("(");
    write(v.v0);
    raw(", ");
    write(v.v1);
    raw(")");
  }
  template <class A, class B, class C>
  void write(const Tuple3<A, B, C>& v) {
    raw("(");
    write(v.v0);
    raw(", ");
    write(v.v1);
    raw(", ");
    write(v.v2);
    raw(")");
  }

  // Structs: `Name { a: 1, b: 2 }`; one without fields is `Name`.
  template <DebugStruct T>
  void write(const T& v) {
    raw(T::debug_name);
    bool any = false;
    v.debug_fields([&](std::string_view name, const auto& field) {
      this->raw(any ? ", " : " { ");
      any = true;
      this->raw(name);
      this->raw(": ");
      this->write(field);
    });
    if (any) raw(" }");
  }

 private:
  template <class It>
  void write_list(It first, It last) {
    raw("[");
    bool any = false;
    for (; first != last; ++first) {
      if (any) raw(", ");
      any = true;
      write(*first);
    }
    raw("]");
  }

  void write_u64(u64 v);
  void write_i64(i64 v);

  std::string* out_;
};

// `format!("{:?}", value)`.
template <class T>
std::string debug_string(const T& value) {
  std::string out;
  DebugWriter(out).write(value);
  return out;
}

// Every public larp-game table and lookup, as the Rust build's `game-dump`
// mode prints them: the same bytes, `\n` line ends (the stream is written
// in binary mode on Windows, whatever mode it is in).
void dump(std::FILE* out);

}  // namespace larp::game
