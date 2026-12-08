// `xmem.dll`: console memory, served from host memory (port of larp-hle
// modules/xmem.rs).
#include "larp/hle/modules/xmem.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include <windows.h>

#include <psapi.h>

#include "larp/core/log.h"
#include "larp/gpu/console.h"
#include "larp/hle/gpu_hooks.h"
#include "larp/hle/host.h"
#include "larp/hle/runtime.h"
#include "larp/loader/crash.h"

namespace larp::hle::xmem {

namespace {

constexpr usize kMiB = usize{1} << 20;

// Standard memory the title has handed to the system.
std::atomic<usize> g_transferred{0};

// Console additions to the host's flags.
// 2 MiB pages; the host reads this bit as large pages, which need a privilege.
constexpr u32 kPages2M = 0x2000'0000;
// With kPages2M: 64 KiB pages; the host reads it as AWE memory.
constexpr u32 kPages64KBit = 0x40'0000;
constexpr u32 kPages64K = kPages2M | kPages64KBit;
// The host's protection constants and `PAGE_GUARD`. Above them the console
// adds GPU access bits (0x800-0x40000). Write-combining and uncached are
// dropped too: our GPU side reads this memory through the CPU.
constexpr u32 kHostProtection = 0x1ff;
// XMem flags of memory both processors reach: all of ours.
constexpr u64 kGraphics = 3;
// XMem flag bit of 32-bit graphics memory.
constexpr u64 kAddress32Bit = 4;
// With `MEM_RELEASE`: joins placeholders that lie side by side.
constexpr u32 kCoalescePlaceholders = 0x1;

// `XMemAlloc` attributes: alignment as log2 (5 bits at 24, 4 bytes and up
// from 2), then the memory type, then bit 33: a 32-bit address.
constexpr u64 kAlignmentShift = 24;
constexpr u64 kAlloc32Bit = u64{1} << 33;
// Our block header: the block's size and alignment, just below the pointer
// handed out.
constexpr usize kHeader = 2 * sizeof(usize);

constexpr usize kPage = usize{64} << 10;
// Page numbers count 4 KiB frames, so a 64 KiB page's is a multiple of 16:
// the title keeps them as 21-bit `number >> 4` and rebuilds them with `<< 4`.
constexpr usize kFrames = kPage >> 12;
// The most a view grows to by joining its neighbours (map_joined).
constexpr usize kViewMost = 64 * kPage;

// The placeholder calls live in kernelbase.dll only (no import library of the
// classic set has them): taken from the host at first use.
void* virtual_alloc2(void* base, usize size, u32 kind, u32 protect, MEM_EXTENDED_PARAMETER* parameters, u32 count) {
  return LARP_HLE_HOST("kernelbase.dll", "VirtualAlloc2",
                       void*(HANDLE, void*, usize, u32, u32, MEM_EXTENDED_PARAMETER*, u32))(
      GetCurrentProcess(), base, size, kind, protect, parameters, count);
}
void* map_view3(HANDLE section, void* base, u64 offset, usize size, u32 kind, u32 protect) {
  return LARP_HLE_HOST("kernelbase.dll", "MapViewOfFile3",
                       void*(HANDLE, HANDLE, void*, u64, usize, u32, u32, MEM_EXTENDED_PARAMETER*, u32))(
      section, GetCurrentProcess(), base, offset, size, kind, protect, nullptr, 0);
}
i32 unmap_view2(void* base, u32 flags) {
  return LARP_HLE_HOST("kernelbase.dll", "UnmapViewOfFile2", i32(HANDLE, void*, u32))(GetCurrentProcess(), base, flags);
}

std::string hex(u64 v) {
  char b[24];
  std::snprintf(b, sizeof b, "%#llx", static_cast<unsigned long long>(v));
  return b;
}

std::string last_error_text(u32 code) {
  char b[48];
  std::snprintf(b, sizeof b, "os error %u", code);
  return b;
}

// Which places of a section (64 KiB each, in order) hold a page, a bit each,
// and where the search for a free one starts.
struct Places {
  std::vector<u64> taken;
  usize next = 0;
};

// A section, and which of its pages are committed (a bit each, in order;
// all of them from the start in a section committed whole): once committed
// through any view, a page is committed for all. Then its bytes, which of
// its places hold a page, and whether it is the alias pool's: a view of such
// a section is not committed when it is mapped.
struct Section {
  HANDLE handle;
  std::unique_ptr<std::atomic<u64>[]> committed;
  usize size;
  std::mutex places_mu;
  Places places;
  bool pool;

  Section(HANDLE h, usize n, bool whole, usize bytes, bool is_pool)
      : handle(h), committed(new std::atomic<u64>[(n + 63) / 64]), size(bytes), pool(is_pool) {
    for (usize i = 0; i < (n + 63) / 64; ++i) committed[i].store(whole ? ~u64{0} : 0, std::memory_order_relaxed);
  }
  // Our handle; views keep the section alive on their own.
  ~Section() { CloseHandle(handle); }

