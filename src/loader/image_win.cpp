// Loading a prepared image as a real Windows module and binding it (port of
// larp-loader windows.rs).
//
// Where this differs from the Rust, by need:
//  - `larp_core::ensure_outside_repo` has no C++ header among the ported
//    ones; the stand-in here refuses a directory that has a `.git` entry in
//    it or above it (Errc::Policy).
//  - `ImageInfo::has_relocations` is taken from the base-relocation
//    directory; `ImportSymbol`'s text for an ordinal is written `#<ordinal>`.
//  - The parsed info is views, not owned data: for the DLLs read here, the
//    file's bytes and the arena are kept by the image (`backing_`).
#include "larp/loader/image.h"

#include <cstring>
#include <format>
#include <system_error>
#include <unordered_set>

#include <windows.h>

#include "larp/core/log.h"
#include "larp/loader/crash.h"
#include "larp/loader/threads.h"
#include "larp/loader/tls.h"
#include "larp/loader/tls_watch.h"

namespace larp::loader {

namespace detail {

struct MainState {
  std::shared_ptr<const LoadedImage> image;
  std::vector<TitleDll> dlls;
  void (*on_start)() = nullptr;
  Result<u32> result{u32{0}};
};

}  // namespace detail

namespace {

// The file and the arena an image's info points into.
struct Backing {
  std::vector<u8> file;
  Arena arena;
};

LogArg hex(const char* name, u64 value) noexcept {
  LogArg a;
  a.tag = ArgTag::Hex;
  a.name = name;
  a.bits = value;
  return a;
}

std::string shown(const Path& path) { return crash::detail::utf8(path.native()); }

char lower(char c) noexcept { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

std::string to_ascii_lowercase(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = lower(c);
  return out;
}

bool eq_ignore_ascii_case(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (usize i = 0; i < a.size(); ++i) {
    if (lower(a[i]) != lower(b[i])) return false;
  }
  return true;
}

std::string symbol_text(const pe::ImportSymbol& symbol) {
  return symbol.by_ordinal ? std::format("#{}", symbol.ordinal) : std::string(symbol.name);
}

// Derived game data stays out of the repository.
Result<void> ensure_outside_repo(const Path& dir) noexcept {
  std::error_code ec;
  Path at = std::filesystem::weakly_canonical(dir, ec);
  if (ec) {
    ec.clear();
    at = std::filesystem::absolute(dir, ec);
    if (ec) at = dir;
  }
  for (;;) {
    ec.clear();
    if (std::filesystem::exists(at / L".git", ec)) {
      const std::string dir_text = shown(dir);
      const std::string repo_text = shown(at);
      LARP_LOG(Error, "loader", "the directory is inside a repository; derived game data must stay outside",
               log_arg("dir", dir_text), log_arg("repository", repo_text));
      return err(Errc::Policy);
    }
    Path parent = at.parent_path();
    if (parent.empty() || parent == at) break;
    at = std::move(parent);
  }
  return {};
}

Result<void> write_if_changed(const Path& path, std::span<const u8> bytes) noexcept {
  {
    const Result<MappedFile> existing = MappedFile::open_read(path);
    if (existing) {
      const std::span<const u8> have = existing->bytes();
      if (have.size() == bytes.size() && (bytes.empty() || std::memcmp(have.data(), bytes.data(), bytes.size()) == 0)) {
        return {};
      }
    }
  }
  const Result<void> written = write_file_atomic(path, bytes);
  if (!written) {
    const std::string path_text = shown(path);
    const i32 os = written.error().hr;
    LARP_LOG(Error, "loader", "writing the prepared image failed", log_arg("path", path_text), LARP_KV(os));
    return std::unexpected(written.error());
  }
  return {};
}

Result<LoadedImage> load_with(const PreparedImage& prepared, const Path& dir,
                              std::shared_ptr<const void> backing) noexcept {
  LARP_TRY(ensure_outside_repo(dir));
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec) {
    const std::string dir_text = shown(dir);
    const i32 os = ec.value();
    LARP_LOG(Error, "loader", "creating the directory failed", log_arg("dir", dir_text), LARP_KV(os));
    return err(Errc::Platform, os);
  }
  const Path path = dir / Path(prepared.file_name());
  LARP_TRY(write_if_changed(path, prepared.bytes));

  // The image has no entry point and no imports, so loading it runs no
  // title code.
  const HMODULE module = LoadLibraryExW(path.c_str(), nullptr, 0);
  if (module == nullptr) {
    const DWORD os = GetLastError();
    const std::string path_text = shown(path);
    const bool has_relocations = prepared.info.dirs[pe::kDirBaseReloc].rva != 0 &&
                                 prepared.info.dirs[pe::kDirBaseReloc].size != 0;
    const std::string_view note =
        has_relocations ? std::string_view{} : std::string_view{"image has no relocations; its preferred base may be taken"};
    LARP_LOG(Error, "loader", "LoadLibraryExW failed", log_arg("path", path_text), LARP_KV(os),
             log_arg("note", note));
    return err(Errc::Platform, static_cast<i32>(os));
  }
  LoadedImage loaded = LoadedImage::adopt(module, path, prepared.info, std::move(backing));
  // A DLL indexes its TLS properly; only an exe assumes index 0.
  if (!loaded.info().is_dll()) {
    // Just mapped, and no title code has run.
    LARP_TRY(tls::redirect(loaded.base(), loaded.info()));
  }
  {
    const std::string path_text = shown(loaded.path());
    LARP_LOG(Debug, "loader", "image mapped", hex("base", loaded.base()),
             hex("preferred", loaded.info().image_base), log_arg("path", path_text));
  }
  threads::mapped(loaded);
  return loaded;
}

struct Dirs {
  const Path& title;
  const Path& cache;
};

Result<void> map_dll(std::string_view name, Dirs dirs, const Wanted& wanted, std::unordered_set<std::string>& seen,
                     std::vector<TitleDll>& loaded) noexcept;

Result<void> map_imports(const pe::ImageInfo& info, Dirs dirs, const Wanted& wanted,
                         std::unordered_set<std::string>& seen, std::vector<TitleDll>& loaded) noexcept {
  // Regular imports first, then delay-load: the order `imports` has.
  for (const pe::ImportModule& module : info.imports) {
    LARP_TRY(map_dll(module.dll, dirs, wanted, seen, loaded));
  }
  return {};
}

Result<void> map_dll(std::string_view name_as_written, Dirs dirs, const Wanted& wanted,
                     std::unordered_set<std::string>& seen, std::vector<TitleDll>& loaded) noexcept {
  std::string name = to_ascii_lowercase(name_as_written);
  const Path path =
      dirs.title / Path(std::u8string_view(reinterpret_cast<const char8_t*>(name.data()), name.size()));
  if (!seen.insert(name).second || !wanted(name)) return {};
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) return {};

