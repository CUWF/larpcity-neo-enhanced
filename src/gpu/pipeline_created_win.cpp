// Port of larp-gpu pipeline/created.rs.
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <mutex>
#include <system_error>

#include "larp/core/hash.h"
#include "larp/gpu/pipeline_parts.h"
#include "larp/gpu/pipeline_state.h"

namespace larp::gpu::pipeline::created {
namespace {

void put_u32(std::vector<u8>& out, u32 v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>(v >> (8 * i)));
}
void put_u64(std::vector<u8>& out, u64 v) {
  for (int i = 0; i < 8; ++i) out.push_back(static_cast<u8>(v >> (8 * i)));
}

using Fresh = std::vector<std::pair<std::string, std::vector<u8>>>;

// This run's creations: their keys and their shaders' hashes, and what of
// them is not looked up in the files yet (records by key, containers by
// hash); and the pipelines a draw asked a quad mask variant of.
struct Noted {
  std::unordered_set<std::string> keys;
  Fresh fresh;
  std::unordered_set<std::string> shaders;
  Fresh fresh_shaders;
  std::unordered_set<std::string> quads;
  std::vector<std::string> fresh_quads;
};

// The files as the saves of this run know them: the keys of the list's
// records, the hashes of the stored containers, each file's length up to its
// last whole record, and the pipelines with a quad mask variant.
struct Disk {
  std::unordered_set<std::string> keys;
  u64 whole = 0;
  std::unordered_set<std::string> shaders;
  u64 shaders_whole = 0;
  std::unordered_set<std::string> quads;
};

struct State {
  std::mutex noted_mu;
  std::optional<Noted> noted;
  // Held over the writes: one save at a time.
  std::mutex disk_mu;
  std::optional<Disk> disk;
};
State& state() {
  static State& s = *new State;
  return s;
}

std::string os_error(DWORD code) {
  return std::system_category().message(static_cast<int>(code)) + " (os error " + std::to_string(code) + ")";
}

// Writes `out` at `whole` of the file at `path`, which ends there then
// (`append`: at its end, whatever its length).
std::expected<void, std::string> write_at(const Path& path, std::optional<u64> whole, std::span<const u8> out) {
  const HANDLE file = CreateFileW(path.c_str(), whole ? GENERIC_WRITE : FILE_APPEND_DATA,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return std::unexpected(os_error(GetLastError()));
  bool ok = true;
  if (whole) {
    LARGE_INTEGER to{};
    to.QuadPart = static_cast<LONGLONG>(*whole);
    ok = SetFilePointerEx(file, to, nullptr, FILE_BEGIN) != 0 && SetEndOfFile(file) != 0;
  }
  usize at = 0;
  while (ok && at < out.size()) {
    DWORD wrote = 0;
    ok = WriteFile(file, out.data() + at, static_cast<DWORD>(std::min<usize>(out.size() - at, usize{1} << 30)),
                   &wrote, nullptr) != 0;
    at += wrote;
  }
  if (ok && whole) ok = FlushFileBuffers(file) != 0;
  const DWORD why = GetLastError();
  CloseHandle(file);
  if (!ok) return std::unexpected(os_error(why));
  return {};
}

// Writes `bodies`, each behind its length, at `whole` of the file at `path`
// (behind `tag` in a new file); the file's length then.
std::expected<u64, std::string> append(const Path& path, u64 whole, std::string_view tag, const Fresh& bodies) {
  std::vector<u8> out;
  if (whole == 0) out.insert(out.end(), tag.begin(), tag.end());
  for (const auto& [_, body] : bodies) {
    put_u32(out, static_cast<u32>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
  }
  if (auto written = write_at(path, whole, out); !written) return std::unexpected(std::move(written.error()));
  return whole + out.size();
}

struct Reader {
  std::span<const u8> rest;
  std::optional<std::span<const u8>> bytes(usize len) {
    if (len > rest.size()) return std::nullopt;
    const auto taken = rest.first(len);
    rest = rest.subspan(len);
    return taken;
  }
  std::optional<u8> byte() {
    const auto b = bytes(1);
    if (!b) return std::nullopt;
    return (*b)[0];
  }
  std::optional<u32> word() {
    const auto b = bytes(4);
    if (!b) return std::nullopt;
    u32 v;
    std::memcpy(&v, b->data(), 4);
    return v;
  }
  std::optional<u64> qword() {
    const auto b = bytes(8);
    if (!b) return std::nullopt;
    u64 v;
    std::memcpy(&v, b->data(), 8);
    return v;
  }
};

// An input layout's names and elements from a record's data.
struct Layout {
  std::vector<std::string> names;
  std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
};
std::optional<Layout> input_layout(std::span<const u8> data) {
  Reader at{data};
  const auto count = at.word();
  if (!count) return std::nullopt;
  Layout layout;
  std::vector<std::array<u32, 6>> fields;
  for (u32 i = 0; i < *count; ++i) {
    const auto len = at.word();
    if (!len) return std::nullopt;
    const auto name = at.bytes(*len);
    // (a name holds no zero byte)
    if (!name || std::ranges::find(*name, u8{0}) != name->end()) return std::nullopt;
    layout.names.emplace_back(reinterpret_cast<const char*>(name->data()), name->size());
    std::array<u32, 6> f{};
    for (u32& v : f) {
      const auto w = at.word();
      if (!w) return std::nullopt;
      v = *w;
    }
    fields.push_back(f);
  }
  for (usize i = 0; i < fields.size(); ++i) {
    const auto& f = fields[i];
    D3D12_INPUT_ELEMENT_DESC e{};
    e.SemanticName = layout.names[i].c_str();
    e.SemanticIndex = f[0];
    e.Format = static_cast<DXGI_FORMAT>(static_cast<i32>(f[1]));
    e.InputSlot = f[2];
    e.AlignedByteOffset = f[3];
    e.InputSlotClass = static_cast<D3D12_INPUT_CLASSIFICATION>(static_cast<i32>(f[4]));
    e.InstanceDataStepRate = f[5];
    layout.elements.push_back(e);
  }
  return layout;
}

// One record's body.
std::optional<Listed> listed(std::span<const u8> body) {
  Reader at{body};
  Listed out;
  const auto count = at.byte();
  if (!count) return std::nullopt;
  for (u8 i = 0; i < *count; ++i) {
    const auto stage = at.byte();
    if (!stage || *stage >= kStages.size()) return std::nullopt;
    const auto hash = at.qword();
    if (!hash) return std::nullopt;
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(*hash));
    out.shaders.emplace_back(kStages[*stage], text);
  }
  const auto stream = at.byte();
  if (!stream) return std::nullopt;
  if (*stream != 0) {
    out.state.emplace();
    while (!at.rest.empty()) {
      const auto kind = at.word();
      const auto len = kind ? at.word() : std::nullopt;
      const auto data = len ? at.bytes(*len) : std::nullopt;
      if (!data) return std::nullopt;
      out.state->emplace_back(*kind, std::vector<u8>(data->begin(), data->end()));
    }
  }
  return out;
}

std::span<const u8> bytes_of(const std::optional<std::vector<u8>>& file) {
  return file ? std::span<const u8>(*file) : std::span<const u8>();
}

}  // namespace

void Record::shader(const Shader& s) {
  const auto stage = std::ranges::find(kStages, s.stage);
  const auto hash = pipeline::detail::hex_u64(s.hash);
  if (stage == kStages.end() || !hash) return;
  shaders_.push_back(static_cast<u8>(stage - kStages.begin()));
  put_u64(shaders_, *hash);
  ++count_;
}

void Record::subobject(u32 kind, const u8* at, usize size) {
  if (!state_) return;
  std::vector<u8> data;
  if (kind == kInputLayout) {
    // An input layout's description lies at +8; its elements and their names
    // are the title's, alive for the call.
    D3D12_INPUT_LAYOUT_DESC layout;
    std::memcpy(&layout, at + 8, sizeof layout);
    if (layout.pInputElementDescs == nullptr) return;
    put_u32(data, layout.NumElements);
    for (u32 i = 0; i < layout.NumElements; ++i) {
      D3D12_INPUT_ELEMENT_DESC e;
      std::memcpy(&e, reinterpret_cast<const u8*>(layout.pInputElementDescs) + usize{i} * sizeof e, sizeof e);
      const usize len = std::strlen(e.SemanticName);
      put_u32(data, static_cast<u32>(len));
      data.insert(data.end(), e.SemanticName, e.SemanticName + len);
      for (const u32 field : {e.SemanticIndex, static_cast<u32>(e.Format), e.InputSlot, e.AlignedByteOffset,
                              static_cast<u32>(e.InputSlotClass), e.InstanceDataStepRate})
        put_u32(data, field);
    }
  } else {
    // The caller's subobject; its data begins at +4.
    if (size > 4) data.assign(at + 4, at + size);
  }
  put_u32(*state_, kind);
  put_u32(*state_, static_cast<u32>(data.size()));
  state_->insert(state_->end(), data.begin(), data.end());
}

std::vector<u8> Record::body() const {
  std::vector<u8> body{count_};
  body.insert(body.end(), shaders_.begin(), shaders_.end());
  body.push_back(state_ ? u8{1} : u8{0});
  if (state_) body.insert(body.end(), state_->begin(), state_->end());
  return body;
}

void note(std::string_view key, const Record& record, std::span<const std::shared_ptr<Shader>> shaders) {
  if (!blobs::dir()) return;
  State& s = state();
  std::lock_guard lock(s.noted_mu);
  if (!s.noted) s.noted.emplace();
  if (s.noted->keys.emplace(key).second) {
    s.noted->fresh.emplace_back(std::string(key), record.body());
    for (const auto& shader : shaders)
      if (s.noted->shaders.insert(shader->hash).second) {
        const auto container = shader->container();
        s.noted->fresh_shaders.emplace_back(shader->hash, std::vector<u8>(container.begin(), container.end()));
      }
  }
}

void note_quad(std::string_view key) {
  if (!blobs::dir()) return;
  State& s = state();
  std::lock_guard lock(s.noted_mu);
  if (!s.noted) s.noted.emplace();
  if (s.noted->quads.emplace(key).second) s.noted->fresh_quads.emplace_back(key);
}

bool waiting() {
  State& s = state();
  std::lock_guard lock(s.noted_mu);
  return s.noted && (!s.noted->fresh.empty() || !s.noted->fresh_shaders.empty() || !s.noted->fresh_quads.empty());
}

std::optional<std::expected<Saved, std::string>> save() {
  const auto dir = blobs::dir();
  if (!dir) return std::nullopt;
  State& s = state();
  std::lock_guard disk_lock(s.disk_mu);
  Fresh fresh, fresh_shaders;
  std::vector<std::string> fresh_quads;
  {
    std::lock_guard lock(s.noted_mu);
    if (!s.noted) return std::nullopt;
    fresh = std::exchange(s.noted->fresh, {});
    fresh_shaders = std::exchange(s.noted->fresh_shaders, {});
    fresh_quads = std::exchange(s.noted->fresh_quads, {});
  }
  if (fresh.empty() && fresh_shaders.empty() && fresh_quads.empty()) return std::nullopt;
  if (!s.disk) {
    // A run's first save reads the files whole and works out every record's key.
    auto [records, whole] = detail::parse(bytes_of(pipeline::detail::read_file(*dir / kFile)));
    auto [stored, shaders_whole] = detail::parse_shaders(bytes_of(pipeline::detail::read_file(*dir / kShadersFile)));
    Disk disk;
    for (const Listed& record : records) disk.keys.insert(record.key());
    disk.whole = whole;
    for (auto& [hash, _] : stored) disk.shaders.insert(hash);
    disk.shaders_whole = shaders_whole;
    disk.quads = quads();
    s.disk = std::move(disk);
  }
  Disk& disk = *s.disk;
  std::erase_if(fresh_shaders, [&](const auto& e) { return disk.shaders.contains(e.first); });
  std::erase_if(fresh, [&](const auto& e) { return disk.keys.contains(e.first); });
  std::erase_if(fresh_quads, [&](const auto& key) { return disk.quads.contains(key); });
  const auto put_back = [&](Fresh shaders, Fresh records, std::vector<std::string> quad_keys) {
    std::lock_guard lock(s.noted_mu);
    if (!s.noted) return;
    std::ranges::move(shaders, std::back_inserter(s.noted->fresh_shaders));
    std::ranges::move(records, std::back_inserter(s.noted->fresh));
    std::ranges::move(quad_keys, std::back_inserter(s.noted->fresh_quads));
  };
  if (!fresh_shaders.empty()) {
    auto whole = append(*dir / kShadersFile, disk.shaders_whole, kShadersTag, fresh_shaders);
    if (!whole) {
      put_back(std::move(fresh_shaders), std::move(fresh), std::move(fresh_quads));
      return std::unexpected(std::move(whole.error()));
    }
    disk.shaders_whole = *whole;
    for (auto& [hash, _] : fresh_shaders) disk.shaders.insert(std::move(hash));
  }
  if (!fresh.empty()) {
    auto whole = append(*dir / kFile, disk.whole, kTag, fresh);
    if (!whole) {
      put_back({}, std::move(fresh), std::move(fresh_quads));
      return std::unexpected(std::move(whole.error()));
    }
    disk.whole = *whole;
  }
  const usize count = fresh.size();
  for (auto& [key, _] : fresh) disk.keys.insert(std::move(key));
  if (!fresh_quads.empty()) {
    std::string lines;
    for (const auto& key : fresh_quads) {
      lines += key;
      lines += '\n';
    }
    auto written = write_at(*dir / kQuadsFile, std::nullopt,
                            std::span<const u8>(reinterpret_cast<const u8*>(lines.data()), lines.size()));
    if (!written) {
      put_back({}, {}, std::move(fresh_quads));
      return std::unexpected(std::move(written.error()));
    }
    for (auto& key : fresh_quads) disk.quads.insert(std::move(key));
  }
  return Saved{count, disk.keys.size()};
}

std::unordered_map<std::string, std::vector<u8>> containers() {
  const auto dir = blobs::dir();
  if (!dir) return {};
  return detail::parse_shaders(bytes_of(pipeline::detail::read_file(*dir / kShadersFile))).first;
}

std::unordered_set<std::string> quads() {
  const auto dir = blobs::dir();
  if (!dir) return {};
  const auto file = pipeline::detail::read_file(*dir / kQuadsFile);
  std::unordered_set<std::string> out;
  if (!file) return out;
  const std::string_view text(reinterpret_cast<const char*>(file->data()), file->size());
  for (usize at = 0; at < text.size();) {
    const usize end = std::min(text.find('\n', at), text.size());
    std::string_view line = text.substr(at, end - at);
    at = end + 1;
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (!line.empty()) out.emplace(line);
  }
  return out;
}

std::unique_ptr<GraphicsState> Listed::graphics() const {
  if (!state) return nullptr;
  auto graphics = std::make_unique<GraphicsState>();
  for (const auto& [kind, data] : *state) {
    if (kind == kInputLayout) {
      const auto layout = input_layout(data);
      if (!layout) continue;
      const D3D12_INPUT_LAYOUT_DESC desc{layout->elements.data(), static_cast<u32>(layout->elements.size())};
      // The layout fits at +8 of the 24 bytes; the state copies the elements
      // and their names.
      alignas(8) u8 subobject[24] = {};
      std::memcpy(subobject, &kind, 4);
      std::memcpy(subobject + 8, &desc, sizeof desc);
      graphics->read(kind, subobject);
    } else {
      // The type, then the data as the title had it at +4; the room of the
      // largest subobject, so a short record reads zeros.
      u8 subobject[4 + 336] = {};
      std::memcpy(subobject, &kind, 4);
      if (!data.empty()) std::memcpy(subobject + 4, data.data(), std::min<usize>(data.size(), 336));
      graphics->read(kind, subobject);
    }
  }
  return graphics;
}

std::string Listed::key() const {
  std::vector<std::pair<std::string_view, std::string_view>> named;
  named.reserve(shaders.size());
  for (const auto& [stage, hash] : shaders) named.emplace_back(stage, hash);
  return make::key_of(named, graphics().get());
}

std::vector<Listed> list() {
  const auto dir = blobs::dir();
  if (!dir) return {};
  return detail::parse(bytes_of(pipeline::detail::read_file(*dir / kFile))).first;
}

namespace detail {

std::pair<std::vector<Listed>, u64> parse(std::span<const u8> bytes) {
  std::vector<Listed> records;
  if (bytes.size() < kTag.size() || std::memcmp(bytes.data(), kTag.data(), kTag.size()) != 0) return {std::move(records), 0};
  Reader at{bytes.subspan(kTag.size())};
  u64 whole = kTag.size();
  for (;;) {
    const auto len = at.word();
    const auto body = len ? at.bytes(*len) : std::nullopt;
    auto record = body ? listed(*body) : std::nullopt;
    if (!record) break;
    whole += 4 + u64{*len};
    records.push_back(std::move(*record));
  }
  return {std::move(records), whole};
}

std::pair<std::unordered_map<std::string, std::vector<u8>>, u64> parse_shaders(std::span<const u8> bytes) {
  std::unordered_map<std::string, std::vector<u8>> stored;
  if (bytes.size() < kShadersTag.size() || std::memcmp(bytes.data(), kShadersTag.data(), kShadersTag.size()) != 0)
    return {std::move(stored), 0};
  Reader at{bytes.subspan(kShadersTag.size())};
  u64 whole = kShadersTag.size();
  for (;;) {
    const auto len = at.word();
    const auto container = len ? at.bytes(*len) : std::nullopt;
    if (!container) break;
    whole += 4 + container->size();
    const auto hash = blake3_256(*container);
    stored.insert_or_assign(pipeline::detail::hex(std::span<const u8>(hash).first(8)),
                            std::vector<u8>(container->begin(), container->end()));
  }
  return {std::move(stored), whole};
}

void reset() {
  State& s = state();
  std::scoped_lock lock(s.disk_mu, s.noted_mu);
  s.noted.reset();
  s.disk.reset();
}

}  // namespace detail

}  // namespace larp::gpu::pipeline::created
