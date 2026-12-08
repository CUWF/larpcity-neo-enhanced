// pe_inspect <file>: the parsed image as stable text (design §9.2: compared
// against the Rust `inspect` output and dumpbin).
#include <cstdio>
#include <vector>

#include "larp/pe/image.h"

using namespace larp;

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: pe_inspect <file>\n");
    return 2;
  }
  std::vector<u8> file;
  if (FILE* f = std::fopen(argv[1], "rb")) {
    std::fseek(f, 0, SEEK_END);
    file.resize(static_cast<usize>(std::ftell(f)));
    std::fseek(f, 0, SEEK_SET);
    if (std::fread(file.data(), 1, file.size(), f) != file.size()) return 1;
    std::fclose(f);
  } else {
    std::fprintf(stderr, "cannot open %s\n", argv[1]);
    return 1;
  }
  Arena a;
  auto info = pe::ImageInfo::parse(file, a);
  if (!info) {
    auto t = errc_text(info.error().code);
    std::fprintf(stderr, "parse failed: %.*s\n", static_cast<int>(t.size()), t.data());
    return 1;
  }
  std::printf("image_base %llx entry %x size %x headers %x subsystem %u dll %d\n",
              static_cast<unsigned long long>(info->image_base), info->entry_rva, info->size_of_image,
              info->size_of_headers, info->subsystem, info->is_dll() ? 1 : 0);
  for (const auto& s : info->sections)
    std::printf("section %-8.*s rva %08x vsize %08x raw %08x rawsize %08x chars %08x\n", static_cast<int>(s.name.size()),
                s.name.data(), s.rva, s.virtual_size, s.file_offset, s.file_size, s.characteristics);
  for (const auto& m : info->imports) {
    std::printf("import%s %.*s (%zu)\n", m.delay ? "-delay" : "", static_cast<int>(m.dll.size()), m.dll.data(),
                m.entries.size());
    for (const auto& e : m.entries) {
      if (e.symbol.by_ordinal)
        std::printf("  iat %08x ordinal %u\n", e.iat_rva, e.symbol.ordinal);
      else
        std::printf("  iat %08x hint %4x %.*s\n", e.iat_rva, e.symbol.ordinal, static_cast<int>(e.symbol.name.size()),
                    e.symbol.name.data());
    }
  }
  std::printf("exports %zu name %.*s\n", info->exports.size(), static_cast<int>(info->export_name.size()),
              info->export_name.data());
  for (const auto& e : info->exports)
    std::printf("  ordinal %u rva %08x %.*s%s%.*s\n", e.ordinal, e.rva, static_cast<int>(e.name.size()), e.name.data(),
                e.forward.empty() ? "" : " -> ", static_cast<int>(e.forward.size()), e.forward.data());
  if (info->tls)
    std::printf("tls raw %llx-%llx index %llx callbacks %zu\n", static_cast<unsigned long long>(info->tls->raw_start),
                static_cast<unsigned long long>(info->tls->raw_end),
                static_cast<unsigned long long>(info->tls->index_va), info->tls->callback_vas.size());
  if (info->codeview)
    std::printf("codeview age %u pdb %.*s\n", info->codeview->age, static_cast<int>(info->codeview->pdb.size()),
                info->codeview->pdb.data());
  auto rel = pe::relocations(*info, file, a);
  if (rel) std::printf("relocations %zu\n", rel->size());
  return 0;
}
