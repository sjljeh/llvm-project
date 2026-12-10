//===-- IA64InstrInfo.td - IA-64 Instruction Set -----------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Complete Intel Itanium (IA-64) 41-bit instruction set definitions covering
// A-unit, M-unit, I-unit, F-unit, B-unit, and X-unit instructions, pseudo
// instructions, and canonical assembler aliases per Intel Itanium Architecture
// SDM, Vol. 3 (Rev. 2.3).
//
//===----------------------------------------------------------------------===//

include "IA64InstrFormats.td"

//===----------------------------------------------------------------------===//
// Subtarget Feature Predicates
//===----------------------------------------------------------------------===//

def HasBrLong     : Predicate<"Subtarget->hasBrLong()">,
                    AssemblerPredicate<(all_of FeatureBrLong), "brlong">;
def HasCmp8Xchg16 : Predicate<"Subtarget->hasCmp8Xchg16()">,
                    AssemblerPredicate<(all_of FeatureCmp8Xchg16), "cmp8xchg16">;
def HasHintPause  : Predicate<"Subtarget->hasHintPause()">,
                    AssemblerPredicate<(all_of FeatureHintPause), "hint-pause">;
def HasPoulson    : Predicate<"Subtarget->hasPoulson()">,
                    AssemblerPredicate<(all_of FeaturePoulson), "poulson">;

//===----------------------------------------------------------------------===//
// Pseudo & Meta Instructions
//===----------------------------------------------------------------------===//

// Architectural stop-bit marker (`;;`) inserted between instruction groups
// prior to 128-bit bundle packetization.
let isMeta = 1, hasSideEffects = 0, mayLoad = 0, mayStore = 0 in
def STOP : IA64Pseudo<(outs), (ins), ";;">;

// Assembler-only pseudo instructions for immediate shift aliases whose encoded
// length field is (64 - count6), expanded by IA64AsmParser into dep.z / extr.
class IA64AsmShiftPseudo<dag iops, string asmstr>
    : IA64BaseInst<(outs GR:$r1), !con(iops, (ins qp_op:$qp)), asmstr, UnitI,
                   ""> {
  let isPseudo = 1;
  let isCodeGenOnly = 0;
  let isAsmParserOnly = 1;
  let IsPredicated = 1;
  let Size = 0;
}

def SHL_IMM  : IA64AsmShiftPseudo<(ins GR:$r2, uimm6:$count6),
                                  "shl $r1 = $r2, $count6">;
def SHR_IMM  : IA64AsmShiftPseudo<(ins GR:$r3, uimm6:$count6),
                                  "shr $r1 = $r3, $count6">;
def SHRU_IMM : IA64AsmShiftPseudo<(ins GR:$r3, uimm6:$count6),
                                  "shr.u $r1 = $r3, $count6">;

//===----------------------------------------------------------------------===//
// A-Unit Instructions (DecoderNamespace = "A", executes in M or I slot)
//===----------------------------------------------------------------------===//

// Format A1: Integer ALU reg-reg (op=8, x2a=0, ve=0).
let isAdd = 1, isCommutable = 1 in
def ADD     : FmtA1<0x0, 0b00, "add $r1 = $r2, $r3">;
let isAdd = 1, isCommutable = 1 in
def ADD_1   : FmtA1<0x0, 0b01, "add $r1 = $r2, $r3, 1">;
def SUB     : FmtA1<0x1, 0b01, "sub $r1 = $r2, $r3">;
def SUB_1   : FmtA1<0x1, 0b00, "sub $r1 = $r2, $r3, 1">;
def ADDP4   : FmtA1<0x2, 0b00, "addp4 $r1 = $r2, $r3">;
let isCommutable = 1 in {
  def AND   : FmtA1<0x3, 0b00, "and $r1 = $r2, $r3">;
  def OR    : FmtA1<0x3, 0b10, "or $r1 = $r2, $r3">;
  def XOR   : FmtA1<0x3, 0b11, "xor $r1 = $r2, $r3">;
}
def ANDCM   : FmtA1<0x3, 0b01, "andcm $r1 = $r2, $r3">;

// Format A2: Shift Left and Add (op=8, x2a=0, ve=0).
def SHLADD   : FmtA2<0x4, "shladd $r1 = $r2, $ct2, $r3">;
def SHLADDP4 : FmtA2<0x6, "shladdp4 $r1 = $r2, $ct2, $r3">;

// Format A3: Integer ALU imm8-reg (op=8, x2a=0, ve=0).
def SUB_IMM   : FmtA3<0x9, 0b01, "sub $r1 = $imm8, $r3">;
def AND_IMM   : FmtA3<0xB, 0b00, "and $r1 = $imm8, $r3">;
def ANDCM_IMM : FmtA3<0xB, 0b01, "andcm $r1 = $imm8, $r3">;
def OR_IMM    : FmtA3<0xB, 0b10, "or $r1 = $imm8, $r3">;
def XOR_IMM   : FmtA3<0xB, 0b11, "xor $r1 = $imm8, $r3">;

// Format A4: Add Imm14 (op=8, x2a=2/3, ve=0).
let isAdd = 1, isReMaterializable = 1, isAsCheapAsAMove = 1 in
def ADDS      : FmtA4<0b10, "adds $r1 = $imm14, $r3">;
def ADDP4_IMM : FmtA4<0b11, "addp4 $r1 = $imm14, $r3">;

// Format A5: Add Imm22 (op=9, r3 in GR0_3).
let isAdd = 1, isMoveImm = 1, isReMaterializable = 1, isAsCheapAsAMove = 1 in
def ADDL : FmtA5<"addl $r1 = $imm22, $r3">;

// Format A6/A7/A8: Integer Compare (cmp / cmp4, op=C/D/E).
multiclass IA64CmpFamily<string pfx, bits<2> x2_reg, bits<2> x2_imm> {
  // Format A6: reg-reg (tb=0).
  def _LT          : FmtA6<0xC, x2_reg, 0, 0, pfx # ".lt $p1, $p2 = $r2, $r3">;
  let IsUncondPredWriter = 1 in
  def _LT_UNC      : FmtA6<0xC, x2_reg, 0, 1, pfx # ".lt.unc $p1, $p2 = $r2, $r3">;
  def _EQ_AND      : FmtA6<0xC, x2_reg, 1, 0, pfx # ".eq.and $p1, $p2 = $r2, $r3">;
  def _NE_AND      : FmtA6<0xC, x2_reg, 1, 1, pfx # ".ne.and $p1, $p2 = $r2, $r3">;

  def _LTU         : FmtA6<0xD, x2_reg, 0, 0, pfx # ".ltu $p1, $p2 = $r2, $r3">;
  let IsUncondPredWriter = 1 in
  def _LTU_UNC     : FmtA6<0xD, x2_reg, 0, 1, pfx # ".ltu.unc $p1, $p2 = $r2, $r3">;
  def _EQ_OR       : FmtA6<0xD, x2_reg, 1, 0, pfx # ".eq.or $p1, $p2 = $r2, $r3">;
  def _NE_OR       : FmtA6<0xD, x2_reg, 1, 1, pfx # ".ne.or $p1, $p2 = $r2, $r3">;

  def _EQ          : FmtA6<0xE, x2_reg, 0, 0, pfx # ".eq $p1, $p2 = $r2, $r3">;
  let IsUncondPredWriter = 1 in
  def _EQ_UNC      : FmtA6<0xE, x2_reg, 0, 1, pfx # ".eq.unc $p1, $p2 = $r2, $r3">;
  def _EQ_OR_ANDCM : FmtA6<0xE, x2_reg, 1, 0, pfx # ".eq.or.andcm $p1, $p2 = $r2, $r3">;
  def _NE_OR_ANDCM : FmtA6<0xE, x2_reg, 1, 1, pfx # ".ne.or.andcm $p1, $p2 = $r2, $r3">;

  // Format A7: parallel signed compare against r0 (tb=1, r2=0).
  def _GT_AND_Z      : FmtA7<0xC, x2_reg, 0, 0, pfx # ".gt.and $p1, $p2 = r0, $r3">;
  def _LE_AND_Z      : FmtA7<0xC, x2_reg, 0, 1, pfx # ".le.and $p1, $p2 = r0, $r3">;
  def _GE_AND_Z      : FmtA7<0xC, x2_reg, 1, 0, pfx # ".ge.and $p1, $p2 = r0, $r3">;
  def _LT_AND_Z      : FmtA7<0xC, x2_reg, 1, 1, pfx # ".lt.and $p1, $p2 = r0, $r3">;

  def _GT_OR_Z       : FmtA7<0xD, x2_reg, 0, 0, pfx # ".gt.or $p1, $p2 = r0, $r3">;
  def _LE_OR_Z       : FmtA7<0xD, x2_reg, 0, 1, pfx # ".le.or $p1, $p2 = r0, $r3">;
  def _GE_OR_Z       : FmtA7<0xD, x2_reg, 1, 0, pfx # ".ge.or $p1, $p2 = r0, $r3">;
  def _LT_OR_Z       : FmtA7<0xD, x2_reg, 1, 1, pfx # ".lt.or $p1, $p2 = r0, $r3">;

  def _GT_OR_ANDCM_Z : FmtA7<0xE, x2_reg, 0, 0, pfx # ".gt.or.andcm $p1, $p2 = r0, $r3">;
  def _LE_OR_ANDCM_Z : FmtA7<0xE, x2_reg, 0, 1, pfx # ".le.or.andcm $p1, $p2 = r0, $r3">;
  def _GE_OR_ANDCM_Z : FmtA7<0xE, x2_reg, 1, 0, pfx # ".ge.or.andcm $p1, $p2 = r0, $r3">;
  def _LT_OR_ANDCM_Z : FmtA7<0xE, x2_reg, 1, 1, pfx # ".lt.or.andcm $p1, $p2 = r0, $r3">;

  // Format A8: imm8-reg.
  def _LT_IMM          : FmtA8<0xC, x2_imm, 0, 0, pfx # ".lt $p1, $p2 = $imm8, $r3">;
  let IsUncondPredWriter = 1 in
  def _LT_UNC_IMM      : FmtA8<0xC, x2_imm, 0, 1, pfx # ".lt.unc $p1, $p2 = $imm8, $r3">;
  def _EQ_AND_IMM      : FmtA8<0xC, x2_imm, 1, 0, pfx # ".eq.and $p1, $p2 = $imm8, $r3">;
  def _NE_AND_IMM      : FmtA8<0xC, x2_imm, 1, 1, pfx # ".ne.and $p1, $p2 = $imm8, $r3">;

  def _LTU_IMM         : FmtA8<0xD, x2_imm, 0, 0, pfx # ".ltu $p1, $p2 = $imm8, $r3">;
  let IsUncondPredWriter = 1 in
  def _LTU_UNC_IMM     : FmtA8<0xD, x2_imm, 0, 1, pfx # ".ltu.unc $p1, $p2 = $imm8, $r3">;
  def _EQ_OR_IMM       : FmtA8<0xD, x2_imm, 1, 0, pfx # ".eq.or $p1, $p2 = $imm8, $r3">;
  def _NE_OR_IMM       : FmtA8<0xD, x2_imm, 1, 1, pfx # ".ne.or $p1, $p2 = $imm8, $r3">;

  def _EQ_IMM          : FmtA8<0xE, x2_imm, 0, 0, pfx # ".eq $p1, $p2 = $imm8, $r3">;
  let IsUncondPredWriter = 1 in
  def _EQ_UNC_IMM      : FmtA8<0xE, x2_imm, 0, 1, pfx # ".eq.unc $p1, $p2 = $imm8, $r3">;
  def _EQ_OR_ANDCM_IMM : FmtA8<0xE, x2_imm, 1, 0, pfx # ".eq.or.andcm $p1, $p2 = $imm8, $r3">;
  def _NE_OR_ANDCM_IMM : FmtA8<0xE, x2_imm, 1, 1, pfx # ".ne.or.andcm $p1, $p2 = $imm8, $r3">;
}

defm CMP  : IA64CmpFamily<"cmp",  0b00, 0b10>;
defm CMP4 : IA64CmpFamily<"cmp4", 0b01, 0b11>;

// Format A9: Parallel Multimedia Integer ALU (op=8, x2a=1).
// SDM Vol. 3 Tables 4-13..4-15: padd=x4:0, psub=x4:1, pavg=x4:2, pavgsub=x4:3, pcmp=x4:9.
def PADD1     : FmtA9<0, 0, 0x0, 0b00, "padd1 $r1 = $r2, $r3">;
def PADD1_SSS : FmtA9<0, 0, 0x0, 0b01, "padd1.sss $r1 = $r2, $r3">;
def PADD1_UUU : FmtA9<0, 0, 0x0, 0b10, "padd1.uuu $r1 = $r2, $r3">;
def PADD1_UUS : FmtA9<0, 0, 0x0, 0b11, "padd1.uus $r1 = $r2, $r3">;
def PSUB1     : FmtA9<0, 0, 0x1, 0b00, "psub1 $r1 = $r2, $r3">;
def PSUB1_SSS : FmtA9<0, 0, 0x1, 0b01, "psub1.sss $r1 = $r2, $r3">;
def PSUB1_UUU : FmtA9<0, 0, 0x1, 0b10, "psub1.uuu $r1 = $r2, $r3">;
def PSUB1_UUS : FmtA9<0, 0, 0x1, 0b11, "psub1.uus $r1 = $r2, $r3">;
def PAVG1     : FmtA9<0, 0, 0x2, 0b10, "pavg1 $r1 = $r2, $r3">;
def PAVG1_RAZ : FmtA9<0, 0, 0x2, 0b11, "pavg1.raz $r1 = $r2, $r3">;
def PAVGSUB1  : FmtA9<0, 0, 0x3, 0b10, "pavgsub1 $r1 = $r2, $r3">;
def PCMP1_EQ  : FmtA9<0, 0, 0x9, 0b00, "pcmp1.eq $r1 = $r2, $r3">;
def PCMP1_GT  : FmtA9<0, 0, 0x9, 0b01, "pcmp1.gt $r1 = $r2, $r3">;

