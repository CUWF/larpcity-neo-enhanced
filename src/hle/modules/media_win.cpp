// Port of larp-hle modules/media.rs: the source resolver proxy.
#include "larp/hle/modules/media.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <optional>
#include <set>
#include <utility>

#include "larp/core/log.h"
#include "larp/hle/host.h"
#include "larp/hle/modules/files.h"

namespace larp::hle::media {

static_assert(sizeof(wchar_t) == 2, "wide strings are UTF-16 here");

namespace {

using xgameruntime::Guid;
using xgameruntime::kOk;

constexpr Guid kIidUnknown{0x00000000, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
constexpr Guid kIidResolver{0xFBE5A32D, 0xA497, 0x4B61, {0xBB, 0x85, 0x97, 0xB1, 0xA8, 0x48, 0xA6, 0xE3}};

// Text conversions (the Rust works on a lossy UTF-8 copy of the URL).

void push_utf8(std::string& out, u32 c) {
  if (c < 0x80) {
    out.push_back(static_cast<char>(c));
  } else if (c < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (c >> 6)));
    out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
  } else if (c < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (c >> 12)));
    out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (c >> 18)));
    out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
  }
}

// String::from_utf16_lossy: unpaired surrogates become U+FFFD.
std::string utf16_lossy(std::wstring_view s) {
  std::string out;
  out.reserve(s.size());
  for (usize i = 0; i < s.size(); ++i) {
    u32 c = static_cast<u16>(s[i]);
    if (c >= 0xD800 && c <= 0xDBFF) {
      const u32 lo = i + 1 < s.size() ? static_cast<u32>(static_cast<u16>(s[i + 1])) : 0u;
      if (lo >= 0xDC00 && lo <= 0xDFFF) {
        c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
        ++i;
      } else {
        c = 0xFFFD;
      }
    } else if (c >= 0xDC00 && c <= 0xDFFF) {
      c = 0xFFFD;
    }
    push_utf8(out, c);
  }
  return out;
}

// Valid UTF-8 as UTF-16.
std::wstring utf8_to_wide(std::string_view s) {
  std::wstring out;
  out.reserve(s.size());
  usize i = 0;
  while (i < s.size()) {
    const u32 b = static_cast<u8>(s[i]);
    u32 c = b;
    usize n = 1;
    if (b >= 0xF0) {
      c = b & 0x07;
      n = 4;
    } else if (b >= 0xE0) {
      c = b & 0x0F;
      n = 3;
    } else if (b >= 0xC0) {
      c = b & 0x1F;
      n = 2;
    }
    for (usize k = 1; k < n && i + k < s.size(); ++k) c = (c << 6) | (static_cast<u8>(s[i + k]) & 0x3Fu);
    i += n;
    if (c >= 0x10000) {
      c -= 0x10000;
      out.push_back(static_cast<wchar_t>(0xD800 + (c >> 10)));
      out.push_back(static_cast<wchar_t>(0xDC00 + (c & 0x3FF)));
    } else {
      out.push_back(static_cast<wchar_t>(c));
    }
  }
  return out;
}

// String::from_utf8_lossy: each maximal invalid part becomes one U+FFFD.
std::string utf8_lossy(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  // 0x100: past the end, in no range.
  const auto at = [&](usize i) -> u32 { return i < s.size() ? static_cast<u32>(static_cast<u8>(s[i])) : 0x100u; };
  usize i = 0;
  while (i < s.size()) {
    const u32 b = at(i);
    if (b < 0x80) {
      out.push_back(s[i]);
      ++i;
      continue;
    }
    usize need = 0;
    u32 lo = 0x80;
    u32 hi = 0xBF;
    if (b >= 0xC2 && b <= 0xDF) {
      need = 1;
    } else if (b >= 0xE0 && b <= 0xEF) {
      need = 2;
      if (b == 0xE0) lo = 0xA0;
      if (b == 0xED) hi = 0x9F;
    } else if (b >= 0xF0 && b <= 0xF4) {
      need = 3;
      if (b == 0xF0) lo = 0x90;
      if (b == 0xF4) hi = 0x8F;
    }
    usize got = 1;
    bool ok = need != 0;
    for (usize k = 1; ok && k <= need; ++k) {
      const u32 c = at(i + k);
      if (c < lo || c > hi) {
        ok = false;
      } else {
        ++got;
        lo = 0x80;
        hi = 0xBF;
      }
    }
    if (ok) {
      out.append(s.substr(i, got));
    } else {
      out.append("\xEF\xBF\xBD");
    }
    i += got;
  }
  return out;
}

