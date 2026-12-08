// Pass-through to the host's own implementation of shared APIs (port of
// larp-hle host.rs).
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/base.h"
#include "larp/pe/image.h"

namespace larp::hle {

// Which DLLs may be satisfied by the host's own implementation.
//
// Console titles link mostly against Windows API sets that behave the same
// on PC. Passing those through lets bring-up focus on what really differs.
// Anything whose semantics differ on console (memory, files, threads) is
// overridden in the modules, which always win over the host.
struct HostPolicy {
  // Lower-case patterns; a trailing `*` matches a prefix.
  std::vector<std::string> allow;

  // The default allow list (Rust's `HostPolicy::default()`).
  HostPolicy();
  explicit HostPolicy(std::vector<std::string> patterns) noexcept : allow(std::move(patterns)) {}

  // No pass-through at all: shows the full surface a title needs.
  [[nodiscard]] static HostPolicy none();

  [[nodiscard]] bool allows(std::string_view dll) const;

  // The host's address for `dll!symbol`, if the policy allows the DLL.
  [[nodiscard]] std::optional<uptr> resolve(std::string_view dll, const pe::ImportSymbol& symbol) const;
};

namespace host {

// The host's own `name` from the System32 DLL `dll`: what a title import of
// it is bound to when we do not override it.
[[nodiscard]] std::optional<uptr> function(std::string_view dll, std::string_view name);

// function(), ending the process ("the host lacks dll!name") when missing.
[[nodiscard]] uptr required_address(std::string_view dll, std::string_view name) noexcept;

// required_address() as a function of type `Fn` (Rust's `host!`).
template <class Fn>
[[nodiscard]] Fn* required(std::string_view dll, std::string_view name) noexcept {
  return reinterpret_cast<Fn*>(required_address(dll, name));
}

}  // namespace host

// The host's own function: what the import would have been bound to. Looked
// up once per use site. The function type comes last because it holds commas:
//   LARP_HLE_HOST("kernel32.dll", "DeleteFileW", i32(const wchar_t*))(path)
#define LARP_HLE_HOST(dll, name, ...)                                                 \
  ([]() noexcept {                                                                    \
    static const auto larp_host_fn_ = ::larp::hle::host::required<__VA_ARGS__>(dll, name); \
    return larp_host_fn_;                                                             \
  }())

}  // namespace larp::hle
