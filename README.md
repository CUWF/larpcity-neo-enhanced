# LarpCity Neo

**LarpCity Neo is an experimental C++ edition of LarpCity. It is NOT the regular LarpCity release. For the regular builds go to [github.com/larpcity/larp/releases](https://github.com/larpcity/larp/releases).**

> - **Looking for LarpCity?** You want [larpcity/larp](https://github.com/larpcity/larp). The regular builds (v1.2.x), the Latest release, the docs and the support are there.
> - **Neo is for testers.** It is a rewrite in progress. It has had far less testing than the regular builds and lacks some of their features.
> - **Neo never replaces your install.** It lives in its own `LarpNeo\` folder and does not read or write a `Larp\` folder.
> - **Neo problems are reported [here](https://github.com/larpcity/larpcity-neo/issues)**, not in the larp repository.

LarpCity is a GPL compatibility layer that runs an Xbox Series title natively on Windows from files the user supplies. **This repository contains no game files, code or assets.** You need your own copy of the game. It is not affiliated with or endorsed by the game's developer or publisher.

## What Neo is

The regular LarpCity is a Rust program. Neo is its rewrite in C++23, published while the rewrite is under way. `larp.exe` in Neo is a hybrid:

| Part | In Neo | Where |
|---|---|---|
| Command line, configuration, log | **C++** | `apps/larp`, `src/core` |
| Loader: the title's image, imports, relocations, hooks, crash handler | **C++** | `src/loader`, `src/pe` |
| The console's system services: kernel, files, memory, input, audio, storage, saves, networking stubs | **C++** | `src/hle` |
| File formats: textures, audio, compressed data | **C++** | `src/formats` |
| The hooks into the title and its per-build tables | **C++** | `apps/larp`, `src/game` |
| Reading `settings.ini` and `controls.ini` | **C++** | `src/hle` |
| **The GPU layer**: device, queues, resources, descriptors, pipelines, presentation, DLSS/FSR, the F9 panel | **Rust** (the released LarpCity code) | `third_party/larp`, crate `larp-gpu` |
| **The shader translator** and the shader and pipeline caches | **Rust** (the released LarpCity code) | `third_party/larp`, crates `larp-shader`, `larp-pipeline` |
| Opus audio decoding | **Rust** (`opus-pure`) | through `ffi/larp-gpu-ffi` |
| C++ ports of the GPU layer and the shader translator | C++, built and unit-tested, **not used when the title runs** yet | `src/gpu`, `src/shader` |

The Rust code is the source of the regular LarpCity at commit [`06c7b857`](https://github.com/larpcity/larp/commit/06c7b8573e2062678a3f8ee3e463ee9abffc2d48) (the commit `v1.2.6-rc.2` is built from). It is a git submodule of this repository (`third_party/larp`), compiled to a static library through the small bridge crate `ffi/larp-gpu-ffi` and linked into `larp.exe`. Parts move from Rust to C++ one at a time; `design/HYBRID.md` describes the bridge and how a part moves.

## How Neo differs from the regular builds (1.2.x)

| | LarpCity Neo | Regular LarpCity (1.2.x) |
|---|---|---|
| Repository | `larpcity/larpcity-neo` (this one) | [`larpcity/larp`](https://github.com/larpcity/larp) |
| Language | C++23, with the Rust GPU and shader layer inside | Rust |
| Maturity | experimental test builds, pre-release only | the supported builds; Latest release |
| Platforms | Windows, NVIDIA | Windows NVIDIA, Windows AMD, Linux |
| Install folder | `LarpNeo\` | `Larp\` |
| Window title | starts with `LarpCity Neo` | shows `LarpCity v1.2.x` |
| First lines of `play.log` | `larp build neo-t<N> (<commit>)` (Test N) and `LarpCity Neo is the C++ edition, separate from the regular LarpCity 1.2.x builds` | a `larp build v1.2.x` line |
| Default folders when started by hand | `%LOCALAPPDATA%\larp-neo\{cache,data}` | `%LOCALAPPDATA%\larp\{cache,data}` |
| Shader and pipeline cache | its own folder; same format as v1.2.5 / v1.2.6-rc.x, so a copy of that cache is reused | |
| `nv-profile`, `zip-logs`, `inspect`, `translate` and the other tool commands | not yet | yes |
| F10 settings menu in the game | not yet (edit `settings.ini`) | yes |
| Mods loader, trainer | not yet | yes |
| Languages | English | many |
| Controllers | XInput | XInput, native DualSense |

Because the GPU and shader code is the released one, the picture is meant to be the same as v1.2.6-rc.2. Everything around it is new code.

## Using a Neo build

Download a zip from this repository's [Releases](https://github.com/larpcity/larpcity-neo/releases) (they are all marked pre-release) and read `README-NEO.txt` in it. In short:

1. Extract into a new folder, never over a `Larp` folder. You get `LarpNeo\`.
2. Run `copy-from-larp.cmd` to **copy** your game folder setting, saves, settings and shader cache from a regular `Larp` folder (which is only read), or `configure.cmd` for a clean start.
3. Run `series-x.cmd` or `series-s.cmd`.

**Going back:** delete the `LarpNeo` folder. Nothing else was installed and your `Larp` folder was never touched.

## Building

Requirements: Windows 10/11 x64; Visual Studio 2022 Build Tools (MSVC 14.44 or newer, C++23) with a Windows 10/11 SDK; CMake 3.28+; Ninja; [rustup](https://rustup.rs) with toolchain `1.98.1` (`rustup toolchain install 1.98.1`).

```bat
git clone --recurse-submodules https://github.com/larpcity/larpcity-neo
cd larpcity-neo

rem From a "x64 Native Tools Command Prompt for VS 2022":
cmake --preset msvc-release

rem Once, online: the Rust crates the bridge needs. The build itself runs cargo with --offline.
cargo +1.98.1 fetch --manifest-path ..\larpcity-neo-build\ffi-manifest-rel\Cargo.toml

cmake --build --preset msvc-release
ctest --test-dir ..\larpcity-neo-build\msvc-release --output-on-failure
```

- The build tree is `..\larpcity-neo-build\<preset>`, beside the checkout (`CMakePresets.json`), not inside it. A checkout or build folder whose path has spaces in it works.
- `third_party/larp` must be the submodule's checkout (`git submodule update --init` if you cloned without `--recurse-submodules`). Another checkout of larp at `06c7b857` can be named with `-DLARP_RUST_RELEASE_DIR=<path>`. With another commit the shader cache no longer matches the released builds'.
- A test release names itself: `-DNEO_RELEASE=ON` gives the log line `larp build neo-t<N> (<commit>)` and the window title `LarpCity Neo · Test <N>`, N being `NEO_TEST` in `CMakeLists.txt` (`-DNEO_TEST=<N>` for another). `-DLARP_BUILD=<name>` and `"-DLARP_BUILD_TITLE=<text>"` name a build by hand. Without any of them a build calls itself `cpp-<commit>`.
- `-DLARP_RUST_GPU=OFF` builds a pure C++ `larp.exe` with no Rust at all. It does not run the title yet: the C++ GPU layer is not finished.
- `-DLARP_RUST_SRC=pinned` is for the development tree only: it needs the reference snapshot `ref/src`, which is not in this repository.
- `build.ps1` does configure, build and unit tests for a machine whose `vcvars64.bat` does not find the Windows SDK.
- To run what you built, put `larp.exe` into `LarpNeo\bin\` of a release zip: the D3D12 Agility runtime (`bin\D3D12\`), the DLSS and FSR DLLs and the launch scripts come from there.

`larp_unit` (the unit tests) and the `refdiff_*` tests compare the C++ ports with outputs recorded from the Rust code; they need no game files and no GPU except the few that create a D3D12 device.

## Reporting a problem

Open an issue **in this repository**: [larpcity/larpcity-neo/issues](https://github.com/larpcity/larpcity-neo/issues). Please do not report Neo problems in the larp repository: the people there support the regular builds and cannot tell what Neo did differently.

Say that it is LarpCity Neo and which build (the first line of `LarpNeo\logs\play.log`), your graphics card, driver and CPU, and attach `LarpNeo\logs\play.log` zipped. If the same thing happens with a regular LarpCity build too, it is not a Neo problem: report it at [larpcity/larp](https://github.com/larpcity/larp/issues) with that build's log.

## Licence and credits

LarpCity Neo is licensed under **GPL-3.0-or-later** ([LICENSE](LICENSE)), as LarpCity is. Notices for the third-party code in this tree are in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

Neo is a port of LarpCity and owes everything to it and to its foundations: CNF's original `larp`, [VIctory](https://github.com/Marvisak/VIctory) by Marvisak and contributors, [Darner](https://github.com/tyr0nsur/Darner) and contributors, and every contributor listed in the [LarpCity credits](https://github.com/larpcity/larp#credits-contributors--license).
