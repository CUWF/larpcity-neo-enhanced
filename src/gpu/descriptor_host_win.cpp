#include "larp/gpu/descriptor_host.h"

#include <windows.h>
#include <d3d12.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <limits>

#include "larp/core/log.h"
#include "larp/gpu/formats.h"
#include "larp/gpu/sampler.h"

namespace larp::gpu::descriptor::host {
namespace {

static_assert(sizeof(D3D12_SHADER_RESOURCE_VIEW_DESC) == 40 && sizeof(D3D12_UNORDERED_ACCESS_VIEW_DESC) == 40);
static_assert(sizeof(D3D12_SAMPLER_DESC) == sizeof(std::array<u32, 13>));
static_assert(sizeof(D3D12_SAMPLER_DESC) == sizeof(sampler::HostDesc));

constexpr u32 kBuffer = 1;

// The table in use. A replaced one is kept: a call under way may read it.
std::atomic<const HostHooks*> g_hooks{nullptr};
const HostHooks& hooks() noexcept {
  static const HostHooks none{};
  const HostHooks* const h = g_hooks.load(std::memory_order_acquire);
  return h != nullptr ? *h : none;
}

ID3D12Device* device() {
  const auto f = hooks().device;
  return f != nullptr ? f() : nullptr;
}

// Drops `object` once every submission running now has finished.
void retire(ID3D12Resource* object) {
  if (object == nullptr) return;
  if (const auto f = hooks().retire)
    f(object);
  else
    object->Release();
}

bool takes(const View& v) {
  const auto f = descriptor_hooks().texevents_takes;
  return f != nullptr && f(v);
}

This object_of(usize resource) noexcept { return reinterpret_cast<This>(resource); }

D3D12_CPU_DESCRIPTOR_HANDLE cpu_handle(usize at) noexcept { return D3D12_CPU_DESCRIPTOR_HANDLE{at}; }

u64 address_of(const std::array<u32, 16>& desc) noexcept { return u64{desc[10]} | u64{desc[11]} << 32; }

std::array<u32, 10> first_ten(const std::array<u32, 16>& desc) noexcept {
  std::array<u32, 10> words;
  std::copy_n(desc.begin(), 10, words.begin());
  return words;
}

// A view description from its words, with the format as the host has it.
D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc(std::array<u32, 10> words) noexcept {
  words[0] = formats::pc_format(words[0]);
  D3D12_SHADER_RESOURCE_VIEW_DESC desc;
  std::memcpy(&desc, words.data(), sizeof desc);
  return desc;
}
D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc(std::array<u32, 10> words) noexcept {
  words[0] = formats::pc_format(words[0]);
  D3D12_UNORDERED_ACCESS_VIEW_DESC desc;
  std::memcpy(&desc, words.data(), sizeof desc);
  return desc;
}

u64 element_bytes(u32 format) noexcept {
  const auto e = formats::element(format);
  return e ? e->first : 0;
}

// Bytes per element of a buffer view.
u64 element_size(const D3D12_SHADER_RESOURCE_VIEW_DESC& desc) noexcept {
  const D3D12_BUFFER_SRV& buffer = desc.Buffer;
  if (buffer.StructureByteStride > 0) return buffer.StructureByteStride;
  if ((buffer.Flags & D3D12_BUFFER_SRV_FLAG_RAW) != 0) return 4;
  return element_bytes(static_cast<u32>(desc.Format));
}

// Bytes per element of a buffer view, as the console's descriptor holds them
// for indexed reads (structured: the stride; raw: 1, the index is the byte;
// typed: the format's); none if `view` is not a buffer view.
std::optional<u32> view_stride(const View& v) {
  std::array<u32, 10> words;
  bool unordered;
  if (const auto* const s = std::get_if<Shader>(&v); s != nullptr && s->desc && (*s->desc)[1] == kBuffer) {
    words = *s->desc;
    unordered = false;
  } else if (const auto* const u = std::get_if<Unordered>(&v); u != nullptr && u->desc && (*u->desc)[1] == kBuffer) {
    words = *u->desc;
    unordered = true;
  } else if (const auto* const p = std::get_if<Placed>(&v); p != nullptr && p->resource[0] == kBuffer) {
    words = first_ten(p->desc);
    unordered = p->unordered;
  } else {
    return std::nullopt;
  }
  u32 stride;
  bool raw;
  u32 format;
  if (unordered) {
    const D3D12_UNORDERED_ACCESS_VIEW_DESC d = uav_desc(words);
    stride = d.Buffer.StructureByteStride;
    raw = (d.Buffer.Flags & D3D12_BUFFER_UAV_FLAG_RAW) != 0;
    format = static_cast<u32>(d.Format);
  } else {
    const D3D12_SHADER_RESOURCE_VIEW_DESC d = srv_desc(words);
    stride = d.Buffer.StructureByteStride;
    raw = (d.Buffer.Flags & D3D12_BUFFER_SRV_FLAG_RAW) != 0;
    format = static_cast<u32>(d.Format);
  }
  if (stride > 0) return stride;
  if (raw) return 1;
  return static_cast<u32>(element_bytes(format));
}

// Host heaps' GPU ranges (start, bytes, bytes per slot, sampler), for
// device-removed reports: a shader indexing a heap past its end faults.
struct GpuRange {
  u64 start;
  u64 bytes;
  u64 step;
  bool sampler;
};
std::mutex g_ranges_mu;
std::vector<GpuRange> g_ranges;

std::mutex g_probe_mu;
bool g_probed = false;

// A plain point sampler at `at`.
void null_sampler(usize at) {
  ID3D12Device* const dev = device();
  if (dev == nullptr) return;
  D3D12_SAMPLER_DESC desc{};
  desc.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
  desc.AddressU = desc.AddressV = desc.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  desc.MaxAnisotropy = 1;
  desc.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
  // A slot of a sampler heap of ours.
  dev->CreateSampler(&desc, cpu_handle(at));
}

// A buffer view that reads zeros (raw, as translated shaders mostly read buffers).
void null_buffer_view(usize at) {
  ID3D12Device* const dev = device();
  if (dev == nullptr) return;
  D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
  desc.Format = DXGI_FORMAT_R32_TYPELESS;
  desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
  desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  desc.Buffer.NumElements = 1;
  desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
  // A slot of our heap; a null resource is allowed with a desc.
  dev->CreateShaderResourceView(nullptr, &desc, cpu_handle(at));
}

// A texture view that reads zeros with the dimension (and mip and array
// counts) of the title's description `words`; 2D if it names none.
void null_like(const std::array<u32, 10>& words, usize at) {
  if (words[1] < 2 || words[1] > 10) return null_view(at);
  ID3D12Device* const dev = device();
  if (dev == nullptr) return;
  // One mip, one slice or cube, plane 0: fields a null view still checks.
  std::array<u32, 10> w{};
  w[1] = words[1];
  switch (words[1]) {
    case 6: break;
    case 7: w[5] = 1; break;
    case 3:
    case 5:
    case 10:
      w[5] = 1;
      w[7] = 1;
      break;
    default: w[5] = 1; break;
  }
  D3D12_SHADER_RESOURCE_VIEW_DESC desc = srv_desc(w);
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  // A slot of our heap; a null resource is allowed with a desc.
  dev->CreateShaderResourceView(nullptr, &desc, cpu_handle(at));
}

// A null texture UAV of the title's view dimension (1D, 1D or 2D arrays,
// 3D), 2D if it names none: a 2D null view where the shader writes a 3D
// texture is a mismatch GPU-based validation reports.
D3D12_UNORDERED_ACCESS_VIEW_DESC null_uav_desc(std::optional<u32> dimension) noexcept {
  D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
  desc.Format = DXGI_FORMAT_R32_UINT;
  desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
  if (!dimension) return desc;
  switch (static_cast<D3D12_UAV_DIMENSION>(*dimension)) {
    case D3D12_UAV_DIMENSION_TEXTURE1D: desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1D; break;
    case D3D12_UAV_DIMENSION_TEXTURE1DARRAY:
      desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1DARRAY;
      desc.Texture1DArray = {};
      desc.Texture1DArray.ArraySize = 1;
      break;
    case D3D12_UAV_DIMENSION_TEXTURE2DARRAY:
      desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
      desc.Texture2DArray = {};
      desc.Texture2DArray.ArraySize = 1;
      break;
    case D3D12_UAV_DIMENSION_TEXTURE3D:
      desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
      desc.Texture3D = {};
      desc.Texture3D.WSize = ~u32{0};
      break;
    default: break;
  }
  return desc;
}

// buffer_range of an unordered access view of memory at `base`.
std::optional<std::pair<u64, u64>> unordered_range(u64 base, const std::array<u32, 10>& words) {
  const D3D12_UNORDERED_ACCESS_VIEW_DESC desc = uav_desc(words);
  const D3D12_BUFFER_UAV& buffer = desc.Buffer;
  u64 element;
  if (buffer.StructureByteStride > 0) {
    element = buffer.StructureByteStride;
  } else if ((buffer.Flags & D3D12_BUFFER_UAV_FLAG_RAW) != 0) {
    element = 4;
  } else {
    const auto e = formats::element(static_cast<u32>(desc.Format));
    if (!e) return std::nullopt;
    element = e->first;
  }
  return std::pair<u64, u64>(base + buffer.FirstElement * element, u64{buffer.NumElements} * element);
}

Shadow shadow_found(u64 address, u64 len) {
  const auto f = hooks().shadow_found;
  return f != nullptr ? f(address, len) : nullptr;
}
u64 shadow_offset(const Shadow& shadow, u64 address) {
  const auto f = hooks().shadow_offset;
  return f != nullptr ? f(shadow.get(), address) : 0;
}
ID3D12Resource* shadow_buffer(const Shadow& shadow) {
  const auto f = hooks().shadow_buffer;
  return f != nullptr ? f(shadow.get()) : nullptr;
}
// The copy's host buffer: its bytes and its resource flags.
std::pair<u64, u32> shadow_host_shape(const Shadow& shadow) {
  u64 width = 0;
  u32 flags = 0;
  if (const auto f = hooks().shadow_host_shape) f(shadow.get(), &width, &flags);
  return {width, flags};
}

bool typeless(u32 f) noexcept { return formats::family(f) == f && formats::family(f + 1) == f; }

// Whether the host supports typed unordered access views in `format`.
bool typed_store(u32 format) {
  static std::mutex mu;
  static std::vector<std::pair<u32, bool>> known;
  std::lock_guard lock(mu);
  for (const auto& [f, ok] : known)
    if (f == format) return ok;
  D3D12_FEATURE_DATA_FORMAT_SUPPORT support{};
  support.Format = static_cast<DXGI_FORMAT>(format);
  ID3D12Device* const dev = device();
  // A plain query into a struct of its size.
  const bool ok = dev != nullptr &&
                  SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof support)) &&
                  (support.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) != 0;
  known.emplace_back(format, ok);
  return ok;
}

