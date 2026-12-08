#include "larp/pipeline/cache.h"

#include <system_error>

#include "larp/core/config.h"
#include "larp/core/hash.h"
#include "larp/core/log.h"
#include "larp/core/prof.h"

namespace larp::pipeline {

CacheKey CacheKey::of(const Converter& c, std::span<const u8> input) noexcept {
  Blake3 h;
  const auto id = c.id();
  h.update(id.data(), id.size());
  const u8 zero = 0;
  h.pod(zero);
  const u32 v = c.version();  // little-endian on every target we build for
  h.pod(v);
  h.update(input);
  return CacheKey{h.finish256()};
}

std::string CacheKey::hex() const {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string s(64, '0');
  for (usize i = 0; i < 32; ++i) {
    s[2 * i] = kDigits[hash[i] >> 4];
    s[2 * i + 1] = kDigits[hash[i] & 15];
  }
  return s;
}

Result<Cache> Cache::open(Path root) noexcept {
  LARP_TRY(ensure_outside_repo(root));
  std::error_code ec;
  std::filesystem::create_directories(root, ec);
  if (ec) return err(Errc::Io, ec.value());
  return Cache(std::move(root));
}

Path Cache::path_for(const CacheKey& key) const {
  const std::string h = key.hex();
  return root_ / h.substr(0, 2) / h.substr(2);
}

Result<Path> Cache::get_or_convert(const Converter& c, std::span<const u8> input) const noexcept {
  Path path;
  {
    LARP_ZONE("cache: look up");
    path = path_for(CacheKey::of(c, input));
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec)) return path;
  }
  auto out = c.convert(input);
  if (!out) {
    LARP_LOG(Error, "pipeline", "converter failed", log_arg("converter", c.id()), log_arg("version", c.version()));
    return std::unexpected(out.error());
  }
  LARP_ZONE("cache: write");
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) return err(Errc::Io, ec.value());
  LARP_TRY(write_file_atomic(path, *out));
  return path;
}

}  // namespace larp::pipeline
