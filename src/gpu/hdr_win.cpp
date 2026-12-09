#include "larp/gpu/hdr.h"

#include <windows.h>
#include <dxgi1_6.h>

#include <atomic>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>

#include "env_win.h"
#include "larp/core/log.h"
#include "larp/core/switch.h"

namespace larp::gpu::hdr {
namespace {

constexpr std::string_view kModule = "larp_gpu::hdr";

std::atomic<bool> g_hdr_active{false};

bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

bool same_ignoring_case(std::string_view a, std::string_view lower) noexcept {
  if (a.size() != lower.size()) return false;
  for (usize i = 0; i < a.size(); ++i) {
    const char c = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
    if (c != lower[i]) return false;
  }
  return true;
}

// LARP_<name>, else DARNER_<name>, as `var(a).or_else(|_| var(b))`.
std::optional<std::string> either(const wchar_t* larp, const wchar_t* darner) {
  if (auto v = env::var(larp)) return v;
  return env::var(darner);
}

std::optional<DXGI_OUTPUT_DESC1> output_desc() {
  const HMODULE dxgi = LoadLibraryExW(L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (dxgi == nullptr) return std::nullopt;
  using Create = HRESULT(WINAPI*)(REFIID, void**);
  const auto create = reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(dxgi, "CreateDXGIFactory1")));
  if (create == nullptr) return std::nullopt;
  std::optional<DXGI_OUTPUT_DESC1> out;
  IDXGIFactory1* factory = nullptr;
  if (FAILED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || factory == nullptr) return out;
  IDXGIAdapter1* adapter = nullptr;
  if (SUCCEEDED(factory->EnumAdapters1(0, &adapter)) && adapter != nullptr) {
    IDXGIOutput* output = nullptr;
    if (SUCCEEDED(adapter->EnumOutputs(0, &output)) && output != nullptr) {
      IDXGIOutput6* output6 = nullptr;
      if (SUCCEEDED(output->QueryInterface(__uuidof(IDXGIOutput6), reinterpret_cast<void**>(&output6))) &&
          output6 != nullptr) {
        DXGI_OUTPUT_DESC1 desc{};
        if (SUCCEEDED(output6->GetDesc1(&desc))) out = desc;
        output6->Release();
      }
      output->Release();
    }
    adapter->Release();
  }
  factory->Release();
  return out;
}

}  // namespace

bool asked_on(std::string_view value) noexcept { return switches::detail::trimmed(value) == "1"; }

bool hdr_enabled() {
  static const bool on = [] {
    const auto larp = env::var(L"LARP_HDR");
    if (larp && asked_on(*larp)) return true;
    const auto darner = env::var(L"DARNER_HDR");
    return darner && asked_on(*darner);
  }();
  return on;
}

bool hdr_active() noexcept { return g_hdr_active.load(std::memory_order_relaxed); }

namespace detail {

std::optional<f32> parse_f32(std::string_view text) noexcept {
  std::string_view s = text;
  bool negative = false;
  if (!s.empty() && (s.front() == '+' || s.front() == '-')) {
    negative = s.front() == '-';
    s.remove_prefix(1);
  }
  if (same_ignoring_case(s, "inf") || same_ignoring_case(s, "infinity")) {
    const f32 inf = std::numeric_limits<f32>::infinity();
    return negative ? -inf : inf;
  }
  if (same_ignoring_case(s, "nan")) {
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    return negative ? -nan : nan;
  }
  // Digits, an optional point with digits on either side of it (on one at
  // least), an optional exponent with digits.
  usize i = 0;
  const usize int_at = i;
  while (i < s.size() && is_digit(s[i])) ++i;
  const usize int_len = i - int_at;
  usize frac_at = i, frac_len = 0;
  if (i < s.size() && s[i] == '.') {
    frac_at = ++i;
    while (i < s.size() && is_digit(s[i])) ++i;
    frac_len = i - frac_at;
  }
  if (int_len + frac_len == 0) return std::nullopt;
  bool exp_negative = false;
  i64 exponent = 0;
  if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
    ++i;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) exp_negative = s[i++] == '-';
    const usize exp_at = i;
    while (i < s.size() && is_digit(s[i])) {
      if (exponent < 1'000'000'000) exponent = exponent * 10 + (s[i] - '0');
      ++i;
    }
    if (i == exp_at) return std::nullopt;
  }
  if (i != s.size()) return std::nullopt;
  f32 value = 0;
  const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), value);
  if (error == std::errc::result_out_of_range) {
    // Too large for an f32, or too small: which, by where the first digit
    // that is not zero stands.
    i64 magnitude = exp_negative ? -exponent : exponent;
    bool any = false;
    for (usize k = int_at; k < int_at + int_len && !any; ++k)
      if (s[k] != '0') {
        magnitude += static_cast<i64>(int_at + int_len - k);
        any = true;
      }
    for (usize k = 0; k < frac_len && !any; ++k)
      if (s[frac_at + k] != '0') {
        magnitude -= static_cast<i64>(k);
        any = true;
      }
    value = any && magnitude > 0 ? std::numeric_limits<f32>::infinity() : 0.0f;
  } else if (error != std::errc() || end != s.data() + s.size()) {
    return std::nullopt;
  }
  return negative ? -value : value;
}