  // Takes a place for a page: `wanted` if it is in the section and free,
  // else the first free one. There is one for every page of the allocation,
  // and none is given back.
  usize take(std::optional<usize> wanted) {
    const usize n = size / kPage;
    std::lock_guard lock(places_mu);
    if (places.taken.empty()) places.taken.assign((n + 63) / 64, 0);
    const auto free_at = [&](usize i) { return (places.taken[i / 64] >> (i % 64) & 1) == 0; };
    usize at;
    if (wanted && *wanted < n && free_at(*wanted)) {
      at = *wanted;
    } else {
      while (places.next < n && !free_at(places.next)) ++places.next;
      at = std::min(places.next, n == 0 ? 0 : n - 1);
    }
    places.taken[at / 64] |= u64{1} << (at % 64);
    return at;
  }
};

// Where a page lives, or what a view starts with: a section and a page index
// in it.
struct Slice {
  std::shared_ptr<Section> section;
  usize index = 0;
};

// A page the title holds: its section, and its place in it once it has one.
struct Page {
  std::shared_ptr<Section> section;
  std::optional<usize> place;
};

struct Physical {
  // Page numbers are opaque to titles; 0 stays unused.
  usize next_page = 0x10'0000;
  std::unordered_map<usize, Page> pages;
  // The title's reservations that take physical pages, by base: their length.
  std::map<usize, usize> reservations;
  // Mapped views by address: their length and what they show.
  std::map<usize, std::pair<usize, Slice>> views;
  // The placeholders known to cover exactly a range (`map` needs no split there).
  detail::Placeholders placeholders;

  // Where `page` lives. A page gets its place in its section the first time
  // it is asked for: `wanted` if that place is free, else the first free
  // one, so that memory consecutive for the title is consecutive in the
  // section.
  std::optional<Slice> slice(usize page, std::optional<usize> wanted) {
    const auto it = pages.find(page);
    if (it == pages.end()) return std::nullopt;
    Page& p = it->second;
    if (!p.place) p.place = p.section->take(wanted);
    return Slice{p.section, *p.place};
  }

  // Where `page` lives, if it has a place yet.
  std::optional<Slice> placed(usize page) const {
    const auto it = pages.find(page);
    if (it == pages.end() || !it->second.place) return std::nullopt;
    return Slice{it->second.section, *it->second.place};
  }

  // The place that keeps a page mapped at `address` in the order of the
  // addresses: its distance in pages from the start of the reservation it
  // is mapped into.
  std::optional<usize> wanted(usize address) const {
    auto it = reservations.upper_bound(address);
    if (it == reservations.begin()) return std::nullopt;
    --it;
    if (address < it->first + it->second) return (address - it->first) / kPage;
    return std::nullopt;
  }

  // The view holding `at`, if any.
  std::map<usize, std::pair<usize, Slice>>::const_iterator view_holding(usize at) const {
    auto it = views.upper_bound(at);
    if (it == views.begin()) return views.end();
    --it;
    return it->first + it->second.first > at ? it : views.end();
  }
};

std::mutex g_physical_mu;
Physical& physical_state() {
  static Physical* p = new Physical;  // used by title threads until exit
  return *p;
}

// larp_gpu::title_memory_remapping's guard.
class Remapping {
 public:
  Remapping(usize at, usize len) noexcept : at_(at), len_(len) {
    if (auto f = gpu_hooks().title_memory_remapping) f(at, len);
  }
  ~Remapping() {
    if (auto f = gpu_hooks().title_memory_remapping_done) f(at_, len_);
  }
  Remapping(const Remapping&) = delete;
  Remapping& operator=(const Remapping&) = delete;

