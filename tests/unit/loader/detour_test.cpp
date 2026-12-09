// Detours on small functions we build in executable pages and then call.
#include <windows.h>

#include <atomic>
#include <cstring>

#include "check.h"
#include "larp/loader/detour.h"

using namespace larp;

namespace {

using Fn = u64 (*)(u64);

struct Code {
  u8* p = static_cast<u8*>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
  ~Code() { VirtualFree(p, 0, MEM_RELEASE); }
  Fn put(usize at, std::initializer_list<u8> b) {
    std::copy(b.begin(), b.end(), p + at);
    FlushInstructionCache(GetCurrentProcess(), p + at, b.size());
    return reinterpret_cast<Fn>(p + at);
  }
};

std::atomic<uptr> g_original{0};
u64 hook_times_ten(u64 x) { return reinterpret_cast<Fn>(g_original.load())(x) * 10; }
u64 hook_minus_one(u64 x) { return x - 1; }

}  // namespace

TEST(detour_keeps_the_original_callable) {
  Code c;
  // lea rax, [rcx+1]; add rax, 2; ret   -> x + 3
  const u8 entry[] = {0x48, 0x8D, 0x41, 0x01, 0x48, 0x83, 0xC0, 0x02};
  Fn f = c.put(0, {0x48, 0x8D, 0x41, 0x01, 0x48, 0x83, 0xC0, 0x02, 0xC3});
  CHECK(f(4) == 7);
  REQUIRE(detour::detour(reinterpret_cast<uptr>(f), entry, {}, reinterpret_cast<uptr>(&hook_times_ten), g_original)
              .has_value());
  CHECK(f(4) == 70);  // hook((original 4 + 3) * 10)
  CHECK(reinterpret_cast<Fn>(g_original.load())(1) == 4);
  CHECK(c.p[0] == 0xE9 && c.p[5] == 0xCC && c.p[7] == 0xCC && c.p[8] == 0xC3);
  // The bytes are no longer the ones named: a second detour is refused.
  std::atomic<uptr> again{0};
  auto r = detour::detour(reinterpret_cast<uptr>(f), entry, {}, reinterpret_cast<uptr>(&hook_times_ten), again);
  CHECK(!r && r.error().code == detour::Errc::OtherCode);
}

TEST(detour_reaims_rip_relative_operands) {
  Code c;
  const u64 k = 0x1234'5678'9ABC'DEF0;
  std::memcpy(c.p + 0x800, &k, 8);
  // mov rax, [rip + (0x800 - 7)]; ret
  const i32 disp = 0x800 - 7;
  u8 entry[7] = {0x48, 0x8B, 0x05};
  std::memcpy(entry + 3, &disp, 4);
  std::memcpy(c.p, entry, 7);
  c.p[7] = 0xC3;
  Fn f = reinterpret_cast<Fn>(c.p);
  CHECK(f(0) == k);
  std::atomic<uptr> original{0};
  const usize rip[] = {3};
  REQUIRE(detour::detour(reinterpret_cast<uptr>(f), entry, rip, reinterpret_cast<uptr>(&hook_minus_one), original)
              .has_value());
  CHECK(f(100) == 99);
  CHECK(reinterpret_cast<Fn>(original.load())(0) == k);  // the copy reads the same constant
  // A displacement field that runs past the displaced bytes is refused.
  const usize bad[] = {5};
  auto r = detour::detour(reinterpret_cast<uptr>(c.p) + 0x100, entry, bad, 0, original);
  CHECK(!r && r.error().code == detour::Errc::Displacement);
}

