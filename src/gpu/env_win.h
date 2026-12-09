// The environment as the Rust's std::env::var reads it: a variable's value in
// UTF-8, none where it is not set or is not Unicode. Private to larp_gpu.
#pragma once

#include <windows.h>

#include <optional>
#include <string>

namespace larp::gpu::env {

[[nodiscard]] inline std::optional<std::string> var(const wchar_t* name) {
  std::wstring wide(64, L'\0');
  for (;;) {
    SetLastError(ERROR_SUCCESS);
    const DWORD n = GetEnvironmentVariableW(name, wide.data(), static_cast<DWORD>(wide.size()));
    if (n == 0) {
      if (GetLastError() == ERROR_ENVVAR_NOT_FOUND) return std::nullopt;
      return std::string();  // set to nothing
    }
    if (n < wide.size()) {
      wide.resize(n);
      break;
    }
    wide.resize(n);
  }
  const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
                                        nullptr, 0, nullptr, nullptr);
  if (bytes <= 0) return std::nullopt;  // an unpaired surrogate: not Unicode
  std::string out(static_cast<size_t>(bytes), '\0');
  WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()), out.data(), bytes,
                      nullptr, nullptr);
  return out;
}

}  // namespace larp::gpu::env
