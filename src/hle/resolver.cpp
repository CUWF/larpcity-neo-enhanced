// Import resolution against our runtime and the host (port of larp-hle
// lib.rs; its re-exports of the GPU layer are not part of the port).
#include "larp/hle/resolver.h"

#include <format>

namespace larp::hle {

namespace detail {

std::string symbol_name(const pe::ImportSymbol& symbol) {
  if (symbol.by_ordinal) return std::format("#{}", symbol.ordinal);
  return std::string(symbol.name);
}

}  // namespace detail

std::optional<::larp::resolve::Provenance> HleResolver::classify(std::string_view dll,
                                                                 const pe::ImportSymbol& symbol) const {
  const ::larp::resolve::Resolution found = resolve(dll, symbol);
  if (!found.found) return std::nullopt;
  return found.provenance;
}

::larp::resolve::Resolution HleResolver::resolve(std::string_view dll, const pe::ImportSymbol& symbol) const {
  // Ordinal imports look up `#n`.
  if (const std::optional<uptr> address = lookup(dll, detail::symbol_name(symbol))) {
    return ::larp::resolve::Resolution::Found(*address, ::larp::resolve::Provenance::Hle);
  }
  if (const std::optional<uptr> address = host.resolve(dll, symbol)) {
    return ::larp::resolve::Resolution::Found(*address, ::larp::resolve::Provenance::Host);
  }
  return ::larp::resolve::Resolution::Missing();
}

}  // namespace larp::hle