def PADD2     : FmtA9<0, 1, 0x0, 0b00, "padd2 $r1 = $r2, $r3">;
def PADD2_SSS : FmtA9<0, 1, 0x0, 0b01, "padd2.sss $r1 = $r2, $r3">;
def PADD2_UUU : FmtA9<0, 1, 0x0, 0b10, "padd2.uuu $r1 = $r2, $r3">;
def PADD2_UUS : FmtA9<0, 1, 0x0, 0b11, "padd2.uus $r1 = $r2, $r3">;
def PSUB2     : FmtA9<0, 1, 0x1, 0b00, "psub2 $r1 = $r2, $r3">;
def PSUB2_SSS : FmtA9<0, 1, 0x1, 0b01, "psub2.sss $r1 = $r2, $r3">;
def PSUB2_UUU : FmtA9<0, 1, 0x1, 0b10, "psub2.uuu $r1 = $r2, $r3">;
def PSUB2_UUS : FmtA9<0, 1, 0x1, 0b11, "psub2.uus $r1 = $r2, $r3">;
def PAVG2     : FmtA9<0, 1, 0x2, 0b10, "pavg2 $r1 = $r2, $r3">;
def PAVG2_RAZ : FmtA9<0, 1, 0x2, 0b11, "pavg2.raz $r1 = $r2, $r3">;
def PAVGSUB2  : FmtA9<0, 1, 0x3, 0b10, "pavgsub2 $r1 = $r2, $r3">;
def PCMP2_EQ  : FmtA9<0, 1, 0x9, 0b00, "pcmp2.eq $r1 = $r2, $r3">;
def PCMP2_GT  : FmtA9<0, 1, 0x9, 0b01, "pcmp2.gt $r1 = $r2, $r3">;

def PADD4     : FmtA9<1, 0, 0x0, 0b00, "padd4 $r1 = $r2, $r3">;
def PSUB4     : FmtA9<1, 0, 0x1, 0b00, "psub4 $r1 = $r2, $r3">;
def PCMP4_EQ  : FmtA9<1, 0, 0x9, 0b00, "pcmp4.eq $r1 = $r2, $r3">;
def PCMP4_GT  : FmtA9<1, 0, 0x9, 0b01, "pcmp4.gt $r1 = $r2, $r3">;

//===----------------------------------------------------------------------===//
// M-Unit Instructions (DecoderNamespace = "M")
//===----------------------------------------------------------------------===//

// Integer Loads (Formats M1, M2, M3) with cache hints none / .nt1 / .nta.
multiclass IA64IntLoadHint<bits<6> x6, string mnem, bit isChk = 0> {
  let IsCheckLoad = isChk in {
    def ""       : FmtM1<x6, 0b00, mnem # " $r1 = [$r3]">;
    def _NT1     : FmtM1<x6, 0b01, mnem # ".nt1 $r1 = [$r3]">;
    def _NTA     : FmtM1<x6, 0b11, mnem # ".nta $r1 = [$r3]">;

    def _REG     : FmtM2<x6, 0b00, mnem # " $r1 = [$r3_wb], $r2">;
    def _NT1_REG : FmtM2<x6, 0b01, mnem # ".nt1 $r1 = [$r3_wb], $r2">;
    def _NTA_REG : FmtM2<x6, 0b11, mnem # ".nta $r1 = [$r3_wb], $r2">;

    def _IMM     : FmtM3<x6, 0b00, mnem # " $r1 = [$r3_wb], $imm9">;
    def _NT1_IMM : FmtM3<x6, 0b01, mnem # ".nt1 $r1 = [$r3_wb], $imm9">;
    def _NTA_IMM : FmtM3<x6, 0b11, mnem # ".nta $r1 = [$r3_wb], $imm9">;
  }
}

defm LD1           : IA64IntLoadHint<0x00, "ld1",           0>;
defm LD2           : IA64IntLoadHint<0x01, "ld2",           0>;
defm LD4           : IA64IntLoadHint<0x02, "ld4",           0>;
defm LD8           : IA64IntLoadHint<0x03, "ld8",           0>;
defm LD1_S         : IA64IntLoadHint<0x04, "ld1.s",         0>;
defm LD2_S         : IA64IntLoadHint<0x05, "ld2.s",         0>;
defm LD4_S         : IA64IntLoadHint<0x06, "ld4.s",         0>;
defm LD8_S         : IA64IntLoadHint<0x07, "ld8.s",         0>;
defm LD1_A         : IA64IntLoadHint<0x08, "ld1.a",         0>;
defm LD2_A         : IA64IntLoadHint<0x09, "ld2.a",         0>;
defm LD4_A         : IA64IntLoadHint<0x0A, "ld4.a",         0>;
defm LD8_A         : IA64IntLoadHint<0x0B, "ld8.a",         0>;
defm LD1_SA        : IA64IntLoadHint<0x0C, "ld1.sa",        0>;
defm LD2_SA        : IA64IntLoadHint<0x0D, "ld2.sa",        0>;
defm LD4_SA        : IA64IntLoadHint<0x0E, "ld4.sa",        0>;
defm LD8_SA        : IA64IntLoadHint<0x0F, "ld8.sa",        0>;
defm LD1_BIAS      : IA64IntLoadHint<0x10, "ld1.bias",      0>;
defm LD2_BIAS      : IA64IntLoadHint<0x11, "ld2.bias",      0>;
defm LD4_BIAS      : IA64IntLoadHint<0x12, "ld4.bias",      0>;
defm LD8_BIAS      : IA64IntLoadHint<0x13, "ld8.bias",      0>;
defm LD1_ACQ       : IA64IntLoadHint<0x14, "ld1.acq",       0>;
defm LD2_ACQ       : IA64IntLoadHint<0x15, "ld2.acq",       0>;
defm LD4_ACQ       : IA64IntLoadHint<0x16, "ld4.acq",       0>;
defm LD8_ACQ       : IA64IntLoadHint<0x17, "ld8.acq",       0>;
defm LD8_FILL      : IA64IntLoadHint<0x1B, "ld8.fill",      0>;
defm LD1_C_CLR     : IA64IntLoadHint<0x20, "ld1.c.clr",     1>;
defm LD2_C_CLR     : IA64IntLoadHint<0x21, "ld2.c.clr",     1>;
defm LD4_C_CLR     : IA64IntLoadHint<0x22, "ld4.c.clr",     1>;
defm LD8_C_CLR     : IA64IntLoadHint<0x23, "ld8.c.clr",     1>;
defm LD1_C_NC      : IA64IntLoadHint<0x24, "ld1.c.nc",      1>;
defm LD2_C_NC      : IA64IntLoadHint<0x25, "ld2.c.nc",      1>;
defm LD4_C_NC      : IA64IntLoadHint<0x26, "ld4.c.nc",      1>;
defm LD8_C_NC      : IA64IntLoadHint<0x27, "ld8.c.nc",      1>;
defm LD1_C_CLR_ACQ : IA64IntLoadHint<0x28, "ld1.c.clr.acq", 1>;
defm LD2_C_CLR_ACQ : IA64IntLoadHint<0x29, "ld2.c.clr.acq", 1>;
defm LD4_C_CLR_ACQ : IA64IntLoadHint<0x2A, "ld4.c.clr.acq", 1>;
defm LD8_C_CLR_ACQ : IA64IntLoadHint<0x2B, "ld8.c.clr.acq", 1>;

// ELF linker-relaxable GOT load `ld8.mov r1 = [r3], sym` (encodes identically
// to ld8 M1 plus an R_IA_64_LDXMOV fixup; skipped by disassembler).
let isAsmParserOnly = 1, mayLoad = 1 in
def LD8_MOV : IA64PredInst<(outs GR:$r1), (ins GR:$r3, imm64:$sym),
                           "ld8.mov $r1 = [$r3], $sym", UnitM, "M"> {
  bits<7> r1;
  bits<7> r3;

  let Inst{40-37} = 0b0100;
  let Inst{36}    = 0b0;
  let Inst{35-30} = 0x03;
  let Inst{29-28} = 0b00;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = 0b0000000;
  let Inst{12-6}  = r1;
}

// Integer Stores (Formats M4, M5) with cache hints none / .nta.
multiclass IA64IntStoreHint<bits<6> x6, string mnem> {
  def ""       : FmtM4<x6, 0b00, mnem # " [$r3] = $r2">;
  def _NTA     : FmtM4<x6, 0b11, mnem # ".nta [$r3] = $r2">;
  def _IMM     : FmtM5<x6, 0b00, mnem # " [$r3_wb] = $r2, $imm9">;
  def _NTA_IMM : FmtM5<x6, 0b11, mnem # ".nta [$r3_wb] = $r2, $imm9">;
}

defm ST1       : IA64IntStoreHint<0x30, "st1">;
defm ST2       : IA64IntStoreHint<0x31, "st2">;
defm ST4       : IA64IntStoreHint<0x32, "st4">;
defm ST8       : IA64IntStoreHint<0x33, "st8">;
defm ST1_REL   : IA64IntStoreHint<0x34, "st1.rel">;
defm ST2_REL   : IA64IntStoreHint<0x35, "st2.rel">;
defm ST4_REL   : IA64IntStoreHint<0x36, "st4.rel">;
defm ST8_REL   : IA64IntStoreHint<0x37, "st8.rel">;
defm ST8_SPILL : IA64IntStoreHint<0x3B, "st8.spill">;

// Floating-Point Loads (Formats M6, M7, M8).
multiclass IA64FPLoadHint<bits<6> x6, string mnem, bit isChk = 0> {
  let IsCheckLoad = isChk in {
    def ""       : FmtM6<x6, 0b00, mnem # " $f1 = [$r3]">;
    def _NT1     : FmtM6<x6, 0b01, mnem # ".nt1 $f1 = [$r3]">;
    def _NTA     : FmtM6<x6, 0b11, mnem # ".nta $f1 = [$r3]">;

    def _REG     : FmtM7<x6, 0b00, mnem # " $f1 = [$r3_wb], $r2">;
    def _NT1_REG : FmtM7<x6, 0b01, mnem # ".nt1 $f1 = [$r3_wb], $r2">;
    def _NTA_REG : FmtM7<x6, 0b11, mnem # ".nta $f1 = [$r3_wb], $r2">;

    def _IMM     : FmtM8<x6, 0b00, mnem # " $f1 = [$r3_wb], $imm9">;
    def _NT1_IMM : FmtM8<x6, 0b01, mnem # ".nt1 $f1 = [$r3_wb], $imm9">;
    def _NTA_IMM : FmtM8<x6, 0b11, mnem # ".nta $f1 = [$r3_wb], $imm9">;
  }
}

defm LDFE       : IA64FPLoadHint<0x00, "ldfe",       0>;
defm LDF8       : IA64FPLoadHint<0x01, "ldf8",       0>;
defm LDFS       : IA64FPLoadHint<0x02, "ldfs",       0>;
defm LDFD       : IA64FPLoadHint<0x03, "ldfd",       0>;
defm LDFE_S     : IA64FPLoadHint<0x04, "ldfe.s",     0>;
defm LDF8_S     : IA64FPLoadHint<0x05, "ldf8.s",     0>;
defm LDFS_S     : IA64FPLoadHint<0x06, "ldfs.s",     0>;
defm LDFD_S     : IA64FPLoadHint<0x07, "ldfd.s",     0>;
defm LDFE_A     : IA64FPLoadHint<0x08, "ldfe.a",     0>;
defm LDF8_A     : IA64FPLoadHint<0x09, "ldf8.a",     0>;
defm LDFS_A     : IA64FPLoadHint<0x0A, "ldfs.a",     0>;
defm LDFD_A     : IA64FPLoadHint<0x0B, "ldfd.a",     0>;
defm LDFE_SA    : IA64FPLoadHint<0x0C, "ldfe.sa",    0>;
defm LDF8_SA    : IA64FPLoadHint<0x0D, "ldf8.sa",    0>;
defm LDFS_SA    : IA64FPLoadHint<0x0E, "ldfs.sa",    0>;
defm LDFD_SA    : IA64FPLoadHint<0x0F, "ldfd.sa",    0>;
defm LDF_FILL   : IA64FPLoadHint<0x1B, "ldf.fill",   0>;
defm LDFE_C_CLR : IA64FPLoadHint<0x20, "ldfe.c.clr", 1>;
defm LDF8_C_CLR : IA64FPLoadHint<0x21, "ldf8.c.clr", 1>;
defm LDFS_C_CLR : IA64FPLoadHint<0x22, "ldfs.c.clr", 1>;
defm LDFD_C_CLR : IA64FPLoadHint<0x23, "ldfd.c.clr", 1>;
defm LDFE_C_NC  : IA64FPLoadHint<0x24, "ldfe.c.nc",  1>;
defm LDF8_C_NC  : IA64FPLoadHint<0x25, "ldf8.c.nc",  1>;
defm LDFS_C_NC  : IA64FPLoadHint<0x26, "ldfs.c.nc",  1>;
defm LDFD_C_NC  : IA64FPLoadHint<0x27, "ldfd.c.nc",  1>;

// Floating-Point Load Pairs (Formats M11, M12).
multiclass IA64FPLoadPairHint<bits<6> x6, string mnem, string incStr,
                              bit isChk = 0> {
  let IsCheckLoad = isChk in {
    def ""       : FmtM11<x6, 0b00, mnem # " $f1, $f2 = [$r3]">;
    def _NT1     : FmtM11<x6, 0b01, mnem # ".nt1 $f1, $f2 = [$r3]">;
    def _NTA     : FmtM11<x6, 0b11, mnem # ".nta $f1, $f2 = [$r3]">;

    def _INC     : FmtM12<x6, 0b00, mnem # " $f1, $f2 = [$r3_wb], " # incStr>;
    def _NT1_INC : FmtM12<x6, 0b01, mnem # ".nt1 $f1, $f2 = [$r3_wb], " # incStr>;
    def _NTA_INC : FmtM12<x6, 0b11, mnem # ".nta $f1, $f2 = [$r3_wb], " # incStr>;
  }
}