  const std::string path_text = shown(path);
  auto backing = std::make_shared<Backing>();
  {
    const Result<MappedFile> file = MappedFile::open_read(path);
    if (!file) {
      const i32 os = file.error().hr;
      LARP_LOG(Error, "loader", "reading a title DLL failed", log_arg("path", path_text), LARP_KV(os));
      return std::unexpected(file.error());
    }
    const std::span<const u8> bytes = file->bytes();
    backing->file.assign(bytes.begin(), bytes.end());
  }
  const Result<PreparedImage> prepared = prepare(backing->file, backing->arena);
  if (!prepared) {
    const std::string_view why = errc_text(prepared.error().code);
    LARP_LOG(Error, "loader", "preparing a title DLL failed", log_arg("path", path_text), log_arg("why", why));
    return std::unexpected(prepared.error());
  }
  Result<LoadedImage> image = load_with(*prepared, dirs.cache, backing);
  if (!image) {
    const std::string_view why = errc_text(image.error().code);
    LARP_LOG(Error, "loader", "loading a title DLL failed", log_arg("path", path_text), log_arg("why", why));
    return std::unexpected(image.error());
  }
  LARP_TRY(map_imports(image->info(), dirs, wanted, seen, loaded));
  loaded.emplace_back(std::move(name), std::move(*image));
  return {};
}

Error thunk_error(thunks::Error e) noexcept {
  const std::string_view why = thunks::errc_text(e.code);
  const u32 os = e.os;
  LARP_LOG(Error, "loader", "making the unimplemented-import stubs failed", log_arg("why", why), LARP_KV(os));
  return Error{Errc::Platform, static_cast<i32>(e.os)};
}

DWORD WINAPI title_main(void* param) {
  const std::unique_ptr<std::shared_ptr<detail::MainState>> held(
      static_cast<std::shared_ptr<detail::MainState>*>(param));
  detail::MainState& state = **held;
  thread::set_name("title-main");
  state.on_start();
  tls_watch::arm_this_thread();
  for (const TitleDll& dll : state.dlls) {
    const Result<void> attached = dll.second.attach();
    if (!attached) {
      const std::string& name = dll.first;
      LARP_LOG(Error, "loader", "attaching a title DLL failed", log_arg("dll", name));
      state.result = std::unexpected(attached.error());
      return 0;
    }
  }
  const LoadedImage& image = *state.image;
  image.run_tls_callbacks(kDllProcessAttach);
  threads::attached(image.base());
  using Entry = u32 (*)(void*);
  // The entry RVA came from the original image header.
  const Entry entry = reinterpret_cast<Entry>(image.base() + image.info().entry_rva);
  state.result = entry(nullptr);
  return 0;
}

}  // namespace

