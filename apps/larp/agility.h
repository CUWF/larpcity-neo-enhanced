// Microsoft's Agility SDK runtime for the host device (agility.cpp): the
// program's `D3D12SDKVersion` and `D3D12SDKPath` exports.
#pragma once

namespace larp::app {

// First thing in `main`, before Direct3D 12 is loaded: sets the version
// Windows reads from the program's export.
//
// - `LARP_AGILITY=0` (or `off`, `system`): Windows' own runtime (System32's
//   `D3D12Core.dll`, by the version it exports).
// - no `D3D12\D3D12Core.dll` beside the program: Windows' own, in place of a
//   loader that makes no device.
// - a `D3D12Core.dll` there of another version than 620: that version.
void choose_agility();

}  // namespace larp::app