defm LDFP8       : IA64FPLoadPairHint<0x01, "ldfp8",       "16", 0>;
defm LDFPS       : IA64FPLoadPairHint<0x02, "ldfps",       "8",  0>;
defm LDFPD       : IA64FPLoadPairHint<0x03, "ldfpd",       "16", 0>;
defm LDFP8_S     : IA64FPLoadPairHint<0x05, "ldfp8.s",     "16", 0>;
defm LDFPS_S     : IA64FPLoadPairHint<0x06, "ldfps.s",     "8",  0>;
defm LDFPD_S     : IA64FPLoadPairHint<0x07, "ldfpd.s",     "16", 0>;
defm LDFP8_A     : IA64FPLoadPairHint<0x09, "ldfp8.a",     "16", 0>;
defm LDFPS_A     : IA64FPLoadPairHint<0x0A, "ldfps.a",     "8",  0>;
defm LDFPD_A     : IA64FPLoadPairHint<0x0B, "ldfpd.a",     "16", 0>;
defm LDFP8_SA    : IA64FPLoadPairHint<0x0D, "ldfp8.sa",    "16", 0>;
defm LDFPS_SA    : IA64FPLoadPairHint<0x0E, "ldfps.sa",    "8",  0>;
defm LDFPD_SA    : IA64FPLoadPairHint<0x0F, "ldfpd.sa",    "16", 0>;
defm LDFP8_C_CLR : IA64FPLoadPairHint<0x21, "ldfp8.c.clr", "16", 1>;
defm LDFPS_C_CLR : IA64FPLoadPairHint<0x22, "ldfps.c.clr", "8",  1>;
defm LDFPD_C_CLR : IA64FPLoadPairHint<0x23, "ldfpd.c.clr", "16", 1>;
defm LDFP8_C_NC  : IA64FPLoadPairHint<0x25, "ldfp8.c.nc",  "16", 1>;
defm LDFPS_C_NC  : IA64FPLoadPairHint<0x26, "ldfps.c.nc",  "8",  1>;
defm LDFPD_C_NC  : IA64FPLoadPairHint<0x27, "ldfpd.c.nc",  "16", 1>;

// Floating-Point Stores (Formats M9, M10).
multiclass IA64FPStoreHint<bits<6> x6, string mnem> {
  def ""       : FmtM9<x6, 0b00, mnem # " [$r3] = $f2">;
  def _NTA     : FmtM9<x6, 0b11, mnem # ".nta [$r3] = $f2">;
  def _IMM     : FmtM10<x6, 0b00, mnem # " [$r3_wb] = $f2, $imm9">;
  def _NTA_IMM : FmtM10<x6, 0b11, mnem # ".nta [$r3_wb] = $f2, $imm9">;
}

defm STFE      : IA64FPStoreHint<0x30, "stfe">;
defm STF8      : IA64FPStoreHint<0x31, "stf8">;
defm STFS      : IA64FPStoreHint<0x32, "stfs">;
defm STFD      : IA64FPStoreHint<0x33, "stfd">;
defm STF_SPILL : IA64FPStoreHint<0x3B, "stf.spill">;

// Line Prefetch (Formats M13, M14, M15).
multiclass IA64LFetchHint<bits<6> x6, string mnem> {
  def ""       : FmtM13<x6, 0b00, mnem # " [$r3]">;
  def _NT1     : FmtM13<x6, 0b01, mnem # ".nt1 [$r3]">;
  def _NT2     : FmtM13<x6, 0b10, mnem # ".nt2 [$r3]">;
  def _NTA     : FmtM13<x6, 0b11, mnem # ".nta [$r3]">;

  def _REG     : FmtM14<x6, 0b00, mnem # " [$r3_wb], $r2">;
  def _NT1_REG : FmtM14<x6, 0b01, mnem # ".nt1 [$r3_wb], $r2">;
  def _NT2_REG : FmtM14<x6, 0b10, mnem # ".nt2 [$r3_wb], $r2">;
  def _NTA_REG : FmtM14<x6, 0b11, mnem # ".nta [$r3_wb], $r2">;

  def _IMM     : FmtM15<x6, 0b00, mnem # " [$r3_wb], $imm9">;
  def _NT1_IMM : FmtM15<x6, 0b01, mnem # ".nt1 [$r3_wb], $imm9">;
  def _NT2_IMM : FmtM15<x6, 0b10, mnem # ".nt2 [$r3_wb], $imm9">;
  def _NTA_IMM : FmtM15<x6, 0b11, mnem # ".nta [$r3_wb], $imm9">;
}

defm LFETCH            : IA64LFetchHint<0x2C, "lfetch">;
defm LFETCH_EXCL       : IA64LFetchHint<0x2D, "lfetch.excl">;
defm LFETCH_FAULT      : IA64LFetchHint<0x2E, "lfetch.fault">;
defm LFETCH_FAULT_EXCL : IA64LFetchHint<0x2F, "lfetch.fault.excl">;

// Semaphores & Atomic Operations (Formats M16, M17).
multiclass IA64CmpXchgHint<bits<6> x6, string mnem> {
  let Uses = [AR32] in {
    def ""   : FmtM16<x6, 0b00, mnem # " $r1 = [$r3], $r2, ar.ccv">;
    def _NT1 : FmtM16<x6, 0b01, mnem # ".nt1 $r1 = [$r3], $r2, ar.ccv">;
    def _NTA : FmtM16<x6, 0b11, mnem # ".nta $r1 = [$r3], $r2, ar.ccv">;
  }
}

defm CMPXCHG1_ACQ : IA64CmpXchgHint<0x00, "cmpxchg1.acq">;
defm CMPXCHG2_ACQ : IA64CmpXchgHint<0x01, "cmpxchg2.acq">;
defm CMPXCHG4_ACQ : IA64CmpXchgHint<0x02, "cmpxchg4.acq">;
defm CMPXCHG8_ACQ : IA64CmpXchgHint<0x03, "cmpxchg8.acq">;
defm CMPXCHG1_REL : IA64CmpXchgHint<0x04, "cmpxchg1.rel">;
defm CMPXCHG2_REL : IA64CmpXchgHint<0x05, "cmpxchg2.rel">;
defm CMPXCHG4_REL : IA64CmpXchgHint<0x06, "cmpxchg4.rel">;
defm CMPXCHG8_REL : IA64CmpXchgHint<0x07, "cmpxchg8.rel">;

multiclass IA64XchgHint<bits<6> x6, string mnem> {
  def ""   : FmtM16<x6, 0b00, mnem # " $r1 = [$r3], $r2">;
  def _NT1 : FmtM16<x6, 0b01, mnem # ".nt1 $r1 = [$r3], $r2">;
  def _NTA : FmtM16<x6, 0b11, mnem # ".nta $r1 = [$r3], $r2">;
}

defm XCHG1 : IA64XchgHint<0x08, "xchg1">;
defm XCHG2 : IA64XchgHint<0x09, "xchg2">;
defm XCHG4 : IA64XchgHint<0x0A, "xchg4">;
defm XCHG8 : IA64XchgHint<0x0B, "xchg8">;

multiclass IA64FetchAddHint<bits<6> x6, string mnem> {
  def ""   : FmtM17<x6, 0b00, mnem # " $r1 = [$r3], $inc3">;
  def _NT1 : FmtM17<x6, 0b01, mnem # ".nt1 $r1 = [$r3], $inc3">;
  def _NTA : FmtM17<x6, 0b11, mnem # ".nta $r1 = [$r3], $inc3">;
}

defm FETCHADD4_ACQ : IA64FetchAddHint<0x12, "fetchadd4.acq">;
defm FETCHADD8_ACQ : IA64FetchAddHint<0x13, "fetchadd8.acq">;
defm FETCHADD4_REL : IA64FetchAddHint<0x16, "fetchadd4.rel">;
defm FETCHADD8_REL : IA64FetchAddHint<0x17, "fetchadd8.rel">;

// 16-Byte Atomic Memory Operations (Montecito+ / Rev. 2.1).
let Predicates = [HasCmp8Xchg16] in {
  let Uses = [AR25, AR32] in {
    def CMP8XCHG16_ACQ : FmtM16<0x20, 0b00,
                                "cmp8xchg16.acq $r1 = [$r3], $r2, ar.csd, ar.ccv">;
    def CMP8XCHG16_REL : FmtM16<0x24, 0b00,
                                "cmp8xchg16.rel $r1 = [$r3], $r2, ar.csd, ar.ccv">;
  }
  let Defs = [AR25], mayLoad = 1 in {
    def LD16 : IA64PredInst<(outs GR:$r1), (ins GR:$r3),
                            "ld16 $r1, ar.csd = [$r3]", UnitM, "M"> {
      bits<7> r1;
      bits<7> r3;
      let Inst{40-37} = 0b0100;
      let Inst{36}    = 0b0;
      let Inst{35-30} = 0x28;
      let Inst{29-28} = 0b00;
      let Inst{27}    = 0b1;
      let Inst{26-20} = r3;
      let Inst{19-13} = 0b0000000;
      let Inst{12-6}  = r1;
    }
    def LD16_ACQ : IA64PredInst<(outs GR:$r1), (ins GR:$r3),
                                "ld16.acq $r1, ar.csd = [$r3]", UnitM, "M"> {
      bits<7> r1;
      bits<7> r3;
      let Inst{40-37} = 0b0100;
      let Inst{36}    = 0b0;
      let Inst{35-30} = 0x2C;
      let Inst{29-28} = 0b00;
      let Inst{27}    = 0b1;
      let Inst{26-20} = r3;
      let Inst{19-13} = 0b0000000;
      let Inst{12-6}  = r1;
    }
  }
  let Uses = [AR25], mayStore = 1 in {
    def ST16 : IA64PredInst<(outs), (ins GR:$r3, GR:$r2),
                            "st16 [$r3] = $r2, ar.csd", UnitM, "M"> {
      bits<7> r2;
      bits<7> r3;
      let Inst{40-37} = 0b0100;
      let Inst{36}    = 0b0;
      let Inst{35-30} = 0x30;
      let Inst{29-28} = 0b00;
      let Inst{27}    = 0b1;
      let Inst{26-20} = r3;
      let Inst{19-13} = r2;
      let Inst{12-6}  = 0b0000000;
    }
    def ST16_REL : IA64PredInst<(outs), (ins GR:$r3, GR:$r2),
                                "st16.rel [$r3] = $r2, ar.csd", UnitM, "M"> {
      bits<7> r2;
      bits<7> r3;
      let Inst{40-37} = 0b0100;
      let Inst{36}    = 0b0;
      let Inst{35-30} = 0x34;
      let Inst{29-28} = 0b00;
      let Inst{27}    = 0b1;
      let Inst{26-20} = r3;
      let Inst{19-13} = r2;
      let Inst{12-6}  = 0b0000000;
    }
  }
}

// GR <-> FR Transfers (Formats M18, M19).
def SETF_SIG : FmtM18<0x1C, "setf.sig $f1 = $r2">;
def SETF_EXP : FmtM18<0x1D, "setf.exp $f1 = $r2">;
def SETF_S   : FmtM18<0x1E, "setf.s $f1 = $r2">;
def SETF_D   : FmtM18<0x1F, "setf.d $f1 = $r2">;

def GETF_SIG : FmtM19<0x1C, "getf.sig $r1 = $f2">;
def GETF_EXP : FmtM19<0x1D, "getf.exp $r1 = $f2">;
def GETF_S   : FmtM19<0x1E, "getf.s $r1 = $f2">;
def GETF_D   : FmtM19<0x1F, "getf.d $r1 = $f2">;

// Speculation & Advanced Load Checks (Formats M20..M23).
def CHK_S_M      : FmtM20<0b001, GR, "chk.s.m $r2, $target25">;
def CHK_S_FP     : FmtM20<0b011, FR, "chk.s $r2, $target25">;
def CHK_A_NC_R   : FmtM22<0b100, GR, "chk.a.nc $r1, $target25">;
def CHK_A_CLR_R  : FmtM22<0b101, GR, "chk.a.clr $r1, $target25">;
def CHK_A_NC_F   : FmtM22<0b110, FR, "chk.a.nc $r1, $target25">;
def CHK_A_CLR_F  : FmtM22<0b111, FR, "chk.a.clr $r1, $target25">;

// Serialization, Memory Ordering, ALAT & RSE Management (Formats M24..M28).
def INVALA     : FmtM24<0b01, 0x0, "invala">;
def FWB        : FmtM24<0b10, 0x0, "fwb">;
def MF         : FmtM24<0b10, 0x2, "mf">;
def MF_A       : FmtM24<0b10, 0x3, "mf.a">;
def SRLZ_D     : FmtM24<0b11, 0x0, "srlz.d">;
def SRLZ_I     : FmtM24<0b11, 0x1, "srlz.i">;
def SYNC_I     : FmtM24<0b11, 0x3, "sync.i">;

def LOADRS     : FmtM25<0xA, "loadrs">;
def FLUSHRS    : FmtM25<0xC, "flushrs">;

def INVALA_E_R : FmtM26<0x2, GR, "invala.e $r1">;
def INVALA_E_F : FmtM26<0x3, FR, "invala.e $r1">;

def FC         : FmtM28<0x30, "fc $r3">;
def PTC_E      : FmtM28<0x34, "ptc.e $r3">;

// M-Unit Application, Control & PSR Register Moves (Formats M29..M36).
def MOV_TO_AR_M     : FmtM29<0x2A, AR_M, "mov.m $ar3 = $r2">;
def MOV_IMM_TO_AR_M : FmtM30<"mov.m $ar3 = $imm8">;
def MOV_FROM_AR_M   : FmtM31<0x22, AR_M, "mov.m $r1 = $ar3">;

def MOV_TO_CR       : FmtM29<0x2C, CR, "mov $ar3 = $r2">;
def MOV_FROM_CR     : FmtM31<0x24, CR, "mov $r1 = $ar3">;

let Uses = [AR64] in
def ALLOC           : FmtM34<"alloc $r1 = ar.pfs, $sof, $sol, $sor">;

def MOV_TO_PSR_L    : FmtM35<0x2D, "mov psr.l = $r2">;
def MOV_TO_PSR_UM   : FmtM35<0x29, "mov psr.um = $r2">;
def MOV_FROM_PSR    : FmtM36<0x25, "mov $r1 = psr">;
def MOV_FROM_PSR_UM : FmtM36<0x21, "mov $r1 = psr.um">;

