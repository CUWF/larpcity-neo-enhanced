// larp-hle, first part: registry, resolver, virtual drives, runtime
// bookkeeping, and exports called directly. No title is loaded.
#include "check.h"

#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

#include <windows.h>

#include "larp/hle/gpu_hooks.h"
#include "larp/hle/host.h"
#include "larp/hle/modules/files.h"
#include "larp/hle/modules/kernel.h"
#include "larp/hle/modules/waits.h"
#include "larp/hle/registry.h"
#include "larp/hle/resolver.h"
#include "larp/hle/runtime.h"
#include "larp/loader/resolve.h"
#include "larp/pe/image.h"

namespace {

using larp::u32;
using larp::uptr;
namespace hle = larp::hle;

uptr sleep_address() { return reinterpret_cast<uptr>(&hle::waits::Sleep); }

larp::pe::ImportSymbol by_name(std::string_view name) { return larp::pe::ImportSymbol{false, 0, name}; }

const wchar_t* const kRoot = L"C:\\larp_hle1\\root";

uptr g_sleep_at = 1;
u32 g_sleep_ms = 0;
int g_sleeps = 0;
int g_host_sleeps = 0;

void counting_sleep(u32) { ++g_host_sleeps; }

void fake_title_sleep(uptr at, u32 ms, void (*sleep)(u32 ms)) {
  g_sleep_at = at;
  g_sleep_ms = ms;
  ++g_sleeps;
  sleep(0);
  (void)&counting_sleep;
}

}  // namespace

TEST(hle1_registry_modules_in_order) {
  const auto all = hle::registry();
  // The Rust order (modules/mod.rs all()), restricted to the modules ported so far, by display name (xsystem is "device type").
  const char* const order[] = {"kernel", "xgameruntime", "gameinput", "d3d12x", "audio", "dsp", "xg", "apu", "media", "dstorage", "files", "lifecycle", "net", "placement", "waits", "xmem", "device type"};
  REQUIRE(all.size() == std::size(order));
  for (larp::usize i = 0; i < std::size(order); ++i) CHECK(all[i].name == order[i]);
  // The registry never moves: its addresses are pseudo handles.
  CHECK(hle::registry().data() == all.data());
}

TEST(hle1_registry_lookup) {
  // Case-insensitive DLL names.
  const auto sleep = hle::lookup("kernel32.dll", "Sleep");
  REQUIRE(sleep.has_value());
  CHECK(*sleep == sleep_address());
  CHECK(hle::lookup("KERNEL32.DLL", "Sleep") == sleep);
  CHECK(hle::lookup("KernelBase.dll", "Sleep") == sleep);
  // Symbol names are exact.
  CHECK(!hle::lookup("kernel32.dll", "sleep").has_value());
  // `*` patterns match a prefix, and only a prefix.
  CHECK(hle::lookup("api-ms-win-core-synch-l1-2-0.dll", "Sleep") == sleep);
  CHECK(hle::lookup("API-MS-WIN-CORE-SYNCH-L1-1-0.DLL", "Sleep") == sleep);
  CHECK(!hle::lookup("api-ms-win-core-synch.dll", "Sleep").has_value());
  CHECK(!hle::lookup("api-ms-win-core-file-l1-1-0.dll", "Sleep").has_value());
  CHECK(!hle::lookup("user32.dll", "Sleep").has_value());
  // Several modules serve kernel32; each export is found in its own.
  CHECK(hle::lookup("kernel32.dll", "GetModuleHandleW") ==
        reinterpret_cast<uptr>(&hle::kernel::GetModuleHandleW));
  CHECK(hle::lookup("kernel32.dll", "CreateFileW") == reinterpret_cast<uptr>(&hle::files::CreateFileW));
  CHECK(hle::lookup("api-ms-win-crt-stdio-l1-1-0.dll", "fopen") == reinterpret_cast<uptr>(&hle::files::fopen));
  CHECK(hle::lookup("msvcp140.dll", "?_Fiopen@std@@YAPEAU_iobuf@@PEBDHH@Z").has_value());
  CHECK(hle::lookup("msvcp140.dll", "?_Fiopen@std@@YAPEAU_iobuf@@PEB_WHH@Z").has_value());
  // Ordinal imports are looked up as `#n`; none of these modules has one.
  CHECK(!hle::lookup("kernel32.dll", "#1").has_value());
}

