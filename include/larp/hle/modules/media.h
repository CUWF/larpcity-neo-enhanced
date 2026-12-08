// Media Foundation is the host's (`mfplat.dll` passes through), except for
// the source resolver: the host's would fetch `http`, `rtsp` and other URLs
// over the network, past `modules::net`. Titles get a proxy that opens local
// files only, with paths on our virtual drives rewritten to their host
// folders, and forwards everything else to the host's resolver (port of
// larp-hle modules/media.rs).
//
// As in the Rust, no Media Foundation header or library is used: the host's
// `MFCreateSourceResolver` is looked up by name and its object is called
// through its method table.
#pragma once

#include <expected>
#include <string>
#include <string_view>

#include "larp/core/base.h"
#include "larp/hle/modules/xgameruntime.h"
#include "larp/hle/registry.h"

namespace larp::hle::media {

using xgameruntime::Hresult;

// `E_NOINTERFACE`, `E_POINTER` (macros in the Windows headers, hence the names).
inline constexpr Hresult kNoInterface = static_cast<Hresult>(0x80004002u);
inline constexpr Hresult kPointer = static_cast<Hresult>(0x80004003u);
// What Media Foundation answers for a URL scheme it has no handler for.
inline constexpr Hresult kUnsupportedScheme = static_cast<Hresult>(0xC00D36C3u);

// The proxy resolver as title code sees it: its first word points at the
// method table of `IMFSourceResolver`.
struct Resolver;

// The host's resolver behind our proxy.
Hresult MFCreateSourceResolver(Resolver** out);

[[nodiscard]] HleModule module();

namespace detail {

// Why a URL was refused: its scheme (lower case; "unc" for a network path)
// and its host.
struct Refusal {
  std::string scheme;
  std::string host;

  friend bool operator==(const Refusal&, const Refusal&) = default;
};

// Where a resolver may read `url` from: the string to hand to the host (its
// c_str() is the NUL-terminated string the Rust builds), or the refusal for
// anything that is not a local file.
[[nodiscard]] std::expected<std::wstring, Refusal> local(std::wstring_view url);

// `%XX` escapes decoded (UTF-8 in and out; bytes that are not UTF-8 after
// decoding become U+FFFD, as String::from_utf8_lossy).
[[nodiscard]] std::string percent_decode(std::string_view s);

}  // namespace detail

}  // namespace larp::hle::media