// System & User Mask Manipulation (Format M44).
def SUM : FmtM44<0x4, "sum $imm24">;
def RUM : FmtM44<0x5, "rum $imm24">;
def SSM : FmtM44<0x6, "ssm $imm24">;
def RSM : FmtM44<0x7, "rsm $imm24">;

// Probe & TLB Management (Formats M38..M41, M45).
def PROBE_R        : FmtM38<0x38, "probe.r $r1 = $r3, $r2">;
def PROBE_W        : FmtM38<0x39, "probe.w $r1 = $r3, $r2">;
def PROBE_R_IMM    : FmtM39<0x18, "probe.r $r1 = $r3, $imm2">;
def PROBE_W_IMM    : FmtM39<0x19, "probe.w $r1 = $r3, $imm2">;
def PROBE_RW_FAULT : FmtM40<0x31, "probe.rw.fault $r3, $imm2">;
def PROBE_R_FAULT  : FmtM40<0x32, "probe.r.fault $r3, $imm2">;
def PROBE_W_FAULT  : FmtM40<0x33, "probe.w.fault $r3, $imm2">;

def ITC_D  : FmtM41<0x2E, "itc.d $r2">;
def ITC_I  : FmtM41<0x2F, "itc.i $r2">;
def PTC_L  : FmtM45<0x09, "ptc.l $r3, $r2">;
let PlaceLast = 1 in {
  def PTC_G  : FmtM45<0x0A, "ptc.g $r3, $r2">;
  def PTC_GA : FmtM45<0x0B, "ptc.ga $r3, $r2">;
}
def PTR_D  : FmtM45<0x0C, "ptr.d $r3, $r2">;
def PTR_I  : FmtM45<0x0D, "ptr.i $r3, $r2">;

// M-Unit Break, NOP, Hint (Formats M37, M48).
let isTrap = 1, hasSideEffects = 1 in
def BREAK_M : FmtM37<0x0, 0, "break.m $imm21">;
def NOP_M   : FmtM37<0x1, 0, "nop.m $imm21">;
def HINT_M  : FmtM37<0x1, 1, "hint.m $imm21">;

//===----------------------------------------------------------------------===//
// I-Unit Instructions (DecoderNamespace = "I")
//===----------------------------------------------------------------------===//

// Variable Register Shifts & Parallel Multimedia Shifts/Permutes (op=7).
// FmtI_Op7_RR<za, x2a, zb, x2c[31:30], x2b[29:28]>
def SHR_U     : FmtI_Op7_RR<1, 0b00, 1, 0b00, 0b00, "shr.u $r1 = $r3, $r2">;
def SHR       : FmtI_Op7_RR<1, 0b00, 1, 0b00, 0b10, "shr $r1 = $r3, $r2">;
def SHL       : FmtI_Op7_RR<1, 0b00, 1, 0b01, 0b00, "shl $r1 = $r2, $r3">;

def PSHR2_U   : FmtI_Op7_RR<0, 0b00, 1, 0b00, 0b00, "pshr2.u $r1 = $r3, $r2">;
def PSHR2     : FmtI_Op7_RR<0, 0b00, 1, 0b00, 0b10, "pshr2 $r1 = $r3, $r2">;
def PSHL2     : FmtI_Op7_RR<0, 0b00, 1, 0b01, 0b00, "pshl2 $r1 = $r2, $r3">;
def PSHR4_U   : FmtI_Op7_RR<1, 0b00, 0, 0b00, 0b00, "pshr4.u $r1 = $r3, $r2">;
def PSHR4     : FmtI_Op7_RR<1, 0b00, 0, 0b00, 0b10, "pshr4 $r1 = $r3, $r2">;
def PSHL4     : FmtI_Op7_RR<1, 0b00, 0, 0b01, 0b00, "pshl4 $r1 = $r2, $r3">;

def PMIN1_U   : FmtI_Op7_RR<0, 0b10, 0, 0b00, 0b01, "pmin1.u $r1 = $r2, $r3">;
def PMAX1_U   : FmtI_Op7_RR<0, 0b10, 0, 0b01, 0b01, "pmax1.u $r1 = $r2, $r3">;
def PSAD1     : FmtI_Op7_RR<0, 0b10, 0, 0b10, 0b11, "psad1 $r1 = $r2, $r3">;
def PMIN2     : FmtI_Op7_RR<0, 0b10, 1, 0b00, 0b11, "pmin2 $r1 = $r2, $r3">;
def PMAX2     : FmtI_Op7_RR<0, 0b10, 1, 0b01, 0b11, "pmax2 $r1 = $r2, $r3">;

def POPCNT    : FmtI9<"popcnt $r1 = $r3">;

def PACK2_USS : FmtI_Op7_RR<0, 0b10, 1, 0b00, 0b00, "pack2.uss $r1 = $r2, $r3">;
def PACK2_SSS : FmtI_Op7_RR<0, 0b10, 1, 0b00, 0b10, "pack2.sss $r1 = $r2, $r3">;
def PACK4_SSS : FmtI_Op7_RR<1, 0b10, 0, 0b00, 0b10, "pack4.sss $r1 = $r2, $r3">;

def UNPACK1_H : FmtI_Op7_RR<0, 0b10, 0, 0b01, 0b00, "unpack1.h $r1 = $r2, $r3">;
def UNPACK1_L : FmtI_Op7_RR<0, 0b10, 0, 0b01, 0b10, "unpack1.l $r1 = $r2, $r3">;
def UNPACK2_H : FmtI_Op7_RR<0, 0b10, 1, 0b01, 0b00, "unpack2.h $r1 = $r2, $r3">;
def UNPACK2_L : FmtI_Op7_RR<0, 0b10, 1, 0b01, 0b10, "unpack2.l $r1 = $r2, $r3">;
def UNPACK4_H : FmtI_Op7_RR<1, 0b10, 0, 0b01, 0b00, "unpack4.h $r1 = $r2, $r3">;
def UNPACK4_L : FmtI_Op7_RR<1, 0b10, 0, 0b01, 0b10, "unpack4.l $r1 = $r2, $r3">;

def MIX1_R    : FmtI_Op7_RR<0, 0b10, 0, 0b10, 0b00, "mix1.r $r1 = $r2, $r3">;
def MIX1_L    : FmtI_Op7_RR<0, 0b10, 0, 0b10, 0b10, "mix1.l $r1 = $r2, $r3">;
def MIX2_R    : FmtI_Op7_RR<0, 0b10, 1, 0b10, 0b00, "mix2.r $r1 = $r2, $r3">;
def MIX2_L    : FmtI_Op7_RR<0, 0b10, 1, 0b10, 0b10, "mix2.l $r1 = $r2, $r3">;
def MIX4_R    : FmtI_Op7_RR<1, 0b10, 0, 0b10, 0b00, "mix4.r $r1 = $r2, $r3">;
def MIX4_L    : FmtI_Op7_RR<1, 0b10, 0, 0b10, 0b10, "mix4.l $r1 = $r2, $r3">;

def PMPY2_R    : FmtI_Op7_RR<0, 0b10, 1, 0b11, 0b01, "pmpy2.r $r1 = $r2, $r3">;
def PMPY2_L    : FmtI_Op7_RR<0, 0b10, 1, 0b11, 0b11, "pmpy2.l $r1 = $r2, $r3">;
def PMPYSHR2_U : FmtI1<0b01, "pmpyshr2.u $r1 = $r2, $r3, $ct2">;
def PMPYSHR2   : FmtI1<0b11, "pmpyshr2 $r1 = $r2, $r3, $ct2">;

def MUX1      : FmtI3<"mux1 $r1 = $r2, $mbt4">;
def MUX2      : FmtI4<"mux2 $r1 = $r2, $mht8">;

// Shift Right Pair, Extract, Deposit (Formats I10..I15).
def SHRP      : FmtI10<"shrp $r1 = $r2, $r3, $count6">;
def EXTR_U    : FmtI11<0, "extr.u $r1 = $r3, $pos6, $len6">;
def EXTR      : FmtI11<1, "extr $r1 = $r3, $pos6, $len6">;
def DEP_Z     : FmtI12<"dep.z $r1 = $r2, $pos6, $len6">;
def DEP_Z_IMM : FmtI13<"dep.z $r1 = $imm8, $pos6, $len6">;
def DEP_IMM1  : FmtI14<"dep $r1 = $imm1, $r3, $pos6, $len6">;
def DEP       : FmtI15<"dep $r1 = $r2, $r3, $pos6, $len4">;

// Test Bit & Test NaT & Test Feature (Formats I16, I17, I30).
// SDM Vol. 3 Table 4-23: .and has tb=1, ta=0; .or has tb=0, ta=1.
def TBIT_Z          : FmtI16<0, 0, 0, "tbit.z $p1, $p2 = $r3, $pos6">;
let IsUncondPredWriter = 1 in
def TBIT_Z_UNC      : FmtI16<0, 0, 1, "tbit.z.unc $p1, $p2 = $r3, $pos6">;
def TBIT_Z_AND      : FmtI16<1, 0, 0, "tbit.z.and $p1, $p2 = $r3, $pos6">;
def TBIT_NZ_AND     : FmtI16<1, 0, 1, "tbit.nz.and $p1, $p2 = $r3, $pos6">;
def TBIT_Z_OR       : FmtI16<0, 1, 0, "tbit.z.or $p1, $p2 = $r3, $pos6">;
def TBIT_NZ_OR      : FmtI16<0, 1, 1, "tbit.nz.or $p1, $p2 = $r3, $pos6">;
def TBIT_Z_OR_ANDCM : FmtI16<1, 1, 0, "tbit.z.or.andcm $p1, $p2 = $r3, $pos6">;
def TBIT_NZ_OR_ANDCM: FmtI16<1, 1, 1, "tbit.nz.or.andcm $p1, $p2 = $r3, $pos6">;

def TNAT_Z          : FmtI17<0, 0, 0, "tnat.z $p1, $p2 = $r3">;
let IsUncondPredWriter = 1 in
def TNAT_Z_UNC      : FmtI17<0, 0, 1, "tnat.z.unc $p1, $p2 = $r3">;
def TNAT_Z_AND      : FmtI17<1, 0, 0, "tnat.z.and $p1, $p2 = $r3">;
def TNAT_NZ_AND     : FmtI17<1, 0, 1, "tnat.nz.and $p1, $p2 = $r3">;
def TNAT_Z_OR       : FmtI17<0, 1, 0, "tnat.z.or $p1, $p2 = $r3">;
def TNAT_NZ_OR      : FmtI17<0, 1, 1, "tnat.nz.or $p1, $p2 = $r3">;
def TNAT_Z_OR_ANDCM : FmtI17<1, 1, 0, "tnat.z.or.andcm $p1, $p2 = $r3">;
def TNAT_NZ_OR_ANDCM: FmtI17<1, 1, 1, "tnat.nz.or.andcm $p1, $p2 = $r3">;

let Predicates = [HasPoulson] in {
  def TF_Z          : FmtI30<0, 0, 0, "tf.z $p1, $p2 = $imm5">;
  let IsUncondPredWriter = 1 in
  def TF_Z_UNC      : FmtI30<0, 0, 1, "tf.z.unc $p1, $p2 = $imm5">;
  def TF_Z_AND      : FmtI30<1, 0, 0, "tf.z.and $p1, $p2 = $imm5">;
  def TF_NZ_AND     : FmtI30<1, 0, 1, "tf.nz.and $p1, $p2 = $imm5">;
  def TF_Z_OR       : FmtI30<0, 1, 0, "tf.z.or $p1, $p2 = $imm5">;
  def TF_NZ_OR      : FmtI30<0, 1, 1, "tf.nz.or $p1, $p2 = $imm5">;
  def TF_Z_OR_ANDCM : FmtI30<1, 1, 0, "tf.z.or.andcm $p1, $p2 = $imm5">;
  def TF_NZ_OR_ANDCM: FmtI30<1, 1, 1, "tf.nz.or.andcm $p1, $p2 = $imm5">;
}

// I-Unit Speculation Check, Register Moves, Sign/Zero Extend & CZX (op=0).
def CHK_S_I : FmtI20<"chk.s.i $r2, $target25">;

// Format I21: Move to BR (all legal wh/ih/x combinations).
def MOV_TO_BR          : FmtI21<0, 0, 0b01, "mov $b1 = $r2, $tag13">;
def MOV_TO_BR_SPTK     : FmtI21<0, 0, 0b00, "mov.sptk $b1 = $r2, $tag13">;
def MOV_TO_BR_DPTK     : FmtI21<0, 0, 0b10, "mov.dptk $b1 = $r2, $tag13">;
def MOV_TO_BR_IMP      : FmtI21<1, 0, 0b01, "mov.imp $b1 = $r2, $tag13">;
def MOV_TO_BR_SPTK_IMP : FmtI21<1, 0, 0b00, "mov.sptk.imp $b1 = $r2, $tag13">;
def MOV_TO_BR_DPTK_IMP : FmtI21<1, 0, 0b10, "mov.dptk.imp $b1 = $r2, $tag13">;

def MOV_RET_TO_BR          : FmtI21<0, 1, 0b01, "mov.ret $b1 = $r2, $tag13">;
def MOV_RET_TO_BR_SPTK     : FmtI21<0, 1, 0b00, "mov.ret.sptk $b1 = $r2, $tag13">;
def MOV_RET_TO_BR_DPTK     : FmtI21<0, 1, 0b10, "mov.ret.dptk $b1 = $r2, $tag13">;
def MOV_RET_TO_BR_IMP      : FmtI21<1, 1, 0b01, "mov.ret.imp $b1 = $r2, $tag13">;
def MOV_RET_TO_BR_SPTK_IMP : FmtI21<1, 1, 0b00, "mov.ret.sptk.imp $b1 = $r2, $tag13">;
def MOV_RET_TO_BR_DPTK_IMP : FmtI21<1, 1, 0b10, "mov.ret.dptk.imp $b1 = $r2, $tag13">;