// Whether an unordered view in `format` can be made (any other view can): a
// host without typed stores to that format removes the device for one
// (NVIDIA and B5G5R5A1_UNORM: DXGI_ERROR_INVALID_CALL). Such a view is null
// instead: its writes are dropped.
bool stores(u32 format, bool unordered) {
  if (!unordered || typed_store(format)) return true;
  LARP_LOG_ONCE(Warn, "gpu", "unordered texture view: in a format the host cannot store, its writes are dropped",
                log_arg("format", format));
  return false;
}

// Whether the host can make a shader (or unordered access) view of `texture`
// in `format` (null: the texture's own). The console allows any view; the
// host refuses (and removes the device for) views without the resource's
// permission, of typed depth, and in another format than a typed resource's.
// A view in a format the texture was made castable to (`casts`) keeps it. A
// view of a typed texture in another format of its family takes the
// texture's format.
// shortcut: such a view (sRGB of UNORM, say) reads without its conversion;
// cast with castable formats if colors come out wrong.
bool fits(ID3D12Resource* texture, DXGI_FORMAT* format, bool unordered, std::span<const u32> casts) {
  const D3D12_RESOURCE_DESC d = texture->GetDesc();
  const bool allowed = unordered ? (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0
                                 : (d.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) == 0;
  const u32 own = static_cast<u32>(d.Format);
  const bool depth = std::ranges::any_of(formats::kDepthFormats, [&](const auto& p) { return p.first == own; });
  if (!allowed || depth) {
    if (unordered) resource::g_depth_unordered[3].fetch_add(1, std::memory_order_relaxed);
    LARP_LOG_ONCE(Warn, "gpu", "texture view: the host does not allow it for its texture, not made",
                  log_arg("unordered", unordered), log_arg("format", own),
                  log_arg("flags", static_cast<u32>(d.Flags)));
    return false;
  }
  // Every family has more than one format, its typeless one first.
  const bool own_typeless = typeless(own);
  if (format != nullptr && unordered)
    for (const auto& [srgb, linear] : formats::kSrgb)
      if (srgb == static_cast<u32>(*format)) {
        *format = static_cast<DXGI_FORMAT>(linear);
        break;
      }
  const u32 view = format != nullptr ? static_cast<u32>(*format) : 0;
  if (view == 0) return !own_typeless && stores(own, unordered);
  if (view != own && std::ranges::find(casts, view) != casts.end()) return stores(view, unordered);
  // A view of a target whose format the host refuses, in the title's format:
  // in the stand-in the host copy has.
  if (view != own && formats::target_format(view) == own) {
    *format = d.Format;
    return stores(own, unordered);
  }
  if (formats::family(view) != formats::family(own)) {
    if (const auto f = hooks().formatviews_add) f(FormatCount::OtherFamily, 1);
    LARP_LOG_ONCE(Warn, "gpu", "texture view: its format is of another family than its texture's, not made",
                  log_arg("view", view), log_arg("own", own));
    return false;
  }
  if (!own_typeless) {
    *format = d.Format;
    return stores(own, unordered);
  }
  return stores(view, unordered);
}

// The title's unordered access view of a depth texture, as a view of the
// texture's colour twin `twin`: the same mip and slices, in the colour
// format of the twin's family for a depth or typeless format (R16_UNORM for
// 16-bit depth, R32_FLOAT for 32-bit; the bits are the same). Without a
// description: mip 0 of every slice. The twin of a stencil plane (R8) stands
// for the views of that plane only, which become R8_UINT views of its one
// plane; none for a view of the depth plane, which the twin does not stand
// for. The depth plane has a twin of its own, viewed as a depth texture's
// without stencil: a view in the format of the depth plane of a
// depth-stencil format (21, 46) takes the twin's colour format too.
std::optional<D3D12_UNORDERED_ACCESS_VIEW_DESC> twin_uav(ID3D12Resource* twin,
                                                         const D3D12_UNORDERED_ACCESS_VIEW_DESC* title) {
  const D3D12_RESOURCE_DESC d = twin->GetDesc();
  D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
  if (title != nullptr) {
    desc = *title;
  } else {
    desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    if (d.DepthOrArraySize > 1) {
      desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
      desc.Texture2DArray = {};
      desc.Texture2DArray.ArraySize = d.DepthOrArraySize;
    }
  }
  const u32 view = static_cast<u32>(desc.Format);
  // A stencil plane's twin (R8 typeless, 60): the title's view is of the
  // stencil plane if it names plane 1 or a stencil view format (22, 47).
  if (static_cast<u32>(d.Format) == 60) {
    u32 plane = 0;
    if (desc.ViewDimension == D3D12_UAV_DIMENSION_TEXTURE2D)
      plane = std::exchange(desc.Texture2D.PlaneSlice, 0u);
    else if (desc.ViewDimension == D3D12_UAV_DIMENSION_TEXTURE2DARRAY)
      plane = std::exchange(desc.Texture2DArray.PlaneSlice, 0u);
    if (plane != 1 && view != 22 && view != 47) return std::nullopt;
    desc.Format = static_cast<DXGI_FORMAT>(62);
    return desc;
  }
  // None, typeless and depth formats (R16: 0, 53, 55; R32: 0, 39, 40), and
  // those of a depth-stencil format's depth plane (19 to 21, 44 to 46), for
  // the twin of such a plane.
  const bool plane_format = (view >= 19 && view <= 21) || (view >= 44 && view <= 46);
  const u32 own = static_cast<u32>(d.Format);
  if (own == 53 && (view == 0 || view == 53 || view == 55 || plane_format))
    desc.Format = static_cast<DXGI_FORMAT>(56);
  else if (own == 39 && (view == 0 || view == 39 || view == 40 || plane_format))
    desc.Format = static_cast<DXGI_FORMAT>(41);
  return desc;
}

// buffer_srv on `shadow`, the copy of the title buffer [address, address +
// len): the buffer of the host's on the element grid it was made on instead
// of the copy's own (a typed view off the copy's elements,
// Shadow::on_element), and the bytes its raw view begins early by.
std::optional<MadeView> buffer_srv_on(const Shadow& shadow, u64 address, D3D12_SHADER_RESOURCE_VIEW_DESC desc,
                                      usize at) {
  const HostHooks& h = hooks();
  const u64 offset = shadow_offset(shadow, address);
  // A structured view, or the title's raw view, as a raw view from the 16
  // bytes at or below its bytes (see raw_window).
  const D3D12_BUFFER_SRV structured = desc.Buffer;
  const bool title_raw =
      desc.Format == DXGI_FORMAT_R32_TYPELESS && (structured.Flags & D3D12_BUFFER_SRV_FLAG_RAW) != 0;
  const u32 untyped = title_raw ? 4 : desc.Format == DXGI_FORMAT_UNKNOWN ? structured.StructureByteStride : 0;
  const auto window = raw_window(offset, structured.FirstElement, structured.NumElements, untyped);
  if (window) {
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
    desc.Buffer = D3D12_BUFFER_SRV{window->first, window->dwords, 0, D3D12_BUFFER_SRV_FLAG_RAW};
  }
  const u32 shift = window ? window->shift : 0;
  // A typed view of a typeless format: in its float format, if it has one
  // for shaders (typeless_as_float).
  const bool typed =
      !window && desc.Buffer.StructureByteStride == 0 && (desc.Buffer.Flags & D3D12_BUFFER_SRV_FLAG_RAW) == 0;
  if (typed)
    if (const auto as_float = typeless_as_float(static_cast<u32>(desc.Format)))
      desc.Format = static_cast<DXGI_FORMAT>(*as_float);
  const u64 element = element_size(desc);
  D3D12_BUFFER_SRV& buffer = desc.Buffer;
  // The host buffer the view is made on: the copy, or for a typed view not
  // on an element of it, a buffer of the same bytes on the element's grid
  // where the copy has one (Shadow::on_element: title memory in place, the
  // fed heap), with its bytes.
  Kept on_grid;
  u64 grid_bytes = 0;
  if (!window) {
    u64 start = offset;
    if (element == 0 || offset % element != 0) {
      ID3D12Resource* grid = nullptr;
      u64 grid_at = 0;
      const bool has = element > 0 && h.shadow_on_element != nullptr &&
                       h.shadow_on_element(shadow.get(), address, element, &grid, &grid_at, &grid_bytes);
      if (!has) {
        LARP_LOG_ONCE(Warn, "gpu", "buffer view: not on an element of its host copy, left null",
                      log_arg("offset", offset), log_arg("element", element));
        return std::nullopt;
      }
      start = grid_at;
      on_grid = Kept::adopt(grid);
    }
    buffer.FirstElement += start / element;
  }
  const u64 width = on_grid ? grid_bytes : shadow_host_shape(shadow).first;
  const u64 unit = window ? 4 : element;
  buffer.NumElements = elements_inside(buffer.FirstElement, buffer.NumElements, unit, width);
  const u64 first = buffer.FirstElement;
  const u32 count = buffer.NumElements, stride = buffer.StructureByteStride;
  const bool raw = (buffer.Flags & D3D12_BUFFER_SRV_FLAG_RAW) != 0;
  if (!buffer_view_ok(static_cast<u32>(desc.Format), first, count, stride, raw, width)) {
    g_refused_views.fetch_add(1, std::memory_order_relaxed);
    LARP_LOG_ONCE(Warn, "gpu", "buffer view: the host would refuse it, left null",
                  log_arg("format", static_cast<u32>(desc.Format)), log_arg("first", first), log_arg("count", count),
                  log_arg("stride", stride), log_arg("raw", raw), log_arg("width", width));
    return std::nullopt;
  }
  // The console has no component mapping; one the host does not know is the default's.
  if (desc.Shader4ComponentMapping != D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING)
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  ID3D12Device* const dev = device();
  if (dev == nullptr) return std::nullopt;
  // The bytes of an element, as buffer_view_ok took them.
  const u64 bytes = raw ? 4 : stride > 0 ? u64{stride} : element_bytes(static_cast<u32>(desc.Format));
  ID3D12Resource* const on = on_grid ? on_grid.get() : shadow_buffer(shadow);
  if (h.byteviews_srv != nullptr)
    h.byteviews_srv(dev, on, &desc, bytes, at);
  else
    dev->CreateShaderResourceView(on, &desc, cpu_handle(at));
  return MadeView{std::move(on_grid), shift};
}

std::optional<MadeView> buffer_srv(u64 address, u64 len, const D3D12_SHADER_RESOURCE_VIEW_DESC& desc, usize at) {
  const Shadow shadow = shadow_found(address, len);
  if (shadow == nullptr) return std::nullopt;
  auto made = buffer_srv_on(shadow, address, desc, at);
  if (!made) return std::nullopt;
  if (!made->kept) made->kept = Kept(shadow_buffer(shadow));
  return made;
}

// An unordered access view of title buffer memory at `address` (`len` bytes)
// on its host copy, as buffer_srv; none if the copy cannot be written by
// shaders (upload memory).
// shortcut: what shaders write stays in the host copy; title memory (and so
// the CPU, and copies run on the CPU) does not see it.
std::optional<MadeView> buffer_uav(u64 address, u64 len, D3D12_UNORDERED_ACCESS_VIEW_DESC desc, usize at) {
  const Shadow shadow = shadow_found(address, len);
  if (shadow == nullptr) return std::nullopt;
  const auto [width, flags] = shadow_host_shape(shadow);
  if ((flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0) {
    LARP_LOG_ONCE(Warn, "gpu", "unordered buffer view: shaders cannot write its host copy, left null");
    return std::nullopt;
  }
  const DXGI_FORMAT format = desc.Format;
  D3D12_BUFFER_UAV& buffer = desc.Buffer;
  const bool title_raw = format == DXGI_FORMAT_R32_TYPELESS && (buffer.Flags & D3D12_BUFFER_UAV_FLAG_RAW) != 0;
  const u64 element = buffer.StructureByteStride > 0                   ? u64{buffer.StructureByteStride}
                      : (buffer.Flags & D3D12_BUFFER_UAV_FLAG_RAW) != 0 ? 4
                                                                       : element_bytes(static_cast<u32>(desc.Format));
  const u64 offset = shadow_offset(shadow, address);
  // A structured view, or the title's raw view, as a raw view from the 16
  // bytes at or below its bytes (see raw_window).
  const u32 untyped = title_raw ? 4 : format == DXGI_FORMAT_UNKNOWN ? buffer.StructureByteStride : 0;
  const auto window = raw_window(offset, buffer.FirstElement, buffer.NumElements, untyped);
  const u32 shift = window ? window->shift : 0;
  if (window) {
    buffer.FirstElement = window->first;
    buffer.NumElements = window->dwords;
    buffer.StructureByteStride = 0;
    buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
  } else {
    if (element == 0 || offset % element != 0) {
      LARP_LOG_ONCE(Warn, "gpu", "unordered buffer view: not on an element of its host copy, left null",
                    log_arg("offset", offset), log_arg("element", element));
      return std::nullopt;
    }
    buffer.FirstElement += offset / element;
  }
  buffer.CounterOffsetInBytes = 0;
  const u64 unit = window ? 4 : element;
  buffer.NumElements = elements_inside(buffer.FirstElement, buffer.NumElements, unit, width);
  const u64 first = buffer.FirstElement;
  const u32 count = buffer.NumElements, stride = buffer.StructureByteStride;
  const bool raw = (buffer.Flags & D3D12_BUFFER_UAV_FLAG_RAW) != 0;
  // (Left out at first: every structured unordered access view was then
  // refused by buffer_view_ok and left null.)
  if (window) desc.Format = DXGI_FORMAT_R32_TYPELESS;
  if (!buffer_view_ok(static_cast<u32>(desc.Format), first, count, stride, raw, width)) {
    g_refused_views.fetch_add(1, std::memory_order_relaxed);
    LARP_LOG_ONCE(Warn, "gpu", "unordered buffer view: the host would refuse it, left null",
                  log_arg("format", static_cast<u32>(desc.Format)), log_arg("first", first), log_arg("count", count),
                  log_arg("stride", stride), log_arg("raw", raw), log_arg("width", width));
    return std::nullopt;
  }
  ID3D12Device* const dev = device();
  if (dev == nullptr) return std::nullopt;
  ID3D12Resource* const on = shadow_buffer(shadow);
  // A live buffer and a slot of our heap.
  dev->CreateUnorderedAccessView(on, nullptr, &desc, cpu_handle(at));
  return MadeView{Kept(on), shift};
}

// make_event of what the registry had for the view when it was read: the
// host view of a placed texture of texevents, of its entry's texture, with
// the view's levels moved to those it holds. None (a null view): no entry of
// the view's description at its address, or a view the host refuses.
std::optional<std::pair<Kept, std::shared_ptr<void>>> make_event_found(usize at, const EventFound& found) {
  ID3D12Device* const dev = device();
  if (dev == nullptr || !found.found) return std::nullopt;
  // (Made here if neither the texture thread nor a drain needed it yet;
  // none: the host had no memory for it.)
  ID3D12Resource* const texture = found.texture;
  if (texture == nullptr) return std::nullopt;
  D3D12_SHADER_RESOURCE_VIEW_DESC desc = srv_desc(found.words);
  if (!fits(texture, &desc.Format, false, {}) || !in_texture(texture, view_words(desc), 4, false))
    return std::nullopt;
  // A live texture and a slot of our heap.
  dev->CreateShaderResourceView(texture, &desc, cpu_handle(at));
  return std::pair<Kept, std::shared_ptr<void>>(Kept(texture), found.hosted);
}

std::optional<std::pair<Kept, std::shared_ptr<void>>> make_event(const View& v, usize at) {
  const auto f = hooks().texevents_lookup;
  return make_event_found(at, f != nullptr ? f(v) : EventFound{});
}

// placed_texture; `making`: for the making of a slot, counted.
std::optional<View> placed_texture_with(const View& v, bool making) {
  const auto* const p = std::get_if<Placed>(&v);
  if (p == nullptr || p->unordered) return std::nullopt;
  // The registry's views lie where no texture the host writes does
  // (texevents::takes): none of them is a cast view.
  if (p->resource[0] == kBuffer || takes(v)) return std::nullopt;
  const u64 address = address_of(p->desc);
  const std::array<u32, 10> words = first_ten(p->desc);
  // The view's format, or the description's if it names none.
  const u32 format = p->desc[0] != 0 ? p->desc[0] : p->resource[8];
  const auto add = hooks().formatviews_add;
  if (auto cast = resource::cast_at(address, p->resource, format)) {
    if (cast->has_value()) {
      if (making) {
        if (add != nullptr) add(FormatCount::Views, 1);
        (*cast)->copy->note_cast_view();
      }
      return View(Shader{reinterpret_cast<usize>((*cast)->written), words});
    }
    if (making && add != nullptr)
      add(cast->error() == resource::Left::Shape ? FormatCount::LeftShape : FormatCount::LeftNotCastable, 1);
  }
  const This texture = resource::texture_at(address, p->resource);
  if (texture == nullptr) return std::nullopt;
  return View(Shader{reinterpret_cast<usize>(texture), words});
}

std::string hresult_text(HRESULT hr) {
  wchar_t wide[256];
  const DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                                 static_cast<DWORD>(hr), 0, wide, 256, nullptr);
  std::string message;
  for (DWORD i = 0; i < n; ++i) message.push_back(wide[i] < 0x80 ? static_cast<char>(wide[i]) : '?');
  while (!message.empty() && (message.back() == '\r' || message.back() == '\n' || message.back() == ' '))
    message.pop_back();
  const std::string code = std::format("0x{:08X}", static_cast<u32>(hr));
  return message.empty() ? code : std::format("{} ({})", message, code);
}

}  // namespace

