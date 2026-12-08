// Pipelines: the state text the keys are made of (the Rust's, byte for byte),
// the objects through the device's table, the created lists and blobs on
// disk, the shader cache in front of a stand-in translator, and the workers
// making host pipelines from tiny DXIL through the host's d3d12.dll.
#include <windows.h>

#include <d3d12.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "check.h"
#include "larp/core/hash.h"
#include "larp/gpu/device.h"
#include "larp/gpu/pipeline_parts.h"
#include "larp/gpu/pipeline_state.h"
#include "larp/gpu/shader_cache.h"

using namespace larp;
namespace ob = larp::gpu::object;
namespace pl = larp::gpu::pipeline;
namespace sc = larp::gpu::shader_cache;

namespace {
#include "pipeline_golden.inc"
#include "pipeline_tiny_dxil.inc"

template <class F>
F at(ob::This o, usize slot) {
  return reinterpret_cast<F>(o->table()[slot]);
}
u32 let_go(ob::This o) { return at<u32 (*)(ob::This)>(o, 2)(o); }

// A stream subobject as D3D12 lays it out.
template <class T>
struct alignas(8) Sub {
  u32 type;
  T value;
};

// A console shader container with no program: it parses, and names nothing
// the translator's stand-in needs. `salt` makes each one's hash its own.
std::vector<u8> container(u32 salt) {
  std::vector<u8> c(0x24, 0);
  std::memcpy(c.data(), "DXBC", 4);
  c[0x14] = 1;
  const u32 total = static_cast<u32>(c.size());
  std::memcpy(c.data() + 0x18, &total, 4);
  std::memcpy(c.data() + 0x20, &salt, 4);
  return c;
}

// The stand-in translator: the tiny DXIL of the stage the container's salt names.
std::atomic<u32> g_translations{0};
sc::Translation translate(std::span<const u8> c) {
  g_translations.fetch_add(1);
  u32 salt = 0;
  if (c.size() >= 0x24) std::memcpy(&salt, c.data() + 0x20, 4);
  gpu::HostShader h;
  switch (salt >> 24) {
    case 1:
      h.stage = shader::HwStage::Vs;
      h.dxil.assign(std::begin(kTinyVs), std::end(kTinyVs));
      break;
    case 2:
      h.stage = shader::HwStage::Ps;
      h.dxil.assign(std::begin(kTinyPs), std::end(kTinyPs));
      break;
    case 3: return std::unexpected(std::string("no such program"));
    default:
      h.stage = shader::HwStage::Cs;
      h.dxil.assign(std::begin(kTinyCs), std::end(kTinyCs));
      break;
  }
  return h;
}

ID3D12Device* g_host = nullptr;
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

Path cache_dir() { return std::filesystem::current_path() / "pipeline-test-cache"; }

// Waits until `done` holds, up to `ms`.
template <class F>
bool until(F&& done, u32 ms = 20'000) {
  for (u32 waited = 0; waited < ms; waited += 10) {
    if (done()) return true;
    Sleep(10);
  }
  return done();
}

void set_state(pl::GraphicsState& g) {
  g.blend.AlphaToCoverageEnable = 1;
  g.blend.IndependentBlendEnable = 7;
  g.blend.RenderTarget[1] = {1,
                             0,
                             static_cast<D3D12_BLEND>(5),
                             static_cast<D3D12_BLEND>(6),
                             static_cast<D3D12_BLEND_OP>(3),
                             static_cast<D3D12_BLEND>(-1),
                             static_cast<D3D12_BLEND>(17),
                             static_cast<D3D12_BLEND_OP>(5),
                             static_cast<D3D12_LOGIC_OP>(15),
                             0x87};
  g.sample_mask = 0xf0;
  g.rasterizer = {static_cast<D3D12_FILL_MODE>(2), static_cast<D3D12_CULL_MODE>(1), 1, -100, 1.5e-7f, -2.25f, 0, 1, 1, 4,
                  static_cast<D3D12_CONSERVATIVE_RASTERIZATION_MODE>(1)};
  g.depth = {0,
             static_cast<D3D12_DEPTH_WRITE_MASK>(0),
             static_cast<D3D12_COMPARISON_FUNC>(7),
             1,
             0x0f,
             0xf0,
             {static_cast<D3D12_STENCIL_OP>(2), static_cast<D3D12_STENCIL_OP>(3), static_cast<D3D12_STENCIL_OP>(4),
              static_cast<D3D12_COMPARISON_FUNC>(5)},
             {static_cast<D3D12_STENCIL_OP>(6), static_cast<D3D12_STENCIL_OP>(7), static_cast<D3D12_STENCIL_OP>(8),
              static_cast<D3D12_COMPARISON_FUNC>(1)}};
  g.depth_bounds = true;
  for (const std::string_view name : {std::string_view("POSITION"), std::string_view("TEX\"C\\O'O\tRD\x01\xff")}) {
    auto text = std::make_unique<char[]>(name.size() + 1);
    std::memcpy(text.get(), name.data(), name.size());
    g.names.push_back(std::move(text));
  }
  g.inputs = {{g.names[0].get(), 0, static_cast<DXGI_FORMAT>(6), 0, 0, static_cast<D3D12_INPUT_CLASSIFICATION>(0), 0},
              {g.names[1].get(), 3, static_cast<DXGI_FORMAT>(16), 2, 0xffffffff,
               static_cast<D3D12_INPUT_CLASSIFICATION>(1), 2}};
  g.strip_cut = static_cast<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>(2);
  g.topology = static_cast<D3D12_PRIMITIVE_TOPOLOGY_TYPE>(19);
  g.targets = {};
  g.targets.RTFormats[0] = static_cast<DXGI_FORMAT>(28);
  g.targets.RTFormats[1] = static_cast<DXGI_FORMAT>(10);
  g.targets.RTFormats[2] = static_cast<DXGI_FORMAT>(62);
  g.targets.NumRenderTargets = 3;
  g.depth_format = static_cast<DXGI_FORMAT>(40);
  g.samples = {4, 1};
}

// A graphics stream of the tiny vertex and pixel programs' containers.
struct GraphicsStream {
  Sub<pl::Bytecode> vs;
  Sub<pl::Bytecode> ps;
  Sub<u32> mask;
  Sub<D3D12_DEPTH_STENCIL_DESC> depth;
  Sub<D3D12_PRIMITIVE_TOPOLOGY_TYPE> topology;
  Sub<D3D12_RT_FORMAT_ARRAY> targets;
  Sub<DXGI_SAMPLE_DESC> samples;
};
GraphicsStream graphics_stream(const std::vector<u8>& vs, const std::vector<u8>& ps, u32 mask) {
  GraphicsStream s{};
  s.vs = {1, {vs.data(), vs.size()}};
  s.ps = {2, {ps.data(), ps.size()}};
  s.mask = {9, mask};
  // No depth or stencil test (there is no depth target).
  s.depth.type = 11;
  s.depth.value.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
  s.depth.value.FrontFace = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                             D3D12_COMPARISON_FUNC_ALWAYS};
  s.depth.value.BackFace = s.depth.value.FrontFace;
  s.topology = {14, D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE};
  s.targets.type = 15;
  s.targets.value.RTFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
  s.targets.value.NumRenderTargets = 1;
  s.samples = {17, {1, 0}};
  return s;
}
}  // namespace

