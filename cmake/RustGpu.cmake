# The Rust GPU layer behind a C ABI (design/HYBRID.md).
#
# LARP_RUST_GPU=ON (the default) builds ffi/larp-gpu-ffi with cargo into a
# static library, wraps it in the adapter library `larp_rust_gpu`
# (src/ffi/rust_gpu_win.cpp), and makes `larp.exe` use it as its GPU layer
# (src/ffi/rust_gpu_app.cpp defines larp::app::install_gpu). Nothing else
# links it: larp_unit, refdiff and the other tools stay pure C++.
# Included at the end of CMakeLists.txt, after the `larp` target.
#
# cargo runs offline, with the pinned toolchain, four jobs, and its own
# target folder beside the build trees, shared by the presets:
#   <build root>/ffi-target      release C runtime (/MD: RelWithDebInfo, Release)
#   <build root>/ffi-target-mdd  debug C runtime (/MDd: Debug)
# The second exists because the Rust crate compiles C++ (D3D12 Memory
# Allocator), and MSVC refuses to link objects of the two runtimes together.
# cargo decides itself what is out of date; the command is run again only
# when a file of ffi/larp-gpu-ffi changed (ref/src is pinned).
#
# LARP_RUST_SRC picks the Rust source the crate is built against:
#   release  (default) the released source, a checkout at LARP_RUST_RELEASE_DIR
#            (default third_party/larp, else <build root>/rel-src); the same GPU and shader code as
#            the published build, so its shader and pipeline caches are shared.
#            Target folders <build root>/ffi-target-rel and ffi-target-rel-mdd.
#   pinned   ref/src, the snapshot the C++ ports were checked against.
# A cargo path dependency cannot be chosen on the command line, so for
# `release` a manifest is written to <build root>/ffi-manifest-rel: the
# crate's own Cargo.toml with larp-gpu's path and the library's source path
# replaced, and the release's Cargo.lock beside it. The wrappers follow the
# release's interface under the crate's feature `release-src`.

option(LARP_RUST_GPU "larp.exe runs titles on the Rust larp-gpu (ffi/larp-gpu-ffi) behind the runtime's tables" ON)
set(LARP_RUST_TOOLCHAIN "1.98.1" CACHE STRING "rustup toolchain for ffi/larp-gpu-ffi")
set(LARP_RUST_JOBS "4" CACHE STRING "cargo jobs for ffi/larp-gpu-ffi")
set(LARP_RUST_SRC "release" CACHE STRING "Rust source ffi/larp-gpu-ffi is built against: release or pinned (ref/src)")
set_property(CACHE LARP_RUST_SRC PROPERTY STRINGS release pinned)

if(LARP_RUST_GPU AND NOT (WIN32 AND MSVC))
  message(STATUS "LARP_RUST_GPU: only for MSVC on Windows; off")
  set(LARP_RUST_GPU OFF)
