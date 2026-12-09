// The decoded-result store (port of larp-hle modules/dstorage/store.rs): the
// bytes a BCPack request with a file source decoded to, kept across runs so
// that the same request again is a read of the store and a copy, with no
// inflate and no BCPack decode.
//
// An entry is keyed by what decides its bytes: the file as the title opened
// it (path, size, modification time), the source offset and size, the size
// between the zlib and BCPack stages (with zlib), the options' decoding bits
// and the destination size. A memory-source request is never served, and a
// failed decode is never stored.
//
// Two files in the given folder: `data-cpp.bin` (records appended: magic,
// path length, key, path, decoded bytes) and `index-cpp.bin` (one fixed
// record per entry: key, data offset, lengths, the decoded bytes' CRC-32, the
// record's own CRC-32), written after the data record. Both start with the
// store's identity: a magic and the BLAKE3 of the store's format, the C++
// BCPack decoder's version and its tables; another identity empties both.
// (The Rust build's identity hashes its own decoder's sources, which this
// build cannot reproduce, so the C++ build keeps its own files: with the
// Rust's names the two builds would empty each other's store in turn.)
// At the start the index is read whole: a record whose CRC fails or that
// points past the data is ignored, a torn record at the end and data no
// record names are cut off. A hit checks magic, key, path and CRC before it
// is served; one that fails is dropped from the index and decoded again.
//
// One writer thread takes entries from a queue of at most 256 MiB of decoded
// bytes; a result that does not fit is not stored (counted). The store stops
// taking entries at `LARP_DSTORAGE_CACHE_GB` of data (256 by default).
#pragma once

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "larp/core/base.h"
#include "larp/core/platform.h"

namespace larp::hle::dstorage {

struct Request;

namespace store {

inline constexpr usize kKey = 48;

// `LARP_DSTORAGE_CACHE_CHECK=1` in diagnostics builds: a hit is decoded as
// well and the two compared. Always false otherwise.
[[nodiscard]] bool check() noexcept;

// Keeps decoded results in `dir` across runs; read on a thread of its own,
// and until it is, nothing is served.
void open(const Path& dir);

// A file the title opened, as the store tells it apart: its path as the
// title gave it (lower case), size and modification time.
struct FileId {
  std::string path;
  u64 path_hash = 0;
  u64 size = 0;
  u64 time = 0;
  // From the title's path and the open handle; nullopt if its size and time
  // cannot be read (then nothing of it is stored).
  [[nodiscard]] static std::optional<FileId> of(std::string_view path, void* handle);
};

// Decoded bytes held for the writer; their room in its queue is given back
// when they go.
class Kept {
 public:
  explicit Kept(std::vector<u8> bytes) noexcept : bytes_(std::move(bytes)) {}
  Kept(Kept&& o) noexcept : bytes_(std::move(o.bytes_)) { o.bytes_.clear(); }
  Kept& operator=(Kept&&) = delete;
  Kept(const Kept&) = delete;
  ~Kept();
  [[nodiscard]] std::span<const u8> bytes() const noexcept { return bytes_; }

 private:
  std::vector<u8> bytes_;
};

// A stored result read back: the reading thread's scratch buffer (given back
// when this goes, unless it is larger than 8 MiB) and the decoded bytes in it.
struct Stored {
  std::vector<u8> record;
  usize start = 0;
  usize end = 0;
  Stored() = default;
  Stored(Stored&&) noexcept = default;
  Stored& operator=(Stored&&) noexcept = default;
  ~Stored();
  [[nodiscard]] std::span<const u8> bytes() const noexcept {
    return std::span<const u8>(record).subspan(start, end - start);
  }
};

// A request the store could serve or keep.
class Wanted {
 public:
  // The store's interest in a request: BCPack (with or without zlib) from a
  // file the store can tell apart, while the store is open. zlib alone is
  // not stored: its inflate is a small part of the time, and a hit would
  // read more bytes than the source it saves.
  [[nodiscard]] static std::optional<Wanted> of(const Request& request, const FileId* file);

  // The stored result, checked, if there is one.
  [[nodiscard]] std::optional<Stored> get() const;
  // A copy of `bytes` for the writer, if its queue has room.
  [[nodiscard]] std::optional<Kept> keep(std::span<const u8> bytes) const;
  // Hands a request's decoded bytes (decode and destination done) to the writer.
  void put(Kept bytes) const;
  // The check's result: stored bytes against a decode of the same request
  // (nullopt: the decode failed). The first mismatches are said.
  void checked(const Request& request, std::span<const u8> stored, std::optional<std::span<const u8>> decoded) const;

  [[nodiscard]] const std::array<u8, kKey>& key() const noexcept { return key_; }

 private:
  Wanted(const std::array<u8, kKey>& key, const FileId* file) : key_(key), file_(file) {}
  std::array<u8, kKey> key_;
  const FileId* file_;
};

// The store's line of the diagnostics report.
void report();

namespace detail {
[[nodiscard]] u64 fnv(std::span<const u8> bytes) noexcept;
[[nodiscard]] std::array<u8, kKey> key_of(const FileId& file, const Request& request) noexcept;
[[nodiscard]] std::array<u8, 32> identity() noexcept;
// Waits (tests) until the store has been read and the writer's queue is empty.
bool wait_idle(u32 timeout_ms);
// The store's size limit from `LARP_DSTORAGE_CACHE_GB` (256 without a
// number), in bytes, saturating.
[[nodiscard]] u64 parse_cap_bytes(std::optional<std::string_view> raw) noexcept;

// A store of its own in `dir` (tests): the process's store and its writer
// thread are not involved; entries are appended and read on the caller's thread.
class Private {
 public:
  enum class Outcome : u8 { Stored, Duplicate, OverCap, Oversized, Failed };
  Private(const Path& dir, u64 cap);
  ~Private();
  Private(const Private&) = delete;
  Private& operator=(const Private&) = delete;
  // Opens the two files and reads the index (again: the files are closed first).
  [[nodiscard]] bool load();
  void close_files();
  Outcome append(const FileId& file, const Request& request, std::span<const u8> payload);
  [[nodiscard]] std::optional<Stored> get(const FileId& file, const Request& request);
  // Whether a read finds this thread without a handle on the data file.
  [[nodiscard]] bool no_reader(const FileId& file, const Request& request);
  [[nodiscard]] bool holds(const FileId& file, const Request& request);
  [[nodiscard]] usize entries();
  [[nodiscard]] u64 data_end() const;
  [[nodiscard]] u64 index_end() const;
  bool write_data(u64 at, std::span<const u8> bytes);
  bool write_index(u64 at, std::span<const u8> bytes);
  // Where the entry's decoded bytes start in the data file.
  [[nodiscard]] std::optional<u64> payload_offset(const FileId& file, const Request& request);

 private:
  struct Impl;
  Impl* impl_;
};
// This thread's reader: its handle closed, its scratch buffer dropped, the
// scratch buffer's capacity.
void forget_reader_for_tests();
void drop_reader_scratch_for_tests();
[[nodiscard]] usize reader_scratch_capacity_for_tests();
}  // namespace detail

}  // namespace store
}  // namespace larp::hle::dstorage
