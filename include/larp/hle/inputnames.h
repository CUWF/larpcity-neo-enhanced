// Names of the title's input source parameters (build 1.0.2.1): the values
// its input mapper reads a source by (`KEY_*` = the Windows virtual key,
// `MOUSE_*`, `CURSOR_*`, `PAD_*`...), as its own parameter table names them
// (`.rdata 0x65efe60`). A key table written with these names (`KEY_W`,
// `MOUSE_LEFT`) is parsed with param_by_name(); logs print param_label().
// Port of larp-hle inputnames.rs at 06c7b857; implemented in
// src/hle/inputnames.cpp.
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "larp/core/base.h"

namespace larp::hle::inputnames {

/// A source parameter and one of its names.
struct Param {
  u32 param;
  std::string_view name;
};

/// `(parameter, name)` of the sources, in the title's table's order (a
/// parameter may have two names; the first is the one it is written by).
[[nodiscard]] std::span<const Param> params() noexcept;

/// The source parameter's name (`KEY_W`, `MOUSE_LEFT`, `PAD_RDOWN`...): the
/// first the title's table gives it, as first_name().
[[nodiscard]] std::optional<std::string_view> param_name(u32 param) noexcept;

/// The parameter's name, else its value in hex (`0xe`).
[[nodiscard]] std::string param_label(u32 param);

/// The parameter named `name` (any case; any of a parameter's names:
/// `KEY_PAGEUP` and `KEY_PRIOR` are both 0x21).
[[nodiscard]] std::optional<u32> param_by_name(std::string_view name) noexcept;

/// The first name the title's table gives a parameter (`KEY_PAGEUP`, not
/// `KEY_PRIOR`): the one the key mappings file uses.
[[nodiscard]] std::optional<std::string_view> first_name(u32 param) noexcept;

}  // namespace larp::hle::inputnames
