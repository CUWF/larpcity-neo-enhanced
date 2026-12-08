#include "larp/hle/modules/dstorage/store.h"

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <shared_mutex>
#include <chrono>
#include <thread>
#include <memory>
#include <unordered_map>

#include "larp/core/crc32.h"
#include "larp/core/hash.h"
#include "larp/core/log.h"
#include "larp/formats/bcpack.h"
#include "larp/hle/modules/dstorage.h"

namespace larp::hle::dstorage::store {
namespace {

constexpr u8 kMagic[16] = {'l', 'a', 'r', 'p', ' ', 'd', 's', 't', 'o', 'r', 'a', 'g', 'e', 0, 0, 0};
// The layout of the two files.
constexpr u32 kFormat = 1;
// Magic and identity.
constexpr u64 kHeader = 48;
// Key, data offset, path length, decoded length, decoded CRC, own CRC.
constexpr usize kIndexRecord = kKey + 8 + 4 + 4 + 4 + 4;
constexpr u32 kRecordMagic = 'L' | 'D' << 8 | 'S' << 16 | u32{'R'} << 24;
// Magic, path length, key.
constexpr usize kRecordHead = 4 + 4 + kKey;
// Decoded bytes waiting for the writer.
constexpr u64 kQueueBytes = u64{256} << 20;
constexpr u64 kDefaultCapGb = 256;

// Not opened yet, being read, serving, or failed to open.
enum : u8 { kOff, kLoading, kReady, kFailed };
std::atomic<u8> g_state{kOff};
// Cleared when a write fails: nothing more is stored.
std::atomic<bool> g_writing{true};
std::atomic<bool> g_full{false};
std::atomic<u64> g_pending{0};

// Counts since the last report (the last two are the store's size).
std::atomic<u64> g_hits, g_hit_bytes, g_misses, g_bad, g_memory, g_unready, g_unknown_file, g_stored, g_stored_bytes,
    g_duplicates, g_dropped, g_over_cap, g_checked, g_different, g_entries, g_data_end;

void put32(u8* p, u32 v) { std::memcpy(p, &v, 4); }
void put64(u8* p, u64 v) { std::memcpy(p, &v, 8); }
u32 get32(const u8* p) {
  u32 v;
  std::memcpy(&v, p, 4);
  return v;
}
u64 get64(const u8* p) {
  u64 v;
  std::memcpy(&v, p, 8);
  return v;
}

struct Loc {
  u64 offset;
  u32 path_len;
  u32 len;
  u32 crc;
  [[nodiscard]] u64 record_len() const noexcept { return kRecordHead + u64{path_len} + len; }
  friend bool operator==(const Loc&, const Loc&) = default;
};

struct Entry {
  std::array<u8, kKey> key;
  std::string path;
  Kept bytes;  // gives its room in the queue back when the entry goes
};

struct Store {
  Path data;
  u64 cap = 0;
  // By the hash of the key: where the entry's data record is.
  std::shared_mutex index_mu;
  std::unordered_map<u64, Loc> index;
  std::mutex queue_mu;
  std::condition_variable wake;
  std::deque<Entry> queue;
  std::condition_variable idle;  // tests: the queue emptied
  bool writing_one = false;
};

Store* g_store = nullptr;  // set once by open(); lives until exit
std::once_flag g_once;

// An owned Win32 file handle.
struct Handle {
  HANDLE h = INVALID_HANDLE_VALUE;
  Handle() = default;
  explicit Handle(HANDLE x) : h(x) {}
  Handle(Handle&& o) noexcept : h(std::exchange(o.h, INVALID_HANDLE_VALUE)) {}
  Handle& operator=(Handle&& o) noexcept {
    std::swap(h, o.h);
    return *this;
  }
  ~Handle() {
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
  }
  [[nodiscard]] bool ok() const noexcept { return h != INVALID_HANDLE_VALUE; }
};

bool read_all_at(HANDLE f, u8* out, usize len, u64 at) {
  while (len > 0) {
    OVERLAPPED o{};
    o.Offset = static_cast<DWORD>(at);
    o.OffsetHigh = static_cast<DWORD>(at >> 32);
    DWORD n = 0;
    const DWORD want = static_cast<DWORD>(std::min<usize>(len, 1u << 30));
    if (!ReadFile(f, out, want, &n, &o) || n == 0) return false;
    out += n;
    len -= n;
    at += n;
  }
  return true;
}

bool write_all_at(HANDLE f, const u8* bytes, usize len, u64 at) {
  while (len > 0) {
    OVERLAPPED o{};
    o.Offset = static_cast<DWORD>(at);
    o.OffsetHigh = static_cast<DWORD>(at >> 32);
    DWORD n = 0;
    const DWORD want = static_cast<DWORD>(std::min<usize>(len, 1u << 30));
    if (!WriteFile(f, bytes, want, &n, &o) || n == 0) return false;
    bytes += n;
    len -= n;
    at += n;
  }
  return true;
}

std::optional<u64> file_len(HANDLE f) {
  LARGE_INTEGER n;
  if (!GetFileSizeEx(f, &n)) return std::nullopt;
  return static_cast<u64>(n.QuadPart);
}

bool set_len(HANDLE f, u64 len) {
  FILE_END_OF_FILE_INFO e{};
  e.EndOfFile.QuadPart = static_cast<LONGLONG>(len);
  return SetFileInformationByHandle(f, FileEndOfFileInfo, &e, sizeof e) != 0;
}

// The open data and index files and where each ends.
struct Files {
  Handle data, index;
  u64 data_end = kHeader, index_end = kHeader;
};

// Opens the two files (emptied if another identity made them) and reads the index.
std::optional<Files> load(Store& store, const Path& dir) {
  const auto open = [&](const wchar_t* name) {
    // A second process does not write the same store.
    return Handle(CreateFileW((dir / name).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  };
  Files files{open(L"data-cpp.bin"), open(L"index-cpp.bin")};
  if (!files.data.ok() || !files.index.ok()) return std::nullopt;
  std::array<u8, kHeader> header{};
  std::memcpy(header.data(), kMagic, 16);
  const auto id = detail::identity();
  std::memcpy(header.data() + 16, id.data(), 32);
  const auto ours = [&](HANDLE f) {
    std::array<u8, kHeader> found{};
    return read_all_at(f, found.data(), found.size(), 0) && found == header;
  };
  if (!(ours(files.data.h) && ours(files.index.h))) {
    const u64 had = file_len(files.data.h).value_or(0);
    if (!set_len(files.data.h, 0) || !set_len(files.index.h, 0) ||
        !write_all_at(files.data.h, header.data(), header.size(), 0) ||
        !write_all_at(files.index.h, header.data(), header.size(), 0))
      return std::nullopt;
    LARP_LOG(Info, "dstorage", "dstorage store: new (another decoder, format or none before)",
             log_arg("dir", dir.string()), log_arg("emptied_mb", had >> 20));
    return files;
  }
  const auto data_len = file_len(files.data.h), index_len = file_len(files.index.h);
  if (!data_len || !index_len) return std::nullopt;
  const usize whole = static_cast<usize>((*index_len - kHeader) / kIndexRecord);
  std::vector<u8> records(whole * kIndexRecord);
  if (!records.empty() && !read_all_at(files.index.h, records.data(), records.size(), kHeader)) return std::nullopt;
  std::unordered_map<u64, Loc> map;
  map.reserve(whole);
  u64 data_end = kHeader, bad = 0;
  for (usize r = 0; r < whole; ++r) {
    const u8* rec = records.data() + r * kIndexRecord;
    const u32 own = get32(rec + kIndexRecord - 4);
    const Loc loc{get64(rec + kKey), get32(rec + kKey + 8), get32(rec + kKey + 12), get32(rec + kKey + 16)};
    const u64 end = loc.offset + loc.record_len();
    if (crc32(0, std::span<const u8>(rec, kIndexRecord - 4)) != own || loc.offset < kHeader || end < loc.offset ||
        end > *data_len) {
      ++bad;
      continue;
    }
    // A later record of a key (one stored again after a bad read) wins.
    map[detail::fnv(std::span<const u8>(rec, kKey))] = loc;
    data_end = std::max(data_end, end);
  }
  const u64 index_end = kHeader + whole * kIndexRecord;
  if (*index_len > index_end && !set_len(files.index.h, index_end)) return std::nullopt;
  if (*data_len > data_end && !set_len(files.data.h, data_end)) return std::nullopt;
  g_entries.store(map.size(), std::memory_order_relaxed);
  g_data_end.store(data_end, std::memory_order_relaxed);
  LARP_LOG(Info, "dstorage", "dstorage store: read", log_arg("dir", dir.string()), log_arg("entries", map.size()),
           log_arg("mb", data_end >> 20), log_arg("cap_gb", store.cap >> 30), log_arg("bad_records", bad),
           log_arg("torn_index_bytes", *index_len - index_end), log_arg("unindexed_data_bytes", *data_len - data_end));
  {
    std::unique_lock lock(store.index_mu);
    store.index = std::move(map);
  }
  files.data_end = data_end;
  files.index_end = index_end;
  return files;
}

// The writer: appends each queued entry not already stored, data record
// first, then its index record, then makes it visible.
void write(Store& store, Files files) {
  for (;;) {
    std::optional<Entry> taken;
    {
      std::unique_lock lock(store.queue_mu);
      store.writing_one = false;
      if (store.queue.empty()) store.idle.notify_all();
      store.wake.wait(lock, [&] { return !store.queue.empty(); });
      taken.emplace(std::move(store.queue.front()));
      store.queue.pop_front();
      store.writing_one = true;
    }
    Entry& entry = *taken;
    const auto bytes = entry.bytes.bytes();
    const usize n = bytes.size();
    const u64 hash = detail::fnv(entry.key);
    {
      std::shared_lock lock(store.index_mu);
      if (store.index.contains(hash)) {
        g_duplicates.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
    }
    const Loc loc{files.data_end, static_cast<u32>(entry.path.size()), static_cast<u32>(n), crc32(0, bytes)};
    if (files.data_end + loc.record_len() > store.cap) {
      if (!g_full.exchange(true, std::memory_order_relaxed))
        LARP_LOG(Debug, "dstorage", "dstorage store: full (LARP_DSTORAGE_CACHE_GB); nothing more is stored",
                 log_arg("cap_gb", store.cap >> 30));
      g_over_cap.fetch_add(1, std::memory_order_relaxed);
      continue;
    }
    std::vector<u8> head(kRecordHead + entry.path.size());
    put32(head.data(), kRecordMagic);
    put32(head.data() + 4, loc.path_len);
    std::memcpy(head.data() + 8, entry.key.data(), kKey);
    std::memcpy(head.data() + kRecordHead, entry.path.data(), entry.path.size());
    std::array<u8, kIndexRecord> record{};
    std::memcpy(record.data(), entry.key.data(), kKey);
    put64(record.data() + kKey, loc.offset);
    put32(record.data() + kKey + 8, loc.path_len);
    put32(record.data() + kKey + 12, loc.len);
    put32(record.data() + kKey + 16, loc.crc);
    put32(record.data() + kIndexRecord - 4, crc32(0, std::span<const u8>(record.data(), kIndexRecord - 4)));
    const bool written = write_all_at(files.data.h, head.data(), head.size(), loc.offset) &&
                         write_all_at(files.data.h, bytes.data(), n, loc.offset + head.size()) &&
                         write_all_at(files.index.h, record.data(), record.size(), files.index_end);
    if (!written) {
      g_writing.store(false, std::memory_order_relaxed);
      LARP_LOG(Warn, "dstorage", "dstorage store: a write failed; nothing more is stored in this run",
               log_arg("os", static_cast<u32>(GetLastError())));
      std::lock_guard lock(store.queue_mu);
      store.queue.clear();
      continue;
    }
    files.data_end += loc.record_len();
    files.index_end += kIndexRecord;
    usize entries;
    {
      std::unique_lock lock(store.index_mu);
      store.index[hash] = loc;
      entries = store.index.size();
    }
    g_stored.fetch_add(1, std::memory_order_relaxed);
    g_stored_bytes.fetch_add(loc.len, std::memory_order_relaxed);
    g_entries.store(entries, std::memory_order_relaxed);
    g_data_end.store(files.data_end, std::memory_order_relaxed);
  }
}

// Each thread's own read handle on the data file.
struct Reader {
  std::optional<Handle> file;
};
thread_local Reader t_reader;

}  // namespace

namespace detail {

u64 fnv(std::span<const u8> bytes) noexcept {
  u64 h = 0xcbf2'9ce4'8422'2325;
  for (const u8 b : bytes) h = (h ^ b) * 0x0100'0000'01b3;
  return h;
}

std::array<u8, kKey> key_of(const FileId& file, const Request& request) noexcept {
  std::array<u8, kKey> key{};
  const u64 decoding = request.options & (kZlib | kBcpack);
  const u32 intermediate = (decoding & kZlib) != 0 ? request.intermediate_size : 0;
  const u64 words[4] = {file.path_hash, file.size, file.time, request.offset};
  for (usize i = 0; i < 4; ++i) put64(key.data() + i * 8, words[i]);
  const u32 small[4] = {request.source_size, intermediate, request.destination_size, static_cast<u32>(decoding)};
  for (usize i = 0; i < 4; ++i) put32(key.data() + 32 + i * 4, small[i]);
  return key;
}

// The store's identity: its format and the decoder (its version and tables),
// which fix an entry's bytes. A change to what a key means or to the stages
// before the decoder raises kFormat.
std::array<u8, 32> identity() noexcept {
  Blake3 h;
  h.pod(kFormat);
  static constexpr std::string_view kWho = "larp C++ bcpack";
  const u64 n = kWho.size();
  h.pod(n);
  h.update(kWho.data(), kWho.size());
  h.pod(bcpack::kDecoderVersion);
  const auto blob = bcpack::builtin_blob();
  const u64 m = blob.size();
  h.pod(m);
  h.update(blob);
  return h.finish256();
}

bool wait_idle(u32 timeout_ms) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (g_state.load() == kLoading)
    if (std::chrono::steady_clock::now() > until) return false;
    else std::this_thread::sleep_for(std::chrono::milliseconds(1));
  if (g_store == nullptr || g_state.load() != kReady) return g_state.load() != kLoading;
  std::unique_lock lock(g_store->queue_mu);
  return g_store->idle.wait_until(lock, until, [] { return g_store->queue.empty() && !g_store->writing_one; });
}

}  // namespace detail

bool check() noexcept {
#if defined(LARP_DIAGNOSTICS)
  static const bool on = [] {
    const char* v = std::getenv("LARP_DSTORAGE_CACHE_CHECK");
    return v != nullptr && std::string_view(v) == "1";
  }();
  return on;
#else
  return false;
#endif
}

void open(const Path& dir) {
  bool first = false;
  std::call_once(g_once, [&] { first = true; });
  if (!first) return;
  u64 cap_gb = kDefaultCapGb;
  if (const char* v = std::getenv("LARP_DSTORAGE_CACHE_GB")) {
    char* end = nullptr;
    const unsigned long long x = std::strtoull(v, &end, 10);
    if (end != v && *end == 0) cap_gb = x;
  }
  g_store = new Store;
  g_store->data = dir / L"data-cpp.bin";
  g_store->cap = cap_gb << 30;
  g_state.store(kLoading, std::memory_order_relaxed);
  struct Start {
    Path dir;
  };
  auto* start = new Start{dir};
  const auto body = [](void* p) -> DWORD {
    const std::unique_ptr<Start> start(static_cast<Start*>(p));
    SetThreadDescription(GetCurrentThread(), L"dstorage store");
    if (auto files = load(*g_store, start->dir)) {
      g_state.store(kReady, std::memory_order_relaxed);
      write(*g_store, std::move(*files));
    } else {
      g_state.store(kFailed, std::memory_order_relaxed);
      LARP_LOG(Warn, "dstorage", "dstorage store: cannot be opened; nothing is stored or served",
               log_arg("dir", start->dir.string()), log_arg("os", static_cast<u32>(GetLastError())));
    }
    return 0;
  };
  const HANDLE t = CreateThread(nullptr, 0, static_cast<LPTHREAD_START_ROUTINE>(body), start, 0, nullptr);
  if (t == nullptr) {
    delete start;
    g_state.store(kFailed, std::memory_order_relaxed);
    return;
  }
  CloseHandle(t);
}

std::optional<FileId> FileId::of(std::string_view path, void* handle) {
  BY_HANDLE_FILE_INFORMATION info;
  if (!GetFileInformationByHandle(static_cast<HANDLE>(handle), &info)) return std::nullopt;
  FileId id;
  id.path.reserve(path.size());
  // Lower case as Rust's to_lowercase on the title's (ASCII) paths.
  for (const char c : path) id.path += (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
  id.path_hash = detail::fnv(std::span<const u8>(reinterpret_cast<const u8*>(id.path.data()), id.path.size()));
  id.size = u64{info.nFileSizeHigh} << 32 | info.nFileSizeLow;
  id.time = u64{info.ftLastWriteTime.dwHighDateTime} << 32 | info.ftLastWriteTime.dwLowDateTime;
  return id;
}

Kept::~Kept() { g_pending.fetch_sub(bytes_.size(), std::memory_order_relaxed); }

std::optional<Wanted> Wanted::of(const Request& request, const FileId* file) {
  if ((request.options & kBcpack) == 0) return std::nullopt;
  const u8 s = g_state.load(std::memory_order_relaxed);
  if (s != kLoading && s != kReady) return std::nullopt;
  if ((request.options & kMemorySource) != 0) {
    g_memory.fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  if (file == nullptr) {
    g_unknown_file.fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  return Wanted(detail::key_of(*file, request), file);
}

std::optional<Stored> Wanted::get() const {
  if (g_state.load(std::memory_order_relaxed) != kReady || g_store == nullptr) {
    g_unready.fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  Store& store = *g_store;
  const u64 hash = detail::fnv(key_);
  Loc loc;
  {
    std::shared_lock lock(store.index_mu);
    const auto it = store.index.find(hash);
    if (it == store.index.end()) {
      g_misses.fetch_add(1, std::memory_order_relaxed);
      return std::nullopt;
    }
    loc = it->second;
  }
  // This thread's own handle on the data file.
  if (!t_reader.file)
    t_reader.file.emplace(CreateFileW(store.data.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!t_reader.file->ok()) {
    g_unready.fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  Stored stored;
  stored.record.resize(static_cast<usize>(loc.record_len()));
  stored.start = kRecordHead + loc.path_len;
  const bool read = read_all_at(t_reader.file->h, stored.record.data(), stored.record.size(), loc.offset);
  const u8* r = stored.record.data();
  const bool ok = read && get32(r) == kRecordMagic && get32(r + 4) == loc.path_len &&
                  std::memcmp(r + 8, key_.data(), kKey) == 0 && loc.path_len == file_->path.size() &&
                  std::memcmp(r + kRecordHead, file_->path.data(), loc.path_len) == 0 &&
                  crc32(0, stored.bytes()) == loc.crc;
  if (ok) {
    g_hits.fetch_add(1, std::memory_order_relaxed);
    g_hit_bytes.fetch_add(loc.len, std::memory_order_relaxed);
    return stored;
  }
  g_bad.fetch_add(1, std::memory_order_relaxed);
  std::unique_lock lock(store.index_mu);
  if (const auto it = store.index.find(hash); it != store.index.end() && it->second == loc) store.index.erase(it);
  return std::nullopt;
}

std::optional<Kept> Wanted::keep(std::span<const u8> bytes) const {
  if (!g_writing.load(std::memory_order_relaxed) || g_state.load(std::memory_order_relaxed) == kFailed)
    return std::nullopt;
  if (g_full.load(std::memory_order_relaxed)) {
    g_over_cap.fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  const u64 n = bytes.size();
  if (g_pending.fetch_add(n, std::memory_order_relaxed) + n > kQueueBytes) {
    g_pending.fetch_sub(n, std::memory_order_relaxed);
    g_dropped.fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  return Kept(std::vector<u8>(bytes.begin(), bytes.end()));
}

void Wanted::put(Kept bytes) const {
  if (g_store == nullptr) return;
  {
    std::lock_guard lock(g_store->queue_mu);
    g_store->queue.push_back(Entry{key_, file_->path, std::move(bytes)});
  }
  g_store->wake.notify_one();
}

void Wanted::checked(const Request& request, std::span<const u8> stored,
                     std::optional<std::span<const u8>> decoded) const {
  g_checked.fetch_add(1, std::memory_order_relaxed);
  if (decoded && std::ranges::equal(*decoded, stored)) return;
  const u64 n = g_different.fetch_add(1, std::memory_order_relaxed) + 1;
  if (n <= 8 || (n & (n - 1)) == 0) {
    i64 first = -1;
    if (decoded)
      for (usize i = 0; i < std::min(decoded->size(), stored.size()); ++i)
        if ((*decoded)[i] != stored[i]) {
          first = static_cast<i64>(i);
          break;
        }
    LARP_LOG(Warn, "dstorage", "dstorage store: a stored result differs from its decode", log_arg("mismatches", n),
             log_arg("path", file_->path), log_arg("offset", request.offset),
             log_arg("source_size", request.source_size), log_arg("destination_size", request.destination_size),
             log_arg("options", request.options), log_arg("stored", stored.size()),
             log_arg("decoded", decoded ? static_cast<i64>(decoded->size()) : -1), log_arg("first_difference", first));
  }
}

void report() {
  const auto take = [](std::atomic<u64>& a) { return a.exchange(0, std::memory_order_relaxed); };
  const u8 s = g_state.load(std::memory_order_relaxed);
  const char* state = s == kOff       ? "off"
                      : s == kLoading ? "being read"
                      : s == kReady   ? (g_full.load() ? "full" : !g_writing.load() ? "on, not writing" : "on")
                                      : "failed";
  LARP_LOG(Debug, "dstorage", "dstorage store", log_arg("state", std::string_view(state)),
           log_arg("served", take(g_hits)), log_arg("served_bytes", take(g_hit_bytes)),
           log_arg("not_found", take(g_misses)), log_arg("bad_entries", take(g_bad)),
           log_arg("memory_source", take(g_memory)), log_arg("not_read_yet", take(g_unready)),
           log_arg("file_not_known", take(g_unknown_file)), log_arg("stored", take(g_stored)),
           log_arg("stored_bytes", take(g_stored_bytes)), log_arg("already_stored", take(g_duplicates)),
           log_arg("queue_full", take(g_dropped)), log_arg("over_cap", take(g_over_cap)),
           log_arg("entries", g_entries.load()), log_arg("bytes", g_data_end.load()),
           log_arg("checked", take(g_checked)), log_arg("different", take(g_different)));
}

}  // namespace larp::hle::dstorage::store