TEST(gpu_pipeline_state_text_is_the_rust_debug_text) {
  const pl::GraphicsState plain;
  CHECK(plain.describe() == kStateDefault);
  CHECK(plain.target_set() == kTargetsDefault);
  pl::GraphicsState g;
  set_state(g);
  CHECK(g.describe() == kStateSet);
  CHECK(g.target_set() == kTargetsSet);
  for (const auto& [bits, text] : kFloats) {
    f32 v;
    std::memcpy(&v, &bits, 4);
    CHECK(pl::detail::debug_f32(v) == text);
  }
  // 200,000 floats of every exponent: an FNV-1a of their texts.
  u32 x = 0x1234'5678;
  u64 h = 0xcbf2'9ce4'8422'2325;
  for (int i = 0; i < 200'000; ++i) {
    x = x * 1664525u + 1013904223u;
    const u32 bits = x ^ x >> 15;
    f32 v;
    std::memcpy(&v, &bits, 4);
    for (const char c : pl::detail::debug_f32(v) + ";") h = (h ^ static_cast<u8>(c)) * 0x0100'0000'01b3;
  }
  CHECK(h == kFloatsFnv);
  CHECK(g.slots() == 0b101);
  const auto inputs = g.elements();
  REQUIRE(inputs.size() == 2);
  CHECK(inputs[1].slot == 2 && inputs[1].per_instance && !inputs[0].per_instance);
  CHECK(g.depth1().DepthBoundsTestEnable != 0 && g.depth1().StencilWriteMask == 0xf0);
}

