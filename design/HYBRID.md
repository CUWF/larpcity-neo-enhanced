# Hybrid build: the Rust GPU layer under the C++ runtime

The C++ `larp.exe` runs titles before the C++ GPU port is finished: the Rust
`larp-gpu` (the released source by default, or the pinned reference in
`ref/src`; see "Which Rust source the bridge builds against") is linked into it
as a static library behind a C ABI, and answers everything the C++ side has
not taken over yet. Parts move from Rust to C++ one at a time (strangler
fig); the hybrid is the default `larp.exe` until the last one has moved.

## What is Rust, what is C++

| Part | Runs as | Where |
|---|---|---|
| CLI, config, log, loader, PE, formats, game tables | C++ | `apps/larp`, `larp_core`, `larp_loader`, `larp_pe`, `larp_formats`, `larp_game` |
| Console system API (kernel, files, xmem, input, audio, storage, ...) | C++ | `larp_hle` |
| `d3d12_xs.dll` imports | C++ functions that pass on to the installed layer | `hle/modules/d3d12x.h` (`GpuEntry`) |
| What the runtime tells and asks the GPU layer | C++ table of function pointers | `hle/gpu_hooks.h` (`GpuHooks`) |
| The device and every object it creates (queues, lists, resources, heaps, descriptors, pipelines, shader translation, presentation, upscalers, overlay) | **Rust** | `ref/src/crates/larp-gpu` (+ `larp-shader`, `larp-formats`, `larp-pipeline`, `larp-tracy`) |
| C++ `larp_gpu`, `larp_shader` ports | C++, checked against the Rust by refdiff and unit tests; **not on the title's path** in the hybrid until a slot is flipped | `src/gpu`, `src/shader` |

The cut is clean because `larp-gpu` does not depend on `larp-hle`: the Rust
runtime reached it through about a hundred plain functions, and the title
reaches it through object tables (the device's 160 slots and the tables of
the objects it hands out), which are Win64 function pointers either way.

## The pieces

- `ffi/larp-gpu-ffi` — Rust crate, `crate-type = ["staticlib"]`, path
  dependency on `ref/src/crates/larp-gpu`. Its own workspace root with a
  copy of the reference's `Cargo.lock` and release profile (thin LTO, line
  tables). Exports `larp_rs_*` functions: thin calls with C types. Where the
  Rust takes a closure, an `Option`, a `String` or a guard, the wrapper takes
  a callback, a flag plus a value, the caller's buffer, or keeps the guard
  per thread. Nothing in `ref/src` is edited; where the layer's item is
  private the wrapper goes through a public one.
