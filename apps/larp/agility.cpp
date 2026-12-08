// Microsoft's Agility SDK runtime for the host device (port of apps/larp
// agility.rs, as the released source has it).
//
// The D3D12 loader reads two data exports of the program, `D3D12SDKVersion`
// and `D3D12SDKPath`, and loads that version's `D3D12Core.dll` from the path,
// relative to the program, in place of the system's. The released Rust build
// runs on that runtime (the files in `D3D12\` beside `larp.exe`), so this
// build must too: the layer needs it for buffer views by byte offset
// (`ID3D12Device15`), and the host refuses a pipeline's cached blob made
// under another runtime, so without the exports no blob of the Rust build's
// pipeline cache is taken.
//
// `d3d12.dll` is delay-loaded (cmake/RustGpu.cmake), so `choose`, first thing
// in `main`, sets the version Windows reads at that load.
#include "agility.h"

#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include <windows.h>

#include "larp/core/base.h"

extern "C" {
// The version of the runtime in `D3D12\` (`D3D12_SDK_VERSION` of package
// 1.620.2), or what `choose` puts in its place before Direct3D 12 is loaded.
__declspec(dllexport) UINT D3D12SDKVersion = 620;
__declspec(dllexport) const char* D3D12SDKPath = ".\\D3D12\\";
}