// ---- Hooks and small parts ----

void set_host_hooks(const HostHooks& h) noexcept { g_hooks.store(new HostHooks(h), std::memory_order_release); }
const HostHooks& host_hooks() noexcept { return hooks(); }

Kept::Kept(ID3D12Resource* resource) noexcept : resource_(resource) {
  if (resource_ != nullptr) resource_->AddRef();
}
Kept::~Kept() {
  if (resource_ != nullptr) resource_->Release();
}

Shifts::Shifts(u32* card) : card_(card), held_(new std::atomic<u8>[kSlotStridesCount]()) {}

void write_shift(const Shifts* shifts, u32 index, u32 shift) noexcept {
  if (shifts == nullptr || index >= kSlotStridesCount) return;
  std::atomic<u8>& held = shifts->held_[index];
  // (A shift past a byte never equals what is held, and is stored.)
  if (u32{held.load(std::memory_order_relaxed)} == shift) return;
  held.store(static_cast<u8>(shift), std::memory_order_relaxed);
  // Inside the mapping; shaders read it while we write (a dword, written
  // with the slot's descriptor, which they read at the same time likewise).
  *static_cast<volatile u32*>(shifts->card_ + index) = shift;
}

bool is_texture_view(const View& v) {
  if (const auto* const p = std::get_if<Placed>(&v)) return !p->unordered && p->resource[0] != kBuffer;
  if (const auto* const s = std::get_if<Shader>(&v)) return !resource::buffer_bytes(object_of(s->resource));
  return false;
}

std::optional<std::string> device_removed() {
  ID3D12Device* const dev = device();
  if (dev == nullptr) return std::nullopt;
  // A plain query.
  const HRESULT reason = dev->GetDeviceRemovedReason();
  if (SUCCEEDED(reason)) return std::nullopt;
  return hresult_text(reason);
}

std::string near_heaps(u64 va) {
  std::lock_guard lock(g_ranges_mu);
  std::string text;
  for (const GpuRange& r : g_ranges) {
    const char* const kind = r.sampler ? "sampler" : "view";
    std::string place;
    if (va < r.start)
      place = std::format("{:#x} below", r.start - va);
    else if (va < r.start + r.bytes)
      place = std::format("inside, slot {}", (va - r.start) / r.step);
    else
      place = std::format("{:#x} past its end (slot {})", va - r.start - r.bytes, (va - r.start) / r.step);
    text += std::format("; {} heap {:#x}+{:#x}: {}", kind, r.start, r.bytes, place);
  }
  return text;
}

void probe_view_limit() {
  std::lock_guard lock(g_probe_mu);
  if (g_probed) return;
  g_probed = true;
  ID3D12Device* const dev = device();
  if (dev == nullptr) return;
  const auto fits_heap = [&](u32 count) {
    // Plain heap creation; the heap is released at once.
    const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, count,
                                          D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    ID3D12DescriptorHeap* heap = nullptr;
    const bool made = SUCCEEDED(dev->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)));
    if (heap != nullptr) heap->Release();
    return made;
  };
  const u32 views = fits_heap(kUncappedViews) ? kUncappedViews : kPortableViews;
  LARP_LOG(Info, "gpu",
           "host view heaps: hold this many views, view indices are clamped to the null slot at the end from the "
           "first shader on",
           log_arg("views", views));
  set_view_heap_limit(views - 1);
  const u32 title_slots = title_end(views);
  LARP_LOG(Debug, "gpu",
           "descriptor tables as lists of view slots: the title's slots end at a null slot; the single slots and the "
           "staged views follow",
           log_arg("title_slots", title_slots), log_arg("singles", kSingles), log_arg("staged", kStaged));
  set_view_title_limit(title_slots);
}

// ---- Pure parts ----