 private:
  usize at_, len_;
};

void told_remapped(usize at, usize len) {
  if (auto f = gpu_hooks().title_memory_remapped) f(at, len);
}
void told_view_again(usize at, usize len) {
  if (auto f = gpu_hooks().title_memory_view_again) f(at, len);
}
void told_reserved(usize base, usize len, u32 kind, u64 flags, u32 protect, bool title_placed) {
  if (auto f = gpu_hooks().regions_reserved) f(base, len, kind, flags, protect, title_placed);
}

// The allocation and free routines the title's exe exports as
// `__XMemAllocationHooks__`: XMemAlloc and XMemFree call them, for the
// title's own calls and its middleware's; the `...Default` exports do not.
struct Hooks {
  uptr alloc = 0, free = 0;
};
Hooks hooks() {
  // 0: not looked up yet; 1: none.
  static std::atomic<uptr> g_at{0};
  uptr at = g_at.load(std::memory_order_acquire);
  if (at == 0) {
    // Looked up once the title is mapped, which is before it runs.
    const std::optional<uptr> base = runtime::main_image();
    if (!base) return {};
    const FARPROC found = GetProcAddress(reinterpret_cast<HMODULE>(*base), "__XMemAllocationHooks__");
    uptr want = found ? reinterpret_cast<uptr>(found) : 1;
    uptr none = 0;
    if (g_at.compare_exchange_strong(none, want, std::memory_order_acq_rel)) {
      LARP_LOG(Debug, "larp_hle::modules::xmem", "xmem allocation hooks: looked up", log_arg("found", want != 1));
      at = want;
    } else {
      at = none;
    }
  }
  if (at == 1) return {};
  Hooks h;
  std::memcpy(&h, reinterpret_cast<const void*>(at), sizeof h);  // the export is two routine pointers
  return h;
}

using AllocRoutine = void* (*)(usize, u64);
using FreeRoutine = void (*)(void*, u64);

// The count of pages the title asks for its alias pool, 0 when not known.
std::atomic<usize> g_alias_pool_pages{0};
// Pages of the alias pool committed for an access of title memory there.
std::atomic<u64> g_alias_pool_touched{0};

LONG CALLBACK alias_pool_touched(EXCEPTION_POINTERS* info) {
  const EXCEPTION_RECORD& r = *info->ExceptionRecord;
  if (r.ExceptionCode != static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION) || r.NumberParameters < 2 ||
      r.ExceptionInformation[0] > 1)
    return EXCEPTION_CONTINUE_SEARCH;
  const uptr at = r.ExceptionInformation[1];
  // Whether the page is the pool's is read from the host's own record of
  // it, with no lock (see the Rust for why a reserved page of a mapped view,
  // outside a change of mapping, is a page of the pool). The state test also
  // keeps a committed page, whatever protection another part of the layer
  // set on it, from being committed again read-write.
  const uptr page = at & ~uptr{0xFFF};
  MEMORY_BASIC_INFORMATION mbi{};
  const bool known = VirtualQuery(reinterpret_cast<const void*>(page), &mbi, sizeof mbi) != 0;
  if (!known || mbi.Type != MEM_MAPPED || mbi.State != MEM_RESERVE) return EXCEPTION_CONTINUE_SEARCH;
  if (VirtualAlloc(reinterpret_cast<void*>(page), 0x1000, MEM_COMMIT, PAGE_READWRITE) == nullptr)
    return EXCEPTION_CONTINUE_SEARCH;
  const u64 n = g_alias_pool_touched.fetch_add(1, std::memory_order_relaxed) + 1;
  if (n <= 8 || std::has_single_bit(n)) {
    LARP_LOG_RATE(Warn, 64, 0, "larp_hle::modules::xmem", "alias pool: the title accessed its memory, the page committed",
                  log_arg("n", n), log_arg("at", hex(at)),
                  log_arg("code", hex(reinterpret_cast<uptr>(r.ExceptionAddress))),
                  log_arg("write", r.ExceptionInformation[0] == 1));
  }
  return EXCEPTION_CONTINUE_EXECUTION;
}

bool same(const std::shared_ptr<Section>& a, const std::shared_ptr<Section>& b) { return a.get() == b.get(); }

// Whether every page of `pages` is shown at `base` on, page after page, by
// the views mapped now: mapping them there again changes nothing.
bool shown_already(const Physical& physical, usize base, const usize* pages, usize n) {
  for (usize k = 0; k < n; ++k) {
    const usize at = base + k * kPage;
    const std::optional<Slice> want = physical.placed(pages[k]);
    if (!want) return false;
    const auto it = physical.view_holding(at);
    if (it == physical.views.end()) return false;
    const Slice& slice = it->second.second;
    if (!same(slice.section, want->section) || slice.index + (at - it->first) / kPage != want->index) return false;
  }
  return true;
}

std::string commit_limit_message(usize len, u32 error, const PERFORMANCE_INFORMATION* info) {
  std::string message = "larp: Windows commit limit reached while committing " + std::to_string(len) +
                        " bytes of physical pages: " + last_error_text(error) + ".\n";
  if (info) {
    const usize committed = info->CommitTotal * info->PageSize / kMiB;
    const usize limit = info->CommitLimit * info->PageSize / kMiB;
    message += "System commit: " + std::to_string(committed) + " MiB of " + std::to_string(limit) + " MiB in use.\n";
  }
  message += "Close other applications or increase the Windows paging file size, then retry.\n";
  return message;
}

// Commits the section pages a view shows, `slice` and those after it (once
// per page, whichever view: a page committed through one view is committed
// in the section, for all).
bool commit(usize base, usize len, const Slice& slice) {
  const usize first = slice.index, past = slice.index + (len + kPage - 1) / kPage;
  if (slice.section->pool) return true;
  auto& committed = slice.section->committed;
  bool all = true;
  for (usize i = first; i < past && all; ++i)
    all = (committed[i / 64].load(std::memory_order_acquire) >> (i % 64) & 1) != 0;
  if (all) return true;
  if (VirtualAlloc(reinterpret_cast<void*>(base), len, MEM_COMMIT, PAGE_READWRITE) != nullptr) {
    for (usize i = first; i < past; ++i) committed[i / 64].fetch_or(u64{1} << (i % 64), std::memory_order_release);
    return true;
  }
  const u32 error = GetLastError();
  if (error == ERROR_COMMITMENT_LIMIT) {
    PERFORMANCE_INFORMATION info{};
    info.cb = sizeof info;
    const bool queried = K32GetPerformanceInfo(&info, info.cb) != 0;
    crash::log_crash(commit_limit_message(len, error, queried ? &info : nullptr));
  } else {
    LARP_LOG(Warn, "larp_hle::modules::xmem", "physical pages: committing failed", log_arg("len", len),
             log_arg("error", last_error_text(error)));
  }
  return false;
}

bool unmap_view(usize at) {
  return unmap_view2(reinterpret_cast<void*>(at), MEM_PRESERVE_PLACEHOLDER) != 0;
}

// Joins the placeholders `[base, base + len)` lies over into one of exactly
// that range: its first and last page are split out of the placeholders
// that hold them, which makes the range's ends placeholder ends, and those
// between are joined. Whether it is one now.
bool join(Physical& physical, usize base, usize len) {
  if (physical.placeholders.exact(base, len)) return true;
  for (const usize edge : {base, base + len - kPage}) {
    // Splits a placeholder around one page (failing harmlessly when the
    // page is the whole placeholder); acts only on placeholders.
    if (VirtualFree(reinterpret_cast<void*>(edge), kPage, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) != 0)
      physical.placeholders.split(edge, kPage);
  }
  // Joins placeholders that lie side by side over exactly the range; fails
  // and changes nothing otherwise.
  const bool joined = VirtualFree(reinterpret_cast<void*>(base), len, MEM_RELEASE | kCoalescePlaceholders) != 0;
  if (joined) physical.placeholders.one(base, len);
  return joined;
}

// Maps `slice` and the slices after it over `[base, base + len)`, which must
// lie in one placeholder. `fresh` (start, end) is the part of the range that
// shows the title something new; the rest showed the same pages a moment
// ago in a view taken away for this one, and the GPU side is told nothing of
// it but the view.
bool map(Physical& physical, usize base, usize len, const Slice& slice, std::pair<usize, usize> fresh) {
  // Maps the section in place of the placeholder that is exactly the range;
  // changes nothing where there is none.
  const auto replace = [&]() -> usize {
    return reinterpret_cast<usize>(map_view3(slice.section->handle, reinterpret_cast<void*>(base),
                                             u64{slice.index} * kPage, len, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE));
  };
  // Where the range is known to be exactly one placeholder, a split would
  // fail and change nothing: the view is mapped without one. If that fails
  // the belief was wrong; it is forgotten and the mapping goes on as it
  // would have: split, map.
  usize view = 0;
  if (physical.placeholders.exact(base, len)) {
    view = replace();
    if (view != base) physical.placeholders.forget(base, len);
  }
  if (view != base) {
    // Splits the placeholder around the range (failing harmlessly when the
    // range is the whole placeholder or lies over several).
    if (VirtualFree(reinterpret_cast<void*>(base), len, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) != 0)
      physical.placeholders.split(base, len);
    view = replace();
  }
  // A range of several pages may lie over several placeholders: they are
  // joined into one, which the view replaces.
  if (view != base && len > kPage && join(physical, base, len)) view = replace();
  // Still not: page by page, each inside the placeholder that holds it.
  if (view != base && len > kPage) {
    for (usize k = 0; k < len / kPage; ++k) {
      if (!map(physical, base + k * kPage, kPage, Slice{slice.section, slice.index + k}, fresh)) return false;
    }
    return true;
  }
  if (view != base) {
    LARP_LOG(Warn, "larp_hle::modules::xmem", "physical pages: mapping failed", log_arg("address", hex(base)),
             log_arg("len", len), log_arg("error", last_error_text(GetLastError())));
    return false;
  }
  // A view now: no placeholder there.
  physical.placeholders.forget(base, len);
  if (!commit(base, len, slice)) {
    if (unmap_view(base)) physical.placeholders.one(base, len);
    return false;
  }
  // New contents, read-write: the GPU side's copies no longer guard it.
  const usize from = std::clamp(fresh.first, base, base + len), to = std::clamp(fresh.second, base, base + len);
  if (from < to) told_remapped(from, to - from);
  // What the range shows now: what the GPU side reads in place, and the
  // addresses that show the same bytes.
  if (auto f = gpu_hooks().title_memory_view)
    f(base, len, reinterpret_cast<uptr>(slice.section->handle), u64{slice.index} * kPage);
  physical.views[base] = {len, slice};
  return true;
}

// Takes the whole view at `at` away, to be mapped again at once as part of
// a longer one: what it shows does not change, and the GPU side is told so.
void lift(Physical& physical, usize at) {
  const auto it = physical.views.find(at);
  if (it == physical.views.end()) return;
  const usize size = it->second.first;
  physical.views.erase(it);
  told_view_again(at, size);
  if (unmap_view(at)) physical.placeholders.one(at, size);
}

// `map`, after joining the view to its neighbours: where the view that ends
// at `base` shows the places just before `slice`'s in the same section, or
// the view that starts at the range's end those just after, that view is
// taken away and one view is mapped over both, up to kViewMost. So the views
// follow the places whatever the order the title maps its pages in.
bool map_joined(Physical& physical, usize base, usize len, Slice slice) {
  const std::pair<usize, usize> fresh{base, base + len};
  usize joined = 0;
  if (auto it = physical.views.lower_bound(base); it != physical.views.begin()) {
    --it;
    const usize at = it->first, size = it->second.first;
    const Slice s = it->second.second;
    if (at + size == base && size + len <= kViewMost && same(s.section, slice.section) &&
        s.index + size / kPage == slice.index) {
      lift(physical, at);
      base = at;
      len += size;
      slice = s;
      ++joined;
    }
  }
  if (const auto it = physical.views.find(base + len); it != physical.views.end()) {
    const usize size = it->second.first;
    const Slice& s = it->second.second;
    if (size + len <= kViewMost && same(s.section, slice.section) && s.index == slice.index + len / kPage) {
      lift(physical, base + len);
      len += size;
      ++joined;
    }
  }
  // One placeholder under the view to be: `map` then maps at once.
  if (joined > 0) (void)join(physical, base, len);
  return map(physical, base, len, slice, fresh);
}

// The bytes a mapping of `[from, to)` changes with the neighbours map_joined
// may join: the view ending at `from` and the one starting at `to`, where
// they could still grow.
std::pair<usize, usize> joins(const Physical& physical, usize from, usize to) {
  std::pair<usize, usize> reach{from, to};
  if (auto it = physical.views.lower_bound(from); it != physical.views.begin()) {
    --it;
    if (it->first + it->second.first == from && it->second.first < kViewMost) reach.first = it->first;
  }
  if (const auto it = physical.views.find(to); it != physical.views.end() && it->second.first < kViewMost)
    reach.second = to + it->second.first;
  return reach;
}

// Start and end of the bytes whose mapping `unmap(physical, base, len)` and
// mapping `[base, base + len)` again change: the range, and the whole of the
// views reaching out of it.
std::pair<usize, usize> reach(const Physical& physical, usize base, usize len) {
  const usize end = base + len < base ? ~usize{0} : base + len;
  if (len == 0) return {base, end};  // `unmap` changes nothing
  std::pair<usize, usize> r{base, end};
  if (const auto it = physical.view_holding(base); it != physical.views.end())
    r = {it->first, std::max(end, it->first + it->second.first)};
  // The last view starting inside (views do not overlap).
  if (auto it = physical.views.lower_bound(end); it != physical.views.begin()) {
    --it;
    if (it->first > base) r.second = std::max(r.second, it->first + it->second.first);
  }
  return r;
}

// Returns `[base, base + len)` to placeholders; views reaching past it are
// mapped again outside it.
void unmap(Physical& physical, usize base, usize len) {
  if (len == 0) return;
  const usize end = base + len;
  // Views do not overlap: the one holding `base`, then those starting inside.
  std::vector<usize> hit;
  if (const auto it = physical.view_holding(base); it != physical.views.end()) hit.push_back(it->first);
  for (auto it = physical.views.upper_bound(base); it != physical.views.end() && it->first < end; ++it)
    hit.push_back(it->first);
  for (const usize at : hit) {
    const auto it = physical.views.find(at);
    if (it == physical.views.end()) continue;
    const usize size = it->second.first;
    const Slice slice = it->second.second;
    physical.views.erase(it);
    // The part that goes shows nothing from here on; the rest is mapped
    // again below at the same addresses and shows what it showed: the GPU
    // side gives up its guards there and is told nothing else.
    const usize gone = std::max(at, base), gone_end = std::min(at + size, end);
    told_remapped(gone, gone_end - gone);
    if (at < gone) told_view_again(at, gone - at);
    if (gone_end < at + size) told_view_again(gone_end, at + size - gone_end);
    // A placeholder of exactly the view's range (what is mapped again of it
    // below splits it).
    if (unmap_view(at)) physical.placeholders.one(at, size);
    if (at < base) (void)map(physical, at, base - at, slice, {at, at});
    if (at + size > end)
      (void)map(physical, end, at + size - end, Slice{slice.section, slice.index + (end - at) / kPage}, {end, end});
  }
}

}  // namespace