// ---------------------------------------------------------------- TitleThread

TitleThread::TitleThread(TitleThread&& o) noexcept : handle_(o.handle_), state_(std::move(o.state_)) {
  o.handle_ = nullptr;
}

TitleThread& TitleThread::operator=(TitleThread&& o) noexcept {
  if (this != &o) {
    if (handle_ != nullptr) CloseHandle(handle_);
    handle_ = o.handle_;
    state_ = std::move(o.state_);
    o.handle_ = nullptr;
  }
  return *this;
}

TitleThread::~TitleThread() {
  if (handle_ != nullptr) CloseHandle(handle_);
}

Result<u32> TitleThread::join() noexcept {
  if (handle_ == nullptr || !state_) return err(Errc::NotFound);
  const DWORD waited = WaitForSingleObject(handle_, INFINITE);
  if (waited != WAIT_OBJECT_0) {
    return err(Errc::Platform, static_cast<i32>(GetLastError()));
  }
  CloseHandle(handle_);
  handle_ = nullptr;
  const Result<u32> result = state_->result;
  state_.reset();
  return result;
}

// ---------------------------------------------------------------- LoadedImage

LoadedImage LoadedImage::adopt(void* module, Path path, const pe::ImageInfo& info,
                               std::shared_ptr<const void> backing) {
  LoadedImage image;
  image.module_ = module;
  image.path_ = std::move(path);
  image.info_ = info;
  image.backing_ = std::move(backing);
  return image;
}

std::optional<uptr> LoadedImage::export_address(std::string_view name) const noexcept {
  if (name.find('\0') != std::string_view::npos) return std::nullopt;
  const std::string terminated(name);
  const FARPROC found = GetProcAddress(static_cast<HMODULE>(module_), terminated.c_str());
  if (found == nullptr) return std::nullopt;
  return reinterpret_cast<uptr>(found);
}

std::optional<uptr> LoadedImage::export_symbol(const pe::ImportSymbol& symbol) const noexcept {
  if (!symbol.by_ordinal) return export_address(symbol.name);
  // MAKEINTRESOURCE-style ordinal lookup.
  const FARPROC found =
      GetProcAddress(static_cast<HMODULE>(module_), reinterpret_cast<LPCSTR>(static_cast<uptr>(symbol.ordinal)));
  if (found == nullptr) return std::nullopt;
  return reinterpret_cast<uptr>(found);
}