std::optional<RawWindow> raw_window(u64 offset, u64 first, u32 count, u32 element) noexcept {
  if (element == 0) return std::nullopt;
  const u64 most = std::numeric_limits<u64>::max();
  if (first > most / element) return std::nullopt;
  const u64 scaled = first * element;
  if (scaled > most - offset) return std::nullopt;
  const u64 start = scaled + offset;
  const u64 bytes = u64{count} * u64{element};
  if (start % 4 != 0 || bytes % 4 != 0) return std::nullopt;
  const u64 shift = start % 16;
  u32 dwords = 0;
  if (bytes != 0) {
    const u64 n = (shift + bytes) / 4;
    if (n > std::numeric_limits<u32>::max()) return std::nullopt;
    dwords = static_cast<u32>(n);
  }
  return RawWindow{(start - shift) / 4, dwords, static_cast<u32>(shift)};
}

bool buffer_view_ok(u32 format, u64 first, u32 count, u32 stride, bool raw, u64 width) noexcept {
  u64 element;
  if (raw) {
    // raw: R32 typeless, counted in dwords, starting on 16 bytes
    if (format != static_cast<u32>(DXGI_FORMAT_R32_TYPELESS) || stride != 0 || first % 4 != 0) return false;
    element = 4;
  } else if (stride > 0) {
    // structured: no format, a stride the host takes
    if (format != 0 || stride > 2048 || stride % 4 != 0) return false;
    element = stride;
  } else {
    // typed: a format with a size that is not typeless
    const auto e = formats::element(format);
    if (!e || e->second != 1 || format == 0 || typeless(format) || e->first == 0) return false;
    element = e->first;
  }
  if (count == 0) return false;
  const u64 most = std::numeric_limits<u64>::max();
  if (first > most - count) return false;
  const u64 last = first + count;
  if (last > most / element) return false;
  return last * element <= width;
}

u32 elements_inside(u64 first, u32 count, u64 element, u64 width) noexcept {
  const u64 fit = width / std::max<u64>(element, 1);
  const u64 room = fit > first ? fit - first : 0;
  if (room == 0 || room > std::numeric_limits<u32>::max()) return count;
  return std::min(count, static_cast<u32>(room));
}

u32 constant_bytes(u32 size) noexcept {
  constexpr u32 kLargest = 64 << 10;
  return (std::min(size, kLargest) + 255) / 256 * 256;
}

std::optional<u32> typeless_as_float(u32 format) noexcept {
  switch (static_cast<DXGI_FORMAT>(format)) {
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return static_cast<u32>(DXGI_FORMAT_R32G32B32A32_FLOAT);
    case DXGI_FORMAT_R32G32B32_TYPELESS: return static_cast<u32>(DXGI_FORMAT_R32G32B32_FLOAT);
    case DXGI_FORMAT_R32G32_TYPELESS: return static_cast<u32>(DXGI_FORMAT_R32G32_FLOAT);
    case DXGI_FORMAT_R32_TYPELESS: return static_cast<u32>(DXGI_FORMAT_R32_FLOAT);
    default: return std::nullopt;
  }
}

std::optional<std::pair<u64, u64>> buffer_range(const View& v) {
  u64 base;
  std::array<u32, 10> words;
  if (const auto* const s = std::get_if<Shader>(&v)) {
    if (!s->desc) return std::nullopt;
    const auto bytes = resource::buffer_bytes(object_of(s->resource));
    if (!bytes) return std::nullopt;
    base = reinterpret_cast<u64>(bytes->first);
    words = *s->desc;
  } else if (const auto* const u = std::get_if<Unordered>(&v)) {
    if (!u->desc) return std::nullopt;
    const auto bytes = resource::buffer_bytes(object_of(u->resource));
    if (!bytes) return std::nullopt;
    return unordered_range(reinterpret_cast<u64>(bytes->first), *u->desc);
  } else if (const auto* const p = std::get_if<Placed>(&v)) {
    if (p->resource[0] != kBuffer) return std::nullopt;
    if (p->unordered) return unordered_range(address_of(p->desc), first_ten(p->desc));
    base = address_of(p->desc);
    words = first_ten(p->desc);
  } else {
    return std::nullopt;
  }
  const D3D12_SHADER_RESOURCE_VIEW_DESC desc = srv_desc(words);
  const u64 element = element_size(desc);
  return std::pair<u64, u64>(base + desc.Buffer.FirstElement * element, u64{desc.Buffer.NumElements} * element);
}

std::optional<std::pair<u64, u64>> buffer_extent(const View& v) {
  const auto saturating_add = [](u64 a, u64 b) { return a > std::numeric_limits<u64>::max() - b ? ~u64{0} : a + b; };
  if (const auto* const p = std::get_if<Placed>(&v)) {
    if (p->resource[0] != kBuffer) return std::nullopt;
    // The resource description's width, cut to the buffer it pads (shadow::view_extent).
    const u64 base = address_of(p->desc);
    const u64 width = u64{p->resource[4]} | u64{p->resource[5]} << 32;
    const auto read = buffer_range(v);
    const u64 read_end = read ? saturating_add(read->first, read->second) : saturating_add(base, width);
    const auto f = hooks().shadow_view_extent;
    return std::pair<u64, u64>(base, f != nullptr ? f(base, width, read_end) : width);
  }
  usize named;
  if (const auto* const s = std::get_if<Shader>(&v); s != nullptr && s->desc)
    named = s->resource;
  else if (const auto* const u = std::get_if<Unordered>(&v); u != nullptr && u->desc)
    named = u->resource;
  else
    return std::nullopt;
  const auto bytes = resource::buffer_bytes(object_of(named));
  if (!bytes) return std::nullopt;
  return std::pair<u64, u64>(reinterpret_cast<u64>(bytes->first), bytes->second);
}

std::optional<Watched> buffer_copy_watched(const View& v) {
  const auto saturating_add = [](u64 a, u64 b) { return a > std::numeric_limits<u64>::max() - b ? ~u64{0} : a + b; };
  const auto range = buffer_range(v);
  if (!range || range->second == 0) return std::nullopt;
  const auto [address, len] = *range;
  const auto extent = buffer_extent(v);
  const u64 range_end = saturating_add(address, len);
  Watched w;
  w.watch = extent ? std::pair<u64, u64>(std::min(extent->first, address),
                                         std::max(saturating_add(extent->first, std::max<u64>(extent->second, 1)),
                                                  range_end))
                   : std::pair<u64, u64>(address, range_end);
  // (The console is lax: a view may begin past its buffer's end.)
  if (extent && address >= extent->first && address - extent->first < std::max<u64>(extent->second, 1))
    if (Shadow shadow = shadow_found(extent->first, extent->second)) {
      w.copy = BufferCopy{std::move(shadow), address, len, *extent};
      return w;
    }
  if (Shadow shadow = shadow_found(address, len)) w.copy = BufferCopy{std::move(shadow), address, len, {address, len}};
  return w;
}

std::optional<BufferCopy> buffer_copy_by(const View& v) {
  auto watched = buffer_copy_watched(v);
  if (!watched) return std::nullopt;
  return std::move(watched->copy);
}

bool in_texture(ID3D12Resource* texture, const std::array<u32, 10>& words, usize at, bool unordered) {
  const D3D12_RESOURCE_DESC d = texture->GetDesc();
  const u32 mips = std::max<u32>(d.MipLevels, 1);
  const u32 depth = std::max<u32>(d.DepthOrArraySize, 1);
  const auto within = [](u32 first, u32 count, u32 of) {
    return first < of && (count == ~u32{0} || (count > 0 && count <= of - first));
  };
  const u32 dimension = words[1];
  bool ok = true;
  if (unordered) {
    const u32 mip = words[at];
    switch (dimension) {
      // Texture1D, Texture2D.
      case 2:
      case 4: ok = mip < mips; break;
      // Their arrays.
      case 3:
      case 5: ok = mip < mips && within(words[at + 1], words[at + 2], depth); break;
      // Texture3D: slices of the mip.
      case 8:
        ok = mip < mips && within(words[at + 1], words[at + 2], std::max<u32>(depth >> std::min<u32>(mip, 31), 1));
        break;
      default: break;
    }
  } else {
    switch (dimension) {
      // Texture1D, Texture2D, Texture3D, a cube.
      case 2:
      case 4:
      case 8:
      case 9: ok = within(words[at], words[at + 1], mips); break;
      // Texture1D and Texture2D arrays.
      case 3:
      case 5: ok = within(words[at], words[at + 1], mips) && within(words[at + 2], words[at + 3], depth); break;
      default: break;
    }
  }
  if (!ok) {
    static std::atomic<u32> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 64)
      LARP_LOG_RATE(Warn, 64, 0xFFFF, "gpu",
                    "texture view: of a mip or slice its host texture does not have, left null",
                    log_arg("unordered", unordered), log_arg("dimension", dimension), log_arg("w4", words[4]),
                    log_arg("w5", words[5]), log_arg("w6", words[6]), log_arg("w7", words[7]),
                    log_arg("width", d.Width), log_arg("height", d.Height),
                    log_arg("depth_or_array", d.DepthOrArraySize), log_arg("mips", d.MipLevels),
                    log_arg("format", static_cast<u32>(d.Format)));
  }
  return ok;
}

std::expected<std::pair<u64, u32>, NotFed> fed_bytes(const std::array<u32, 14>& resource,
                                                     const std::array<u32, 16>& desc) {
  const D3D12_SHADER_RESOURCE_VIEW_DESC host = srv_desc(first_ten(desc));
  const D3D12_BUFFER_SRV& b = host.Buffer;
  // As buffer_srv_on tells the untyped views it makes raw (raw_window).
  const bool raw = host.Format == DXGI_FORMAT_R32_TYPELESS && (b.Flags & D3D12_BUFFER_SRV_FLAG_RAW) != 0;
  const bool structured = host.Format == DXGI_FORMAT_UNKNOWN && b.StructureByteStride > 0;
  if (!raw && !structured) return std::unexpected(NotFed::Typed);
  const u64 most = std::numeric_limits<u64>::max();
  const u64 base = address_of(desc);
  const u64 width = u64{resource[4]} | u64{resource[5]} << 32;
  const u64 element = element_size(host);
  const u64 skipped = element != 0 && b.FirstElement > most / element ? most : b.FirstElement * element;
  const u64 read = base > most - skipped ? most : base + skipped;
  const u64 bytes = u64{b.NumElements} * element;
  const HostHooks& h = hooks();
  if (bytes == 0 || bytes > std::numeric_limits<u32>::max() || h.heapfeed_copy_holding == nullptr ||
      !h.heapfeed_copy_holding(base, std::max<u64>(width, 1)) || h.heapfeed_holds == nullptr ||
      !h.heapfeed_holds(read, bytes))
    return std::unexpected(NotFed::Outside);
  return std::pair<u64, u32>(read, static_cast<u32>(bytes));
}

// ---- Making a view ----

