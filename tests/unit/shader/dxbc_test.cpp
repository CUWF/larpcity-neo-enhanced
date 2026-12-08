// DXBC container and DXIL program: a valid layout and the cases the
// synthetic refdiff stream does not reach.
#include <cstring>
#include <vector>

#include "check.h"
#include "larp/shader/dxbc.h"

using namespace larp;
namespace s = larp::shader;

namespace {
void put32(std::vector<u8>& out, u32 v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<u8>(v >> (8 * i)));
}
// A DXIL part: header, then `pre` bytes, then 8 bytes of bitcode, with the
// bitcode offset given.
std::vector<u8> program(u32 offset, usize pre) {
  std::vector<u8> p;
  put32(p, 1u << 16 | 6u << 4 | 5);  // vertex, SM 6.5
  put32(p, static_cast<u32>((24 + pre + 8) / 4));
  p.insert(p.end(), {'D', 'X', 'I', 'L'});
  put32(p, 0x106);
  put32(p, offset);
  put32(p, 8);
  p.insert(p.end(), pre, 0);
  p.insert(p.end(), {0x42, 0x43, 0xC0, 0xDE, 1, 2, 3, 4});
  return p;
}
}  // namespace

TEST(dxbc_container_and_program) {
  const auto body = program(16, 0);
  std::vector<u8> c{'D', 'X', 'B', 'C'};
  c.insert(c.end(), 16, 0xAB);
  c.insert(c.end(), {1, 0, 0, 0});
  put32(c, static_cast<u32>(0x24 + 8 + body.size()));
  put32(c, 1);
  put32(c, 0x24);
  c.insert(c.end(), {'D', 'X', 'I', 'L'});
  put32(c, static_cast<u32>(body.size()));
  c.insert(c.end(), body.begin(), body.end());
  c.insert(c.end(), {9, 9, 9});  // bytes after the container are not part of it
  const auto k = s::Container::parse(c);
  REQUIRE(k.has_value());
  CHECK(k->size == c.size() - 3 && k->raw.size() == k->size && k->major == 1 && k->minor == 0);
  REQUIRE(k->part(s::fourcc::kDxil) != nullptr);
  CHECK(k->part(s::fourcc::kHash) == nullptr);
  const auto d = s::DxilProgram::parse(k->part(s::fourcc::kDxil)->data);
  REQUIRE(d.has_value());
  CHECK(d->kind == s::ShaderKind::Vertex && d->sm_major == 6 && d->sm_minor == 5 && d->dxil_version == 0x106);
  CHECK(d->bitcode.size() == 8 && d->is_standard_layout() && d->xbox_extras() == s::XboxExtras{});
  CHECK(s::FourCC::of("A\x01" "BC").text() == "A.BC");
}

TEST(dxbc_errors) {
  // A bitcode offset below the 16-byte header points the magic check at the
  // header's own fields, so it fails there; "bitcode offset too small" (the
  // Rust's last check, kept) cannot be reached by a part under 1 GiB.
  const auto e = s::DxilProgram::parse(program(12, 4));
  CHECK(!e && e.error() == s::ShaderError::malformed("bitcode lacks LLVM magic"));
  CHECK(e.error().message() == "malformed shader: bitcode lacks LLVM magic");
  CHECK(s::Container::parse(std::vector<u8>(0x20, 0)).error() == s::ShaderError::not_dxbc());
  CHECK(s::ShaderError::isa(0x40, "x").message() == "GFX10 code at 0x40: x");
  CHECK(s::ShaderError::unsupported(8, "v_foo").message() == "GFX10 code at 0x8: v_foo is not supported");
}
