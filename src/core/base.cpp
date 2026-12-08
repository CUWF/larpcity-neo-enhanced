#include "larp/core/base.h"

#include <cstdio>
#include <cstdlib>

namespace larp {

std::string_view errc_text(Errc code) noexcept {
  switch (code) {
#define LARP_ERRC(name, text) \
  case Errc::name:            \
    return text;
#include "larp/core/errors.inc"
#undef LARP_ERRC
  }
  return "unknown error";
}

void fatal_message(u16 site, std::string_view message) noexcept {
  std::fprintf(stderr, "larp fatal (site %u): %.*s\n", static_cast<unsigned>(site), static_cast<int>(message.size()),
               message.data());
  std::fflush(stderr);
  std::abort();
}

}  // namespace larp
