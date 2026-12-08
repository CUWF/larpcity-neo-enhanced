// The title's `Sleep` (port of larp-hle modules/waits.rs).
#include "larp/hle/modules/waits.h"

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#include <windows.h>

#include "larp/hle/gpu_hooks.h"
#include "larp/hle/runtime.h"

#if defined(_MSC_VER)
#define LARP_HLE_NOINLINE __declspec(noinline)
#define LARP_HLE_RETURN_ADDRESS() reinterpret_cast<::larp::uptr>(_ReturnAddress())
#else
#define LARP_HLE_NOINLINE [[gnu::noinline]]
#define LARP_HLE_RETURN_ADDRESS() reinterpret_cast<::larp::uptr>(__builtin_return_address(0))
#endif

namespace larp::hle::waits {

namespace {

void host_sleep(u32 ms) { ::Sleep(ms); }

// `Sleep(ms)` called from `caller`.
void sleep_from(u32 ms, uptr caller) {
  // An offset past the image's end is a caller above the title, and reads
  // as one.
  uptr place = 0;
  if (const std::optional<uptr> base = runtime::main_image(); base && caller >= *base) place = caller - *base;
  title_sleep(place, ms, &host_sleep);
}

}  // namespace

// The Rust is a naked function that reads the return address off the stack
// before any frame of ours; here the compiler hands it over. Never inlined,
// so the address is always the title's call site.
LARP_HLE_NOINLINE void Sleep(u32 ms) { sleep_from(ms, LARP_HLE_RETURN_ADDRESS()); }

HleModule module() {
  static constexpr std::string_view kDlls[] = {"kernel32.dll", "kernelbase.dll", "api-ms-win-core-synch-*"};
  return HleModule{"waits", kDlls, {LARP_HLE_EXPORT(Sleep)}};
}

}  // namespace larp::hle::waits
