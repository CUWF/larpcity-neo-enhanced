// The layer's settings for the title (port of larp-hle settings.rs, without
// the menu). What the file takes is the released Rust build's (06c7b857; see
// settings.h).
#include "larp/hle/settings.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/log.h"
#include "larp/game/settings.h"
#include "larp/hle/modules/gameinput/controls.h"
#include "larp/hle/settings_file.h"

namespace larp::hle::settings {

namespace {

using game::hooks::SettingsManager;
using game::settings::BLOCK_SIZE;
using game::settings::Kind;
using game::settings::Setting;
using game::settings::SETTINGS;
using game::settings::Target;
using Tag = game::settings::Target::Tag;

constexpr char kModule[] = "larp_hle::settings";

// An option's value: one of its choices, or none, the title's own (the
// layer's, for one of the layer's options).
using Pick = std::optional<usize>;

// A line on stdout, written at once (as the Rust's `println!`).
template <class... A>
void say(std::format_string<A...> fmt, A&&... a) {
  const std::string line = std::format(fmt, std::forward<A>(a)...);
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}

template <class... A>
void warn(std::format_string<A...> fmt, A&&... a) {
  log_text(Level::Warn, kModule, std::format(fmt, std::forward<A>(a)...));
}

std::string utf8(const Path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

bool same_text(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (usize i = 0; i < a.size(); ++i) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
    if (lower(a[i]) != lower(b[i])) return false;
  }
  return true;
}

std::string_view trim(std::string_view t) noexcept {
  const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; };
  while (!t.empty() && space(t.front())) t.remove_prefix(1);
  while (!t.empty() && space(t.back())) t.remove_suffix(1);
  return t;
}

// A whole text as a number, as Rust's `str::parse` (a leading `+` allowed).
template <class T>
std::optional<T> number_of(std::string_view t) noexcept {
  if (!t.empty() && t.front() == '+') {
    t.remove_prefix(1);
    if (!t.empty() && (t.front() == '+' || t.front() == '-')) return std::nullopt;
  }
  T v{};
  const auto [end, ec] = std::from_chars(t.data(), t.data() + t.size(), v);
  if (ec != std::errc() || end != t.data() + t.size() || t.empty()) return std::nullopt;
  return v;
}

struct Opt {
  const Setting* def;
  // The file's value.
  Pick wanted;
  // What this run puts into the title: the file's value at the start for an
  // option that takes effect at the next start, the last one given to the
  // title for one that takes effect at once.
  Pick running;
  // A change of an option that takes effect at once, waiting for the
  // manager's next update.
  std::optional<Pick> queued;
  // The title's own value as its blocks carry it where ours is not in them
  // (read at its first apply for every option).
  std::optional<double> title;
  // The environment's value, when a variable fixes the option: its text and
  // the number.
  std::optional<std::pair<std::string, double>> env;

  // The number this run writes, if any.
  [[nodiscard]] std::optional<double> written() const {
    if (env) return env->second;
    if (running) return def->choices[*running].value;
    return std::nullopt;
  }

  // A number as its choice's text if one has it.
  [[nodiscard]] std::string number(double v) const {
    for (const game::settings::Choice& c : def->choices)
      if (std::fabs(c.value - v) < 1e-4) return std::string(c.text);
    if (def->target.tag == Tag::OutputSize) {
      const auto size = game::settings::size_of(v);
      return std::format("{}x{}", size.v0, size.v1);
    }
    std::string t = std::format("{:.3f}", v);
    while (!t.empty() && t.back() == '0') t.pop_back();
    while (!t.empty() && t.back() == '.') t.pop_back();
    return t;
  }

