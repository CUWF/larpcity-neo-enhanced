// What of larp-shader emit/made.rs the modules ported so far need: `partial`.
// The rest of the module (the registers made of scalars alone) goes with the
// lowering.
#pragma once

#include <string_view>

#include "larp/core/base.h"

namespace larp::shader::emit::made {

// Whether `name` writes 16 bits of its destination and keeps the rest.
[[nodiscard]] constexpr bool partial(std::string_view name) noexcept {
  if (name.starts_with("v_pk_") || name.starts_with("v_cvt_pk")) return false;
  if (name.find("mixlo") != std::string_view::npos || name.find("mixhi") != std::string_view::npos) return true;
  // the first type in the name is the result's (`v_cvt_f32_f16`: 32 bits)
  for (usize i = 0; i <= name.size();) {
    usize j = name.find('_', i);
    if (j == std::string_view::npos) j = name.size();
    const std::string_view t = name.substr(i, j - i);
    i = j + 1;
    if (t.size() < 2 || !(t[0] == 'f' || t[0] == 'i' || t[0] == 'u' || t[0] == 'b')) continue;
    bool digits = true;
    for (const char c : t.substr(1)) digits = digits && c >= '0' && c <= '9';
    if (digits) return t.ends_with("16") || t.ends_with('8');
  }
  return false;
}

}  // namespace larp::shader::emit::made
