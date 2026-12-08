// The DXIL validator in dxil.dll (IDxcValidator), for the offline batch (port
// of larp-shader emit/validator.rs). Translated shaders do not need it: they
// carry the container hash we compute (container::hash).
//
// The DLL is found at LARP_DXIL if set, else the newest Windows SDK's
// bin\<version>\x64\dxil.dll, else wherever LoadLibrary finds it.
#pragma once

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "larp/core/base.h"

namespace larp::shader::emit {

class Validator {
 public:
  // Where dxil.dll is looked for.
  [[nodiscard]] static std::optional<std::wstring> default_path();

  // Loads `path`'s validator (or dxil.dll from the DLL search path).
  [[nodiscard]] static std::expected<Validator, std::string> load(std::optional<std::wstring_view> path);

  // Validates `container` and signs it in place; the error text if it is
  // rejected.
  [[nodiscard]] std::expected<void, std::string> validate(std::span<u8> container);

  Validator(Validator&& other) noexcept : object_(other.object_) { other.object_ = nullptr; }
  Validator& operator=(Validator&& other) noexcept;
  Validator(const Validator&) = delete;
  Validator& operator=(const Validator&) = delete;
  ~Validator();

 private:
  explicit Validator(void* object) noexcept : object_(object) {}

  // The COM object; we own one reference.
  void* object_ = nullptr;
};

}  // namespace larp::shader::emit