namespace detail {

std::pair<usize, usize> address_range(u64 flags) noexcept {
  // The low 4 GiB for 32-bit memory; else from 4 GiB (kept for 32-bit
  // requests, which the title's big pools would otherwise crowd out) up to
  // 46 down to 40 bits from the field at bit 12, or 40 bits without one: the
  // console keeps title memory there, and its ray-tracing structures must be.
  if (flags & kAddress32Bit) return {0, usize{0xFFFF'FFFF}};
  const u64 field = flags >> 12 & 7;
  const u64 bits = field == 0 ? 40 : 47 - field;
  return {usize{1} << 32, (usize{1} << bits) - 1};
}

bool layout(usize size, u64 attributes, usize* block, usize* align) noexcept {
  // An alignment of at least 16 leaves room for the header.
  const usize a = usize{1} << std::max<u64>(attributes >> kAlignmentShift & 0x1f, 4);
  if (size > ~usize{0} - a) return false;
  // As Rust's Layout: the size rounded up to the alignment must fit isize.
  if (size + a > (usize{1} << 63) - a) return false;
  *block = size + a;
  *align = a;
  return true;
}

bool Placeholders::exact(usize base, usize len) const {
  const auto it = known.find(base);
  return it != known.end() && it->second == len;
}

void Placeholders::forget(usize base, usize len) {
  const usize end = base + len;
  if (auto it = known.lower_bound(base); it != known.begin()) {
    --it;
    if (it->first + it->second > base) known.erase(it);
  }
  known.erase(known.lower_bound(base), known.lower_bound(end));
}

void Placeholders::one(usize base, usize len) {
  forget(base, len);
  known[base] = len;
}

void Placeholders::split(usize base, usize len) {
  const usize end = base + len;
  std::optional<std::pair<usize, usize>> holder;
  if (auto it = known.upper_bound(base); it != known.begin()) {
    --it;
    if (it->first + it->second >= end) holder = {it->first, it->first + it->second};
  }
  one(base, len);
  if (holder) {
    if (holder->first < base) known[holder->first] = base - holder->first;
    if (holder->second > end) known[end] = holder->second - end;
  }
}

bool mapped_pages(usize from, usize to, std::vector<std::pair<usize, std::pair<usize, usize>>>& out) {
  std::unique_lock lock(g_physical_mu, std::try_to_lock);
  if (!lock.owns_lock()) return false;
  const Physical& physical = physical_state();
  usize first = from;
  if (const auto it = physical.view_holding(from); it != physical.views.end()) first = it->first;
  for (auto it = physical.views.lower_bound(first); it != physical.views.end() && it->first < to; ++it) {
    const usize base = it->first, len = it->second.first;
    const Slice& slice = it->second.second;
    const usize section = reinterpret_cast<usize>(slice.section.get());
    usize at = base < from ? base + (from - base + kPage - 1) / kPage * kPage : base;
    for (; at < std::min(base + len, to); at += kPage)
      out.push_back({at, {section, slice.index + (at - base) / kPage}});
  }
  return true;
}

}  // namespace detail

void* XMemVirtualAlloc(void* base, usize size, u32 kind, u64 flags, u32 protect) {
  const u32 asked_kind = kind, asked_protect = protect;
  const auto [lowest, highest] = detail::address_range(flags);
  MEM_ADDRESS_REQUIREMENTS requirements{};
  requirements.LowestStartingAddress = reinterpret_cast<void*>(lowest);
  requirements.HighestEndingAddress = reinterpret_cast<void*>(highest);
  requirements.Alignment = (kind & (kPages2M | kPages64KBit)) == kPages2M ? 2 * kMiB : 0;
  protect = (protect & kHostProtection) == 0 ? PAGE_NOACCESS : protect & kHostProtection;
  // A reservation of 64 KiB pages takes physical pages later
  // (XMemMapPhysicalPages); on the host only a placeholder can.
  // shortcut: committing part of such a reservation later would fail (the
  // title's calls never do); replace that part of the placeholder then.
  const bool placeholder = (kind & kPages64K) == kPages64K && (kind & MEM_COMMIT) == 0;
  if (placeholder) {
    if (kind & MEM_REPLACE_PLACEHOLDER) {
      // Part of a placeholder the title split: it stays one.
      told_reserved(reinterpret_cast<usize>(base), size, asked_kind, flags, asked_protect, true);
      return base;
    }
    protect = PAGE_NOACCESS;
  }
  kind &= ~(kPages2M | kPages64KBit);
  // The write-combined heap is committed as the title allocates from it
  // (the GPU layer's wcdemand), where its allocator's entries are hooked.
  bool on_demand = false;
  if (base == nullptr)
    if (auto f = gpu_hooks().wcdemand_on_demand) on_demand = f(asked_kind, flags, asked_protect);
  if (on_demand) kind &= ~u32{MEM_COMMIT};
  if (placeholder) kind |= MEM_RESERVE | MEM_RESERVE_PLACEHOLDER;
  MEM_EXTENDED_PARAMETER parameter{};
  parameter.Type = MemExtendedParameterAddressRequirements;
  parameter.Pointer = &requirements;
  // Address requirements apply to reservations at an address of our choice.
  const bool constrained = base == nullptr;
  if (constrained) {
    kind |= MEM_RESERVE;
    // The GPU side copies only the pages the title wrote since its last
    // copy; placeholders cannot be watched (their physical-page views are
    // copied whole).
    if ((kind & MEM_RESERVE_PLACEHOLDER) == 0) kind |= MEM_WRITE_WATCH;
  }
  void* const at = virtual_alloc2(base, size, kind, protect, constrained ? &parameter : nullptr, constrained ? 1 : 0);
  if (base == nullptr) {
    LARP_LOG(Debug, "larp_hle::modules::xmem", "XMemVirtualAlloc: placed by the host", log_arg("size", size),
             log_arg("kind", hex(kind)), log_arg("flags", hex(flags)), log_arg("at", hex(reinterpret_cast<uptr>(at))));
  }
  if (at != nullptr) told_reserved(reinterpret_cast<usize>(at), size, asked_kind, flags, asked_protect, base != nullptr);
  if (on_demand && at != nullptr)
    if (auto f = gpu_hooks().wcdemand_reserved) f(reinterpret_cast<usize>(at), size, protect);
  // What physical pages are mapped into, for their places (Physical::wanted).
  if ((kind & MEM_RESERVE_PLACEHOLDER) != 0 && at != nullptr) {
    std::lock_guard lock(g_physical_mu);
    physical_state().reservations[reinterpret_cast<usize>(at)] = size;
  }
  return at;
}

// shortcut: every committed page reports graphics memory and no tag, since
// all of it is GPU-reachable here; remember the flags of XMemVirtualAlloc
// regions if a title tells CPU-only memory apart.
i32 XMemVirtualQuery(void* process, const void* address, BasicInformation* out) {
  static_assert(sizeof(MEMORY_BASIC_INFORMATION) == sizeof out->host);
  if (VirtualQueryEx(process, address, reinterpret_cast<MEMORY_BASIC_INFORMATION*>(out),
                     sizeof(MEMORY_BASIC_INFORMATION)) == 0)
    return 0;
  MEMORY_BASIC_INFORMATION host;
  std::memcpy(&host, out->host, sizeof host);
  out->flags = host.State == MEM_COMMIT ? kGraphics : 0;
  out->tag_code = 0;
  std::memset(out->tag, 0, sizeof out->tag);
  return 1;
}

void* XMemAlloc(usize size, u64 attributes) {
  const uptr hook = hooks().alloc;
  if (hook == 0) return XMemAllocDefault(size, attributes);
  return reinterpret_cast<AllocRoutine>(hook)(size, attributes);
}

void XMemFree(void* address, u64 attributes) {
  const uptr hook = hooks().free;
  if (hook == 0) return XMemFreeDefault(address, attributes);
  reinterpret_cast<FreeRoutine>(hook)(address, attributes);
}

void* XMemAllocDefault(usize size, u64 attributes) {
  if (attributes & kAlloc32Bit)
    return XMemVirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, kGraphics | kAddress32Bit, PAGE_READWRITE);
  usize block_size = 0, align = 0;
  if (!detail::layout(size, attributes, &block_size, &align)) return nullptr;
  // shortcut: the host heap's addresses lie above 2^40, unlike the
  // console's; nothing seen builds ray-tracing structures in this memory.
  u8* const block = static_cast<u8*>(_aligned_malloc(block_size, align));
  if (block == nullptr) return nullptr;
  // The block holds the alignment (at least the header) and then `size` bytes.
  u8* const user = block + align;
  const usize header[2] = {block_size, align};
  std::memcpy(user - kHeader, header, sizeof header);
  return user;
}

void XMemFreeDefault(void* address, u64 attributes) {
  if (address == nullptr) return;
  if (attributes & kAlloc32Bit) {
    VirtualFree(address, 0, MEM_RELEASE);
    return;
  }
  u8* const user = static_cast<u8*>(address);
  usize header[2];
  std::memcpy(header, user - kHeader, sizeof header);
  _aligned_free(user - header[1]);
}

i32 XMemIsToolsMemAvailable() { return 0; }

void alias_pool_pages(usize count) {
  g_alias_pool_pages.store(count, std::memory_order_relaxed);
  static std::once_flag once;
  std::call_once(once, [] { AddVectoredExceptionHandler(1, &alias_pool_touched); });
}

i32 XMemAllocatePhysicalPages(u64 flags, usize* count, usize* pages) {
  if (count == nullptr || pages == nullptr) return 0;
  const usize n = *count;
  if (n == 0 || n > ~usize{0} / kPage) return 0;
  const usize size = n * kPage;
  // A pagefile-backed section of `size` bytes, committed whole. On Windows
  // it is charged to the commit limit at once, and the title asks for
  // several GiB at a time, which a busy host may not have (errors 1450,
  // 1455): then a reserved section, its pages committed when first mapped.
  const auto make = [&](u32 kind) {
    return CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | kind, static_cast<u32>(u64{size} >> 32),
                              static_cast<u32>(size), nullptr);
  };
  const bool pool = n == g_alias_pool_pages.load(std::memory_order_relaxed);
  HANDLE handle = pool ? make(SEC_RESERVE) : make(SEC_COMMIT);
  const bool whole = !pool && handle != nullptr;
  if (!whole && !pool) {
    LARP_LOG(Warn, "larp_hle::modules::xmem",
             "physical pages: a section could not be committed whole, made reserved with its pages committed as they "
             "are mapped",
             log_arg("n", n), log_arg("error", last_error_text(GetLastError())));
    handle = make(SEC_RESERVE);
  }
  if (handle == nullptr) {
    LARP_LOG(Warn, "larp_hle::modules::xmem", "XMemAllocatePhysicalPages: failed", log_arg("n", n),
             log_arg("error", last_error_text(GetLastError())));
    *count = 0;
    return 0;
  }
  LARP_LOG(Debug, "larp_hle::modules::xmem", "XMemAllocatePhysicalPages: allocated", log_arg("n", n),
           log_arg("flags", hex(flags)));
  // Every page of a section committed whole is committed.
  const auto section = std::make_shared<Section>(handle, n, whole, size, pool);
  std::lock_guard lock(g_physical_mu);
  Physical& physical = physical_state();
  const usize first = physical.next_page;
  physical.next_page += n * kFrames;
  for (usize index = 0; index < n; ++index) {
    const usize number = first + index * kFrames;
    physical.pages[number] = Page{section, std::nullopt};
    pages[index] = number;
  }
  return 1;
}

