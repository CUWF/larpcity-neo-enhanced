# LarpCity Neo-Enhanced

[English](README.md) | **简体中文**

**LarpCity Neo-Enhanced 是 [LarpCity Neo](https://github.com/larpcity/larpcity-neo) 的非官方社区分支（fork）。它不是 LarpCity Neo，也不是常规的 LarpCity 发行版。常规构建请前往 [github.com/larpcity/larp/releases](https://github.com/larpcity/larp/releases)。**

> - **找的是 LarpCity？** 你需要的是 [larpcity/larp](https://github.com/larpcity/larp)。常规构建（v1.2.x）、Latest 发行版、文档和技术支持都在那里。
> - **找的是上游 Neo？** 你需要的是 [larpcity/larpcity-neo](https://github.com/larpcity/larpcity-neo)。本分支不由 LarpCity 的作者维护。
> - **Neo-Enhanced 是给测试者用的，而且比上游更进一步。** 它是在一次仍在进行中的重写的基础上再分叉，稳定性更差。下面列出的改动，叠加在一批测试远少于常规构建的代码之上。
> - **Neo-Enhanced 绝不会替换你现有的安装。** 和 Neo 一样，它只住在独立的 `LarpNeo\` 文件夹里，既不读取也不写入 `Larp\` 文件夹。
> - **Neo-Enhanced 的问题请报到[这里](https://github.com/CUWF/larpcity-neo-enhanced/issues)**，不要报到 larp 仓库，也不要报到上游 Neo 仓库。

LarpCity 是一个遵循 GPL 的兼容层，能够用用户自行提供的文件，在 Windows 上原生运行某款 Xbox Series 游戏。**本仓库不包含任何游戏文件、代码或素材。** 你需要自备该游戏的副本。本项目与游戏的开发商和发行商没有任何隶属关系，也未曾获得其认可。

本仓库是一个分支。它同样不含任何游戏代码或素材，也与 LarpCity 的作者没有隶属或认可关系。

## Neo-Enhanced 是什么

LarpCity Neo-Enhanced 就是 [LarpCity Neo](https://github.com/larpcity/larpcity-neo)，再加上《Neo-Enhanced 改了什么》一节中描述的改动。下面关于混合架构、构建方式和安装文件夹的内容均继承自 Neo，依然适用。

LarpCity Neo 是常规 LarpCity（一个 Rust 程序）的 C++ 重写版。Neo 中的 `larp.exe`——因此本分支中的也一样——是一个混合体：

| 部分 | Neo-Enhanced 中的实现 | 位置 |
|---|---|---|
| 命令行、配置、日志 | **C++** | `apps/larp`、`src/core` |
| 加载器：游戏的镜像、导入表、重定位、钩子、崩溃处理器 | **C++** | `src/loader`、`src/pe` |
| 主机的系统服务：内核、文件、内存、输入、音频、存储、存档、网络桩 | **C++** | `src/hle` |
| 文件格式：纹理、音频、压缩数据 | **C++** | `src/formats` |
| 对游戏的钩子及其按版本区分的表 | **C++** | `apps/larp`、`src/game` |
| 读取 `settings.ini` 与 `controls.ini` | **C++** | `src/hle` |
| **GPU 层**：设备、队列、资源、描述符、管线、呈现、DLSS/FSR、F9 面板 | **Rust**（已发布的 LarpCity 代码） | `third_party/larp`，crate `larp-gpu` |
| **着色器翻译器**以及着色器和管线缓存 | **Rust**（已发布的 LarpCity 代码） | `third_party/larp`，crate `larp-shader`、`larp-pipeline` |
| Opus 音频解码 | **Rust**（`opus-pure`） | 通过 `ffi/larp-gpu-ffi` |
| GPU 层和着色器翻译器的 C++ 移植版 | 已构建并做过单元测试，但**在运行游戏时尚未使用** | `src/gpu`、`src/shader` |

这些 Rust 代码来自常规 LarpCity 在提交 [`06c7b857`](https://github.com/larpcity/larp/commit/06c7b8573e2062678a3f8ee3e463ee9abffc2d48) 处的源码，也就是 `v1.2.6-rc.2` 所基于的提交。它在本仓库中是一个 git 子模块（`third_party/larp`），通过小型桥接 crate `ffi/larp-gpu-ffi` 编译为静态库，并链接进 `larp.exe`。各部分会逐一从 Rust 迁移到 C++；`design/HYBRID.md` 描述了这一桥接方式以及迁移某个部分的流程。

由于 GPU 和着色器代码就是已发布的那套，画面效果理应与 v1.2.6-rc.2 一致。而它周围的一切都是新代码。

## Neo-Enhanced 改了什么

> **待补（TODO）。** 本节列出本分支相对于上游 Neo 值得一用的改动。请只写事实：改了什么、为什么改、是否经过测试。

在本节写完之前，请把本分支当作"上游 Neo 加上未经测试的补丁"；任何你在意的东西，优先用上游 Neo。

<!-- TODO：用真实的改动替换下面的占位清单。建议格式：

- **功能名** —— 一句话说明它做什么。影响 `src/...`。测试情况：...
- **行为变更** —— 以前如何，现在如何，以及为什么。
-->

## 计划

**目标：发布出去的二进制里不再有 Rust。** 目前真正在跑游戏的是 Rust 的 GPU 层和着色器翻译器，而它们恰好是本分支最想甩掉的部分。计划用 `src/gpu` 和 `src/shader` 里已经存在的 C++ 移植版替换掉它们，然后删除 Rust。

关键在于顺序。**先删 Rust 会得到一个跑不起游戏的程序**——`-DLARP_RUST_GPU=OFF` 能构建，但 C++ GPU 层尚未完成。所以 Rust 放在最后删，而且要等 C++ 这条路自己独立跑通过一次。阶段 1 内部的先后依赖见 `design/GPU-PORT-ORDER.md`。

| 阶段 | 内容 | 完成标准 |
|---|---|---|
| 1. C++ 的 GPU 层 | 按 `design/GPU-PORT-ORDER.md` 的顺序，逐个方法补完 `src/gpu` 的移植 | `refdiff_gpu*` 的 golden 测试对照 Rust 录制的输出全部通过 |
| 2. C++ 的着色器翻译器 | 同样的方式补完 `src/shader` | `refdiff_emit*`、`refdiff_lower*`、`refdiff_rules*` 全部通过 |
| 3. 替换只有 Rust 才有的部分 | Opus 解码目前经桥接来自 `opus-pure`，改由 C++ 解码器承担 | 完整跑一遍，音频输出与当前一致 |
| 4. 切换 | 让 C++ 层成为默认，并由它来运行游戏 | 游戏在完全不经过 Rust 的路径上启动并可玩 |
| 5. 删除 | 移除 `third_party/larp`、`ffi/larp-gpu-ffi`、`src/ffi/`、`include/larp/ffi/`、`cmake/RustGpu.cmake`、cargo manifest 生成，以及环境要求里的 rustup | 构建只需要 MSVC、CMake 和 Ninja；`git grep -i rust -- src/` 找不到任何东西 |

阶段 5 才是目的，但它也是唯一在实操上不可逆的一步：`third_party/larp` 一旦删掉，当初录制 golden 所用的参考实现就随之消失。所以它排在最后，并且要等阶段 4 稳定运行一段时间之后才动手。

## 与 LarpCity Neo 及常规构建（1.2.x）的区别

| | LarpCity Neo-Enhanced | LarpCity Neo（上游） | 常规 LarpCity（1.2.x） |
|---|---|---|---|
| 仓库 | `CUWF/larpcity-neo-enhanced`（本仓库） | [`larpcity/larpcity-neo`](https://github.com/larpcity/larpcity-neo) | [`larpcity/larp`](https://github.com/larpcity/larp) |
| 维护者 | CUWF 分支的维护者 | LarpCity 作者 | LarpCity 作者 |
| 基础 | LarpCity Neo | LarpCity 1.2.6-rc.2 时期的代码 | —— |
| 语言 | C++23，内含 Rust 的 GPU 与着色器层 | C++23，内含 Rust 的 GPU 与着色器层 | Rust |
| 成熟度 | 实验性测试构建，仅提供预发行版 | 实验性测试构建，仅提供预发行版 | 受支持的构建；Latest 发行版 |
| 平台 | Windows、NVIDIA | Windows、NVIDIA | Windows NVIDIA、Windows AMD、Linux |
| 安装文件夹 | `LarpNeo\`（与上游 Neo 同名，见下方警告） | `LarpNeo\` | `Larp\` |
| 窗口标题 | 以 `LarpCity Neo-Enhanced` 开头 | 以 `LarpCity Neo` 开头 | 显示 `LarpCity v1.2.x` |
| `play.log` 的头两行 | `larp build neo-t<N> (<commit>)`，随后是 `LarpCity Neo-Enhanced is a fork of LarpCity Neo ...` | `larp build neo-t<N> (<commit>)`，随后是 `LarpCity Neo is the C++ edition ...` | 一行 `larp build v1.2.x` |
| 手动启动时的默认文件夹 | `%LOCALAPPDATA%\larp-neo\{cache,data}`（继承） | `%LOCALAPPDATA%\larp-neo\{cache,data}` | `%LOCALAPPDATA%\larp\{cache,data}` |
| 着色器与管线缓存 | 使用自己的文件夹；格式与 v1.2.5 / v1.2.6-rc.x 相同，因此可以复用该缓存的一份副本 | 同上 | —— |
| `nv-profile`、`zip-logs`、`inspect`、`translate` 及其他工具命令 | 尚未提供（继承的缺口） | 尚未提供 | 有 |
| 游戏内的 F10 设置菜单 | 尚未提供（请编辑 `settings.ini`） | 尚未提供 | 有 |
| 模组加载器、修改器 | 尚未提供（继承的缺口） | 尚未提供 | 有 |
| 语言 | 英语 | 英语 | 多种 |
| 控制器 | XInput | XInput | XInput、原生 DualSense |

**安装文件夹名与上游 Neo 重名。** 因为本分支沿用 `LarpNeo\`，所以不要把上游 Neo 构建和 Neo-Enhanced 构建解压到同一个位置。每个构建给一个文件夹，或者自己区分命名（用 `LarpNeo-Enhanced\` 完全可以——它只是个文件夹名，程序本身不关心）。

## 使用 Neo-Enhanced 构建

从本仓库的 [Releases](https://github.com/CUWF/larpcity-neo-enhanced/releases) 下载 zip 包（均为预发行版），并阅读其中的 `README-NEO.txt`。简要步骤如下：

1. 解压到一个新文件夹，绝不要覆盖到 `Larp` 文件夹上。你会得到 `LarpNeo\`。
2. 运行 `copy-from-larp.cmd`，从常规的 `Larp` 文件夹**复制**你的游戏文件夹设置、存档、设置和着色器缓存（该文件夹只会被读取）；或者运行 `configure.cmd` 来做一次全新配置。
3. 运行 `series-x.cmd` 或 `series-s.cmd`。

**本仓库目前尚未发布任何构建。** 在首个 zip 出现之前，或你想要的改动还没有对应 zip 时，请自行构建——见《构建》一节。

**回退方法：** 删除 `LarpNeo` 文件夹即可。没有安装任何其他东西，你的 `Larp` 文件夹也从未被改动过。

## 构建

环境要求：Windows 10/11 x64；Visual Studio 2022 Build Tools（MSVC 14.44 或更新版本，C++23）以及 Windows 10/11 SDK；CMake 3.28+；Ninja；[rustup](https://rustup.rs) 及工具链 `1.98.1`（`rustup toolchain install 1.98.1`）。

在 "x64 Native Tools Command Prompt for VS 2022" 中执行：

```bat
git clone --recurse-submodules https://github.com/CUWF/larpcity-neo-enhanced
cd larpcity-neo-enhanced

cmake --preset msvc-release

rem 只需联网执行一次：桥接所需的 Rust crate。构建本身以 --offline 运行 cargo。
cargo +1.98.1 fetch --manifest-path ..\larpcity-neo-build\ffi-manifest-rel\Cargo.toml

cmake --build --preset msvc-release
ctest --test-dir ..\larpcity-neo-build\msvc-release --output-on-failure
```

- 构建目录树位于 `..\larpcity-neo-build\<preset>`，在检出目录旁边（见 `CMakePresets.json`），并不在检出目录内部。路径中含空格的检出目录或构建文件夹也能正常工作。`larpcity-neo-build` 这个文件夹名写死在 `CMakePresets.json` 里；如果你的检出目录不叫 `larpcity-neo-enhanced`，请先查看该文件，不要直接假设路径。
- `third_party/larp` 必须是该子模块的检出（如果克隆时没有加 `--recurse-submodules`，请执行 `git submodule update --init`）。可以用 `-DLARP_RUST_RELEASE_DIR=<path>` 指定另一份位于 `06c7b857` 的 larp 检出。若换成其他提交，着色器缓存将不再与已发布构建的缓存匹配。
- 测试构建会自行命名：`-DNEO_RELEASE=ON` 会让日志中出现 `larp build neo-t<N> (<commit>)` 这一行，窗口标题为 `LarpCity Neo-Enhanced · Test <N>`，其中 N 取自 `CMakeLists.txt` 中的 `NEO_TEST`（也可用 `-DNEO_TEST=<N>` 指定其他值）。若以上都不加，构建会自称 `cpp-<commit>`。
- `-DLARP_RUST_GPU=OFF` 会构建一个完全不含 Rust 的纯 C++ `larp.exe`。它目前还不能运行该游戏：C++ GPU 层尚未完成。
- `-DLARP_RUST_SRC=pinned` 仅供开发用目录树使用：它需要参考快照 `ref/src`，而该快照不在本仓库中。
- `build.ps1` 会为 `vcvars64.bat` 找不到 Windows SDK 的机器执行配置、构建和单元测试。
- 要运行你构建出的程序，请把 `larp.exe` 放进已解压发行版的 `LarpNeo\bin\` 目录中：D3D12 Agility 运行时（`bin\D3D12\`）、DLSS 和 FSR 的 DLL 以及启动脚本都来自那里。

`larp_unit`（单元测试）和 `refdiff_*` 测试会将 C++ 移植版与从 Rust 代码录制的输出进行比对；它们不需要游戏文件，除少数会创建 D3D12 设备的测试外也不需要 GPU。

### 给构建命名

本版本在窗口标题、`--version` 和 `play.log` 的头两行里都自称 `LarpCity Neo-Enhanced`。这个名字来自 `apps/larp/edition.h`，不需要任何构建参数。

要标记编号发行版，`-DNEO_RELEASE=ON` 会在窗口标题后追加 `· Test <N>`，并把构建命名为 `neo-t<N>`。也可以手工命名：

```bat
cmake --preset msvc-release "-DLARP_BUILD=neo-enhanced-t1" "-DLARP_BUILD_TITLE=Test 1"
```

`LARP_BUILD` 是 `larp build` 那一行里的名字；`LARP_BUILD_TITLE` 是接在 `LarpCity Neo-Enhanced · ` 之后的标题后缀，所以**不要在里面重复版本名**——否则会变成 `LarpCity Neo-Enhanced · LarpCity Neo-Enhanced · Test 1`。两者都必须是 ASCII。

## 报告问题

请**在本仓库**提交 issue：[CUWF/larpcity-neo-enhanced/issues](https://github.com/CUWF/larpcity-neo-enhanced/issues)。

请不要把 Neo-Enhanced 的问题报到 larp 仓库或上游 Neo 仓库：那里的人负责支持你并没有在运行的代码，无法判断本分支做了什么不同的事。

请说明这是 LarpCity Neo-Enhanced 以及具体是哪个构建（`LarpNeo\logs\play.log` 的第一行），并提供你的显卡、驱动和 CPU 信息，并以 zip 附件形式附上 `LarpNeo\logs\play.log`。如果常规 LarpCity 构建也会出现同样的现象，那就不是 Neo 的问题：请带上该构建的日志，到 [larpcity/larp](https://github.com/larpcity/larp/issues) 报告。如果上游 LarpCity Neo 也能重现，也请注明——分支维护者会转达。

## 许可证与致谢

LarpCity Neo-Enhanced 与 LarpCity 一样，采用 **GPL-3.0-or-later** 许可证（[LICENSE](LICENSE)）。

Neo-Enhanced 是 LarpCity Neo 的分支，而 LarpCity Neo 是 LarpCity 的移植版。它的一切都归功于它们及其基础项目：CNF 最初的 `larp`、Marvisak 及贡献者开发的 [VIctory](https://github.com/Marvisak/VIctory)、tyr0nsur 及贡献者开发的 [Darner](https://github.com/tyr0nsur/Darner)，以及 [LarpCity 致谢名单](https://github.com/larpcity/larp#credits-contributors--license)中列出的每一位贡献者。本目录树中第三方代码的声明见 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)。
