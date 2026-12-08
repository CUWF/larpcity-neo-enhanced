// How imports get their addresses (port of larp-loader resolve.rs).
#pragma once

#include <string_view>

#include "larp/core/base.h"
#include "larp/pe/image.h"

namespace larp::resolve {

// Who provides a bound import.
enum class Provenance : u8 {
  Hle,    // our implementation of the console API
  Host,   // the host's own implementation (API sets that behave the same on console and PC)
  Title,  // a DLL the title ships, mapped like the executable
};

// Found (address, provenance), or Missing: nobody implements it and the
// loader installs a reporting stub.
struct Resolution {
  bool found = false;
  uptr address = 0;
  Provenance provenance = Provenance::Hle;

  [[nodiscard]] static constexpr Resolution Found(uptr address, Provenance provenance) noexcept {
    return Resolution{true, address, provenance};
  }
  [[nodiscard]] static constexpr Resolution Missing() noexcept { return Resolution{}; }

  friend constexpr bool operator==(const Resolution&, const Resolution&) = default;
};

// Supplies an address for each `dll!symbol` the title imports. `dll` is
// passed exactly as written in the image; implementations should compare
// case-insensitively.
class ImportResolver {
 public:
  virtual ~ImportResolver() = default;
  [[nodiscard]] virtual Resolution resolve(std::string_view dll, const pe::ImportSymbol& symbol) const = 0;
};

}  // namespace larp::resolve