def MOV_FROM_BR     : FmtI22<"mov $r1 = $b2">;
def MOV_TO_PR       : FmtI23<"mov pr = $r2, $mask17">;
def MOV_TO_PR_ROT   : FmtI24<"mov pr.rot = $imm44">;
def MOV_FROM_IP     : FmtI25<0x30, "mov $r1 = ip">;
def MOV_FROM_PR     : FmtI25<0x33, "mov $r1 = pr">;

def MOV_TO_AR_I     : FmtI26<"mov.i $ar3 = $r2">;
def MOV_IMM_TO_AR_I : FmtI27<"mov.i $ar3 = $imm8">;
def MOV_FROM_AR_I   : FmtI28<"mov.i $r1 = $ar3">;

def ZXT1   : FmtI29<0x10, "zxt1 $r1 = $r3">;
def ZXT2   : FmtI29<0x11, "zxt2 $r1 = $r3">;
def ZXT4   : FmtI29<0x12, "zxt4 $r1 = $r3">;
def SXT1   : FmtI29<0x14, "sxt1 $r1 = $r3">;
def SXT2   : FmtI29<0x15, "sxt2 $r1 = $r3">;
def SXT4   : FmtI29<0x16, "sxt4 $r1 = $r3">;
def CZX1_L : FmtI29<0x18, "czx1.l $r1 = $r3">;
def CZX2_L : FmtI29<0x19, "czx2.l $r1 = $r3">;
def CZX1_R : FmtI29<0x1C, "czx1.r $r1 = $r3">;
def CZX2_R : FmtI29<0x1D, "czx2.r $r1 = $r3">;

// I-Unit Break, NOP, Hint (Formats I18, I19).
let isTrap = 1, hasSideEffects = 1 in
def BREAK_I : FmtI18<0x00, 0, "break.i $imm21">;
def NOP_I   : FmtI18<0x01, 0, "nop.i $imm21">;
def HINT_I  : FmtI18<0x01, 1, "hint.i $imm21">;

//===----------------------------------------------------------------------===//
// F-Unit Instructions (DecoderNamespace = "F")
//===----------------------------------------------------------------------===//

// Format F1: Floating-Point Multiply-Add (fma, fms, fnma, parallel fp*).
multiclass IA64FmaSF<bits<4> op, bit x, string mnem> {
  def _S0 : FmtF1<op, x, 0b00, mnem # ".s0 $f1 = $f3, $f4, $f2">;
  def _S1 : FmtF1<op, x, 0b01, mnem # ".s1 $f1 = $f3, $f4, $f2">;
  def _S2 : FmtF1<op, x, 0b10, mnem # ".s2 $f1 = $f3, $f4, $f2">;
  def _S3 : FmtF1<op, x, 0b11, mnem # ".s3 $f1 = $f3, $f4, $f2">;
}

defm FMA    : IA64FmaSF<0x8, 0, "fma">;
defm FMA_S  : IA64FmaSF<0x8, 1, "fma.s">;
defm FMA_D  : IA64FmaSF<0x9, 0, "fma.d">;
defm FPMA   : IA64FmaSF<0x9, 1, "fpma">;
defm FMS    : IA64FmaSF<0xA, 0, "fms">;
defm FMS_S  : IA64FmaSF<0xA, 1, "fms.s">;
defm FMS_D  : IA64FmaSF<0xB, 0, "fms.d">;
defm FPMS   : IA64FmaSF<0xB, 1, "fpms">;
defm FNMA   : IA64FmaSF<0xC, 0, "fnma">;
defm FNMA_S : IA64FmaSF<0xC, 1, "fnma.s">;
defm FNMA_D : IA64FmaSF<0xD, 0, "fnma.d">;
defm FPNMA  : IA64FmaSF<0xD, 1, "fpnma">;

// Format F2/F3: Fixed-Point Multiply-Add (xma) & FP Select (fselect).
def FSELECT : FmtF2<0, 0b00, "fselect $f1 = $f3, $f4, $f2">;
def XMA_L   : FmtF2<1, 0b00, "xma.l $f1 = $f3, $f4, $f2">;
def XMA_HU  : FmtF2<1, 0b10, "xma.hu $f1 = $f3, $f4, $f2">;
def XMA_H   : FmtF2<1, 0b11, "xma.h $f1 = $f3, $f4, $f2">;

// Format F4: Floating-Point Compare (fcmp).
multiclass IA64FCmpSF<bit rb, bit ra, bit ta, string mnem> {
  def _S0 : FmtF4<rb, 0b00, ra, ta, mnem # ".s0 $p1, $p2 = $f2, $f3">;
  def _S1 : FmtF4<rb, 0b01, ra, ta, mnem # ".s1 $p1, $p2 = $f2, $f3">;
  def _S2 : FmtF4<rb, 0b10, ra, ta, mnem # ".s2 $p1, $p2 = $f2, $f3">;
  def _S3 : FmtF4<rb, 0b11, ra, ta, mnem # ".s3 $p1, $p2 = $f2, $f3">;
}

defm FCMP_EQ        : IA64FCmpSF<0, 0, 0, "fcmp.eq">;
defm FCMP_EQ_UNC    : IA64FCmpSF<0, 0, 1, "fcmp.eq.unc">;
defm FCMP_LT        : IA64FCmpSF<1, 0, 0, "fcmp.lt">;
defm FCMP_LT_UNC    : IA64FCmpSF<1, 0, 1, "fcmp.lt.unc">;
defm FCMP_LE        : IA64FCmpSF<0, 1, 0, "fcmp.le">;
defm FCMP_LE_UNC    : IA64FCmpSF<0, 1, 1, "fcmp.le.unc">;
defm FCMP_UNORD     : IA64FCmpSF<1, 1, 0, "fcmp.unord">;
defm FCMP_UNORD_UNC : IA64FCmpSF<1, 1, 1, "fcmp.unord.unc">;

// Format F5: Floating-Point Class (fclass).
def FCLASS_M     : FmtF5<0, "fclass.m $p1, $p2 = $f2, $fclass9">;
def FCLASS_M_UNC : FmtF5<1, "fclass.m.unc $p1, $p2 = $f2, $fclass9">;

// Format F6/F7: Reciprocal & Reciprocal Square Root Approximations.
multiclass IA64FrcpaSF {
  def _S0 : FmtF6<0b00, "frcpa.s0 $f1, $p2 = $f2, $f3">;
  def _S1 : FmtF6<0b01, "frcpa.s1 $f1, $p2 = $f2, $f3">;
  def _S2 : FmtF6<0b10, "frcpa.s2 $f1, $p2 = $f2, $f3">;
  def _S3 : FmtF6<0b11, "frcpa.s3 $f1, $p2 = $f2, $f3">;
}
defm FRCPA : IA64FrcpaSF;

multiclass IA64FrsqrtaSF {
  def _S0 : FmtF7<0b00, "frsqrta.s0 $f1, $p2 = $f3">;
  def _S1 : FmtF7<0b01, "frsqrta.s1 $f1, $p2 = $f3">;
  def _S2 : FmtF7<0b10, "frsqrta.s2 $f1, $p2 = $f3">;
  def _S3 : FmtF7<0b11, "frsqrta.s3 $f1, $p2 = $f3">;
}
defm FRSQRTA : IA64FrsqrtaSF;

// Format F8: FP Min/Max.
multiclass IA64FMinMaxSF<bits<6> x6, string mnem> {
  def _S0 : FmtF8<0b00, x6, mnem # ".s0 $f1 = $f2, $f3">;
  def _S1 : FmtF8<0b01, x6, mnem # ".s1 $f1 = $f2, $f3">;
  def _S2 : FmtF8<0b10, x6, mnem # ".s2 $f1 = $f2, $f3">;
  def _S3 : FmtF8<0b11, x6, mnem # ".s3 $f1 = $f2, $f3">;
}

defm FMIN  : IA64FMinMaxSF<0x14, "fmin">;
defm FMAX  : IA64FMinMaxSF<0x15, "fmax">;
defm FAMIN : IA64FMinMaxSF<0x16, "famin">;
defm FAMAX : IA64FMinMaxSF<0x17, "famax">;

// Format F9: FP Merge, Pack, Logical, Swap, Mix, Sign-Extend.
def FMERGE_S  : FmtF9<0x10, "fmerge.s $f1 = $f2, $f3">;
def FMERGE_NS : FmtF9<0x11, "fmerge.ns $f1 = $f2, $f3">;
def FMERGE_SE : FmtF9<0x12, "fmerge.se $f1 = $f2, $f3">;
def FPACK     : FmtF9<0x28, "fpack $f1 = $f2, $f3">;
def FAND      : FmtF9<0x2C, "fand $f1 = $f2, $f3">;
def FANDCM    : FmtF9<0x2D, "fandcm $f1 = $f2, $f3">;
def FOR       : FmtF9<0x2E, "for $f1 = $f2, $f3">;
def FXOR      : FmtF9<0x2F, "fxor $f1 = $f2, $f3">;
def FSWAP     : FmtF9<0x34, "fswap $f1 = $f2, $f3">;
def FSWAP_NL  : FmtF9<0x35, "fswap.nl $f1 = $f2, $f3">;
def FSWAP_NR  : FmtF9<0x36, "fswap.nr $f1 = $f2, $f3">;
def FMIX_LR   : FmtF9<0x39, "fmix.lr $f1 = $f2, $f3">;
def FMIX_R    : FmtF9<0x3A, "fmix.r $f1 = $f2, $f3">;
def FMIX_L    : FmtF9<0x3B, "fmix.l $f1 = $f2, $f3">;
def FSXT_R    : FmtF9<0x3C, "fsxt.r $f1 = $f2, $f3">;
def FSXT_L    : FmtF9<0x3D, "fsxt.l $f1 = $f2, $f3">;

// Format F10/F11: FP <-> Fixed-Point Conversions.
multiclass IA64FCvtSF<bits<6> x6, string mnem> {
  def _S0 : FmtF10<0b00, x6, mnem # ".s0 $f1 = $f2">;
  def _S1 : FmtF10<0b01, x6, mnem # ".s1 $f1 = $f2">;
  def _S2 : FmtF10<0b10, x6, mnem # ".s2 $f1 = $f2">;
  def _S3 : FmtF10<0b11, x6, mnem # ".s3 $f1 = $f2">;
}

defm FCVT_FX        : IA64FCvtSF<0x18, "fcvt.fx">;
defm FCVT_FXU       : IA64FCvtSF<0x19, "fcvt.fxu">;
defm FCVT_FX_TRUNC  : IA64FCvtSF<0x1A, "fcvt.fx.trunc">;
defm FCVT_FXU_TRUNC : IA64FCvtSF<0x1B, "fcvt.fxu.trunc">;
def  FCVT_XF        : FmtF10<0b00, 0x1C, "fcvt.xf $f1 = $f2">;

// Format F12/F13/F14: FP Status Controls, Flag Clear & Flag Check.
def FSETC_S0 : FmtF12<0b00, "fsetc.s0 $amask7, $omask7">;
def FSETC_S1 : FmtF12<0b01, "fsetc.s1 $amask7, $omask7">;
def FSETC_S2 : FmtF12<0b10, "fsetc.s2 $amask7, $omask7">;
def FSETC_S3 : FmtF12<0b11, "fsetc.s3 $amask7, $omask7">;

def FCLRF_S0 : FmtF13<0b00, "fclrf.s0">;
def FCLRF_S1 : FmtF13<0b01, "fclrf.s1">;
def FCLRF_S2 : FmtF13<0b10, "fclrf.s2">;
def FCLRF_S3 : FmtF13<0b11, "fclrf.s3">;

def FCHKF_S0 : FmtF14<0b00, "fchkf.s0 $target25">;
def FCHKF_S1 : FmtF14<0b01, "fchkf.s1 $target25">;
def FCHKF_S2 : FmtF14<0b10, "fchkf.s2 $target25">;
def FCHKF_S3 : FmtF14<0b11, "fchkf.s3 $target25">;

// F-Unit Break, NOP, Hint (Formats F15, F16).
let isTrap = 1, hasSideEffects = 1 in
def BREAK_F : FmtF15<0x00, 0, "break.f $imm21">;
def NOP_F   : FmtF15<0x01, 0, "nop.f $imm21">;
def HINT_F  : FmtF15<0x01, 1, "hint.f $imm21">;

//===----------------------------------------------------------------------===//
// B-Unit Instructions (DecoderNamespace = "B")
//===----------------------------------------------------------------------===//

// Helper multiclasses generating all 16 (bwh x ph x dh) branch completers.
multiclass IA64BrB1All<bits<3> btype, string mnem, bit slot2 = 0> {
  let PlaceSlot2 = slot2 in {
    def _SPTK_FEW      : FmtB1<btype, 0b00, 0, 0, mnem # ".sptk.few $target25">;
    def _SPTK_FEW_CLR  : FmtB1<btype, 0b00, 0, 1, mnem # ".sptk.few.clr $target25">;
    def _SPTK_MANY     : FmtB1<btype, 0b00, 1, 0, mnem # ".sptk.many $target25">;
    def _SPTK_MANY_CLR : FmtB1<btype, 0b00, 1, 1, mnem # ".sptk.many.clr $target25">;
    def _SPNT_FEW      : FmtB1<btype, 0b01, 0, 0, mnem # ".spnt.few $target25">;
    def _SPNT_FEW_CLR  : FmtB1<btype, 0b01, 0, 1, mnem # ".spnt.few.clr $target25">;
    def _SPNT_MANY     : FmtB1<btype, 0b01, 1, 0, mnem # ".spnt.many $target25">;
    def _SPNT_MANY_CLR : FmtB1<btype, 0b01, 1, 1, mnem # ".spnt.many.clr $target25">;
    def _DPTK_FEW      : FmtB1<btype, 0b10, 0, 0, mnem # ".dptk.few $target25">;
    def _DPTK_FEW_CLR  : FmtB1<btype, 0b10, 0, 1, mnem # ".dptk.few.clr $target25">;
    def _DPTK_MANY     : FmtB1<btype, 0b10, 1, 0, mnem # ".dptk.many $target25">;
    def _DPTK_MANY_CLR : FmtB1<btype, 0b10, 1, 1, mnem # ".dptk.many.clr $target25">;
    def _DPNT_FEW      : FmtB1<btype, 0b11, 0, 0, mnem # ".dpnt.few $target25">;
    def _DPNT_FEW_CLR  : FmtB1<btype, 0b11, 0, 1, mnem # ".dpnt.few.clr $target25">;
    def _DPNT_MANY     : FmtB1<btype, 0b11, 1, 0, mnem # ".dpnt.many $target25">;
    def _DPNT_MANY_CLR : FmtB1<btype, 0b11, 1, 1, mnem # ".dpnt.many.clr $target25">;
  }
}