std::optional<MadeView> make(const View& v, usize at) {
  ID3D12Device* const dev = device();
  if (dev == nullptr) return std::nullopt;
  const HostHooks& h = hooks();
  if (const auto* const c = std::get_if<Constant>(&v)) {
    const Shadow shadow = h.shadow_find != nullptr ? h.shadow_find(c->address, u64{c->size}) : nullptr;
    if (shadow == nullptr) return std::nullopt;
    const u64 gpu = h.shadow_gpu != nullptr ? h.shadow_gpu(shadow.get(), c->address) : 0;
    if (gpu % 256 != 0) {
      LARP_LOG_ONCE(Warn, "gpu", "constant view: not on 256 bytes on the host, not made",
                    log_arg("address", c->address));
      return std::nullopt;
    }
    const D3D12_CONSTANT_BUFFER_VIEW_DESC desc{gpu, constant_bytes(c->size)};
    // A slot of our heap; the range lies in the host copy.
    dev->CreateConstantBufferView(&desc, cpu_handle(at));
    return MadeView{Kept(shadow_buffer(shadow)), 0};
  }
  if (const auto* const s = std::get_if<Shader>(&v)) {
    const This named = object_of(s->resource);
    if (const std::shared_ptr<resource::HostTexture> copy = resource::host_copy(named)) {
      ID3D12Resource* const texture = copy->texture;
      std::optional<D3D12_SHADER_RESOURCE_VIEW_DESC> desc;
      if (s->desc) desc = srv_desc(*s->desc);
      if (!fits(texture, desc ? &desc->Format : nullptr, false, copy->casts())) return std::nullopt;
      if (desc && !in_texture(texture, view_words(*desc), 4, false)) return std::nullopt;
      // A live texture and a slot of our heap.
      dev->CreateShaderResourceView(texture, desc ? &*desc : nullptr, cpu_handle(at));
      return MadeView{Kept(texture), 0};
    }
    const auto bytes = resource::buffer_bytes(named);
    if (bytes && s->desc) return buffer_srv(reinterpret_cast<u64>(bytes->first), bytes->second, srv_desc(*s->desc), at);
    return std::nullopt;
  }
  if (const auto* const u = std::get_if<Unordered>(&v)) {
    const This named = object_of(u->resource);
    ID3D12Resource* texture = resource::host_resource(named);
    if (texture == nullptr) {
      const auto bytes = resource::buffer_bytes(named);
      if (bytes && u->desc)
        return buffer_uav(reinterpret_cast<u64>(bytes->first), bytes->second, uav_desc(*u->desc), at);
      return std::nullopt;
    }
    // The first such views of depth textures are logged as the title
    // describes them (format, dimension, then mip, slices and plane): they
    // say which planes shaders write, and as what.
    if (resource::depth_and_unordered(named)) {
      static std::atomic<u32> logged{0};
      if (logged.fetch_add(1, std::memory_order_relaxed) < 512) {
        const std::array<u32, 10> w = u->desc.value_or(std::array<u32, 10>{});
        LARP_LOG_RATE(Debug, 255, 0xFFFF, "gpu", "unordered texture view: of a depth texture",
                      log_arg("resource", u->resource), log_arg("described", u->desc.has_value()),
                      log_arg("format", w[0]), log_arg("dimension", w[1]), log_arg("w2", w[2]), log_arg("w3", w[3]),
                      log_arg("w4", w[4]));
      }
    }
    std::optional<D3D12_UNORDERED_ACCESS_VIEW_DESC> desc;
    if (u->desc) desc = uav_desc(*u->desc);
    // A depth texture's unordered access is its colour twin's: the host
    // gives a depth texture none.
    ID3D12Resource* twin = resource::twin_resource(named);
    std::optional<D3D12_UNORDERED_ACCESS_VIEW_DESC> twin_view;
    if (twin != nullptr) twin_view = twin_uav(twin, desc ? &*desc : nullptr);
    if (!twin_view) {
      // A view of the depth plane of a texture with a stencil plane: of
      // that plane's own twin.
      twin = resource::twin_plane_resource(named);
      if (twin != nullptr) twin_view = twin_uav(twin, desc ? &*desc : nullptr);
    }
    if (twin_view) {
      desc = twin_view;
      texture = twin;
    }
    if (!fits(texture, desc ? &desc->Format : nullptr, true, {})) return std::nullopt;
    if (desc && !in_texture(texture, view_words(*desc), 2, true)) return std::nullopt;
    // A live texture and a slot of our heap.
    dev->CreateUnorderedAccessView(texture, nullptr, desc ? &*desc : nullptr, cpu_handle(at));
    return MadeView{Kept(texture), 0};
  }
  if (const auto* const s = std::get_if<Sampler>(&v)) {
    // 13 words in the host's layout.
    D3D12_SAMPLER_DESC desc;
    std::memcpy(&desc, s->desc.data(), sizeof desc);
    // A slot of our sampler heap.
    dev->CreateSampler(&desc, cpu_handle(at));
    return MadeView{};
  }
  if (const auto* const s = std::get_if<ConsoleSampler>(&v)) {
    const sampler::HostDesc console = sampler::console(s->desc);
    D3D12_SAMPLER_DESC desc;
    std::memcpy(&desc, &console, sizeof desc);
    // A slot of our sampler heap.
    dev->CreateSampler(&desc, cpu_handle(at));
    return MadeView{};
  }
  const Placed& p = std::get<Placed>(v);
  if (takes(v)) {
    auto event = make_event(v, at);
    if (!event) return std::nullopt;
    return MadeView{std::move(event->first), 0};
  }
  if (const auto shown = placed_texture_with(v, true)) return make(*shown, at);
  if (p.resource[0] != kBuffer) {
    // shortcut: unordered access to a texture the title placed itself is
    // not mirrored; give it a resource as shader views of such textures get
    // when a dispatch writes one.
    LARP_LOG_ONCE(Warn, "gpu", "unordered texture view: of a texture the title placed, not mirrored, not made",
                  log_arg("dimension", p.resource[0]));
    return std::nullopt;
  }
  // The resource description's width, after the alignment, cut to the
  // buffer it pads (buffer_extent).
  const auto extent = buffer_extent(v);
  if (!extent) return std::nullopt;
  const std::array<u32, 10> words = first_ten(p.desc);
  return p.unordered ? buffer_uav(extent->first, extent->second, uav_desc(words), at)
                     : buffer_srv(extent->first, extent->second, srv_desc(words), at);
}

std::optional<View> placed_texture(const View& v) { return placed_texture_with(v, false); }

TextureSide TextureSide::of(const View& v, bool placed) {
  TextureSide side;
  if (const auto* const s = std::get_if<Shader>(&v)) {
    const This named = object_of(s->resource);
    side.cast = placed && !resource::made_for_views(named);
    side.copy = resource::host_side(named).host;
    if (const This source = resource::alias_of(named)) side.alias = reinterpret_cast<usize>(source);
  } else if (const auto* const u = std::get_if<Unordered>(&v)) {
    resource::Made made = resource::host_side(object_of(u->resource));
    if (made) {
      side.copy = std::move(made.host);
      side.twin = std::move(made.twin);
    }
  }
  return side;
}

std::optional<TextureUse> texture_use(const View& v) {
  std::optional<View> placed = placed_texture(v);
  const View& shown = placed ? *placed : v;
  bool texture = false;
  if (std::holds_alternative<Shader>(shown) || std::holds_alternative<Unordered>(shown)) {
    const usize named = resources(shown)[0];
    texture = named != 0 && !resource::buffer_bytes(object_of(named));
  } else if (const auto* const p = std::get_if<Placed>(&shown)) {
    texture = !p->unordered && p->resource[0] != kBuffer;
  }
  if (!texture) return std::nullopt;
  TextureSide side = TextureSide::of(shown, placed.has_value());
  return TextureUse{std::move(placed), std::move(side)};
}

void null_for(const View& v, usize at) {
  ID3D12Device* const dev = device();
  if (dev == nullptr) return;
  const auto buffer_object = [](usize r) { return resource::buffer_bytes(object_of(r)).has_value(); };
  // Unordered views: whether a buffer, and the title's view dimension.
  bool buffer;
  std::optional<u32> dimension;
  if (const auto* const u = std::get_if<Unordered>(&v)) {
    buffer = buffer_object(u->resource) || (u->desc && (*u->desc)[1] == 1);
    if (u->desc) dimension = (*u->desc)[1];
  } else if (const auto* const p = std::get_if<Placed>(&v)) {
    if (!p->unordered) {
      if (p->resource[0] == 1) return null_buffer_view(at);
      return null_like(first_ten(p->desc), at);
    }
    buffer = p->resource[0] == 1;
    dimension = p->desc[1];
  } else if (const auto* const s = std::get_if<Shader>(&v)) {
    // Shader views of buffers read nothing through a null buffer view: a
    // null 2D view where the shader expects a buffer is a mismatch the
    // hardware does not survive in general (GPU-based validation reports it).
    if (buffer_object(s->resource) || (s->desc && (*s->desc)[1] == 1)) return null_buffer_view(at);
    // Textures: a null view of the title's dimension (1D, arrays, 3D,
    // cubes), not always 2D.
    if (s->desc) return null_like(*s->desc, at);
    return null_view(at);
  } else if (std::holds_alternative<Constant>(v)) {
    const D3D12_CONSTANT_BUFFER_VIEW_DESC desc{};
    // A slot of our heap; a zero location makes a null view.
    dev->CreateConstantBufferView(&desc, cpu_handle(at));
    return;
  } else {
    return null_view(at);
  }
  D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
  if (buffer) {
    desc.Format = DXGI_FORMAT_R32_UINT;
    desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
  } else {
    desc = null_uav_desc(dimension);
  }
  // A slot of our heap; a null resource is allowed with a desc.
  dev->CreateUnorderedAccessView(nullptr, nullptr, &desc, cpu_handle(at));
}

// shortcut: slots with no view at all (kind unknown) get this null 2D view;
// null buffer views there did not stop the world's low-address page faults,
// so they are not the cause.
void null_view(usize at) {
  ID3D12Device* const dev = device();
  if (dev == nullptr) return;
  D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  desc.Texture2D.MipLevels = 1;
  // A slot of our heap; a null resource is allowed with a desc.
  dev->CreateShaderResourceView(nullptr, &desc, cpu_handle(at));
}

// ---- The host heap ----

// What a slot shows, under its own lock (zeroed: unlocked, nothing).
struct HostHeap::Slot {
  SRWLOCK lock;
  ID3D12Resource* resource;
};

namespace {

// The key in `made` of a slot that shows a view made from its record while
// that record names another texture now (make_from): a key no record has
// (generation 0, which no record of a table entry carries and no record of
// another kind can: their generations carry the kind's bits), and not 0,
// which is a slot that shows nothing.
constexpr u64 kRemadeAway = ~u32{0};

struct SlotLock {
  explicit SlotLock(SRWLOCK& l) noexcept : lock(l) { AcquireSRWLockExclusive(&lock); }
  ~SlotLock() { ReleaseSRWLockExclusive(&lock); }
  SlotLock(const SlotLock&) = delete;
  SlotLock& operator=(const SlotLock&) = delete;
  SRWLOCK& lock;
};

}  // namespace

