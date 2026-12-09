#include "larp/loader/crash.h"

#include <windows.h>

#include <intrin.h>

#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <format>
#include <new>
#include <utility>

#include "larp/loader/console_insn.h"
#include "larp/loader/stacks.h"
#include "larp/loader/tls.h"

namespace larp::crash {
namespace {

// The file crash reports are appended to, besides being printed. Set once;
// leaked.
std::atomic<const Path*> g_log{nullptr};
std::terminate_handler g_previous_terminate = nullptr;

// The title's last lines of debug output, kept for crash reports: a ring.
constexpr usize kSaidLines = 8;
SRWLOCK g_said_lock = SRWLOCK_INIT;
std::array<std::string, kSaidLines> g_said;
usize g_said_first = 0;
usize g_said_len = 0;

void eprint(std::string_view text) noexcept {
  std::fwrite(text.data(), 1, text.size(), stderr);
  std::fflush(stderr);
}

// The kept lines, one per report line; nothing if another thread holds them
// (it may be the one that faulted).
std::string title_output() {
  std::string out;
  if (TryAcquireSRWLockExclusive(&g_said_lock) == 0) return out;
  for (usize i = 0; i < g_said_len; ++i) {
    out += "  title said: ";
    out += g_said[(g_said_first + i) % kSaidLines];
    out += '\n';
  }
  ReleaseSRWLockExclusive(&g_said_lock);
  return out;
}

void append_to_log(std::string_view text) {
  const Path* file = g_log.load(std::memory_order_acquire);
  if (file == nullptr) return;
  FILETIME ft{};
  GetSystemTimeAsFileTime(&ft);
  const u64 ticks = (static_cast<u64>(ft.dwHighDateTime) << 32) | static_cast<u64>(ft.dwLowDateTime);
  constexpr u64 kUnixEpoch = 116444736000000000ULL;  // 1970 in 100 ns since 1601
  const u64 now = ticks >= kUnixEpoch ? (ticks - kUnixEpoch) / 10'000'000ULL : 0;
  const HANDLE f = CreateFileW(file->c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return;
  const std::string out =
      std::format("unix time {}, process {}\n{}\n", now, static_cast<u32>(GetCurrentProcessId()), text);
  DWORD written = 0;
  WriteFile(f, out.data(), static_cast<DWORD>(out.size()), &written, nullptr);
  CloseHandle(f);
}

// In place of the Rust panic hook: std::terminate is what ends the process
// on a failure of ours.
void on_terminate() {
  const std::string text = std::format("larp: terminate on thread {}\n{}", thread::current_id(), title_output());
  eprint(text);
  append_to_log(text);
  if (g_previous_terminate != nullptr) g_previous_terminate();
  std::abort();
}

// What the vectored handler reports as it happens.
constexpr DWORD kFatal[6] = {
    EXCEPTION_ACCESS_VIOLATION, EXCEPTION_ILLEGAL_INSTRUCTION, EXCEPTION_PRIV_INSTRUCTION,
    EXCEPTION_INT_DIVIDE_BY_ZERO, EXCEPTION_STACK_OVERFLOW,    EXCEPTION_BREAKPOINT,
};

// The general register numbered `n` as instructions encode it.
DWORD64& gpr(CONTEXT& context, u8 n) noexcept {
  switch (n & 15) {
    case 0: return context.Rax;
    case 1: return context.Rcx;
    case 2: return context.Rdx;
    case 3: return context.Rbx;
    case 4: return context.Rsp;
    case 5: return context.Rbp;
    case 6: return context.Rsi;
    case 7: return context.Rdi;
    case 8: return context.R8;
    case 9: return context.R9;
    case 10: return context.R10;
    case 11: return context.R11;
    case 12: return context.R12;
    case 13: return context.R13;
    case 14: return context.R14;
    default: return context.R15;
  }
}

// SSE4a's extrq/insertq (register forms, the only ones there are) on the
// saved XMM registers; returns the instruction's length. The caller's code
// bytes are readable up to the instruction's end.
std::optional<usize> sse4a(const u8* code, M128A* xmm) noexcept {
  const auto b = [code](usize i) -> u32 { return code[i]; };
  const u32 prefix = b(0);
  u32 rex = 0;
  usize at = 1;
  if ((b(1) & 0xf0) == 0x40) {
    rex = b(1);
    at = 2;
  }
  if (!(prefix == 0x66 || prefix == 0xf2) || b(at) != 0x0f || !(b(at + 1) == 0x78 || b(at + 1) == 0x79)) {
    return std::nullopt;
  }
  const u32 modrm = b(at + 2);
  if ((modrm >> 6) != 3) return std::nullopt;
  const usize dst = ((modrm >> 3) & 7) | ((rex & 4) << 1);
  const usize src = (modrm & 7) | ((rex & 1) << 3);
  const bool immediate = b(at + 1) == 0x78;
  u32 field_len = 0, field_index = 0;
  usize len = 0;
  if (immediate) {
    field_len = b(at + 3);
    field_index = b(at + 4);
    len = at + 5;
  } else {
    // extrq reads its fields from src's low half, insertq from its high.
    const u64 f = prefix == 0x66 ? static_cast<u64>(xmm[src].Low) : static_cast<u64>(xmm[src].High);
    field_len = static_cast<u32>(f & 0xff);
    field_index = static_cast<u32>((f >> 8) & 0xff);
    len = at + 3;
  }
  const u32 n = field_len & 63;
  const u32 at_bit = field_index & 63;
  const u32 bits = n == 0 ? 64 : n;
  const u64 mask = bits == 64 ? ~u64{0} : (u64{1} << bits) - 1;
  if (prefix == 0x66) {
    // extrq: register form takes its fields from src, works on dst.
    if (immediate && ((modrm >> 3) & 7) != 0) return std::nullopt;
    const usize target = immediate ? src : dst;
    xmm[target].Low = (xmm[target].Low >> at_bit) & mask;
  } else {
    const u64 value = (xmm[src].Low & mask) << at_bit;
    xmm[dst].Low = (xmm[dst].Low & ~(mask << at_bit)) | value;
  }
  return len;
}

// Console CPUs are Zen 2: titles use AMD-only instructions Intel CPUs lack.
// Does their job instead: clzero (0f 01 fc) zeroes the 64-byte line at rax;
// monitorx/mwaitx (0f 01 fa/fb) are wait hints, so a spin loop around them
// works with mwaitx as a yield.
bool emulate_amd_only(EXCEPTION_POINTERS* info) noexcept {
  // The system passes valid exception pointers; the faulting instruction's
  // bytes are readable, as the CPU just fetched them.
  const EXCEPTION_RECORD& record = *info->ExceptionRecord;
  CONTEXT& context = *info->ContextRecord;
  if (record.ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION) return false;
  const u8* code = reinterpret_cast<const u8*>(context.Rip);
  u8 head[3];
  std::memcpy(head, code, 3);
  if (head[0] == 0x0f && head[1] == 0x01 && head[2] == 0xfc) {
    std::memset(reinterpret_cast<void*>(context.Rax & ~u64{63}), 0, 64);
  } else if (head[0] == 0x0f && head[1] == 0x01 && head[2] == 0xfa) {
    // nothing to do
  } else if (head[0] == 0x0f && head[1] == 0x01 && head[2] == 0xfb) {
    SwitchToThread();
  } else {
    // Only bytes inside the faulting instruction's page are read: the next
    // page may not be mapped.
    const usize room = 0x1000 - static_cast<usize>(context.Rip & 0xfff);
    u8 bytes[32] = {};
    const usize n = room < sizeof bytes ? room : sizeof bytes;
    std::memcpy(bytes, code, n);
    if (const auto pass = detail::clwb_loop(std::span<const u8>(bytes, n))) {
      // A whole write-back loop in one exception (see clwb_loop).
      const u64 limit = gpr(context, pass->limit);
      DWORD64& base = gpr(context, pass->base);
      base = base <= limit ? base + ((limit - base) / 64 + 1) * 64 : base + 64;
      const u32 flags = detail::cmp_flags(base, limit);
      context.EFlags = (context.EFlags & ~detail::kCmpFlags) | flags;
      context.Rip += pass->len;
      return true;
    }
    if (n >= 15) {
      if (const auto len = detail::clwb_len(std::span<const u8, 15>(bytes, 15))) {
        // A write-back hint: the PC's memory is coherent, so it has nothing to do.
        context.Rip += *len;
        return true;
      }
    }
    const auto len = sse4a(code, context.FltSave.XmmRegisters);
    if (!len) return false;
    context.Rip += *len;
    return true;
  }
  context.Rip += 3;
  return true;
}

// The bytes at `at` as hex, as many as the longest x86 instruction (15),
// but none past the end of `at`'s page: the next page may not be mapped.
// For an instruction the CPU refused, they name it (0f 01 fd is rdpru),
// which the address alone does not. `at`'s page is readable.
std::string instruction_bytes(uptr at) {
  const usize room = 0x1000 - (at & 0xfff);
  const usize n = room < 15 ? room : 15;
  const u8* bytes = reinterpret_cast<const u8*>(at);
  std::string out;
  for (usize i = 0; i < n; ++i) {
    if (i != 0) out += ' ';
    out += std::format("{:02x}", static_cast<u32>(bytes[i]));
  }
  return out;
}

// MSVC's code for a C++ throw, and its magic first parameter.
constexpr DWORD kCppException = 0xE06D7363u;
constexpr uptr kCppMagic = 0x19930520;

// What a C++ throw threw: the decorated name of its type, then its value
// where that names the cause (an integer, e.g. an HRESULT; a standard
// exception's message). `p` are the parameters of a live MSVC throw; nullopt
// where its metadata is missing or its type count is not believable.
std::optional<std::string> thrown(std::span<const uptr> p) {
  if (p.size() < 4 || p[0] != kCppMagic || p[2] == 0 || p[3] == 0) return std::nullopt;
  // A corrupted count must not make the crash handler walk an unbounded
  // array while the process is already failing.
  constexpr uptr kMaxCatchableTypes = 64;
  // The throw's ThrowInfo, its RVAs relative to p[3]: catchable type array
  // at +12 (count, then type RVAs), each type's descriptor at +4, whose
  // decorated name starts at +16; the object is at p[1]. An RVA of 0 is none.
  const auto rva = [](uptr at) -> uptr {
    u32 v = 0;
    std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof v);
    return v;
  };
  const uptr types_rva = rva(p[2] + 12);
  if (types_rva == 0) return std::nullopt;
  const uptr types = p[3] + types_rva;
  const uptr count = rva(types);
  if (count == 0 || count > kMaxCatchableTypes) return std::nullopt;
  const auto name = [&](uptr i) -> std::optional<std::string_view> {
    const uptr catchable = rva(types + 4 + 4 * i);
    if (catchable == 0) return std::nullopt;
    const uptr descriptor = rva(p[3] + catchable + 4);
    if (descriptor == 0) return std::nullopt;
    return std::string_view(reinterpret_cast<const char*>(p[3] + descriptor + 16));
  };
  // The first entry is read only now that the count was checked.
  const std::optional<std::string_view> first = name(0);
  if (!first) return std::nullopt;
  std::string value;
  // int, unsigned, long (HRESULT), unsigned long
  const bool integer = *first == ".H" || *first == ".I" || *first == ".J" || *first == ".K";
  if (integer && p[1] != 0) {
    u32 v = 0;
    std::memcpy(&v, reinterpret_cast<const void*>(p[1]), sizeof v);
    value = std::format(" = {:#010x}", v);
  } else {
    bool standard = false;
    for (uptr i = 0; i < count && !standard; ++i) standard = name(i) == std::string_view(".?AVexception@std@@");
    if (standard && p[1] != 0) {
      // std::exception keeps its message after the table pointer.
      const char* message = nullptr;
      std::memcpy(&message, reinterpret_cast<const void*>(p[1] + sizeof(uptr)), sizeof message);
      if (message != nullptr) value = std::format(": {}", message);
    }
  }
  return std::format("{}{}", *first, value);
}

std::optional<std::string> module_of(uptr address) {
  HMODULE mod = nullptr;
  // Looks up the module containing `address`; no reference taken.
  const BOOL found = GetModuleHandleExW(
      GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
      reinterpret_cast<LPCWSTR>(address), &mod);
  if (found == 0) return std::nullopt;
  wchar_t path[260];
  const DWORD len = GetModuleFileNameW(mod, path, 260);
  const std::wstring_view full(path, len);
  const usize slash = full.rfind(L'\\');
  const std::wstring_view name = slash == std::wstring_view::npos ? full : full.substr(slash + 1);
  return std::format("{}+{:#x}", detail::utf8(name), address - reinterpret_cast<uptr>(mod));
}

// What is at `address`, for an access violation there: nothing, memory
// reserved but never committed, a guard page, or the protection the access
// broke (with the module, for an image's pages). Each points at a different
// cause: a wild pointer, an allocation whose commit failed, a stack
// overrun, a write to code or constants.
std::string memory_at(uptr address) {
  MEMORY_BASIC_INFORMATION info{};
  // Reads the address space's bookkeeping, not `address` itself.
  const SIZE_T n = VirtualQuery(reinterpret_cast<LPCVOID>(address), &info, sizeof info);
  if (n == 0) {
    // Above the process's address space: Windows reports a non-canonical
    // address as all ones.
    return "outside the address space";
  }
  if (info.State == MEM_FREE) return "nothing mapped there";
  if (info.State == MEM_RESERVE) return "reserved, never committed";
  if ((info.Protect & PAGE_GUARD) != 0) return "a guard page";
  std::string protect;
  switch (info.Protect & 0xff) {
    case PAGE_NOACCESS: protect = "no access"; break;
    case PAGE_READONLY: protect = "read-only"; break;
    case PAGE_READWRITE: protect = "read-write"; break;
    case PAGE_WRITECOPY: protect = "copy-on-write"; break;
    case PAGE_EXECUTE: protect = "execute-only"; break;
    case PAGE_EXECUTE_READ: protect = "read-execute"; break;
    case PAGE_EXECUTE_READWRITE: protect = "read-write-execute"; break;
    case PAGE_EXECUTE_WRITECOPY: protect = "copy-on-write, executable"; break;
    default: protect = std::format("protection {:#x}", static_cast<u32>(info.Protect)); break;
  }
  if (info.Type == MEM_IMAGE) {
    if (const auto mod = module_of(address)) return std::format("{}, in {}", protect, *mod);
  }
  return protect;
}

std::string access_violation_detail(const EXCEPTION_RECORD& record) {
  if (record.NumberParameters < 2) {
    return std::format(" (access violation details unavailable: {} exception parameter(s))",
                       static_cast<u32>(record.NumberParameters));
  }
  const ULONG_PTR* p = record.ExceptionInformation;
  const char* kind = p[0] == 0 ? "read" : p[0] == 1 ? "write" : "execute";
  return std::format(" ({} {:#x}: {})", kind, static_cast<u64>(p[1]), memory_at(p[1]));
}

// See report_unhandled.
void report(std::string_view what, const EXCEPTION_POINTERS* info, bool to_file) {
  const char* missing = info == nullptr ? "null exception pointers"
                        : info->ExceptionRecord == nullptr || info->ContextRecord == nullptr
                            ? "exception record or context is null"
                            : nullptr;
  if (missing != nullptr) {
    const std::string text = std::format("larp: {}: {}\n", what, missing);
    eprint(text);
    if (to_file) append_to_log(text);
    return;
  }
  const EXCEPTION_RECORD& record = *info->ExceptionRecord;
  const CONTEXT& context = *info->ContextRecord;
  const DWORD code = record.ExceptionCode;
  const uptr at = reinterpret_cast<uptr>(record.ExceptionAddress);
  const ULONG_PTR* p = record.ExceptionInformation;
  std::string detail_text;
  if (code == EXCEPTION_ACCESS_VIOLATION) {
    detail_text = access_violation_detail(record);
  } else if (code == kCppException && record.NumberParameters >= 4 && p[0] == kCppMagic) {
    // The record has the four parameters of an MSVC throw.
    const auto what_thrown = thrown(std::span<const uptr>(p, EXCEPTION_MAXIMUM_PARAMETERS));
    detail_text = what_thrown ? std::format(" (C++ {} thrown)", *what_thrown)
                              : std::string(" (C++ exception metadata unavailable)");
  } else if (code == EXCEPTION_ILLEGAL_INSTRUCTION || code == EXCEPTION_PRIV_INSTRUCTION) {
    // The CPU refused the instruction at `at`, so it fetched it.
    detail_text = std::format(" (code {})", instruction_bytes(at));
  }
  // Printed line by line (a fault while unwinding must not lose the lines
  // before it), and kept for the file.
  std::string text;
  const auto line = [&text](std::string l) {
    l += '\n';
    eprint(l);
    text += l;
  };
  line(std::format("larp: {} {:#010x} at {}{}", what, static_cast<u32>(code), locate(at), detail_text));
  line(std::format("  rax {:#x} rbx {:#x} rcx {:#x} rdx {:#x} rsi {:#x} rdi {:#x} rsp {:#x} rbp {:#x}",
                   static_cast<u64>(context.Rax), static_cast<u64>(context.Rbx), static_cast<u64>(context.Rcx),
                   static_cast<u64>(context.Rdx), static_cast<u64>(context.Rsi), static_cast<u64>(context.Rdi),
                   static_cast<u64>(context.Rsp), static_cast<u64>(context.Rbp)));
  line(std::format("  r8 {:#x} r9 {:#x} r10 {:#x} r11 {:#x} r12 {:#x} r13 {:#x} r14 {:#x} r15 {:#x}",
                   static_cast<u64>(context.R8), static_cast<u64>(context.R9), static_cast<u64>(context.R10),
                   static_cast<u64>(context.R11), static_cast<u64>(context.R12), static_cast<u64>(context.R13),
                   static_cast<u64>(context.R14), static_cast<u64>(context.R15)));
  {
    const std::vector<u64> frames = unwind(context);
    for (usize i = 0; i < frames.size(); ++i) {
      line(std::format("  #{:<2} {}", i, locate(static_cast<uptr>(frames[i]))));
    }
  }
  // A breakpoint is a title assertion. One of them fires on a pointer read
  // from the thread's static block (the texture-request job's lists at
  // +0x188 to +0x1C8): the words there say how wide the write that spoiled
  // it was.
  if (code == 0x80000003u) {
    if (const auto index = tls::title_tls_index()) {
      // The thread's TLS array pointer, a plain load.
      const uptr array = static_cast<uptr>(__readgsqword(0x58));
      // The array has the title's slot; its block, if the thread has one,
      // is larger than the words read.
      const uptr block = array == 0 ? 0 : *reinterpret_cast<const uptr*>(array + static_cast<uptr>(*index) * 8);
      if (block != 0) {
        std::string words;
        for (uptr offset = 0x180; offset < 0x1D0; offset += 8) {
          if (!words.empty()) words += ' ';
          words += std::format("{:#x}", *reinterpret_cast<const u64*>(block + offset));
        }
        line(std::format("  the title's thread-local block at {:#x}, +0x180 to +0x1c8: {}", block, words));
        // (The Rust's `diagnostics` feature adds tls_watch's line here; that
        // module is not part of this port.)
      }
    }
  }
  if (to_file) {
    const std::string said = title_output();
    eprint(said);
    text += said;
    append_to_log(text);
  }
}

// A write to address 0: how the title kills itself on purpose. Its watchdog
// (hooks.h) writes there 30 s after the frame loop stops.
bool writes_zero(const EXCEPTION_RECORD& record) noexcept {
  return record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2 &&
         record.ExceptionInformation[0] == 1 && record.ExceptionInformation[1] == 0;
}

// `LARP_STACKS_AT_KILL=1`: on the first such write, every other thread's
// stack, to name what the frame loop was stuck in.
bool stacks_at_kill() noexcept {
  static const bool on = [] {
    char value[4] = {};
    const DWORD n = GetEnvironmentVariableA("LARP_STACKS_AT_KILL", value, sizeof value);
    return n == 1 && value[0] == '1';
  }();
  static std::atomic<bool> done{false};
  return on && !done.exchange(true, std::memory_order_relaxed);
}

LONG CALLBACK handler(EXCEPTION_POINTERS* info) {
  if (info == nullptr || info->ExceptionRecord == nullptr || info->ContextRecord == nullptr)
    return EXCEPTION_CONTINUE_SEARCH;
  // An instruction of the console's CPU this one lacks: emulated, the title
  // goes on.
  if (info->ExceptionRecord->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION) {
    // The faulting thread's context, for the exception being dispatched.
    const int r = console_insn::emulate(info->ContextRecord);
    if (r != 0) return static_cast<LONG>(r);
  }
  if (emulate_amd_only(info)) return EXCEPTION_CONTINUE_EXECUTION;
  const DWORD code = info->ExceptionRecord->ExceptionCode;
  for (const DWORD fatal : kFatal) {
    if (fatal == code) {
      report("first-chance exception", info, false);
      if (writes_zero(*info->ExceptionRecord) && stacks_at_kill()) stacks::dump_stacks();
      break;
    }
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI unhandled_filter(EXCEPTION_POINTERS* info) {
  // The system passes the exception being dispatched.
  report_unhandled(info);
  return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

namespace detail {

std::optional<usize> clwb_len(std::span<const u8, 15> code) noexcept {
  const usize at = (code[1] & 0xf0) == 0x40 ? 2 : 1;
  if (code[0] != 0x66 || code[at] != 0x0f || code[at + 1] != 0xae) return std::nullopt;
  const u32 modrm = code[at + 2];
  const u32 mode = modrm >> 6;
  const u32 rm = modrm & 7;
  if (mode == 3 || ((modrm >> 3) & 7) != 6) return std::nullopt;
  usize len = at + 3;
  u32 base = rm;
  if (rm == 4) {
    base = code[len] & 7u;
    len += 1;
  }
  if (mode == 0) {
    if (rm == 5 || (rm == 4 && base == 5)) len += 4;
  } else if (mode == 1) {
    len += 1;
  } else if (mode == 2) {
    len += 4;
  }
  return len;
}

std::optional<ClwbLoop> clwb_loop(std::span<const u8> code) noexcept {
  // clwb [base]: 66 [40|41] 0f ae, ModRM mod 00, reg 6, no SIB or displacement.
  if (code.size() < 2) return std::nullopt;
  u32 rex = 0;
  usize at = 1;
  if (code[1] == 0x40 || code[1] == 0x41) {
    rex = code[1];
    at = 2;
  }
  if (code[0] != 0x66) return std::nullopt;
  if (code.size() < at + 2 || code[at] != 0x0f || code[at + 1] != 0xae) return std::nullopt;
  if (code.size() < at + 3) return std::nullopt;
  const u32 modrm = code[at + 2];
  const u32 rm = modrm & 7;
  if ((modrm >> 6) != 0 || ((modrm >> 3) & 7) != 6 || rm == 4 || rm == 5) return std::nullopt;
  const u32 base = rm | ((rex & 1) << 3);
  // add base, 0x40: REX.W(+B) 83 /0 ib.
  const usize add = at + 3;
  if (code.size() < add + 4) return std::nullopt;
  if (code[add] != (0x48u | (base >> 3)) || code[add + 1] != 0x83 || code[add + 2] != (0xc0u | (base & 7)) ||
      code[add + 3] != 0x40) {
    return std::nullopt;
  }
  // cmp base, limit: REX.W 39 /r with base in r/m.
  const usize cmp = add + 4;
  if (code.size() < cmp + 3) return std::nullopt;
  const u32 cmp_rex = code[cmp];
  const u32 cmp_modrm = code[cmp + 2];
  if (cmp_rex < 0x48 || cmp_rex > 0x4f || code[cmp + 1] != 0x39) return std::nullopt;
  if ((cmp_modrm >> 6) != 3 || ((cmp_modrm & 7) | ((cmp_rex & 1) << 3)) != base) return std::nullopt;
  const u32 limit = ((cmp_modrm >> 3) & 7) | ((cmp_rex & 4) << 1);
  // jbe top.
  const usize jump = cmp + 3;
  const usize len = jump + 2;
  if (code.size() < jump + 1 || code[jump] != 0x76) return std::nullopt;
  if (code.size() < jump + 2) return std::nullopt;
  if (static_cast<i64>(static_cast<i8>(code[jump + 1])) != -static_cast<i64>(len)) return std::nullopt;
  if (limit == base) return std::nullopt;
  return ClwbLoop{static_cast<u8>(base), static_cast<u8>(limit), len};
}

u32 cmp_flags(u64 a, u64 b) noexcept {
  const u64 r = a - b;
  u32 flags = a < b ? 1u : 0u;
  if (std::popcount(static_cast<u8>(r & 0xff)) % 2 == 0) flags |= 1u << 2;
  flags |= static_cast<u32>(((a ^ b ^ r) >> 4) & 1) << 4;
  if (r == 0) flags |= 1u << 6;
  flags |= static_cast<u32>(r >> 63) << 7;
  flags |= static_cast<u32>(((a ^ b) & (a ^ r)) >> 63) << 11;
  return flags;
}

std::optional<std::string> thrown(std::span<const uptr> parameters) { return crash::thrown(parameters); }

std::string access_violation_detail(const _EXCEPTION_RECORD& record) { return crash::access_violation_detail(record); }

bool emulate_amd_only(_EXCEPTION_POINTERS* info) noexcept { return crash::emulate_amd_only(info); }

long handler(_EXCEPTION_POINTERS* info) { return crash::handler(info); }

std::string utf8(std::wstring_view wide) {
  if (wide.empty()) return {};
  const int n =
      WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<usize>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
  return out;
}

}  // namespace detail

void log_crashes_to(Path file) {
  const Path* fresh = new (std::nothrow) Path(std::move(file));
  if (fresh == nullptr) return;
  const Path* expected = nullptr;
  if (!g_log.compare_exchange_strong(expected, fresh, std::memory_order_release, std::memory_order_relaxed)) {
    delete fresh;
    return;
  }
  g_previous_terminate = std::set_terminate(&on_terminate);
}

void log_crash(std::string_view text) {
  const std::string full = std::format("{}\n{}", text, title_output());
  eprint(full);
  append_to_log(full);
}

void note_title_output(std::string_view line) {
  if (line.empty()) return;
  AcquireSRWLockExclusive(&g_said_lock);
  if (g_said_len == kSaidLines) {
    g_said[g_said_first].assign(line);
    g_said_first = (g_said_first + 1) % kSaidLines;
  } else {
    g_said[(g_said_first + g_said_len) % kSaidLines].assign(line);
    ++g_said_len;
  }
  ReleaseSRWLockExclusive(&g_said_lock);
}

void report_crashes() {
  // Registers handlers that only read the exception they are given; the
  // title's own filter, once it sets one, takes the place of ours and calls
  // report_unhandled first.
  AddVectoredExceptionHandler(0, &handler);
  SetUnhandledExceptionFilter(&unhandled_filter);
  // (The Rust's `diagnostics` feature installs tls_watch here; that module
  // is not part of this port.)
}

void report_unhandled(const _EXCEPTION_POINTERS* info) { report("unhandled exception", info, true); }

std::vector<u64> unwind(const _CONTEXT& context) {
  ULONG_PTR low = 0, high = 0;
  GetCurrentThreadStackLimits(&low, &high);
  std::vector<u64> frames;
  frames.reserve(kMaxFrames);
  unwind_into(context, low, high, frames);
  return frames;
}

namespace {

// The frame register of the function `entry` (of `image`) describes: the low
// four bits of the fourth byte of its unwind information; 0 for none.
u8 frame_register_of(DWORD64 image, PRUNTIME_FUNCTION entry) noexcept {
  const u8* info = reinterpret_cast<const u8*>(static_cast<uptr>(image) + entry->UnwindData);
  return info[3] & 0x0F;
}

// The general register an unwind code numbers `n` (0 rax .. 15 r15).
DWORD64* unwind_register(CONTEXT& context, u8 n) noexcept { return &gpr(context, n); }

}  // namespace

void unwind_into(const _CONTEXT& from, uptr low, uptr high, std::vector<u64>& frames) {
  // RtlVirtualUnwind writes the context with 16-byte aligned stores: our
  // copy is aligned whatever the caller's was.
  alignas(16) CONTEXT context = from;
  frames.push_back(context.Rip);
  while (frames.size() < kMaxFrames) {
    // Stop where reading the stack would fault inside this handler.
    const uptr rsp = static_cast<uptr>(context.Rsp);
    if (rsp < low || rsp + 8 > high) break;
    DWORD64 image = 0;
    // Looks up the function table entry covering Rip, if any.
    const PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context.Rip, &image, nullptr);
    if (entry == nullptr) {
      // `rsp` is inside this thread's stack.
      context.Rip = *reinterpret_cast<const u64*>(rsp);
      context.Rsp += 8;
    } else {
      // A function that keeps a frame register is unwound through it:
      // RtlVirtualUnwind reads the stack at that register. Walking a thread
      // that was stopped anywhere, the register can hold anything, and the
      // read faulted inside ntdll. Stop where it does not point into this
      // thread's stack. `entry` is the table entry the lookup gave for
      // `image`; its unwind information lies in that image, the frame
      // register in the low four bits of its fourth byte.
      const u8 frame_register = frame_register_of(image, entry);
      if (frame_register != 0) {
        const uptr value = static_cast<uptr>(*unwind_register(context, frame_register));
        if (value < low || value >= high) break;
      }
      PVOID data = nullptr;
      DWORD64 frame = 0;
      // `entry` belongs to `image`; the context is our copy.
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, entry, &context, &data, &frame, nullptr);
    }
    if (context.Rip == 0) break;
    frames.push_back(context.Rip);
  }
}

void unwind_copy(const _CONTEXT& from, std::span<const u8> copy, usize len, std::vector<u64>& frames) {
  alignas(16) CONTEXT context = from;
  frames.push_back(context.Rip);
  const uptr real_lo = static_cast<uptr>(context.Rsp), buf_lo = reinterpret_cast<uptr>(copy.data());
  const uptr real_hi = real_lo + len, buf_hi = buf_lo + len;
  const auto moved = [&](u64 x) -> u64 { return x >= real_lo && x < real_hi ? x - real_lo + buf_lo : x; };
  const auto move_all = [&](CONTEXT& c) {
    for (DWORD64* r : {&c.Rbx, &c.Rbp, &c.Rsi, &c.Rdi, &c.R12, &c.R13, &c.R14, &c.R15}) *r = moved(*r);
  };
  context.Rsp = buf_lo;
  move_all(context);
  while (frames.size() < kMaxFrames) {
    const uptr rsp = static_cast<uptr>(context.Rsp);
    if (rsp < buf_lo || rsp + 8 > buf_hi) break;
    DWORD64 image = 0;
    const PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(context.Rip, &image, nullptr);
    if (entry == nullptr) {
      // `rsp` is inside the copy.
      std::memcpy(&context.Rip, reinterpret_cast<const void*>(rsp), 8);
      context.Rsp += 8;
    } else {
      const u8 frame_register = frame_register_of(image, entry);
      if (frame_register != 0) {
        if (frame_register == 4) break;  // rsp is no frame register
        DWORD64* const reg = unwind_register(context, frame_register);
        *reg = moved(*reg);
        const uptr at = static_cast<uptr>(*reg);
        if (at < buf_lo || at >= buf_hi) break;
      }
      PVOID data = nullptr;
      DWORD64 frame = 0;
      // `entry` belongs to `image`; the context is our copy and its stack
      // registers point into `copy`, whose zeros after `len` take reads past
      // the frames copied.
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, entry, &context, &data, &frame, nullptr);
      move_all(context);
    }
    if (context.Rip == 0) break;
    frames.push_back(context.Rip);
  }
}

std::string locate(uptr address) {
  if (auto mod = module_of(address)) return std::move(*mod);
  return std::format("{:#x}", address);
}

}  // namespace larp::crash
