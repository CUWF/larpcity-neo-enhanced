// Windows' timeout detection and recovery (TDR) for the host GPU, read once
// when the host device is made (port of larp-gpu tdr.rs).
//
// With TdrLevel 0 a GPU that stops answering is never reset: a slow or hung
// world frame freezes the whole desktop, and the runtime never sees a device
// removal it could report. With 1 the timeout is a blue screen. Both are set
// by hand (often to keep slow frames from being reset), so the log names
// them; raising TdrDelay is what gives slow frames room.
#pragma once

#include <optional>
#include <string>

#include "larp/core/base.h"

namespace larp::gpu::tdr {

// The TDR values in the registry; none where one is not set and Windows uses
// its default.
struct Tdr {
  // 0 off, 1 bugcheck, 2 recover to VGA, 3 recover (the default).
  std::optional<u32> level;
  // Seconds the GPU may take before it counts as hung (default 2).
  std::optional<u32> delay;
  // Seconds a driver call may take (default 5).
  std::optional<u32> ddi_delay;

  [[nodiscard]] static Tdr read();
  // What a hung GPU would do to the PC with these values, when that is worse
  // than a device removal the runtime reports (null: nothing worse).
  [[nodiscard]] const char* warning() const noexcept;
  bool operator==(const Tdr&) const = default;
};

// Logs the values, and warns when a GPU hang would freeze the PC or stop it
// with a blue screen.
void log();

namespace detail {
// A DWORD value under SYSTEM\CurrentControlSet\Control\GraphicsDrivers; none
// when it is missing or not a DWORD.
[[nodiscard]] std::optional<u32> dword(const wchar_t* name);
[[nodiscard]] std::string shown(std::optional<u32> value);
}  // namespace detail

}  // namespace larp::gpu::tdr