- `include/larp/ffi/gpu_rust.h` — the C declarations, kept in step by hand.
- `include/larp/ffi/rust_gpu.h`, `src/ffi/rust_gpu_win.cpp` — the adapter
  (library `larp_rust_gpu`). `ffi::rust_gpu::install()` sends the layer's log
  to the C++ log, tells it the console model, and sets both tables
  (`hle::d3d12x::set_gpu_entry`, `hle::set_gpu_hooks`). What the C++ runtime
  keeps on its own side (the window-input handler, the every-report and
  present callbacks, xmem's mapped-pages answer) is registered with the Rust
  as functions that ask the runtime at each call.
- `src/ffi/rust_gpu_app.cpp` — `larp::app::install_gpu()` for a `larp` built
  with the option; `apps/larp/gpu.cpp` defines the pure C++ one otherwise.
- `include/larp/ffi/gpu_rust_runtime.h`, `ffi/larp-gpu-ffi/src/{opus,upscale}.rs` —
  what the C++ runtime takes from the library that is not the GPU layer's own
  interface: Opus decoding for `xapu.dll` (the `opus-pure` crate, as the Rust
  runtime; `hle::apu::set_decoder`) and the frame generators' lines for the
  upscaler import hook. `apps/larp/imports.cpp` installs them and the layer's
  side of the settings (`hle::settings::set_layer`), and hooks the upscaler's
  and the ray-tracing builder's imports. `tools/apu_smoke.cpp` checks the
  decoding against the Rust's output (`--target apu_smoke`).
- `cmake/RustGpu.cmake` — option `LARP_RUST_GPU` (default ON, affects only
  `larp.exe` and `rust_gpu_smoke`). Runs `cargo build --release --offline
  -j 4` with `RUSTUP_TOOLCHAIN=1.98.1` and imports the `.lib`. `larp_unit`,
  `refdiff` and the other tools never link it.
- `tools/rust_gpu_smoke.cpp` — the bridge with no title: installs the layer,
  makes the console device through `D3D12XboxCreateDevice`, calls the Rust
  device's table, calls the hooks, and checks that both sides' lines are in
  one log file. `cmake --build --preset <p> --target rust_gpu_smoke`.

### Build details

- Target folders beside the build trees, shared by the presets:
  `<build root>\ffi-target` (release C runtime: `msvc-release`) and
  `ffi-target-mdd` (debug C runtime: `msvc-debug`). Two, because the Rust
  crate compiles C++ (D3D12 Memory Allocator through `cc`), and MSVC does
  not link `/MD` and `/MDd` objects together; the Debug flavour passes
  `CXXFLAGS=-MDd` to `cc` and links with `/NODEFAULTLIB:msvcrt`. The Rust
  code is optimized in both.
- First build of a flavour: about 1.5 minutes at `-j 4`; afterwards cargo
  runs only when a file under `ffi/larp-gpu-ffi` changed.
- System libraries (from `rustc --print native-static-libs`): user32,
  shcore, wintrust, kernel32, ntdll, userenv, ws2_32, dbghelp (+ bcrypt,
  advapi32). D3D12 and DXGI are bound by name by the `windows` crates.
- A named build, `-DLARP_BUILD=<name>` (a release, as `neo-t1`), is also given to cargo as `LARP_BUILD`: the
  layer's window caption and its `larp build` line then say that name instead of `dev`, and over the released
  source the program writes no second `larp build` line of its own. `-DLARP_BUILD_TITLE=<text>` is the release's
  name in the window title (`apps/larp/edition.h`: `LarpCity Neo`, the edition's name everywhere a user looks;
  the adapter sets the text of the layer's own window at its first message, before the layer reads it for its
  caption).
- `-DLARP_RUST_GPU=OFF` gives the pure C++ `larp.exe` (the C++ layer as far
  as it is ported; unported methods fail with E_NOTIMPL).
- A diagnostics build of the Rust (`--features diagnostics`) is not wired
  into CMake yet; the pass recorder and `texevents::mips` exports need it.

### Log

The Rust layer logs with `tracing`. `larp_rs_log_init` installs a small
subscriber of our own (no `tracing-subscriber`): each event becomes one line,
`message key=value ...`, handed with its level and target to the C++
`larp::log_text`, which writes it in the C++ line form to the same file
(`play.log`), under the same level cap. A panic's message is sent as an error
first. Rust lines are written by the calling thread, C++ records by the
writer thread, so neighbours can be a few lines out of order; the times
tell.

## Which Rust source the bridge builds against

`cmake -DLARP_RUST_SRC=release|pinned` (`cmake/RustGpu.cmake`; default `release`).

| | `release` (default) | `pinned` |
|---|---|---|
| Source | the released Rust source, commit 06c7b857, checked out at `LARP_RUST_RELEASE_DIR` (default the tree's `third_party/larp` when it is there, else `<build root>/rel-src`; never edited) | `ref/src`, the snapshot the C++ ports were checked against |
| Manifest | written at configure time to `<build root>/ffi-manifest-rel/Cargo.toml`: the crate's own `Cargo.toml` with larp-gpu's path and the library's source path replaced, the release's `Cargo.lock` beside it | `ffi/larp-gpu-ffi/Cargo.toml` |
| Target folders | `<build root>/ffi-target-rel`, `ffi-target-rel-mdd` | `<build root>/ffi-target`, `ffi-target-mdd` |
| Crate feature | `release-src` | none |

The crate's sources are the same files for both; where the layer's interface
differs the wrapper is under `#[cfg(feature = "release-src")]`. Without the
release checkout the configure step warns and uses the pinned source. By hand:
`RUSTUP_TOOLCHAIN=1.98.1 CARGO_TARGET_DIR=<build root>/ffi-target-rel cargo build --release --offline -j 4 --manifest-path <build root>/ffi-manifest-rel/Cargo.toml --features release-src`.
Every crate the release needs is in the local registry (it adds `larp-core`
with `tracing-subscriber` and `thiserror` to larp-gpu's dependencies).

Why: with the pinned source the hybrid's shader cache matched no Rust cache
(the cache key hashes the translator's sources), so a user of the released
build would compile everything again. With the release source and the
Agility SDK exports below, a copy of the released build's cache is taken
whole: 19,391 shader cache hits, 0 misses, 5,938 pipelines loaded from their
blobs, 0 made without.

### What differs between the two sources, and what was adapted

Of the 193 layer functions the wrappers call, 5 no longer compiled and 24
compile unchanged with a changed body. The `#[repr(C)]` mirrors, `GpuHooks`
and the `d3d12_xs.dll` entry points (`d3d12x::exports`, `device::create`,
`root::*`) are unchanged in signature.

| Item | Pinned | Release | Adaptation |
|---|---|---|---|
| Window messages of the layer's own window | `on_window_input(fn -> Option<isize>)`, first call wins; the procedure returns the handler's result | `on_presenter_message(Option<fn -> bool>) -> Option<fn>`, replaceable; the procedure returns 0 for a handled message. Before it, the procedure now swallows `SC_KEYMENU` and Alt+Enter | `larp_rs_on_window_input` registers a `bool` handler that drops the C++ handler's result. Its only result is 1, for `WM_SETCURSOR`, which stops a parent window's handling; the layer's window has no parent |
| `fsr::prepare`, `ffx::prepare` | no argument | `(ffx::Library)`: `Amd` or `Ditto` (a second FidelityFX runtime, upscaler number 3) | `larp_rs_upscaler_prepare`: 1 and 2 pass `Amd`; 3 is new and passes `Ditto`. The C++ start does not call 3 yet, so that upscaler reports "not readied" |
| `mips::Loaded` | 4 fields | + `row_prefix_len` (the start of the placed bytes kept for the title's row reader, read back with `mips::placed_row_prefix`) | the wrapper passes 0: nothing kept, rows rebuilt as with the pinned source. To use it: a field in `larp_rs_mip_loaded_t`, `placed_row_prefix` exported, `apps/larp/mips.cpp` following mips.rs (`row_dimensions`, `rows_memory`) |
| `nvprofile` (the driver's shader heap setting) | a module of larp-gpu, applied at the host device's start; `nvprofile::command` | moved to the program (`apps/larp/src/nvprofile.rs`: `own_name`, `query_heap_mb`, `install`, `remove`, `status`; `advisor.rs`); the layer no longer touches the driver's profile | `larp_rs_nvprofile_command` returns 3 (nothing to do here). Not ported to C++: the hybrid neither reads nor sets the shader heap size |
| Output size | the swap chain has the size of the largest presented plane | `set_present_size(w, h)` from the settings' output size, else the largest plane, capped by `set_default_present_cap` | new export `larp_rs_set_present_size`; the adapter (`src/ffi/rust_gpu_win.cpp`, `create_device`) gives it `hle::settings::output_size()`. Without it the picture is 3840x2160 (the UI plane) scaled down where the Rust build shows 2560x1440 |
| Agility SDK runtime | not in the C++ program (neither source: it is `apps/larp/src/agility.rs`) | the same, plus `agility::choose` | new `apps/larp/agility.cpp`: the program exports `D3D12SDKVersion` (620) and `D3D12SDKPath` (`.\D3D12\`), `d3d12.dll` is delay-loaded and `choose_agility` runs first in `main` (`LARP_AGILITY=0`, a missing folder or another version handled as in the Rust). Without it the layer ran on Windows' own runtime: no `ID3D12Device15`, and the host refused 5,334 of 5,938 cached pipeline blobs |

Exports added for the release that the C++ start does not call yet (each does
nothing with the pinned source):

- `larp_rs_set_default_present_cap` (`run.rs`: 1920x1080 for the smaller
  console when no size is named).
- `larp_rs_configure_graphics_pipeline_residency` (`run.rs`: the settings'
  `keep_graphics_pipelines` or `LARP_KEEP_GRAPHICS_PIPELINES`, before the
  shader cache is named). Not called, the layer takes it as off, the default.
- `larp_rs_render_phases_hooked` (`hooks.rs`, after the detour of the render
  phases' build is placed). Only read with `LARP_KEEP_WORLD_LOAD=1`.

What the release's front end tells the layer that has no export yet (none is
needed to reach the world):

- `pipeline_cache_dir` / `LARP_PIPELINE_CACHE_DIR` (`run.rs` `pipelines_dir`:
  the folder given to `use_pipeline_cache`; the C++ gives `<cache>/pipelines`).
- `on_alt_enter` (the settings keep the window mode), `set_borderless`,
  `hdr::display_info`, `hud_layout::*`, `planes::ask_exposure`, `nvapi::ask`,
  `overlay::perf::{key, size, set_size}`, `overlay::panels::set`,
  `overlay::show_painted`, `mfg`, `slfg` (the settings menu's rows and the
  frame generators of the release).
- `larp_core::NATIVE_OUTPUT` (a native ultrawide output chosen by the start)
  and `larp_core::i18n::initialize` (the layer's status texts are English
  without it).
- `Counting<A>` (the program's allocator counted for the F9 panel's memory
  row).

Behaviour that changed inside functions the wrappers call unchanged:
`dlss::*` and `dlssfg::*` (DLSS frame generation through NGX, not
Streamline, which is gone: no `streamline\` folder is looked for; a third
upscaler), `shader_replace::open` (logs the folder taken; variant folders),
`regions::reserved` and `slotfree::defer` (new tables, same meaning),
`pager::alloc_map`, `pieces::make`, `mips::hand_out_loaded`,
`overlay::perf::toggle` (the panel now has sizes), `reflex::*`,
`alt_enter` (also the layer's own borderless messages), the status texts
(through `larp_core::i18n`).

### Ported C++ modules whose Rust file differs between the two sources

For a later re-check; nothing was re-ported. Changed lines (both sides, tests
inside the file included) between `ref/src` and the release, for every Rust
file a C++ module was ported from:

| Crate | Rust files (changed lines) |
|---|---|
| `larp-shader` | `emit/lower.rs` 2304, `emit/bitcode/opt.rs` 943, `emit/bitcode.rs` 398, `structure.rs` 387, `ir.rs` 309, `gfx10/mod.rs` 243, `emit/container.rs` 221, `emit/shader.rs` 180, `emit/mod.rs` 128, `emit/by_hash/code.rs` 59, `emit/by_hash.rs` 53, `gfx10/fields.rs` 16, `emit/sites.rs` 2, `lib.rs` 2, `resource.rs` 2 |
| `larp-gpu` | `host.rs` 7379, `pipeline/make.rs` 2437, `descriptor/host.rs` 1821, `pipeline/created.rs` 1582, `draw.rs` 1106, `resource.rs` 1068, `queue.rs` 961, `shadow.rs` 672, `list.rs` 599, `pipeline/host.rs` 421, `pipeline/blobs.rs` 417, `fence.rs` 311, `descriptor.rs` 243, `object.rs` 206, `mips.rs` 151, `pipeline.rs` 105, `barriers.rs` 69, `query.rs` 55, `shader_cache.rs` 46, `frame.rs` 24, `descriptor/stage.rs` 22, `dxgi.rs` 22, `queues.rs` 20, `texevents.rs` 8, `heaps.rs` 5 |
| `larp-pipeline` | `cache.rs` 271 |
| `larp-formats` | `xma.rs` 1711, `texture.rs` 1574, `bcpack.rs` 124 |
| `larp-hle` | `modules/audio.rs` 2092, `modules/xasync.rs` 1485, `settings/menu.rs` 1312, `modules/apu.rs` 1086, `modules/dstorage/store.rs` 864, `modules/xmem.rs` 842, `modules/dstorage.rs` 834, `settings.rs` 797, `modules/gameinput.rs` 760, `modules/dsp.rs` 432, `modules/files.rs` 404, `modules/gameinput/stats.rs` 379, `modules/lifecycle.rs` 357, `modules/waits.rs` 334, `modules/xgamesave.rs` 204, `modules/placement.rs` 169, `settings/file.rs` 112, `modules/gameinput/script.rs` 84, `modules/media.rs` 74, `lib.rs` 59, `modules/gameinput/sdl.rs` 52, `modules/xstore.rs` 42, `modules/d3d12x.rs` 26, `modules/display.rs` 18, `runtime.rs` 10, `modules/kernel.rs` 4 |
| `larp-loader` | `crash.rs` 472, `detour.rs` 162, `callhook.rs` 130, `stacks.rs` 125, `relocate.rs` 103, `windows.rs` 88, `replay.rs` 70, `tls.rs` 58, `hooks.rs` 24, `lib.rs` 9, `after.rs` 7 |
| `larp-pe` | `image.rs` 177 |
| `larp-game` | `hooks.rs` 355, `settings.rs` 270, `lib.rs` 14 |
| `larp-core` | `config.rs` 182, `policy.rs` 56 |
| `apps/larp` | `hooks.rs` 777, `run.rs` 695, `main.rs` 277, `heap_events.rs` 173, `mips.rs` 83, `copyback.rs` 7 |

Removed in the release, with C++ ports of the pinned file:
`larp-hle` `modules/gameinput/mnk.rs`, `modules/gameinput/menumouse.rs` and
`mouselook.rs` (the release has `modules/gameinput/mouse.rs`, `mapmouse.rs`,
`mousehook.rs`, `inputnames.rs` instead). Removed from larp-gpu:
`nvprofile.rs`, `streamline.rs`, `pix.rs` (now `pix/`).

Unchanged, so their checks stand: every file of `larp-tracy`; in
`larp-shader` `dxbc.rs`, `dxil.rs`, `native.rs`, `spill.rs`, `gfx10/sp3.rs`,
`emit/wave.rs`, `emit/counted.rs`, `emit/threading.rs`,
`emit/bitcode/pairs.rs`, `emit/sampler.rs`; in larp-gpu `primitive.rs`,
`sampler.rs`, `root.rs`, `device.rs`, `signature.rs`, `console.rs`.

One consequence for the shader port: the C++ `larp_shader` was made identical
to the pinned translator, which is not the one whose cache users have. Before
it replaces the Rust translator on the title's path it has to be brought to
the release's (the files of the `larp-shader` row above), or its output and
cache key match no released cache again.

## Moving a module from Rust to C++

1. **Port** it in `src/gpu` (or `src/shader`), following
   `design/GPU-PORT-ORDER.md`.
2. **Refdiff** it against the Rust (`tools/refdiff.cpp`, a CTest pin) or,
   for host-bound code, unit-test it against the real host API.
3. **Flip its slots.** After `ffi::rust_gpu::install()`, take the table,
   replace the entries the port answers, and set it again:

   ```cpp
   ffi::rust_gpu::install();
   auto entry = hle::d3d12x::gpu_entry();
   entry.serialize_root_signature = &cxx_serialize;   // gpu/root.h
   hle::d3d12x::set_gpu_entry(entry);
   ```

   Same for `hle::gpu_hooks()` / `hle::set_gpu_hooks`. Keep the list of
   flipped slots in `src/ffi/rust_gpu_app.cpp`, so the state of the hybrid is
   one file.
4. **Run the title** on the hybrid and compare with the run before the flip.
5. When nothing calls a `larp_rs_*` function any more, delete it from the
   crate and the header.

What can flip today without touching the Rust: the runtime-facing entries
(`GpuEntry`, `GpuHooks`) whose state the port owns whole. What cannot flip
slot by slot: **methods of objects the Rust creates.** The title calls those
through the Rust objects' own tables, and a C++ method would need the Rust
object's private state. Objects move as whole families instead:

- A family whose objects are self-contained (root signature blobs, fences
  without host waits, query heaps, command signatures) can move when the
  Rust device hands out the C++ object for that creation slot. That needs one
  new seam: a `larp_rs_device_slot_set(slot, function)` export that patches
  the Rust device's table. The table is a private `static` in `device.rs`,
  so this is the first place the "do not edit `ref/src`" rule has to give
  (a small patch kept in `ffi/`, applied to a copy), or the device itself
  moves first.
- The other direction is the cheaper one for the big families: **the C++
  device in front, Rust behind.** `gpu/device.h` already has the 160-slot
  table with ported slots filled; its unported slots can forward to the Rust
  device's slots (`larp_rs_device_create` gives the Rust device, whose table
  is readable). That only holds while both sides agree on the objects passed
  between families (a C++ fence given to a Rust queue will not work), so
  flip a family together with everything that takes its objects.
- The host device is the Rust's (`larp_rs_host_device` gives the
  `ID3D12Device`); a C++ family that needs host objects takes it from there
  until `host.rs` itself has moved, which is last.

## Not covered yet

Rust items the Rust front end calls that have no `larp_rs_*` export, because
their arguments are Rust structures that need a C layout first. All are the
app's title hooks (`apps/larp/src/hooks.rs`, `mips.rs`, `pieces.rs`,
`heap_events.rs`, `copyback.rs`), none is needed to reach the device:

- `pager::install` (`Title`), `streamed::{placed, filled, released}`
  (`Windows`, `Release`), `wcheap::{created, created_borrowed,
  buffer_releasing, locked, unlocking, watch_rings, watched_ring_locked}`
  (`Resource`, `Lock`, `RingWatch`).
- `texevents::{video_written, video_skipped}`, `texevents::mips::hooked`
  (`Globals`), `mips::{hand_out, hand_out_loaded, read_into, set_levels,
  ...}` (`Range`, `Loaded`, `Content`).
- `dlssfg::{prepare, set_camera_source}` (`Camera`), `heapfeed::{written,
  cards_own, regions}`, `copyback::buffers::*`, `copyback::check::*`,
  `cardzones::title_records`, `tableslots` (diagnostics), `regions::pool_pages`.
- `shader_replace::{apply, without_translation, untranslated, counts}` and
  the offline translator (`larp translate`): they take `larp-shader` types.
- The settings menu (`larp-hle` `settings/menu.rs`) draws with the Rust
  `overlay` panel types; only the asks and status lines are exported.
- The timed wrappers `mapping_call` / `mapping_call_of` (diagnostics
  timings around xmem's map calls): the C++ xmem calls the host directly.

Add each when the C++ hook that needs it is written: a `#[repr(C)]` mirror
in the crate, the declaration in `gpu_rust.h`.

Added since for apps/larp hooks.cpp, pieces.cpp and copyback.cpp (declared in
`include/larp/ffi/gpu_rust_hooks.h`): `pager::install`, `streamed::*`, `wcheap`'s
`Resource` and `Lock` functions, `texevents::video_*`,
`dlssfg::set_camera_source`, `copyback::buffers::*`. Still open from the list
above: `wcheap::watch_rings` / `watched_ring_locked` and `copyback::check::*`
(diagnostics), `cardzones::title_records` (profiler builds).