multiclass IA64BrB2All<bits<3> btype, string mnem> {
  def _SPTK_FEW      : FmtB2<btype, 0b00, 0, 0, mnem # ".sptk.few $target25">;
  def _SPTK_FEW_CLR  : FmtB2<btype, 0b00, 0, 1, mnem # ".sptk.few.clr $target25">;
  def _SPTK_MANY     : FmtB2<btype, 0b00, 1, 0, mnem # ".sptk.many $target25">;
  def _SPTK_MANY_CLR : FmtB2<btype, 0b00, 1, 1, mnem # ".sptk.many.clr $target25">;
  def _SPNT_FEW      : FmtB2<btype, 0b01, 0, 0, mnem # ".spnt.few $target25">;
  def _SPNT_FEW_CLR  : FmtB2<btype, 0b01, 0, 1, mnem # ".spnt.few.clr $target25">;
  def _SPNT_MANY     : FmtB2<btype, 0b01, 1, 0, mnem # ".spnt.many $target25">;
  def _SPNT_MANY_CLR : FmtB2<btype, 0b01, 1, 1, mnem # ".spnt.many.clr $target25">;
  def _DPTK_FEW      : FmtB2<btype, 0b10, 0, 0, mnem # ".dptk.few $target25">;
  def _DPTK_FEW_CLR  : FmtB2<btype, 0b10, 0, 1, mnem # ".dptk.few.clr $target25">;
  def _DPTK_MANY     : FmtB2<btype, 0b10, 1, 0, mnem # ".dptk.many $target25">;
  def _DPTK_MANY_CLR : FmtB2<btype, 0b10, 1, 1, mnem # ".dptk.many.clr $target25">;
  def _DPNT_FEW      : FmtB2<btype, 0b11, 0, 0, mnem # ".dpnt.few $target25">;
  def _DPNT_FEW_CLR  : FmtB2<btype, 0b11, 0, 1, mnem # ".dpnt.few.clr $target25">;
  def _DPNT_MANY     : FmtB2<btype, 0b11, 1, 0, mnem # ".dpnt.many $target25">;
  def _DPNT_MANY_CLR : FmtB2<btype, 0b11, 1, 1, mnem # ".dpnt.many.clr $target25">;
}

multiclass IA64BrB3All<string mnem> {
  def _SPTK_FEW      : FmtB3<0b00, 0, 0, mnem # ".sptk.few $b1 = $target25">;
  def _SPTK_FEW_CLR  : FmtB3<0b00, 0, 1, mnem # ".sptk.few.clr $b1 = $target25">;
  def _SPTK_MANY     : FmtB3<0b00, 1, 0, mnem # ".sptk.many $b1 = $target25">;
  def _SPTK_MANY_CLR : FmtB3<0b00, 1, 1, mnem # ".sptk.many.clr $b1 = $target25">;
  def _SPNT_FEW      : FmtB3<0b01, 0, 0, mnem # ".spnt.few $b1 = $target25">;
  def _SPNT_FEW_CLR  : FmtB3<0b01, 0, 1, mnem # ".spnt.few.clr $b1 = $target25">;
  def _SPNT_MANY     : FmtB3<0b01, 1, 0, mnem # ".spnt.many $b1 = $target25">;
  def _SPNT_MANY_CLR : FmtB3<0b01, 1, 1, mnem # ".spnt.many.clr $b1 = $target25">;
  def _DPTK_FEW      : FmtB3<0b10, 0, 0, mnem # ".dptk.few $b1 = $target25">;
  def _DPTK_FEW_CLR  : FmtB3<0b10, 0, 1, mnem # ".dptk.few.clr $b1 = $target25">;
  def _DPTK_MANY     : FmtB3<0b10, 1, 0, mnem # ".dptk.many $b1 = $target25">;
  def _DPTK_MANY_CLR : FmtB3<0b10, 1, 1, mnem # ".dptk.many.clr $b1 = $target25">;
  def _DPNT_FEW      : FmtB3<0b11, 0, 0, mnem # ".dpnt.few $b1 = $target25">;
  def _DPNT_FEW_CLR  : FmtB3<0b11, 0, 1, mnem # ".dpnt.few.clr $b1 = $target25">;
  def _DPNT_MANY     : FmtB3<0b11, 1, 0, mnem # ".dpnt.many $b1 = $target25">;
  def _DPNT_MANY_CLR : FmtB3<0b11, 1, 1, mnem # ".dpnt.many.clr $b1 = $target25">;
}

multiclass IA64BrB4All<bits<6> x6, bits<3> btype, string mnem, bit isRet = 0> {
  let isReturn = isRet in {
    def _SPTK_FEW      : FmtB4<x6, btype, 0b00, 0, 0, mnem # ".sptk.few $b2">;
    def _SPTK_FEW_CLR  : FmtB4<x6, btype, 0b00, 0, 1, mnem # ".sptk.few.clr $b2">;
    def _SPTK_MANY     : FmtB4<x6, btype, 0b00, 1, 0, mnem # ".sptk.many $b2">;
    def _SPTK_MANY_CLR : FmtB4<x6, btype, 0b00, 1, 1, mnem # ".sptk.many.clr $b2">;
    def _SPNT_FEW      : FmtB4<x6, btype, 0b01, 0, 0, mnem # ".spnt.few $b2">;
    def _SPNT_FEW_CLR  : FmtB4<x6, btype, 0b01, 0, 1, mnem # ".spnt.few.clr $b2">;
    def _SPNT_MANY     : FmtB4<x6, btype, 0b01, 1, 0, mnem # ".spnt.many $b2">;
    def _SPNT_MANY_CLR : FmtB4<x6, btype, 0b01, 1, 1, mnem # ".spnt.many.clr $b2">;
    def _DPTK_FEW      : FmtB4<x6, btype, 0b10, 0, 0, mnem # ".dptk.few $b2">;
    def _DPTK_FEW_CLR  : FmtB4<x6, btype, 0b10, 0, 1, mnem # ".dptk.few.clr $b2">;
    def _DPTK_MANY     : FmtB4<x6, btype, 0b10, 1, 0, mnem # ".dptk.many $b2">;
    def _DPTK_MANY_CLR : FmtB4<x6, btype, 0b10, 1, 1, mnem # ".dptk.many.clr $b2">;
    def _DPNT_FEW      : FmtB4<x6, btype, 0b11, 0, 0, mnem # ".dpnt.few $b2">;
    def _DPNT_FEW_CLR  : FmtB4<x6, btype, 0b11, 0, 1, mnem # ".dpnt.few.clr $b2">;
    def _DPNT_MANY     : FmtB4<x6, btype, 0b11, 1, 0, mnem # ".dpnt.many $b2">;
    def _DPNT_MANY_CLR : FmtB4<x6, btype, 0b11, 1, 1, mnem # ".dpnt.many.clr $b2">;
  }
}

multiclass IA64BrB4IAAll<string mnem> {
  def _SPTK_FEW      : FmtB4_IA<0b00, 0, 0, mnem # ".sptk.few $b2">;
  def _SPTK_FEW_CLR  : FmtB4_IA<0b00, 0, 1, mnem # ".sptk.few.clr $b2">;
  def _SPTK_MANY     : FmtB4_IA<0b00, 1, 0, mnem # ".sptk.many $b2">;
  def _SPTK_MANY_CLR : FmtB4_IA<0b00, 1, 1, mnem # ".sptk.many.clr $b2">;
  def _SPNT_FEW      : FmtB4_IA<0b01, 0, 0, mnem # ".spnt.few $b2">;
  def _SPNT_FEW_CLR  : FmtB4_IA<0b01, 0, 1, mnem # ".spnt.few.clr $b2">;
  def _SPNT_MANY     : FmtB4_IA<0b01, 1, 0, mnem # ".spnt.many $b2">;
  def _SPNT_MANY_CLR : FmtB4_IA<0b01, 1, 1, mnem # ".spnt.many.clr $b2">;
  def _DPTK_FEW      : FmtB4_IA<0b10, 0, 0, mnem # ".dptk.few $b2">;
  def _DPTK_FEW_CLR  : FmtB4_IA<0b10, 0, 1, mnem # ".dptk.few.clr $b2">;
  def _DPTK_MANY     : FmtB4_IA<0b10, 1, 0, mnem # ".dptk.many $b2">;
  def _DPTK_MANY_CLR : FmtB4_IA<0b10, 1, 1, mnem # ".dptk.many.clr $b2">;
  def _DPNT_FEW      : FmtB4_IA<0b11, 0, 0, mnem # ".dpnt.few $b2">;
  def _DPNT_FEW_CLR  : FmtB4_IA<0b11, 0, 1, mnem # ".dpnt.few.clr $b2">;
  def _DPNT_MANY     : FmtB4_IA<0b11, 1, 0, mnem # ".dpnt.many $b2">;
  def _DPNT_MANY_CLR : FmtB4_IA<0b11, 1, 1, mnem # ".dpnt.many.clr $b2">;
}

multiclass IA64BrB5All<string mnem> {
  def _SPTK_FEW      : FmtB5<0b00, 0, 0, mnem # ".sptk.few $b1 = $b2">;
  def _SPTK_FEW_CLR  : FmtB5<0b00, 0, 1, mnem # ".sptk.few.clr $b1 = $b2">;
  def _SPTK_MANY     : FmtB5<0b00, 1, 0, mnem # ".sptk.many $b1 = $b2">;
  def _SPTK_MANY_CLR : FmtB5<0b00, 1, 1, mnem # ".sptk.many.clr $b1 = $b2">;
  def _SPNT_FEW      : FmtB5<0b01, 0, 0, mnem # ".spnt.few $b1 = $b2">;
  def _SPNT_FEW_CLR  : FmtB5<0b01, 0, 1, mnem # ".spnt.few.clr $b1 = $b2">;
  def _SPNT_MANY     : FmtB5<0b01, 1, 0, mnem # ".spnt.many $b1 = $b2">;
  def _SPNT_MANY_CLR : FmtB5<0b01, 1, 1, mnem # ".spnt.many.clr $b1 = $b2">;
  def _DPTK_FEW      : FmtB5<0b10, 0, 0, mnem # ".dptk.few $b1 = $b2">;
  def _DPTK_FEW_CLR  : FmtB5<0b10, 0, 1, mnem # ".dptk.few.clr $b1 = $b2">;
  def _DPTK_MANY     : FmtB5<0b10, 1, 0, mnem # ".dptk.many $b1 = $b2">;
  def _DPTK_MANY_CLR : FmtB5<0b10, 1, 1, mnem # ".dptk.many.clr $b1 = $b2">;
  def _DPNT_FEW      : FmtB5<0b11, 0, 0, mnem # ".dpnt.few $b1 = $b2">;
  def _DPNT_FEW_CLR  : FmtB5<0b11, 0, 1, mnem # ".dpnt.few.clr $b1 = $b2">;
  def _DPNT_MANY     : FmtB5<0b11, 1, 0, mnem # ".dpnt.many $b1 = $b2">;
  def _DPNT_MANY_CLR : FmtB5<0b11, 1, 1, mnem # ".dpnt.many.clr $b1 = $b2">;
}

defm BR_COND     : IA64BrB1All<0b000, "br.cond",  0>;
defm BR_WEXIT    : IA64BrB1All<0b010, "br.wexit", 1>;
defm BR_WTOP     : IA64BrB1All<0b011, "br.wtop",  1>;

defm BR_CLOOP    : IA64BrB2All<0b101, "br.cloop">;
defm BR_CEXIT    : IA64BrB2All<0b110, "br.cexit">;
defm BR_CTOP     : IA64BrB2All<0b111, "br.ctop">;

defm BR_CALL     : IA64BrB3All<"br.call">;

defm BR_COND_IND : IA64BrB4All<0x20, 0b000, "br.cond", 0>;
defm BR_RET      : IA64BrB4All<0x21, 0b100, "br.ret",  1>;
defm BR_IA       : IA64BrB4IAAll<"br.ia">;

defm BR_CALL_IND : IA64BrB5All<"br.call">;

// Branch Predict (Formats B6, B7).
def BRP_SPTK          : FmtB6<0, 0b00, "brp.sptk $target25, $tag13">;
def BRP_LOOP          : FmtB6<0, 0b01, "brp.loop $target25, $tag13">;
def BRP_DPTK          : FmtB6<0, 0b10, "brp.dptk $target25, $tag13">;
def BRP_EXIT          : FmtB6<0, 0b11, "brp.exit $target25, $tag13">;
def BRP_SPTK_IMP      : FmtB6<1, 0b00, "brp.sptk.imp $target25, $tag13">;
def BRP_LOOP_IMP      : FmtB6<1, 0b01, "brp.loop.imp $target25, $tag13">;
def BRP_DPTK_IMP      : FmtB6<1, 0b10, "brp.dptk.imp $target25, $tag13">;
def BRP_EXIT_IMP      : FmtB6<1, 0b11, "brp.exit.imp $target25, $tag13">;

def BRP_IND_SPTK      : FmtB7<0x10, 0, 0b00, "brp.sptk $b2, $tag13">;
def BRP_IND_DPTK      : FmtB7<0x10, 0, 0b10, "brp.dptk $b2, $tag13">;
def BRP_IND_SPTK_IMP  : FmtB7<0x10, 1, 0b00, "brp.sptk.imp $b2, $tag13">;
def BRP_IND_DPTK_IMP  : FmtB7<0x10, 1, 0b10, "brp.dptk.imp $b2, $tag13">;

