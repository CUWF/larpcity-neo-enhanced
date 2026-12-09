// Port of larp-hle modules/gameinput/script.rs.
#include "larp/hle/modules/gameinput/script.h"

#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <span>

#include "larp/core/log.h"
#include "larp/hle/gpu_hooks.h"
#include "larp/hle/host.h"

namespace larp::hle::gameinput::script {

namespace {

struct NamedButton {
  std::string_view name;
  u32 bit;
};

constexpr NamedButton kButtons[14] = {
    {"A", A},
    {"B", B},
    {"X", X},
    {"Y", Y},
    {"MENU", MENU},
    {"VIEW", VIEW},
    {"UP", UP},
    {"DOWN", DOWN},
    {"LEFT", LEFT},
    {"RIGHT", RIGHT},
    {"LEFT_SHOULDER", LEFT_SHOULDER},
    {"RIGHT_SHOULDER", RIGHT_SHOULDER},
    {"LEFT_STICK", LEFT_STICK},
    {"RIGHT_STICK", RIGHT_STICK},
};

constexpr Duration kPress = std::chrono::milliseconds(150);

template <class T>
using Parsed = std::expected<T, std::string>;

char upper(char c) noexcept { return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c; }

bool same_ignoring_case(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (usize i = 0; i < a.size(); ++i) {
    if (upper(a[i]) != upper(b[i])) return false;
  }
  return true;
}

std::string_view button_name(u32 bit) noexcept {
  for (const NamedButton& b : kButtons) {
    if (b.bit == bit) return b.name;
  }
  return "?";
}

std::string_view side_name(usize side) noexcept { return side == 0 ? "l" : "r"; }

/// A whole word as a number; a leading `+` is taken, as the Rust's parse does.
template <class T>
std::optional<T> number(std::string_view word) noexcept {
  if (!word.empty() && word.front() == '+') {
    word.remove_prefix(1);
    if (!word.empty() && (word.front() == '+' || word.front() == '-')) return std::nullopt;
  }
  if (word.empty()) return std::nullopt;
  T value{};
  const char* const end = word.data() + word.size();
  const auto r = std::from_chars(word.data(), end, value);
  if (r.ec != std::errc() || r.ptr != end) return std::nullopt;
  return value;
}

Parsed<When> when(std::string_view word) {
  if (!word.empty() && word.front() == 'f') {
    const auto frame = number<u64>(word.substr(1));
    if (!frame) return std::unexpected(std::format("bad frame `{}`", word));
    return When::at_frame(*frame);
  }
  if (!word.empty() && word.back() == 's') {
    const auto seconds = number<double>(word.substr(0, word.size() - 1));
    // A time the clock cannot hold is no time.
    if (!seconds || !(*seconds >= 0.0) || !(*seconds <= 9.0e9)) {
      return std::unexpected(std::format("bad time `{}`", word));
    }
    return When::at_seconds(Duration(std::llround(*seconds * 1e9)));
  }
  return std::unexpected(std::format("`{}` is no time (`<seconds>s` or `f<frame>`)", word));
}

Parsed<u32> button(std::string_view word) {
  for (const NamedButton& b : kButtons) {
    if (same_ignoring_case(b.name, word)) return b.bit;
  }
  return std::unexpected(std::format("unknown button `{}`", word));
}

Parsed<usize> side(std::string_view word) {
  if (word == "l" || word == "L") return usize{0};
  if (word == "r" || word == "R") return usize{1};
  return std::unexpected(std::format("`{}` is neither l nor r", word));
}

Parsed<float> level(std::string_view word, float low) {
  const auto v = number<float>(word);
  if (!v || !(*v >= low && *v <= 1.0f)) {
    return std::unexpected(std::format("`{}` is not a number from {} to 1", word, low));
  }
  return *v;
}

Parsed<What> what(std::span<const std::string_view> words) {
  const usize n = words.size();
  const std::string_view verb = n != 0 ? words[0] : std::string_view();
  if (verb == "press" && n == 2) {
    const auto b = button(words[1]);
    if (!b) return std::unexpected(b.error());
    return What::press(*b, kPress);
  }
  if (verb == "press" && n == 3) {
    const auto ms = number<u64>(words[2]);
    if (!ms || *ms == 0 || *ms > 9'000'000'000'000ull) {
      return std::unexpected(std::format("`{}` is no hold in milliseconds", words[2]));
    }
    const auto b = button(words[1]);
    if (!b) return std::unexpected(b.error());
    return What::press(*b, std::chrono::milliseconds(static_cast<i64>(*ms)));
  }
  if (verb == "down" && n == 2) {
    const auto b = button(words[1]);
    if (!b) return std::unexpected(b.error());
    return What::down(*b);
  }
  if (verb == "up" && n == 2) {
    const auto b = button(words[1]);
    if (!b) return std::unexpected(b.error());
    return What::up(*b);
  }
  if (verb == "stick" && n == 4) {
    const auto s = side(words[1]);
    if (!s) return std::unexpected(s.error());
    const auto x = level(words[2], -1.0f);
    if (!x) return std::unexpected(x.error());
    const auto y = level(words[3], -1.0f);
    if (!y) return std::unexpected(y.error());
    return What::stick(*s, *x, *y);
  }
  if (verb == "trigger" && n == 3) {
    const auto s = side(words[1]);
    if (!s) return std::unexpected(s.error());
    const auto v = level(words[2], 0.0f);
    if (!v) return std::unexpected(v.error());
    return What::trigger(*s, *v);
  }
  return std::unexpected(std::string("not a step (press, down, up, stick, trigger)"));
}

bool is_space(char c) noexcept { return c == ' ' || (c >= '\t' && c <= '\r'); }

/// The host's input with the script's pad on host slot 0.
class Scripted final : public Source {
 public:
  Scripted(std::unique_ptr<Source> host, Script script) noexcept
      : host_(std::move(host)), script_(std::move(script)) {}