std::unique_ptr<HostHeap> HostHeap::make(bool sampler, u32 count) {
  ID3D12Device* const dev = device();
  if (dev == nullptr) return nullptr;
  const HostHooks& h = hooks();
  const D3D12_DESCRIPTOR_HEAP_TYPE kind =
      sampler ? D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER : D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  HRESULT error = S_OK;
  const auto make_heap = [&](u32 n) -> ID3D12DescriptorHeap* {
    // (A view heap's memory is in no pool of the account: the system's
    // figures around its making say what it takes.)
    if (!sampler && h.log_video_memory != nullptr)
      h.log_video_memory(std::format("right before a view heap of {} is made", n).c_str());
    // Plain heap creation.
    const D3D12_DESCRIPTOR_HEAP_DESC desc{kind, n, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    ID3D12DescriptorHeap* made = nullptr;
    error = dev->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&made));
    if (!sampler && h.log_video_memory != nullptr) h.log_video_memory("right after that view heap is made");
    return SUCCEEDED(error) ? made : nullptr;
  };
  // A view heap: a null slot, the single slots and the staged views past the title's.
  const u32 extra = sampler ? 0 : 1 + kSingles + kStaged;
  // A view heap ends at the null slot shaders clamp view indices to
  // (probe_view_limit), whatever the title's own count: the title's slots,
  // then the lists' ones, then null up to and with that slot.
  if (!sampler) probe_view_limit();
  const u32 null = sampler ? 0 : view_heap_limit();
  ID3D12DescriptorHeap* heap = nullptr;
  u32 fitted = count, size;
  if (sampler) {
    // A sampler heap of the most a host takes, whatever the title's count:
    // shaders that pick a sampler by an index they compute clamp it to
    // 2,047, and an index past a smaller heap read what the host had after
    // it. The slots past the title's hold a plain sampler.
    size = std::max(count, kSamplers);
    heap = make_heap(size);
    if (heap != nullptr) {
      // A live heap; slots inside it.
      const usize first = heap->GetCPUDescriptorHandleForHeapStart().ptr;
      const usize step = dev->GetDescriptorHandleIncrementSize(kind);
      D3D12_SAMPLER_DESC plain{};
      plain.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
      plain.AddressU = plain.AddressV = plain.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
      plain.MaxLOD = std::numeric_limits<f32>::max();
      plain.MaxAnisotropy = 1;
      for (u32 i = count; i < size; ++i) dev->CreateSampler(&plain, cpu_handle(first + usize{i} * step));
    }
  } else if (null == 0) {
    size = count + extra;
    heap = make_heap(size);
  } else {
    size = null + 1;
    // The title's slots end where the translator was told.
    const u32 title_slots = title_end(size);
    if (count > title_slots)
      LARP_LOG(Warn, "gpu", "host view heap: title slots past its title slots' end read a null slot",
               log_arg("count", count), log_arg("end", title_slots));
    fitted = std::min(count, title_slots);
    heap = make_heap(size);
  }
  if (heap == nullptr) {
    LARP_LOG(Warn, "gpu", "host descriptor heap: not made", log_arg("error", hresult_text(error)),
             log_arg("count", count), log_arg("size", size), log_arg("sampler", sampler));
    return nullptr;
  }
  std::unique_ptr<HostHeap> made(new HostHeap());
  HostHeap& hh = *made;
  hh.heap_ = heap;
  // A live heap.
  hh.cpu_ = heap->GetCPUDescriptorHandleForHeapStart().ptr;
  hh.step_ = dev->GetDescriptorHandleIncrementSize(kind);
  LARP_LOG(Debug, "gpu", "host descriptor heap: made", log_arg("count", fitted), log_arg("sampler", sampler));
  // A live shader-visible heap.
  hh.gpu_ = heap->GetGPUDescriptorHandleForHeapStart().ptr;
  {
    std::lock_guard lock(g_ranges_mu);
    g_ranges.push_back({hh.gpu_, u64{size} * u64{hh.step_}, u64{hh.step_}, sampler});
  }
  const auto table = [&](const char* what, Kept& buffer, u64& gpu, u8*& data) {
    if (sampler) return false;
    const u64 bytes = u64{kSlotStridesCount} * 4;
    // Read by shaders, only written by the CPU: in the card's memory, as
    // the lists' scratch memory.
    ID3D12Resource* got = nullptr;
    const bool there = (h.card_mapped_buffer != nullptr && h.card_mapped_buffer(bytes, &got, &data)) ||
                       (h.upload_buffer != nullptr && h.upload_buffer(bytes, &got, &data));
    if (!there) return false;
    buffer = Kept::adopt(got);
    // The buffer's whole mapping; a live buffer.
    std::memset(data, 0, static_cast<usize>(bytes));
    gpu = got->GetGPUVirtualAddress();
    if (h.name != nullptr) h.name(got, what);
    return true;
  };
  u8* strides_data = nullptr;
  if (table("element strides by view heap slot", hh.strides_, hh.strides_gpu_, strides_data))
    hh.strides_data_ = reinterpret_cast<u32*>(strides_data);
  u8* shifts_data = nullptr;
  if (table("raw view shifts by view heap slot", hh.shifts_buffer_, hh.shifts_gpu_, shifts_data))
    hh.shifts_ = std::make_shared<Shifts>(reinterpret_cast<u32*>(shifts_data));
  // A view heap: [0, count) the title's, `title_null` null, the single
  // slots, the staged views, null to the end.
  hh.count_ = fitted;
  hh.sampler_ = sampler;
  if (sampler) {
    hh.dynamic_ = 0;
    hh.dynamic_base_ = fitted;
  } else {
    hh.dynamic_ = kSingles;
    hh.dynamic_base_ = (null == 0 ? fitted : title_end(size)) + 1;
  }
  const u32 slots_end = sampler ? fitted : hh.dynamic_base_ + kSingles + kStaged;
  // The dynamic slots that are never handed out. (A view heap's first
  // dynamic slot is the heap view's for good: heap_view.)
  constexpr u32 kFixed = 1;
  hh.made_.assign(fitted, 0);
  // (Zeroed: every slot unlocked and showing nothing; pages are the
  // system's until a slot is used.)
  hh.kept_ = static_cast<Slot*>(std::calloc(std::max<usize>(slots_end, 1), sizeof(Slot)));
  if (hh.kept_ == nullptr) std::abort();
  hh.kept_count_ = slots_end;
  hh.taken_.assign(hh.dynamic_, false);
  for (u32 i = 0; i < std::min(kFixed, hh.dynamic_); ++i) hh.taken_[i] = true;
  hh.free_.store(hh.dynamic_ > kFixed ? hh.dynamic_ - kFixed : 0, std::memory_order_relaxed);
  // A slot never written is undefined: shaders reading one (a slot the
  // title wrote in a way we do not know, or a table entry no used-resource
  // entry names) read a wild address. Every slot starts null instead.
  const auto started = std::chrono::steady_clock::now();
  hh.fill_null(static_cast<i32>(kind), size);
  LARP_LOG(Debug, "gpu", "host descriptor heap: its slots made null",
           log_arg("ms", std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count()));
  if (!sampler && h.stage_use_region != nullptr)
    h.stage_use_region(hh.heap_, hh.cpu_, hh.step_, hh.dynamic_base_ + kSingles, kStaged, hh.shifts_);
  return made;
}

HostHeap::~HostHeap() {
  if (kept_ != nullptr) {
    for (u32 i = 0; i < kept_count_; ++i)
      if (kept_[i].resource != nullptr) kept_[i].resource->Release();
    std::free(kept_);
  }
  if (heap_ != nullptr) heap_->Release();
}

// Makes the first `total` slots null: one null slot in a CPU-side heap,
// doubled by copies to a block, the block copied over the heap.
void HostHeap::fill_null(i32 kind_number, u32 total) const {
  constexpr u32 kBlock = u32{1} << 16;
  ID3D12Device* const dev = device();
  if (dev == nullptr) return;
  const auto kind = static_cast<D3D12_DESCRIPTOR_HEAP_TYPE>(kind_number);
  // Plain heap creation and copies inside live heaps.
  const D3D12_DESCRIPTOR_HEAP_DESC desc{kind, kBlock, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  ID3D12DescriptorHeap* block = nullptr;
  if (const HRESULT hr = dev->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&block)); FAILED(hr) || block == nullptr) {
    LARP_LOG(Warn, "gpu", "host descriptor heap: its slots not made null", log_arg("error", hresult_text(hr)));
    return;
  }
  const D3D12_CPU_DESCRIPTOR_HANDLE first = block->GetCPUDescriptorHandleForHeapStart();
  const auto at = [&](u32 i) { return cpu_handle(first.ptr + usize{i} * usize{step_}); };
  if (sampler_)
    null_sampler(first.ptr);
  else
    null_view(first.ptr);
  for (u32 filled = 1; filled < kBlock;) {
    const u32 n = std::min(filled, kBlock - filled);
    dev->CopyDescriptorsSimple(n, at(filled), first, kind);
    filled += n;
  }
  for (u32 done = 0; done < total;) {
    const u32 n = std::min(kBlock, total - done);
    dev->CopyDescriptorsSimple(n, cpu_handle(cpu(done)), first, kind);
    done += n;
  }
  block->Release();
}

std::optional<u32> HostHeap::dynamic(u32 n) const {
  if (sampler_ || n == 0 || n > dynamic_) return std::nullopt;
  std::lock_guard lock(next_mu_);
  const bool enough =
      free_.load(std::memory_order_relaxed) >= n && n < too_long_.load(std::memory_order_relaxed);
  // Search from `next` on, then from the start.
  u32 run = 0;
  std::optional<u32> found;
  if (enough) {
    u32 last = ~u32{0};
    for (u32 k = 0; k < dynamic_; ++k) {
      const u32 at = next_ + k < dynamic_ ? next_ + k : next_ + k - dynamic_;
      // A run cannot wrap past the end.
      if (at != last + 1) run = 0;
      last = at;
      run = taken_[at] ? 0 : run + 1;
      if (run == n) {
        found = at + 1 - n;
        break;
      }
    }
  }
  if (!found) {
    if (enough && n < too_long_.load(std::memory_order_relaxed)) too_long_.store(n, std::memory_order_relaxed);
    LARP_LOG_ONCE(Warn, "gpu", "dynamic descriptor slots: no free run, what asked for it is not made",
                  log_arg("n", n));
    return std::nullopt;
  }
  for (u32 i = *found; i < *found + n; ++i) taken_[i] = true;
  free_.fetch_sub(n, std::memory_order_relaxed);
  next_ = (*found + n) % dynamic_;
  return dynamic_base_ + *found;
}