TEST(hle1_registry_patterns_and_ordinals) {
  static constexpr std::string_view kDlls[] = {"exact.dll", "api-ms-win-thing-*"};
  const hle::HleModule m{"made", kDlls, {hle::HleExport{"#3", 0x1234}, hle::HleExport{"Named", 0x5678}}};
  CHECK(m.serves("exact.dll"));
  CHECK(m.serves("EXACT.DLL"));
  CHECK(!m.serves("exact.dll.bak"));
  CHECK(!m.serves("exact"));
  CHECK(m.serves("api-ms-win-thing-l1-1-0.dll"));
  CHECK(m.serves("Api-Ms-Win-Thing-"));
  CHECK(!m.serves("api-ms-win-thing"));
  CHECK(!m.serves("api-ms-win-other-l1-1-0.dll"));

  CHECK(hle::detail::symbol_name(larp::pe::ImportSymbol{true, 3, {}}) == "#3");
  CHECK(hle::detail::symbol_name(larp::pe::ImportSymbol{true, 65535, {}}) == "#65535");
  // By name, the ordinal field is only a hint.
  CHECK(hle::detail::symbol_name(larp::pe::ImportSymbol{false, 9, "Named"}) == "Named");
  CHECK(m.exports[0].name == hle::detail::symbol_name(larp::pe::ImportSymbol{true, 3, {}}));
}

TEST(hle1_host_policy) {
  const hle::HostPolicy standard;
  CHECK(standard.allows("kernel32.dll"));
  CHECK(standard.allows("KERNEL32.DLL"));
  CHECK(standard.allows("api-ms-win-core-file-l1-2-0.dll"));
  CHECK(standard.allows("VCRUNTIME140_1.dll"));
  CHECK(!standard.allows("wininet.dll"));
  CHECK(!standard.allows("xgameruntime.dll"));
  const hle::HostPolicy none = hle::HostPolicy::none();
  CHECK(none.allow.empty());
  CHECK(!none.allows("kernel32.dll"));

  CHECK(hle::host::function("kernel32.dll", "GetTickCount").has_value());
  CHECK(!hle::host::function("kernel32.dll", "larp_no_such_function").has_value());
  CHECK(!hle::host::function("larp_no_such_dll.dll", "GetTickCount").has_value());
}

TEST(hle1_resolver_order) {
  using larp::resolve::Provenance;
  using larp::resolve::Resolution;
  const hle::HleResolver resolver;

  // Ours first, even though the host has the function too.
  const Resolution ours = resolver.resolve("KERNEL32.dll", by_name("Sleep"));
  CHECK(ours.found);
  CHECK(ours.provenance == Provenance::Hle);
  CHECK(ours.address == sleep_address());
  CHECK(resolver.classify("kernel32.dll", by_name("Sleep")) == Provenance::Hle);

  // Then the host, for DLLs the policy passes through.
  const Resolution theirs = resolver.resolve("kernel32.dll", by_name("GetTickCount"));
  CHECK(theirs.found);
  CHECK(theirs.provenance == Provenance::Host);
  const HMODULE kernel32 = ::GetModuleHandleA("kernel32.dll");
  REQUIRE(kernel32 != nullptr);
  CHECK(theirs.address == reinterpret_cast<uptr>(::GetProcAddress(kernel32, "GetTickCount")));
  CHECK(resolver.classify("kernel32.dll", by_name("GetTickCount")) == Provenance::Host);

  // Then Missing: unknown to the host, or a DLL outside the policy.
  CHECK(resolver.resolve("kernel32.dll", by_name("larp_no_such_function")) == Resolution::Missing());
  CHECK(resolver.resolve("user32.dll", by_name("MessageBoxW")) == Resolution::Missing());
  CHECK(!resolver.classify("user32.dll", by_name("MessageBoxW")).has_value());

  // Without pass-through, ours still resolve and the host's do not.
  const hle::HleResolver strict(hle::HostPolicy::none());
  CHECK(strict.classify("kernel32.dll", by_name("Sleep")) == Provenance::Hle);
  CHECK(!strict.classify("kernel32.dll", by_name("GetTickCount")).has_value());
}

