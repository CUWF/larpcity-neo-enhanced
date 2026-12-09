// Port of larp-shader emit/host.rs's `stub_vs`, `stub_ps` and `stub`.
#include "larp/shader/emit/host.h"

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

#include "larp/shader/dxbc.h"
#include "larp/shader/emit/bitcode.h"
#include "larp/shader/emit/rect.h"
#include "larp/shader/emit/shader.h"

namespace larp::shader::emit::host {
namespace {

using bitcode::Attr;
using bitcode::Term;
using bitcode::V;
using container::SigElement;

// What the stage declares that a pipeline must match.
std::expected<std::vector<SigElement>, std::string> sig(std::span<const u8> dxil, FourCC fourcc) {
  const auto c = Container::parse(dxil);
  if (!c) return std::unexpected(c.error().message());
  const Part* p = c->part(fourcc);
  if (!p) return std::vector<SigElement>{};
  auto rows = signature(p->data);
  if (!rows) return std::unexpected(rows.error().message());
  return std::move(*rows);
}

HostShader stub(bool pixel, std::vector<SigElement> outputs) {
  shader::Shader s(pixel);
  const usize b = s.entry;
  for (usize id = 0; id < outputs.size(); ++id) {
    const SigElement& e = outputs[id];
    for (u8 col = 0; col < e.cols; ++col) {
      const bool is_float = e.comp == 9;
      const V zero = is_float ? s.m.f32_const(0) : s.m.i32_const(0);
      const std::array<V, 4> args{
          s.m.i32_const(static_cast<u32>(id)),
          s.m.i32_const(0),
          s.m.i8_const(col),
          zero,
      };
      s.op(b, is_float ? "storeOutput.f32" : "storeOutput.i32", Attr::NoUnwind, s.t.void_, 5,
           std::span<const V>(args));
    }
  }
  for (SigElement& e : outputs) {
    // (`(1 << cols) - 1` in a u8, as the Rust's release build)
    e.usage = static_cast<u8>((u32{1} << (e.cols & 7)) - 1);
  }
  s.outputs = std::move(outputs);
  s.m.terminate(b, Term::ret());
  HostShader out;
  out.stage = pixel ? HwStage::Ps : HwStage::Vs;
  out.dxil = s.finish();
  return out;
}

}  // namespace

std::expected<HostShader, std::string> stub_vs(const HostShader& ps) {
  auto inputs = sig(ps.dxil, fourcc::kIsg1);
  if (!inputs) return std::unexpected(inputs.error());
  std::vector<SigElement> outputs;
  for (SigElement& e : *inputs) {
    if (e.kind == 0 || e.kind == 3 || e.kind == 6 || e.kind == 7) outputs.push_back(std::move(e));
  }
  if (std::none_of(outputs.begin(), outputs.end(), [](const SigElement& e) { return e.kind == 3; })) {
    u32 row = 0;
    for (const SigElement& e : outputs) {
      if (e.row) row = std::max(row, *e.row + 1);
    }
    SigElement position;
    position.name = "SV_Position";
    position.index = 0;
    position.kind = 3;
    position.comp = 9;
    position.interp = 4;
    position.row = row;
    position.col = 0;
    position.cols = 4;
    position.usage = 0;
    position.half = false;
    outputs.push_back(std::move(position));
  }
  return stub(false, std::move(outputs));
}

HostShader stub_ps() {
  SigElement target;
  target.name = "SV_Target";
  target.index = 0;
  target.kind = 16;
  target.comp = 9;
  target.interp = 0;
  target.row = 0;
  target.col = 0;
  target.cols = 4;
  target.usage = 0;
  target.half = false;
  return stub(true, std::vector<SigElement>{std::move(target)});
}

}  // namespace larp::shader::emit::host