def BRP_RET_SPTK      : FmtB7<0x11, 0, 0b00, "brp.ret.sptk $b2, $tag13">;
def BRP_RET_DPTK      : FmtB7<0x11, 0, 0b10, "brp.ret.dptk $b2, $tag13">;
def BRP_RET_SPTK_IMP  : FmtB7<0x11, 1, 0b00, "brp.ret.sptk.imp $b2, $tag13">;
def BRP_RET_DPTK_IMP  : FmtB7<0x11, 1, 0b10, "brp.ret.dptk.imp $b2, $tag13">;

// Misc B-Unit System Instructions (Format B8).
let PlaceLast = 1 in {
  def COVER     : FmtB8<0x02, "cover">;
  def CLRRRB    : FmtB8<0x04, "clrrrb">;
  def CLRRRB_PR : FmtB8<0x05, "clrrrb.pr">;
  let isReturn = 1, isTerminator = 1, isBarrier = 1 in
  def RFI       : FmtB8<0x08, "rfi">;
  def BSW_0     : FmtB8<0x0C, "bsw.0">;
  def BSW_1     : FmtB8<0x0D, "bsw.1">;
}
def EPC         : FmtB8<0x10, "epc">;

// B-Unit Break, NOP, Hint (Format B9).
let isTrap = 1, hasSideEffects = 1 in
def BREAK_B : FmtB9<0b0000, 0x00, "break.b $imm21">;
def NOP_B   : FmtB9<0b0010, 0x00, "nop.b $imm21">;
def HINT_B  : FmtB9<0b0010, 0x01, "hint.b $imm21">;

//===----------------------------------------------------------------------===//
// X-Unit Instructions (DecoderNamespace = "X", IsMLX = 1)
//===----------------------------------------------------------------------===//

let isTrap = 1, hasSideEffects = 1 in
def BREAK_X : FmtX1<0x00, 0, "break.x $imm62">;
def NOP_X   : FmtX1<0x01, 0, "nop.x $imm62">;
def HINT_X  : FmtX1<0x01, 1, "hint.x $imm62">;

let isReMaterializable = 1 in
def MOVL    : FmtX2<"movl $r1 = $imm64">;

multiclass IA64BrlX3All<string mnem> {
  def _SPTK_FEW      : FmtX3<0b00, 0, 0, mnem # ".sptk.few $target64">;
  def _SPTK_FEW_CLR  : FmtX3<0b00, 0, 1, mnem # ".sptk.few.clr $target64">;
  def _SPTK_MANY     : FmtX3<0b00, 1, 0, mnem # ".sptk.many $target64">;
  def _SPTK_MANY_CLR : FmtX3<0b00, 1, 1, mnem # ".sptk.many.clr $target64">;
  def _SPNT_FEW      : FmtX3<0b01, 0, 0, mnem # ".spnt.few $target64">;
  def _SPNT_FEW_CLR  : FmtX3<0b01, 0, 1, mnem # ".spnt.few.clr $target64">;
  def _SPNT_MANY     : FmtX3<0b01, 1, 0, mnem # ".spnt.many $target64">;
  def _SPNT_MANY_CLR : FmtX3<0b01, 1, 1, mnem # ".spnt.many.clr $target64">;
  def _DPTK_FEW      : FmtX3<0b10, 0, 0, mnem # ".dptk.few $target64">;
  def _DPTK_FEW_CLR  : FmtX3<0b10, 0, 1, mnem # ".dptk.few.clr $target64">;
  def _DPTK_MANY     : FmtX3<0b10, 1, 0, mnem # ".dptk.many $target64">;
  def _DPTK_MANY_CLR : FmtX3<0b10, 1, 1, mnem # ".dptk.many.clr $target64">;
  def _DPNT_FEW      : FmtX3<0b11, 0, 0, mnem # ".dpnt.few $target64">;
  def _DPNT_FEW_CLR  : FmtX3<0b11, 0, 1, mnem # ".dpnt.few.clr $target64">;
  def _DPNT_MANY     : FmtX3<0b11, 1, 0, mnem # ".dpnt.many $target64">;
  def _DPNT_MANY_CLR : FmtX3<0b11, 1, 1, mnem # ".dpnt.many.clr $target64">;
}

multiclass IA64BrlX4All<string mnem> {
  def _SPTK_FEW      : FmtX4<0b00, 0, 0, mnem # ".sptk.few $b1 = $target64">;
  def _SPTK_FEW_CLR  : FmtX4<0b00, 0, 1, mnem # ".sptk.few.clr $b1 = $target64">;
  def _SPTK_MANY     : FmtX4<0b00, 1, 0, mnem # ".sptk.many $b1 = $target64">;
  def _SPTK_MANY_CLR : FmtX4<0b00, 1, 1, mnem # ".sptk.many.clr $b1 = $target64">;
  def _SPNT_FEW      : FmtX4<0b01, 0, 0, mnem # ".spnt.few $b1 = $target64">;
  def _SPNT_FEW_CLR  : FmtX4<0b01, 0, 1, mnem # ".spnt.few.clr $b1 = $target64">;
  def _SPNT_MANY     : FmtX4<0b01, 1, 0, mnem # ".spnt.many $b1 = $target64">;
  def _SPNT_MANY_CLR : FmtX4<0b01, 1, 1, mnem # ".spnt.many.clr $b1 = $target64">;
  def _DPTK_FEW      : FmtX4<0b10, 0, 0, mnem # ".dptk.few $b1 = $target64">;
  def _DPTK_FEW_CLR  : FmtX4<0b10, 0, 1, mnem # ".dptk.few.clr $b1 = $target64">;
  def _DPTK_MANY     : FmtX4<0b10, 1, 0, mnem # ".dptk.many $b1 = $target64">;
  def _DPTK_MANY_CLR : FmtX4<0b10, 1, 1, mnem # ".dptk.many.clr $b1 = $target64">;
  def _DPNT_FEW      : FmtX4<0b11, 0, 0, mnem # ".dpnt.few $b1 = $target64">;
  def _DPNT_FEW_CLR  : FmtX4<0b11, 0, 1, mnem # ".dpnt.few.clr $b1 = $target64">;
  def _DPNT_MANY     : FmtX4<0b11, 1, 0, mnem # ".dpnt.many $b1 = $target64">;
  def _DPNT_MANY_CLR : FmtX4<0b11, 1, 1, mnem # ".dpnt.many.clr $b1 = $target64">;
}

let Predicates = [HasBrLong] in {
  defm BRL_COND : IA64BrlX3All<"brl.cond">;
  defm BRL_CALL : IA64BrlX4All<"brl.call">;
}

//===----------------------------------------------------------------------===//
// Canonical Assembler Aliases (IAS / GAS Pseudo-Ops)
//===----------------------------------------------------------------------===//

// Integer move & generic add aliases.
def : InstAlias<"mov $r1 = $r3", (ADDS GR:$r1, 0, GR:$r3, (qp_op P0))>;
def : InstAlias<"mov $r1 = $imm22", (ADDL GR:$r1, simm22:$imm22, R0, (qp_op P0))>;
def : InstAlias<"add $r1 = $imm14, $r3", (ADDS GR:$r1, simm14:$imm14, GR:$r3, (qp_op P0)), 0>;
def : InstAlias<"add $r1 = $imm22, $r3", (ADDL GR:$r1, simm22:$imm22, GR0_3:$r3, (qp_op P0)), 0>;

// Unit-polymorphic mov AR aliases (resolved by disjoint AR_M vs AR_I classes).
def : InstAlias<"mov $r1 = $ar3", (MOV_FROM_AR_M GR:$r1, AR_M:$ar3, (qp_op P0)), 0>;
def : InstAlias<"mov $r1 = $ar3", (MOV_FROM_AR_I GR:$r1, AR_I:$ar3, (qp_op P0)), 0>;
def : InstAlias<"mov $ar3 = $r2", (MOV_TO_AR_M AR_M:$ar3, GR:$r2, (qp_op P0)), 0>;
def : InstAlias<"mov $ar3 = $r2", (MOV_TO_AR_I AR_I:$ar3, GR:$r2, (qp_op P0)), 0>;
def : InstAlias<"mov $ar3 = $imm8", (MOV_IMM_TO_AR_M AR_M:$ar3, simm8:$imm8, (qp_op P0)), 0>;
def : InstAlias<"mov $ar3 = $imm8", (MOV_IMM_TO_AR_I AR_I:$ar3, simm8:$imm8, (qp_op P0)), 0>;

// Move to BR without explicit tag13 (defaults to tag13 = 0).
def : InstAlias<"mov $b1 = $r2",          (MOV_TO_BR BR:$b1, GR:$r2, 0, (qp_op P0))>;
def : InstAlias<"mov.sptk $b1 = $r2",     (MOV_TO_BR_SPTK BR:$b1, GR:$r2, 0, (qp_op P0))>;
def : InstAlias<"mov.dptk $b1 = $r2",     (MOV_TO_BR_DPTK BR:$b1, GR:$r2, 0, (qp_op P0))>;
def : InstAlias<"mov.ret $b1 = $r2",      (MOV_RET_TO_BR BR:$b1, GR:$r2, 0, (qp_op P0))>;
def : InstAlias<"mov.ret.sptk $b1 = $r2", (MOV_RET_TO_BR_SPTK BR:$b1, GR:$r2, 0, (qp_op P0))>;
def : InstAlias<"mov.ret.dptk $b1 = $r2", (MOV_RET_TO_BR_DPTK BR:$b1, GR:$r2, 0, (qp_op P0))>;

// Move to PR without explicit mask (defaults to all writable predicates = -1).
def : InstAlias<"mov pr = $r2", (MOV_TO_PR GR:$r2, -1, (qp_op P0))>;

// Unit-less nop / break / hint / chk.s aliases (default to M-unit).
def : InstAlias<"nop $imm21",   (NOP_M uimm21:$imm21, (qp_op P0)), 0>;
def : InstAlias<"break $imm21", (BREAK_M uimm21:$imm21, (qp_op P0)), 0>;
def : InstAlias<"hint $imm21",  (HINT_M uimm21:$imm21, (qp_op P0)), 0>;
def : InstAlias<"chk.s $r2, $target25", (CHK_S_M GR:$r2, chktarget25m:$target25, (qp_op P0)), 0>;

