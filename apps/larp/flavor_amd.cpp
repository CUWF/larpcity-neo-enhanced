#include "flavor_amd.h"

#include <cstdio>
#include <cstdlib>
#include <format>

#include "larp/core/log.h"
#include "larp/hle/settings.h"

namespace larp::app::amd {

namespace {

constexpr Option kOptions[] = {
    {"heap_first_lane", "LARP_HEAP_FIRST_LANE", Kind::Switch, "1", "0", "default, on, off"},
    {"coherent_views", "LARP_COHERENT_VIEWS", Kind::Switch, "1", "0", "default, on, off"},
    {"no_live_quads", "LARP_NO_LIVE_QUADS", Kind::Switch, "all", "0", "default, on, off"},
    {"cores", "LARP_CORES", Kind::Cores, "", "", "default, fast, ccd, title, free"},
    {"fsr_fg_version", "LARP_FSR_FG_VERSION", Kind::Version, "", "", "default, a version (as 3.1)"},
};

std::string lowered(std::string_view v) {
  const auto space = [](char c) { return c == ' ' || (c >= 9 && c <= 13); };
  while (!v.empty() && space(v.front())) v.remove_prefix(1);
  while (!v.empty() && space(v.back())) v.remove_suffix(1);
  std::string out(v);
  for (char& c : out)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
  return out;
}

// Digits, then up to two more groups of digits after dots.
bool is_version(std::string_view v) {
  usize groups = 0;
  while (true) {
    usize digits = 0;
    while (digits < v.size() && v[digits] >= '0' && v[digits] <= '9') ++digits;
    if (digits == 0) return false;
    ++groups;
    v.remove_prefix(digits);
    if (v.empty()) return groups <= 3;
    if (v.front() != '.') return false;
    v.remove_prefix(1);
  }
}

}  // namespace

std::span<const Option> options() noexcept { return kOptions; }

std::optional<std::string> variable_value(const Option& option, std::string_view value) {
  const std::string v = lowered(value);
  if (v == "default") return std::string();
  switch (option.kind) {
    case Kind::Switch:
      if (v == "on" || v == "1" || v == "true" || v == "yes") return std::string(option.on_as);
      if (v == "off" || v == "0" || v == "false" || v == "no") return std::string(option.off_as);
      return std::nullopt;
    case Kind::Cores:
      if (v == "fast" || v == "ccd" || v == "title" || v == "free") return v;
      return std::nullopt;
    case Kind::Version:
      if (is_version(v)) return v;
      return std::nullopt;
  }
  return std::nullopt;
}

std::vector<std::pair<std::string_view, std::string>> choices_in(
    std::string_view text, std::vector<std::pair<std::string_view, std::string>>* bad) {
  std::vector<std::pair<std::string_view, std::string>> out;
  for (const Option& option : kOptions) {
    const std::optional<std::string> written = hle::settings::layer_value_in(text, option.key);
    if (!written) continue;
    const std::optional<std::string> to = variable_value(option, *written);
    if (!to) {
      if (bad != nullptr) bad->emplace_back(option.key, *written);
      continue;
    }
    if (!to->empty()) out.emplace_back(option.var, *to);
  }
  return out;
}

void start_options(const Path& settings) {
  // The file as the settings read it (UTF-16 or UTF-8), one key at a time.
  for (const Option& option : kOptions) {
    const std::optional<std::string> written = hle::settings::layer_value(settings, option.key);
    if (!written) continue;
    const std::optional<std::string> to = variable_value(option, *written);
    if (!to) {
      log_text(Level::Warn, "larp::run",
               std::format("settings: `{}` is not a value of {} ({}), ignored", *written, option.key, option.values));
      continue;
    }
    if (to->empty()) continue;
    const std::wstring var(option.var.begin(), option.var.end());
    if (_wgetenv(var.c_str()) != nullptr) {
      const std::string line = std::format("settings       amd: {} is fixed by the environment ({})\n", option.key, option.var);
      std::fwrite(line.data(), 1, line.size(), stdout);
      continue;
    }
    // At the start, before any thread of ours reads the environment.
    _wputenv_s(var.c_str(), std::wstring(to->begin(), to->end()).c_str());
    const std::string line = std::format("settings       amd: {}={} ({} in the settings file)\n", option.var, *to, option.key);
    std::fwrite(line.data(), 1, line.size(), stdout);
  }
  std::fflush(stdout);
}

}  // namespace larp::app::amd
