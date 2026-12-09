// What `larp run` sets up around the title's imports beside binding them
// (port of the Rust run.rs `bvh_builder` and `dlss`, and of where it reads
// the layer's settings):
// - the runtime's parts that come from the Rust bridge and are not the GPU
//   layer's two tables: the Opus decoder of `xapu.dll` and the layer's side
//   of the settings;
// - the import hooks of the console's ray-tracing structure builder and of
//   the title's FidelityFX upscaler, answered by the GPU layer.
//
// With `LARP_RUST_GPU` each goes to the Rust layer behind its C interface
// (larp/ffi/gpu_rust.h, gpu_rust_runtime.h). Without it there is no decoder
// (a packet's result carries E_NOTIMPL), the layer's own options go nowhere,
// and no import is touched.
#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "larp/core/base.h"
#include "larp/game/hooks.h"
#include "larp/loader/image.h"

namespace larp::app::imports {

// After `install_gpu`, before the title's imports are bound: the Opus
// decoder for hle::apu and the layer's options for hle::settings.
void install_runtime();

// The title's detours the two import hooks go with (apps/larp hooks.h:
// `bvh_memory`, `upscaler_mode`, `camera_source`). A null one stands for
// "not placed".
using BvhMemory = bool (*)(std::string_view blake3_hex, uptr base);
using UpscalerMode = bool (*)(uptr base, const game::hooks::UpscalerMode& mode);
using CameraSource = bool (*)(std::string_view blake3_hex, uptr base);

// The title's calls into the console's ray-tracing structure builder
// (`XboxBvhBuilder.dll`) go to the layer's `bvh`, which answers the prebuild
// with the host's sizes and the build, rehydrate and copy calls with host
// structures alone, and the title's structure memory is the layer's buffers
// (`bvh_memory`). Only if all four imports are there and both memory
// functions are detoured; else no import is touched (a detour placed runs
// the function as it was), and nothing builds the title's structures.
// A text: a failure that stops the run.
[[nodiscard]] std::optional<std::string> bvh_builder(const loader::LoadedImage& image, std::string_view blake3_hex,
                                                     BvhMemory bvh_memory);

// Unless `LARP_UPSCALER=off` (or `0`): the title's FidelityFX upscaler is
// answered by DLSS, FSR or DittoSR (the layer's `dlss`, `fsr`): the four
// FidelityFX imports go to the layer and the title's upscaler pick is
// detoured to the FidelityFX path. Everything is checked first (the build's
// hooks, the imports, NGX, AMD's runtime and DittoSR's on the host device);
// each one missing is said, and with none the title is left as it is, but
// for `pick_only` (hooks.rs `upscaler_mode_pick_only`: the pick alone is
// detoured, so that the smaller console falls back from FidelityFX to the
// title's own upscaler), which is also placed when no upscaler is wanted. A
// text: a failure that stops the run.
[[nodiscard]] std::optional<std::string> dlss(std::string_view blake3_hex, const loader::LoadedImage& image,
                                              UpscalerMode upscaler_mode, CameraSource camera_source,
                                              UpscalerMode pick_only = nullptr);

}  // namespace larp::app::imports
