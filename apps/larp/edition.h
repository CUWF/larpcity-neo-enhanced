// What this edition calls itself wherever a user looks: the first lines of
// the log, `--version`, `config` and the window's title. It is LarpCity
// Neo-Enhanced, a fork of LarpCity Neo (the C++ edition of LarpCity); the
// regular LarpCity builds (1.2.x) are the Rust program of
// github.com/larpcity/larp, and nobody should take one for the other.
#pragma once

#include <format>
#include <string>
#include <string_view>

#include "larp_build_name.h"  // generated: LARP_BUILD_NAME, LARP_BUILD_COMMIT, LARP_BUILD_TITLE (CMakeLists.txt)

namespace larp::app::edition {

inline constexpr std::string_view kName = "LarpCity Neo-Enhanced";
inline constexpr std::string_view kWhat =
    "LarpCity Neo-Enhanced (a fork of LarpCity Neo, the C++ edition; not the regular LarpCity 1.2.x)";
inline constexpr std::string_view kNote =
    "LarpCity Neo-Enhanced is a fork of LarpCity Neo (the C++ edition), separate from the regular LarpCity 1.2.x builds";

// `neo-t2 (61a7212)`: the build's name and the commit it was configured at.
inline std::string build() { return std::format("{} ({})", LARP_BUILD_NAME, LARP_BUILD_COMMIT); }

// `LarpCity Neo-Enhanced`, and for a named release `LarpCity Neo-Enhanced · Test 2` (CMakeLists.txt: NEO_TEST, NEO_RELEASE).
inline std::wstring window_title() {
  std::wstring title(kName.begin(), kName.end());
  const std::string_view release = LARP_BUILD_TITLE;
  if (!release.empty()) {
    title += L" · ";
    title.append(release.begin(), release.end());
  }
  return title;
}

}  // namespace larp::app::edition
