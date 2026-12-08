// larp loader: turn a title's image into a DLL the Windows loader maps but
// does not run (port of crates/larp-loader prepare.rs; design §10.2 file 10).
// Pure byte manipulation: testable on any host, and byte-equal to Rust.
#pragma once

#include <string>
#include <vector>

#include "larp/core/arena.h"
#include "larp/core/hash.h"
#include "larp/pe/image.h"

namespace larp::loader {

struct PreparedImage {
  pe::ImageInfo info;            // parsed from the ORIGINAL bytes (views into `original` and the arena)
  std::vector<u8> bytes;         // the patched copy for the Windows loader
  std::array<u8, 32> original_hash;  // BLAKE3 of the original bytes

  // "larp-image-<first 16 hex of the hash>.dll": unique per original build.
  [[nodiscard]] std::string file_name() const;
};

// The changes:
//  - IMAGE_FILE_DLL set, entry point cleared: mapped like a DLL, nothing called;
//  - import directory pointed at its empty terminator (size 20) and the
//    bound-import directory cleared: larp binds the original slots itself;
//  - TLS callback pointer cleared (static TLS still allocated; callbacks run
//    when larp calls them), and that field's DIR64 relocation made a no-op so
//    the 0 survives a rebase;
//  - FORCE_INTEGRITY cleared, checksum zeroed.
// `original` and `arena` must outlive the result's `info`.
[[nodiscard]] Result<PreparedImage> prepare(std::span<const u8> original, Arena& arena) noexcept;

}  // namespace larp::loader
