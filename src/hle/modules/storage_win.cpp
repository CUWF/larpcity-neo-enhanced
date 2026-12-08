// Persistent local storage (port of larp-hle modules/storage.rs); see the
// header.
#include "larp/hle/modules/storage.h"

#include <algorithm>
#include <filesystem>
#include <system_error>

#include "larp/hle/modules/files.h"
#include "larp/hle/modules/xasync.h"
#include "larp/hle/runtime.h"

#include <windows.h>

namespace larp::hle::storage {

namespace {

using xasync::AsyncBlock;
using xgameruntime::Object;
namespace fs = std::filesystem;

Hresult path_size(const Object*, usize* out) {
  const std::optional<std::string> path = detail::folder();
  if (!path) return xgameruntime::kNotSupported;
  return xgameruntime::put(out, path->size() + 1);
}

// A buffer too small for the path fails with `E_FAIL`, the documented Xbox
// result (a PC gets `ERROR_INSUFFICIENT_BUFFER`).
Hresult path_text(const Object*, usize size, u8* buffer, usize* used) {
  const std::optional<std::string> path = detail::folder();
  if (!path) return xgameruntime::kNotSupported;
  if (size <= path->size()) return kFail;
  return xgameruntime::put_string(*path, size, buffer, used);
}

u64 used_bytes(const Path& dir) {
  std::error_code ec;
  fs::directory_iterator it(dir, ec);
  if (ec) return 0;
  u64 total = 0;
  for (const fs::directory_iterator end; it != end;) {
    std::error_code entry_ec;
    const fs::file_status status = it->symlink_status(entry_ec);
    if (!entry_ec) {
      if (fs::is_directory(status)) {
        total += used_bytes(it->path());
      } else if (!fs::is_symlink(status)) {
        const std::uintmax_t size = it->file_size(entry_ec);
        if (!entry_ec) total += static_cast<u64>(size);
      }
    }
    std::error_code step;
    it.increment(step);
    if (step) break;
  }
  return total;
}

Hresult space_info(const Object*, SpaceInfo* out) { return xgameruntime::put(out, detail::space()); }

// Tells our prompts apart from other calls on the same block.
const char kPrompt[] = "larp.storage.prompt";

// There is nobody to ask: granted when the quota has room, else declined.
Hresult prompt_for_space(const Object*, u64 bytes, AsyncBlock* block) {
  const Hresult hr = bytes <= detail::space().total_free ? xgameruntime::kOk : xasync::kAbort;
  return xasync::finished(block, kPrompt, hr);
}

Hresult prompt_result(const Object*, AsyncBlock* block) {
  return xasync::XAsyncGetResult(block, kPrompt, 0, nullptr, nullptr);
}

const xgameruntime::Methods<8> kVtable{{
    LARP_HLE_MISSING(0),
    LARP_HLE_SLOT(xgameruntime::add_ref),
    LARP_HLE_SLOT(xgameruntime::add_ref),
    LARP_HLE_SLOT(path_size),         // 0x18
    LARP_HLE_SLOT(path_text),         // 0x20
    LARP_HLE_SLOT(space_info),        // 0x28
    LARP_HLE_SLOT(prompt_for_space),  // 0x30
    LARP_HLE_SLOT(prompt_result),     // 0x38
}};

}  // namespace

const xgameruntime::Object object{kVtable.slots, "persistent local storage"};

std::span<const xgameruntime::Interface> interfaces() noexcept {
  static const xgameruntime::Interface kInterfaces[] = {
      {kProvider, kIid, &object},
      {kProvider, kIid2026, &object},
  };
  return kInterfaces;
}

u64 disk_free(const Path& dir) {
  ULARGE_INTEGER free_bytes{};
  if (::GetDiskFreeSpaceExW(dir.c_str(), &free_bytes, nullptr, nullptr) != 0) return free_bytes.QuadPart;
  return ~u64{0};
}

namespace detail {

// On the console storage is a drive of its own, and titles rely on it:
// Minecraft keeps only what precedes the path's last `:\` and mounts that as
// a drive, so a host folder such as `C:\Users\..` would make it write to the
// root of `C:`.
std::optional<std::string> folder() {
  const Path storage = runtime::title().storage;
  if (storage.empty()) return std::nullopt;
  const std::optional<char> letter = files::mount(storage);
  if (!letter) return std::nullopt;
  std::string out;
  out += *letter;
  out += ":\\";
  return out;
}

SpaceInfo space() {
  const runtime::Title title = runtime::title();
  const u64 used = used_bytes(title.storage);
  const u64 free_bytes = title.storage_bytes > used ? title.storage_bytes - used : 0;
  SpaceInfo out{};
  // Writable now: the quota's rest, as far as the host disk allows.
  out.available_free = std::min(free_bytes, disk_free(title.storage));
  out.total_free = free_bytes;
  out.used = used;
  out.total = title.storage_bytes;
  return out;
}

}  // namespace detail

}  // namespace larp::hle::storage
