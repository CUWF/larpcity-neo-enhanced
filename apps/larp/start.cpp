#include "start.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>

#include <windows.h>

#include "cli.h"
#include "larp/core/log.h"
#include "larp/hle/runtime.h"
#include "larp/hle/settings.h"

namespace larp::app::start {

namespace {

// A line on stdout, written at once (as run.cpp's).
template <class... A>
void say(std::format_string<A...> fmt, A&&... a) {
  const std::string line = std::format(fmt, std::forward<A>(a)...);
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}

std::string utf8(const Path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

std::string utf8(std::wstring_view w) { return utf8(Path(w)); }

std::string why(const Error& e) {
  if (e.hr != 0) return std::format("{} ({:#x})", errc_text(e.code), static_cast<u32>(e.hr));
  return std::string(errc_text(e.code));
}

std::wstring_view trimmed(std::wstring_view v) {
  const auto space = [](wchar_t c) { return c == L' ' || (c >= 9 && c <= 13) || c == 0x85 || c == 0xa0; };
  while (!v.empty() && space(v.front())) v.remove_prefix(1);
  while (!v.empty() && space(v.back())) v.remove_suffix(1);
  return v;
}

std::string_view trimmed(std::string_view v) {
  const auto space = [](char c) { return c == ' ' || (c >= 9 && c <= 13); };
  while (!v.empty() && space(v.front())) v.remove_prefix(1);
  while (!v.empty() && space(v.back())) v.remove_suffix(1);
  return v;
}

using Pair = std::pair<std::string_view, std::string_view>;

constexpr Pair kControls[] = {{"mnk", "mnk"}, {"pad", "pad"}};
constexpr Pair kPrompts[] = {{"xbox", "xbox"}, {"playstation", "playstation"}, {"keys", "keys"}};
constexpr Pair kZeroOne[] = {{"0", "0"}, {"1", "1"}};
constexpr Pair kTriggerStrength[] = {{"medium", "medium"}, {"weak", "weak"}, {"off", "off"}};
constexpr Pair kLightbar[] = {{"off", "off"},     {"blue", "blue"},       {"red", "red"},
                              {"amber", "amber"}, {"magenta", "magenta"}, {"white", "white"}};
constexpr Pair kHapticsGain[] = {{"0", "0"},   {"4", "4"},   {"6", "6"},  {"8", "8"},
                                 {"10", "10"}, {"12", "12"}, {"14", "14"}};
constexpr Pair kOne[] = {{"1", "1"}};
constexpr Pair kFgBackend[] = {{"streamline", "streamline"}};
constexpr Pair kPerfOverlay[] = {{"mini", "mini"}, {"1", "medium"}, {"medium", "medium"}};
// The menu's "advisor off" is the variable that turns it off.
constexpr Pair kAdvisor[] = {{"0", "1"}};
constexpr Pair kDisplayMode[] = {{"borderless", "borderless"}};
constexpr Pair kPanelCorner[] = {{"top-right", "top-right"},
                                 {"bottom-left", "bottom-left"},
                                 {"bottom-right", "bottom-right"}};
constexpr Pair kPanelOpacity[] = {{"0", "0"}, {"25", "25"}, {"75", "75"}, {"100", "100"}};
constexpr Pair kZero[] = {{"0", "0"}};
constexpr Pair kPanelScale[] = {{"50", "50"},   {"60", "60"},   {"70", "70"},   {"80", "80"},   {"90", "90"},
                                {"110", "110"}, {"120", "120"}, {"130", "130"}, {"140", "140"}, {"150", "150"}};
constexpr Pair kPanelColor[] = {{"plum", "plum"},     {"graphite", "graphite"}, {"navy", "navy"},
                                {"petrol", "petrol"}, {"forest", "forest"},     {"wine", "wine"},
                                {"violet", "violet"}, {"brown", "brown"},       {"midnight", "midnight"}};

constexpr MenuVar kMenuVars[] = {
    {"controls", "LARP_CONTROLS", kControls},
    {"prompts", "LARP_PROMPTS", kPrompts},
    {"ds_triggers", "LARP_DS_TRIGGERS", kZeroOne},
    {"ds_trigger_strength", "LARP_DS_TRIGGER_STRENGTH", kTriggerStrength},
    {"ds_lightbar", "LARP_DS_LIGHTBAR", kLightbar},
    {"ds_haptics", "LARP_DS_HAPTICS", kZeroOne},
    {"haptics_gain", "LARP_HAPTICS_GAIN_DB", kHapticsGain},
    {"mfg_unlocker", "LARP_MFG_UNLOCKER", kOne},
    {"fg_backend", "LARP_FG_BACKEND", kFgBackend},
    {"perf_overlay", "LARP_PERF_OVERLAY", kPerfOverlay},
    {"advisor", "LARP_NO_ADVISOR", kAdvisor},
    {"stretch", "LARP_STRETCH", kOne},
    {"display_mode", "LARP_DISPLAY_MODE", kDisplayMode},
    {"panel_corner", "LARP_PANEL_CORNER", kPanelCorner},
    {"panel_opacity", "LARP_PANEL_OPACITY", kPanelOpacity},
    {"panel_small_detail", "LARP_PANEL_SMALL_DETAIL", kZero},
    {"panel_scale", "LARP_PANEL_SCALE", kPanelScale},
    {"panel_color", "LARP_PANEL_COLOR", kPanelColor},
};

}  // namespace

bool keep_graphics_pipelines(std::optional<std::wstring_view> env, std::optional<std::string_view> setting) {
  if (!env) return setting == std::string_view("on");
  const std::wstring_view value = trimmed(*env);
  if (value == L"1") return true;
  if (value == L"0") return false;
  log_text(Level::Warn, "larp::run",
           std::format("LARP_KEEP_GRAPHICS_PIPELINES: not 0 or 1, graphics pipelines are not kept resident value=\"{}\"",
                       utf8(*env)));
  return false;
}

Result<Path> pipelines_dir(const Config& cfg, const Path& settings) {
  const std::optional<std::string> setting = hle::settings::layer_value(settings, "pipeline_cache_dir");
  const wchar_t* const env = _wgetenv(L"LARP_PIPELINE_CACHE_DIR");
  const std::optional<std::wstring_view> env_value = env ? std::optional<std::wstring_view>(env) : std::nullopt;
  const std::optional<std::string_view> setting_value =
      setting ? std::optional<std::string_view>(*setting) : std::nullopt;
  if (const std::optional<PipelinesOverride> asked = pipelines_override(env_value, setting_value)) {
    const std::string by = asked->from == PipelinesFrom::Env
                               ? std::string("LARP_PIPELINE_CACHE_DIR")
                               : std::format("pipeline_cache_dir in {}", utf8(settings));
    if (const Result<Path> dir = cache_dir_at(asked->dir)) {
      const bool fixed =
          asked->from == PipelinesFrom::Env && pipelines_override(std::nullopt, setting_value).has_value();
      say("pipelines      kept in {} (from {}){}", utf8(*dir), by,
          fixed ? "; fixed by the environment: pipeline_cache_dir (LARP_PIPELINE_CACHE_DIR)" : "");
      return *dir;
    } else {
      log_text(Level::Warn, "larp::run",
               std::format("pipeline cache: {} (from {}) cannot be used ({}); the cache's pipelines folder is used",
                           utf8(asked->dir), by, why(dir.error())));
    }
  }
  return cfg.cache_subdir("pipelines");
}

std::span<const MenuVar> menu_vars() noexcept { return kMenuVars; }

std::optional<std::string_view> menu_var_value(const MenuVar& option, std::string_view value) noexcept {
  for (const auto& [from, to] : option.values)
    if (from == value) return to;
  return std::nullopt;
}

std::pair<std::optional<u64>, std::optional<u64>> menu_choices_at(const Path& settings, std::optional<u64> stream,
                                                                  std::optional<u64> card) {
  for (const MenuVar& option : kMenuVars) {
    const std::wstring var(option.var.begin(), option.var.end());
    if (_wgetenv(var.c_str()) != nullptr) continue;
    const std::optional<std::string> value = hle::settings::menu_value(settings, option.key);
    if (!value) continue;
    const std::optional<std::string_view> to = menu_var_value(option, *value);
    if (!to) continue;
    // At the start, before any thread of ours reads the environment.
    _wputenv_s(var.c_str(), std::wstring(to->begin(), to->end()).c_str());
    hle::settings::set_by_menu(option.var);
    say("settings       menu: {}={}", option.var, *to);
  }
  const auto budget = [&](std::string_view key) -> std::optional<u64> {
    const std::optional<std::string> value = hle::settings::menu_value(settings, key);
    return value ? parse_budget_mb(*value) : std::nullopt;
  };
  if (!stream) stream = budget("stream_budget");
  if (!card) card = budget("card_budget");
  return {stream, card};
}

std::pair<std::optional<u64>, std::optional<u64>> menu_choices(const Path& exe, std::optional<u64> stream,
                                                               std::optional<u64> card) {
  const Result<Config> cfg = Config::load();
  if (!cfg) return {stream, card};
  const Path title_dir = exe.has_parent_path() ? exe.parent_path() : Path(".");
  std::string manifest;
  if (std::ifstream in(title_dir / "MicrosoftGame.config", std::ios::binary); in)
    manifest.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  const hle::runtime::Title title = hle::runtime::Title::from_manifest(manifest);
  const Result<Path> storage = cfg->data_subdir(std::format("{:08X}/storage", title.id));
  if (!storage) return {stream, card};
  return menu_choices_at(storage->parent_path() / "settings.ini", stream, card);
}

std::string describe_game_dir(const std::optional<Path>& path) {
  if (!path) return "(not set)";
  std::error_code ec;
  if (std::filesystem::is_directory(*path, ec)) return utf8(*path);
  if (std::filesystem::is_regular_file(*path, ec)) return utf8(*path) + "  (expected a directory, got a file)";
  return utf8(*path) + "  (does not exist)";
}

QuietTitleWatchdog::QuietTitleWatchdog(uptr flag) {
  worker_ = std::thread([this, flag] {
    SetThreadDescription(GetCurrentThread(), L"larp-watchdog-off");
    // The guard joins this worker before the mapped image is dropped, so the
    // writable byte stays valid for the worker's life.
    std::unique_lock lock(mu_);
    while (!stop_) {
      InterlockedOr8(reinterpret_cast<char*>(flag), 1);
      wake_.wait_for(lock, std::chrono::milliseconds(500), [this] { return stop_; });
    }
  });
}

QuietTitleWatchdog::~QuietTitleWatchdog() {
  {
    std::lock_guard lock(mu_);
    stop_ = true;
  }
  // Wake the worker at once; joining guarantees it can no longer touch the
  // mapped image.
  wake_.notify_all();
  if (worker_.joinable()) worker_.join();
}

bool title_watchdog_off(std::optional<std::string_view> value) noexcept { return value && trimmed(*value) == "0"; }

}  // namespace larp::app::start