constexpr bool ascii_alpha(char c) noexcept { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
constexpr bool ascii_digit(char c) noexcept { return c >= '0' && c <= '9'; }
constexpr char ascii_lower(char c) noexcept { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

constexpr int hex_digit(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// u8::from_str_radix(two characters, 16): a leading `+` is a sign.
std::optional<u8> hex_pair(char a, char b) noexcept {
  const int low = hex_digit(b);
  if (low < 0) return std::nullopt;
  if (a == '+') return static_cast<u8>(low);
  const int high = hex_digit(a);
  if (high < 0) return std::nullopt;
  return static_cast<u8>(high * 16 + low);
}

bool drive(std::string_view s) noexcept { return s.size() >= 2 && ascii_alpha(s[0]) && s[1] == ':'; }

std::string_view host_of(std::string_view rest) noexcept { return rest.substr(0, rest.find_first_of("/\\")); }

bool scheme_like(std::string_view s) noexcept {
  if (s.size() <= 1) return false;
  for (const char c : s) {
    if (!(ascii_alpha(c) || ascii_digit(c) || c == '+' || c == '-' || c == '.')) return false;
  }
  return true;
}

bool equals_ignore_ascii_case(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (usize i = 0; i < a.size(); ++i) {
    if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
  }
  return true;
}

std::unexpected<detail::Refusal> refuse(std::string_view scheme, std::string_view host) {
  return std::unexpected(detail::Refusal{std::string(scheme), std::string(host)});
}

}  // namespace

namespace detail {

std::string percent_decode(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  usize i = 0;
  while (i < s.size()) {
    std::optional<u8> v;
    if (s[i] == '%' && i + 3 <= s.size()) v = hex_pair(s[i + 1], s[i + 2]);
    if (v) {
      out.push_back(static_cast<char>(*v));
      i += 3;
    } else {
      out.push_back(s[i]);
      i += 1;
    }
  }
  return utf8_lossy(out);
}

std::expected<std::wstring, Refusal> local(std::wstring_view url) {
  const std::string text = utf16_lossy(url);
  const std::string_view tv = text;
  std::string path;
  if (tv.starts_with("\\\\?\\")) {
    std::string_view rest = tv.substr(4);
    if (!drive(rest)) {
      while (rest.starts_with("UNC\\")) rest.remove_prefix(4);
      return refuse("unc", host_of(rest));
    }
    path = text;
  } else if (tv.starts_with("\\\\") || tv.starts_with("//")) {
    return refuse("unc", host_of(tv.substr(2)));
  } else if (drive(tv)) {
    path = text;
  } else {
    const usize colon = tv.find(':');
    if (colon == std::string_view::npos || !scheme_like(tv.substr(0, colon))) {
      // A relative path.
      return std::wstring(url);
    }
    std::string scheme(tv.substr(0, colon));
    for (char& c : scheme) c = ascii_lower(c);
    const std::string_view rest = tv.substr(colon + 1);
    const bool has_authority = rest.starts_with("//");
    const std::string_view authority = has_authority ? rest.substr(2) : std::string_view();
    if (scheme != "file") {
      return refuse(scheme, has_authority ? host_of(authority) : std::string_view());
    }
    std::string_view p = rest;
    if (has_authority) {
      const std::string_view host = host_of(authority);
      if (!host.empty() && !equals_ignore_ascii_case(host, "localhost")) return refuse(scheme, host);
      p = authority.substr(host.size());
    }
    // Decoded first, so an escaped separator counts; two or more leading
    // separators make a network path (`file:////server/share`).
    const std::string decoded = percent_decode(p);
    usize leading_seps = 0;
    while (leading_seps < decoded.size() && (decoded[leading_seps] == '/' || decoded[leading_seps] == '\\')) {
      ++leading_seps;
    }
    if (leading_seps >= 2) return refuse("unc", host_of(std::string_view(decoded).substr(leading_seps)));
    path = decoded.substr(leading_seps);
    for (char& c : path) {
      if (c == '/') c = '\\';
    }
    if (!drive(path)) {
      // A local file without a drive: the host resolves it as is.
      return std::wstring(url);
    }
  }
  std::wstring wide = utf8_to_wide(path);
  if (std::optional<std::wstring> host_path = files::translate(wide)) {
    // The string's own terminator is the NUL the host needs.
    while (!host_path->empty() && host_path->back() == L'\0') host_path->pop_back();
    return std::move(*host_path);
  }
  return wide;
}

}  // namespace detail

namespace {

// The URL to give the host, or the refusal (logged once per scheme and host).
std::expected<std::wstring, Hresult> checked(const wchar_t* url) {
  if (url == nullptr) return std::unexpected(kPointer);
  // A NUL-terminated wide string from the title.
  usize len = 0;
  while (url[len] != 0) ++len;
  auto result = detail::local(std::wstring_view(url, len));
  if (result) return std::move(*result);
  static std::mutex lock;
  static std::set<std::pair<std::string, std::string>> refused;
  const detail::Refusal& refusal = result.error();
  bool first = false;
  {
    const std::lock_guard<std::mutex> guard(lock);
    first = refused.emplace(refusal.scheme, refusal.host).second;
  }
  if (first) {
    LARP_LOG(Warn, "media", "media: refused a URL that is not a local file", log_arg("scheme", refusal.scheme),
             log_arg("host", refusal.host));
  }
  return std::unexpected(kUnsupportedScheme);
}

// The host's resolver, called through its method table.
struct Host {
  const uptr* vtable;
};

// Method `n` of the host object, typed by the caller.
template <class Fn>
Fn* method(Host* self, usize n) noexcept {
  return reinterpret_cast<Fn*>(self->vtable[n]);
}

using Unknown = void*;

}  // namespace

namespace {
struct Methods;
}

struct Resolver {
  const Methods* vtable;
  Host* host;
  std::atomic<u32> refs;
};

namespace {

struct Methods {
  Hresult (*query_interface)(Resolver*, const Guid*, void**);
  u32 (*add_ref)(Resolver*);
  u32 (*release)(Resolver*);
  Hresult (*create_from_url)(Resolver*, const wchar_t*, u32, Unknown, u32*, Unknown*);
  Hresult (*create_from_stream)(Resolver*, Unknown, const wchar_t*, u32, Unknown, u32*, Unknown*);
  Hresult (*begin_from_url)(Resolver*, const wchar_t*, u32, Unknown, Unknown*, Unknown, Unknown);
  Hresult (*end_from_url)(Resolver*, Unknown, u32*, Unknown*);
  Hresult (*begin_from_stream)(Resolver*, Unknown, const wchar_t*, u32, Unknown, Unknown*, Unknown, Unknown);
  Hresult (*end_from_stream)(Resolver*, Unknown, u32*, Unknown*);
  Hresult (*cancel)(Resolver*, Unknown);
};

u32 add_ref(Resolver* self) { return self->refs.fetch_add(1, std::memory_order_relaxed) + 1; }

// Only the resolver's own interfaces: anything else could hand out the host
// object unguarded.
Hresult query_interface(Resolver* self, const Guid* iid, void** out) {
  if (iid == nullptr || out == nullptr) return kPointer;
  Guid wanted;
  std::memcpy(&wanted, iid, sizeof wanted);
  const bool found = wanted == kIidUnknown || wanted == kIidResolver;
  *out = found ? static_cast<void*>(self) : nullptr;
  if (!found) return kNoInterface;
  add_ref(self);
  return kOk;
}

u32 release(Resolver* self) {
  const u32 left = self->refs.fetch_sub(1, std::memory_order_acq_rel) - 1;
  if (left == 0) {
    // Made by MFCreateSourceResolver; this was the last reference, to the
    // proxy and to the host object it holds.
    Host* const host = self->host;
    delete self;
    // Slot 2 is `Release`.
    method<u32(Host*)>(host, 2)(host);
  }
  return left;
}

Hresult create_from_url(Resolver* self, const wchar_t* url, u32 flags, Unknown props, u32* kind, Unknown* object) {
  const auto checked_url = checked(url);
  if (!checked_url) {
    if (object != nullptr) *object = nullptr;
    return checked_url.error();
  }
  Host* const host = self->host;
  // Slot 3 is `CreateObjectFromURL`.
  const auto f = method<Hresult(Host*, const wchar_t*, u32, Unknown, u32*, Unknown*)>(host, 3);
  return f(host, checked_url->c_str(), flags, props, kind, object);
}

Hresult begin_from_url(Resolver* self, const wchar_t* url, u32 flags, Unknown props, Unknown* cookie,
                       Unknown callback, Unknown state) {
  const auto checked_url = checked(url);
  if (!checked_url) return checked_url.error();
  Host* const host = self->host;
  // Slot 5 is `BeginCreateObjectFromURL`.
  const auto f = method<Hresult(Host*, const wchar_t*, u32, Unknown, Unknown*, Unknown, Unknown)>(host, 5);
  return f(host, checked_url->c_str(), flags, props, cookie, callback, state);
}

Hresult create_from_stream(Resolver* self, Unknown stream, const wchar_t* url, u32 flags, Unknown props, u32* kind,
                           Unknown* object) {
  Host* const host = self->host;
  // Slot 4 is `CreateObjectFromByteStream`; the URL is only a hint for
  // picking a handler.
  const auto f = method<Hresult(Host*, Unknown, const wchar_t*, u32, Unknown, u32*, Unknown*)>(host, 4);
  return f(host, stream, url, flags, props, kind, object);
}

Hresult end_from_url(Resolver* self, Unknown result, u32* kind, Unknown* object) {
  Host* const host = self->host;
  // Slot 6 is `EndCreateObjectFromURL`.
  const auto f = method<Hresult(Host*, Unknown, u32*, Unknown*)>(host, 6);
  return f(host, result, kind, object);
}

Hresult begin_from_stream(Resolver* self, Unknown stream, const wchar_t* url, u32 flags, Unknown props,
                          Unknown* cookie, Unknown callback, Unknown state) {
  Host* const host = self->host;
  // Slot 7 is `BeginCreateObjectFromByteStream`.
  const auto f =
      method<Hresult(Host*, Unknown, const wchar_t*, u32, Unknown, Unknown*, Unknown, Unknown)>(host, 7);
  return f(host, stream, url, flags, props, cookie, callback, state);
}

Hresult end_from_stream(Resolver* self, Unknown result, u32* kind, Unknown* object) {
  Host* const host = self->host;
  // Slot 8 is `EndCreateObjectFromByteStream`.
  const auto f = method<Hresult(Host*, Unknown, u32*, Unknown*)>(host, 8);
  return f(host, result, kind, object);
}

Hresult cancel(Resolver* self, Unknown cookie) {
  Host* const host = self->host;
  // Slot 9 is `CancelObjectCreation`.
  const auto f = method<Hresult(Host*, Unknown)>(host, 9);
  return f(host, cookie);
}

const Methods kMethods{
    &query_interface,   &add_ref,      &release,           &create_from_url, &create_from_stream,
    &begin_from_url,    &end_from_url, &begin_from_stream, &end_from_stream, &cancel,
};

}  // namespace

Hresult MFCreateSourceResolver(Resolver** out) {
  if (out == nullptr) return kPointer;
  static const std::optional<uptr> create_address = host::function("mfplat.dll", "MFCreateSourceResolver");
  if (!create_address) return kUnsupportedScheme;
  // The host's `MFCreateSourceResolver(IMFSourceResolver**)`.
  const auto create = reinterpret_cast<Hresult (*)(Host**)>(*create_address);
  Host* host = nullptr;
  const Hresult hr = create(&host);
  if (hr < 0 || host == nullptr) return hr;
  *out = new Resolver{&kMethods, host, 1};
  return kOk;
}

HleModule module() {
  static constexpr std::string_view kDlls[] = {"mfplat.dll"};
  HleModule m;
  m.name = "media";
  m.dlls = kDlls;
  m.exports.push_back(LARP_HLE_EXPORT(MFCreateSourceResolver));
  return m;
}

}  // namespace larp::hle::media