Result<BindReport> LoadedImage::bind_imports(const ::larp::resolve::ImportResolver& resolver,
                                             thunks::UnimplementedPolicy policy) const noexcept {
  struct Unresolved {
    u32 slot;
    std::string_view dll;
    const pe::ImportSymbol* symbol;
  };
  BindReport report;
  std::vector<std::pair<u32, uptr>> slots;
  slots.reserve(info_.import_count());
  std::vector<Unresolved> unresolved;

  // Delay-load slots are bound eagerly too, so the title's own delay-load
  // helper (which would ask the host) never runs.
  for (const pe::ImportModule& module : info_.imports) {
    for (const pe::ImportEntry& entry : module.entries) {
      const ::larp::resolve::Resolution found = resolver.resolve(module.dll, entry.symbol);
      if (found.found) {
        switch (found.provenance) {
          case ::larp::resolve::Provenance::Hle: report.hle += 1; break;
          case ::larp::resolve::Provenance::Host: report.host += 1; break;
          case ::larp::resolve::Provenance::Title: report.title += 1; break;
        }
        slots.emplace_back(entry.iat_rva, found.address);
      } else {
        unresolved.push_back(Unresolved{entry.iat_rva, module.dll, &entry.symbol});
      }
    }
  }

  if (!unresolved.empty()) {
    thunks::Res<thunks::ThunkBlock> block = thunks::ThunkBlock::create(unresolved.size());
    if (!block) return std::unexpected(thunk_error(block.error()));
    for (const Unresolved& u : unresolved) {
      // Leaked: the stub holds its address for the life of the process.
      thunks::ImportSite* site = new thunks::ImportSite{std::string(u.dll), symbol_text(*u.symbol), policy};
      const thunks::Res<uptr> stub = block->emit(*site);
      if (!stub) return std::unexpected(thunk_error(stub.error()));
      slots.emplace_back(u.slot, *stub);
      report.missing.push_back(MissingImport{site->dll, site->symbol});
    }
    const thunks::Res<> sealed = std::move(*block).seal();
    if (!sealed) return std::unexpected(thunk_error(sealed.error()));
  }

  LARP_TRY(write_slots(slots));
  return report;
}

std::optional<std::pair<u32, uptr>> LoadedImage::bound_import(std::string_view dll,
                                                              std::string_view symbol) const noexcept {
  const std::string wanted = to_ascii_lowercase(dll);
  for (const pe::ImportModule& module : info_.imports) {
    if (module.delay) continue;
    if (to_ascii_lowercase(module.dll).find(wanted) == std::string::npos) continue;
    for (const pe::ImportEntry& entry : module.entries) {
      if (entry.symbol.by_ordinal || entry.symbol.name.find(symbol) == std::string_view::npos) continue;
      // The parser only yields slots inside the image, which are readable
      // once mapped.
      const volatile u64* slot = reinterpret_cast<const volatile u64*>(base() + entry.iat_rva);
      return std::pair<u32, uptr>(entry.iat_rva, static_cast<uptr>(*slot));
    }
  }
  return std::nullopt;
}

Result<std::optional<uptr>> LoadedImage::hook_import(std::string_view dll, std::string_view symbol,
                                                     uptr hook) const noexcept {
  const std::optional<std::pair<u32, uptr>> bound = bound_import(dll, symbol);
  if (!bound) return std::optional<uptr>{};
  const std::pair<u32, uptr> slot{bound->first, hook};
  LARP_TRY(write_slots(std::span<const std::pair<u32, uptr>>(&slot, 1)));
  return std::optional<uptr>{bound->second};
}

Result<void> LoadedImage::write_slots(std::span<const std::pair<u32, uptr>> slots) const noexcept {
  for (const auto& [rva, address] : slots) {
    volatile u64* slot = reinterpret_cast<volatile u64*>(base() + rva);
    DWORD old = 0;
    if (VirtualProtect(reinterpret_cast<void*>(base() + rva), 8, PAGE_READWRITE, &old) == 0) {
      const DWORD os = GetLastError();
      LARP_LOG(Error, "loader", "VirtualProtect(IAT slot) failed", hex("rva", rva), LARP_KV(os));
      return err(Errc::Platform, static_cast<i32>(os));
    }
    // Inside the image, now writable, 8-byte aligned by the PE format.
    *slot = static_cast<u64>(address);
    DWORD ignored = 0;
    VirtualProtect(reinterpret_cast<void*>(base() + rva), 8, old, &ignored);
  }
  return {};
}

