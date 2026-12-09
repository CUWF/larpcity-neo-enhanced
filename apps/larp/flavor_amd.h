// The AMD flavor's start options (core/flavor.h; cmake -DLARP_RUST_SRC=amd): the switches the AMD line's
// GPU and shader code reads from the environment, as keys of the title's settings file, so that a setting
// survives the launcher (which starts the program with only its own LARP_ variables) and needs no shell.
//
//   key              values                          variable
//   heap_first_lane  default, on, off                LARP_HEAP_FIRST_LANE   1 / 0
//   coherent_views   default, on, off                LARP_COHERENT_VIEWS    1 / 0
//   no_live_quads    default, on, off                LARP_NO_LIVE_QUADS     all / 0
//   cores            default, fast, ccd, title, free LARP_CORES             the word
//   fsr_fg_version   default, a version (3.1, 4.0.2) LARP_FSR_FG_VERSION    the version
//
// `default` (or no line) leaves the variable unset: the layer's own choice, which for the first three
// follows the card it made its device on. A variable the environment already sets wins over the file, as
// with every option. The package's launcher takes the same keys in options.ini and sets the variables.
//
// The table and its reading are compiled into every flavor's unit tests; only the AMD flavor's `larp run`
// calls `start_options`, and only its settings reader lets the keys pass (hle::settings::flavor_key).
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/core/platform.h"

namespace larp::app::amd {

// How an option's value is read.
enum class Kind : u8 {
  Switch,    // on / off (also 1, 0, true, false, yes, no): `on_as` / `off_as`
  Cores,     // fast, ccd, title, free
  Version,   // digits, up to two more groups after dots
};

struct Option {
  std::string_view key;
  std::string_view var;
  Kind kind;
  std::string_view on_as = "1";
  std::string_view off_as = "0";
  // The values, for a message.
  std::string_view values;
};
[[nodiscard]] std::span<const Option> options() noexcept;

// What `option`'s variable is set to for the settings file's `value` (any case, trimmed): an empty text
// for `default`, which sets nothing; none for a value the option does not take.
[[nodiscard]] std::optional<std::string> variable_value(const Option& option, std::string_view value);

// What a settings file's text asks for: (variable, value) of every option with a value to set, in the
// table's order; the last line of a key counts. `bad` gets (key, value) of each value not taken.
[[nodiscard]] std::vector<std::pair<std::string_view, std::string>> choices_in(
    std::string_view text, std::vector<std::pair<std::string_view, std::string>>* bad = nullptr);

// Sets each variable the environment does not set from the settings file at `settings`, and says each on
// stdout; a value not taken is a warning. Before the layer or the placement reads its variables.
void start_options(const Path& settings);

}  // namespace larp::app::amd
