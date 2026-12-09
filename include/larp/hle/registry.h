// The table of everything we implement (port of larp-hle registry.rs).
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/base.h"

namespace larp::hle {

// One function we implement, under the name the title imports (`#n` for an
// ordinal).
struct HleExport {
  std::string_view name;
  uptr address;
};

// A group of implementations and the DLL names they answer for.
struct HleModule {
  // Human-readable name, e.g. "kernel".
  std::string_view name;
  // Lower-case DLL names served. A trailing `*` matches a prefix, which
  // covers versioned API sets (`api-ms-win-core-libraryloader-l1-2-0.dll`).
  // Points at static storage.
  std::span<const std::string_view> dlls;
  std::vector<HleExport> exports;

  [[nodiscard]] bool serves(std::string_view dll) const;
};

// Declares an export whose C++ name equals the imported name.
#define LARP_HLE_EXPORT(f) (::larp::hle::HleExport{#f, reinterpret_cast<::larp::uptr>(&f)})

// All modules we implement. The modules never move: their addresses are the
// pseudo handles the kernel module hands to titles.
[[nodiscard]] std::span<const HleModule> registry();

// The address of `name` among the modules that serve `dll`.
[[nodiscard]] std::optional<uptr> lookup(std::string_view dll, std::string_view name);

namespace modules {
// Every module, in resolution order (src/hle/modules/all.cpp).
[[nodiscard]] std::vector<HleModule> all();
// The modules; the title's `VirtualFree` is hooked (xmem's release module,
// last) only when the title is told its own memory (`title_memory`:
// `LARP_TITLE_MEMORY=title`, which all() reads).
[[nodiscard]] std::vector<HleModule> all_with(bool title_memory);
// `LARP_TRAINER=1` (off by default): a shared controller page is mapped for
// mod menus, so that moving inside the menu with the pad is held back from
// the title. Read once.
[[nodiscard]] bool trainer();
// Whether a value of `LARP_TRAINER` turns it on: `1`, white space around it
// ignored (cmd keeps the space in `set LARP_TRAINER=1 && larp ...`).
[[nodiscard]] bool trainer_said(std::optional<std::string_view> value) noexcept;
}  // namespace modules

namespace detail {
[[nodiscard]] std::string ascii_lower(std::string_view text);
// `pattern` against an already lower-case DLL name; a trailing `*` matches a prefix.
[[nodiscard]] bool pattern_matches(std::string_view pattern, std::string_view lower_dll) noexcept;
}  // namespace detail

}  // namespace larp::hle