i32 XMemFreePhysicalPages(usize n, const usize* pages) {
  if (pages == nullptr) return 0;
  std::lock_guard lock(g_physical_mu);
  Physical& physical = physical_state();
  for (usize i = 0; i < n; ++i) physical.pages.erase(pages[i]);
  return 1;
}

void* XMemMapPhysicalPages(void* address, usize n, const usize* pages) {
  const usize base = reinterpret_cast<usize>(address);
  std::lock_guard lock(g_physical_mu);
  Physical& physical = physical_state();
  // Pages already shown where the title maps them are left as they are:
  // they show the same bytes, and nothing is told to the GPU side either.
  if (pages != nullptr && n > 0 && shown_already(physical, base, pages, n)) return address;
  // Until the pages are mapped again: `unmap` takes whole views away and
  // maps what stays of them again, and a mapped view is a reservation until
  // it is committed. A read of title memory in place must not fall into
  // that gap (the GPU layer's title_memory_remapping); the table is held
  // across that wait, as in the Rust.
  std::pair<usize, usize> r = reach(physical, base, n * kPage);
  if (pages != nullptr) r = joins(physical, r.first, r.second);
  const Remapping changing(r.first, r.second - r.first);
  unmap(physical, base, n * kPage);
  if (pages == nullptr) return address;
  // Pages mapped for the first time take their places by their addresses.
  const std::optional<usize> wanted = physical.wanted(base);
  for (usize k = 0; k < n; ++k) (void)physical.slice(pages[k], wanted ? std::optional<usize>(*wanted + k) : std::nullopt);
  usize i = 0;
  while (i < n) {
    const std::optional<Slice> first = physical.placed(pages[i]);
    if (!first) {
      LARP_LOG(Warn, "larp_hle::modules::xmem", "XMemMapPhysicalPages: unknown page", log_arg("page", pages[i]));
      return nullptr;
    }
    // One view per run of consecutive slices of one section.
    usize run = 1;
    while (i + run < n) {
      const std::optional<Slice> s = physical.placed(pages[i + run]);
      if (!s || !same(s->section, first->section) || s->index != first->index + run) break;
      ++run;
    }
    if (!map_joined(physical, base + i * kPage, run * kPage, *first)) return nullptr;
    i += run;
  }
  return address;
}

