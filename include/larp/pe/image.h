// larp pe: PE32+ image parsing (design §10.2 file 7; replaces crates/larp-pe).
// Pure and bounds-checked: every read of the file goes through a checked
// reader, so a malformed or hostile image yields an Error, never UB. All
// views point into `file` or into the caller's arena.
#pragma once

#include <array>
#include <optional>
#include <span>
#include <string_view>

#include "larp/core/arena.h"
#include "larp/core/base.h"

namespace larp::pe {

inline constexpr u16 kMachineAmd64 = 0x8664;

enum DirIndex : u32 {
  kDirExport = 0,
  kDirImport = 1,
  kDirResource = 2,
  kDirException = 3,
  kDirSecurity = 4,
  kDirBaseReloc = 5,
  kDirDebug = 6,
  kDirTls = 9,
  kDirLoadConfig = 10,
  kDirIat = 12,
  kDirDelayImport = 13,
};

struct DataDir {
  u32 rva = 0, size = 0;
};

struct Section {
  std::string_view name;
  u32 rva, virtual_size, file_offset, file_size, characteristics;
};

struct ImportSymbol {
  bool by_ordinal;
  u16 ordinal;  // by ordinal: the ordinal; by name: the hint
  std::string_view name;
};

struct ImportEntry {
  ImportSymbol symbol;
  u32 iat_rva;  // where the loader writes the address
};

struct ImportModule {
  std::string_view dll;
  std::span<const ImportEntry> entries;
  bool delay;
};

struct Export {
  std::string_view name;  // empty: by ordinal only
  u32 ordinal;
  u32 rva;
  std::string_view forward;  // non-empty: a forwarder ("dll.symbol")
};

struct Tls {
  u32 directory_rva;
  u64 raw_start, raw_end, index_va, callbacks_va;
  u32 zero_fill;
  u32 characteristics;
  std::span<const u64> callback_vas;
};

struct CodeView {
  std::array<u8, 16> guid;
  u32 age;
  std::string_view pdb;
};

struct Reloc {
  u32 rva;
  u8 type;  // IMAGE_REL_BASED_*
};

struct ImageInfo {
  u16 machine = 0;
  u64 image_base = 0;
  u32 entry_rva = 0, size_of_image = 0, size_of_headers = 0, section_alignment = 0, file_alignment = 0;
  u16 characteristics = 0, dll_characteristics = 0, subsystem = 0;
  u64 stack_reserve = 0, stack_commit = 0;
  std::array<DataDir, 16> dirs{};
  std::span<const Section> sections;
  std::span<const ImportModule> imports;  // regular first, then delay-load
  std::span<const Export> exports;
  std::string_view export_name;
  std::optional<Tls> tls;
  std::optional<CodeView> codeview;

  [[nodiscard]] static Result<ImageInfo> parse(std::span<const u8> file, Arena& arena) noexcept;

  [[nodiscard]] bool is_dll() const noexcept { return (characteristics & 0x2000) != 0; }
  [[nodiscard]] std::optional<u32> rva_to_file_offset(u32 rva) const noexcept;
  [[nodiscard]] const Section* section_of(u32 rva) const noexcept;
  [[nodiscard]] usize import_count() const noexcept;
  [[nodiscard]] u64 va(u32 rva) const noexcept { return image_base + rva; }
};

// Base relocations (separate: large, and only the loader needs them).
[[nodiscard]] Result<std::span<const Reloc>> relocations(const ImageInfo& info, std::span<const u8> file,
                                                         Arena& arena) noexcept;

}  // namespace larp::pe