f32 paper_white_of(std::optional<std::string_view> value) noexcept {
  f32 nits = 150.0f;
  if (value)
    if (const auto parsed = parse_f32(switches::detail::trimmed(*value)); parsed && std::isfinite(*parsed))
      nits = *parsed;
  return nits < 80.0f ? 80.0f : nits > 500.0f ? 500.0f : nits;
}

std::array<f32, 3> luminance(f32 min_nits, f32 max_nits, f32 max_full_nits,
                             std::optional<std::string_view> max_said) noexcept {
  std::optional<f32> override_max;
  if (max_said)
    if (const auto parsed = parse_f32(switches::detail::trimmed(*max_said))) {
      // f32::clamp: a NaN stays one.
      const f32 n = *parsed;
      override_max = n < 200.0f ? 200.0f : n > 10'000.0f ? 10'000.0f : n;
    }
  const f32 min = min_nits > 0.0f && std::isfinite(min_nits) ? min_nits : 0.001f;
  f32 max = max_nits > 100.0f && std::isfinite(max_nits) ? max_nits : 1000.0f;
  f32 max_full = max_full_nits > 100.0f && std::isfinite(max_full_nits) ? max_full_nits : max;
  if (override_max) {
    max = *override_max;
    // f32::min: the other where one is a NaN.
    const f32 m = *override_max;
    max_full = std::isnan(m) ? max_full : std::isnan(max_full) ? m : (max_full < m ? max_full : m);
  }
  return {min, max, max_full};
}

}  // namespace detail

f32 paper_white() {
  static const f32 nits = [] {
    const auto said = either(L"LARP_HDR_PAPER_WHITE", L"DARNER_HDR_PAPER_WHITE");
    return detail::paper_white_of(said ? std::optional<std::string_view>(*said) : std::nullopt);
  }();
  return nits;
}

std::optional<std::array<f32, 3>> display_info() {
  static const std::optional<std::array<f32, 3>> info = []() -> std::optional<std::array<f32, 3>> {
    if (!hdr_enabled()) return std::nullopt;
    const auto d = output_desc();
    if (!d) {
      log_text(Level::Warn, kModule, "HDR: could not query DXGI output; falling back to SDR");
      return std::nullopt;
    }
    log_text(Level::Info, kModule,
             std::format("HDR display output queried via DXGI color_space={} min_nits={} max_nits={} max_full_nits={}",
                         static_cast<i32>(d->ColorSpace), d->MinLuminance, d->MaxLuminance, d->MaxFullFrameLuminance));
    if (d->ColorSpace != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {
      log_text(Level::Warn, kModule,
               std::format("HDR: Windows display is not in HDR mode; falling back to SDR color_space={}",
                           static_cast<i32>(d->ColorSpace)));
      return std::nullopt;
    }
    const auto said = either(L"LARP_HDR_MAX_NITS", L"DARNER_HDR_MAX_NITS");
    return detail::luminance(d->MinLuminance, d->MaxLuminance, d->MaxFullFrameLuminance,
                             said ? std::optional<std::string_view>(*said) : std::nullopt);
  }();
  return info;
}

void apply_swap_chain(IDXGISwapChain3* swap_chain, u32 format) {
  const bool want_hdr = display_info().has_value() && format == static_cast<u32>(DXGI_FORMAT_R10G10B10A2_UNORM);
  const DXGI_COLOR_SPACE_TYPE cs =
      want_hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  const bool ok = SUCCEEDED(swap_chain->SetColorSpace1(cs));
  g_hdr_active.store(want_hdr && ok, std::memory_order_relaxed);
  if (want_hdr) {
    if (ok)
      log_text(Level::Info, kModule, "swap chain: HDR10 (DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) active");
    else
      log_text(Level::Warn, kModule, "swap chain: SetColorSpace1(HDR10) failed; presenting SDR");
  }
}

}  // namespace larp::gpu::hdr
