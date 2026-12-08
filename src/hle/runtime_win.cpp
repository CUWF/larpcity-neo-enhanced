// Process-wide state the implementations need (port of larp-hle runtime.rs).
#include "larp/hle/runtime.h"

#include <atomic>
#include <charconv>
#include <mutex>
#include <system_error>
#include <utility>
#include <vector>

#include <windows.h>

#include "larp/loader/crash.h"

#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif

namespace larp::hle::runtime {

namespace {

std::atomic<uptr> g_main_image{0};

// Original file of each title image we mapped, by base address. Never destroyed.
struct ImagePaths {
  std::mutex lock;
  std::vector<std::pair<uptr, Path>> list;
};

ImagePaths& image_paths() {
  static ImagePaths* const paths = new ImagePaths;
  return *paths;
}

void drop(std::vector<std::pair<uptr, Path>>& list, uptr base) {
  std::erase_if(list, [base](const std::pair<uptr, Path>& entry) { return entry.first == base; });
}

bool equal_ignoring_ascii_case(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  const auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
  for (usize i = 0; i < a.size(); ++i) {
    if (lower(a[i]) != lower(b[i])) return false;
  }
  return true;
}

std::atomic<const TitleDllLoader*> g_title_dll_loader{nullptr};

struct TitleSlot {
  std::mutex lock;
  std::optional<Title> title;
};

TitleSlot& title_slot() {
  static TitleSlot* const slot = new TitleSlot;
  return *slot;
}

bool is_space(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

std::string_view trim(std::string_view text) noexcept {
  while (!text.empty() && is_space(text.front())) text.remove_prefix(1);
  while (!text.empty() && is_space(text.back())) text.remove_suffix(1);
  return text;
}

void replace_all(std::string& text, std::string_view from, std::string_view to) {
  usize at = 0;
  while ((at = text.find(from, at)) != std::string::npos) {
    text.replace(at, from.size(), to);
    at += to.size();
  }
}

// Each element of an XML text as its path from the root (`Game/TitleId`) and
// its trimmed text up to the first child, the predefined entities decoded;
// comments, CDATA sections, declarations and attributes are skipped.
std::vector<std::pair<std::string, std::string>> elements(std::string_view text) {
  constexpr usize npos = std::string_view::npos;
  std::vector<std::pair<std::string, std::string>> out;
  std::vector<std::string_view> path;
  std::string_view rest = text;
  for (;;) {
    const usize open = rest.find('<');
    if (open == npos) break;
    rest.remove_prefix(open);
    usize end = npos;
    if (rest.starts_with("<!--")) {
      if (const usize e = rest.find("-->"); e != npos) end = e + 3;
    } else if (rest.starts_with("<![CDATA[")) {
      if (const usize e = rest.find("]]>"); e != npos) end = e + 3;
    } else {
      if (const usize e = rest.find('>'); e != npos) end = e + 1;
    }
    if (end == npos) break;
    const std::string_view tag = rest.substr(1, end - 2);
    rest.remove_prefix(end);
    if (tag.starts_with('!') || tag.starts_with('?')) continue;
    if (tag.starts_with('/')) {
      const std::string_view name = trim(tag.substr(1));
      for (usize at = path.size(); at-- > 0;) {
        if (path[at] == name) {
          path.resize(at);
          break;
        }
      }
      continue;
    }
    const bool closed = tag.ends_with('/');
    std::string_view name = tag;
    while (name.ends_with('/')) name.remove_suffix(1);
    while (!name.empty() && is_space(name.front())) name.remove_prefix(1);
    usize name_len = 0;
    while (name_len < name.size() && !is_space(name[name_len])) ++name_len;
    name = name.substr(0, name_len);
    path.push_back(name);

    std::string body(trim(rest.substr(0, rest.find('<'))));
    replace_all(body, "&lt;", "<");
    replace_all(body, "&gt;", ">");
    replace_all(body, "&quot;", "\"");
    replace_all(body, "&apos;", "'");
    replace_all(body, "&amp;", "&");

    std::string joined;
    for (const std::string_view part : path) {
      if (!joined.empty()) joined += '/';
      joined += part;
    }
    out.emplace_back(std::move(joined), std::move(body));
    if (closed) path.pop_back();
  }
  return out;
}

// A whole text as a number in `base` (an optional leading `+`, digits only,
// no overflow), as Rust's integer parsing takes it.
template <class T>
std::optional<T> parse_whole(std::string_view text, int base) noexcept {
  if (text.starts_with('+')) text.remove_prefix(1);
  if (text.empty()) return std::nullopt;
  T value{};
  const char* const last = text.data() + text.size();
  const std::from_chars_result r = std::from_chars(text.data(), last, value, base);
  if (r.ec != std::errc{} || r.ptr != last) return std::nullopt;
  return value;
}

// Rust's `Path::with_file_name`: the last component replaced by `name`,
// joined as Rust's `push` joins (the host's separator, whichever one stood
// before the replaced component).
Path with_file_name(const Path& base, const wchar_t* name) {
  Path out = base;
  if (!out.has_filename() && out.has_relative_path()) out = out.parent_path();  // a trailing separator
  if (out.filename() == L"..") return out / name;
  return out.parent_path() / name;
}

}  // namespace

void set_main_image(uptr base) noexcept { g_main_image.store(base, std::memory_order_release); }

std::optional<uptr> main_image() noexcept {
  const uptr base = g_main_image.load(std::memory_order_acquire);
  if (base == 0) return std::nullopt;
  return base;
}

void set_image_path(uptr base, const Path& path) {
  std::error_code ec;
  Path absolute = std::filesystem::absolute(path, ec);
  if (ec) absolute = path;
  ImagePaths& paths = image_paths();
  const std::scoped_lock lock(paths.lock);
  drop(paths.list, base);
  paths.list.emplace_back(base, std::move(absolute));
}

void forget_image(uptr base) {
  ImagePaths& paths = image_paths();
  const std::scoped_lock lock(paths.lock);
  drop(paths.list, base);
}

std::optional<Path> image_path(uptr base) {
  ImagePaths& paths = image_paths();
  const std::scoped_lock lock(paths.lock);
  for (const auto& [b, p] : paths.list) {
    if (b == base) return p;
  }
  return std::nullopt;
}

std::optional<uptr> image_named(std::string_view file) {
  ImagePaths& paths = image_paths();
  const std::scoped_lock lock(paths.lock);
  for (const auto& [b, p] : paths.list) {
    if (!p.has_filename()) continue;
    const std::string name = crash::detail::utf8(p.filename().native());
    if (equal_ignoring_ascii_case(name, file)) return b;
  }
  return std::nullopt;
}

void set_title_dll_loader(TitleDllLoader loader) {
  const TitleDllLoader* const mine = new TitleDllLoader(std::move(loader));
  const TitleDllLoader* expected = nullptr;
  if (!g_title_dll_loader.compare_exchange_strong(expected, mine, std::memory_order_acq_rel)) delete mine;
}

TitleDllResult load_title_dll(std::string_view file) {
  const TitleDllLoader* const load = g_title_dll_loader.load(std::memory_order_acquire);
  if (load == nullptr || !*load) return std::optional<uptr>{};
  return (*load)(file);
}

Title Title::from_manifest(std::string_view text) {
  const std::vector<std::pair<std::string, std::string>> all = elements(text);
  const auto get = [&all](std::string_view path) -> std::optional<std::string_view> {
    for (const auto& [p, body] : all) {
      if (p == path) return std::string_view(body);
    }
    return std::nullopt;
  };
  Title out;
  if (const auto v = get("Game/TitleId")) out.id = parse_whole<u32>(*v, 16).value_or(0);
  if (const auto v = get("Game/StoreId")) out.store_id = std::string(*v);
  u64 storage_mb = 0;
  if (const auto v = get("Game/PersistentLocalStorage/SizeMB")) storage_mb = parse_whole<u64>(*v, 10).value_or(0);
  out.storage_bytes = storage_mb << 20;
  return out;
}

Path Title::saves() const { return with_file_name(storage, L"saves"); }

Path Title::settings_file() const { return with_file_name(storage, L"settings.ini"); }

void set_title(Title title) {
  TitleSlot& slot = title_slot();
  const std::scoped_lock lock(slot.lock);
  slot.title = std::move(title);
}

Title title() {
  TitleSlot& slot = title_slot();
  const std::scoped_lock lock(slot.lock);
  return slot.title.value_or(Title{});
}

void use_console_timers() noexcept {
  PROCESS_POWER_THROTTLING_STATE keep{};
  keep.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  keep.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
  keep.StateMask = 0;
  ::SetProcessInformation(::GetCurrentProcess(), ProcessPowerThrottling, &keep, sizeof keep);
  // The Rust calls winmm's timeBeginPeriod(1). winmm is outside the DLLs
  // this project links, so the request is made the way that call makes it:
  // ntdll's NtSetTimerResolution, 1 ms in 100 ns units, held for the run.
  using SetResolution = LONG(NTAPI*)(ULONG, BOOLEAN, PULONG);
  const HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
  if (ntdll == nullptr) return;
  const SetResolution set = reinterpret_cast<SetResolution>(::GetProcAddress(ntdll, "NtSetTimerResolution"));
  if (set == nullptr) return;
  ULONG actual = 0;
  set(10'000, TRUE, &actual);
}

}  // namespace larp::hle::runtime