// The heap view is a raw view of the title's graphics heap fed in the card's
// memory (heapfeed: its card buffer, from the heap's title buffer's start),
// at the first dynamic slot of a view heap (the same number in every
// translated shader). It is made once, at the first ask after the card
// buffer is made, and never made again or let go: an offset a list names
// stands for the run. Memory outside it has no offset (none), nor has any
// memory before the card buffer is made, when the heap is not fed, or when
// the slot is not the one shaders know.
std::optional<u32> HostHeap::heap_view(u64 address, u32 size) const {
  const auto within = [&](u64 first, u64 last) -> std::optional<u32> {
    if (address >= first && address + u64{size} <= last && (address - first) % 16 == 0)
      return static_cast<u32>((address - first) / 16);
    return std::nullopt;
  };
  // (The end is stored last: with it, the start is there.)
  const u64 last = heap_view_[1].load(std::memory_order_acquire);
  const u64 first = heap_view_[0].load(std::memory_order_acquire);
  if (last != 0) return within(first, last);
  // (Tried and not made.)
  if (first == ~u64{0}) return std::nullopt;
  if (sampler_ || dynamic_ == 0) return std::nullopt;
  // larp_shader::emit::heap_view_slot: the slot after the title's null slot.
  const u32 heap_view_slot = view_title_limit() + 1;
  if (dynamic_base_ != heap_view_slot) {
    LARP_LOG_ONCE(Warn, "gpu",
                  "heap view: none in a view heap whose first dynamic slot is not the slot shaders read it at, its "
                  "tables' constants are read through views made at each bind",
                  log_arg("first_dynamic", dynamic_base_), log_arg("slot", heap_view_slot));
    return std::nullopt;
  }
  std::lock_guard lock(heap_view_mu_);
  if (heap_view_tried_) {
    const u64 e = heap_view_[1].load(std::memory_order_acquire);
    const u64 s = heap_view_[0].load(std::memory_order_acquire);
    return e != 0 ? within(s, e) : std::nullopt;
  }
  // The heap fed in the card's memory (heapfeed): a raw view of its card
  // buffer, from the heap's title buffer's start. Its callers ask only for
  // bytes of a fed copy, so the card buffer is made; none if it is not (a
  // later ask makes the view).
  ID3D12Resource* card = nullptr;
  u64 from = 0, len = 0;
  const auto f = hooks().heapfeed_card_buffer;
  if (f == nullptr || !f(&card, &from, &len)) return std::nullopt;
  const Kept buffer = Kept::adopt(card);
  heap_view_tried_ = true;
  len = std::min(len, kConstantsReach);
  raw_at(dynamic_base_, buffer.get(), 0, len);
  LARP_LOG(Debug, "gpu",
           "heap view: a raw view of the title's graphics heap fed in the card's memory at a view heap slot; tables' "
           "constants there are read through it by offset",
           log_arg("from", from), log_arg("len", len), log_arg("slot", dynamic_base_));
  heap_view_[0].store(from, std::memory_order_release);
  heap_view_[1].store(from + len, std::memory_order_release);
  return within(from, from + len);
}

std::optional<u64> HostHeap::strides_gpu() const noexcept {
  return strides_ ? std::optional<u64>(strides_gpu_) : std::nullopt;
}
std::optional<u64> HostHeap::shifts_gpu() const noexcept {
  return shifts_ != nullptr ? std::optional<u64>(shifts_gpu_) : std::nullopt;
}

void HostHeap::set_shift(u32 index, u32 shift) const noexcept { write_shift(shifts_.get(), index, shift); }

// The linger's end is decided without this lock (texevents::lingered), and a
// making on a recording thread may come between that and this: one that
// begins a hold of the slot on the released texture it shows, or makes the
// slot again of that texture. Made null after it, the slot would read null
// to every bind until the hold ends. Every making holds this lock from its
// read of the record to the end of its judgement, so the registry is asked
// again under it whether the linger is still over (texevents::linger_over),
// and the slot is made null only then: the decision and the null are one
// step to every making.
bool HostHeap::unmake_shown(u32 index, u64 handle, ID3D12Resource* texture) const {
  std::lock_guard lock(made_mu_);
  bool shows = false;
  if (index < kept_count_) {
    const SlotLock slot(kept_[index].lock);
    shows = kept_[index].resource != nullptr && kept_[index].resource == texture;
  }
  if (!shows) return false;
  if (const auto f = hooks().texevents_linger_over; f != nullptr && !f(handle)) return false;
  unmake(made_, index);
  return true;
}

bool HostHeap::keeps(u32 index) const {
  if (index >= kept_count_) return false;
  const SlotLock slot(kept_[index].lock);
  return kept_[index].resource != nullptr;
}

void HostHeap::apart(void (*f)(void* context), void* context) const {
  std::lock_guard lock(made_mu_);
  f(context);
}

// Makes host slot `index` null again, as it is before its view is made: a
// null view of the kind it held.
void HostHeap::unmake(std::vector<u64>& made, u32 index) const {
  if (index >= made.size()) return;
  const u64 key = std::exchange(made[index], 0);
  if (key == 0) return;
  if (const auto v = view_at(static_cast<u32>(key), static_cast<u32>(key >> 32)))
    null_for(*v, cpu(index));
  else
    null_view(cpu(index));
  keep(index, Kept{});
}

std::vector<u32> HostHeap::buffer_slots() const {
  std::lock_guard lock(buffers_mu_);
  return {buffers_.begin(), buffers_.end()};
}

std::vector<u32> HostHeap::buffer_changes() const {
  std::lock_guard lock(changed_mu_);
  std::vector<u32> taken(changed_.begin(), changed_.end());
  changed_.clear();
  return taken;
}

void HostHeap::buffer_slot_freed(u32 index) const {
  g_freed_slots[0].fetch_add(1, std::memory_order_relaxed);
  bool holds;
  {
    std::lock_guard lock(buffers_mu_);
    holds = buffers_.contains(index);
  }
  if (holds) {
    g_freed_slots[1].fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lock(changed_mu_);
    changed_.insert(index);
  }
}

// Records what title slot `index` now holds for shaders that pick buffers
// from the heap: its element stride in the table, and whether it is a
// buffer view at all.
void HostHeap::note_buffer(u32 index, const View* v) const {
  if (sampler_) return;
  // Counted: slots written with a placed texture view, and with a view of a
  // texture object.
  if (v != nullptr) {
    if (const auto* const p = std::get_if<Placed>(v); p != nullptr && !p->unordered && p->resource[0] != kBuffer)
      g_placed_texture_slots.fetch_add(1, std::memory_order_relaxed);
    else if (const auto* const s = std::get_if<Shader>(v);
             s != nullptr && !resource::buffer_bytes(object_of(s->resource)))
      g_object_texture_slots.fetch_add(1, std::memory_order_relaxed);
  }
  const std::optional<u32> stride = v != nullptr ? view_stride(*v) : std::nullopt;
  // Inside the mapping; shaders read it while we write (a dword, either
  // value is one the slot had).
  if (strides_data_ != nullptr && index < kSlotStridesCount)
    *static_cast<volatile u32*>(strides_data_ + index) = stride.value_or(0);
  std::lock_guard lock(buffers_mu_);
  bool was;
  if (stride) {
    buffers_.insert(index);
    was = true;
  } else {
    was = buffers_.erase(index) != 0;
  }
  if (was) {
    std::lock_guard changed_lock(changed_mu_);
    changed_.insert(index);
  }
}

void HostHeap::release(u32 first, u32 n) const {
  if (first < dynamic_base_) return;
  const u32 at = first - dynamic_base_;
  const u32 last = std::min(at + n, dynamic_);
  {
    std::lock_guard lock(next_mu_);
    if (at <= last && last <= taken_.size()) {
      u32 given = 0;
      for (u32 i = at; i < last; ++i) {
        given += taken_[i] ? 1 : 0;
        taken_[i] = false;
      }
      free_.fetch_add(given, std::memory_order_relaxed);
      too_long_.store(~u32{0}, std::memory_order_relaxed);
    }
  }
  // A list's slots keep nothing (the list holds what they show): what
  // another user of the slots kept goes here, not when the slot is next
  // written.
  const usize from = usize{dynamic_base_ + at};
  const usize to = from + (last > at ? usize{last - at} : 0);
  if (to > kept_count_) return;
  for (usize i = from; i < to; ++i) {
    ID3D12Resource* old;
    {
      const SlotLock slot(kept_[i].lock);
      old = std::exchange(kept_[i].resource, nullptr);
    }
    retire(old);
  }
}

void HostHeap::make_null(u32 index) const {
  if (sampler_)
    null_sampler(cpu(index));
  else
    null_view(cpu(index));
  set_shift(index, 0);
  if (!held_by_lists(index)) keep(index, Kept{});
}

Kept HostHeap::make_held(u32 index, const View& v) const {
  auto made = host::make(v, cpu(index));
  if (!made) null_for(v, cpu(index));
  set_shift(index, made ? made->shift : 0);
  return made ? std::move(made->kept) : Kept{};
}

void HostHeap::make_null_for(u32 index, const View& v) const {
  null_for(v, cpu(index));
  set_shift(index, 0);
}

// Slot `index` now views `resource` (or nothing of the host's).
void HostHeap::keep(u32 index, Kept resource) const {
  if (index >= kept_count_) return;
  ID3D12Resource* old;
  {
    const SlotLock slot(kept_[index].lock);
    old = std::exchange(kept_[index].resource, resource.release());
  }
  // A running submission may still read the old resource through this slot.
  retire(old);
}

// Slot `index` now views `resource`. A slot that held it already is left as
// it is: the views made at a bind are nearly all of one buffer (the fed
// heap's), and a reference taken and the old one retired for each is a count
// all recording threads write, and with a submission running a lock they
// share and an allocation.
void HostHeap::keep_shown(u32 index, ID3D12Resource* resource) const {
  if (index >= kept_count_) return;
  ID3D12Resource* old;
  {
    const SlotLock slot(kept_[index].lock);
    if (kept_[index].resource != nullptr && kept_[index].resource == resource) return;
    if (resource != nullptr) resource->AddRef();
    old = std::exchange(kept_[index].resource, resource);
  }
  // As in `keep`.
  retire(old);
}

void HostHeap::raw_at(u32 index, ID3D12Resource* buffer, u64 offset, u64 len) const {
  ID3D12Device* const dev = device();
  if (dev == nullptr) return;
  D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
  desc.Format = DXGI_FORMAT_R32_TYPELESS;
  desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
  desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  desc.Buffer.FirstElement = offset / 4;
  desc.Buffer.NumElements = static_cast<u32>(std::clamp<u64>(len / 4, 1, ~u32{0}));
  desc.Buffer.StructureByteStride = 0;
  desc.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
  if (const auto f = hooks().byteviews_srv)
    f(dev, buffer, &desc, 4, cpu(index));
  else
    dev->CreateShaderResourceView(buffer, &desc, cpu_handle(cpu(index)));
  set_shift(index, 0);
  keep_shown(index, buffer);
}

