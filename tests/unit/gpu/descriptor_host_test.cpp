// The host side of descriptor heaps: what the host is asked for a view, and
// host heaps through the host's own d3d12.dll.
#include <windows.h>
#include <d3d12.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
// (Conditions with commas of their own.)
#define CK(...) CHECK((__VA_ARGS__))
#define RQ(...) REQUIRE((__VA_ARGS__))
#include "larp/gpu/descriptor.h"
#include "larp/gpu/descriptor_host.h"
#include "larp/gpu/device.h"

using namespace larp;
namespace ob = larp::gpu::object;
namespace ds = larp::gpu::descriptor;
namespace dh = larp::gpu::descriptor::host;

namespace {
template <class F>
F at(ob::This o, usize slot) {
  return reinterpret_cast<F>(o->table()[slot]);
}
ID3D12Device* g_host = nullptr;
u32 g_retired = 0;

// The host's device, if this machine has one.
bool host_device() {
  if (g_host != nullptr) return true;
  const HMODULE module = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (module == nullptr) return false;
  using Create = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
  const auto create = reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(module, "D3D12CreateDevice")));
  if (create == nullptr) return false;
  return SUCCEEDED(create(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void**>(&g_host))) &&
         g_host != nullptr;
}
dh::HostHooks with_device() {
  dh::HostHooks h;
  h.device = [] { return g_host; };
  h.retire = [](ID3D12Resource* object) {
    ++g_retired;
    object->Release();
  };
  return h;
}
ob::This title_heap(u32 kind, u32 count) {
  const ob::This dev = gpu::device::device();
  const ds::HeapDesc d{kind, count, 0, 0};
  ob::This heap = nullptr;
  using Create = ob::Hresult (*)(ob::This, const ds::HeapDesc*, const ob::Iid*, ob::This*);
  if (at<Create>(dev, 14)(dev, &d, &ds::kHeapIids[0], &heap) != ob::kOk) return nullptr;
  return heap;
}
u32 drop_ref(ob::This o) { return at<u32 (*)(ob::This)>(o, 2)(o); }
std::vector<u32> sorted(std::vector<u32> v) {
  std::ranges::sort(v);
  return v;
}
u32 references(IUnknown* o) {
  o->AddRef();
  return o->Release();
}
}  // namespace

TEST(gpu_descriptor_host_what_the_host_takes_for_a_buffer_view) {
  // A raw window: from the 16 bytes at or below the view's first byte, in dwords.
  const auto whole = dh::raw_window(20, 1, 4, 12);
  RQ(whole.has_value());
  CK(whole->first == 8 && whole->dwords == 12 && whole->shift == 0);
  const auto early = dh::raw_window(4, 0, 3, 4);
  RQ(early.has_value());
  CK(early->first == 0 && early->dwords == 4 && early->shift == 4);
  const auto empty = dh::raw_window(8, 0, 0, 4);
  RQ(empty.has_value());
  CK(empty->first == 0 && empty->dwords == 0 && empty->shift == 8);
  CK(!dh::raw_window(0, 0, 4, 0) && !dh::raw_window(2, 0, 4, 4) && !dh::raw_window(0, 1, 1, 6));
  CK(!dh::raw_window(0, ~u64{0}, 1, 4) && !dh::raw_window(~u64{0} - 3, 1, 1, 4));
  CK(!dh::raw_window(0, 0, ~u32{0}, 8));

  // Raw: R32 typeless, in dwords, from 16 bytes on.
  CK(dh::buffer_view_ok(39, 0, 4, 0, true, 16) && !dh::buffer_view_ok(39, 0, 4, 0, true, 15));
  CK(!dh::buffer_view_ok(39, 2, 4, 0, true, 64) && !dh::buffer_view_ok(41, 0, 4, 0, true, 64));
  CK(!dh::buffer_view_ok(39, 0, 4, 4, true, 64));
  // Structured: no format, a stride of dwords up to 2048.
  CK(dh::buffer_view_ok(0, 1, 2, 12, false, 36) && !dh::buffer_view_ok(0, 1, 2, 12, false, 35));
  CK(!dh::buffer_view_ok(0, 0, 1, 6, false, 64) && !dh::buffer_view_ok(0, 0, 1, 4096, false, 1 << 20));
  CK(!dh::buffer_view_ok(28, 0, 1, 12, false, 64));
  // Typed: a format with a size that is not typeless.
  CK(dh::buffer_view_ok(28, 0, 4, 0, false, 16) && !dh::buffer_view_ok(27, 0, 4, 0, false, 16));
  CK(!dh::buffer_view_ok(0, 0, 4, 0, false, 16) && !dh::buffer_view_ok(28, 0, 0, 0, false, 16));
  CK(!dh::buffer_view_ok(28, ~u64{0}, 4, 0, false, 16) && !dh::buffer_view_ok(28, ~u64{0} / 2, 4, 0, false, 16));

  CK(dh::elements_inside(0, 10, 4, 16) == 4 && dh::elements_inside(0, 2, 4, 16) == 2);
  CK(dh::elements_inside(4, 10, 4, 16) == 10 && dh::elements_inside(1, 10, 0, 16) == 10);
  CK(dh::constant_bytes(0) == 0 && dh::constant_bytes(1) == 256 && dh::constant_bytes(256) == 256);
  CK(dh::constant_bytes(257) == 512 && dh::constant_bytes(1 << 20) == 64 << 10);
  CK(dh::typeless_as_float(1) == 2u && dh::typeless_as_float(5) == 6u && dh::typeless_as_float(15) == 16u);
  CK(dh::typeless_as_float(39) == 41u && !dh::typeless_as_float(27) && !dh::typeless_as_float(41));
}