std::string SlotError::text() const {
  switch (kind) {
    case Kind::OutsideImage: return std::format("{:#x} is outside the image", rva);
    case Kind::Misaligned: return std::format("the pointer slot at {:#x} is not 8-byte aligned", rva);
    case Kind::NotData: return std::format("the pointer slot at {:#x} is not in a data section", rva);
    case Kind::NotCode: return std::format("{:#x} is not in a code section", rva);
    case Kind::Unwritable:
      return std::format("the page of the slot at {:#x} could not be made writable: os error {}", rva, os);
  }
  return {};
}

std::optional<bool> LoadedImage::in_code(u32 rva, u32 len) const noexcept {
  constexpr u32 kScnMemExecute = 0x2000'0000;
  const u64 end = u64{rva} + len;
  if (end > 0xFFFF'FFFFULL) return std::nullopt;
  for (const pe::Section& section : info_.sections) {
    const u64 section_end = u64{section.rva} + section.virtual_size;
    if (rva >= section.rva && section_end <= 0xFFFF'FFFFULL && end <= section_end)
      return (section.characteristics & kScnMemExecute) != 0;
  }
  return std::nullopt;
}

std::expected<volatile u64*, SlotError> LoadedImage::pointer_slot(u32 rva) const noexcept {
  using Kind = SlotError::Kind;
  if (u64{rva} + 8 > info_.size_of_image) return std::unexpected(SlotError{Kind::OutsideImage, rva});
  if (rva % 8 != 0) return std::unexpected(SlotError{Kind::Misaligned, rva});
  if (in_code(rva, 8) != std::optional<bool>(false)) return std::unexpected(SlotError{Kind::NotData, rva});
  return reinterpret_cast<volatile u64*>(base() + rva);
}

std::expected<uptr, SlotError> LoadedImage::code_address(u32 rva) const noexcept {
  using Kind = SlotError::Kind;
  if (rva >= info_.size_of_image) return std::unexpected(SlotError{Kind::OutsideImage, rva});
  if (in_code(rva, 1) != std::optional<bool>(true)) return std::unexpected(SlotError{Kind::NotCode, rva});
  return base() + rva;
}

std::expected<uptr, SlotError> LoadedImage::read_pointer(u32 rva) const noexcept {
  const auto slot = pointer_slot(rva);
  if (!slot) return std::unexpected(slot.error());
  return static_cast<uptr>(**slot);
}

std::expected<void, SlotError> LoadedImage::write_pointer(u32 rva, uptr pointer) const noexcept {
  const auto slot = pointer_slot(rva);
  if (!slot) return std::unexpected(slot.error());
  void* const page = reinterpret_cast<void*>(base() + rva);
  DWORD old = 0;
  if (VirtualProtect(page, 8, PAGE_READWRITE, &old) == 0)
    return std::unexpected(SlotError{SlotError::Kind::Unwritable, rva, GetLastError()});
  **slot = static_cast<u64>(pointer);
  DWORD ignored = 0;
  VirtualProtect(page, 8, old, &ignored);
  return {};
}

void LoadedImage::run_tls_callbacks(u32 reason) const noexcept { tls_callbacks(reason, nullptr); }

void LoadedImage::tls_callbacks(u32 reason, void* reserved) const noexcept {
  if (!info_.tls) return;
  using TlsCallback = void (*)(void*, u32, void*);
  for (const u64 va : info_.tls->callback_vas) {
    // The address came from the image's own TLS directory.
    const TlsCallback callback = reinterpret_cast<TlsCallback>(base() + static_cast<uptr>(va - info_.image_base));
    callback(module_, reason, reserved);
  }
}

Result<void> LoadedImage::attach() const noexcept {
  const std::optional<i32> result = notify(kDllProcessAttach, true, nullptr);
  if (result && *result == 0) {
    const std::string path_text = shown(path_);
    LARP_LOG(Error, "loader", "DllMain returned FALSE", log_arg("path", path_text));
    return err(Errc::Platform, static_cast<i32>(ERROR_DLL_INIT_FAILED));
  }
  threads::attached(base());
  return {};
}

void LoadedImage::detach() const noexcept {
  threads::detached(base());
  (void)notify(kDllProcessDetach, true, nullptr);
}

std::optional<i32> LoadedImage::notify(u32 reason, bool dll_main, void* reserved) const noexcept {
  tls_callbacks(reason, reserved);
  if (!dll_main || !info_.is_dll() || info_.entry_rva == 0) return std::nullopt;
  using DllMain = i32 (*)(void*, u32, void*);
  // The entry RVA came from the original image header.
  const DllMain main = reinterpret_cast<DllMain>(base() + info_.entry_rva);
  return main(module_, reason, reserved);
}

Result<TitleThread> LoadedImage::spawn_main(std::shared_ptr<const LoadedImage> image, std::vector<TitleDll> dlls,
                                            void (*on_start)()) noexcept {
  if (image->info_.entry_rva == 0) {
    LARP_LOG(Error, "loader", "image has no entry point");
    return err(Errc::Unsupported);
  }
  usize stack = static_cast<usize>(image->info_.stack_reserve);
  if (stack < (usize{1} << 20)) stack = usize{1} << 20;

  auto state = std::make_shared<detail::MainState>();
  state->image = std::move(image);
  state->dlls = std::move(dlls);
  state->on_start = on_start;

  auto* param = new std::shared_ptr<detail::MainState>(state);
  const HANDLE handle = CreateThread(nullptr, stack, &title_main, param, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
  if (handle == nullptr) {
    const DWORD os = GetLastError();
    delete param;
    LARP_LOG(Error, "loader", "spawning title main thread failed", LARP_KV(os));
    return err(Errc::Platform, static_cast<i32>(os));
  }
  TitleThread thread_handle;
  thread_handle.handle_ = handle;
  thread_handle.state_ = std::move(state);
  return thread_handle;
}

void LoadedImage::unload() noexcept {
  threads::unmapped(base());
  FreeLibrary(static_cast<HMODULE>(module_));
  module_ = nullptr;
}

// ---------------------------------------------------------------- free functions

Result<LoadedImage> load(const PreparedImage& prepared, const Path& dir) noexcept {
  return load_with(prepared, dir, {});
}

Result<std::vector<TitleDll>> load_title_dlls(const pe::ImageInfo& main, const Path& title_dir,
                                              const Path& cache_dir, const Wanted& wanted) noexcept {
  std::vector<TitleDll> loaded;
  std::unordered_set<std::string> seen;
  LARP_TRY(map_imports(main, Dirs{title_dir, cache_dir}, wanted, seen, loaded));
  return loaded;
}

Result<std::vector<TitleDll>> load_title_dll(std::string_view name, const Path& title_dir, const Path& cache_dir,
                                             const Wanted& wanted) noexcept {
  std::vector<TitleDll> loaded;
  std::unordered_set<std::string> seen;
  LARP_TRY(map_dll(name, Dirs{title_dir, cache_dir}, wanted, seen, loaded));
  return loaded;
}

::larp::resolve::Resolution WithTitleDlls::resolve(std::string_view dll, const pe::ImportSymbol& symbol) const {
  const ::larp::resolve::Resolution found = inner_.resolve(dll, symbol);
  if (found.found) return found;
  for (const TitleDll& candidate : dlls_) {
    if (!eq_ignore_ascii_case(candidate.first, dll)) continue;
    // The first DLL of that name answers, whether it has the export or not.
    const std::optional<uptr> address = candidate.second.export_symbol(symbol);
    if (address) return ::larp::resolve::Resolution::Found(*address, ::larp::resolve::Provenance::Title);
    break;
  }
  return ::larp::resolve::Resolution::Missing();
}

}  // namespace larp::loader
