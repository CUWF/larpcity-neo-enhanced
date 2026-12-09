#include <windows.h>

#include <Zydis/Zydis.h>

#include <cstring>
#include <filesystem>
#include <vector>

#include "check.h"
#include "larp/loader/relocate.h"
#include "larp/loader/tls.h"

using namespace larp;

TEST(tls_patch_rewrites_gs_loads_but_not_rsp) {
  std::vector<u8> code;
  for (u8 reg = 0; reg < 16; ++reg) {
    const u8 load[9] = {0x65, static_cast<u8>(reg >= 8 ? 0x4C : 0x48), 0x8B, static_cast<u8>(((reg & 7) << 3) | 4),
                        0x25, 0x58, 0, 0, 0};
    code.insert(code.end(), load, load + 9);
    code.push_back(0x90);
  }
  // Not a match: REX.B set (0x49), and gs:[0x60].
  const u8 other[] = {0x65, 0x49, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0, 0x65, 0x48, 0x8B, 0x04, 0x25, 0x60, 0, 0, 0};
  code.insert(code.end(), other, other + sizeof other);
  const uptr at = 0x1'4000'1000, thunks = 0x1'4100'0000;
  CHECK(tls::patch(code, at, thunks) == usize{15});  // RSP (4) is left alone
  for (u8 reg = 0; reg < 16; ++reg) {
    const u8* c = code.data() + reg * 10;
    if (reg == 4) {
      CHECK(c[0] == 0x65);
      continue;
    }
    REQUIRE(c[0] == 0xE8);
    i32 rel;
    std::memcpy(&rel, c + 1, 4);
    CHECK(at + reg * 10 + 5 + static_cast<i64>(rel) == thunks + reg * tls::kThunkSize);
    CHECK(c[5] == 0x0F && c[6] == 0x1F && c[7] == 0x40 && c[8] == 0x00);
  }
  CHECK(code[160] == 0x65 && code[169] == 0x65);
}

