// HDR mode, deferrals, URIs, screenshots (port of larp-hle
// modules/display.rs); see the header.
#include "larp/hle/modules/display.h"

#include <cstring>
#include <string>

#include "larp/core/log.h"
#include "larp/hle/gpu_hooks.h"
#include "larp/hle/modules/xasync.h"

#include <windows.h>

namespace larp::hle::display {

namespace {

using xgameruntime::Object;

// 1: enabled (HDR10 when `LARP_HDR=1` and the display is in HDR, which the
// GPU layer says), 2: disabled (SDR).
u32 try_enable_hdr(const Object*, u32 preference, void* info) {
  f32 nits[3] = {};
  if (hdr_display_info(nits)) {
    // XDisplayHdrModeInfo: { f32 minToneMapLuminance, maxToneMapLuminance,
    // maxFullFrameToneMapLuminance }, the title's.
    if (info != nullptr) std::memcpy(info, nits, sizeof nits);
    LARP_LOG(Info, "hle", "HDR mode: enabled (HDR10)", log_arg("preference", preference), log_arg("min", nits[0]),
             log_arg("max", nits[1]), log_arg("max_full", nits[2]));
    return 1;
  }
  LARP_LOG(Debug, "hle", "HDR mode: disabled (SDR presentation)", log_arg("preference", preference));
  return 2;
}

// Nothing launches URIs for the title: no store, browser or console app
// exists here, and the console's are online services.
Hresult launch_uri(const Object*, const void*, const char* uri) {
  const std::string shown = xgameruntime::text(uri).value_or(std::string());
  LARP_LOG(Debug, "hle", "URI: not launched", log_arg("uri", shown));
  return xgameruntime::kNotSupported;
}

Hresult last_error() {
  const DWORD code = ::GetLastError();
  return static_cast<Hresult>(0x80070000u | (code & 0xffffu));
}

// A deferral keeps the host display on, as on the console, through a power
// request; the handle is that request.
Hresult acquire_deferral(const Object*, void** out) {
  if (out == nullptr) return xasync::kInvalidArg;
  wchar_t reason[] = L"Title display deferral";
  REASON_CONTEXT context{};
  context.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
  context.Reason.SimpleReasonString = reason;
  // A valid context; the string is copied by the call.
  const HANDLE request = ::PowerCreateRequest(&context);
  if (request == INVALID_HANDLE_VALUE) return last_error();
  if (::PowerSetRequest(request, PowerRequestDisplayRequired) == 0) {
    const Hresult hr = last_error();
    ::CloseHandle(request);  // not handed out
    return hr;
  }
  return xgameruntime::put(out, request);
}

void close_deferral(const Object*, void* handle) {
  if (handle != nullptr) {
    // A request from `acquire_deferral`.
    ::PowerClearRequest(handle, PowerRequestDisplayRequired);
    ::CloseHandle(handle);
  }
}

// shortcut: screenshots fail as if capture were unavailable. Taking one
// needs a hook in the GPU side: the last presented frame read back as BGRA8
// (size, row pitch, bytes) on request, copied from the back buffer after
// `PresentX`.
Hresult take_screenshot(const Object*, const void*, void*) {
  LARP_LOG(Debug, "hle", "screenshot: not taken");
  return xgameruntime::kNotSupported;
}

const xgameruntime::Methods<5> kHdrVtable{{
    LARP_HLE_MISSING(0),
    LARP_HLE_SLOT(xgameruntime::add_ref),
    LARP_HLE_SLOT(xgameruntime::add_ref),
    LARP_HLE_MISSING(3),
    LARP_HLE_SLOT(try_enable_hdr),  // 0x20
}};

const xgameruntime::Methods<6> kShellVtable{{
    LARP_HLE_MISSING(0),
    LARP_HLE_SLOT(xgameruntime::add_ref),
    LARP_HLE_SLOT(xgameruntime::add_ref),
    LARP_HLE_SLOT(launch_uri),        // 0x18
    LARP_HLE_SLOT(acquire_deferral),  // 0x20
    LARP_HLE_SLOT(close_deferral),    // 0x28
}};

const xgameruntime::Methods<6> kCaptureVtable{{
    LARP_HLE_MISSING(0),
    LARP_HLE_SLOT(xgameruntime::add_ref),
    LARP_HLE_SLOT(xgameruntime::add_ref),
    LARP_HLE_MISSING(3),             // 0x18 diagnostic screenshot
    LARP_HLE_MISSING(4),             // 0x20 diagnostic clip
    LARP_HLE_SLOT(take_screenshot),  // 0x28
}};

}  // namespace

const xgameruntime::Object hdr_object{kHdrVtable.slots, "hdr"};
const xgameruntime::Object shell_object{kShellVtable.slots, "shell"};
const xgameruntime::Object capture_object{kCaptureVtable.slots, "capture"};

std::span<const xgameruntime::Interface> interfaces() noexcept {
  static const xgameruntime::Interface kInterfaces[] = {
      {kHdrProvider, kHdrIid, &hdr_object},
      {kShell, kShell, &shell_object},
      {kCaptureProvider, kCaptureIid2026, &capture_object},
  };
  return kInterfaces;
}

}  // namespace larp::hle::display