i32 XMemMapPhysicalPagesScatter(void* const* addresses, usize n, const usize* pages) {
  if (addresses == nullptr) return 0;
  // Addresses that follow one another and are all mapped or all cleared go
  // to XMemMapPhysicalPages as one run: one view for the pages that also
  // follow one another in their section, one call to take a run away.
  const auto address = [&](usize i) { return reinterpret_cast<usize>(addresses[i]); };
  const auto clear = [&](usize i) { return pages == nullptr || pages[i] == 0; };
  // Pages shown already where the title maps them stay out of the runs.
  std::vector<bool> shown(n);
  {
    std::lock_guard lock(g_physical_mu);
    const Physical& physical = physical_state();
    for (usize i = 0; i < n; ++i) shown[i] = !clear(i) && shown_already(physical, address(i), pages + i, 1);
  }
  usize i = 0;
  while (i < n) {
    if (shown[i]) {
      ++i;
      continue;
    }
    usize run = 1;
    while (i + run < n && !shown[i + run] && address(i + run) == address(i) + run * kPage && clear(i + run) == clear(i))
      ++run;
    if (XMemMapPhysicalPages(addresses[i], run, clear(i) ? nullptr : pages + i) == nullptr) return 0;
    i += run;
  }
  return 1;
}

// The title's budget and our process's commit as what it uses. No tools
// memory: a retail console.
// shortcut: all fields are filled whatever the flags ask for, and use is not
// split by bandwidth class (GPU-optimal use reads 0).
i32 XMemGetWorkingSetStatistics(u32 which, WorkingSet* out) {
  if (out == nullptr) return 0;
  PROCESS_MEMORY_COUNTERS counters{};
  counters.cb = sizeof counters;
  K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, counters.cb);
  const auto [gpu_optimal, standard] = gpu::console::title_memory(gpu::console::current());
  WorkingSet stats{};
  stats.title_limit = gpu_optimal + standard - g_transferred.load(std::memory_order_relaxed);
  stats.title_used = counters.PagefileUsage;
  stats.gpu_optimal_limit = gpu_optimal;
  // What the title is told, logged at the first asking and at every 1,024th.
  static std::atomic<u64> g_asked{0};
  const u64 asked = g_asked.fetch_add(1, std::memory_order_relaxed);
  if (asked % 1024 == 0) {
    LARP_LOG_RATE(Debug, 64, 0, "larp_hle::modules::xmem", "title memory: the title asked how much it uses",
                  log_arg("asked", asked + 1), log_arg("which", which), log_arg("limit_mb", stats.title_limit >> 20),
                  log_arg("used_mb", stats.title_used >> 20));
  }
  *out = stats;
  return 1;
}