void HostHeap::null_raw_at(u32 index) const {
  null_buffer_view(cpu(index));
  set_shift(index, 0);
  keep(index, Kept{});
}

void HostHeap::raw_uav_at(u32 index, ID3D12Resource* buffer, u64 offset, u64 len) const {
  ID3D12Device* const dev = device();
  if (dev == nullptr) return;
  D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
  desc.Format = DXGI_FORMAT_R32_TYPELESS;
  desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
  desc.Buffer.FirstElement = offset / 4;
  desc.Buffer.NumElements = static_cast<u32>(std::clamp<u64>(len / 4, 1, ~u32{0}));
  desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
  // A slot of our heap and a live buffer covering the range.
  dev->CreateUnorderedAccessView(buffer, nullptr, &desc, cpu_handle(cpu(index)));
  set_shift(index, 0);
  keep_shown(index, buffer);
}

void HostHeap::null_raw_uav_at(u32 index) const {
  keep(index, Kept{});
  set_shift(index, 0);
  ID3D12Device* const dev = device();
  if (dev == nullptr) return;
  D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
  desc.Format = DXGI_FORMAT_R32_TYPELESS;
  desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
  desc.Buffer.NumElements = 1;
  desc.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
  // A slot of our heap; a null resource is allowed with a desc.
  dev->CreateUnorderedAccessView(nullptr, nullptr, &desc, cpu_handle(cpu(index)));
}

void HostHeap::remake(u32 index, u64 handle, By by) const { (void)make_from(index, handle, by, true); }

std::optional<View> HostHeap::mirror_by(u32 index, u64 handle, By by) const {
  return make_from(index, handle, by, false);
}

// mirror_by; `again`: the record is taken for changed whether it is or not
// (remake).
//
// The record is read under the lock over `made` and judged under it to the
// end: a making that read it before the lock could make the slot from a
// record older than the one a making on another thread made it from
// meanwhile, and the layer's writes of a record the slot's own
// (event_record) are made under it.
//
// `made` keeps the key of the record each slot was last made from: 0 for a
// slot null or left for later, kRemadeAway for one that shows a view made
// from its record although that record names another texture now (kept on it
// by a hold, texevents::hold): any making of the record makes the slot, and
// a record of no view makes it null.
std::optional<View> HostHeap::make_from(u32 index, u64 handle, By by, bool again) const {
  const bool for_draw = by == By::Draw;
  const HostHooks& h = hooks();
  if (index >= count_) {
    // Diagnostic (NVIDIA heap cap): the highest title slot past the host
    // heap seen so far.
    static std::atomic<u32> highest{0};
    u32 seen = highest.load(std::memory_order_relaxed);
    while (seen < index && !highest.compare_exchange_weak(seen, index, std::memory_order_relaxed)) {
    }
    if (seen < index)
      LARP_LOG(Warn, "gpu", "host view heap: a title slot past its end, not made", log_arg("index", index),
               log_arg("count", count_), log_arg("for_draw", for_draw));
    return std::nullopt;
  }
  std::lock_guard lock(made_mu_);
  u32 words[3];
  read_record(handle, words);
  const u32 i = words[1], generation = words[2];
  // Generations start at 1, so a made slot's key is never 0.
  const u64 key = u64{generation} << 32 | u64{i};
  std::optional<View> v = words[0] == kViewTag ? view_at(i, generation) : std::nullopt;
  const auto not_shown = [&] {
    if (h.texevents_not_shown != nullptr) h.texevents_not_shown(handle);
  };
  const auto not_held = [&] {
    if (h.texevents_not_held != nullptr) h.texevents_not_held(handle);
  };
  // A slot the title freed while it showed a texture of texevents' registry
  // keeps showing it until the title's pool has it back, for the lists that
  // may pick it by an index from before the free (texevents::freed_held;
  // made null then by slotfree). Asked only of a making that would change
  // the slot.
  const u64 current = v ? key : 0;
  if ((again || made_[index] != current) && h.texevents_freed_held != nullptr &&
      h.texevents_freed_held(handle, v ? &*v : nullptr, for_draw))
    return v;
  if (!v) {
    // Not a view of ours (never written, or of a resource the title
    // released): nothing to read.
    if (made_[index] != 0) {
      made_[index] = 0;
      make_null(index);
      note_buffer(index, nullptr);
      not_shown();
    } else if (for_draw) {
      // Left for later and stale since: out of the sets and the stride table.
      note_buffer(index, nullptr);
    } else {
      // (A slot made null meanwhile whose record names no view now: a hold
      // of it is over; the title's write ends it, not a bind.)
      not_held();
    }
    return std::nullopt;
  }
  if (!again && made_[index] == key) {
    // The title wrote back the view the slot shows: a hold of the slot for
    // another record is over.
    if (!for_draw && h.texevents_record_as_made != nullptr) h.texevents_record_as_made(handle);
    return v;
  }
  // A record of texevents whose texture's copy may not have run before a
  // list that reads this slot: the slot keeps showing the same texture at
  // its old levels until it has (texevents::hold; made then by the drain).
  const bool event = takes(*v);
  std::shared_ptr<void> making;
  // (What the registry had for the record when that was decided: the slot
  // is made of it.)
  std::shared_ptr<void> judged;
  if (event) {
    Hold hold = h.texevents_hold != nullptr ? h.texevents_hold(handle, key, *v, for_draw) : Hold{};
    if (hold.keep) {
      // Made again and kept: the slot shows what it was made of from this
      // record, which names another texture now; the making that ends the
      // hold makes it (kRemadeAway).
      if (again && made_[index] == key) made_[index] = kRemadeAway;
      return v;
    }
    making = std::move(hold.making);
    judged = std::move(hold.found);
  } else {
    // A record that is not the registry's (a buffer view, a structure view,
    // another texture's): the slot shows no texture of the registry from
    // here on, and a hold of it is over. (A buffer view in a slot made from
    // nothing, as buffer views written are, showed no texture: the registry
    // is not asked.)
    if (is_buffer(*v) && made_[index] == 0)
      not_held();
    else
      not_shown();
  }
  note_buffer(index, &*v);
  // A view of a texture object that has no host copy yet waits for it, as
  // buffer views wait for a draw: the slot is made when the texture gets its
  // copy (make_waiting), or here when a draw reads the slot through a table.
  // One the title fills and has stated written does not wait: the copy is
  // made here, and its making queues its fill from the statement ahead of
  // the next submission's lists (texevents' object_made); until then the
  // copy holds the zeros a null slot reads. Not inside a submission's drain,
  // whose lists that fill would be sent behind: there the slot waits and the
  // next submission makes copy and slot (stated_late).
  const auto stated = [&](usize texture) {
    const This object = object_of(texture);
    return resource::title_fills(object) && h.texevents_object_told != nullptr && h.texevents_object_told(object);
  };
  std::optional<usize> waiting = for_draw ? std::nullopt : waiting_texture(*v);
  if (waiting && stated(*waiting)) {
    if (by == By::Drain)
      stated_late(*waiting);
    else
      waiting.reset();
  }
  if (waiting) {
    wait_for(*waiting, handle);
    // A statement recorded between the question above and the slot's
    // waiting found no slot to make the copy for (texevents' feed): asked
    // again now that the slot waits, and the next submission makes the copy.
    if (by != By::Drain && stated(*waiting)) stated_late(*waiting);
  }
  const bool later = !for_draw && (is_buffer(*v) || waiting.has_value());
  made_[index] = later ? 0 : key;
  // With the bytes a raw buffer view begins early by.
  std::optional<MadeView> kept;
  if (later) {
  } else if (const auto title = structure_address(*v)) {
    // A structure view: the host top level at its address (rt.rs, programs
    // that pick it from the heap).
    ID3D12Resource* const top = h.rt_show != nullptr ? h.rt_show(handle, *title, cpu(index)) : nullptr;
    if (top != nullptr) kept = MadeView{Kept::adopt(top), 0};
  } else if (event) {
    // A placed texture of the registry (every such record was judged
    // above): the texture texevents::hold found for it, under which it
    // noted the slot in the same step, so a mip handle's exchange or a
    // release after the judgement finds the slot and acts on it once this
    // making lets the lock go.
    const EventFound found = h.texevents_found_take != nullptr ? h.texevents_found_take(judged) : EventFound{};
    auto shown = make_event_found(cpu(index), found);
    if (!shown) {
      // No entry for it yet: the slot reads null and is not counted made,
      // so the record's event, which writes the same words, makes it. (Or
      // the texture could not be shown.) It shows nothing of the registry.
      made_[index] = 0;
      if (h.texevents_unshown != nullptr) h.texevents_unshown(handle);
    } else {
      if (making != nullptr && h.texevents_slot_made != nullptr) h.texevents_slot_made(making);
      kept = MadeView{std::move(shown->first), 0};
    }
  } else {
    kept = host::make(*v, cpu(index));
  }
  if (!kept && !sampler_) null_for(*v, cpu(index));
  set_shift(index, kept ? kept->shift : 0);
  keep(index, kept ? std::move(kept->kept) : Kept{});
  return v;
}

// ---- The host side of descriptor.h's heaps ----

HostSide side() noexcept {
  HostSide s;
  s.make = [](bool sampler, u32 count) { return HostHeap::make(sampler, count).release(); };
  s.drop = [](HostHeap* heap) { delete heap; };
  s.mirror_by = [](const HostHeap* heap, u32 index, u64 handle, By by) { (void)heap->mirror_by(index, handle, by); };
  s.remake = [](const HostHeap* heap, u32 index, u64 handle, By by) { heap->remake(index, handle, by); };
  s.unmake_shown = [](const HostHeap* heap, u32 index, u64 handle, ID3D12Resource* texture) {
    return heap->unmake_shown(index, handle, texture);
  };
  s.keeps = [](const HostHeap* heap, u32 index) { return heap->keeps(index); };
  s.release = [](const HostHeap* heap, u32 first, u32 n) { heap->release(first, n); };
  s.buffer_slot_freed = [](const HostHeap* heap, u32 index) { heap->buffer_slot_freed(index); };
  s.apart = [](const HostHeap* heap, void (*f)(void*), void* context) { heap->apart(f, context); };
  return s;
}

void install() noexcept { set_host_side(side()); }

namespace detail {
void reset() noexcept {
  {
    std::lock_guard lock(g_probe_mu);
    g_probed = false;
  }
  std::lock_guard lock(g_ranges_mu);
  g_ranges.clear();
}
}  // namespace detail

}  // namespace larp::gpu::descriptor::host