endif()
if(LARP_RUST_GPU)
  find_program(LARP_CARGO cargo HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{CARGO_HOME}/bin")
  if(NOT LARP_CARGO)
    message(WARNING "LARP_RUST_GPU: cargo not found; larp.exe is built with the C++ GPU layer only")
    set(LARP_RUST_GPU OFF)
  endif()
endif()

if(LARP_RUST_GPU)
  set(LARP_FFI_DIR ${PROJECT_SOURCE_DIR}/ffi/larp-gpu-ffi)
  get_filename_component(LARP_FFI_ROOT "${CMAKE_BINARY_DIR}/.." ABSOLUTE)
  # Where the released source is: -DLARP_RUST_RELEASE_DIR=<checkout>, else the tree's own third_party/larp
  # (the submodule of the public repository, github.com/larpcity/larp at 06c7b857) when it is checked out,
  # else <build root>/rel-src.
  if(EXISTS "${PROJECT_SOURCE_DIR}/third_party/larp/crates/larp-gpu/Cargo.toml")
    set(larp_rust_release_default "${PROJECT_SOURCE_DIR}/third_party/larp")
  else()
    set(larp_rust_release_default "${LARP_FFI_ROOT}/rel-src")
  endif()
  set(LARP_RUST_RELEASE_DIR "${larp_rust_release_default}" CACHE PATH "checkout of the released Rust source (LARP_RUST_SRC=release)")
  if(NOT LARP_RUST_SRC STREQUAL "release" AND NOT LARP_RUST_SRC STREQUAL "pinned")
    message(FATAL_ERROR "LARP_RUST_SRC: `${LARP_RUST_SRC}` is neither release nor pinned")
  endif()
  if(LARP_RUST_SRC STREQUAL "release" AND NOT EXISTS "${LARP_RUST_RELEASE_DIR}/crates/larp-gpu/Cargo.toml")
    message(WARNING "LARP_RUST_SRC=release: no larp-gpu under ${LARP_RUST_RELEASE_DIR}; the pinned ref/src is used")
    set(LARP_RUST_SRC "pinned")
  endif()
  if(LARP_RUST_SRC STREQUAL "release")
    file(TO_CMAKE_PATH "${LARP_RUST_RELEASE_DIR}" LARP_FFI_RELEASE_DIR)
    set(LARP_FFI_MANIFEST_DIR "${LARP_FFI_ROOT}/ffi-manifest-rel")
    set(LARP_FFI_SUFFIX "-rel")
    set(LARP_FFI_FEATURES --features release-src)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${LARP_FFI_DIR}/Cargo.toml)
    file(READ ${LARP_FFI_DIR}/Cargo.toml LARP_FFI_MANIFEST)
    string(REPLACE "path = \"../../ref/src/crates/larp-gpu\"" "path = \"${LARP_FFI_RELEASE_DIR}/crates/larp-gpu\""
           LARP_FFI_MANIFEST_REL "${LARP_FFI_MANIFEST}")
    string(REPLACE "name = \"larp_gpu_ffi\"" "name = \"larp_gpu_ffi\"
path = \"${LARP_FFI_DIR}/src/lib.rs\""
           LARP_FFI_MANIFEST_REL "${LARP_FFI_MANIFEST_REL}")
    if(LARP_FFI_MANIFEST_REL STREQUAL LARP_FFI_MANIFEST)
      message(FATAL_ERROR "LARP_RUST_SRC=release: ffi/larp-gpu-ffi/Cargo.toml no longer has the lines this rewrites")
    endif()
    # Written only when it changed, so cargo is not run again for nothing.
    file(CONFIGURE OUTPUT ${LARP_FFI_MANIFEST_DIR}/Cargo.toml CONTENT "${LARP_FFI_MANIFEST_REL}" @ONLY NEWLINE_STYLE LF)
    # The release's versions; cargo drops the packages this crate does not use.
    if(NOT EXISTS ${LARP_FFI_MANIFEST_DIR}/Cargo.lock)
      file(COPY ${LARP_RUST_RELEASE_DIR}/Cargo.lock DESTINATION ${LARP_FFI_MANIFEST_DIR})
    endif()
  else()
    set(LARP_FFI_MANIFEST_DIR ${LARP_FFI_DIR})
    set(LARP_FFI_SUFFIX "")
    set(LARP_FFI_FEATURES "")
  endif()
  message(STATUS "LARP_RUST_GPU: larp-gpu from the ${LARP_RUST_SRC} source (${LARP_FFI_MANIFEST_DIR}/Cargo.toml)")
  if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    # The crate's C++ with the debug runtime (cc reads CXXFLAGS; the later
    # /MDd replaces its /MD), and the Rust's own msvcrt left to msvcrtd.
    set(LARP_FFI_TARGET_DIR "${LARP_FFI_ROOT}/ffi-target${LARP_FFI_SUFFIX}-mdd")
    set(LARP_FFI_ENV "CXXFLAGS=-MDd" "CFLAGS=-MDd")
    set(LARP_FFI_LINK_OPTIONS "/NODEFAULTLIB:msvcrt")
  else()
    set(LARP_FFI_TARGET_DIR "${LARP_FFI_ROOT}/ffi-target${LARP_FFI_SUFFIX}")
    set(LARP_FFI_ENV "")
    set(LARP_FFI_LINK_OPTIONS "")
  endif()
  # A named build (-DLARP_BUILD=<name>) names the Rust layer too: larp-gpu reads LARP_BUILD when it is
  # compiled (host.rs `build_name`: its window caption and its `larp build` line; `dev` without it). Not the
  # default `cpp-<commit>` name, which would compile larp-gpu again at every commit.
  if(NOT "${LARP_BUILD}" STREQUAL "")
    list(APPEND LARP_FFI_ENV "LARP_BUILD=${LARP_BUILD}")
  endif()
  set(LARP_FFI_LIB "${LARP_FFI_TARGET_DIR}/release/larp_gpu_ffi.lib")
  file(GLOB LARP_FFI_SOURCES CONFIGURE_DEPENDS ${LARP_FFI_DIR}/src/*.rs)

  add_custom_command(OUTPUT ${LARP_FFI_LIB}
    COMMAND ${CMAKE_COMMAND} -E env RUSTUP_TOOLCHAIN=${LARP_RUST_TOOLCHAIN} "CARGO_TARGET_DIR=${LARP_FFI_TARGET_DIR}"
            ${LARP_FFI_ENV}
            ${LARP_CARGO} build --release --offline -j ${LARP_RUST_JOBS}
            --manifest-path ${LARP_FFI_MANIFEST_DIR}/Cargo.toml ${LARP_FFI_FEATURES}
    # cargo leaves an up-to-date library's time alone.
    COMMAND ${CMAKE_COMMAND} -E touch_nocreate ${LARP_FFI_LIB}
    DEPENDS ${LARP_FFI_MANIFEST_DIR}/Cargo.toml ${LARP_FFI_MANIFEST_DIR}/Cargo.lock ${LARP_FFI_SOURCES}
    WORKING_DIRECTORY ${LARP_FFI_DIR}
    COMMENT "cargo: the Rust GPU layer (ffi/larp-gpu-ffi) as a static library"
    USES_TERMINAL VERBATIM)
  add_custom_target(larp_gpu_ffi_build DEPENDS ${LARP_FFI_LIB})

  add_library(larp_gpu_ffi STATIC IMPORTED GLOBAL)
  set_target_properties(larp_gpu_ffi PROPERTIES IMPORTED_LOCATION ${LARP_FFI_LIB})
  add_dependencies(larp_gpu_ffi larp_gpu_ffi_build)
  # What rustc names for the library (`cargo rustc --release -- --print
  # native-static-libs`), and bcrypt/advapi32 for std on other toolchains.
  # The `windows` crates bind D3D12 and DXGI by name, with no import library.
  target_link_libraries(larp_gpu_ffi INTERFACE
    user32 shcore wintrust kernel32 ntdll userenv ws2_32 dbghelp bcrypt advapi32)
  if(LARP_FFI_LINK_OPTIONS)
    target_link_options(larp_gpu_ffi INTERFACE ${LARP_FFI_LINK_OPTIONS})
  endif()

  # The adapter: the runtime's two tables from the Rust functions.
  larp_library(larp_rust_gpu src/ffi/rust_gpu_win.cpp)
  target_link_libraries(larp_rust_gpu PUBLIC larp_hle larp_gpu larp_core larp_gpu_ffi)

  # Links and runs the bridge with no title (tools/rust_gpu_smoke.cpp); not
  # a CTest test, so `ctest` needs no Rust.
  add_executable(rust_gpu_smoke EXCLUDE_FROM_ALL tools/rust_gpu_smoke.cpp)
  target_link_libraries(rust_gpu_smoke PRIVATE larp_rust_gpu)

  # The C++ xapu.dll decoding through the bridge's Opus functions, against a
  # corpus the crate's test writes (tools/apu_smoke.cpp); not a CTest test.
  add_executable(apu_smoke EXCLUDE_FROM_ALL tools/apu_smoke.cpp)
  target_link_libraries(apu_smoke PRIVATE larp_rust_gpu)

  if(TARGET larp)
    target_sources(larp PRIVATE src/ffi/rust_gpu_app.cpp)
    target_compile_definitions(larp PRIVATE LARP_RUST_GPU)
    if(LARP_RUST_SRC STREQUAL "release")
      # The released layer writes the `larp build` line itself (apps/larp/run.cpp).
      target_compile_definitions(larp PRIVATE LARP_RUST_SRC_RELEASE)
    endif()
    target_link_libraries(larp PRIVATE larp_rust_gpu)
    # The Agility SDK runtime the released Rust build runs on (apps/larp/agility.cpp):
    # the program exports D3D12SDKVersion and D3D12SDKPath, and d3d12.dll is loaded at
    # its first use, after `choose_agility` set the version in `main`.
    target_sources(larp PRIVATE apps/larp/agility.cpp)
    target_link_options(larp PRIVATE /DELAYLOAD:d3d12.dll)
    target_link_libraries(larp PRIVATE delayimp)
  endif()
endif()
