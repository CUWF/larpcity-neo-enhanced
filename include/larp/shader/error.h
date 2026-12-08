// larp-shader's ShaderError (lib.rs).
#pragma once

#include <string>
#include <string_view>

#include "larp/core/base.h"

namespace larp::shader {

struct ShaderError {
  enum Kind : u8 {
    NotDxbc,      // not a DXBC container
    Malformed,    // malformed shader: reason
    Isa,          // GFX10 code at offset: reason
    Unsupported,  // GFX10 code at offset: reason (what) is not supported
  };
  Kind kind = Malformed;
  std::string_view reason;
  usize offset = 0;

  static constexpr ShaderError not_dxbc() noexcept { return {NotDxbc, {}, 0}; }
  static constexpr ShaderError malformed(std::string_view r) noexcept { return {Malformed, r, 0}; }
  static constexpr ShaderError isa(usize at, std::string_view r) noexcept { return {Isa, r, at}; }
  static constexpr ShaderError unsupported(usize at, std::string_view what) noexcept { return {Unsupported, what, at}; }
  friend constexpr bool operator==(const ShaderError&, const ShaderError&) = default;

  // The Rust's Display text.
  [[nodiscard]] std::string message() const;
};

}  // namespace larp::shader