TEST(tls_thunks_decode_as_load_lea_ret) {
  const auto page = tls::thunk_page(7);
  ZydisDecoder d;
  ZydisDecoderInit(&d, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
  for (usize reg = 0; reg < 16; ++reg) {
    const u8* t = page.data() + reg * tls::kThunkSize;
    ZydisDecodedInstruction i;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    REQUIRE(ZYAN_SUCCESS(ZydisDecoderDecodeFull(&d, t, 32, &i, ops)));
    CHECK(i.mnemonic == ZYDIS_MNEMONIC_MOV && ops[1].mem.segment == ZYDIS_REGISTER_GS && ops[1].mem.disp.value == 0x58);
    const ZydisRegister r = ops[0].reg.value;
    CHECK(ZydisRegisterGetId(r) == static_cast<ZyanI8>(reg));
    usize at = i.length;
    REQUIRE(ZYAN_SUCCESS(ZydisDecoderDecodeFull(&d, t + at, 32 - at, &i, ops)));
    CHECK(i.mnemonic == ZYDIS_MNEMONIC_LEA && ops[0].reg.value == r && ops[1].mem.base == r &&
          ops[1].mem.disp.value == 56);
    at += i.length;
    REQUIRE(ZYAN_SUCCESS(ZydisDecoderDecodeFull(&d, t + at, 32 - at, &i, ops)));
    CHECK(i.mnemonic == ZYDIS_MNEMONIC_RET);
  }
}

TEST(tls_near_block_is_in_rel32_reach) {
  const uptr base = reinterpret_cast<uptr>(GetModuleHandleW(L"kernel32.dll"));
  auto b = tls::near_block(base, 0x100000, 0x3000);
  REQUIRE(b.has_value());
  const i64 dist = static_cast<i64>(reinterpret_cast<uptr>(*b)) - static_cast<i64>(base);
  CHECK(dist > -(i64{1} << 31) && dist < (i64{1} << 31));
  CHECK((*b)[0] == 0 && (*b)[0x2FFF] == 0);
  VirtualFree(*b, 0, MEM_RELEASE);
}

TEST(relocate_move_data_reaims_every_reference) {
  // A private copy, so patching its code touches nothing the process uses.
  namespace fs = std::filesystem;
  const fs::path copy = fs::current_path() / "reloc_test_d3d12.dll";
  std::error_code ec;
  fs::copy_file("C:/Windows/System32/d3d12.dll", copy, fs::copy_options::overwrite_existing, ec);
  REQUIRE(!ec);
  HMODULE h = LoadLibraryExW(copy.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
  REQUIRE(h != nullptr);
  const uptr base = reinterpret_cast<uptr>(h);
  // The first 64-byte piece of a data section that code addresses and that
  // no relocated pointer reaches.
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
  const auto* sec = IMAGE_FIRST_SECTION(nt);
  relocate::Moved m{};
  relocate::Found found;
  bool have = false;
  for (unsigned s = 0; s < nt->FileHeader.NumberOfSections && !have; ++s) {
    if ((sec[s].Characteristics & IMAGE_SCN_MEM_WRITE) == 0 || (sec[s].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
    for (u32 off = 0; off + 64 <= sec[s].Misc.VirtualSize && !have; off += 64) {
      relocate::Moved probe{sec[s].VirtualAddress + off, 64, 256, 0};
      auto r = relocate::search(base, std::span(&probe, 1));
      if (r || r.error().code != relocate::MoveErrc::Sites || r.error().got == 0) continue;
      probe.sites = r.error().got;
      auto ok = relocate::search(base, std::span(&probe, 1));
      if (!ok) continue;
      m = probe;
      found = *ok;
      have = true;
    }
  }
  REQUIRE(have);
  std::vector<u8> before(m.len);
  std::memcpy(before.data(), reinterpret_cast<const void*>(base + m.rva), m.len);
  std::vector<u64> old_targets;
  for (const auto& s : found.sites) {
    i32 disp;
    std::memcpy(&disp, reinterpret_cast<const void*>(base + s.field), 4);
    old_targets.push_back(static_cast<u64>(static_cast<i64>(base + s.field) + disp));  // + insn tail, same before/after
  }
  auto homes = relocate::move_data(base, std::span(&m, 1));
  REQUIRE(homes.has_value());
  REQUIRE(homes->size() == 1);
  const uptr home = (*homes)[0];
  CHECK((home & 63) == (m.rva & 63));
  CHECK(std::memcmp(reinterpret_cast<const void*>(home), before.data(), m.len) == 0);
  CHECK(*reinterpret_cast<const u8*>(home + m.len) == 0);  // room behind: zeroes
  for (usize k = 0; k < found.sites.size(); ++k) {
    i32 disp;
    std::memcpy(&disp, reinterpret_cast<const void*>(base + found.sites[k].field), 4);
    const u64 now = static_cast<u64>(static_cast<i64>(base + found.sites[k].field) + disp);
    CHECK(now - old_targets[k] == home - (base + m.rva));  // same offset, new home
  }
  FreeLibrary(h);
  fs::remove(copy, ec);
}

// larp-loader tls.rs tests at 06c7b857: a thunk out of rel32 reach is an
// error, and nothing of that site is written.
TEST(tls_patch_bails_without_writing_when_thunk_out_of_reach) {
  std::vector<u8> code(16, 0xCC);
  const u8 load[9] = {0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0};
  std::memcpy(code.data(), load, 9);
  const std::vector<u8> before = code;
  const uptr at = 0x0000'7FF6'8000'0000;
  const auto out_of_reach = tls::patch(code, at, 0x0000'01A0'0000'0000);  // |rel| > 2^31
  REQUIRE(!out_of_reach.has_value());
  CHECK(out_of_reach.error().code == Errc::OutOfRange);
  CHECK(code == before);

  const uptr thunks = 0x0000'7FF6'9000'0000;
  const auto in_reach = tls::patch(code, at, thunks);
  REQUIRE(in_reach.has_value());
  CHECK(*in_reach == 1);
  CHECK(code[0] == 0xE8);
  const i32 rel = static_cast<i32>(static_cast<i64>(thunks) - static_cast<i64>(at + 5));
  CHECK(std::memcmp(code.data() + 1, &rel, 4) == 0);
  const u8 nop4[4] = {0x0F, 0x1F, 0x40, 0x00};
  CHECK(std::memcmp(code.data() + 5, nop4, 4) == 0);
}

// larp-loader relocate.rs test at 06c7b857: a relocation block whose size
// runs past the directory is not walked. The block names page 0x2000, so the
// entry an unbounded walk reads at the directory's end is a pointer slot in
// the moved range, whose value points into the range: a false Pointer error.
TEST(relocate_search_stops_at_the_relocation_directory_end) {
  std::vector<u8> bytes(0x3000, 0);
  auto put16 = [&](usize at, u16 v) { std::memcpy(bytes.data() + at, &v, 2); };
  auto put32 = [&](usize at, u32 v) { std::memcpy(bytes.data() + at, &v, 4); };
  bytes[0] = 'M';
  bytes[1] = 'Z';
  const usize pe = 0x80;
  put32(0x3C, static_cast<u32>(pe));
  std::memcpy(bytes.data() + pe, "PE\0\0", 4);
  put16(pe + 6, 1);     // sections
  put16(pe + 20, 112);  // optional header size
  const usize optional = pe + 24;
  put16(optional, 0x20B);
  const usize d = optional + 112 + 8 * 5;
  put32(d, 0x1000);       // relocation directory
  put32(d + 4, 8);        // its size
  put32(0x1000, 0x2000);  // block page
  put32(0x1004, 4096);    // block size: past the directory
  put16(0x1008, 0xA000);  // a DIR64 entry behind the directory
  const uptr base = reinterpret_cast<uptr>(bytes.data());
  const u64 pointer = base + 0x2000;
  std::memcpy(bytes.data() + 0x2000, &pointer, 8);
  const relocate::Moved moved{0x2000, 0x100, 0x100, 0};
  const auto found = relocate::search(base, std::span(&moved, 1));
  CHECK(found.has_value());
}
