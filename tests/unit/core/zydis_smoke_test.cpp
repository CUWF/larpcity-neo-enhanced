// Zydis is linked and decodes x86-64 as the loader expects.
#include <Zydis/Zydis.h>

#include "check.h"

TEST(zydis_decodes_rip_relative_load) {
  // mov r9, [rip+0x798DB29] (the compute_root_view entry in the game tables)
  const unsigned char code[] = {0x4C, 0x8B, 0x0D, 0x29, 0xDB, 0x98, 0x07};
  ZydisDecoder d;
  REQUIRE(ZYAN_SUCCESS(ZydisDecoderInit(&d, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64)));
  ZydisDecodedInstruction insn;
  ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
  REQUIRE(ZYAN_SUCCESS(ZydisDecoderDecodeFull(&d, code, sizeof code, &insn, ops)));
  CHECK(insn.length == 7);
  CHECK(insn.mnemonic == ZYDIS_MNEMONIC_MOV);
  CHECK(ops[1].type == ZYDIS_OPERAND_TYPE_MEMORY);
  CHECK(ops[1].mem.base == ZYDIS_REGISTER_RIP);
  CHECK(insn.raw.disp.offset == 3);  // what Function::rip_relative records
  CHECK(insn.raw.disp.value == 0x798DB29);
}
