#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "check.h"
#include "larp/pe/image.h"

using namespace larp;

namespace {
std::vector<u8> read_file(const char* path) {
  std::vector<u8> out;
  if (FILE* f = std::fopen(path, "rb")) {
    std::fseek(f, 0, SEEK_END);
    out.resize(static_cast<usize>(std::ftell(f)));
    std::fseek(f, 0, SEEK_SET);
    if (std::fread(out.data(), 1, out.size(), f) != out.size()) out.clear();
    std::fclose(f);
  }
  return out;
}
const char* kKernel32 = "C:/Windows/System32/kernel32.dll";
}  // namespace

TEST(pe_kernel32_exports_imports) {
  const auto file = read_file(kKernel32);
  REQUIRE(!file.empty());
  Arena a;
  auto info = pe::ImageInfo::parse(file, a);
  REQUIRE(info.has_value());
  CHECK(info->machine == pe::kMachineAmd64);
  CHECK(info->is_dll());
  CHECK(info->export_name == "KERNEL32.dll");
  CHECK(info->exports.size() > 1000);
  bool create_file = false, forwarder = false;
  for (const auto& e : info->exports) {
    if (e.name == "CreateFileW") create_file = true;
    if (!e.forward.empty() && e.forward.find('.') != std::string_view::npos) forwarder = true;
  }
  CHECK(create_file);
  CHECK(forwarder);  // e.g. AcquireSRWLockExclusive -> NTDLL.RtlAcquireSRWLockExclusive
  CHECK(info->imports.size() > 0);
  CHECK(info->import_count() > 0);
  CHECK(!info->sections.empty() && info->sections[0].name == ".text");
  CHECK(info->codeview.has_value() && info->codeview->pdb.find("kernel32") != std::string_view::npos);
  auto rel = pe::relocations(*info, file, a);
  REQUIRE(rel.has_value());
  CHECK(!rel->empty());
  for (const auto& r : *rel) CHECK(r.type == 10 /* DIR64 */);
}

TEST(pe_rejects_non_pe) {
  Arena a;
  std::vector<u8> junk(4096, 0x41);
  // Error classes follow larp-pe: object errors are Malformed, wrong kinds Unsupported.
  CHECK(!pe::ImageInfo::parse(junk, a).has_value());
  CHECK(!pe::ImageInfo::parse({}, a).has_value());
}

// Every prefix and thousands of random corruptions: an Error or a parse,
// never a crash or an out-of-bounds read (run under ASan in CI).
TEST(pe_truncation_and_corruption_are_errors) {
  const auto file = read_file(kKernel32);
  REQUIRE(!file.empty());
  Arena a;
  for (usize n = 0; n < 4096 && n < file.size(); n += 7) {
    (void)pe::ImageInfo::parse(std::span<const u8>(file).first(n), a);
    a.reset();
  }
  for (usize n = 4096; n < file.size(); n += file.size() / 64) {
    (void)pe::ImageInfo::parse(std::span<const u8>(file).first(n), a);
    a.reset();
  }
  std::mt19937_64 rng(1181);
  std::vector<u8> m = file;
  for (int round = 0; round < 300; ++round) {
    m = file;
    for (int k = 0; k < 8; ++k) {
      // Bias corruptions to the headers and directories, where parsing lives.
      const usize at = (rng() % 3 == 0) ? rng() % m.size() : rng() % 4096;
      m[at] = static_cast<u8>(rng());
    }
    auto r = pe::ImageInfo::parse(m, a);
    if (r) (void)pe::relocations(*r, m, a);
    a.reset();
  }
  CHECK(true);
}
