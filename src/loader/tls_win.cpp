#include <windows.h>

#include <atomic>
#include <cstring>

#include "larp/loader/tls.h"
#include "larp/pe/image.h"

namespace larp::tls {
namespace {

constexpr u32 kScnMemExecute = 0x20000000u;
constexpr usize kTls64AddressOfIndex = 16;
std::atomic<u32> g_title_index{~u32{0}};

}  // namespace

std::optional<u32> title_tls_index() noexcept {
  const u32 i = g_title_index.load(std::memory_order_relaxed);
  if (i == ~u32{0}) return std::nullopt;
  return i;
}

Result<usize> patch(std::span<u8> code, uptr at, uptr thunks) noexcept {
  usize count = 0;
  usize i = 0;
  while (i + kLoadLen <= code.size()) {
    const u8* c = code.data() + i;
    const u8 rex = c[1];
    const usize reg = static_cast<usize>((c[3] >> 3) & 7) | ((rex & 4) != 0 ? 8 : 0);
    if (c[0] == 0x65 && (rex == 0x48 || rex == 0x4C) && c[2] == 0x8B && (c[3] & 0xC7) == 0x04 && c[4] == 0x25 &&
        c[5] == 0x58 && c[6] == 0 && c[7] == 0 && c[8] == 0 && reg != 4) {
      const i64 rel = static_cast<i64>(thunks + reg * kThunkSize) - static_cast<i64>(at + i + 5);
      if (rel < INT32_MIN || rel > INT32_MAX) return err(Errc::OutOfRange);  // "TLS thunk out of rel32 reach"
      const i32 rel32 = static_cast<i32>(rel);
      code[i] = 0xE8;
      std::memcpy(code.data() + i + 1, &rel32, 4);
      const u8 nop4[4] = {0x0F, 0x1F, 0x40, 0x00};
      std::memcpy(code.data() + i + 5, nop4, 4);
      ++count;
      i += kLoadLen;
    } else {
      ++i;
    }
  }
  return count;
}

std::array<u8, 16 * kThunkSize> thunk_page(u32 index) noexcept {
  std::array<u8, 16 * kThunkSize> page{};
  const u32 disp = index * 8;
  for (u8 reg = 0; reg < 16; ++reg) {
    const u8 r = reg >> 3, low = reg & 7;
    u8* o = page.data() + usize{reg} * kThunkSize;
    usize n = 0;
    const u8 load[9] = {0x65, static_cast<u8>(0x48 | (r << 2)), 0x8B, static_cast<u8>((low << 3) | 4),
                        0x25, 0x58, 0, 0, 0};
    std::memcpy(o, load, 9);
    n = 9;
    o[n++] = static_cast<u8>(0x48 | (r << 2) | r);
    o[n++] = 0x8D;
    o[n++] = static_cast<u8>(0x80 | (low << 3) | low);
    if (low == 4) o[n++] = 0x24;  // SIB: [r12 + disp32]
    std::memcpy(o + n, &disp, 4);
    n += 4;
    o[n] = 0xC3;
  }
  return page;
}

Result<u8*> near_block(uptr base, usize size, usize len) noexcept {
  constexpr usize kGranule = 0x10000;
  // The search spans 1 GiB each side, so every call site stays in reach.
  if (size >= (usize{1} << 30)) return err(Errc::Policy);
  auto round_up = [](usize v) { return (v + kGranule - 1) / kGranule * kGranule; };
  const usize above = round_up(base + size);
  const usize below_step = round_up(len);
  for (usize k = 0; k < (usize{1} << 14); ++k) {
    const usize down = below_step + k * kGranule;
    const uptr hints[2] = {base >= down ? base - down : 0, above + k * kGranule};
    const bool have[2] = {base >= down, true};
    for (int h = 0; h < 2; ++h) {
      if (!have[h]) continue;
      void* p = VirtualAlloc(reinterpret_cast<void*>(hints[h]), len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
      if (p != nullptr) return static_cast<u8*>(p);
    }
  }
  return err(Errc::OutOfMemory);
}

Result<usize> redirect(uptr base, const pe::ImageInfo& info) noexcept {
  if (!info.tls) return usize{0};
  // The OS relocated the index pointer and wrote the index.
  u32* index_at;
  std::memcpy(&index_at, reinterpret_cast<const void*>(base + info.tls->directory_rva + kTls64AddressOfIndex),
              sizeof index_at);
  const u32 index = *index_at;
  g_title_index.store(index, std::memory_order_relaxed);
  if (index == 0) return usize{0};
  LARP_TRY_LET(block, near_block(base, info.size_of_image, 4096));
  const auto page = thunk_page(index);
  std::memcpy(block, page.data(), page.size());
  DWORD old = 0;
  if (VirtualProtect(block, 4096, PAGE_EXECUTE_READ, &old) == 0)
    return err(Errc::Platform, static_cast<i32>(GetLastError()));
  // The block now holds executable code; flush it before the first call.
  FlushInstructionCache(GetCurrentProcess(), block, 4096);
  const uptr thunks = reinterpret_cast<uptr>(block);
  usize patched = 0;
  for (const auto& s : info.sections) {
    if ((s.characteristics & kScnMemExecute) == 0) continue;
    void* start = reinterpret_cast<void*>(base + s.rva);
    const usize len = s.virtual_size;
    if (VirtualProtect(start, len, PAGE_EXECUTE_READWRITE, &old) == 0)
      return err(Errc::Platform, static_cast<i32>(GetLastError()));
    const Result<usize> here = patch(std::span<u8>(static_cast<u8*>(start), len), base + s.rva, thunks);
    VirtualProtect(start, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), start, len);
    if (!here) return std::unexpected(here.error());
    patched += *here;
  }
  *index_at = 0;  // .data is writable
  return patched;
}

}  // namespace larp::tls
