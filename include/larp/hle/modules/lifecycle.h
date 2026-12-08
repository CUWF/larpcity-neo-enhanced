// The title's life cycle (port of larp-hle modules/lifecycle.rs). A console
// title is never told it is closing: quitting it or launching a new game
// first suspends it (its suspend routines run, and it has a second to save)
// and then ends the process. Closing the title's window does the same here;
// a new launch then starts `larp` again, which waits for this process to be
// gone.
#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"
#include "larp/hle/registry.h"

namespace larp::hle::lifecycle {

// A suspend routine.
using Routine = void(u8 quiesced, void* context);

u32 RegisterAppStateChangeNotification(Routine* routine, void* context, usize* registration);
void UnregisterAppStateChangeNotification(usize registration);

// The title's window: fitted to the host's screen, and our procedure put in
// front of the title's.
void* CreateWindowExW(u32 ex_style, const wchar_t* cls, const wchar_t* name, u32 style, i32 x, i32 y, i32 width,
                      i32 height, void* parent, void* menu, void* instance, const void* param);
// See CreateWindowExW.
void* CreateWindowExA(u32 ex_style, const char* cls, const char* name, u32 style, i32 x, i32 y, i32 width,
                      i32 height, void* parent, void* menu, void* instance, const void* param);

// Suspends the title as the console does when it ends it, runs `then`
// (once, if any), then ends the process. Returns at once; later calls do
// nothing. `why` must outlive the call (a literal).
void end_title(std::string_view why, std::function<void()> then);

// Starts `larp` again with `args` (after the title has suspended); the new
// process waits until this one has ended.
void relaunch(std::vector<std::wstring> args);

// In a relaunched `larp`: waits (30 s at most) for the process it replaces
// to be gone, so the two never share the title's files.
void wait_for_previous();

namespace detail {
// A rectangle as `RECT`.
struct Area {
  i32 left, top, right, bottom;
};
// `width` x `height` scaled down to fit `area`, or unchanged if it fits (or
// is `CW_USEDEFAULT`).
[[nodiscard]] std::pair<i32, i32> fit_into(const Area& area, i32 width, i32 height) noexcept;
}  // namespace detail

[[nodiscard]] HleModule module();

}  // namespace larp::hle::lifecycle