TEST(gpu_descriptor_host_the_memory_a_buffer_view_reads) {
  dh::set_host_hooks({});
  // A structured view of a buffer the title placed: 4 elements of 16 bytes from the third.
  std::array<u32, 14> buffer{};
  buffer[0] = 1;
  buffer[4] = 0x1000;
  std::array<u32, 16> view{};
  view[1] = 1;
  view[4] = 2;
  view[6] = 4;
  view[7] = 16;
  view[10] = 0x10000;
  const ds::View placed = ds::Placed{false, buffer, view};
  CK(dh::buffer_range(placed) == std::pair<u64, u64>(0x10020, 64));
  CK(dh::buffer_extent(placed) == std::pair<u64, u64>(0x10000, 0x1000));
  // (An unordered view's words: the first element, then the count and the stride.)
  std::array<u32, 16> unordered{};
  unordered[1] = 1;
  unordered[2] = 2;
  unordered[4] = 4;
  unordered[5] = 16;
  unordered[10] = 0x10000;
  CK(dh::buffer_range(ds::Placed{true, buffer, unordered}) == std::pair<u64, u64>(0x10020, 64));
  // Raw: dwords. Typed: the format's elements.
  auto raw = view;
  raw[0] = 39;
  raw[7] = 0;
  raw[8] = 1;
  CK(dh::buffer_range(ds::Placed{false, buffer, raw}) == std::pair<u64, u64>(0x10008, 16));
  auto typed = view;
  typed[0] = 2;
  typed[7] = 0;
  CK(dh::buffer_range(ds::Placed{false, buffer, typed}) == std::pair<u64, u64>(0x10020, 64));
  // Not buffers, and views of nothing.
  auto texture = buffer;
  texture[0] = 3;
  CK(!dh::buffer_range(ds::Placed{false, texture, view}) && !dh::buffer_extent(ds::Placed{false, texture, view}));
  CK(!dh::buffer_range(ds::Constant{0x1000, 256}) && !dh::buffer_range(ds::Shader{0, std::nullopt}));
  CK(!dh::buffer_extent(ds::Shader{0, std::nullopt}) && !dh::buffer_extent(ds::Sampler{}));
  // What a list would watch: the view's bytes and its buffer's; with no host copy, no copy.
  const auto watched = dh::buffer_copy_watched(placed);
  RQ(watched.has_value());
  CK(watched->watch == std::pair<u64, u64>(0x10000, 0x11000) && !watched->copy && !dh::buffer_copy_by(placed));
  CK(!dh::buffer_copy_watched(ds::Constant{0x1000, 256}));
  // The fed heap holds nothing without its module; a typed view is never read from it.
  CK(dh::fed_bytes(buffer, view) == std::unexpected(dh::NotFed::Outside));
  CK(dh::fed_bytes(buffer, typed) == std::unexpected(dh::NotFed::Typed));
  dh::HostHooks fed;
  fed.heapfeed_copy_holding = [](u64 base, u64 width) { return base == 0x10000 && width == 0x1000; };
  fed.heapfeed_holds = [](u64 at_address, u64 len) { return at_address == 0x10020 && len == 64; };
  dh::set_host_hooks(fed);
  CK(dh::fed_bytes(buffer, view) == std::pair<u64, u32>(0x10020, 64));
  CK(dh::fed_bytes(buffer, raw) == std::unexpected(dh::NotFed::Outside));
  dh::set_host_hooks({});
  // Which views are of textures the title may fill.
  CK(dh::is_texture_view(ds::Placed{false, texture, view}) && !dh::is_texture_view(placed));
  CK(!dh::is_texture_view(ds::Placed{true, texture, view}) && !dh::is_texture_view(ds::Constant{1, 2}));
  // No host: nothing is made.
  CK(dh::HostHeap::make(true, 4) == nullptr && !dh::make(ds::Constant{0x1000, 256}, 0) && !dh::device_removed());
}