  std::optional<PadState> pad(usize slot) override {
    const std::optional<PadState> host = host_->pad(slot);
    if (slot != 0) return host;
    script_.advance(std::chrono::steady_clock::now(), script_.pending.empty() ? 0 : frame_current());
    return script_.over(host ? *host : PadState{});
  }
  std::vector<KeyState> keys() override { return host_->keys(); }
  Rumbler rumbler() const override { return host_->rumbler(); }

 private:
  std::unique_ptr<Source> host_;
  Script script_;
};

/// `FILETIME`, declared by hand.
struct FileTime {
  u32 low;
  u32 high;
};

/// When the process was created; the script's seconds count from it.
Instant process_start() {
  FileTime created{}, exited{}, kernel{}, user{};
  // Our own process (the pseudo handle) and four valid out pointers.
  void* const process = reinterpret_cast<void*>(static_cast<iptr>(-1));
  const i32 ok = LARP_HLE_HOST("kernel32.dll", "GetProcessTimes",
                               i32(void*, FileTime*, FileTime*, FileTime*, FileTime*))(process, &created, &exited,
                                                                                       &kernel, &user);
  const Instant now = std::chrono::steady_clock::now();
  // FILETIME: 100 ns units since 1601, 11,644,473,600 s before 1970.
  const u64 created_100ns = (static_cast<u64>(created.high) << 32) | created.low;
  const i64 unix_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
  const u64 now_100ns = (unix_ns > 0 ? static_cast<u64>(unix_ns) / 100 : 0) + 116'444'736'000'000'000ull;
  if (ok != 0 && created_100ns != 0 && now_100ns >= created_100ns) {
    const u64 age_100ns = now_100ns - created_100ns;
    if (age_100ns < 0x7FFFFFFFFFFFFFFFull / 100) return now - Duration(static_cast<i64>(age_100ns * 100));
  }
  LARP_LOG(Warn, "gameinput", "input script: no process start time; seconds count from now");
  return now;
}

}  // namespace

std::string to_string(const What& w) {
  switch (w.kind) {
    case What::Kind::Press:
      return std::format("press {} {} ms", button_name(w.button),
                         std::chrono::duration_cast<std::chrono::milliseconds>(w.held).count());
    case What::Kind::Down: return std::format("down {}", button_name(w.button));
    case What::Kind::Up: return std::format("up {}", button_name(w.button));
    case What::Kind::Stick: return std::format("stick {} {} {}", side_name(w.side), w.x, w.y);
    case What::Kind::Trigger: return std::format("trigger {} {}", side_name(w.side), w.x);
  }
  return std::string();
}

std::expected<std::vector<Step>, ParseError> parse(std::string_view text) {
  std::vector<Step> steps;
  // A UTF-8 byte order mark before the first line is skipped (PowerShell 5's
  // `-Encoding UTF8`, Notepad's "UTF-8 with BOM").
  while (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
  usize line_number = 0;
  while (!text.empty()) {
    ++line_number;
    const usize end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    line = line.substr(0, line.find('#'));
    std::vector<std::string_view> words;
    usize i = 0;
    while (i < line.size()) {
      while (i < line.size() && is_space(line[i])) ++i;
      const usize from = i;
      while (i < line.size() && !is_space(line[i])) ++i;
      if (i > from) words.push_back(line.substr(from, i - from));
    }
    if (words.empty()) continue;
    const auto at = when(words[0]);
    if (!at) return std::unexpected(ParseError{line_number, at.error()});
    const auto does = what(std::span<const std::string_view>(words).subspan(1));
    if (!does) return std::unexpected(ParseError{line_number, does.error()});
    steps.push_back(Step{*at, *does});
  }
  return steps;
}

void Script::advance(Instant now, u64 frame) {
  std::erase_if(releases, [&](const std::pair<Instant, u32>& r) {
    const bool due = r.first <= now;
    if (due) buttons &= ~r.second;
    return due;
  });
  if (pending.empty()) return;
  const Duration elapsed = now > started ? std::chrono::duration_cast<Duration>(now - started) : Duration{};
  std::vector<Step> due;
  std::vector<Step> left;
  for (const Step& s : pending) {
    const bool is_due = s.when.is_frame ? frame >= s.when.frame : elapsed >= s.when.seconds;
    (is_due ? due : left).push_back(s);
  }
  pending = std::move(left);
  for (const Step& step : due) {
    const std::string name = to_string(step.what);
    LARP_LOG_RATE(Debug, 20, 0, "gameinput", "input script: step", log_arg("frame", frame),
                  log_arg("seconds", std::chrono::duration<double>(elapsed).count()), log_arg("step", name));
    const What& w = step.what;
    switch (w.kind) {
      // A button's latest step decides when it goes up: a release an
      // earlier press left pending is dropped.
      case What::Kind::Press:
        buttons |= w.button;
        std::erase_if(releases, [&](const std::pair<Instant, u32>& r) { return r.second == w.button; });
        releases.emplace_back(now + w.held, w.button);
        break;
      case What::Kind::Down:
        buttons |= w.button;
        std::erase_if(releases, [&](const std::pair<Instant, u32>& r) { return r.second == w.button; });
        break;
      case What::Kind::Up:
        buttons &= ~w.button;
        std::erase_if(releases, [&](const std::pair<Instant, u32>& r) { return r.second == w.button; });
        break;
      case What::Kind::Stick:
        if (w.x != 0.0f || w.y != 0.0f) {
          sticks[w.side] = std::pair<float, float>{w.x, w.y};
        } else {
          sticks[w.side].reset();
        }
        break;
      case What::Kind::Trigger:
        if (w.x != 0.0f) {
          triggers[w.side] = w.x;
        } else {
          triggers[w.side].reset();
        }
        break;
    }
  }
}

PadState Script::over(PadState pad) const noexcept {
  PadState out;
  out.buttons = pad.buttons | buttons;
  out.left_trigger = triggers[0] ? *triggers[0] : pad.left_trigger;
  out.right_trigger = triggers[1] ? *triggers[1] : pad.right_trigger;
  out.left_x = sticks[0] ? sticks[0]->first : pad.left_x;
  out.left_y = sticks[0] ? sticks[0]->second : pad.left_y;
  out.right_x = sticks[1] ? sticks[1]->first : pad.right_x;
  out.right_y = sticks[1] ? sticks[1]->second : pad.right_y;
  return out;
}

std::unique_ptr<Source> wrap(std::unique_ptr<Source> host) {
  const std::optional<Path> path = env_path(L"LARP_INPUT_SCRIPT");
  if (!path) return host;
  const std::string shown = path_text(*path);
  std::ifstream in(*path, std::ios::binary);
  if (!in) {
    LARP_LOG(Warn, "gameinput", "input script: not read, none is played", log_arg("path", shown));
    return host;
  }
  const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  auto steps = parse(text);
  if (!steps) {
    LARP_LOG(Warn, "gameinput", "input script: refused, none is played", log_arg("path", shown),
             log_arg("line", steps.error().line), log_arg("why", steps.error().what));
    return host;
  }
  Script script;
  script.started = process_start();
  const double age =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - script.started).count();
  LARP_LOG(Info, "gameinput", "input script: played on pad slot 0, which is connected from now on",
           log_arg("path", shown), log_arg("steps", steps->size()), log_arg("process_age_s", age));
  script.pending = std::move(*steps);
  return std::make_unique<Scripted>(std::move(host), std::move(script));
}

}  // namespace larp::hle::gameinput::script