TEST(gpu_pipeline_keys_names_and_headers) {
  const std::vector<std::pair<std::string_view, std::string_view>> shaders = {{"vertex", "0123"}, {"pixel", "4567"}};
  const pl::GraphicsState g;
  Blake3 h;
  for (const std::string_view part : {std::string_view("vertex"), std::string_view("0123"), std::string_view("pixel"),
                                      std::string_view("4567"), std::string_view(kStateDefault)})
    h.update({reinterpret_cast<const u8*>(part.data()), part.size()});
  const auto full = h.finish256();
  const std::string key = pl::make::key_of(shaders, &g);
  CHECK(key == pl::detail::hex(std::span<const u8>(full).first(16)) && key.size() == 32);
  CHECK(pl::make::key_of(shaders, nullptr) != key);
  const std::string quad = pl::make::quad_key(key);
  CHECK(quad.size() == 32 && quad != key);
  // A blob's name: each part behind its length, so no two sets of parts run together.
  const std::array<u8, 3> root = {1, 2, 3};
  const std::array<u8, 2> code = {4, 5};
  const std::array<std::span<const u8>, 1> one = {std::span<const u8>(code)};
  const std::array<std::span<const u8>, 2> two = {std::span<const u8>(code).first(1), std::span<const u8>(code).last(1)};
  const std::string name = pl::blobs::name("compute", root, one, "");
  CHECK(name.size() == 32 && name != pl::blobs::name("compute", root, two, ""));
  CHECK(name != pl::blobs::name("graphics", root, one, "") && name != pl::blobs::name("compute", root, one, "x"));
  const auto head = pl::blobs::header(code);
  CHECK(std::memcmp(head.data(), "VICBLOB1", 8) == 0 && head[8] == 2 && head[9] == 0);
  CHECK(std::memcmp(head.data() + 16, blake3_256(code).data(), 16) == 0);
  CHECK(pl::make::detail::worker_count(1) == 2 && pl::make::detail::worker_count(16) == 12 &&
        pl::make::detail::worker_count(64) == 24);
  const auto panel = pl::make::progress_panel(25, 100);
  CHECK(panel.count == "25 / 100" && panel.count_column == 32 && panel.filled == 0x3fff);
  CHECK(pl::make::progress_panel(0, 0).filled == 0xffff);
  CHECK(pl::subobject(6)->stage == "compute" && pl::subobject(6)->size == 24 && !pl::subobject(99));
  const auto skip = pl::detail::parse_skip_hashes("0123456789abcdef, 0123456789ABCDEF,,ef ");
  CHECK(skip.size() == 2 && skip[1] == "0123456789abcdef");
}