i32 XMemTransferMemory(u32 kind, usize size) {
  constexpr u32 kTitleToSystem = 0;
  LARP_LOG(Debug, "larp_hle::modules::xmem", "XMemTransferMemory: called", log_arg("kind", kind), log_arg("size", size));
  if (size == 0) return 1;
  if (size > ~usize{0} - (2 * kMiB - 1)) return 0;
  size = (size + 2 * kMiB - 1) / (2 * kMiB) * (2 * kMiB);
  if (kind != kTitleToSystem) return 0;
  const usize standard = gpu::console::title_memory(gpu::console::current()).second;
  usize t = g_transferred.load(std::memory_order_relaxed);
  for (;;) {
    if (t > ~usize{0} - size || t + size > standard) return 0;
    if (g_transferred.compare_exchange_weak(t, t + size, std::memory_order_relaxed)) return 1;
  }
}

bool mapped_pages_c(uptr from, uptr to, void* ctx, GpuHooks::MappedPagesPush push) {
  std::vector<std::pair<usize, std::pair<usize, usize>>> out;
  if (!detail::mapped_pages(from, to, out)) return false;
  for (const auto& [at, page] : out) push(ctx, at, page.first, page.second);
  return true;
}

HleModule module() {
  static constexpr std::string_view kDlls[] = {"xmem.dll"};
  return HleModule{"xmem",
                   kDlls,
                   {
                       LARP_HLE_EXPORT(XMemAlloc),
                       LARP_HLE_EXPORT(XMemFree),
                       LARP_HLE_EXPORT(XMemAllocDefault),
                       LARP_HLE_EXPORT(XMemFreeDefault),
                       LARP_HLE_EXPORT(XMemIsToolsMemAvailable),
                       LARP_HLE_EXPORT(XMemAllocatePhysicalPages),
                       LARP_HLE_EXPORT(XMemFreePhysicalPages),
                       LARP_HLE_EXPORT(XMemMapPhysicalPages),
                       LARP_HLE_EXPORT(XMemMapPhysicalPagesScatter),
                       LARP_HLE_EXPORT(XMemVirtualAlloc),
                       LARP_HLE_EXPORT(XMemVirtualQuery),
                       LARP_HLE_EXPORT(XMemGetWorkingSetStatistics),
                       LARP_HLE_EXPORT(XMemTransferMemory),
                   }};
}

}  // namespace larp::hle::xmem