namespace larp::app {

namespace {

std::optional<std::vector<u8>> read_file(const std::wstring& path) {
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return std::nullopt;
  std::optional<std::vector<u8>> out;
  LARGE_INTEGER size{};
  if (GetFileSizeEx(file, &size) && size.QuadPart >= 0 && size.QuadPart < (i64{1} << 30)) {
    std::vector<u8> bytes(static_cast<usize>(size.QuadPart));
    DWORD got = 0;
    if (ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) && got == bytes.size()) {
      out = std::move(bytes);
    }
  }
  CloseHandle(file);
  return out;
}

std::optional<u16> u16_at(const std::vector<u8>& b, usize at) {
  if (at > b.size() || b.size() - at < 2) return std::nullopt;
  u16 v;
  std::memcpy(&v, b.data() + at, 2);
  return v;
}
std::optional<u32> u32_at(const std::vector<u8>& b, usize at) {
  if (at > b.size() || b.size() - at < 4) return std::nullopt;
  u32 v;
  std::memcpy(&v, b.data() + at, 4);
  return v;
}

// The Agility SDK version of a `D3D12Core.dll` (its file version is
// `1.<sdk>.<patch>.0`, e.g. 1.620.2.0): from its `VS_FIXEDFILEINFO`.
std::optional<u32> agility_version(const std::vector<u8>& dll) {
  const u8 signature[4] = {0xBD, 0x04, 0xEF, 0xFE};
  for (usize at = 0; at + 4 <= dll.size(); ++at) {
    if (std::memcmp(dll.data() + at, signature, 4) != 0) continue;
    const std::optional<u32> most = u32_at(dll, at + 8);
    if (!most) return std::nullopt;
    const u32 major = *most >> 16, minor = *most & 0xffff;
    if (major == 1 && minor >= 600) return minor;
    return std::nullopt;
  }
  return std::nullopt;
}

// The `D3D12SDKVersion` a `D3D12Core.dll` exports (a PE32+ data export).
std::optional<u32> exported_sdk_version(const std::vector<u8>& dll) {
  const std::optional<u32> pe_at = u32_at(dll, 0x3c);
  if (!pe_at) return std::nullopt;
  const usize pe = *pe_at;
  if (pe > dll.size() || dll.size() - pe < 4 || std::memcmp(dll.data() + pe, "PE\0\0", 4) != 0) return std::nullopt;
  const std::optional<u16> sections = u16_at(dll, pe + 6);
  const std::optional<u16> optional_size = u16_at(dll, pe + 20);
  const usize optional = pe + 24;
  // PE32+ only: the export directory is the first data directory, at 112.
  if (!sections || !optional_size || u16_at(dll, optional) != u16{0x20b}) return std::nullopt;
  const usize table = optional + *optional_size;
  const auto offset = [&](std::optional<u32> rva) -> std::optional<usize> {
    if (!rva) return std::nullopt;
    for (usize i = 0; i < *sections; ++i) {
      const usize s = table + i * 40;
      const std::optional<u32> size = u32_at(dll, s + 8), va = u32_at(dll, s + 12), raw_size = u32_at(dll, s + 16),
                               raw = u32_at(dll, s + 20);
      if (!size || !va || !raw_size || !raw) return std::nullopt;
      // A corrupt header can hold a `va` whose end wraps: no match then.
      const u64 end = u64{*va} + (*size > *raw_size ? *size : *raw_size);
      if (end > 0xffff'ffffull) continue;
      if (*va <= *rva && *rva < end) {
        const u64 off = u64{*rva - *va} + *raw;
        if (off > 0xffff'ffffull) return std::nullopt;
        return static_cast<usize>(off);
      }
    }
    return std::nullopt;
  };
  const std::optional<usize> exports = offset(u32_at(dll, optional + 112));
  if (!exports) return std::nullopt;
  // NumberOfNames, AddressOfFunctions, AddressOfNames, AddressOfNameOrdinals.
  const std::optional<u32> count = u32_at(dll, *exports + 24);
  const std::optional<usize> functions_at = offset(u32_at(dll, *exports + 28));
  const std::optional<usize> names_at = offset(u32_at(dll, *exports + 32));
  const std::optional<usize> ordinals_at = offset(u32_at(dll, *exports + 36));
  if (!count || !functions_at || !names_at || !ordinals_at) return std::nullopt;
  for (usize i = 0; i < *count; ++i) {
    const std::optional<usize> name = offset(u32_at(dll, *names_at + 4 * i));
    if (!name || *name > dll.size() || dll.size() - *name < 16) continue;
    if (std::memcmp(dll.data() + *name, "D3D12SDKVersion\0", 16) != 0) continue;
    const std::optional<u16> ordinal = u16_at(dll, *ordinals_at + 2 * i);
    if (!ordinal) return std::nullopt;
    const std::optional<usize> value = offset(u32_at(dll, *functions_at + 4 * usize{*ordinal}));
    if (!value) return std::nullopt;
    return u32_at(dll, *value);
  }
  return std::nullopt;
}

// The version Windows' own runtime exports (System32's `D3D12Core.dll`);
// asking for it, or less, keeps that runtime. 4 (the first Agility SDK's)
// where the file is missing or unreadable.
u32 os_runtime() {
  wchar_t root[MAX_PATH];
  const DWORD n = GetEnvironmentVariableW(L"SystemRoot", root, MAX_PATH);
  const std::wstring system = (n != 0 && n < MAX_PATH) ? std::wstring(root, n) : std::wstring(L"C:\\Windows");
  if (const auto dll = read_file(system + L"\\System32\\D3D12Core.dll")) {
    // Wine's own exports the name as code, not as the version.
    if (const auto v = exported_sdk_version(*dll); v && *v >= 4 && *v < 10'000) return *v;
  }
  return 4;
}

}  // namespace

void choose_agility() {
  wchar_t value[16];
  const DWORD n = GetEnvironmentVariableW(L"LARP_AGILITY", value, 16);
  std::wstring asked = (n != 0 && n < 16) ? std::wstring(value, n) : std::wstring();
  while (!asked.empty() && (asked.front() == L' ' || asked.front() == L'\t')) asked.erase(asked.begin());
  while (!asked.empty() && (asked.back() == L' ' || asked.back() == L'\t')) asked.pop_back();
  const bool off = asked == L"0" || asked == L"off" || asked == L"system";

  std::optional<std::vector<u8>> bytes;
  std::wstring exe(32768, L'\0');
  const DWORD len = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
  if (len != 0 && len < exe.size()) {
    exe.resize(len);
    if (const usize slash = exe.find_last_of(L"\\/"); slash != std::wstring::npos) {
      bytes = read_file(exe.substr(0, slash) + L"\\D3D12\\D3D12Core.dll");
    }
  }
  u32 version = 0;
  const char* why = "";
  if (off) {
    version = os_runtime(), why = "LARP_AGILITY=0";
  } else if (!bytes) {
    version = os_runtime(), why = "no D3D12\\D3D12Core.dll beside larp.exe";
  } else if (const std::optional<u32> v = agility_version(*bytes); !v) {
    version = os_runtime(), why = "D3D12\\D3D12Core.dll is no Agility SDK runtime";
  } else if (*v == 620) {
    return;
  } else {
    // Asking for 620 of a 1.618 or 1.614 file makes Windows refuse
    // Direct3D 12 altogether (0x887E0003).
    version = *v, why = "the version of D3D12\\D3D12Core.dll";
  }
  D3D12SDKVersion = version;
  std::fprintf(stderr, "D3D12 runtime: asking Windows for SDK version %u (%s)\n", version, why);
}

}  // namespace larp::app