TEST(hle1_files_pick_letter) {
  using hle::files::detail::pick_letter;
  CHECK(pick_letter(0, L"") == 'Z');
  CHECK(pick_letter(1u << 25, L"") == 'Y');             // the host has Z:
  CHECK(pick_letter((1u << 25) | (1u << 24), L"") == 'X');
  CHECK(pick_letter(0, L"Z") == 'Y');                   // another mount has Z:
  CHECK(pick_letter(1u << 25, L"YX") == 'W');
  CHECK(pick_letter(0x4, L"") == 'Z');                  // C: does not matter
  // Never below D:, whatever is free there.
  const u32 d_to_z = 0x03FF'FFF8;
  CHECK(!pick_letter(d_to_z, L"").has_value());
  CHECK(!pick_letter(0x03FF'FFFF, L"").has_value());
  CHECK(pick_letter(d_to_z & ~(1u << 3), L"") == 'D');
  CHECK(!pick_letter(d_to_z & ~(1u << 3), L"D").has_value());
}

TEST(hle1_files_mount_skips_host_drives) {
  const auto first = hle::files::mount(L"C:\\larp_hle1\\mount_a");
  REQUIRE(first.has_value());
  CHECK(*first >= 'D' && *first <= 'Z');
  CHECK(((::GetLogicalDrives() >> (*first - 'A')) & 1) == 0);
  // The same folder keeps its letter, however it is written.
  CHECK(hle::files::mount(L"C:\\larp_hle1\\mount_a") == first);
  CHECK(hle::files::mount(L"C:\\larp_hle1\\mount_a\\") == first);
  // Another folder gets another letter, again not a host drive.
  const auto second = hle::files::mount(L"C:\\larp_hle1\\mount_b");
  REQUIRE(second.has_value());
  CHECK(*second != *first);
  CHECK(((::GetLogicalDrives() >> (*second - 'A')) & 1) == 0);

  const std::wstring path = std::wstring(1, static_cast<wchar_t>(*second)) + L":\\x.bin";
  CHECK(hle::files::translate(path) == std::wstring(L"C:\\larp_hle1\\mount_b\\x.bin"));
}

TEST(hle1_files_translate_wide) {
  using hle::files::translate;
  hle::files::mount_at('q', std::wstring(kRoot) + L"\\");  // any case; trailing separator dropped
  const std::wstring root = kRoot;

  CHECK(translate(L"Q:\\dir\\file.bin") == root + L"\\dir\\file.bin");
  CHECK(translate(L"q:\\dir\\file.bin") == root + L"\\dir\\file.bin");
  // `/` is left to the host outside the verbatim form.
  CHECK(translate(L"Q:/dir/file.bin") == root + L"/dir/file.bin");
  // `X:` and `X:name` are relative to the root.
  CHECK(translate(L"Q:") == root + L"\\");
  CHECK(translate(L"Q:name.txt") == root + L"\\name.txt");
  CHECK(translate(L"Q:\\") == root + L"\\");
  // `\\?\X:\..` keeps the prefix, and `/` becomes `\`.
  CHECK(translate(L"\\\\?\\Q:\\dir/file.bin") == L"\\\\?\\" + root + L"\\dir\\file.bin");
  CHECK(translate(L"\\\\?\\q:") == L"\\\\?\\" + root + L"\\");

  // Not on a virtual drive: left to the host.
  CHECK(!translate(L"A:\\dir\\file.bin").has_value());
  CHECK(!translate(L"relative\\file.bin").has_value());
  CHECK(!translate(L"\\\\server\\share\\file.bin").has_value());
  CHECK(!translate(L"1:\\file.bin").has_value());
  CHECK(!translate(L"Q").has_value());
  CHECK(!translate(L"").has_value());
  CHECK(!translate(L"\\\\?\\A:\\file.bin").has_value());

  // Long host paths take the `\\?\` form, cleaned up here.
  const std::wstring name(240, L'x');
  CHECK(translate(L"Q:\\a\\..\\b/./" + name) == L"\\\\?\\" + root + L"\\b\\" + name);
  CHECK(translate(L"Q:\\..\\..\\" + name) == L"\\\\?\\" + root + L"\\" + name);

  // A fixed letter is replaced by a later mount of it.
  hle::files::mount_at('Q', L"C:\\larp_hle1\\other");
  CHECK(translate(L"Q:\\f") == std::wstring(L"C:\\larp_hle1\\other\\f"));
  hle::files::mount_at('Q', kRoot);
  CHECK(translate(L"Q:\\f") == root + L"\\f");
  // Not a letter: ignored.
  hle::files::mount_at('1', L"C:\\larp_hle1\\digit");
  CHECK(!translate(L"1:\\f").has_value());
}

TEST(hle1_files_translate_narrow) {
  using hle::files::detail::narrow_host_path;
  hle::files::mount_at('Q', kRoot);
  const std::wstring root = kRoot;

  CHECK(narrow_host_path("Q:\\dir\\file.bin") == root + L"\\dir\\file.bin");
  CHECK(narrow_host_path("q:/dir/file.bin") == root + L"/dir/file.bin");
  CHECK(narrow_host_path("Q:") == root + L"\\");
  CHECK(narrow_host_path("Q:name.txt") == root + L"\\name.txt");
  CHECK(narrow_host_path("\\\\?\\Q:\\dir/file.bin") == L"\\\\?\\" + root + L"\\dir\\file.bin");

  CHECK(!narrow_host_path(nullptr).has_value());
  CHECK(!narrow_host_path("").has_value());
  CHECK(!narrow_host_path("A:\\file.bin").has_value());
  CHECK(!narrow_host_path("relative\\file.bin").has_value());
  CHECK(!narrow_host_path("\\\\server\\share\\file.bin").has_value());
  CHECK(!narrow_host_path("1:\\file.bin").has_value());
}

TEST(hle1_runtime_image_paths) {
  namespace runtime = hle::runtime;
  const uptr exe = 0x7000'0000;
  const uptr dll = 0x7100'0000;

  CHECK(!runtime::image_path(exe).has_value());
  runtime::set_image_path(exe, L"C:\\larp_hle1\\Title\\Game.exe");
  runtime::set_image_path(dll, L"C:\\larp_hle1\\Title\\Engine.dll");

  CHECK(runtime::image_path(exe) == larp::Path(L"C:\\larp_hle1\\Title\\Game.exe"));
  CHECK(runtime::image_named("Game.exe") == exe);
  CHECK(runtime::image_named("game.EXE") == exe);
  CHECK(runtime::image_named("ENGINE.DLL") == dll);
  CHECK(!runtime::image_named("Game").has_value());
  CHECK(!runtime::image_named("Other.dll").has_value());

  // A relative path is recorded absolute.
  runtime::set_image_path(dll, L"larp_hle1_relative.dll");
  const auto recorded = runtime::image_path(dll);
  REQUIRE(recorded.has_value());
  CHECK(recorded->is_absolute());
  CHECK(runtime::image_named("larp_hle1_relative.dll") == dll);
  // The base's earlier file is replaced, not kept beside.
  CHECK(!runtime::image_named("Engine.dll").has_value());

  runtime::forget_image(dll);
  CHECK(!runtime::image_path(dll).has_value());
  CHECK(!runtime::image_named("larp_hle1_relative.dll").has_value());
  CHECK(runtime::image_named("Game.exe") == exe);
  runtime::forget_image(exe);
  CHECK(!runtime::image_named("Game.exe").has_value());
  runtime::forget_image(exe);  // again: nothing to do
}

TEST(hle1_runtime_main_image_and_title) {
  namespace runtime = hle::runtime;
  CHECK(!runtime::main_image().has_value());
  runtime::set_main_image(0x1400'0000);
  CHECK(runtime::main_image() == uptr{0x1400'0000});
  runtime::set_main_image(0);
  CHECK(!runtime::main_image().has_value());

  // No loader set: no file is a title DLL.
  const runtime::TitleDllResult none = runtime::load_title_dll("anything.dll");
  CHECK(none.has_value() && !none->has_value());

  const runtime::Title t = runtime::Title::from_manifest(
      "<?xml version=\"1.0\"?>\n<!-- a <comment> -->\n<Game configVersion=\"1\">\n"
      "  <TitleId> 6A3B01FF </TitleId>\n  <StoreId>9ABC&amp;D</StoreId>\n  <Empty/>\n"
      "  <PersistentLocalStorage><SizeMB>64</SizeMB></PersistentLocalStorage>\n</Game>\n");
  CHECK(t.id == 0x6A3B01FF);
  CHECK(t.store_id == "9ABC&D");
  CHECK(t.storage_bytes == (larp::u64{64} << 20));
  CHECK(t.storage.empty());
  CHECK(runtime::Title::from_manifest("<Game><TitleId>0x12</TitleId></Game>").id == 0);
  CHECK(runtime::Title::from_manifest("not xml") == runtime::Title{});

  runtime::Title placed;
  placed.storage = L"C:\\larp_hle1\\data\\storage";
  CHECK(placed.saves() == larp::Path(L"C:\\larp_hle1\\data\\saves"));
  CHECK(placed.settings_file() == larp::Path(L"C:\\larp_hle1\\data\\settings.ini"));
}

TEST(hle1_waits_sleep_direct) {
  // Without a title there is no place: the sleep is passed on with place 0.
  const hle::GpuHooks before = hle::gpu_hooks();
  hle::GpuHooks hooks = before;
  hooks.title_sleep = &fake_title_sleep;
  hle::set_gpu_hooks(hooks);
  g_sleep_at = 1;
  g_sleeps = 0;
  hle::waits::Sleep(3);
  hle::set_gpu_hooks(before);
  CHECK(g_sleeps == 1);
  CHECK(g_sleep_at == 0);
  CHECK(g_sleep_ms == 3);
  CHECK(g_host_sleeps == 0);

  // With whatever hooks the process has, the call still returns.
  hle::waits::Sleep(1);
}

TEST(hle1_kernel_exports_direct) {
  namespace kernel = hle::kernel;
  namespace runtime = hle::runtime;

  // No title: `NULL` names no image.
  CHECK(kernel::GetModuleHandleW(nullptr) == nullptr);
  CHECK(kernel::GetModuleHandleA(nullptr) == nullptr);

  // A DLL the host policy passes through is the host's real module.
  void* const kernel32 = kernel::GetModuleHandleA("kernel32");
  CHECK(kernel32 != nullptr);
  CHECK(kernel32 == static_cast<void*>(::GetModuleHandleA("kernel32.dll")));
  // A host DLL goes to the host as written: a path where it is not loaded finds nothing (as in Rust).
  CHECK(kernel::GetModuleHandleW(L"C:\\somewhere\\KERNEL32.DLL") ==
        static_cast<void*>(::GetModuleHandleW(L"C:\\somewhere\\KERNEL32.DLL")));
  CHECK(kernel::GetModuleHandleW(L"KERNEL32.DLL") == kernel32);
  // Looking a function up by name does not get past our overrides.
  CHECK(kernel::GetProcAddress(kernel32, "Sleep") == reinterpret_cast<void*>(sleep_address()));
  CHECK(kernel::GetProcAddress(kernel32, "GetTickCount") ==
        reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(kernel32), "GetTickCount")));
  CHECK(kernel::FreeLibrary(kernel32) != 0);

  // A host DLL outside the policy is refused.
  ::SetLastError(0);
  CHECK(kernel::LoadLibraryA("wininet.dll") == nullptr);
  CHECK(::GetLastError() == 126);
  ::SetLastError(0);
  CHECK(kernel::LoadLibraryExW(L"urlmon", nullptr, 0) == nullptr);
  CHECK(::GetLastError() == 126);

  // A title image is found by its file's name and answers with its own path.
  const uptr base = 0x7200'0000;
  void* const image = reinterpret_cast<void*>(base);
  runtime::set_image_path(base, L"C:\\larp_hle1\\Title\\Game.exe");
  CHECK(kernel::GetModuleHandleA("game.exe") == image);
  CHECK(kernel::GetModuleHandleW(L"X:\\elsewhere/GAME.EXE") == image);
  CHECK(kernel::FreeLibrary(image) == 1);

  const char* const expected = "C:\\larp_hle1\\Title\\Game.exe";
  const u32 length = static_cast<u32>(std::strlen(expected));
  char narrow[260] = {};
  ::SetLastError(0);
  CHECK(kernel::GetModuleFileNameA(image, narrow, sizeof narrow) == length);
  CHECK(std::strcmp(narrow, expected) == 0);
  CHECK(::GetLastError() == 0);
  wchar_t wide[260] = {};
  CHECK(kernel::GetModuleFileNameW(image, wide, 260) == length);
  CHECK(std::wstring_view(wide) == L"C:\\larp_hle1\\Title\\Game.exe");

  // Too small a buffer: truncated with a NUL, the size returned, error 122.
  char small[4] = {'#', '#', '#', '#'};
  ::SetLastError(0);
  CHECK(kernel::GetModuleFileNameA(image, small, sizeof small) == 4);
  CHECK(std::strcmp(small, "C:\\") == 0);
  CHECK(::GetLastError() == 122);
  ::SetLastError(0);
  CHECK(kernel::GetModuleFileNameA(image, small, 0) == 0);
  CHECK(::GetLastError() == 122);

  runtime::forget_image(base);
  CHECK(kernel::GetModuleHandleA("game.exe") == nullptr);  // now a name outside the policy

  // The arguments are the host C runtime's until the title's are set.
  CHECK(kernel::__p___argc() != nullptr);
  CHECK(kernel::__p___argv() != nullptr);
  kernel::_register_thread_local_exe_atexit_callback(0);
}
