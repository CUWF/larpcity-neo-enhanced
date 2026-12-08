// DirectStorage through its method tables, as the title calls it: files
// under the current directory, memory sources, zlib streams built by hand
// (stored blocks), status entries in queue order, and the result store.
#include <windows.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#include "check.h"
#include "larp/core/crc32.h"
#include "larp/hle/modules/dstorage.h"
#include "larp/hle/modules/dstorage/store.h"

using namespace larp;
namespace ds = larp::hle::dstorage;
using ds::Hresult;

namespace {

void** vt(void* obj) { return *static_cast<void***>(obj); }

template <class F>
F slot(void* obj, usize i) {
  return reinterpret_cast<F>(vt(obj)[i]);
}

void* factory() {
  void* f = nullptr;
  CHECK(ds::DStorageGetFactory(&ds::kFactory, &f) == 0);
  return f;
}

void* status_array(void* f, u32 capacity) {
  void* a = nullptr;
  using Fn = Hresult (*)(void*, u32, const char*, const ds::Guid*, void**);
  CHECK(slot<Fn>(f, 5)(f, capacity, "test", nullptr, &a) == 0);
  return a;
}

void* make_queue(void* f, u16 capacity, i8 priority = 0) {
  ds::QueueDesc d{};
  d.capacity = capacity;
  d.priority = priority;
  d.name = "test queue";
  void* q = nullptr;
  using Fn = Hresult (*)(void*, const ds::QueueDesc*, const ds::Guid*, void**);
  CHECK(slot<Fn>(f, 10)(f, &d, nullptr, &q) == 0);
  return q;
}

void* open_file(void* f, const std::filesystem::path& p) {
  void* file = nullptr;
  using Fn = Hresult (*)(void*, const wchar_t*, const ds::Guid*, void**);
  const Hresult hr = slot<Fn>(f, 4)(f, p.c_str(), nullptr, &file);
  CHECK(hr == 0);
  return file;
}

void enqueue(void* q, const ds::Request& r) { slot<void (*)(void*, const ds::Request*)>(q, 3)(q, &r); }
void enqueue_status(void* q, void* a, u32 i) { slot<void (*)(void*, void*, u32)>(q, 4)(q, a, i); }
void submit(void* q) { slot<void (*)(void*)>(q, 6)(q); }
void close_queue(void* q) { slot<void (*)(void*)>(q, 8)(q); }
u32 release(void* o) { return slot<u32 (*)(void*)>(o, 2)(o); }
bool complete(void* a, u32 i) { return slot<bool (*)(void*, u32)>(a, 3)(a, i); }
Hresult result(void* a, u32 i) { return slot<Hresult (*)(void*, u32)>(a, 4)(a, i); }

Hresult wait(void* a, u32 i) {
  for (int k = 0; k < 5000 && !complete(a, i); ++k) Sleep(1);
  return result(a, i);
}

// A zlib stream of stored blocks (no compression), with its Adler-32.
std::vector<u8> zlib_stored(std::span<const u8> data) {
  std::vector<u8> s = {0x78, 0x01};
  usize at = 0;
  do {
    const usize n = std::min<usize>(data.size() - at, 65535);
    const bool last = at + n == data.size();
    s.push_back(last ? 1 : 0);
    s.push_back(static_cast<u8>(n));
    s.push_back(static_cast<u8>(n >> 8));
    s.push_back(static_cast<u8>(~n));
    s.push_back(static_cast<u8>(~n >> 8));
    s.insert(s.end(), data.begin() + static_cast<std::ptrdiff_t>(at), data.begin() + static_cast<std::ptrdiff_t>(at + n));
    at += n;
  } while (at < data.size());
  u32 a = 1, b = 0;
  for (const u8 x : data) {
    a = (a + x) % 65521;
    b = (b + a) % 65521;
  }
  const u32 adler = b << 16 | a;
  for (int k = 3; k >= 0; --k) s.push_back(static_cast<u8>(adler >> (k * 8)));
  return s;
}

std::vector<u8> pattern(usize n, u32 seed) {
  std::vector<u8> v(n);
  for (u8& b : v) {
    seed = seed * 1'664'525u + 1'013'904'223u;
    b = static_cast<u8>(seed >> 24);
  }
  return v;
}

std::filesystem::path test_dir() {
  std::error_code ec;
  const auto d = std::filesystem::current_path(ec) / "larp-dstorage-test";
  std::filesystem::create_directories(d, ec);
  return d;
}

ds::Request plain(void* file, u64 offset, u32 size, void* dst) {
  ds::Request r{};
  r.source = file;
  r.offset = offset;
  r.source_size = size;
  r.destination = dst;
  r.destination_size = size;
  return r;
}

}  // namespace

