// Pass-through to the host's own implementation of shared APIs (port of
// larp-hle host.rs).
#include "larp/hle/host.h"

#include <mutex>
#include <unordered_map>

#include <windows.h>

#include "larp/hle/registry.h"

namespace larp::hle {

namespace {

// Module handles by lower-case DLL name. Never destroyed.
struct Modules {
  std::mutex lock;
  std::unordered_map<std::string, uptr> by_name;
};

Modules& modules_cache() {
  static Modules* const cache = new Modules;
  return *cache;
}

std::optional<uptr> host_module(std::string_view dll) {
  std::string key = detail::ascii_lower(dll);
  if (key.find('\0') != std::string::npos) return std::nullopt;
  Modules& cache = modules_cache();
  const std::scoped_lock lock(cache.lock);
  if (const auto found = cache.by_name.find(key); found != cache.by_name.end()) return found->second;
  // System32 only: never pick up a same-named DLL from the current folder or PATH.
  const uptr handle =
      reinterpret_cast<uptr>(::LoadLibraryExA(key.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
  if (handle == 0) return std::nullopt;
  cache.by_name.emplace(std::move(key), handle);
  return handle;
}

std::optional<uptr> host_resolve(std::string_view dll, const pe::ImportSymbol& symbol) {
  const std::optional<uptr> handle = host_module(dll);
  if (!handle) return std::nullopt;
  const HMODULE h = reinterpret_cast<HMODULE>(*handle);
  FARPROC proc = nullptr;
  if (symbol.by_ordinal) {
    // MAKEINTRESOURCE-style ordinal lookup.
    proc = ::GetProcAddress(h, reinterpret_cast<LPCSTR>(static_cast<uptr>(symbol.ordinal)));
  } else {
    const std::string name(symbol.name);
    if (name.find('\0') != std::string::npos) return std::nullopt;
    proc = ::GetProcAddress(h, name.c_str());
  }
  if (proc == nullptr) return std::nullopt;
  return reinterpret_cast<uptr>(proc);
}

}  // namespace

HostPolicy::HostPolicy() {
  static constexpr std::string_view kAllow[] = {
      "api-ms-win-core-*",
      "api-ms-win-eventing-*",
      "api-ms-win-security-*",
      "api-ms-win-crt-*",
      "kernel32.dll",
      "kernelbase.dll",
      "ntdll.dll",
      "ucrtbase.dll",
      "vcruntime140*",
      "msvcp140*",
      // Off-machine traffic is refused in the net module.
      "ws2_32.dll",
      "bcrypt.dll",
      "crypt32.dll",
      "ncrypt.dll",
      "winhttp.dll",
      "sspicli.dll",
      "cabinet.dll",
      "avrt.dll",
      // Window, message and shell APIs: the host's desktop window stands in
      // for the console's single core window.
      "ext-ms-win-rtcore-ntuser-*",
      "api-ms-win-shcore-*",
      "msvcp_win.dll",
      "ole32.dll",
      "advapi32.dll",
      "iphlpapi.dll",
      // The title's crash handler writes minidumps with it (loaded by name).
      "dbghelp.dll",
      // Same APIs as the console's (XAudio2 ordinal 1 is XAudio2Create on
      // both); Media Foundation reads local media files.
      "xaudio2_9.dll",
      "mfplat.dll",
      "mfreadwrite.dll",
  };
  allow.reserve(std::size(kAllow));
  for (const std::string_view pattern : kAllow) allow.emplace_back(pattern);
}

HostPolicy HostPolicy::none() { return HostPolicy(std::vector<std::string>{}); }

bool HostPolicy::allows(std::string_view dll) const {
  const std::string lower = detail::ascii_lower(dll);
  for (const std::string& pattern : allow) {
    if (detail::pattern_matches(pattern, lower)) return true;
  }
  return false;
}

std::optional<uptr> HostPolicy::resolve(std::string_view dll, const pe::ImportSymbol& symbol) const {
  if (!allows(dll)) return std::nullopt;
  return host_resolve(dll, symbol);
}

namespace host {

std::optional<uptr> function(std::string_view dll, std::string_view name) {
  const pe::ImportSymbol symbol{false, 0, name};
  return host_resolve(dll, symbol);
}

uptr required_address(std::string_view dll, std::string_view name) noexcept {
  const std::optional<uptr> address = function(dll, name);
  if (!address) fatal(0, "the host lacks {}!{}", dll, name);
  return *address;
}

}  // namespace host

}  // namespace larp::hle