TEST(detour_replace_call_site_call_stub_and_patch) {
  Code c;
  // replace: f(x) = x + 3 becomes hook_minus_one.
  const u8 entry[] = {0x48, 0x8D, 0x41, 0x01, 0x48, 0x83, 0xC0, 0x02};
  Fn f = c.put(0, {0x48, 0x8D, 0x41, 0x01, 0x48, 0x83, 0xC0, 0x02, 0xC3});
  REQUIRE(detour::replace(reinterpret_cast<uptr>(f), entry, reinterpret_cast<uptr>(&hook_minus_one)).has_value());
  CHECK(f(10) == 9);
  // call_site: g calls h (x + 3) at 0x80; aim that call at hook_minus_one.
  Fn h = c.put(0x40, {0x48, 0x8D, 0x41, 0x03, 0xC3});
  // sub rsp, 28h; call h; add rsp, 28h; ret
  c.put(0x80, {0x48, 0x83, 0xEC, 0x28, 0xE8, 0, 0, 0, 0, 0x48, 0x83, 0xC4, 0x28, 0xC3});
  const i32 to_h = static_cast<i32>(reinterpret_cast<u8*>(h) - (c.p + 0x89));
  std::memcpy(c.p + 0x85, &to_h, 4);
  Fn g = reinterpret_cast<Fn>(c.p + 0x80);
  CHECK(g(10) == 13);
  u8 old_call[5];
  std::memcpy(old_call, c.p + 0x84, 5);
  REQUIRE(detour::call_site(reinterpret_cast<uptr>(c.p + 0x84), std::span<const u8, 5>(old_call),
                            reinterpret_cast<uptr>(&hook_minus_one))
              .has_value());
  CHECK(g(10) == 9);
  // call_stub: mov eax, 1; ret  ->  the stub `mov eax, 42; ret` runs instead.
  const u8 mov1[] = {0xB8, 0x01, 0, 0, 0};
  Fn k = c.put(0x100, {0xB8, 0x01, 0, 0, 0, 0xC3});
  CHECK(static_cast<u32>(k(0)) == 1);
  const u8 stub[] = {0xB8, 42, 0, 0, 0, 0xC3};
  REQUIRE(detour::call_stub(reinterpret_cast<uptr>(k), mov1, stub).has_value());
  CHECK(static_cast<u32>(k(0)) == 42);
  // patch: the wrong old bytes are refused, the right ones written.
  Fn m = c.put(0x140, {0xB8, 0x07, 0, 0, 0, 0xC3});
  const u8 wrong[] = {0xB8, 0x08, 0, 0, 0}, now[] = {0xB8, 0x09, 0, 0, 0}, right[] = {0xB8, 0x07, 0, 0, 0};
  CHECK(!detour::patch(reinterpret_cast<uptr>(m), wrong, now));
  REQUIRE(detour::patch(reinterpret_cast<uptr>(m), right, now).has_value());
  CHECK(static_cast<u32>(m(0)) == 9);
  CHECK(detour::near_data(reinterpret_cast<uptr>(c.p), 4096).has_value());
}

// larp-loader detour.rs test at 06c7b857: when the function's bytes cannot be
// made writable, `original` is untouched and the detour fails on the target.
// A read-only view of a section: reading succeeds, PAGE_EXECUTE_READWRITE is
// refused.
TEST(detour_failed_target_protect_leaves_original_unchanged) {
  const u8 stub[5] = {0x90, 0x90, 0x90, 0x90, 0x90};
  const HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 0x1000, nullptr);
  REQUIRE(mapping != nullptr);
  void* const rw = MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 0x1000);
  REQUIRE(rw != nullptr);
  std::memcpy(rw, stub, sizeof stub);
  UnmapViewOfFile(rw);
  void* const ro = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0x1000);
  REQUIRE(ro != nullptr);
  const uptr target = reinterpret_cast<uptr>(ro);
  std::atomic<uptr> original{0};
  const auto r = detour::detour(target, stub, {}, reinterpret_cast<uptr>(&hook_minus_one), original);
  REQUIRE(!r.has_value());
  CHECK(r.error().code == detour::Errc::Protect);
  CHECK(r.error().at == target);
  CHECK(original.load() == 0);
  CHECK(std::memcmp(ro, stub, sizeof stub) == 0);
  UnmapViewOfFile(ro);
  CloseHandle(mapping);
}