TEST(gpu_descriptor_host_sampler_heap_on_the_host) {
  if (!host_device()) {
    std::printf("  (no host D3D12 device: host sampler heaps not tested)\n");
    return;
  }
  ds::detail::reset();
  dh::detail::reset();
  ds::set_host_side({});
  ds::set_descriptor_hooks({});
  dh::set_host_hooks(with_device());
  CK(!dh::device_removed());
  const auto heap = dh::HostHeap::make(true, 8);
  RQ(heap != nullptr);
  // The most a host takes, whatever the title asked for; no dynamic slots.
  const D3D12_DESCRIPTOR_HEAP_DESC desc = heap->heap()->GetDesc();
  CK(desc.NumDescriptors == dh::kSamplers && desc.Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
  CK((desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0 && heap->count() == 8);
  CK(!heap->dynamic(1) && !heap->strides_gpu() && !heap->shifts_gpu() && !heap->heap_view(0x1000, 16));
  CK(heap->cpu(0) == heap->heap()->GetCPUDescriptorHandleForHeapStart().ptr && heap->cpu(1) > heap->cpu(0));
  CK(heap->gpu_handle(0) == heap->heap()->GetGPUDescriptorHandleForHeapStart().ptr);
  const std::string nearby = dh::near_heaps(heap->gpu_handle(3));
  CK(nearby.find("sampler heap") != std::string::npos && nearby.find("inside, slot 3") != std::string::npos);
  CK(dh::near_heaps(heap->gpu_handle(dh::kSamplers) + 1).find("past its end") != std::string::npos);

  // The title's samplers, made from their records.
  const ob::This title = title_heap(ds::kSamplers, 8);
  RQ(title != nullptr);
  const u64 start = ds::start_of(ds::heap_of(title));
  const ob::This dev = gpu::device::device();
  std::array<u32, 13> plain{};
  plain[0] = 0x15;  // linear
  plain[1] = plain[2] = plain[3] = 3;
  plain[5] = 1;
  plain[6] = 8;
  at<void (*)(ob::This, const std::array<u32, 13>*, u64)>(dev, 22)(dev, &plain, start);
  std::array<u32, 27> console{};
  console[1] = console[2] = 1;
  console[6] = console[7] = console[8] = 1;
  at<void (*)(ob::This, const std::array<u32, 27>*, u64)>(dev, 61)(dev, &console, start + 16);
  CK(heap->mirror_by(0, start, dh::By::Write) == ds::View(ds::Sampler{plain}));
  CK(heap->mirror(0, start, true) == ds::View(ds::Sampler{plain}));
  CK(heap->mirror_by(1, start + 16, dh::By::Write) == ds::View(ds::ConsoleSampler{console}));
  // A slot never written reads nothing; one past the heap is not made.
  CK(!heap->mirror_by(2, start + 32, dh::By::Write) && !heap->mirror_by(8, start, dh::By::Write));
  // The record goes: the slot is a plain sampler again.
  std::memset(reinterpret_cast<void*>(start), 0, 12);
  CK(!heap->mirror_by(0, start, dh::By::Write) && !heap->keeps(0) && !heap->keeps(99));
  heap->remake(1, start + 16, dh::By::Draw);
  heap->make_null(1);
  CK(!dh::device_removed());
  // The host side as the heaps of descriptor.h reach it.
  const ds::HostSide side = dh::side();
  RQ(side.make != nullptr && side.drop != nullptr && side.mirror_by != nullptr);
  dh::HostHeap* const made = side.make(true, 4);
  RQ(made != nullptr);
  side.mirror_by(made, 1, start + 16, dh::By::Write);
  CK(!side.keeps(made, 1));
  side.drop(made);
  CK(drop_ref(title) == 0);
  dh::set_host_hooks({});
}

TEST(gpu_descriptor_host_view_heap_on_the_host) {
  if (!host_device()) {
    std::printf("  (no host D3D12 device: host view heaps not tested)\n");
    return;
  }
  // A host view heap is of a million views or two: not on a machine short of memory.
  MEMORYSTATUSEX memory{};
  memory.dwLength = sizeof memory;
  if (!GlobalMemoryStatusEx(&memory) || memory.ullAvailPhys < (u64{3} << 30)) {
    std::printf("  (under 3 GiB of free memory: host view heaps not tested)\n");
    return;
  }
  ds::detail::reset();
  dh::detail::reset();
  ds::set_host_side({});
  ds::set_descriptor_hooks({});
  dh::set_host_hooks(with_device());
  const u32 limit_before = ds::view_heap_limit(), title_before = ds::view_title_limit();
  auto heap = dh::HostHeap::make(false, 64);
  RQ(heap != nullptr);
  // The heap ends at the null slot shaders clamp to; the title's slots end at theirs.
  const u32 views = heap->heap()->GetDesc().NumDescriptors;
  CK((views == dh::kUncappedViews || views == dh::kPortableViews) && ds::view_heap_limit() == views - 1);
  CK(heap->count() == 64 && heap->title_null() == ds::title_end(views) && ds::view_title_limit() == heap->title_null());
  CK(ds::title_end(views) + 1 + dh::kSingles + dh::kStaged <= views);
  // No tables of strides and shifts without the host's buffers.
  CK(!heap->strides_gpu() && !heap->shifts_gpu() && heap->strides_buffer() == nullptr);
  heap->set_shift(3, 4);

  // Dynamic slots: runs after the heap view's own slot, given back and taken again.
  const u32 base = heap->title_null() + 1;
  CK(heap->dynamic(3) == base + 1 && heap->dynamic(2) == base + 4 && !heap->dynamic(0));
  CK(!heap->dynamic(dh::kSingles + 1) && !heap->dynamic(dh::kSingles));
  heap->release(base + 1, 3);
  CK(heap->dynamic(1) == base + 6);
  heap->release(base + 4, 3);
  heap->release(5, 1);  // no dynamic slot
  // (No heap view while nothing feeds the title's heap.)
  CK(!heap->heap_view(0x1000, 16));

  // A raw view of a host buffer in a dynamic slot holds the buffer until the slot is given back.
  const D3D12_HEAP_PROPERTIES props{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
  D3D12_RESOURCE_DESC rd{};
  rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  rd.Width = 4096;
  rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
  rd.SampleDesc.Count = 1;
  rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  ID3D12Resource* buffer = nullptr;
  RQ(SUCCEEDED(g_host->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON,
                                                    nullptr, __uuidof(ID3D12Resource),
                                                    reinterpret_cast<void**>(&buffer))));
  const u32 before = references(buffer);
  const auto run = heap->dynamic(2);
  RQ(run.has_value());
  heap->raw_at(*run, buffer, 16, 256);
  heap->raw_at(*run, buffer, 32, 256);  // the same buffer: held once
  heap->raw_uav_at(*run + 1, buffer, 0, 4096);
  CK(references(buffer) == before + 2 && heap->keeps(*run) && heap->keeps(*run + 1));
  heap->null_raw_uav_at(*run + 1);
  CK(references(buffer) == before + 1 && !heap->keeps(*run + 1));
  g_retired = 0;
  heap->release(*run, 2);
  CK(references(buffer) == before && g_retired == 1 && !heap->keeps(*run));
  heap->null_raw_at(*run);

  // Title slots from their records: a constant view with no host copy reads a null view, and
  // waits for a draw as buffer views do.
  const ob::This title = title_heap(ds::kViews, 64);
  RQ(title != nullptr);
  const u64 start = ds::start_of(ds::heap_of(title));
  const ob::This dev = gpu::device::device();
  const std::array<u32, 4> constants = {0x4000, 0, 256, 0};
  at<void (*)(ob::This, const std::array<u32, 4>*, u64)>(dev, 17)(dev, &constants, start);
  const ds::View constant = ds::Constant{0x4000, 256};
  CK(heap->mirror_by(0, start, dh::By::Write) == constant && heap->mirror_by(0, start, dh::By::Draw) == constant);
  CK(heap->buffer_slots().empty() && heap->buffer_changes().empty() && !heap->keeps(0));
  // A structured view of a buffer the title placed is a buffer slot; without a host copy it reads null.
  std::array<u32, 14> placed_buffer{};
  placed_buffer[0] = 1;
  placed_buffer[4] = 0x1000;
  std::array<u32, 16> placed_view{};
  placed_view[1] = 1;
  placed_view[2] = 0x1688;
  placed_view[6] = 4;
  placed_view[7] = 16;
  placed_view[10] = 0x10000;
  using PlacedFn = void (*)(ob::This, const std::array<u32, 14>*, const std::array<u32, 16>*, u64);
  at<PlacedFn>(dev, 70)(dev, &placed_buffer, &placed_view, start + 32);
  std::array<u32, 16> unordered_view{};
  unordered_view[1] = 1;
  unordered_view[4] = 4;
  unordered_view[5] = 16;
  unordered_view[10] = 0x10000;
  at<PlacedFn>(dev, 71)(dev, &placed_buffer, &unordered_view, start + 64);
  CK(heap->mirror_by(1, start + 32, dh::By::Write).has_value() && heap->mirror(2, start + 64, true).has_value());
  CK(heap->buffer_slots() == (std::vector<u32>{1, 2}) && sorted(heap->buffer_changes()) == (std::vector<u32>{1, 2}));
  CK(heap->buffer_changes().empty());
  heap->buffer_slot_freed(1);
  heap->buffer_slot_freed(5);
  CK(heap->buffer_changes() == std::vector<u32>{1});
  // (A texture view the title placed is made of the resource module's texture there: its tests'.)
  auto placed_texture = placed_buffer;
  placed_texture[0] = 3;
  auto texture_view = placed_view;
  texture_view[0] = 28;
  texture_view[1] = 9;  // a cube
  texture_view[7] = 0;
  // The record goes: the slot is null and no buffer slot.
  std::memset(reinterpret_cast<void*>(start + 64), 0, 32);
  CK(!heap->mirror(2, start + 64, true) && heap->buffer_slots() == std::vector<u32>{1});
  CK(!heap->mirror_by(64, start, dh::By::Write));
  // Nothing shown: nothing to unmake.
  CK(!heap->unmake_shown(0, start, buffer) && !heap->unmake_shown(1 << 30, start, buffer));
  // Null views of every kind, and single slots as lists make them.
  const auto single = heap->dynamic(1);
  RQ(single.has_value());
  for (const ds::View& v : {constant, ds::View(ds::Placed{false, placed_buffer, placed_view}),
                            ds::View(ds::Placed{true, placed_buffer, unordered_view}),
                            ds::View(ds::Placed{true, placed_texture, texture_view}),
                            ds::View(ds::Placed{false, placed_texture, texture_view}),
                            ds::View(ds::Shader{0, std::nullopt}), ds::View(ds::Unordered{0, 0, std::nullopt})}) {
    heap->make_null_for(*single, v);
    if (!dh::is_texture_view(v)) CK(!heap->make_held(*single, v));
  }
  heap->make_null(*single);
  int ran = 0;
  heap->apart([](void* context) { ++*static_cast<int*>(context); }, &ran);
  CK(ran == 1 && !dh::device_removed());
  CK(drop_ref(title) == 0);
  heap.reset();
  CK(buffer->Release() == 0);
  ds::set_view_heap_limit(limit_before);
  ds::set_view_title_limit(title_before);
  dh::detail::reset();
  dh::set_host_hooks({});
}
