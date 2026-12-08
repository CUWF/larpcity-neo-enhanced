// Variables that take one of a few words (the word reader of larp-core
// switch.rs of the released Rust build, 06c7b857).
//
// A word variable takes one of the words its reader lists, whatever its
// (ASCII) case and with surrounding white space ignored, which cmd keeps:
// `set LARP_X=a && ...` stores `"a "`.
#pragma once

#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "larp/core/base.h"
#include "larp/core/log.h"

namespace larp::switches {

namespace detail {

/// Rust's `str::trim`: `text` (UTF-8) without the white space (Unicode's
/// White_Space) at its ends.
[[nodiscard]] constexpr std::string_view trimmed(std::string_view text) noexcept {
  // U+0009..U+000D, U+0020, U+0085, U+00A0, U+1680, U+2000..U+200A, U+2028,
  // U+2029, U+202F, U+205F, U+3000.
  constexpr std::string_view spaces[] = {
      " ",            "\t",           "\n",           "\v",           "\f",           "\r",
      "\xC2\x85",     "\xC2\xA0",     "\xE1\x9A\x80", "\xE2\x80\x80", "\xE2\x80\x81", "\xE2\x80\x82",
      "\xE2\x80\x83", "\xE2\x80\x84", "\xE2\x80\x85", "\xE2\x80\x86", "\xE2\x80\x87", "\xE2\x80\x88",
      "\xE2\x80\x89", "\xE2\x80\x8A", "\xE2\x80\xA8", "\xE2\x80\xA9", "\xE2\x80\xAF", "\xE2\x81\x9F",
      "\xE3\x80\x80",
  };
  for (bool again = true; again;) {
    again = false;
    for (const std::string_view space : spaces) {
      if (text.starts_with(space)) {
        text.remove_prefix(space.size());
        again = true;
      }
      if (text.ends_with(space)) {
        text.remove_suffix(space.size());
        again = true;
      }
    }
  }
  return text;
}

}  // namespace detail

/// Reads a word variable from a value already read (UTF-8; nullopt: unset):
/// the one of `words` it is set to, nullopt when unset or empty, and nullopt
/// with a warning for any other value (the caller decides what nullopt
/// means). `name` is only for the warning.
[[nodiscard]] inline std::optional<std::string_view> word_in(std::string_view name,
                                                             std::optional<std::string_view> value,
                                                             std::span<const std::string_view> words) {
  if (!value) return std::nullopt;
  const std::string_view said = detail::trimmed(*value);
  if (said.empty()) return std::nullopt;
  const auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c; };
  for (const std::string_view word : words) {
    if (word.size() != said.size()) continue;
    bool same = true;
    for (usize i = 0; same && i < word.size(); ++i) same = lower(word[i]) == lower(said[i]);
    if (same) return word;
  }
  std::string list;
  for (const std::string_view word : words) {
    if (!list.empty()) list += ", ";
    list += word;
  }
  log_text(Level::Warn, "larp_core::switch", std::format("{}: \"{}\" is none of {}; ignored", name, *value, list));
  return std::nullopt;
}

}  // namespace larp::switches