TEST(gpu_pipeline_queue_takes_the_asked_for_first) {
  using namespace pl::make;
  const auto a = std::make_shared<Pending>(pl::Shaders{pl::shader("compute", container(0x100))}, nullptr);
  const auto b = std::make_shared<Pending>(pl::Shaders{pl::shader("compute", container(0x101))}, nullptr);
  const auto c = std::make_shared<Pending>(pl::Shaders{pl::shader("compute", container(0x102))}, nullptr);
  CHECK(a->computes() && a->lasting() && a->key() != b->key());
  detail::Queue q;
  CHECK(q.push(a, kQueued) == std::optional(true));
  CHECK(q.push(a, kQueued) == std::nullopt);
  CHECK(q.push(b, kQueued) == std::optional(true));
  CHECK(q.push(c, kRequested) == std::optional(true));
  // Asked for while queued: not new to the queue, and ahead of it.
  CHECK(q.push(b, kRequested) == std::optional(false));
  CHECK(q.pop() == c && c->queue_state.load() == kMaking);
  CHECK(q.pop() == b);
  // b's first entry is passed over; one claimed meanwhile too.
  a->queue_state.store(kMaking);
  CHECK(q.pop() == nullptr);
  const auto quad = Pending::quad_of(a);
  CHECK(quad->key() == quad_key(a->key()) && quad->base == a);
  CHECK(shared(a) == a && shared(std::make_shared<Pending>(a->shaders, nullptr)) == a);
  detail::forget_shared();
}

TEST(gpu_shader_cache_entries_round_trip) {
  gpu::HostShader s;
  s.stage = shader::HwStage::Ps;
  s.dxil = {1, 2, 3, 4, 5};
  s.user_data.push_back({7, 3, static_cast<shader::RootType>(3), 9});
  s.user_data.push_back({8, 4, static_cast<shader::RootType>(9), 10});
  s.samplers.push_back({1, 2, 3, 4});
  shader::emit::StaticSampler t{};
  t.filter = 0x15;
  t.address[1] = 3;
  t.mip_lod_bias = -0.5f;
  t.max_lod = 1000.0f;
  s.static_samplers.push_back(t);
  s.root_cbvs = {1, 2};
  s.root_srvs = {252};
  s.root_uavs = {253, 9};
  s.half_views.emplace_back(u8{5}, 77u);
  s.half_accesses = 3;
  s.constant_reads.push_back({2, 4, 6, 8});
  s.slot_views.emplace_back(u8{6}, 99u);
  const std::vector<u8> bytes = sc::detail::encode(s);
  CHECK(std::memcmp(bytes.data(), "VSH1", 4) == 0 && bytes[4] == 5);
  const auto back = sc::detail::decode(bytes);
  REQUIRE(back.has_value());
  CHECK(sc::detail::encode(*back) == bytes);
  CHECK(back->stage == s.stage && back->dxil == s.dxil && back->user_data.size() == 2);
  CHECK(static_cast<u32>(back->user_data[0].root) == 3 && static_cast<u32>(back->user_data[1].root) == 9);
  CHECK(back->static_samplers[0].mip_lod_bias == -0.5f && back->root_uavs == s.root_uavs);
  // Not a whole entry, more than one, another's: none.
  CHECK(!sc::detail::decode(std::span<const u8>(bytes).first(bytes.size() - 1)));
  auto more = bytes;
  more.push_back(0);
  CHECK(!sc::detail::decode(more));
  more = bytes;
  more[0] = 'X';
  CHECK(!sc::detail::decode(more));
}