TEST(dstorage_factory_and_unknown_interface) {
  void* out = nullptr;
  const ds::Guid other{1, 2, 3, {4, 5, 6, 7, 8, 9, 10, 11}};
  CHECK(ds::DStorageGetFactory(&other, &out) == ds::kNoInterface);
  CHECK(ds::DStorageGetFactory(nullptr, &out) == ds::kNoInterface);
  CHECK(factory() != nullptr);
}

TEST(dstorage_reads_files_and_memory_with_zlib_in_queue_order) {
  void* f = factory();
  const auto dir = test_dir();
  const auto data = pattern(300'000, 7);
  const auto packed = zlib_stored(data);
  const auto path = dir / L"source.bin";
  {
    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    o.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    o.write(reinterpret_cast<const char*>(packed.data()), static_cast<std::streamsize>(packed.size()));
  }
  void* file = open_file(f, path);
  void* q = make_queue(f, 64);
  void* a = status_array(f, 4);
  std::vector<u8> plain_out(data.size()), zlib_file_out(data.size()), zlib_mem_out(data.size() + 100);
  // A plain read, a zlib read from the file, and one from memory whose
  // stream ends short of the destination (allowed).
  enqueue(q, plain(file, 0, static_cast<u32>(data.size()), plain_out.data()));
  ds::Request z = plain(file, data.size(), static_cast<u32>(packed.size()), zlib_file_out.data());
  z.options = ds::kZlib;
  z.destination_size = static_cast<u32>(data.size());
  enqueue(q, z);
  ds::Request m{};
  m.options = ds::kZlib | ds::kMemorySource;
  m.source = packed.data();
  m.source_size = static_cast<u32>(packed.size());
  m.destination = zlib_mem_out.data();
  m.destination_size = static_cast<u32>(zlib_mem_out.size());
  enqueue(q, m);
  enqueue_status(q, a, 0);
  // Nothing starts before Submit.
  CHECK(result(a, 0) == static_cast<Hresult>(0x8000000Au));  // E_PENDING
  submit(q);
  CHECK(wait(a, 0) == 0);
  CHECK(plain_out == data);
  CHECK(zlib_file_out == data);
  CHECK(std::memcmp(zlib_mem_out.data(), data.data(), data.size()) == 0);

  // A bad stream fails its status entry with ERROR_INVALID_DATA; the next
  // entry, after a good read, is success again.
  std::vector<u8> bad = packed;
  bad[bad.size() - 1] ^= 1;  // the Adler-32
  ds::Request b = m;
  b.source = bad.data();
  enqueue(q, b);
  enqueue_status(q, a, 1);
  enqueue(q, m);
  enqueue_status(q, a, 2);
  submit(q);
  CHECK(wait(a, 1) == ds::kInvalidData);
  CHECK(wait(a, 2) == 0);

  // A source that runs past the file's end: ERROR_HANDLE_EOF.
  enqueue(q, plain(file, data.size() + packed.size() - 10, 100, plain_out.data()));
  enqueue_status(q, a, 3);
  submit(q);
  CHECK(wait(a, 3) == ds::kEndOfFile);
  CHECK(!ds::destination_in_flight(reinterpret_cast<uptr>(plain_out.data()), plain_out.size()));

  // Out-of-range status index: ignored; result of a bad index: E_INVALIDARG.
  enqueue_status(q, a, 99);
  CHECK(result(a, 99) == static_cast<Hresult>(0x80070057u));
  close_queue(q);
  release(q);
  release(a);
  release(file);
}

TEST(dstorage_unsupported_requests_fail_and_close_drops_unsubmitted) {
  void* f = factory();
  void* q = make_queue(f, 8, 1);
  void* a = status_array(f, 2);
  u8 dst[16] = {};
  ds::Request page{};
  page.options = ds::kPageDestination | ds::kMemorySource;
  page.source = dst;
  page.source_size = 4;
  page.destination = dst;
  page.destination_size = 4;
  enqueue(q, page);
  enqueue_status(q, a, 0);
  ds::Request odd = page;
  odd.options = ds::kMemorySource | (u64{1} << 5);  // a further transform
  enqueue(q, odd);
  enqueue_status(q, a, 1);
  submit(q);
  CHECK(wait(a, 0) == static_cast<Hresult>(0x80004001u));  // E_NOTIMPL
  CHECK(wait(a, 1) == static_cast<Hresult>(0x80004001u));
  // Not submitted, then closed: the entry stays pending and the array's
  // reference is given back (release reaches 0 below without a crash).
  ds::Request ok = page;
  ok.options = ds::kMemorySource;
  enqueue(q, ok);
  void* a2 = status_array(f, 1);
  enqueue_status(q, a2, 0);
  close_queue(q);
  CHECK(result(a2, 0) == static_cast<Hresult>(0x8000000Au));
  release(q);
  release(a);
  CHECK(release(a2) == 0);
}

TEST(dstorage_store_keys_and_round_trip) {
  namespace st = ds::store;
  const auto dir = test_dir() / L"store";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);  // a previous run's (its writer held the files until it ended)
  std::filesystem::create_directories(dir, ec);
  // FNV-1a and the key's layout, as the Rust's.
  CHECK(st::detail::fnv({}) == 0xcbf2'9ce4'8422'2325ull);
  const u8 a = 'a';
  CHECK(st::detail::fnv(std::span<const u8>(&a, 1)) == 0xaf63'dc4c'8601'ec8cull);
  st::FileId id;
  id.path = "x:\\data\\pack.bin";
  id.path_hash = 1;
  id.size = 2;
  id.time = 3;
  ds::Request r{};
  r.options = ds::kZlib | (u64{7} << 1);
  r.offset = 4;
  r.source_size = 5;
  r.intermediate_size = 6;
  r.destination_size = 7;
  const auto key = st::detail::key_of(id, r);
  u64 w[4];
  u32 sm[4];
  std::memcpy(w, key.data(), 32);
  std::memcpy(sm, key.data() + 32, 16);
  CHECK(w[0] == 1 && w[1] == 2 && w[2] == 3 && w[3] == 4);
  CHECK(sm[0] == 5 && sm[1] == 6 && sm[2] == 7 && sm[3] == (ds::kZlib | (u64{7} << 1)));
  r.options = u64{7} << 1;  // no zlib: no intermediate size in the key
  std::memcpy(sm, st::detail::key_of(id, r).data() + 32, 16);
  CHECK(sm[1] == 0);
  CHECK(st::detail::identity() == st::detail::identity());

  // Before the store is open nothing is wanted; then a BCPack request from a
  // known file is, a memory source or plain read is not.
  CHECK(!st::Wanted::of(r, &id));
  st::open(dir);
  REQUIRE(st::detail::wait_idle(5000));
  CHECK(st::Wanted::of(r, &id).has_value());
  CHECK(!st::Wanted::of(r, nullptr));
  ds::Request mem = r;
  mem.options |= ds::kMemorySource;
  CHECK(!st::Wanted::of(mem, &id));
  ds::Request raw = r;
  raw.options = 0;
  CHECK(!st::Wanted::of(raw, &id));

  // keep / put / get: the bytes come back, checked.
  const auto bytes = pattern(70'000, 3);
  const auto wanted = st::Wanted::of(r, &id);
  REQUIRE(wanted.has_value());
  CHECK(!wanted->get());  // not stored yet
  auto kept = wanted->keep(bytes);
  REQUIRE(kept.has_value());
  wanted->put(std::move(*kept));
  REQUIRE(st::detail::wait_idle(5000));
  const auto stored = wanted->get();
  REQUIRE(stored.has_value());
  CHECK(std::ranges::equal(stored->bytes(), bytes));
  // The same key again is a duplicate: still one entry, same bytes.
  auto again = wanted->keep(bytes);
  REQUIRE(again.has_value());
  wanted->put(std::move(*again));
  REQUIRE(st::detail::wait_idle(5000));
  CHECK(wanted->get().has_value());
  // The files carry the store's magic.
  std::ifstream data(dir / L"data-cpp.bin", std::ios::binary);
  char magic[13] = {};
  data.read(magic, 13);
  CHECK(std::string_view(magic, 13) == "larp dstorage");
}