  [[nodiscard]] std::string text(Pick pick) const {
    if (pick) return std::string(def->choices[*pick].text);
    if (const auto ours = def->target.layer_default()) return std::format("default ({})", *ours);
    if (title) return std::format("title ({})", number(*title));
    return "title";
  }
};

struct State {
  Path path;
  file::File file;
  std::vector<Opt> opts;
  // The title's settings manager as the hooks found it, and whether its
  // update is hooked (changes at once).
  const SettingsManager* manager = nullptr;
  bool live = false;
  // The title's first apply was seen.
  bool applied = false;
};

std::mutex g_mu;
std::optional<State> g_state;
// A change waits for the manager's update: the one thing the update's hook
// reads while none does.
std::atomic<bool> g_queued{false};
Layer g_layer{};

// The output size this run's first settings apply made current: the size the
// title makes its targets at, once (`(0, 0)` before it).
std::mutex g_run_mu;
std::pair<u32, u32> g_run_output{0, 0};
std::atomic<void (*)(u32, u32)> g_on_output{nullptr};

// An output size's shorthand as the size it names (`1440p`, `4k`).
std::string_view output_size_alias(std::string_view text) noexcept {
  const std::string_view t = trim(text);
  if (same_text(t, "4k") || same_text(t, "2160p")) return "3840x2160";
  if (same_text(t, "1440p")) return "2560x1440";
  if (same_text(t, "1080p")) return "1920x1080";
  if (same_text(t, "936p")) return "1664x936";
  if (same_text(t, "720p")) return "1280x720";
  return t;
}

// The choice of `s` whose text is `value` (any case) or whose number it is;
// a Pick of none for `default`, nothing if it is neither.
std::optional<Pick> parse(const Setting& s, std::string_view value) {
  if (same_text(value, "default")) return Pick{};
  const std::string_view lookup = s.target.tag == Tag::OutputSize ? output_size_alias(value) : value;
  for (usize i = 0; i < s.choices.size(); ++i)
    if (same_text(s.choices[i].text, lookup)) return Pick{i};
  const std::optional<double> n = number_of<double>(value);
  if (!n) return std::nullopt;
  for (usize i = 0; i < s.choices.size(); ++i)
    if (std::fabs(s.choices[i].value - *n) < 1e-4) return Pick{i};
  return std::nullopt;
}

std::optional<double> choice_of(const Setting& s, std::string_view text) {
  for (const game::settings::Choice& c : s.choices)
    if (same_text(c.text, text)) return c.value;
  return std::nullopt;
}

// The environment's value for `s`, if a variable fixes it.
std::optional<std::pair<std::string, double>> env_of(const Setting& s) {
  if (!s.env) return std::nullopt;
  std::string var(*s.env);
  const char* raw = nullptr;
  if (s.target.tag == Tag::OutputSize) {
    // The output size's older names first.
    for (const char* const name : {"LARP_NATIVE_OUTPUT", "LARP_NATIVE_SIZE"}) {
      if ((raw = std::getenv(name)) != nullptr) {
        var = name;
        break;
      }
    }
  }
  if (raw == nullptr) raw = std::getenv(var.c_str());
  if (raw == nullptr) return std::nullopt;
  const std::string text(raw);
  const std::string_view t = trim(text);
  std::optional<double> value;
  switch (s.target.tag) {
    // One of the option's own values, by its text (as the file takes it), or
    // a part of the output's size.
    case Tag::UpscalerScale:
      value = choice_of(s, t);
      if (!value) {
        if (const auto v = number_of<double>(t); v && *v >= 0.33 && *v <= 1.0) value = v;
      }
      break;
    case Tag::Field:
      if (const auto r = number_of<u32>(t); r && *r >= 1 && *r <= 1000) value = static_cast<double>(*r);
      break;
    // One of the option's own values, by its text, or its number; off also
    // leaves the title's upscaler unhooked (the layer's `dlss::wanted`).
    case Tag::Upscaler:
    case Tag::FrameGenerator:
      if (t == "0" && s.target.tag == Tag::Upscaler) value = 0.0;
      else if (t == "1") value = 1.0;
      else if (t == "2") value = 2.0;
      else if (t == "3") value = 3.0;
      else if (t == "4" && s.target.tag == Tag::FrameGenerator) value = 4.0;
      else value = choice_of(s, t);
      break;
    // An offset from -2 to 2, or off.
    case Tag::Exposure:
      if (same_text(t, "off")) value = 0.0;
      else if (const auto v = number_of<double>(t); v && *v >= -2.0 && *v <= 2.0) value = v;
      break;
    // A strength from 0 to 1, or off.
    case Tag::Sharpening:
      if (same_text(t, "off")) value = 0.0;
      else if (const auto v = number_of<double>(t); v && *v >= 0.0 && *v <= 1.0) value = v;
      break;
    // One of the option's own values, by its text.
    case Tag::HudPlacement:
    case Tag::HudScale:
    case Tag::Reflex: value = choice_of(s, t); break;
    // The same, or the variable's numbers: 0 none, 1 or 2 one picture to
    // each frame, 3 two, 4 three, 5 four, 6 five.
    case Tag::FrameGeneration:
      if (t == "0") value = 0.0;
      else if (t == "1" || t == "2") value = 1.0;
      else if (t == "3") value = 2.0;
      else if (t == "4") value = 3.0;
      else if (t == "5") value = 4.0;
      else if (t == "6") value = 5.0;
      else value = choice_of(s, t);
      break;
    // One of the title's sizes, by its text (`2560x1440`) or shorthand
    // (`1440p`).
    case Tag::OutputSize: value = choice_of(s, output_size_alias(t)); break;
    // The levels down, 0 to 2 (0 or 1 for a switch), or one of the option's
    // own values.
    case Tag::TextureDetail:
    case Tag::FirstPerson:
      if (t == "0") value = 0.0;
      else if (t == "1") value = 1.0;
      else if (t == "2" && s.target.tag == Tag::TextureDetail) value = 2.0;
      else value = choice_of(s, t);
      break;
    case Tag::NvapiCvv:
      if (t == "0" || same_text(t, "off") || same_text(t, "false") || same_text(t, "no")) value = 0.0;
      else if (t == "1" || same_text(t, "on") || same_text(t, "true") || same_text(t, "yes")) value = 1.0;
      break;
    // A language's tag as the option lists it, or auto. (The released
    // build also takes a language's other spellings; its catalogue is not
    // in this build.)
    case Tag::Language:
      if (same_text(t, "auto") || same_text(t, "system")) value = -1.0;
      else value = choice_of(s, t);
      break;
  }
  if (!value) {
    warn("settings: {}={} is not a value this option takes, not used", var, text);
    return std::nullopt;
  }
  return std::pair(std::string(t), *value);
}

// Rust's `f64 as u32`: saturating, NaN to 0.
u32 as_u32(double v) noexcept {
  if (!(v > 0.0)) return 0;
  if (v >= 4294967295.0) return 0xFFFF'FFFFu;
  return static_cast<u32>(v);
}
i32 as_i32(double v) noexcept {
  if (v != v) return 0;
  if (v <= -2147483648.0) return INT32_MIN;
  if (v >= 2147483647.0) return INT32_MAX;
  return static_cast<i32>(v);
}

// Gives the layer the value of one of its own options that takes effect
// while the title runs (none: its default); nothing for the others.
void ours(const Target& target, std::optional<double> value) {
  switch (target.tag) {
    case Tag::Reflex:
      if (g_layer.reflex_set) g_layer.reflex_set(value == 0.0 ? 0 : value == 2.0 ? 2 : 1);
      break;
    case Tag::FrameGeneration:
      if (g_layer.dlssfg_ask) (void)g_layer.dlssfg_ask(as_u32(value.value_or(0.0)));
      break;
    case Tag::Upscaler:
      if (g_layer.dlss_ask_upscaler) g_layer.dlss_ask_upscaler(value.has_value(), as_u32(value.value_or(0.0)));
      break;
    case Tag::UpscalerScale:
      if (g_layer.dlss_ask_scale) g_layer.dlss_ask_scale(value.value_or(0.5));
      break;
    case Tag::Sharpening:
      if (g_layer.sharpen_ask) g_layer.sharpen_ask(value.value_or(0.0));
      break;
    case Tag::FrameGenerator:
      if (g_layer.dlssfg_ask_generator) g_layer.dlssfg_ask_generator(value.has_value(), as_u32(value.value_or(0.0)));
      break;
    case Tag::TextureDetail:
      if (g_layer.cardmem_ask_texture_drop) g_layer.cardmem_ask_texture_drop(as_u32(value.value_or(0.0)));
      break;
    // Options of the released build whose part of the layer this build does
    // not have (`missing_part` says so at the load).
    case Tag::Exposure:
    case Tag::HudPlacement:
    case Tag::HudScale:
    case Tag::NvapiCvv:
    case Tag::FirstPerson:
    case Tag::Language:
    case Tag::Field:
    case Tag::OutputSize: break;
  }
}

// Whether `value` of an option asks for a part of the released build's layer
// that this build does not have: the option is read and kept, and has no
// effect.
bool missing_part(const Target& target, double value) noexcept {
  switch (target.tag) {
    case Tag::Exposure: return value != 0.0;
    case Tag::HudPlacement: return value != 0.0;
    case Tag::HudScale: return value != 1.0;
    case Tag::NvapiCvv: return value != 0.0;
    case Tag::FirstPerson: return value != 0.0;
    case Tag::Language: return true;
    // DittoSR.
    case Tag::Upscaler: return value == 3.0;
    // MVFG and DittoSR's.
    case Tag::FrameGenerator: return value >= 3.0;
    // 5x and 6x.
    case Tag::FrameGeneration: return value >= 4.0;
    default: return false;
  }
}

// A settings file's text, decoded as `controls.ini` is: UTF-16 by its byte
// order mark, else UTF-8 with any byte that is not replaced, and without a
// leading byte order mark. Nothing if the file cannot be read.
std::optional<std::string> read_text(const Path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::nullopt;
  const std::string raw{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  std::string text =
      gameinput::controls::decode(std::span<const u8>(reinterpret_cast<const u8*>(raw.data()), raw.size()));
  if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
  return text;
}

// Writes the file's text, through a new file put in its place.
bool save(const Path& path, std::string_view text, std::string* why) {
  Path fresh = path;
  fresh.replace_extension(L"ini.new");
  {
    std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    if (!out) {
      *why = "the new file could not be written";
      return false;
    }
  }
  if (!MoveFileExW(fresh.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    *why = std::format("the new file could not be put in place (error {})", GetLastError());
    return false;
  }
  return true;
}

// Reads a field of a settings block (BLOCK_SIZE bytes).
double read(const u8* block, usize at, Kind kind) noexcept {
  const u8* const p = block + at;
  switch (kind) {
    case Kind::Bool: return static_cast<double>(*p);
    case Kind::U32: {
      u32 v;
      std::memcpy(&v, p, 4);
      return static_cast<double>(v);
    }
    case Kind::I32: {
      i32 v;
      std::memcpy(&v, p, 4);
      return static_cast<double>(v);
    }
    case Kind::F32: {
      f32 v;
      std::memcpy(&v, p, 4);
      return static_cast<double>(v);
    }
  }
  return 0.0;
}

// Writes a field of a settings block.
void write(u8* block, usize at, Kind kind, double v) noexcept {
  u8* const p = block + at;
  switch (kind) {
    case Kind::Bool: *p = v != 0.0 ? 1 : 0; break;
    case Kind::U32: {
      const u32 n = as_u32(v);
      std::memcpy(p, &n, 4);
      break;
    }
    case Kind::I32: {
      const i32 n = as_i32(v);
      std::memcpy(p, &n, 4);
      break;
    }
    case Kind::F32: {
      const f32 n = static_cast<f32>(v);
      std::memcpy(p, &n, 4);
      break;
    }
  }
}

// The value an option has in a settings block; none for one of the layer's
// own options.
std::optional<double> get(const u8* block, const Target& target) noexcept {
  switch (target.tag) {
    case Tag::Field: return read(block, target.at, target.kind);
    case Tag::OutputSize:
      return game::settings::size(as_u32(read(block, target.width_at, Kind::U32)),
                                  as_u32(read(block, target.height_at, Kind::U32)));
    default: return std::nullopt;
  }
}

// Puts an option's value into a settings block; nothing for one of the
// layer's own options.
void put(u8* block, const Target& target, double v) noexcept {
  switch (target.tag) {
    case Tag::Field: write(block, target.at, target.kind, v); break;
    case Tag::OutputSize: {
      const auto size = game::settings::size_of(v);
      write(block, target.width_at, Kind::U32, static_cast<double>(size.v0));
      write(block, target.height_at, Kind::U32, static_cast<double>(size.v1));
      break;
    }
    default: break;
  }
}

// One known retail build: the UI plane (the video settings' `uiOverlay`
// +0x638 and `uiResolution` +0x63C, +0x640). With it on, the title makes a
// second set of back buffers at that size, draws its interface into it and
// hands both planes over (the layer stretches each over the window). With an
// output other than 4K it is on at 4K, as the back-buffer budget sized for
// that output expects (apps/larp hooks' `backbuffer_budget`); at 4K it is
// off, as the stock budget expects (a flag the title saved from a run at
// another size would otherwise stay on). The size is the run's, from its
// first apply: the title makes its back buffers once.
void ui_layout(u8* block, bool first) {
  const Setting* output = nullptr;
  for (const Setting& d : SETTINGS)
    if (d.target.tag == Tag::OutputSize) {
      output = &d;
      break;
    }
  if (output == nullptr) return;
  const usize width_at = output->target.width_at;
  const usize height_at = output->target.height_at;
  std::lock_guard lock(g_run_mu);
  if (first) {
    g_run_output = {as_u32(read(block, width_at, Kind::U32)), as_u32(read(block, height_at, Kind::U32))};
    say("ui layout      output {}x{}; the title's UI plane as it came: on {}, {}x{}", g_run_output.first,
        g_run_output.second, read(block, 0x638, Kind::Bool), read(block, 0x63C, Kind::U32),
        read(block, 0x640, Kind::U32));
    if (const auto f = g_on_output.load(std::memory_order_acquire)) f(g_run_output.first, g_run_output.second);
  }
  if (g_run_output.first == 0 || g_run_output.second == 0) return;
  if (g_run_output == std::pair<u32, u32>{3840, 2160}) {
    write(block, 0x638, Kind::Bool, 0.0);
  } else {
    write(block, 0x638, Kind::Bool, 1.0);
    write(block, 0x63C, Kind::U32, 3840.0);
    write(block, 0x640, Kind::U32, 2160.0);
  }
}

std::string joined(const std::vector<std::string>& parts) {
  std::string out;
  for (const std::string& p : parts) {
    if (!out.empty()) out += ", ";
    out += p;
  }
  return out;
}

}  // namespace

void set_layer(const Layer& layer) noexcept { g_layer = layer; }

void load(const Path& path) {
  const std::string shown = utf8(path);
  std::string text;
  {
    if (std::optional<std::string> read = read_text(path)) {
      text = std::move(*read);
    } else if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
               (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND)) {
      text = file::default_text();
      if (std::string why; save(path, text, &why)) {
        say("settings       {} written with its defaults", shown);
      } else {
        warn("settings: {} not written ({}), the defaults are used", shown, why);
      }
    } else {
      warn("settings: {} not read, the defaults are used", shown);
    }
  }
  // Read lossily: say where such a byte is while it can be fixed.
  {
    usize number = 0;
    usize pos = 0;
    while (pos < text.size()) {
      const usize nl = text.find('\n', pos);
      const std::string_view line =
          std::string_view(text).substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
      pos = nl == std::string::npos ? text.size() : nl + 1;
      ++number;
      if (line.find("\xEF\xBF\xBD") != std::string_view::npos)
        warn("settings: {} line {}: a byte that is not text in UTF-8 or UTF-16, read as U+FFFD (a change in the "
             "menu saves it that way)",
             shown, number);
    }
  }
  State s;
  s.path = path;
  s.file = file::File::parse(text);
  for (const Setting& def : SETTINGS) s.opts.push_back(Opt{&def, {}, {}, {}, {}, env_of(def)});
  for (const usize line : s.file.strays())
    warn("settings: {} line {}: not a `key = value` line, ignored", shown, line);
  for (const file::Entry& e : s.file.entries()) {
    // The layer's own keys, no option of the menu (`layer_value`).
    if (std::find(std::begin(LAYER_KEYS), std::end(LAYER_KEYS), e.key) != std::end(LAYER_KEYS)) {
      // The released build's `larp run` reads them before the title starts;
      // this build's layer has neither part.
      if (!same_text(e.value, "default"))
        warn("settings: {} line {}: {} is read by the released build's layer, which this build does not have; "
             "without effect",
             shown, e.line, e.key);
      continue;
    }
    const auto o = std::find_if(s.opts.begin(), s.opts.end(), [&](const Opt& x) { return x.def->key == e.key; });
    if (o == s.opts.end()) {
      warn("settings: {} line {}: unknown key `{}`, ignored", shown, e.line, e.key);
      continue;
    }
    if (const std::optional<Pick> pick = parse(*o->def, e.value)) {
      o->wanted = *pick;
    } else {
      warn("settings: {} line {}: `{}` is not a value of {} ({}), ignored", shown, e.line, e.value, e.key,
           file::values(*o->def));
    }
  }
  for (Opt& o : s.opts) {
    o.running = o.wanted;
    ours(o.def->target, o.written());
  }
  std::vector<std::string> set;
  std::vector<std::string> fixed;
  std::vector<std::string> missing;
  for (const Opt& o : s.opts) {
    if (o.wanted) set.push_back(std::format("{}={}", o.def->key, o.text(o.wanted)));
    if (o.env) fixed.push_back(std::format("{}={} ({})", o.def->key, o.env->first, o.def->env.value_or("")));
    if (const auto v = o.written(); v && missing_part(o.def->target, *v))
      missing.push_back(std::format("{}={}", o.def->key, o.number(*v)));
  }
  say("settings       {}: {}{}", shown,
      set.empty() ? std::string("every option at default (the title's own values)")
                  : std::format("{} of {} options set: {}", set.size(), s.opts.size(), joined(set)),
      fixed.empty() ? std::string() : std::format("; fixed by the environment: {}", joined(fixed)));
  if (!missing.empty()) {
    say("settings       not in this build (read, without effect): {}", joined(missing));
    warn("settings: options of the released build whose part of the layer this build does not have, read and "
         "without effect: {}",
         joined(missing));
  }
  for (const Opt& o : s.opts) {
    if (o.def->target.tag != Tag::OutputSize) continue;
    const std::string given =
        o.env       ? std::format("{} from {}", o.number(o.env->second), o.def->env.value_or(""))
        : o.running ? std::format("{} from {}", o.def->choices[*o.running].text, shown)
                    : std::string("the title's own, its saved setting");
    say("resolution     the title's output size this run: {}", given);
  }
  std::lock_guard lock(g_mu);
  g_state = std::move(s);
}

std::optional<std::string> layer_value_in(std::string_view text, std::string_view key) {
  const file::File parsed = file::File::parse(text);
  std::optional<std::string> value;
  for (const file::Entry& e : parsed.entries())
    if (e.key == key) value = std::string(e.value);
  return value;
}

std::optional<std::string> layer_value(const Path& settings, std::string_view key) {
  const std::optional<std::string> text = read_text(settings);
  if (!text) return std::nullopt;
  std::optional<std::string> value = layer_value_in(*text, key);
  // A value with a replaced byte (a folder named in a code page) names no
  // folder that is there: as if the key were not written.
  if (value && value->find("\xEF\xBF\xBD") != std::string::npos) {
    warn("settings: {} `{}` has a byte that is not text in UTF-8 or UTF-16, so it is not used", utf8(settings), key);
    return std::nullopt;
  }
  return value;
}

std::optional<std::pair<u32, u32>> output_size() {
  std::lock_guard lock(g_mu);
  if (!g_state) return std::nullopt;
  for (const Opt& o : g_state->opts) {
    if (o.def->target.tag != Tag::OutputSize) continue;
    // The environment's, else the file's.
    const std::optional<double> asked = o.written();
    if (!asked) return std::nullopt;
    const auto size = game::settings::size_of(*asked);
    return std::pair(size.v0, size.v1);
  }
  return std::nullopt;
}

void on_output(void (*f)(u32 width, u32 height)) {
  void (*none)(u32, u32) = nullptr;
  g_on_output.compare_exchange_strong(none, f, std::memory_order_acq_rel);
}

void hooked(const game::hooks::SettingsManager& manager, bool live) {
  std::lock_guard lock(g_mu);
  if (!g_state) return;
  g_state->manager = &manager;
  g_state->live = live;
}

void applying(u8* block) {
  std::lock_guard lock(g_mu);
  if (!g_state) return;
  State& s = *g_state;
  const bool first = !s.applied;
  s.applied = true;
  std::vector<std::string> put_in;
  for (Opt& o : s.opts) {
    const std::optional<double> was = get(block, o.def->target);
    if (!was) continue;
    const std::optional<double> v = o.written();
    if (!v) {
      o.title = was;
      continue;
    }
    if (first) o.title = was;
    put(block, o.def->target, *v);
    if (first) put_in.push_back(std::format("{} {} (the title's {})", o.def->key, o.number(*v), o.number(*was)));
    if (o.def->env == std::string_view("LARP_FRAME_RATE") && o.env && *was != *v)
      say("frame rate     the title's settings held a cap of {} frames a second: made {} (LARP_FRAME_RATE)", *was, *v);
  }
  ui_layout(block, first);
  if (first)
    say("settings       the title's first settings apply: {}",
        put_in.empty() ? std::string("nothing of ours in it") : std::format("ours put in: {}", joined(put_in)));
}

void asking(uptr manager) {
  if (!g_queued.load(std::memory_order_acquire)) return;
  // Aligned as the title's own blocks; a copy the title only reads.
  alignas(16) u8 block[(BLOCK_SIZE + 15) / 16 * 16] = {};
  std::vector<std::string> given;
  const SettingsManager* m = nullptr;
  {
    std::lock_guard lock(g_mu);
    if (!g_state || g_state->manager == nullptr) return;
    State& s = *g_state;
    m = s.manager;
    // The manager's flag bytes (offsets of the table).
    const bool busy = *reinterpret_cast<const u8*>(manager + m->pending_flag_at) != 0 ||
                      *reinterpret_cast<const u8*>(manager + m->restart_flag_at) != 0;
    if (busy) return;
    // The manager's current block, BLOCK_SIZE bytes; written only on this
    // thread (by the apply).
    std::memcpy(block, reinterpret_cast<const u8*>(manager + m->current_at), BLOCK_SIZE);
    for (Opt& o : s.opts) {
      if (!o.queued) continue;
      const Pick pick = *o.queued;
      o.queued.reset();
      o.running = pick;
      if (!o.def->target.in_block()) continue;
      const std::optional<double> v = pick ? std::optional<double>(o.def->choices[*pick].value) : o.title;
      if (!v) continue;
      put(block, o.def->target, *v);
      given.push_back(std::format("{}={}", o.def->key, o.number(*v)));
    }
    g_queued.store(false, std::memory_order_release);
  }
  if (given.empty()) return;
  // The manager's vtable and its set slot (the table); the set reads the
  // copy (into its pending block) and does not keep it.
  const uptr vtable = *reinterpret_cast<const uptr*>(manager);
  const auto set = reinterpret_cast<u8 (*)(uptr, uptr)>(*reinterpret_cast<const uptr*>(vtable + m->set_slot));
  const u8 changed = set(manager, reinterpret_cast<uptr>(block));
  say("settings       given at once to the title's settings manager (thread {}): {}{}", GetCurrentThreadId(),
      joined(given), (changed & 1) != 0 ? "" : "; it took no change");
}

namespace detail {
void reset_for_test() {
  {
    std::lock_guard lock(g_mu);
    g_state.reset();
  }
  std::lock_guard lock(g_run_mu);
  g_run_output = {0, 0};
  g_queued.store(false);
}
}  // namespace detail

}  // namespace larp::hle::settings