TEST(gpu_shader_cache_is_in_front_of_the_translator) {
  std::error_code ec;
  std::filesystem::remove_all(cache_dir(), ec);
  sc::TranslatorHooks hooks;
  hooks.translate = translate;
  hooks.translate_quad_masked = translate;
  sc::set_translator_hooks(hooks);
  // No folder: the translator each time.
  const auto c = container(0x200);
  g_translations = 0;
  CHECK(sc::host_shader(c).has_value() && sc::host_shader(c).has_value() && g_translations == 2);
  sc::use_shader_cache(cache_dir() / "shaders");
  // A translator that does not say what it is: nothing cached.
  CHECK(sc::host_shader(c).has_value() && g_translations == 3);
  hooks.build = [](std::array<u8, 32>* out) {
    out->fill(0x11);
    return true;
  };
  hooks.rules_for = [](std::span<const u8>) { return std::array<u8, 32>{}; };
  static std::atomic<bool> wave32{false};
  hooks.host_uses_wave32 = [] { return wave32.load(); };
  sc::set_translator_hooks(hooks);
  const auto before = sc::counts();
  const auto first = sc::host_shader(c);
  const auto second = sc::host_shader(c);
  REQUIRE(first.has_value() && second.has_value());
  CHECK(g_translations == 4 && second->dxil == first->dxil && second->stage == shader::HwStage::Cs);
  CHECK(sc::counts().first == before.first + 1 && sc::counts().second == before.second + 1);
  // The quad mask variant and another wave mode have entries of their own.
  CHECK(sc::host_shader_quad_masked(c).has_value() && g_translations == 5);
  wave32 = true;
  CHECK(sc::host_shader(c).has_value() && g_translations == 6);
  wave32 = false;
  CHECK(sc::host_shader(c).has_value() && g_translations == 6);
  // One that does not translate: the translator's words, and nothing kept.
  const auto bad = sc::host_shader(container(0x0300'0000));
  REQUIRE(!bad.has_value());
  CHECK(bad.error() == "converter shader.dxil v2: no such program");
  CHECK(!sc::host_shader(container(0x0300'0000)).has_value() && g_translations == 8);
}

TEST(gpu_pipeline_created_lists_on_disk) {
  pl::use_pipeline_cache(cache_dir());
  pl::created::detail::reset();
  const auto vs = container(0x0100'0001), ps = container(0x0200'0001);
  const pl::Shaders shaders = {pl::shader("vertex", vs), pl::shader("pixel", ps)};
  auto stream = graphics_stream(vs, ps, 0x5a);
  pl::GraphicsState g;
  pl::created::Record record(true);
  for (const auto& s : shaders) record.shader(*s);
  const auto* const bytes = reinterpret_cast<const u8*>(&stream);
  for (const usize offset : {offsetof(GraphicsStream, mask), offsetof(GraphicsStream, depth),
                             offsetof(GraphicsStream, topology), offsetof(GraphicsStream, targets),
                             offsetof(GraphicsStream, samples)}) {
    u32 kind;
    std::memcpy(&kind, bytes + offset, 4);
    REQUIRE(g.read(kind, bytes + offset));
    record.subobject(kind, bytes + offset, pl::subobject(kind)->size);
  }
  CHECK(g.sample_mask == 0x5a && g.targets.NumRenderTargets == 1 && g.samples.Count == 1);
  const std::vector<std::pair<std::string_view, std::string_view>> named = {{"vertex", shaders[0]->hash},
                                                                            {"pixel", shaders[1]->hash}};
  const std::string key = pl::make::key_of(named, &g);
  pl::created::note(key, record, shaders);
  pl::created::note(key, record, shaders);
  pl::created::note_quad(key);
  CHECK(pl::created::waiting());
  const auto saved = pl::created::save();
  REQUIRE(saved.has_value() && saved->has_value());
  CHECK((*saved)->count == 1 && (*saved)->listed >= 1 && !pl::created::waiting());
  // As the next start reads them.
  const auto list = pl::created::list();
  REQUIRE(list.size() == 1);
  CHECK(list[0].key() == key && list[0].shaders.size() == 2 && list[0].shaders[1].first == "pixel");
  const auto read = list[0].graphics();
  REQUIRE(read != nullptr);
  CHECK(read->describe() == g.describe());
  const auto containers = pl::created::containers();
  CHECK(containers.size() == 2 && containers.at(shaders[0]->hash) == vs);
  CHECK(pl::created::quads().contains(key));
  // A file cut short keeps its whole records.
  const MappedFile file = *MappedFile::open_read(cache_dir() / pl::created::kFile);
  const auto whole = file.bytes();
  CHECK(std::memcmp(whole.data(), "VICPSOS1", 8) == 0);
  CHECK(pl::created::detail::parse(whole).first.size() == 1);
  CHECK(pl::created::detail::parse(whole.first(whole.size() - 3)).first.empty());
}

TEST(gpu_pipeline_objects_through_the_device) {
  const ob::This dev = gpu::device::device();
  using Compute = ob::Hresult (*)(ob::This, const pl::ComputeHead*, const ob::Iid*, ob::This*);
  using ComputeX = ob::Hresult (*)(ob::This, const pl::ComputeHead*, u32, const u8*, const ob::Iid*, ob::This*);
  using Stream = ob::Hresult (*)(ob::This, const pl::StreamDesc*, const ob::Iid*, ob::This*);
  using Graphics = ob::Hresult (*)(ob::This, const pl::GraphicsHead*, const ob::Iid*, ob::This*);
  const u64 alive = pl::detail::alive();
  // A program that does not translate: its pipeline is made as none.
  const auto c = container(0x0300'0002);
  const pl::ComputeHead head{nullptr, {c.data(), c.size()}};
  ob::This a = nullptr, b = nullptr, s = nullptr, g = nullptr;
  REQUIRE(at<Compute>(dev, 11)(dev, &head, &pl::kPipelineIids[0], &a) == 0 && a != nullptr);
  REQUIRE(at<ComputeX>(dev, 62)(dev, &head, 0, nullptr, &pl::kPipelineIids[1], &b) == 0 && b != nullptr);
  CHECK(at<Compute>(dev, 11)(dev, nullptr, &pl::kPipelineIids[0], &a) == ob::kInvalidArg);
  CHECK(pl::detail::alive() == alive + 2 && a != b);
  const auto shaders = pl::shaders_of(a);
  REQUIRE(shaders.size() == 1);
  CHECK(shaders[0]->stage == "compute" && shaders[0] == pl::shaders_of(b)[0] && shaders[0]->container().size() == c.size());
  CHECK(!pl::is_builder(a) && !pl::is_skipped(a));
  CHECK(pl::host_pipeline(a) == nullptr && pl::quad_pipeline(a) == nullptr);
  CHECK(shaders[0]->translation_failed());
  pl::bound(a);
  // A stream with a compute stage, and a plain graphics description.
  Sub<pl::Bytecode> cs{6, {c.data(), c.size()}};
  const pl::StreamDesc desc{sizeof cs, reinterpret_cast<const u8*>(&cs)};
  REQUIRE(at<Stream>(dev, 86)(dev, &desc, &pl::kPipelineIids[0], &s) == 0 && s != nullptr);
  CHECK(pl::shaders_of(s).size() == 1 && pl::shaders_of(s)[0] == shaders[0]);
  const auto v = container(0x0300'0003);
  pl::GraphicsHead graphics{};
  graphics.stages[0] = {v.data(), v.size()};
  REQUIRE(at<Graphics>(dev, 10)(dev, &graphics, &pl::kPipelineIids[0], &g) == 0 && g != nullptr);
  CHECK(pl::shaders_of(g).size() == 1 && pl::shaders_of(g)[0]->stage == "vertex");
  // The device is the parent; the last release frees.
  ob::This parent = nullptr;
  CHECK(at<ob::Hresult (*)(ob::This, const ob::Iid*, ob::This*)>(a, 7)(a, &gpu::device::kIid, &parent) == 0);
  CHECK(parent == dev);
  CHECK(at<u32 (*)(ob::This)>(a, 1)(a) == 2 && let_go(a) == 1 && let_go(a) == 0);
  CHECK(let_go(b) == 0 && let_go(s) == 0 && let_go(g) == 0);
  CHECK(pl::detail::alive() == alive);
  const auto counts = pl::make::detail::counts();
  CHECK(counts.created_compute >= 3 && counts.created_graphics >= 1 && counts.workers >= 2);
}

TEST(gpu_pipeline_host_pipelines_by_the_workers) {
  if (!host_device()) {
    std::printf("  (no host D3D12 device: host pipelines not tested)\n");
    return;
  }
  pl::PipelineHooks hooks;
  hooks.host_device = [] { return g_host; };
  static std::atomic<u32> shown{0};
  hooks.overlay_show_at_top = [](const pl::ProgressPanel&) { shown.fetch_add(1); };
  pl::set_pipeline_hooks(hooks);
  pl::make::detail::set_hold_empty_ms(200);
  const ob::This dev = gpu::device::device();
  using Compute = ob::Hresult (*)(ob::This, const pl::ComputeHead*, const ob::Iid*, ob::This*);
  using Stream = ob::Hresult (*)(ob::This, const pl::StreamDesc*, const ob::Iid*, ob::This*);
  const auto before = pl::make::detail::counts();
  const u64 made = pl::blobs::made(), loaded = pl::blobs::loaded();

  // A compute pipeline is made by a worker and kept.
  const auto c = container(0x300);
  const pl::ComputeHead head{nullptr, {c.data(), c.size()}};
  ob::This compute = nullptr;
  REQUIRE(at<Compute>(dev, 11)(dev, &head, &pl::kPipelineIids[0], &compute) == 0);
  REQUIRE(until([&] { return pl::make::detail::counts().kept_compute == before.kept_compute + 1; }));
  const pl::HostPipeline* const host = pl::host_pipeline(compute);
  REQUIRE(host != nullptr);
  CHECK(host->compute && host->pso != nullptr && host->root != nullptr && host->stages.size() == 1);
  CHECK(host->name == pl::named(pl::shaders_of(compute)) && !host->stages[0].user_data);
  CHECK(pl::blobs::made() == made + 1 && pl::quad_pipeline(compute) == nullptr);
  // Its blob goes to disk, and the same pipeline made again is loaded from it.
  REQUIRE(until([] { return pl::blobs::detail::counts().written >= 1 && pl::blobs::detail::counts().queue == 0; }));
  {
    const auto again = pl::HostPipeline::make(pl::shaders_of(compute), nullptr, false);
    REQUIRE(again != nullptr);
    CHECK(pl::blobs::loaded() == loaded + 1 && pl::blobs::made() == made + 1);
  }

  // A graphics pipeline nothing asks for is made for its blob and released;
  // the first draw with it makes it again, from the blob.
  const auto vs = container(0x0100'0300), ps = container(0x0200'0300);
  const auto stream = graphics_stream(vs, ps, ~u32{0});
  const pl::StreamDesc desc{sizeof stream, reinterpret_cast<const u8*>(&stream)};
  ob::This graphics = nullptr;
  REQUIRE(at<Stream>(dev, 86)(dev, &desc, &pl::kPipelineIids[0], &graphics) == 0);
  REQUIRE(until([&] { return pl::make::detail::counts().released == before.released + 1; }));
  CHECK(pl::blobs::made() == made + 2);
  REQUIRE(until([] { return pl::blobs::detail::counts().written >= 2 && pl::blobs::detail::counts().queue == 0; }));
  const pl::HostPipeline* const drawn = pl::host_pipeline(graphics);
  REQUIRE(drawn != nullptr);
  CHECK(!drawn->compute && drawn->stages.size() == 2 && drawn->samples == 1 && !drawn->rects);
  CHECK(drawn->state.starts_with("depth false write 0 func 8; stencil false"));
  CHECK(pl::blobs::loaded() == loaded + 2 && pl::blobs::made() == made + 2);
  CHECK(pl::make::detail::counts().kept_for_draws == before.kept_for_draws + 1);
  CHECK(pl::host_pipeline(graphics) == drawn);
  // The same creation again is the same pipeline, made already.
  ob::This twice = nullptr;
  REQUIRE(at<Stream>(dev, 86)(dev, &desc, &pl::kPipelineIids[0], &twice) == 0);
  CHECK(pl::host_pipeline(twice) == drawn && pl::blobs::made() == made + 2);

  // The pipeline an earlier run listed (the created-lists test) was queued at
  // the first creation; with the queue empty the title gets its input.
  CHECK(until([] { return pl::make::detail::listed_queued() && pl::making() == 0 && !pl::holding_input(); }));
  CHECK(pl::host_counts()[3] == 0);
  pl::wait_until_all_made();
  pl::save_pipeline_cache();
  CHECK(pl::removal_note().starts_with("pipelines: "));
  CHECK(let_go(compute) == 0 && let_go(graphics) == 0 && let_go(twice) == 0);
  pl::set_pipeline_hooks({});
  // Nothing of the host's is left alive: the pipelines kept by key go, then the device.
  pl::make::detail::forget_shared();
  CHECK(g_host->Release() == 0);
  g_host = nullptr;
}
