// Instruction text in AMD's SP3 assembly syntax (port of larp-shader
// gfx10/sp3.rs).
#pragma once

#include <string>

#include "larp/shader/gfx10_fields.h"

namespace larp::shader::gfx10 {

// The instruction in SP3 syntax, e.g. `v_add_f32 v1, 0.5, v8`. Branch
// targets are written `label_<byte offset>`.
[[nodiscard]] std::string text(const Instruction& inst, bool wave64);

// One operand as SP3 writes it (s4, s[0:1], vcc, v[2:5], 0.5, lit(0x...), attr0.x).
[[nodiscard]] std::string operand_text(const Operand& o);

}  // namespace larp::shader::gfx10
