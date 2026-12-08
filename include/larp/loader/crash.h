// Names the faulting code when title code crashes (port of larp-loader
// crash.rs).
//
// A vectored handler sees every exception first, so it only prints the
// kinds that end a process (access violations and the like, and
// breakpoints: titles assert with int3, fatal without a debugger) as
// first-chance, since a handler may still take them. What nobody handles,
// of any kind (an uncaught C++ exception too), is reported from the
// unhandled-exception filter (report_unhandled, which the runtime calls
// ahead of the title's own) and appended to the crash log, with the title's
// last debug output, which often states the reason. std::terminate goes to
// the crash log too.
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/base.h"
#include "larp/core/platform.h"

struct _CONTEXT;
struct _EXCEPTION_POINTERS;

namespace larp::crash {

// Frames listed per report.
inline constexpr usize kMaxFrames = 40;

// Also appends every unhandled-exception report and std::terminate to
// `file`, so a crash can be read after the console is gone. Only the first
// call counts.
void log_crashes_to(Path file);

// Appends a failure that is not an exception (the host GPU's) to the crash
// log, with the title's last debug output, and prints it.
void log_crash(std::string_view text);

// Keeps a line of the title's debug output for the next crash report (the
// last 8 are kept).
void note_title_output(std::string_view line);

// Installs the handlers; call once before running title code.
void report_crashes();

// For an unhandled-exception filter: reports the exception that is about to
// end the process, and appends it to the crash log. `info` comes from the
// system, for an exception being dispatched.
void report_unhandled(const _EXCEPTION_POINTERS* info);

// Return addresses of the calling thread's frames for `context`, from its
// instruction up, by the unwind data of each image. Code without unwind
// data (our thunks, leaf functions) is taken to have its return address at
// rsp.
[[nodiscard]] std::vector<u64> unwind(const _CONTEXT& context);

// unwind() for any thread of the process, its stack being low..high; pushes
// no more than kMaxFrames, so it does not allocate when `frames` has that
// capacity (another thread may be suspended holding the heap).
void unwind_into(const _CONTEXT& context, uptr low, uptr high, std::vector<u64>& frames);

// `module+rva`, or the bare address.
[[nodiscard]] std::string locate(uptr address);

namespace detail {

// `clwb m8` (66 [rex] 0f ae /6, a memory operand), which Intel CPUs before
// Ice Lake lack: its length, or nullopt for any other instruction.
[[nodiscard]] std::optional<usize> clwb_len(std::span<const u8, 15> code) noexcept;

// A clwb write-back loop as the title's compilers build it, one cache line
// a pass (`base` and `limit` any registers):
//
//   top: clwb [base]
//        add  base, 0x40
//        cmp  base, limit
//        jbe  top
//
// An exception costs about a microsecond and the title writes back whole
// buffers this way while it loads, so the loop is done in one: clwb has
// nothing to do on the PC, `base` ends past `limit` as the last pass leaves it.
struct ClwbLoop {
  u8 base;
  u8 limit;
  usize len;  // bytes from clwb to the instruction after jbe

  friend constexpr bool operator==(const ClwbLoop&, const ClwbLoop&) = default;
};
[[nodiscard]] std::optional<ClwbLoop> clwb_loop(std::span<const u8> code) noexcept;

// The status flags `cmp a, b` leaves (CF, PF, AF, ZF, SF, OF) as EFLAGS bits.
[[nodiscard]] u32 cmp_flags(u64 a, u64 b) noexcept;
inline constexpr u32 kCmpFlags = 0x8d5;

// UTF-16 as UTF-8, lossy (for module and thread names).
[[nodiscard]] std::string utf8(std::wstring_view wide);

}  // namespace detail

}  // namespace larp::crash
