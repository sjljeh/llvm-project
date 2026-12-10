//===-- IA64InstrInfo.td - IA-64 Instruction Set -----------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Minimal Intel Itanium (IA-64) instruction definitions for target bring-up.
//
// Note: IA64::BUNDLE is automatically inherited from TargetOpcode::BUNDLE
// defined in llvm/Target/Target.td and serves as the 128-bit bundle container
// in both MachineInstr and MCInst representations.
//
//===----------------------------------------------------------------------===//

class IA64Inst<dag outs, dag ins, string asmstr, list<dag> pattern = []>
    : Instruction {
  field bits<41> Inst;
  field bits<41> SoftFail = 0;

  let Namespace = "IA64";
  let OutOperandList = outs;
  let InOperandList = ins;
  let AsmString = asmstr;
  let Pattern = pattern;
  let Size = 16;
}

// Placeholder M-unit NOP (Intel Itanium Architecture SDM, Vol. 3, Format M48:
// major opcode 0, x3 = 0, x6 = 0x01, y = 0, imm21 = 0, qp = p0).
let hasSideEffects = 0, mayLoad = 0, mayStore = 0 in
def NOP_M : IA64Inst<(outs), (ins), "nop.m 0"> {
  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = 0b000001;
  let Inst{26}    = 0b0;
  let Inst{25-6}  = 0;
  let Inst{5-0}   = 0b000000;
}
