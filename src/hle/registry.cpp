// The table of everything we implement (port of larp-hle registry.rs).
#include "larp/hle/registry.h"

namespace larp::hle {

namespace detail {

std::string ascii_lower(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

bool pattern_matches(std::string_view pattern, std::string_view lower_dll) noexcept {
  if (pattern.ends_with('*')) {
    pattern.remove_suffix(1);
    return lower_dll.starts_with(pattern);
  }
  return lower_dll == pattern;
}

}  // namespace detail

bool HleModule::serves(std::string_view dll) const {
  const std::string lower = detail::ascii_lower(dll);
  for (const std::string_view pattern : dlls) {
    if (detail::pattern_matches(pattern, lower)) return true;
  }
  return false;
}

std::span<const HleModule> registry() {
  // Never destroyed: title threads may still be calling through it at exit.
  static const std::vector<HleModule>* const all = new std::vector<HleModule>(modules::all());
  return *all;
}

std::optional<uptr> lookup(std::string_view dll, std::string_view name) {
  for (const HleModule& m : registry()) {
    if (!m.serves(dll)) continue;
    for (const HleExport& e : m.exports) {
      if (e.name == name) return e.address;
    }
  }
  return std::nullopt;
}

}  // namespace larp::hle
