# LarpCity Neo-Enhanced

**English** | [简体中文](README.zh-CN.md)

**LarpCity Neo-Enhanced is an unofficial community fork of [LarpCity Neo](https://github.com/larpcity/larpcity-neo). It is NOT LarpCity Neo, and it is NOT the regular LarpCity release. For the regular builds go to [github.com/larpcity/larp/releases](https://github.com/larpcity/larp/releases).**

> - **Looking for LarpCity?** You want [larpcity/larp](https://github.com/larpcity/larp). The regular builds (v1.2.x), the Latest release, the docs and the support are there.
> - **Looking for upstream Neo?** You want [larpcity/larpcity-neo](https://github.com/larpcity/larpcity-neo). This fork is not maintained by the LarpCity authors.
> - **Neo-Enhanced is for testers, and then some.** It is a fork of an experimental rewrite that is itself still in progress. Expect it to break; the changes listed below sit on top of code that has had far less testing than the regular builds.
> - **Neo-Enhanced never replaces your install.** Like Neo, it lives in its own `LarpNeo\` folder and does not read or write a `Larp\` folder.
> - **Neo-Enhanced problems are reported [here](https://github.com/CUWF/larpcity-neo-enhanced/issues)**, not in the larp repository and not in the upstream Neo repository.

LarpCity is a GPL compatibility layer that runs an Xbox Series title natively on Windows from files the user supplies. **This repository contains no game files, code or assets.** You need your own copy of the game. It is not affiliated with or endorsed by the game's developer or publisher.

This repository is a fork. It contains no game code or assets either, and it is not affiliated with or endorsed by the LarpCity authors.

## What Neo-Enhanced is

LarpCity Neo-Enhanced is [LarpCity Neo](https://github.com/larpcity/larpcity-neo) plus the changes described in [What Neo-Enhanced changes](#what-neo-enhanced-changes). Everything below about the hybrid architecture, the build and the install folder is inherited from Neo and still applies.

LarpCity Neo is the C++ rewrite of the regular LarpCity (a Rust program). `larp.exe` in Neo — and therefore in this fork — is a hybrid:

| Part | In Neo-Enhanced | Where |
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

Because the GPU and shader code is the released one, the picture is meant to be the same as v1.2.6-rc.2. Everything around it is new code.

## What Neo-Enhanced changes

> **TODO** — everything in this section is what makes the fork worth using over upstream Neo. Keep it factual: say what changed, why, and whether it is tested.

Until this section is written, treat the fork as "upstream Neo plus untested patches" and prefer upstream Neo for anything you care about.

<!-- TODO: replace the placeholder list below with the real changes. Suggested shape:

- **Feature name** — one sentence on what it does. Affects `src/...`. Tested on ...
- **Behaviour change** — what used to happen, what happens now, and why.
-->

## Plan

**Goal: no Rust in the shipped binary.** The Rust GPU layer and shader translator are what run the title today, and they are the part this fork least wants to keep. The plan replaces them with the C++ ports that already exist in `src/gpu` and `src/shader`, then deletes the Rust.

The order is the point. **Deleting the Rust first would leave a binary that does not run the title** — `-DLARP_RUST_GPU=OFF` builds, but the C++ GPU layer is not finished. So the Rust goes last, and only after the C++ path has carried a run on its own. Within phase 1, `design/GPU-PORT-ORDER.md` is the dependency order to follow.

| Phase | What | Done when |
|---|---|---|
| 1. GPU layer in C++ | Finish the `src/gpu` port method by method, in the order of `design/GPU-PORT-ORDER.md` | the `refdiff_gpu*` goldens pass against output recorded from the Rust |
| 2. Shader translator in C++ | Finish `src/shader` the same way | `refdiff_emit*`, `refdiff_lower*` and `refdiff_rules*` pass |
| 3. Replace the Rust-only pieces | Opus decoding comes from `opus-pure` across the bridge; a C++ decoder takes over | audio matches the current output over a full run |
| 4. Cut over | Make the C++ layer the default and have it run the title | the title boots and plays with no Rust on the path |
| 5. Delete | Remove `third_party/larp`, `ffi/larp-gpu-ffi`, `src/ffi/`, `include/larp/ffi/`, `cmake/RustGpu.cmake`, the cargo manifest generation, and rustup from the requirements | the build needs only MSVC, CMake and Ninja; `git grep -i rust -- src/` finds nothing |

Phase 5 is the goal, but it is also the one step that cannot be undone: once `third_party/larp` is gone, the reference implementation the goldens were recorded from is gone with it. That is why it is last, and why it should not start until phase 4 has held for a while.

## How this differs from LarpCity Neo and from the regular builds (1.2.x)

| | LarpCity Neo-Enhanced | LarpCity Neo (upstream) | Regular LarpCity (1.2.x) |
|---|---|---|---|
| Repository | `CUWF/larpcity-neo-enhanced` (this one) | [`larpcity/larpcity-neo`](https://github.com/larpcity/larpcity-neo) | [`larpcity/larp`](https://github.com/larpcity/larp) |
| Maintained by | the CUWF fork maintainers | the LarpCity authors | the LarpCity authors |
| Based on | LarpCity Neo | LarpCity 1.2.6-rc.2 era code | — |
| Language | C++23, with the Rust GPU and shader layer inside | C++23, with the Rust GPU and shader layer inside | Rust |
| Maturity | experimental test builds, pre-release only | experimental test builds, pre-release only | the supported builds; Latest release |
| Platforms | Windows, NVIDIA | Windows, NVIDIA | Windows NVIDIA, Windows AMD, Linux |
| Install folder | `LarpNeo\` (same name as upstream Neo — see the warning below) | `LarpNeo\` | `Larp\` |
| Window title | starts with `LarpCity Neo-Enhanced` | starts with `LarpCity Neo` | shows `LarpCity v1.2.x` |
| First lines of `play.log` | `larp build neo-t<N> (<commit>)`, then `LarpCity Neo-Enhanced is a fork of LarpCity Neo ...` | `larp build neo-t<N> (<commit>)`, then `LarpCity Neo is the C++ edition ...` | a `larp build v1.2.x` line |
| Default folders when started by hand | `%LOCALAPPDATA%\larp-neo\{cache,data}` (inherited) | `%LOCALAPPDATA%\larp-neo\{cache,data}` | `%LOCALAPPDATA%\larp\{cache,data}` |
| Shader and pipeline cache | its own folder; same format as v1.2.5 / v1.2.6-rc.x, so a copy of that cache is reused | same | — |
| `nv-profile`, `zip-logs`, `inspect`, `translate` and the other tool commands | not yet (inherited gap) | not yet | yes |
| F10 settings menu in the game | not yet (edit `settings.ini`) | not yet | yes |
| Mods loader, trainer | not yet (inherited gap) | not yet | yes |
| Languages | English | English | many |
| Controllers | XInput | XInput | XInput, native DualSense |

**The install folder name is shared with upstream Neo.** Because this fork keeps `LarpNeo\`, do not extract an upstream Neo build and a Neo-Enhanced build into the same place. Pick one folder per build, or distinguish them yourself (`LarpNeo-Enhanced\` works fine — it is only a folder name, the binaries do not care).

## Using a Neo-Enhanced build

Download a zip from this repository's [Releases](https://github.com/CUWF/larpcity-neo-enhanced/releases) (they are all marked pre-release) and read `README-NEO.txt` in it. In short:

1. Extract into a new folder, never over a `Larp` folder. You get `LarpNeo\`.
2. Run `copy-from-larp.cmd` to **copy** your game folder setting, saves, settings and shader cache from a regular `Larp` folder (which is only read), or `configure.cmd` for a clean start.
3. Run `series-x.cmd` or `series-s.cmd`.

**No build has been published from this repository yet.** Until the first zip appears, or if the change you want has no zip, build it yourself — see [Building](#building).

**Going back:** delete the `LarpNeo` folder. Nothing else was installed and your `Larp` folder was never touched.

## Building

Requirements: Windows 10/11 x64; Visual Studio 2022 Build Tools (MSVC 14.44 or newer, C++23) with a Windows 10/11 SDK; CMake 3.28+; Ninja; [rustup](https://rustup.rs) with toolchain `1.98.1` (`rustup toolchain install 1.98.1`).

From a "x64 Native Tools Command Prompt for VS 2022":

```bat
git clone --recurse-submodules https://github.com/CUWF/larpcity-neo-enhanced
cd larpcity-neo-enhanced

cmake --preset msvc-release

rem Once, online: the Rust crates the bridge needs. The build itself runs cargo with --offline.
cargo +1.98.1 fetch --manifest-path ..\larpcity-neo-build\ffi-manifest-rel\Cargo.toml

cmake --build --preset msvc-release
ctest --test-dir ..\larpcity-neo-build\msvc-release --output-on-failure
```

- The build tree is `..\larpcity-neo-build\<preset>`, beside the checkout (`CMakePresets.json`), not inside it. A checkout or build folder whose path has spaces in it works. The `larpcity-neo-build` folder name is fixed in `CMakePresets.json`; if your checkout is not named `larpcity-neo-enhanced`, check that file before assuming the path.
- `third_party/larp` must be the submodule's checkout (`git submodule update --init` if you cloned without `--recurse-submodules`). Another checkout of larp at `06c7b857` can be named with `-DLARP_RUST_RELEASE_DIR=<path>`. With another commit the shader cache no longer matches the released builds'.
- A test release names itself: `-DNEO_RELEASE=ON` gives the log line `larp build neo-t<N> (<commit>)` and the window title `LarpCity Neo-Enhanced · Test <N>`, N being `NEO_TEST` in `CMakeLists.txt` (`-DNEO_TEST=<N>` for another). Without any of them a build calls itself `cpp-<commit>`.
- `-DLARP_RUST_GPU=OFF` builds a pure C++ `larp.exe` with no Rust at all. It does not run the title yet: the C++ GPU layer is not finished.
- `-DLARP_RUST_SRC=pinned` is for the development tree only: it needs the reference snapshot `ref/src`, which is not in this repository.
- `build.ps1` does configure, build and unit tests for a machine whose `vcvars64.bat` does not find the Windows SDK.
- To run what you built, put `larp.exe` into `LarpNeo\bin\` of an extracted release: the D3D12 Agility runtime (`bin\D3D12\`), the DLSS and FSR DLLs and the launch scripts come from there.

`larp_unit` (the unit tests) and the `refdiff_*` tests compare the C++ ports with outputs recorded from the Rust code; they need no game files and no GPU except the few that create a D3D12 device.

### Naming a build

The edition calls itself `LarpCity Neo-Enhanced` in the window title, in `--version` and in the first two lines of `play.log`. That name comes from `apps/larp/edition.h` and needs no flags.

For a numbered release, `-DNEO_RELEASE=ON` appends `· Test <N>` to the window title and names the build `neo-t<N>`. Name the build by hand instead with:

```bat
cmake --preset msvc-release "-DLARP_BUILD=neo-enhanced-t1" "-DLARP_BUILD_TITLE=Test 1"
```

`LARP_BUILD` is the name in the `larp build` line; `LARP_BUILD_TITLE` is the suffix the window title appends after `LarpCity Neo-Enhanced · `, so **do not repeat the edition name in it** — the result would read `LarpCity Neo-Enhanced · LarpCity Neo-Enhanced · Test 1`. Both must be ASCII.

## Reporting a problem

Open an issue **in this repository**: [CUWF/larpcity-neo-enhanced/issues](https://github.com/CUWF/larpcity-neo-enhanced/issues).

Please do not report Neo-Enhanced problems in the larp repository or in the upstream Neo repository: those people support code you are not running, and cannot tell what this fork did differently.

Say that it is LarpCity Neo-Enhanced and which build (the first line of `LarpNeo\logs\play.log`), your graphics card, driver and CPU, and attach `LarpNeo\logs\play.log` zipped. If the same thing happens with a regular LarpCity build, it is not a Neo problem: report it at [larpcity/larp](https://github.com/larpcity/larp/issues) with that build's log. If it happens with upstream LarpCity Neo too, say so — the fork maintainers will forward it.

## Licence and credits

LarpCity Neo-Enhanced is licensed under **GPL-3.0-or-later** ([LICENSE](LICENSE)), as LarpCity is.

Neo-Enhanced is a fork of LarpCity Neo, which is a port of LarpCity. It owes everything to them and to their foundations: CNF's original `larp`, [VIctory](https://github.com/Marvisak/VIctory) by Marvisak and contributors, [Darner](https://github.com/tyr0nsur/Darner) and contributors, and every contributor listed in the [LarpCity credits](https://github.com/larpcity/larp#credits-contributors--license). Notices for the third-party code in this tree are in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