// Integer compare swapped-operand / swapped-predicate aliases (cmp & cmp4).
multiclass IA64CmpAliases<string pfx, string rec> {
  // Normal & .unc reg-reg.
  def : InstAlias<pfx # ".ne $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_EQ") PR:$p2, PR:$p1, GR:$r2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ne.unc $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_EQ_UNC") PR:$p2, PR:$p1, GR:$r2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".gt $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LT") PR:$p1, PR:$p2, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".gt.unc $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LT_UNC") PR:$p1, PR:$p2, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".le $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LT") PR:$p2, PR:$p1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".le.unc $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LT_UNC") PR:$p2, PR:$p1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LT") PR:$p2, PR:$p1, GR:$r2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge.unc $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LT_UNC") PR:$p2, PR:$p1, GR:$r2, GR:$r3, (qp_op P0)), 0>;

  def : InstAlias<pfx # ".gtu $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LTU") PR:$p1, PR:$p2, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".gtu.unc $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LTU_UNC") PR:$p1, PR:$p2, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".leu $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LTU") PR:$p2, PR:$p1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".leu.unc $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LTU_UNC") PR:$p2, PR:$p1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".geu $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LTU") PR:$p2, PR:$p1, GR:$r2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".geu.unc $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_LTU_UNC") PR:$p2, PR:$p1, GR:$r2, GR:$r3, (qp_op P0)), 0>;

  // Parallel compare .andcm / .orcm / .and.orcm aliases (reg-reg).
  def : InstAlias<pfx # ".eq.andcm $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_NE_AND") PR:$p1, PR:$p2, GR:$r2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ne.andcm $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_EQ_AND") PR:$p1, PR:$p2, GR:$r2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".eq.orcm $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_NE_OR") PR:$p1, PR:$p2, GR:$r2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ne.orcm $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_EQ_OR") PR:$p1, PR:$p2, GR:$r2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".eq.and.orcm $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_NE_OR_ANDCM") PR:$p2, PR:$p1, GR:$r2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ne.and.orcm $p1, $p2 = $r2, $r3",
                  (!cast<Instruction>(rec # "_EQ_OR_ANDCM") PR:$p2, PR:$p1, GR:$r2, GR:$r3, (qp_op P0)), 0>;

  // Imm8 swapped-predicate aliases.
  def : InstAlias<pfx # ".ne $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_EQ_IMM") PR:$p2, PR:$p1, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ne.unc $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_EQ_UNC_IMM") PR:$p2, PR:$p1, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_LT_IMM") PR:$p2, PR:$p1, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge.unc $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_LT_UNC_IMM") PR:$p2, PR:$p1, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".geu $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_LTU_IMM") PR:$p2, PR:$p1, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".geu.unc $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_LTU_UNC_IMM") PR:$p2, PR:$p1, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".eq.andcm $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_NE_AND_IMM") PR:$p1, PR:$p2, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ne.andcm $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_EQ_AND_IMM") PR:$p1, PR:$p2, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".eq.orcm $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_NE_OR_IMM") PR:$p1, PR:$p2, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ne.orcm $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_EQ_OR_IMM") PR:$p1, PR:$p2, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".eq.and.orcm $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_NE_OR_ANDCM_IMM") PR:$p2, PR:$p1, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ne.and.orcm $p1, $p2 = $imm8, $r3",
                  (!cast<Instruction>(rec # "_EQ_OR_ANDCM_IMM") PR:$p2, PR:$p1, simm8:$imm8, GR:$r3, (qp_op P0)), 0>;
}

defm : IA64CmpAliases<"cmp",  "CMP">;
defm : IA64CmpAliases<"cmp4", "CMP4">;

// tbit / tnat inverted-predicate aliases.
def : InstAlias<"tbit.nz $p1, $p2 = $r3, $pos6",
                (TBIT_Z PR:$p2, PR:$p1, GR:$r3, uimm6:$pos6, (qp_op P0)), 0>;
def : InstAlias<"tbit.nz.unc $p1, $p2 = $r3, $pos6",
                (TBIT_Z_UNC PR:$p2, PR:$p1, GR:$r3, uimm6:$pos6, (qp_op P0)), 0>;
def : InstAlias<"tnat.nz $p1, $p2 = $r3",
                (TNAT_Z PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;
def : InstAlias<"tnat.nz.unc $p1, $p2 = $r3",
                (TNAT_Z_UNC PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;

// Floating-point move, abs, neg, fadd, fsub, fmpy, fnorm, fcvt.xuf, xmpy aliases.
def : InstAlias<"mov $f1 = $f3",     (FMERGE_S  FR:$f1, FR:$f3, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fmov $f1 = $f3",    (FMERGE_S  FR:$f1, FR:$f3, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fabs $f1 = $f3",    (FMERGE_S  FR:$f1, F0,     FR:$f3, (qp_op P0))>;
def : InstAlias<"fneg $f1 = $f3",    (FMERGE_NS FR:$f1, FR:$f3, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fnegabs $f1 = $f3", (FMERGE_NS FR:$f1, F0,     FR:$f3, (qp_op P0))>;

def : InstAlias<"xmpy.l $f1 = $f3, $f4",  (XMA_L  FR:$f1, FR:$f3, FR:$f4, F0, (qp_op P0))>;
def : InstAlias<"xmpy.h $f1 = $f3, $f4",  (XMA_H  FR:$f1, FR:$f3, FR:$f4, F0, (qp_op P0))>;
def : InstAlias<"xmpy.hu $f1 = $f3, $f4", (XMA_HU FR:$f1, FR:$f3, FR:$f4, F0, (qp_op P0))>;

multiclass IA64FPArithAliasesOne<string pc, string rec, string sfAsm,
                                 string sfRec> {
  def : InstAlias<"fadd" # pc # sfAsm # " $f1 = $f3, $f2",
                  (!cast<Instruction>("FMA"  # rec # sfRec) FR:$f1, FR:$f3, F1, FR:$f2, (qp_op P0)), 0>;
  def : InstAlias<"fsub" # pc # sfAsm # " $f1 = $f3, $f2",
                  (!cast<Instruction>("FMS"  # rec # sfRec) FR:$f1, FR:$f3, F1, FR:$f2, (qp_op P0)), 0>;
  def : InstAlias<"fmpy" # pc # sfAsm # " $f1 = $f3, $f4",
                  (!cast<Instruction>("FMA"  # rec # sfRec) FR:$f1, FR:$f3, FR:$f4, F0, (qp_op P0)), 0>;
  def : InstAlias<"fnmpy" # pc # sfAsm # " $f1 = $f3, $f4",
                  (!cast<Instruction>("FNMA" # rec # sfRec) FR:$f1, FR:$f3, FR:$f4, F0, (qp_op P0)), 0>;
  def : InstAlias<"fnorm" # pc # sfAsm # " $f1 = $f3",
                  (!cast<Instruction>("FMA"  # rec # sfRec) FR:$f1, FR:$f3, F1, F0, (qp_op P0)), 0>;
  def : InstAlias<"fcvt.xuf" # pc # sfAsm # " $f1 = $f3",
                  (!cast<Instruction>("FMA"  # rec # sfRec) FR:$f1, FR:$f3, F1, F0, (qp_op P0)), 0>;
}

multiclass IA64FPArithAliases<string pc, string rec> {
  // Default .s0 omitted forms.
  def : InstAlias<"fma"  # pc # " $f1 = $f3, $f4, $f2",
                  (!cast<Instruction>("FMA"  # rec # "_S0") FR:$f1, FR:$f3, FR:$f4, FR:$f2, (qp_op P0)), 0>;
  def : InstAlias<"fms"  # pc # " $f1 = $f3, $f4, $f2",
                  (!cast<Instruction>("FMS"  # rec # "_S0") FR:$f1, FR:$f3, FR:$f4, FR:$f2, (qp_op P0)), 0>;
  def : InstAlias<"fnma" # pc # " $f1 = $f3, $f4, $f2",
                  (!cast<Instruction>("FNMA" # rec # "_S0") FR:$f1, FR:$f3, FR:$f4, FR:$f2, (qp_op P0)), 0>;

  defm : IA64FPArithAliasesOne<pc, rec, "",    "_S0">;
  defm : IA64FPArithAliasesOne<pc, rec, ".s0", "_S0">;
  defm : IA64FPArithAliasesOne<pc, rec, ".s1", "_S1">;
  defm : IA64FPArithAliasesOne<pc, rec, ".s2", "_S2">;
  defm : IA64FPArithAliasesOne<pc, rec, ".s3", "_S3">;
}

defm : IA64FPArithAliases<"",   "">;
defm : IA64FPArithAliases<".s", "_S">;
defm : IA64FPArithAliases<".d", "_D">;

// Default .s0 omitted aliases for FP misc ops.
def : InstAlias<"frcpa $f1, $p2 = $f2, $f3",   (FRCPA_S0 FR:$f1, PR:$p2, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"frsqrta $f1, $p2 = $f3",      (FRSQRTA_S0 FR:$f1, PR:$p2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fmin $f1 = $f2, $f3",         (FMIN_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fmax $f1 = $f2, $f3",         (FMAX_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"famin $f1 = $f2, $f3",        (FAMIN_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"famax $f1 = $f2, $f3",        (FAMAX_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fcvt.fx $f1 = $f2",           (FCVT_FX_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fcvt.fxu $f1 = $f2",          (FCVT_FXU_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fcvt.fx.trunc $f1 = $f2",     (FCVT_FX_TRUNC_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fcvt.fxu.trunc $f1 = $f2",    (FCVT_FXU_TRUNC_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fsetc $amask7, $omask7",      (FSETC_S0 uimm7:$amask7, uimm7:$omask7, (qp_op P0)), 0>;
def : InstAlias<"fclrf",                       (FCLRF_S0 (qp_op P0)), 0>;
def : InstAlias<"fchkf $target25",             (FCHKF_S0 chktarget25f:$target25, (qp_op P0)), 0>;
def : InstAlias<"fclass.nm $p1, $p2 = $f2, $fclass9",
                (FCLASS_M PR:$p2, PR:$p1, FR:$f2, uimm9:$fclass9, (qp_op P0)), 0>;
def : InstAlias<"fclass.nm.unc $p1, $p2 = $f2, $fclass9",
                (FCLASS_M_UNC PR:$p2, PR:$p1, FR:$f2, uimm9:$fclass9, (qp_op P0)), 0>;

// FP compare default .s0 & inverted/swapped aliases.
multiclass IA64FCmpAliasesOne<string unc, string urec, string sfAsm,
                              string sfRec> {
  def : InstAlias<"fcmp.neq" # unc # sfAsm # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_EQ" # urec # sfRec) PR:$p2, PR:$p1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
  def : InstAlias<"fcmp.nlt" # unc # sfAsm # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_LT" # urec # sfRec) PR:$p2, PR:$p1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
  def : InstAlias<"fcmp.nle" # unc # sfAsm # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_LE" # urec # sfRec) PR:$p2, PR:$p1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
  def : InstAlias<"fcmp.ord" # unc # sfAsm # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_UNORD" # urec # sfRec) PR:$p2, PR:$p1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
  def : InstAlias<"fcmp.gt" # unc # sfAsm # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_LT" # urec # sfRec) PR:$p1, PR:$p2, FR:$f3, FR:$f2, (qp_op P0)), 0>;
  def : InstAlias<"fcmp.ge" # unc # sfAsm # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_LE" # urec # sfRec) PR:$p1, PR:$p2, FR:$f3, FR:$f2, (qp_op P0)), 0>;
  def : InstAlias<"fcmp.ngt" # unc # sfAsm # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_LT" # urec # sfRec) PR:$p2, PR:$p1, FR:$f3, FR:$f2, (qp_op P0)), 0>;
  def : InstAlias<"fcmp.nge" # unc # sfAsm # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_LE" # urec # sfRec) PR:$p2, PR:$p1, FR:$f3, FR:$f2, (qp_op P0)), 0>;
}

multiclass IA64FCmpAliases<string unc, string urec> {
  defm : IA64FCmpAliasesOne<unc, urec, "",    "_S0">;
  defm : IA64FCmpAliasesOne<unc, urec, ".s0", "_S0">;
  defm : IA64FCmpAliasesOne<unc, urec, ".s1", "_S1">;
  defm : IA64FCmpAliasesOne<unc, urec, ".s2", "_S2">;
  defm : IA64FCmpAliasesOne<unc, urec, ".s3", "_S3">;

  def : InstAlias<"fcmp.eq" # unc # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_EQ" # urec # "_S0") PR:$p1, PR:$p2, FR:$f2, FR:$f3, (qp_op P0)), 0>;
  def : InstAlias<"fcmp.lt" # unc # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_LT" # urec # "_S0") PR:$p1, PR:$p2, FR:$f2, FR:$f3, (qp_op P0)), 0>;
  def : InstAlias<"fcmp.le" # unc # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_LE" # urec # "_S0") PR:$p1, PR:$p2, FR:$f2, FR:$f3, (qp_op P0)), 0>;
  def : InstAlias<"fcmp.unord" # unc # " $p1, $p2 = $f2, $f3",
                  (!cast<Instruction>("FCMP_UNORD" # urec # "_S0") PR:$p1, PR:$p2, FR:$f2, FR:$f3, (qp_op P0)), 0>;
}

defm : IA64FCmpAliases<"",     "">;
defm : IA64FCmpAliases<".unc", "_UNC">;

// Branch shorthand aliases (omitted `.few`, omitted `.cond`, default `.sptk.few`).
multiclass IA64BrShorthandAliases<string bwhAsm, string bwhRec> {
  // IP-rel br.cond / br
  def : InstAlias<"br.cond" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_FEW") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_FEW") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".few $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_FEW") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".many $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_MANY") brtarget25:$target25, (qp_op P0)), 0>;

  // Indirect br.cond / br
  def : InstAlias<"br.cond" # bwhAsm # " $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_FEW") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # " $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_FEW") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".few $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_FEW") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".many $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_MANY") BR:$b2, (qp_op P0)), 0>;

  // br.ret / br.call / br.cloop / br.ctop / br.cexit / br.wtop / br.wexit
  def : InstAlias<"br.ret" # bwhAsm # " $b2",
                  (!cast<Instruction>("BR_RET" # bwhRec # "_FEW") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br.call" # bwhAsm # " $b1 = $target25",
                  (!cast<Instruction>("BR_CALL" # bwhRec # "_FEW") BR:$b1, brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br.call" # bwhAsm # " $b1 = $b2",
                  (!cast<Instruction>("BR_CALL_IND" # bwhRec # "_FEW") BR:$b1, BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br.cloop" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_CLOOP" # bwhRec # "_FEW") brtarget25:$target25), 0>;
  def : InstAlias<"br.ctop" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_CTOP" # bwhRec # "_FEW") brtarget25:$target25), 0>;
  def : InstAlias<"br.cexit" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_CEXIT" # bwhRec # "_FEW") brtarget25:$target25), 0>;
  def : InstAlias<"br.wtop" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_WTOP" # bwhRec # "_FEW") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br.wexit" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_WEXIT" # bwhRec # "_FEW") brtarget25:$target25, (qp_op P0)), 0>;

  // brl.cond / brl / brl.call
  def : InstAlias<"brl.cond" # bwhAsm # " $target64",
                  (!cast<Instruction>("BRL_COND" # bwhRec # "_FEW") brtarget64:$target64, (qp_op P0)), 0>;
  def : InstAlias<"brl" # bwhAsm # " $target64",
                  (!cast<Instruction>("BRL_COND" # bwhRec # "_FEW") brtarget64:$target64, (qp_op P0)), 0>;
  def : InstAlias<"brl" # bwhAsm # ".few $target64",
                  (!cast<Instruction>("BRL_COND" # bwhRec # "_FEW") brtarget64:$target64, (qp_op P0)), 0>;
  def : InstAlias<"brl" # bwhAsm # ".many $target64",
                  (!cast<Instruction>("BRL_COND" # bwhRec # "_MANY") brtarget64:$target64, (qp_op P0)), 0>;
  def : InstAlias<"brl.call" # bwhAsm # " $b1 = $target64",
                  (!cast<Instruction>("BRL_CALL" # bwhRec # "_FEW") BR:$b1, brtarget64:$target64, (qp_op P0)), 0>;
}

defm : IA64BrShorthandAliases<".sptk", "_SPTK">;
defm : IA64BrShorthandAliases<".spnt", "_SPNT">;
defm : IA64BrShorthandAliases<".dptk", "_DPTK">;
defm : IA64BrShorthandAliases<".dpnt", "_DPNT">;

// Bare branch mnemonics without hint completers (default .sptk.few).
def : InstAlias<"br $target25",            (BR_COND_SPTK_FEW brtarget25:$target25, (qp_op P0)), 0>;
def : InstAlias<"br.cond $target25",       (BR_COND_SPTK_FEW brtarget25:$target25, (qp_op P0)), 0>;
def : InstAlias<"br $b2",                  (BR_COND_IND_SPTK_FEW BR:$b2, (qp_op P0)), 0>;
def : InstAlias<"br.cond $b2",             (BR_COND_IND_SPTK_FEW BR:$b2, (qp_op P0)), 0>;
def : InstAlias<"br.ret $b2",              (BR_RET_SPTK_FEW BR:$b2, (qp_op P0)), 0>;
def : InstAlias<"br.call $b1 = $target25", (BR_CALL_SPTK_FEW BR:$b1, brtarget25:$target25, (qp_op P0)), 0>;
def : InstAlias<"br.call $b1 = $b2",       (BR_CALL_IND_SPTK_FEW BR:$b1, BR:$b2, (qp_op P0)), 0>;
def : InstAlias<"brl $target64",           (BRL_COND_SPTK_FEW brtarget64:$target64, (qp_op P0)), 0>;
def : InstAlias<"brl.cond $target64",      (BRL_COND_SPTK_FEW brtarget64:$target64, (qp_op P0)), 0>;
def : InstAlias<"brl.call $b1 = $target64",(BRL_CALL_SPTK_FEW BR:$b1, brtarget64:$target64, (qp_op P0)), 0>;
