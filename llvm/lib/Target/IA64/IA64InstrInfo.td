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
// prior to 128-bit bundle packetization. STOP_TERM is used strictly after the
// first terminator in an MBB so MachineVerifier preserves terminator grouping.
let isMeta = 1, hasSideEffects = 0, mayLoad = 0, mayStore = 0,
    hasNoSchedulingInfo = 1 in {
  def STOP : IA64Pseudo<(outs), (ins), ";;">;
  let isTerminator = 1 in
  def STOP_TERM : IA64Pseudo<(outs), (ins), ";;">;
}

// Assembler-only pseudo instructions for immediate shift aliases whose encoded
// length field is (64 - count6), expanded by IA64AsmParser into dep.z / extr.
class IA64AsmShiftPseudo<dag iops, string asmstr>
    : IA64BaseInst<(outs GR:$r1), !con(iops, (ins qp_op:$qp)), asmstr, UnitI,
                   ""> {
  let isPseudo = 1;
  let isCodeGenOnly = 0;
  let isAsmParserOnly = 1;
  let IsPredicated = 1;
  let hasNoSchedulingInfo = 1;
  let Size = 0;
}

def SHL_IMM  : IA64AsmShiftPseudo<(ins GR:$r2, uimm6:$count6),
                                  "shl $r1 = $r2, $count6">;
def SHR_IMM  : IA64AsmShiftPseudo<(ins GR:$r3, uimm6:$count6),
                                  "shr $r1 = $r3, $count6">;
def SHRU_IMM : IA64AsmShiftPseudo<(ins GR:$r3, uimm6:$count6),
                                  "shr.u $r1 = $r3, $count6">;

// Assembler-only pseudo instructions for immediate compare relations (.le, .gt,
// .leu, .gtu) whose encoded imm8 field is (imm - 1) per Intel SDM Vol. 3
// Table 2-16, expanded by IA64AsmParser into cmp/cmp4 .lt/.ltu.
class IA64AsmCmpImmPseudo<string asmstr>
    : IA64BaseInst<(outs PR:$p1, PR:$p2),
                   (ins simm9:$imm, GR:$r3, qp_op:$qp), asmstr, UnitA, ""> {
  let isPseudo = 1;
  let isCodeGenOnly = 0;
  let isAsmParserOnly = 1;
  let isCompare = 1;
  let IsPredicated = 1;
  let hasNoSchedulingInfo = 1;
  let Size = 0;
}

def CMP_LE_IMM_PSEUDO       : IA64AsmCmpImmPseudo<"cmp.le $p1, $p2 = $imm, $r3">;
def CMP_LE_UNC_IMM_PSEUDO   : IA64AsmCmpImmPseudo<"cmp.le.unc $p1, $p2 = $imm, $r3">;
def CMP_GT_IMM_PSEUDO       : IA64AsmCmpImmPseudo<"cmp.gt $p1, $p2 = $imm, $r3">;
def CMP_GT_UNC_IMM_PSEUDO   : IA64AsmCmpImmPseudo<"cmp.gt.unc $p1, $p2 = $imm, $r3">;
def CMP_LEU_IMM_PSEUDO      : IA64AsmCmpImmPseudo<"cmp.leu $p1, $p2 = $imm, $r3">;
def CMP_LEU_UNC_IMM_PSEUDO  : IA64AsmCmpImmPseudo<"cmp.leu.unc $p1, $p2 = $imm, $r3">;
def CMP_GTU_IMM_PSEUDO      : IA64AsmCmpImmPseudo<"cmp.gtu $p1, $p2 = $imm, $r3">;
def CMP_GTU_UNC_IMM_PSEUDO  : IA64AsmCmpImmPseudo<"cmp.gtu.unc $p1, $p2 = $imm, $r3">;

def CMP4_LE_IMM_PSEUDO      : IA64AsmCmpImmPseudo<"cmp4.le $p1, $p2 = $imm, $r3">;
def CMP4_LE_UNC_IMM_PSEUDO  : IA64AsmCmpImmPseudo<"cmp4.le.unc $p1, $p2 = $imm, $r3">;
def CMP4_GT_IMM_PSEUDO      : IA64AsmCmpImmPseudo<"cmp4.gt $p1, $p2 = $imm, $r3">;
def CMP4_GT_UNC_IMM_PSEUDO  : IA64AsmCmpImmPseudo<"cmp4.gt.unc $p1, $p2 = $imm, $r3">;
def CMP4_LEU_IMM_PSEUDO     : IA64AsmCmpImmPseudo<"cmp4.leu $p1, $p2 = $imm, $r3">;
def CMP4_LEU_UNC_IMM_PSEUDO : IA64AsmCmpImmPseudo<"cmp4.leu.unc $p1, $p2 = $imm, $r3">;
def CMP4_GTU_IMM_PSEUDO     : IA64AsmCmpImmPseudo<"cmp4.gtu $p1, $p2 = $imm, $r3">;
def CMP4_GTU_UNC_IMM_PSEUDO : IA64AsmCmpImmPseudo<"cmp4.gtu.unc $p1, $p2 = $imm, $r3">;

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
let isAdd = 1, isReMaterializable = 1, isAsCheapAsAMove = 1 in {
  def ADDS      : FmtA4<0b10, "adds $r1 = $imm14, $r3">;
  def ADDP4_IMM : FmtA4<0b11, "addp4 $r1 = $imm14, $r3">;
}

// Format A5: Add Imm22 (op=9, r3 in GR0_3).
let isAdd = 1, isMoveImm = 1, isReMaterializable = 1, isAsCheapAsAMove = 1 in
def ADDL : FmtA5<"addl $r1 = $imm22, $r3">;

// Format A6/A7/A8: Integer Compare (cmp / cmp4, op=C/D/E).
multiclass IA64CmpFamily<string pfx, bits<2> x2_reg, bits<2> x2_imm> {
  // Format A6: reg-reg (tb=0).
  let IsDualComplementCompare = 1 in {
    def _LT          : FmtA6<0xC, x2_reg, 0, 0, pfx # ".lt $p1, $p2 = $r2, $r3">;
    let IsUncondPredWriter = 1 in
    def _LT_UNC      : FmtA6<0xC, x2_reg, 0, 1, pfx # ".lt.unc $p1, $p2 = $r2, $r3">;
  }
  let ParallelCmpKind = 1 in { // ParCmpAnd
    def _EQ_AND      : FmtA6<0xC, x2_reg, 1, 0, pfx # ".eq.and $p1, $p2 = $r2, $r3">;
    def _NE_AND      : FmtA6<0xC, x2_reg, 1, 1, pfx # ".ne.and $p1, $p2 = $r2, $r3">;
  }

  let IsDualComplementCompare = 1 in {
    def _LTU         : FmtA6<0xD, x2_reg, 0, 0, pfx # ".ltu $p1, $p2 = $r2, $r3">;
    let IsUncondPredWriter = 1 in
    def _LTU_UNC     : FmtA6<0xD, x2_reg, 0, 1, pfx # ".ltu.unc $p1, $p2 = $r2, $r3">;
  }
  let ParallelCmpKind = 2 in { // ParCmpOr
    def _EQ_OR       : FmtA6<0xD, x2_reg, 1, 0, pfx # ".eq.or $p1, $p2 = $r2, $r3">;
    def _NE_OR       : FmtA6<0xD, x2_reg, 1, 1, pfx # ".ne.or $p1, $p2 = $r2, $r3">;
  }

  let IsDualComplementCompare = 1 in {
    def _EQ          : FmtA6<0xE, x2_reg, 0, 0, pfx # ".eq $p1, $p2 = $r2, $r3">;
    let IsUncondPredWriter = 1 in
    def _EQ_UNC      : FmtA6<0xE, x2_reg, 0, 1, pfx # ".eq.unc $p1, $p2 = $r2, $r3">;
  }
  let ParallelCmpKind = 5 in { // ParCmpOrAndCm
    def _EQ_OR_ANDCM : FmtA6<0xE, x2_reg, 1, 0, pfx # ".eq.or.andcm $p1, $p2 = $r2, $r3">;
    def _NE_OR_ANDCM : FmtA6<0xE, x2_reg, 1, 1, pfx # ".ne.or.andcm $p1, $p2 = $r2, $r3">;
  }

  // Format A7: parallel signed compare against r0 (tb=1, r2=0).
  let ParallelCmpKind = 1 in { // ParCmpAnd
    def _GT_AND_Z      : FmtA7<0xC, x2_reg, 0, 0, pfx # ".gt.and $p1, $p2 = r0, $r3">;
    def _LE_AND_Z      : FmtA7<0xC, x2_reg, 0, 1, pfx # ".le.and $p1, $p2 = r0, $r3">;
    def _GE_AND_Z      : FmtA7<0xC, x2_reg, 1, 0, pfx # ".ge.and $p1, $p2 = r0, $r3">;
    def _LT_AND_Z      : FmtA7<0xC, x2_reg, 1, 1, pfx # ".lt.and $p1, $p2 = r0, $r3">;
  }

  let ParallelCmpKind = 2 in { // ParCmpOr
    def _GT_OR_Z       : FmtA7<0xD, x2_reg, 0, 0, pfx # ".gt.or $p1, $p2 = r0, $r3">;
    def _LE_OR_Z       : FmtA7<0xD, x2_reg, 0, 1, pfx # ".le.or $p1, $p2 = r0, $r3">;
    def _GE_OR_Z       : FmtA7<0xD, x2_reg, 1, 0, pfx # ".ge.or $p1, $p2 = r0, $r3">;
    def _LT_OR_Z       : FmtA7<0xD, x2_reg, 1, 1, pfx # ".lt.or $p1, $p2 = r0, $r3">;
  }

  let ParallelCmpKind = 5 in { // ParCmpOrAndCm
    def _GT_OR_ANDCM_Z : FmtA7<0xE, x2_reg, 0, 0, pfx # ".gt.or.andcm $p1, $p2 = r0, $r3">;
    def _LE_OR_ANDCM_Z : FmtA7<0xE, x2_reg, 0, 1, pfx # ".le.or.andcm $p1, $p2 = r0, $r3">;
    def _GE_OR_ANDCM_Z : FmtA7<0xE, x2_reg, 1, 0, pfx # ".ge.or.andcm $p1, $p2 = r0, $r3">;
    def _LT_OR_ANDCM_Z : FmtA7<0xE, x2_reg, 1, 1, pfx # ".lt.or.andcm $p1, $p2 = r0, $r3">;
  }

  // Format A8: imm8-reg.
  let IsDualComplementCompare = 1 in {
    def _LT_IMM          : FmtA8<0xC, x2_imm, 0, 0, pfx # ".lt $p1, $p2 = $imm8, $r3">;
    let IsUncondPredWriter = 1 in
    def _LT_UNC_IMM      : FmtA8<0xC, x2_imm, 0, 1, pfx # ".lt.unc $p1, $p2 = $imm8, $r3">;
  }
  let ParallelCmpKind = 1 in { // ParCmpAnd
    def _EQ_AND_IMM      : FmtA8<0xC, x2_imm, 1, 0, pfx # ".eq.and $p1, $p2 = $imm8, $r3">;
    def _NE_AND_IMM      : FmtA8<0xC, x2_imm, 1, 1, pfx # ".ne.and $p1, $p2 = $imm8, $r3">;
  }

  let IsDualComplementCompare = 1 in {
    def _LTU_IMM         : FmtA8<0xD, x2_imm, 0, 0, pfx # ".ltu $p1, $p2 = $imm8, $r3">;
    let IsUncondPredWriter = 1 in
    def _LTU_UNC_IMM     : FmtA8<0xD, x2_imm, 0, 1, pfx # ".ltu.unc $p1, $p2 = $imm8, $r3">;
  }
  let ParallelCmpKind = 2 in { // ParCmpOr
    def _EQ_OR_IMM       : FmtA8<0xD, x2_imm, 1, 0, pfx # ".eq.or $p1, $p2 = $imm8, $r3">;
    def _NE_OR_IMM       : FmtA8<0xD, x2_imm, 1, 1, pfx # ".ne.or $p1, $p2 = $imm8, $r3">;
  }

  let IsDualComplementCompare = 1 in {
    def _EQ_IMM          : FmtA8<0xE, x2_imm, 0, 0, pfx # ".eq $p1, $p2 = $imm8, $r3">;
    let IsUncondPredWriter = 1 in
    def _EQ_UNC_IMM      : FmtA8<0xE, x2_imm, 0, 1, pfx # ".eq.unc $p1, $p2 = $imm8, $r3">;
  }
  let ParallelCmpKind = 5 in { // ParCmpOrAndCm
    def _EQ_OR_ANDCM_IMM : FmtA8<0xE, x2_imm, 1, 0, pfx # ".eq.or.andcm $p1, $p2 = $imm8, $r3">;
    def _NE_OR_ANDCM_IMM : FmtA8<0xE, x2_imm, 1, 1, pfx # ".ne.or.andcm $p1, $p2 = $imm8, $r3">;
  }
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

// Format A10: Parallel Multimedia Shift and Add (op=8, za=0, x2a=1, zb=1).
def PSHLADD2  : FmtA10<0x4, "pshladd2 $r1 = $r2, $ct2, $r3">;
def PSHRADD2  : FmtA10<0x6, "pshradd2 $r1 = $r2, $ct2, $r3">;

//===----------------------------------------------------------------------===//
// M-Unit Instructions (DecoderNamespace = "M")
//===----------------------------------------------------------------------===//

// Integer Loads (Formats M1, M2, M3) with cache hints none / .nt1 / .nta.
multiclass IA64IntLoadHint<bits<6> x6, string mnem, bit isChk = 0,
                           SchedWrite loadWrite = WriteLoad,
                           bits<3> alatKind = 0, bits<2> specKind = 0> {
  let IsCheckLoad = isChk, ALATKind = alatKind, SpecKind = specKind in {
    let SchedRW = [loadWrite] in {
      def ""       : FmtM1<x6, 0b00, mnem # " $r1 = [$r3]">;
      def _NT1     : FmtM1<x6, 0b01, mnem # ".nt1 $r1 = [$r3]">;
      def _NTA     : FmtM1<x6, 0b11, mnem # ".nta $r1 = [$r3]">;
    }

    let SchedRW = [loadWrite, WriteAdr] in {
      def _REG     : FmtM2<x6, 0b00, mnem # " $r1 = [$r3_wb], $r2">;
      def _NT1_REG : FmtM2<x6, 0b01, mnem # ".nt1 $r1 = [$r3_wb], $r2">;
      def _NTA_REG : FmtM2<x6, 0b11, mnem # ".nta $r1 = [$r3_wb], $r2">;

      def _IMM     : FmtM3<x6, 0b00, mnem # " $r1 = [$r3_wb], $imm9">;
      def _NT1_IMM : FmtM3<x6, 0b01, mnem # ".nt1 $r1 = [$r3_wb], $imm9">;
      def _NTA_IMM : FmtM3<x6, 0b11, mnem # ".nta $r1 = [$r3_wb], $imm9">;
    }
  }
}

defm LD1           : IA64IntLoadHint<0x00, "ld1",           0>;
defm LD2           : IA64IntLoadHint<0x01, "ld2",           0>;
defm LD4           : IA64IntLoadHint<0x02, "ld4",           0>;
defm LD8           : IA64IntLoadHint<0x03, "ld8",           0>;
defm LD1_S         : IA64IntLoadHint<0x04, "ld1.s",         0, WriteLoad, 0, 1>;
defm LD2_S         : IA64IntLoadHint<0x05, "ld2.s",         0, WriteLoad, 0, 1>;
defm LD4_S         : IA64IntLoadHint<0x06, "ld4.s",         0, WriteLoad, 0, 1>;
defm LD8_S         : IA64IntLoadHint<0x07, "ld8.s",         0, WriteLoad, 0, 1>;
defm LD1_A         : IA64IntLoadHint<0x08, "ld1.a",         0, WriteLoad, 1, 2>;
defm LD2_A         : IA64IntLoadHint<0x09, "ld2.a",         0, WriteLoad, 1, 2>;
defm LD4_A         : IA64IntLoadHint<0x0A, "ld4.a",         0, WriteLoad, 1, 2>;
defm LD8_A         : IA64IntLoadHint<0x0B, "ld8.a",         0, WriteLoad, 1, 2>;
defm LD1_SA        : IA64IntLoadHint<0x0C, "ld1.sa",        0, WriteLoad, 1, 3>;
defm LD2_SA        : IA64IntLoadHint<0x0D, "ld2.sa",        0, WriteLoad, 1, 3>;
defm LD4_SA        : IA64IntLoadHint<0x0E, "ld4.sa",        0, WriteLoad, 1, 3>;
defm LD8_SA        : IA64IntLoadHint<0x0F, "ld8.sa",        0, WriteLoad, 1, 3>;
defm LD1_BIAS      : IA64IntLoadHint<0x10, "ld1.bias",      0>;
defm LD2_BIAS      : IA64IntLoadHint<0x11, "ld2.bias",      0>;
defm LD4_BIAS      : IA64IntLoadHint<0x12, "ld4.bias",      0>;
defm LD8_BIAS      : IA64IntLoadHint<0x13, "ld8.bias",      0>;
defm LD1_ACQ       : IA64IntLoadHint<0x14, "ld1.acq",       0>;
defm LD2_ACQ       : IA64IntLoadHint<0x15, "ld2.acq",       0>;
defm LD4_ACQ       : IA64IntLoadHint<0x16, "ld4.acq",       0>;
defm LD8_ACQ       : IA64IntLoadHint<0x17, "ld8.acq",       0>;
let Uses = [AR36] in
defm LD8_FILL      : IA64IntLoadHint<0x1B, "ld8.fill",      0, WriteLoadFill>;
defm LD1_C_CLR     : IA64IntLoadHint<0x20, "ld1.c.clr",     1, WriteLoad, 2, 0>;
defm LD2_C_CLR     : IA64IntLoadHint<0x21, "ld2.c.clr",     1, WriteLoad, 2, 0>;
defm LD4_C_CLR     : IA64IntLoadHint<0x22, "ld4.c.clr",     1, WriteLoad, 2, 0>;
defm LD8_C_CLR     : IA64IntLoadHint<0x23, "ld8.c.clr",     1, WriteLoad, 2, 0>;
defm LD1_C_NC      : IA64IntLoadHint<0x24, "ld1.c.nc",      1, WriteLoad, 3, 0>;
defm LD2_C_NC      : IA64IntLoadHint<0x25, "ld2.c.nc",      1, WriteLoad, 3, 0>;
defm LD4_C_NC      : IA64IntLoadHint<0x26, "ld4.c.nc",      1, WriteLoad, 3, 0>;
defm LD8_C_NC      : IA64IntLoadHint<0x27, "ld8.c.nc",      1, WriteLoad, 3, 0>;
defm LD1_C_CLR_ACQ : IA64IntLoadHint<0x28, "ld1.c.clr.acq", 1, WriteLoad, 2, 0>;
defm LD2_C_CLR_ACQ : IA64IntLoadHint<0x29, "ld2.c.clr.acq", 1, WriteLoad, 2, 0>;
defm LD4_C_CLR_ACQ : IA64IntLoadHint<0x2A, "ld4.c.clr.acq", 1, WriteLoad, 2, 0>;
defm LD8_C_CLR_ACQ : IA64IntLoadHint<0x2B, "ld8.c.clr.acq", 1, WriteLoad, 2, 0>;

// ELF linker-relaxable GOT load `ld8.mov r1 = [r3], sym` (encodes identically
// to ld8 M1 plus an R_IA_64_LDXMOV fixup; skipped by disassembler).
let isAsmParserOnly = 1, mayLoad = 1, SlotClass = 2, SchedRW = [WriteLoad] in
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
let Uses = [AR36], Defs = [AR36] in
defm ST8_SPILL : IA64IntStoreHint<0x3B, "st8.spill">;

// Floating-Point Loads (Formats M6, M7, M8).
multiclass IA64FPLoadHint<bits<6> x6, string mnem, bit isChk = 0,
                          bits<3> alatKind = 0, bits<2> specKind = 0> {
  let IsCheckLoad = isChk, ALATKind = alatKind, SpecKind = specKind in {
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
defm LDFE_S     : IA64FPLoadHint<0x04, "ldfe.s",     0, 0, 1>;
defm LDF8_S     : IA64FPLoadHint<0x05, "ldf8.s",     0, 0, 1>;
defm LDFS_S     : IA64FPLoadHint<0x06, "ldfs.s",     0, 0, 1>;
defm LDFD_S     : IA64FPLoadHint<0x07, "ldfd.s",     0, 0, 1>;
defm LDFE_A     : IA64FPLoadHint<0x08, "ldfe.a",     0, 1, 2>;
defm LDF8_A     : IA64FPLoadHint<0x09, "ldf8.a",     0, 1, 2>;
defm LDFS_A     : IA64FPLoadHint<0x0A, "ldfs.a",     0, 1, 2>;
defm LDFD_A     : IA64FPLoadHint<0x0B, "ldfd.a",     0, 1, 2>;
defm LDFE_SA    : IA64FPLoadHint<0x0C, "ldfe.sa",    0, 1, 3>;
defm LDF8_SA    : IA64FPLoadHint<0x0D, "ldf8.sa",    0, 1, 3>;
defm LDFS_SA    : IA64FPLoadHint<0x0E, "ldfs.sa",    0, 1, 3>;
defm LDFD_SA    : IA64FPLoadHint<0x0F, "ldfd.sa",    0, 1, 3>;
defm LDF_FILL   : IA64FPLoadHint<0x1B, "ldf.fill",   0>;
defm LDFE_C_CLR : IA64FPLoadHint<0x20, "ldfe.c.clr", 1, 2, 0>;
defm LDF8_C_CLR : IA64FPLoadHint<0x21, "ldf8.c.clr", 1, 2, 0>;
defm LDFS_C_CLR : IA64FPLoadHint<0x22, "ldfs.c.clr", 1, 2, 0>;
defm LDFD_C_CLR : IA64FPLoadHint<0x23, "ldfd.c.clr", 1, 2, 0>;
defm LDFE_C_NC  : IA64FPLoadHint<0x24, "ldfe.c.nc",  1, 3, 0>;
defm LDF8_C_NC  : IA64FPLoadHint<0x25, "ldf8.c.nc",  1, 3, 0>;
defm LDFS_C_NC  : IA64FPLoadHint<0x26, "ldfs.c.nc",  1, 3, 0>;
defm LDFD_C_NC  : IA64FPLoadHint<0x27, "ldfd.c.nc",  1, 3, 0>;

// Floating-Point Load Pairs (Formats M11, M12).
multiclass IA64FPLoadPairHint<bits<6> x6, string mnem, string incStr,
                              bit isChk = 0,
                              bits<3> alatKind = 0, bits<2> specKind = 0> {
  let IsCheckLoad = isChk, ALATKind = alatKind, SpecKind = specKind in {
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
defm LDFP8_S     : IA64FPLoadPairHint<0x05, "ldfp8.s",     "16", 0, 0, 1>;
defm LDFPS_S     : IA64FPLoadPairHint<0x06, "ldfps.s",     "8",  0, 0, 1>;
defm LDFPD_S     : IA64FPLoadPairHint<0x07, "ldfpd.s",     "16", 0, 0, 1>;
defm LDFP8_A     : IA64FPLoadPairHint<0x09, "ldfp8.a",     "16", 0, 1, 2>;
defm LDFPS_A     : IA64FPLoadPairHint<0x0A, "ldfps.a",     "8",  0, 1, 2>;
defm LDFPD_A     : IA64FPLoadPairHint<0x0B, "ldfpd.a",     "16", 0, 1, 2>;
defm LDFP8_SA    : IA64FPLoadPairHint<0x0D, "ldfp8.sa",    "16", 0, 1, 3>;
defm LDFPS_SA    : IA64FPLoadPairHint<0x0E, "ldfps.sa",    "8",  0, 1, 3>;
defm LDFPD_SA    : IA64FPLoadPairHint<0x0F, "ldfpd.sa",    "16", 0, 1, 3>;
defm LDFP8_C_CLR : IA64FPLoadPairHint<0x21, "ldfp8.c.clr", "16", 1, 2, 0>;
defm LDFPS_C_CLR : IA64FPLoadPairHint<0x22, "ldfps.c.clr", "8",  1, 2, 0>;
defm LDFPD_C_CLR : IA64FPLoadPairHint<0x23, "ldfpd.c.clr", "16", 1, 2, 0>;
defm LDFP8_C_NC  : IA64FPLoadPairHint<0x25, "ldfp8.c.nc",  "16", 1, 3, 0>;
defm LDFPS_C_NC  : IA64FPLoadPairHint<0x26, "ldfps.c.nc",  "8",  1, 3, 0>;
defm LDFPD_C_NC  : IA64FPLoadPairHint<0x27, "ldfpd.c.nc",  "16", 1, 3, 0>;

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

// Line Prefetch (Formats M13, M14, M15) including Rev. 2.3 data hints .d4..d7
// and counted prefetch lfetch.count.
multiclass IA64LFetchHint<bits<6> x6, string mnem> {
  def ""       : FmtM13<x6, 0b00, mnem # " [$r3]", 0>;
  def _NT1     : FmtM13<x6, 0b01, mnem # ".nt1 [$r3]", 0>;
  def _NT2     : FmtM13<x6, 0b10, mnem # ".nt2 [$r3]", 0>;
  def _NTA     : FmtM13<x6, 0b11, mnem # ".nta [$r3]", 0>;
  def _D4      : FmtM13<x6, 0b00, mnem # ".d4 [$r3]", 1>;
  def _D5      : FmtM13<x6, 0b01, mnem # ".d5 [$r3]", 1>;
  def _D6      : FmtM13<x6, 0b10, mnem # ".d6 [$r3]", 1>;
  def _D7      : FmtM13<x6, 0b11, mnem # ".d7 [$r3]", 1>;

  def _REG     : FmtM14<x6, 0b00, mnem # " [$r3_wb], $r2", 0>;
  def _NT1_REG : FmtM14<x6, 0b01, mnem # ".nt1 [$r3_wb], $r2", 0>;
  def _NT2_REG : FmtM14<x6, 0b10, mnem # ".nt2 [$r3_wb], $r2", 0>;
  def _NTA_REG : FmtM14<x6, 0b11, mnem # ".nta [$r3_wb], $r2", 0>;
  def _D4_REG  : FmtM14<x6, 0b00, mnem # ".d4 [$r3_wb], $r2", 1>;
  def _D5_REG  : FmtM14<x6, 0b01, mnem # ".d5 [$r3_wb], $r2", 1>;
  def _D6_REG  : FmtM14<x6, 0b10, mnem # ".d6 [$r3_wb], $r2", 1>;
  def _D7_REG  : FmtM14<x6, 0b11, mnem # ".d7 [$r3_wb], $r2", 1>;

  def _IMM     : FmtM15<x6, 0b00, mnem # " [$r3_wb], $imm9", 0>;
  def _NT1_IMM : FmtM15<x6, 0b01, mnem # ".nt1 [$r3_wb], $imm9", 0>;
  def _NT2_IMM : FmtM15<x6, 0b10, mnem # ".nt2 [$r3_wb], $imm9", 0>;
  def _NTA_IMM : FmtM15<x6, 0b11, mnem # ".nta [$r3_wb], $imm9", 0>;
  def _D4_IMM  : FmtM15<x6, 0b00, mnem # ".d4 [$r3_wb], $imm9", 1>;
  def _D5_IMM  : FmtM15<x6, 0b01, mnem # ".d5 [$r3_wb], $imm9", 1>;
  def _D6_IMM  : FmtM15<x6, 0b10, mnem # ".d6 [$r3_wb], $imm9", 1>;
  def _D7_IMM  : FmtM15<x6, 0b11, mnem # ".d7 [$r3_wb], $imm9", 1>;

  // .d0..d3 data-hint aliases for none/.nt1/.nt2/.nta.
  def : InstAlias<mnem # ".d0 [$r3]", (!cast<Instruction>(NAME) GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".d1 [$r3]", (!cast<Instruction>(NAME # "_NT1") GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".d2 [$r3]", (!cast<Instruction>(NAME # "_NT2") GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".d3 [$r3]", (!cast<Instruction>(NAME # "_NTA") GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".d0 [$r3], $r2", (!cast<Instruction>(NAME # "_REG") GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".d1 [$r3], $r2", (!cast<Instruction>(NAME # "_NT1_REG") GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".d2 [$r3], $r2", (!cast<Instruction>(NAME # "_NT2_REG") GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".d3 [$r3], $r2", (!cast<Instruction>(NAME # "_NTA_REG") GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".d0 [$r3], $imm9", (!cast<Instruction>(NAME # "_IMM") GR:$r3, simm9:$imm9, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".d1 [$r3], $imm9", (!cast<Instruction>(NAME # "_NT1_IMM") GR:$r3, simm9:$imm9, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".d2 [$r3], $imm9", (!cast<Instruction>(NAME # "_NT2_IMM") GR:$r3, simm9:$imm9, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".d3 [$r3], $imm9", (!cast<Instruction>(NAME # "_NTA_IMM") GR:$r3, simm9:$imm9, (qp_op P0)), 0>;
}

defm LFETCH            : IA64LFetchHint<0x2C, "lfetch">;
defm LFETCH_EXCL       : IA64LFetchHint<0x2D, "lfetch.excl">;
defm LFETCH_FAULT      : IA64LFetchHint<0x2E, "lfetch.fault">;
defm LFETCH_FAULT_EXCL : IA64LFetchHint<0x2F, "lfetch.fault.excl">;

def LFETCH_COUNT     : FmtM13_Count<0b00, 0, "lfetch.count [$r3], $count6, $stride5">;
def LFETCH_COUNT_NT1 : FmtM13_Count<0b01, 0, "lfetch.count.nt1 [$r3], $count6, $stride5">;
def LFETCH_COUNT_NT2 : FmtM13_Count<0b10, 0, "lfetch.count.nt2 [$r3], $count6, $stride5">;
def LFETCH_COUNT_NTA : FmtM13_Count<0b11, 0, "lfetch.count.nta [$r3], $count6, $stride5">;
def LFETCH_COUNT_D4  : FmtM13_Count<0b00, 1, "lfetch.count.d4 [$r3], $count6, $stride5">;
def LFETCH_COUNT_D5  : FmtM13_Count<0b01, 1, "lfetch.count.d5 [$r3], $count6, $stride5">;
def LFETCH_COUNT_D6  : FmtM13_Count<0b10, 1, "lfetch.count.d6 [$r3], $count6, $stride5">;
def LFETCH_COUNT_D7  : FmtM13_Count<0b11, 1, "lfetch.count.d7 [$r3], $count6, $stride5">;

def : InstAlias<"lfetch.count.d0 [$r3], $count6, $stride5",
                (LFETCH_COUNT GR:$r3, len6:$count6, lfetch_stride:$stride5, (qp_op P0)), 0>;
def : InstAlias<"lfetch.count.d1 [$r3], $count6, $stride5",
                (LFETCH_COUNT_NT1 GR:$r3, len6:$count6, lfetch_stride:$stride5, (qp_op P0)), 0>;
def : InstAlias<"lfetch.count.d2 [$r3], $count6, $stride5",
                (LFETCH_COUNT_NT2 GR:$r3, len6:$count6, lfetch_stride:$stride5, (qp_op P0)), 0>;
def : InstAlias<"lfetch.count.d3 [$r3], $count6, $stride5",
                (LFETCH_COUNT_NTA GR:$r3, len6:$count6, lfetch_stride:$stride5, (qp_op P0)), 0>;

// Semaphores & Atomic Operations (Formats M16, M17).
multiclass IA64CmpXchgHint<bits<6> x6, string mnem> {
  let Uses = [AR32] in {
    def ""   : FmtM16<x6, 0b00, mnem # " $r1 = [$r3], $r2, ar.ccv">;
    def _NT1 : FmtM16<x6, 0b01, mnem # ".nt1 $r1 = [$r3], $r2, ar.ccv">;
    def _NTA : FmtM16<x6, 0b11, mnem # ".nta $r1 = [$r3], $r2, ar.ccv">;
  }
  def : InstAlias<mnem # " $r1 = [$r3], $r2",
                  (!cast<Instruction>(NAME) GR:$r1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".nt1 $r1 = [$r3], $r2",
                  (!cast<Instruction>(NAME # "_NT1") GR:$r1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".nta $r1 = [$r3], $r2",
                  (!cast<Instruction>(NAME # "_NTA") GR:$r1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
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

// 16-Byte Atomic Memory Operations (Rev. 2.1+).
// Intentionally unpredicated on HasCmp8Xchg16 so Windows IA-64 code compiling
// with the default Itanium 2 target can emit cmp8xchg16 after runtime CPUID4
// feature checks.
multiclass IA64Cmp8Xchg16Hint<bits<6> x6, string mnem> {
  let Uses = [AR25, AR32] in {
    def ""   : FmtM16<x6, 0b00, mnem # " $r1 = [$r3], $r2, ar.csd, ar.ccv">;
    def _NT1 : FmtM16<x6, 0b01, mnem # ".nt1 $r1 = [$r3], $r2, ar.csd, ar.ccv">;
    def _NTA : FmtM16<x6, 0b11, mnem # ".nta $r1 = [$r3], $r2, ar.csd, ar.ccv">;
  }
  def : InstAlias<mnem # " $r1 = [$r3], $r2",
                  (!cast<Instruction>(NAME) GR:$r1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".nt1 $r1 = [$r3], $r2",
                  (!cast<Instruction>(NAME # "_NT1") GR:$r1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".nta $r1 = [$r3], $r2",
                  (!cast<Instruction>(NAME # "_NTA") GR:$r1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # " $r1 = [$r3], $r2, ar.ccv",
                  (!cast<Instruction>(NAME) GR:$r1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".nt1 $r1 = [$r3], $r2, ar.ccv",
                  (!cast<Instruction>(NAME # "_NT1") GR:$r1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".nta $r1 = [$r3], $r2, ar.ccv",
                  (!cast<Instruction>(NAME # "_NTA") GR:$r1, GR:$r3, GR:$r2, (qp_op P0)), 0>;
}

defm CMP8XCHG16_ACQ : IA64Cmp8Xchg16Hint<0x20, "cmp8xchg16.acq">;
defm CMP8XCHG16_REL : IA64Cmp8Xchg16Hint<0x24, "cmp8xchg16.rel">;

class FmtM1_16<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3), asmstr, UnitM, "M"> {
  bits<7> r1;
  bits<7> r3;
  let Inst{40-37} = 0b0100;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b1;
  let Inst{26-20} = r3;
  let Inst{19-13} = 0b0000000;
  let Inst{12-6}  = r1;
  let Defs = [AR25];
  let mayLoad = 1;
  let SlotClass = 2; // SlotM0M1
  let SchedRW = [WriteAtomic];
}

multiclass IA64Ld16Hint<bits<6> x6, string mnem> {
  def ""   : FmtM1_16<x6, 0b00, mnem # " $r1, ar.csd = [$r3]">;
  def _NT1 : FmtM1_16<x6, 0b01, mnem # ".nt1 $r1, ar.csd = [$r3]">;
  def _NTA : FmtM1_16<x6, 0b11, mnem # ".nta $r1, ar.csd = [$r3]">;
  def : InstAlias<mnem # " $r1 = [$r3]",
                  (!cast<Instruction>(NAME) GR:$r1, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".nt1 $r1 = [$r3]",
                  (!cast<Instruction>(NAME # "_NT1") GR:$r1, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".nta $r1 = [$r3]",
                  (!cast<Instruction>(NAME # "_NTA") GR:$r1, GR:$r3, (qp_op P0)), 0>;
}

defm LD16     : IA64Ld16Hint<0x28, "ld16">;
defm LD16_ACQ : IA64Ld16Hint<0x2C, "ld16.acq">;

class FmtM4_16<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs), (ins GR:$r3, GR:$r2), asmstr, UnitM, "M"> {
  bits<7> r2;
  bits<7> r3;
  let Inst{40-37} = 0b0100;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b1;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = 0b0000000;
  let Uses = [AR25];
  let mayStore = 1;
  let ALATKind = 6; // ALAT_Store
  let SchedRW = [WriteStore];
}

multiclass IA64St16Hint<bits<6> x6, string mnem> {
  def ""   : FmtM4_16<x6, 0b00, mnem # " [$r3] = $r2, ar.csd">;
  def _NTA : FmtM4_16<x6, 0b11, mnem # ".nta [$r3] = $r2, ar.csd">;
  def : InstAlias<mnem # " [$r3] = $r2",
                  (!cast<Instruction>(NAME) GR:$r3, GR:$r2, (qp_op P0)), 0>;
  def : InstAlias<mnem # ".nta [$r3] = $r2",
                  (!cast<Instruction>(NAME # "_NTA") GR:$r3, GR:$r2, (qp_op P0)), 0>;
}

defm ST16     : IA64St16Hint<0x30, "st16">;
defm ST16_REL : IA64St16Hint<0x34, "st16.rel">;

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
let ALATKind = 3, CheckKind = 3 in // ALAT_CheckNC, Check_ChkAM
def CHK_A_NC_R   : FmtM22<0b100, GR, "chk.a.nc $r1, $target25">;
let ALATKind = 2, CheckKind = 3 in // ALAT_CheckClear, Check_ChkAM
def CHK_A_CLR_R  : FmtM22<0b101, GR, "chk.a.clr $r1, $target25">;
let ALATKind = 3, CheckKind = 4 in // ALAT_CheckNC, Check_ChkAF
def CHK_A_NC_F   : FmtM22<0b110, FR, "chk.a.nc $r1, $target25">;
let ALATKind = 2, CheckKind = 4 in // ALAT_CheckClear, Check_ChkAF
def CHK_A_CLR_F  : FmtM22<0b111, FR, "chk.a.clr $r1, $target25">;

// Serialization, Memory Ordering, ALAT & RSE Management (Formats M24..M28).
let mayLoad = 1, mayStore = 1 in {
  let ALATKind = 4 in // ALAT_InvalAll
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

  def FC         : FmtM28<0x30, "fc $r3", 0>;
  def FC_I       : FmtM28<0x30, "fc.i $r3", 1>;
  let PlaceLast = 1 in
  def PTC_E      : FmtM28<0x34, "ptc.e $r3", 0>;
}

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

let mayLoad = 1, mayStore = 1, hasSideEffects = 1 in {
  def ITC_D  : FmtM41<0x2E, "itc.d $r2">;
  def ITC_I  : FmtM41<0x2F, "itc.i $r2">;
  let PlaceLast = 1 in {
    def PTC_L  : FmtM45<0x09, "ptc.l $r3, $r2">;
    def PTC_G  : FmtM45<0x0A, "ptc.g $r3, $r2">;
    def PTC_GA : FmtM45<0x0B, "ptc.ga $r3, $r2">;
    def PTR_D  : FmtM45<0x0C, "ptr.d $r3, $r2">;
    def PTR_I  : FmtM45<0x0D, "ptr.i $r3, $r2">;
  }
}

// Move to Indirect Register & Translation Register Insert (Format M42).
// Intel SDM Vol. 3 Table 4-45: op=1, x3=0, x6 in 0x00..0x06, 0x0E..0x0F.
// Writes to rr/dbr/ibr/pkr require a stop bit before srlz.{d,i}; itr.{d,i}
// must be the last instruction in an instruction group.
let PlaceStopAfter = 1 in {
  def MOV_TO_RR  : FmtM42<0x00, "mov rr[$r3] = $r2">;
  def MOV_TO_DBR : FmtM42<0x01, "mov dbr[$r3] = $r2">;
  def MOV_TO_IBR : FmtM42<0x02, "mov ibr[$r3] = $r2">;
  def MOV_TO_PKR : FmtM42<0x03, "mov pkr[$r3] = $r2">;
}
def MOV_TO_PMC : FmtM42<0x04, "mov pmc[$r3] = $r2">;
def MOV_TO_PMD : FmtM42<0x05, "mov pmd[$r3] = $r2">;
def MOV_TO_MSR : FmtM42<0x06, "mov msr[$r3] = $r2">;
let PlaceLast = 1, mayLoad = 1, mayStore = 1, hasSideEffects = 1 in {
  def ITR_D      : FmtM42<0x0E, "itr.d dtr[$r3] = $r2">;
  def ITR_I      : FmtM42<0x0F, "itr.i itr[$r3] = $r2">;
}

// Move from Indirect Register (Format M43).
// Intel SDM Vol. 3 Table 4-45: op=1, x3=0, x6 in 0x10..0x17 (and 0x20 dahr).
def MOV_FROM_RR    : FmtM43<0x10, "mov $r1 = rr[$r3]">;
def MOV_FROM_DBR   : FmtM43<0x11, "mov $r1 = dbr[$r3]">;
def MOV_FROM_IBR   : FmtM43<0x12, "mov $r1 = ibr[$r3]">;
def MOV_FROM_PKR   : FmtM43<0x13, "mov $r1 = pkr[$r3]">;
def MOV_FROM_PMC   : FmtM43<0x14, "mov $r1 = pmc[$r3]">;
def MOV_FROM_PMD   : FmtM43<0x15, "mov $r1 = pmd[$r3]">;
def MOV_FROM_MSR   : FmtM43<0x16, "mov $r1 = msr[$r3]">;
def MOV_FROM_CPUID : FmtM43<0x17, "mov $r1 = cpuid[$r3]">;
def MOV_FROM_DAHR  : FmtM43<0x20, "mov $r1 = dahr[$r3]">;

// Translation Access (Format M46).
// Intel SDM Vol. 3 Table 4-45: op=1, x3=0, x6 in {0x1A, 0x1B, 0x1E, 0x1F}.
let mayLoad = 1, mayStore = 1, hasSideEffects = 1 in {
  def THASH : FmtM46<0x1A, "thash $r1 = $r3">;
  def TTAG  : FmtM46<0x1B, "ttag $r1 = $r3">;
  def TPA   : FmtM46<0x1E, "tpa $r1 = $r3">;
  def TAK   : FmtM46<0x1F, "tak $r1 = $r3">;
}

// M-Unit Break, NOP, Hint (Formats M37, M48).
let isTrap = 1, hasSideEffects = 1, IsPredicableTS = 0, SchedRW = [WriteSys] in
def BREAK_M : FmtM37<0x0, 0, "break.m $imm21">;
let IsNopOrHint = 1, IsPredicableTS = 0 in
def NOP_M   : FmtM37<0x1, 0, "nop.m $imm21">;
let hasSideEffects = 1, mayLoad = 1, mayStore = 1, IsNopOrHint = 1,
    IsPredicableTS = 0 in
def HINT_M  : FmtM37<0x1, 1, "hint.m $imm21">;

//===----------------------------------------------------------------------===//
// I-Unit Instructions (DecoderNamespace = "I")
//===----------------------------------------------------------------------===//

// Variable Register Shifts & Parallel Multimedia Shifts/Permutes (op=7).
// FmtI_Op7_RR<za, x2a, zb, x2c[31:30], x2b[29:28]>
def SHR_U     : FmtI_Op7_RR<1, 0b00, 1, 0b00, 0b00, "shr.u $r1 = $r3, $r2">;
def SHR       : FmtI_Op7_RR<1, 0b00, 1, 0b00, 0b10, "shr $r1 = $r3, $r2">;
def SHL       : FmtI_Op7_RR<1, 0b00, 1, 0b01, 0b00, "shl $r1 = $r2, $r3">;

let SchedRW = [WriteMMI, ReadMM, ReadMM] in {
  def PSHR2_U   : FmtI_Op7_RR<0, 0b00, 1, 0b00, 0b00, "pshr2.u $r1 = $r3, $r2">;
  def PSHR2     : FmtI_Op7_RR<0, 0b00, 1, 0b00, 0b10, "pshr2 $r1 = $r3, $r2">;
  def PSHL2     : FmtI_Op7_RR<0, 0b00, 1, 0b01, 0b00, "pshl2 $r1 = $r2, $r3">;
  def PSHR4_U   : FmtI_Op7_RR<1, 0b00, 0, 0b00, 0b00, "pshr4.u $r1 = $r3, $r2">;
  def PSHR4     : FmtI_Op7_RR<1, 0b00, 0, 0b00, 0b10, "pshr4 $r1 = $r3, $r2">;
  def PSHL4     : FmtI_Op7_RR<1, 0b00, 0, 0b01, 0b00, "pshl4 $r1 = $r2, $r3">;
}

// Fixed-count Parallel Multimedia Shifts (Formats I6, I8).
def PSHR2_U_IMM : FmtI6<0, 1, 0b01, "pshr2.u $r1 = $r3, $count5">;
def PSHR2_IMM   : FmtI6<0, 1, 0b11, "pshr2 $r1 = $r3, $count5">;
def PSHR4_U_IMM : FmtI6<1, 0, 0b01, "pshr4.u $r1 = $r3, $count5">;
def PSHR4_IMM   : FmtI6<1, 0, 0b11, "pshr4 $r1 = $r3, $count5">;
def PSHL2_IMM   : FmtI8<0, 1, "pshl2 $r1 = $r2, $count5">;
def PSHL4_IMM   : FmtI8<1, 0, "pshl4 $r1 = $r2, $count5">;

let SchedRW = [WriteMMI, ReadMM, ReadMM] in {
  def PMIN1_U   : FmtI_Op7_RR<0, 0b10, 0, 0b00, 0b01, "pmin1.u $r1 = $r2, $r3">;
  def PMAX1_U   : FmtI_Op7_RR<0, 0b10, 0, 0b01, 0b01, "pmax1.u $r1 = $r2, $r3">;
  def PSAD1     : FmtI_Op7_RR<0, 0b10, 0, 0b10, 0b11, "psad1 $r1 = $r2, $r3">;
  def PMIN2     : FmtI_Op7_RR<0, 0b10, 1, 0b00, 0b11, "pmin2 $r1 = $r2, $r3">;
  def PMAX2     : FmtI_Op7_RR<0, 0b10, 1, 0b01, 0b11, "pmax2 $r1 = $r2, $r3">;
}

def POPCNT    : FmtI9<"popcnt $r1 = $r3", 0b10>;
def CLZ       : FmtI9<"clz $r1 = $r3",    0b11>;

let SchedRW = [WriteMul, ReadMM, ReadMM] in {
  def MPY4    : FmtI_Op7_RR<1, 0b00, 0, 0b10, 0b01, "mpy4 $r1 = $r2, $r3">;
  def MPYSHL4 : FmtI_Op7_RR<1, 0b00, 0, 0b10, 0b11, "mpyshl4 $r1 = $r2, $r3">;
}

let SchedRW = [WriteMMI, ReadMM, ReadMM] in {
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
}

let isCommutable = 1, SlotClass = 3, Itinerary = IIC_I0,
    SchedRW = [WriteMul, ReadMM, ReadMM] in {
  def PMPY2_R    : FmtI_Op7_RR<0, 0b10, 1, 0b11, 0b01, "pmpy2.r $r1 = $r2, $r3">;
  def PMPY2_L    : FmtI_Op7_RR<0, 0b10, 1, 0b11, 0b11, "pmpy2.l $r1 = $r2, $r3">;
}
let isCommutable = 1 in {
  def PMPYSHR2_U : FmtI1<0b01, "pmpyshr2.u $r1 = $r2, $r3, $ct2">;
  def PMPYSHR2   : FmtI1<0b11, "pmpyshr2 $r1 = $r2, $r3, $ct2">;
}

def MUX1      : FmtI3<"mux1 $r1 = $r2, $mbt4">;
def MUX2      : FmtI4<"mux2 $r1 = $r2, $mht8">;

// Shift Right Pair, Extract, Deposit (Formats I10..I15).
def SHRP      : FmtI10<"shrp $r1 = $r2, $r3, $count6">;
def EXTR_U    : FmtI11<0, "extr.u $r1 = $r3, $pos6, $len6">;
def EXTR      : FmtI11<1, "extr $r1 = $r3, $pos6, $len6">;
def DEP_Z     : FmtI12<"dep.z $r1 = $r2, $pos6, $len6">;
let isMoveImm = 1, isReMaterializable = 1, isAsCheapAsAMove = 1 in
def DEP_Z_IMM : FmtI13<"dep.z $r1 = $imm8, $pos6, $len6">;
def DEP_IMM1  : FmtI14<"dep $r1 = $imm1, $r3, $pos6, $len6">;
def DEP       : FmtI15<"dep $r1 = $r2, $r3, $pos6, $len4">;

// Test Bit & Test NaT & Test Feature (Formats I16, I17, I30).
// SDM Vol. 3 Table 4-23: .and has tb=1, ta=0; .or has tb=0, ta=1.
let IsDualComplementCompare = 1 in {
  def TBIT_Z          : FmtI16<0, 0, 0, "tbit.z $p1, $p2 = $r3, $pos6">;
  let IsUncondPredWriter = 1 in
  def TBIT_Z_UNC      : FmtI16<0, 0, 1, "tbit.z.unc $p1, $p2 = $r3, $pos6">;
}
let ParallelCmpKind = 1 in {
  def TBIT_Z_AND      : FmtI16<1, 0, 0, "tbit.z.and $p1, $p2 = $r3, $pos6">;
  def TBIT_NZ_AND     : FmtI16<1, 0, 1, "tbit.nz.and $p1, $p2 = $r3, $pos6">;
}
let ParallelCmpKind = 2 in {
  def TBIT_Z_OR       : FmtI16<0, 1, 0, "tbit.z.or $p1, $p2 = $r3, $pos6">;
  def TBIT_NZ_OR      : FmtI16<0, 1, 1, "tbit.nz.or $p1, $p2 = $r3, $pos6">;
}
let ParallelCmpKind = 5 in {
  def TBIT_Z_OR_ANDCM : FmtI16<1, 1, 0, "tbit.z.or.andcm $p1, $p2 = $r3, $pos6">;
  def TBIT_NZ_OR_ANDCM: FmtI16<1, 1, 1, "tbit.nz.or.andcm $p1, $p2 = $r3, $pos6">;
}

let IsDualComplementCompare = 1 in {
  def TNAT_Z          : FmtI17<0, 0, 0, "tnat.z $p1, $p2 = $r3">;
  let IsUncondPredWriter = 1 in
  def TNAT_Z_UNC      : FmtI17<0, 0, 1, "tnat.z.unc $p1, $p2 = $r3">;
}
let ParallelCmpKind = 1 in {
  def TNAT_Z_AND      : FmtI17<1, 0, 0, "tnat.z.and $p1, $p2 = $r3">;
  def TNAT_NZ_AND     : FmtI17<1, 0, 1, "tnat.nz.and $p1, $p2 = $r3">;
}
let ParallelCmpKind = 2 in {
  def TNAT_Z_OR       : FmtI17<0, 1, 0, "tnat.z.or $p1, $p2 = $r3">;
  def TNAT_NZ_OR      : FmtI17<0, 1, 1, "tnat.nz.or $p1, $p2 = $r3">;
}
let ParallelCmpKind = 5 in {
  def TNAT_Z_OR_ANDCM : FmtI17<1, 1, 0, "tnat.z.or.andcm $p1, $p2 = $r3">;
  def TNAT_NZ_OR_ANDCM: FmtI17<1, 1, 1, "tnat.nz.or.andcm $p1, $p2 = $r3">;
}

let IsDualComplementCompare = 1 in {
  def TF_Z          : FmtI30<0, 0, 0, "tf.z $p1, $p2 = $imm5">;
  let IsUncondPredWriter = 1 in
  def TF_Z_UNC      : FmtI30<0, 0, 1, "tf.z.unc $p1, $p2 = $imm5">;
}
let ParallelCmpKind = 1 in {
  def TF_Z_AND      : FmtI30<1, 0, 0, "tf.z.and $p1, $p2 = $imm5">;
  def TF_NZ_AND     : FmtI30<1, 0, 1, "tf.nz.and $p1, $p2 = $imm5">;
}
let ParallelCmpKind = 2 in {
  def TF_Z_OR       : FmtI30<0, 1, 0, "tf.z.or $p1, $p2 = $imm5">;
  def TF_NZ_OR      : FmtI30<0, 1, 1, "tf.nz.or $p1, $p2 = $imm5">;
}
let ParallelCmpKind = 5 in {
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
let SchedRW = [WriteShiftVar] in {
  def CZX1_L : FmtI29<0x18, "czx1.l $r1 = $r3">;
  def CZX2_L : FmtI29<0x19, "czx2.l $r1 = $r3">;
  def CZX1_R : FmtI29<0x1C, "czx1.r $r1 = $r3">;
  def CZX2_R : FmtI29<0x1D, "czx2.r $r1 = $r3">;
}

// I-Unit Break, NOP, Hint (Formats I18, I19).
let isTrap = 1, hasSideEffects = 1, IsPredicableTS = 0, SchedRW = [WriteSysI] in
def BREAK_I : FmtI18<0x00, 0, "break.i $imm21">;
let IsNopOrHint = 1, IsPredicableTS = 0 in {
  def NOP_I   : FmtI18<0x01, 0, "nop.i $imm21">;
  def HINT_I  : FmtI18<0x01, 1, "hint.i $imm21">;
}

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
let SchedRW = [WriteFPMisc] in
def FSELECT : FmtF2<0, 0b00, "fselect $f1 = $f3, $f4, $f2">;
let isCommutable = 1 in {
  def XMA_L   : FmtF2<1, 0b00, "xma.l $f1 = $f3, $f4, $f2">;
  def XMA_HU  : FmtF2<1, 0b10, "xma.hu $f1 = $f3, $f4, $f2">;
  def XMA_H   : FmtF2<1, 0b11, "xma.h $f1 = $f3, $f4, $f2">;
}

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

// Format F6/F7: Scalar & Parallel Reciprocal / Reciprocal Sqrt Approximations.
multiclass IA64FrcpaSF<bits<4> op, string mnem> {
  def _S0 : FmtF6<0b00, mnem # ".s0 $f1, $p2 = $f2, $f3", op>;
  def _S1 : FmtF6<0b01, mnem # ".s1 $f1, $p2 = $f2, $f3", op>;
  def _S2 : FmtF6<0b10, mnem # ".s2 $f1, $p2 = $f2, $f3", op>;
  def _S3 : FmtF6<0b11, mnem # ".s3 $f1, $p2 = $f2, $f3", op>;
}
defm FRCPA  : IA64FrcpaSF<0b0000, "frcpa">;
defm FPRCPA : IA64FrcpaSF<0b0001, "fprcpa">;

multiclass IA64FrsqrtaSF<bits<4> op, string mnem> {
  def _S0 : FmtF7<0b00, mnem # ".s0 $f1, $p2 = $f3", op>;
  def _S1 : FmtF7<0b01, mnem # ".s1 $f1, $p2 = $f3", op>;
  def _S2 : FmtF7<0b10, mnem # ".s2 $f1, $p2 = $f3", op>;
  def _S3 : FmtF7<0b11, mnem # ".s3 $f1, $p2 = $f3", op>;
}
defm FRSQRTA  : IA64FrsqrtaSF<0b0000, "frsqrta">;
defm FPRSQRTA : IA64FrsqrtaSF<0b0001, "fprsqrta">;

// Format F8: Scalar & Parallel FP Min/Max and Parallel FP Compare.
multiclass IA64FMinMaxSF<bits<6> x6, string mnem, bits<4> op = 0b0000> {
  def _S0 : FmtF8<0b00, x6, mnem # ".s0 $f1 = $f2, $f3", op>;
  def _S1 : FmtF8<0b01, x6, mnem # ".s1 $f1 = $f2, $f3", op>;
  def _S2 : FmtF8<0b10, x6, mnem # ".s2 $f1 = $f2, $f3", op>;
  def _S3 : FmtF8<0b11, x6, mnem # ".s3 $f1 = $f2, $f3", op>;
}

defm FMIN   : IA64FMinMaxSF<0x14, "fmin",   0b0000>;
defm FMAX   : IA64FMinMaxSF<0x15, "fmax",   0b0000>;
defm FAMIN  : IA64FMinMaxSF<0x16, "famin",  0b0000>;
defm FAMAX  : IA64FMinMaxSF<0x17, "famax",  0b0000>;

defm FPMIN  : IA64FMinMaxSF<0x14, "fpmin",  0b0001>;
defm FPMAX  : IA64FMinMaxSF<0x15, "fpmax",  0b0001>;
defm FPAMIN : IA64FMinMaxSF<0x16, "fpamin", 0b0001>;
defm FPAMAX : IA64FMinMaxSF<0x17, "fpamax", 0b0001>;

defm FPCMP_EQ    : IA64FMinMaxSF<0x30, "fpcmp.eq",    0b0001>;
defm FPCMP_LT    : IA64FMinMaxSF<0x31, "fpcmp.lt",    0b0001>;
defm FPCMP_LE    : IA64FMinMaxSF<0x32, "fpcmp.le",    0b0001>;
defm FPCMP_UNORD : IA64FMinMaxSF<0x33, "fpcmp.unord", 0b0001>;
defm FPCMP_NEQ   : IA64FMinMaxSF<0x34, "fpcmp.neq",   0b0001>;
defm FPCMP_NLT   : IA64FMinMaxSF<0x35, "fpcmp.nlt",   0b0001>;
defm FPCMP_NLE   : IA64FMinMaxSF<0x36, "fpcmp.nle",   0b0001>;
defm FPCMP_ORD   : IA64FMinMaxSF<0x37, "fpcmp.ord",   0b0001>;

// Format F9: FP Merge (scalar & parallel), Pack, Logical, Swap, Mix, Sign-Extend.
def FMERGE_S   : FmtF9<0x10, "fmerge.s $f1 = $f2, $f3",   0b0000>;
let isReMaterializable = 1, isAsCheapAsAMove = 1 in
def FMERGE_NS  : FmtF9<0x11, "fmerge.ns $f1 = $f2, $f3",  0b0000>;
def FMERGE_SE  : FmtF9<0x12, "fmerge.se $f1 = $f2, $f3",  0b0000>;
def FPMERGE_S  : FmtF9<0x10, "fpmerge.s $f1 = $f2, $f3",  0b0001>;
def FPMERGE_NS : FmtF9<0x11, "fpmerge.ns $f1 = $f2, $f3", 0b0001>;
def FPMERGE_SE : FmtF9<0x12, "fpmerge.se $f1 = $f2, $f3", 0b0001>;
def FPACK      : FmtF9<0x28, "fpack $f1 = $f2, $f3">;
def FAND       : FmtF9<0x2C, "fand $f1 = $f2, $f3">;
def FANDCM     : FmtF9<0x2D, "fandcm $f1 = $f2, $f3">;
def FOR        : FmtF9<0x2E, "for $f1 = $f2, $f3">;
def FXOR       : FmtF9<0x2F, "fxor $f1 = $f2, $f3">;
def FSWAP      : FmtF9<0x34, "fswap $f1 = $f2, $f3">;
def FSWAP_NL   : FmtF9<0x35, "fswap.nl $f1 = $f2, $f3">;
def FSWAP_NR   : FmtF9<0x36, "fswap.nr $f1 = $f2, $f3">;
def FMIX_LR    : FmtF9<0x39, "fmix.lr $f1 = $f2, $f3">;
def FMIX_R     : FmtF9<0x3A, "fmix.r $f1 = $f2, $f3">;
def FMIX_L     : FmtF9<0x3B, "fmix.l $f1 = $f2, $f3">;
def FSXT_R     : FmtF9<0x3C, "fsxt.r $f1 = $f2, $f3">;
def FSXT_L     : FmtF9<0x3D, "fsxt.l $f1 = $f2, $f3">;

// Format F10/F11: Scalar & Parallel FP <-> Fixed-Point Conversions.
multiclass IA64FCvtSF<bits<6> x6, string mnem, bits<4> op = 0b0000> {
  def _S0 : FmtF10<0b00, x6, mnem # ".s0 $f1 = $f2", op>;
  def _S1 : FmtF10<0b01, x6, mnem # ".s1 $f1 = $f2", op>;
  def _S2 : FmtF10<0b10, x6, mnem # ".s2 $f1 = $f2", op>;
  def _S3 : FmtF10<0b11, x6, mnem # ".s3 $f1 = $f2", op>;
}

defm FCVT_FX         : IA64FCvtSF<0x18, "fcvt.fx",         0b0000>;
defm FCVT_FXU        : IA64FCvtSF<0x19, "fcvt.fxu",        0b0000>;
defm FCVT_FX_TRUNC   : IA64FCvtSF<0x1A, "fcvt.fx.trunc",   0b0000>;
defm FCVT_FXU_TRUNC  : IA64FCvtSF<0x1B, "fcvt.fxu.trunc",  0b0000>;
let IsFPArithFlagWriter = 0, FPSRStatusField = 0, mayRaiseFPException = 0 in
def  FCVT_XF         : FmtF10<0b00, 0x1C, "fcvt.xf $f1 = $f2">;

defm FPCVT_FX        : IA64FCvtSF<0x18, "fpcvt.fx",        0b0001>;
defm FPCVT_FXU       : IA64FCvtSF<0x19, "fpcvt.fxu",       0b0001>;
defm FPCVT_FX_TRUNC  : IA64FCvtSF<0x1A, "fpcvt.fx.trunc",  0b0001>;
defm FPCVT_FXU_TRUNC : IA64FCvtSF<0x1B, "fpcvt.fxu.trunc", 0b0001>;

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
let isTrap = 1, hasSideEffects = 1, IsPredicableTS = 0, SchedRW = [WriteSysF] in
def BREAK_F : FmtF15<0x00, 0, "break.f $imm21">;
let IsNopOrHint = 1, IsPredicableTS = 0 in {
  def NOP_F   : FmtF15<0x01, 0, "nop.f $imm21">;
  def HINT_F  : FmtF15<0x01, 1, "hint.f $imm21">;
}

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

let IsDirectBrCond = 1 in
defm BR_COND     : IA64BrB1All<0b000, "br.cond",  0>;
let IsModSchedBranch = 1 in {
  defm BR_WEXIT    : IA64BrB1All<0b010, "br.wexit", 1>;
  defm BR_WTOP     : IA64BrB1All<0b011, "br.wtop",  1>;
}

let IsCountedBranch = 1, Uses = [AR65], Defs = [AR65] in
defm BR_CLOOP    : IA64BrB2All<0b101, "br.cloop">;
let IsModSchedBranch = 1 in {
  defm BR_CEXIT    : IA64BrB2All<0b110, "br.cexit">;
  defm BR_CTOP     : IA64BrB2All<0b111, "br.ctop">;
}

let Defs = [AR64] in
defm BR_CALL     : IA64BrB3All<"br.call">;

defm BR_COND_IND : IA64BrB4All<0x20, 0b000, "br.cond", 0>;
let Uses = [AR64] in
defm BR_RET      : IA64BrB4All<0x21, 0b100, "br.ret",  1>;
defm BR_IA       : IA64BrB4IAAll<"br.ia">;

let Defs = [AR64] in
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
def VMSW_0      : FmtB8<0x18, "vmsw.0">;
def VMSW_1      : FmtB8<0x19, "vmsw.1">;

// B-Unit Break, NOP, Hint (Format B9).
let isTrap = 1, hasSideEffects = 1, IsPredicableTS = 0, SchedRW = [WriteSysB] in
def BREAK_B : FmtB9<0b0000, 0x00, "break.b $imm21">;
let IsNopOrHint = 1, IsPredicableTS = 0 in {
  def NOP_B   : FmtB9<0b0010, 0x00, "nop.b $imm21">;
  def HINT_B  : FmtB9<0b0010, 0x01, "hint.b $imm21">;
}

//===----------------------------------------------------------------------===//
// X-Unit Instructions (DecoderNamespace = "X", IsMLX = 1)
//===----------------------------------------------------------------------===//

let isTrap = 1, hasSideEffects = 1, IsPredicableTS = 0, SchedRW = [WriteSysI] in
def BREAK_X : FmtX1<0x00, 0, "break.x $imm62">;
let IsNopOrHint = 1, IsPredicableTS = 0 in {
  def NOP_X   : FmtX1<0x01, 0, "nop.x $imm62">;
  def HINT_X  : FmtX1<0x01, 1, "hint.x $imm62">;
}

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
  let Defs = [AR64] in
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

// Unit-polymorphic mov AR aliases (resolved by disjoint AR_M_ONLY, AR_I_ONLY,
// and AR_BOTH partitions; IA64AsmParser adapts AR_BOTH to either M or I slot).
def : InstAlias<"mov $r1 = $ar3", (MOV_FROM_AR_M GR:$r1, AR_M_ONLY:$ar3, (qp_op P0)), 0>;
def : InstAlias<"mov $r1 = $ar3", (MOV_FROM_AR_I GR:$r1, AR_I_ONLY:$ar3, (qp_op P0)), 0>;
def : InstAlias<"mov $r1 = $ar3", (MOV_FROM_AR_M GR:$r1, AR_BOTH:$ar3, (qp_op P0)), 0>;
def : InstAlias<"mov $ar3 = $r2", (MOV_TO_AR_M AR_M_ONLY:$ar3, GR:$r2, (qp_op P0)), 0>;
def : InstAlias<"mov $ar3 = $r2", (MOV_TO_AR_I AR_I_ONLY:$ar3, GR:$r2, (qp_op P0)), 0>;
def : InstAlias<"mov $ar3 = $r2", (MOV_TO_AR_M AR_BOTH:$ar3, GR:$r2, (qp_op P0)), 0>;
def : InstAlias<"mov $ar3 = $imm8", (MOV_IMM_TO_AR_M AR_M_ONLY:$ar3, simm8:$imm8, (qp_op P0)), 0>;
def : InstAlias<"mov $ar3 = $imm8", (MOV_IMM_TO_AR_I AR_I_ONLY:$ar3, simm8:$imm8, (qp_op P0)), 0>;
def : InstAlias<"mov $ar3 = $imm8", (MOV_IMM_TO_AR_M AR_BOTH:$ar3, simm8:$imm8, (qp_op P0)), 0>;

// Move to BR without explicit tag13 (defaults to tag13 = 0).
// Keep Emit = 0 on `.sptk`/`.dptk`/`.ret` forms so IA64InstPrinter emits the
// mandatory `, tag13` operand required by standard IA-64 assemblers.
def : InstAlias<"mov $b1 = $r2",          (MOV_TO_BR BR:$b1, GR:$r2, 0, (qp_op P0))>;
def : InstAlias<"mov.sptk $b1 = $r2",     (MOV_TO_BR_SPTK BR:$b1, GR:$r2, 0, (qp_op P0)), 0>;
def : InstAlias<"mov.dptk $b1 = $r2",     (MOV_TO_BR_DPTK BR:$b1, GR:$r2, 0, (qp_op P0)), 0>;
def : InstAlias<"mov.ret $b1 = $r2",      (MOV_RET_TO_BR BR:$b1, GR:$r2, 0, (qp_op P0)), 0>;
def : InstAlias<"mov.ret.sptk $b1 = $r2", (MOV_RET_TO_BR_SPTK BR:$b1, GR:$r2, 0, (qp_op P0)), 0>;
def : InstAlias<"mov.ret.dptk $b1 = $r2", (MOV_RET_TO_BR_DPTK BR:$b1, GR:$r2, 0, (qp_op P0)), 0>;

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

  // Parallel inequality compares against r0: .andcm/.orcm/.and.orcm (r0, r3)
  // and reversed operand order (r3, r0) per Intel SDM Vol. 3 Table 2-17.
  def : InstAlias<pfx # ".gt.andcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_LE_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".le.andcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_GT_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge.andcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_LT_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".lt.andcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_GE_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;

  def : InstAlias<pfx # ".gt.orcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_LE_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".le.orcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_GT_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge.orcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_LT_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".lt.orcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_GE_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;

  def : InstAlias<pfx # ".gt.and.orcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_LE_OR_ANDCM_Z") PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".le.and.orcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_GT_OR_ANDCM_Z") PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge.and.orcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_LT_OR_ANDCM_Z") PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".lt.and.orcm $p1, $p2 = r0, $r3",
                  (!cast<Instruction>(rec # "_GE_OR_ANDCM_Z") PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;

  def : InstAlias<pfx # ".lt.and $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GT_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge.and $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LE_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".le.and $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GE_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".gt.and $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LT_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;

  def : InstAlias<pfx # ".lt.andcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LE_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge.andcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GT_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".le.andcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LT_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".gt.andcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GE_AND_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;

  def : InstAlias<pfx # ".lt.or $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GT_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge.or $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LE_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".le.or $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GE_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".gt.or $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LT_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;

  def : InstAlias<pfx # ".lt.orcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LE_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge.orcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GT_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".le.orcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LT_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".gt.orcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GE_OR_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;

  def : InstAlias<pfx # ".lt.or.andcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GT_OR_ANDCM_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge.or.andcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LE_OR_ANDCM_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".le.or.andcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GE_OR_ANDCM_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".gt.or.andcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LT_OR_ANDCM_Z") PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;

  def : InstAlias<pfx # ".lt.and.orcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LE_OR_ANDCM_Z") PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".ge.and.orcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GT_OR_ANDCM_Z") PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".le.and.orcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_LT_OR_ANDCM_Z") PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;
  def : InstAlias<pfx # ".gt.and.orcm $p1, $p2 = $r3, r0",
                  (!cast<Instruction>(rec # "_GE_OR_ANDCM_Z") PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;
}

defm : IA64CmpAliases<"cmp",  "CMP">;
defm : IA64CmpAliases<"cmp4", "CMP4">;

// tbit / tnat / tf inverted-predicate & parallel-compare aliases.
def : InstAlias<"tbit.nz $p1, $p2 = $r3, $pos6",
                (TBIT_Z PR:$p2, PR:$p1, GR:$r3, uimm6:$pos6, (qp_op P0)), 0>;
def : InstAlias<"tbit.nz.unc $p1, $p2 = $r3, $pos6",
                (TBIT_Z_UNC PR:$p2, PR:$p1, GR:$r3, uimm6:$pos6, (qp_op P0)), 0>;
def : InstAlias<"tbit.z.andcm $p1, $p2 = $r3, $pos6",
                (TBIT_NZ_AND PR:$p1, PR:$p2, GR:$r3, uimm6:$pos6, (qp_op P0)), 0>;
def : InstAlias<"tbit.nz.andcm $p1, $p2 = $r3, $pos6",
                (TBIT_Z_AND PR:$p1, PR:$p2, GR:$r3, uimm6:$pos6, (qp_op P0)), 0>;
def : InstAlias<"tbit.z.orcm $p1, $p2 = $r3, $pos6",
                (TBIT_NZ_OR PR:$p1, PR:$p2, GR:$r3, uimm6:$pos6, (qp_op P0)), 0>;
def : InstAlias<"tbit.nz.orcm $p1, $p2 = $r3, $pos6",
                (TBIT_Z_OR PR:$p1, PR:$p2, GR:$r3, uimm6:$pos6, (qp_op P0)), 0>;
def : InstAlias<"tbit.z.and.orcm $p1, $p2 = $r3, $pos6",
                (TBIT_NZ_OR_ANDCM PR:$p2, PR:$p1, GR:$r3, uimm6:$pos6, (qp_op P0)), 0>;
def : InstAlias<"tbit.nz.and.orcm $p1, $p2 = $r3, $pos6",
                (TBIT_Z_OR_ANDCM PR:$p2, PR:$p1, GR:$r3, uimm6:$pos6, (qp_op P0)), 0>;

def : InstAlias<"tnat.nz $p1, $p2 = $r3",
                (TNAT_Z PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;
def : InstAlias<"tnat.nz.unc $p1, $p2 = $r3",
                (TNAT_Z_UNC PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;
def : InstAlias<"tnat.z.andcm $p1, $p2 = $r3",
                (TNAT_NZ_AND PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
def : InstAlias<"tnat.nz.andcm $p1, $p2 = $r3",
                (TNAT_Z_AND PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
def : InstAlias<"tnat.z.orcm $p1, $p2 = $r3",
                (TNAT_NZ_OR PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
def : InstAlias<"tnat.nz.orcm $p1, $p2 = $r3",
                (TNAT_Z_OR PR:$p1, PR:$p2, GR:$r3, (qp_op P0)), 0>;
def : InstAlias<"tnat.z.and.orcm $p1, $p2 = $r3",
                (TNAT_NZ_OR_ANDCM PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;
def : InstAlias<"tnat.nz.and.orcm $p1, $p2 = $r3",
                (TNAT_Z_OR_ANDCM PR:$p2, PR:$p1, GR:$r3, (qp_op P0)), 0>;

def : InstAlias<"tf.nz $p1, $p2 = $imm5",
                (TF_Z PR:$p2, PR:$p1, tf_imm5:$imm5, (qp_op P0)), 0>;
def : InstAlias<"tf.nz.unc $p1, $p2 = $imm5",
                (TF_Z_UNC PR:$p2, PR:$p1, tf_imm5:$imm5, (qp_op P0)), 0>;
def : InstAlias<"tf.z.andcm $p1, $p2 = $imm5",
                (TF_NZ_AND PR:$p1, PR:$p2, tf_imm5:$imm5, (qp_op P0)), 0>;
def : InstAlias<"tf.nz.andcm $p1, $p2 = $imm5",
                (TF_Z_AND PR:$p1, PR:$p2, tf_imm5:$imm5, (qp_op P0)), 0>;
def : InstAlias<"tf.z.orcm $p1, $p2 = $imm5",
                (TF_NZ_OR PR:$p1, PR:$p2, tf_imm5:$imm5, (qp_op P0)), 0>;
def : InstAlias<"tf.nz.orcm $p1, $p2 = $imm5",
                (TF_Z_OR PR:$p1, PR:$p2, tf_imm5:$imm5, (qp_op P0)), 0>;
def : InstAlias<"tf.z.and.orcm $p1, $p2 = $imm5",
                (TF_NZ_OR_ANDCM PR:$p2, PR:$p1, tf_imm5:$imm5, (qp_op P0)), 0>;
def : InstAlias<"tf.nz.and.orcm $p1, $p2 = $imm5",
                (TF_Z_OR_ANDCM PR:$p2, PR:$p1, tf_imm5:$imm5, (qp_op P0)), 0>;

// Floating-point move, abs, neg, fadd, fsub, fmpy, fnorm, fcvt.xuf, xmpy,
// and parallel FP aliases.
def : InstAlias<"mov $f1 = $f3",      (FMERGE_S   FR:$f1, FR:$f3, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fmov $f1 = $f3",     (FMERGE_S   FR:$f1, FR:$f3, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fabs $f1 = $f3",     (FMERGE_S   FR:$f1, F0,     FR:$f3, (qp_op P0))>;
def : InstAlias<"fneg $f1 = $f3",     (FMERGE_NS  FR:$f1, FR:$f3, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fnegabs $f1 = $f3",  (FMERGE_NS  FR:$f1, F0,     FR:$f3, (qp_op P0))>;
def : InstAlias<"fpabs $f1 = $f3",    (FPMERGE_S  FR:$f1, F0,     FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpneg $f1 = $f3",    (FPMERGE_NS FR:$f1, FR:$f3, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpnegabs $f1 = $f3", (FPMERGE_NS FR:$f1, F0,     FR:$f3, (qp_op P0)), 0>;

def : InstAlias<"xma.lu $f1 = $f3, $f4, $f2", (XMA_L  FR:$f1, FR:$f3, FR:$f4, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"xmpy.l $f1 = $f3, $f4",      (XMA_L  FR:$f1, FR:$f3, FR:$f4, F0, (qp_op P0))>;
def : InstAlias<"xmpy.lu $f1 = $f3, $f4",     (XMA_L  FR:$f1, FR:$f3, FR:$f4, F0, (qp_op P0)), 0>;
def : InstAlias<"xmpy.h $f1 = $f3, $f4",      (XMA_H  FR:$f1, FR:$f3, FR:$f4, F0, (qp_op P0))>;
def : InstAlias<"xmpy.hu $f1 = $f3, $f4",     (XMA_HU FR:$f1, FR:$f3, FR:$f4, F0, (qp_op P0))>;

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

// Parallel FP default .s0 and multiply aliases (fpma/fpms/fpnma/fpmpy/fpnmpy).
def : InstAlias<"fpma $f1 = $f3, $f4, $f2",  (FPMA_S0  FR:$f1, FR:$f3, FR:$f4, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fpms $f1 = $f3, $f4, $f2",  (FPMS_S0  FR:$f1, FR:$f3, FR:$f4, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fpnma $f1 = $f3, $f4, $f2", (FPNMA_S0 FR:$f1, FR:$f3, FR:$f4, FR:$f2, (qp_op P0)), 0>;

multiclass IA64FPMpyAliasesOne<string sfAsm, string sfRec> {
  def : InstAlias<"fpmpy"  # sfAsm # " $f1 = $f3, $f4",
                  (!cast<Instruction>("FPMA"  # sfRec) FR:$f1, FR:$f3, FR:$f4, F0, (qp_op P0)), 0>;
  def : InstAlias<"fpnmpy" # sfAsm # " $f1 = $f3, $f4",
                  (!cast<Instruction>("FPNMA" # sfRec) FR:$f1, FR:$f3, FR:$f4, F0, (qp_op P0)), 0>;
}
defm : IA64FPMpyAliasesOne<"",    "_S0">;
defm : IA64FPMpyAliasesOne<".s0", "_S0">;
defm : IA64FPMpyAliasesOne<".s1", "_S1">;
defm : IA64FPMpyAliasesOne<".s2", "_S2">;
defm : IA64FPMpyAliasesOne<".s3", "_S3">;

// Default .s0 omitted aliases for scalar & parallel FP misc ops.
def : InstAlias<"frcpa $f1, $p2 = $f2, $f3",    (FRCPA_S0 FR:$f1, PR:$p2, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"frsqrta $f1, $p2 = $f3",       (FRSQRTA_S0 FR:$f1, PR:$p2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fprcpa $f1, $p2 = $f2, $f3",   (FPRCPA_S0 FR:$f1, PR:$p2, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fprsqrta $f1, $p2 = $f3",      (FPRSQRTA_S0 FR:$f1, PR:$p2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fmin $f1 = $f2, $f3",          (FMIN_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fmax $f1 = $f2, $f3",          (FMAX_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"famin $f1 = $f2, $f3",         (FAMIN_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"famax $f1 = $f2, $f3",         (FAMAX_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpmin $f1 = $f2, $f3",         (FPMIN_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpmax $f1 = $f2, $f3",         (FPMAX_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpamin $f1 = $f2, $f3",        (FPAMIN_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpamax $f1 = $f2, $f3",        (FPAMAX_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fcvt.fx $f1 = $f2",            (FCVT_FX_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fcvt.fxu $f1 = $f2",           (FCVT_FXU_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fcvt.fx.trunc $f1 = $f2",      (FCVT_FX_TRUNC_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fcvt.fxu.trunc $f1 = $f2",     (FCVT_FXU_TRUNC_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fpcvt.fx $f1 = $f2",           (FPCVT_FX_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fpcvt.fxu $f1 = $f2",          (FPCVT_FXU_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fpcvt.fx.trunc $f1 = $f2",     (FPCVT_FX_TRUNC_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;
def : InstAlias<"fpcvt.fxu.trunc $f1 = $f2",    (FPCVT_FXU_TRUNC_S0 FR:$f1, FR:$f2, (qp_op P0)), 0>;

// Parallel FP compare default .s0 and swapped-operand aliases.
def : InstAlias<"fpcmp.eq $f1 = $f2, $f3",    (FPCMP_EQ_S0    FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpcmp.lt $f1 = $f2, $f3",    (FPCMP_LT_S0    FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpcmp.le $f1 = $f2, $f3",    (FPCMP_LE_S0    FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpcmp.unord $f1 = $f2, $f3", (FPCMP_UNORD_S0 FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpcmp.neq $f1 = $f2, $f3",   (FPCMP_NEQ_S0   FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpcmp.nlt $f1 = $f2, $f3",   (FPCMP_NLT_S0   FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpcmp.nle $f1 = $f2, $f3",   (FPCMP_NLE_S0   FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;
def : InstAlias<"fpcmp.ord $f1 = $f2, $f3",   (FPCMP_ORD_S0   FR:$f1, FR:$f2, FR:$f3, (qp_op P0)), 0>;

multiclass IA64FPCmpSwapAliasesOne<string sfAsm, string sfRec> {
  def : InstAlias<"fpcmp.gt"  # sfAsm # " $f1 = $f2, $f3",
                  (!cast<Instruction>("FPCMP_LT"  # sfRec) FR:$f1, FR:$f3, FR:$f2, (qp_op P0)), 0>;
  def : InstAlias<"fpcmp.ge"  # sfAsm # " $f1 = $f2, $f3",
                  (!cast<Instruction>("FPCMP_LE"  # sfRec) FR:$f1, FR:$f3, FR:$f2, (qp_op P0)), 0>;
  def : InstAlias<"fpcmp.ngt" # sfAsm # " $f1 = $f2, $f3",
                  (!cast<Instruction>("FPCMP_NLT" # sfRec) FR:$f1, FR:$f3, FR:$f2, (qp_op P0)), 0>;
  def : InstAlias<"fpcmp.nge" # sfAsm # " $f1 = $f2, $f3",
                  (!cast<Instruction>("FPCMP_NLE" # sfRec) FR:$f1, FR:$f3, FR:$f2, (qp_op P0)), 0>;
}
defm : IA64FPCmpSwapAliasesOne<"",    "_S0">;
defm : IA64FPCmpSwapAliasesOne<".s0", "_S0">;
defm : IA64FPCmpSwapAliasesOne<".s1", "_S1">;
defm : IA64FPCmpSwapAliasesOne<".s2", "_S2">;
defm : IA64FPCmpSwapAliasesOne<".s3", "_S3">;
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

// Branch shorthand aliases (omitted `.few`, omitted `.cond`, `.clr`, `br.ia`,
// and default `.sptk.few`).
multiclass IA64BrShorthandAliases<string bwhAsm, string bwhRec> {
  // IP-rel br.cond / br
  def : InstAlias<"br.cond" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_FEW") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br.cond" # bwhAsm # ".clr $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_FEW_CLR") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_FEW") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".clr $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_FEW_CLR") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".few $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_FEW") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".few.clr $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_FEW_CLR") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".many $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_MANY") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".many.clr $target25",
                  (!cast<Instruction>("BR_COND" # bwhRec # "_MANY_CLR") brtarget25:$target25, (qp_op P0)), 0>;

  // Indirect br.cond / br
  def : InstAlias<"br.cond" # bwhAsm # " $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_FEW") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br.cond" # bwhAsm # ".clr $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_FEW_CLR") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # " $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_FEW") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".clr $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_FEW_CLR") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".few $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_FEW") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".few.clr $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_FEW_CLR") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".many $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_MANY") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br" # bwhAsm # ".many.clr $b2",
                  (!cast<Instruction>("BR_COND_IND" # bwhRec # "_MANY_CLR") BR:$b2, (qp_op P0)), 0>;

  // br.ret / br.ia / br.call / br.cloop / br.ctop / br.cexit / br.wtop / br.wexit
  def : InstAlias<"br.ret" # bwhAsm # " $b2",
                  (!cast<Instruction>("BR_RET" # bwhRec # "_FEW") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br.ret" # bwhAsm # ".clr $b2",
                  (!cast<Instruction>("BR_RET" # bwhRec # "_FEW_CLR") BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br.ia" # bwhAsm # " $b2",
                  (!cast<Instruction>("BR_IA" # bwhRec # "_FEW") BR:$b2), 0>;
  def : InstAlias<"br.ia" # bwhAsm # ".clr $b2",
                  (!cast<Instruction>("BR_IA" # bwhRec # "_FEW_CLR") BR:$b2), 0>;
  def : InstAlias<"br.call" # bwhAsm # " $b1 = $target25",
                  (!cast<Instruction>("BR_CALL" # bwhRec # "_FEW") BR:$b1, brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br.call" # bwhAsm # ".clr $b1 = $target25",
                  (!cast<Instruction>("BR_CALL" # bwhRec # "_FEW_CLR") BR:$b1, brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br.call" # bwhAsm # " $b1 = $b2",
                  (!cast<Instruction>("BR_CALL_IND" # bwhRec # "_FEW") BR:$b1, BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br.call" # bwhAsm # ".clr $b1 = $b2",
                  (!cast<Instruction>("BR_CALL_IND" # bwhRec # "_FEW_CLR") BR:$b1, BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br.cloop" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_CLOOP" # bwhRec # "_FEW") brtarget25:$target25), 0>;
  def : InstAlias<"br.cloop" # bwhAsm # ".clr $target25",
                  (!cast<Instruction>("BR_CLOOP" # bwhRec # "_FEW_CLR") brtarget25:$target25), 0>;
  def : InstAlias<"br.ctop" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_CTOP" # bwhRec # "_FEW") brtarget25:$target25), 0>;
  def : InstAlias<"br.ctop" # bwhAsm # ".clr $target25",
                  (!cast<Instruction>("BR_CTOP" # bwhRec # "_FEW_CLR") brtarget25:$target25), 0>;
  def : InstAlias<"br.cexit" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_CEXIT" # bwhRec # "_FEW") brtarget25:$target25), 0>;
  def : InstAlias<"br.cexit" # bwhAsm # ".clr $target25",
                  (!cast<Instruction>("BR_CEXIT" # bwhRec # "_FEW_CLR") brtarget25:$target25), 0>;
  def : InstAlias<"br.wtop" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_WTOP" # bwhRec # "_FEW") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br.wtop" # bwhAsm # ".clr $target25",
                  (!cast<Instruction>("BR_WTOP" # bwhRec # "_FEW_CLR") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br.wexit" # bwhAsm # " $target25",
                  (!cast<Instruction>("BR_WEXIT" # bwhRec # "_FEW") brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br.wexit" # bwhAsm # ".clr $target25",
                  (!cast<Instruction>("BR_WEXIT" # bwhRec # "_FEW_CLR") brtarget25:$target25, (qp_op P0)), 0>;

  // brl.cond / brl / brl.call (gated on HasBrLong matching BRL_COND/BRL_CALL)
  let Predicates = [HasBrLong] in {
    def : InstAlias<"brl.cond" # bwhAsm # " $target64",
                    (!cast<Instruction>("BRL_COND" # bwhRec # "_FEW") brtarget64:$target64, (qp_op P0)), 0>;
    def : InstAlias<"brl.cond" # bwhAsm # ".clr $target64",
                    (!cast<Instruction>("BRL_COND" # bwhRec # "_FEW_CLR") brtarget64:$target64, (qp_op P0)), 0>;
    def : InstAlias<"brl" # bwhAsm # " $target64",
                    (!cast<Instruction>("BRL_COND" # bwhRec # "_FEW") brtarget64:$target64, (qp_op P0)), 0>;
    def : InstAlias<"brl" # bwhAsm # ".clr $target64",
                    (!cast<Instruction>("BRL_COND" # bwhRec # "_FEW_CLR") brtarget64:$target64, (qp_op P0)), 0>;
    def : InstAlias<"brl" # bwhAsm # ".few $target64",
                    (!cast<Instruction>("BRL_COND" # bwhRec # "_FEW") brtarget64:$target64, (qp_op P0)), 0>;
    def : InstAlias<"brl" # bwhAsm # ".few.clr $target64",
                    (!cast<Instruction>("BRL_COND" # bwhRec # "_FEW_CLR") brtarget64:$target64, (qp_op P0)), 0>;
    def : InstAlias<"brl" # bwhAsm # ".many $target64",
                    (!cast<Instruction>("BRL_COND" # bwhRec # "_MANY") brtarget64:$target64, (qp_op P0)), 0>;
    def : InstAlias<"brl" # bwhAsm # ".many.clr $target64",
                    (!cast<Instruction>("BRL_COND" # bwhRec # "_MANY_CLR") brtarget64:$target64, (qp_op P0)), 0>;
    def : InstAlias<"brl.call" # bwhAsm # " $b1 = $target64",
                    (!cast<Instruction>("BRL_CALL" # bwhRec # "_FEW") BR:$b1, brtarget64:$target64, (qp_op P0)), 0>;
    def : InstAlias<"brl.call" # bwhAsm # ".clr $b1 = $target64",
                    (!cast<Instruction>("BRL_CALL" # bwhRec # "_FEW_CLR") BR:$b1, brtarget64:$target64, (qp_op P0)), 0>;
  }
}

defm : IA64BrShorthandAliases<".sptk", "_SPTK">;
defm : IA64BrShorthandAliases<".spnt", "_SPNT">;
defm : IA64BrShorthandAliases<".dptk", "_DPTK">;
defm : IA64BrShorthandAliases<".dpnt", "_DPNT">;

// Branch mnemonics with omitted bwh (default .sptk) and optional .few/.many/.clr.
multiclass IA64BrNoBwhAliases<string phdhAsm, string phdhRec> {
  def : InstAlias<"br" # phdhAsm # " $target25",
                  (!cast<Instruction>("BR_COND_SPTK" # phdhRec) brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br.cond" # phdhAsm # " $target25",
                  (!cast<Instruction>("BR_COND_SPTK" # phdhRec) brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br" # phdhAsm # " $b2",
                  (!cast<Instruction>("BR_COND_IND_SPTK" # phdhRec) BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br.cond" # phdhAsm # " $b2",
                  (!cast<Instruction>("BR_COND_IND_SPTK" # phdhRec) BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br.ret" # phdhAsm # " $b2",
                  (!cast<Instruction>("BR_RET_SPTK" # phdhRec) BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br.ia" # phdhAsm # " $b2",
                  (!cast<Instruction>("BR_IA_SPTK" # phdhRec) BR:$b2), 0>;
  def : InstAlias<"br.call" # phdhAsm # " $b1 = $target25",
                  (!cast<Instruction>("BR_CALL_SPTK" # phdhRec) BR:$b1, brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br.call" # phdhAsm # " $b1 = $b2",
                  (!cast<Instruction>("BR_CALL_IND_SPTK" # phdhRec) BR:$b1, BR:$b2, (qp_op P0)), 0>;
  def : InstAlias<"br.cloop" # phdhAsm # " $target25",
                  (!cast<Instruction>("BR_CLOOP_SPTK" # phdhRec) brtarget25:$target25), 0>;
  def : InstAlias<"br.ctop" # phdhAsm # " $target25",
                  (!cast<Instruction>("BR_CTOP_SPTK" # phdhRec) brtarget25:$target25), 0>;
  def : InstAlias<"br.cexit" # phdhAsm # " $target25",
                  (!cast<Instruction>("BR_CEXIT_SPTK" # phdhRec) brtarget25:$target25), 0>;
  def : InstAlias<"br.wtop" # phdhAsm # " $target25",
                  (!cast<Instruction>("BR_WTOP_SPTK" # phdhRec) brtarget25:$target25, (qp_op P0)), 0>;
  def : InstAlias<"br.wexit" # phdhAsm # " $target25",
                  (!cast<Instruction>("BR_WEXIT_SPTK" # phdhRec) brtarget25:$target25, (qp_op P0)), 0>;
  let Predicates = [HasBrLong] in {
    def : InstAlias<"brl" # phdhAsm # " $target64",
                    (!cast<Instruction>("BRL_COND_SPTK" # phdhRec) brtarget64:$target64, (qp_op P0)), 0>;
    def : InstAlias<"brl.cond" # phdhAsm # " $target64",
                    (!cast<Instruction>("BRL_COND_SPTK" # phdhRec) brtarget64:$target64, (qp_op P0)), 0>;
    def : InstAlias<"brl.call" # phdhAsm # " $b1 = $target64",
                    (!cast<Instruction>("BRL_CALL_SPTK" # phdhRec) BR:$b1, brtarget64:$target64, (qp_op P0)), 0>;
  }
}

defm : IA64BrNoBwhAliases<"",          "_FEW">;
defm : IA64BrNoBwhAliases<".few",      "_FEW">;
defm : IA64BrNoBwhAliases<".many",     "_MANY">;
defm : IA64BrNoBwhAliases<".clr",      "_FEW_CLR">;
defm : IA64BrNoBwhAliases<".few.clr",  "_FEW_CLR">;
defm : IA64BrNoBwhAliases<".many.clr", "_MANY_CLR">;

//===----------------------------------------------------------------------===//
// SelectionDAG Node Definitions & Immediate Predicates
//===----------------------------------------------------------------------===//

def SDT_IA64CallSeqStart : SDCallSeqStart<[SDTCisVT<0, i64>, SDTCisVT<1, i64>]>;
def SDT_IA64CallSeqEnd   : SDCallSeqEnd<[SDTCisVT<0, i64>, SDTCisVT<1, i64>]>;
def SDT_IA64LoadSym      : SDTypeProfile<1, 1, [SDTCisVT<0, i64>, SDTCisVT<1, i64>]>;
def SDT_IA64BrCond       : SDTypeProfile<0, 2, [SDTCisVT<0, i1>, SDTCisVT<1, OtherVT>]>;
def SDT_IA64Shrp         : SDTypeProfile<1, 3, [SDTCisVT<0, i64>, SDTCisVT<1, i64>,
                                                SDTCisVT<2, i64>, SDTCisVT<3, i64>]>;
def SDT_IA64IntBinOp     : SDTypeProfile<1, 2, [SDTCisVT<0, i64>, SDTCisVT<1, i64>,
                                                SDTCisVT<2, i64>]>;
def SDT_IA64IntDivRem    : SDTypeProfile<2, 2, [SDTCisVT<0, i64>, SDTCisVT<1, i64>,
                                                SDTCisVT<2, i64>, SDTCisVT<3, i64>]>;
def SDT_IA64VecBinOp     : SDTypeProfile<1, 2, [SDTCisSameAs<0, 1>, SDTCisSameAs<0, 2>]>;
def SDT_IA64VecImmOp     : SDTypeProfile<1, 2, [SDTCisSameAs<0, 1>, SDTCisVT<2, i64>]>;
def SDT_IA64Pmpy2        : SDTypeProfile<1, 2, [SDTCisVT<0, v2i32>, SDTCisVT<1, v4i16>,
                                                SDTCisVT<2, v4i16>]>;
def SDT_IA64PmpyShr2     : SDTypeProfile<1, 3, [SDTCisVT<0, v4i16>, SDTCisVT<1, v4i16>,
                                                SDTCisVT<2, v4i16>, SDTCisVT<3, i64>]>;

def callseq_start : SDNode<"ISD::CALLSEQ_START", SDT_IA64CallSeqStart,
                           [SDNPHasChain, SDNPOutGlue]>;
def callseq_end   : SDNode<"ISD::CALLSEQ_END", SDT_IA64CallSeqEnd,
                           [SDNPHasChain, SDNPOptInGlue, SDNPOutGlue]>;

def IA64retflag          : SDNode<"IA64ISD::RET_FLAG", SDTNone,
                                  [SDNPHasChain, SDNPOptInGlue, SDNPVariadic]>;
def IA64load_global_addr : SDNode<"IA64ISD::LOAD_GLOBAL_ADDR", SDT_IA64LoadSym>;
def IA64load_fptr        : SDNode<"IA64ISD::LOAD_FPTR", SDT_IA64LoadSym>;
def IA64load_bb_imgrel   : SDNode<"IA64ISD::LOAD_BB_IMGREL", SDT_IA64LoadSym>;
def IA64wineh_parent_bsp : SDNode<"IA64ISD::WINEH_PARENT_BSP",
                                  SDTypeProfile<1, 0, [SDTCisVT<0, i64>]>>;
def IA64get_gp           : SDNode<"IA64ISD::GET_GP",
                                  SDTypeProfile<1, 0, [SDTCisVT<0, i64>]>>;
def IA64br_cond          : SDNode<"IA64ISD::BR_COND", SDT_IA64BrCond,
                                  [SDNPHasChain]>;
def IA64shrp             : SDNode<"IA64ISD::SHRP", SDT_IA64Shrp>;
def IA64shl              : SDNode<"IA64ISD::SHL", SDT_IA64IntBinOp>;
def IA64sdiv32           : SDNode<"IA64ISD::SDIV32", SDT_IA64IntBinOp>;
def IA64udiv32           : SDNode<"IA64ISD::UDIV32", SDT_IA64IntBinOp>;
def IA64srem32           : SDNode<"IA64ISD::SREM32", SDT_IA64IntBinOp>;
def IA64urem32           : SDNode<"IA64ISD::UREM32", SDT_IA64IntBinOp>;
def IA64sdivrem32        : SDNode<"IA64ISD::SDIVREM32", SDT_IA64IntDivRem>;
def IA64udivrem32        : SDNode<"IA64ISD::UDIVREM32", SDT_IA64IntDivRem>;
def IA64sdiv64           : SDNode<"IA64ISD::SDIV64", SDT_IA64IntBinOp>;
def IA64udiv64           : SDNode<"IA64ISD::UDIV64", SDT_IA64IntBinOp>;
def IA64srem64           : SDNode<"IA64ISD::SREM64", SDT_IA64IntBinOp>;
def IA64urem64           : SDNode<"IA64ISD::UREM64", SDT_IA64IntBinOp>;
def IA64sdivrem64        : SDNode<"IA64ISD::SDIVREM64", SDT_IA64IntDivRem>;
def IA64udivrem64        : SDNode<"IA64ISD::UDIVREM64", SDT_IA64IntDivRem>;

def IA64pcmp1_eq         : SDNode<"IA64ISD::PCMP1_EQ",   SDT_IA64VecBinOp>;
def IA64pcmp1_gt         : SDNode<"IA64ISD::PCMP1_GT",   SDT_IA64VecBinOp>;
def IA64pcmp2_eq         : SDNode<"IA64ISD::PCMP2_EQ",   SDT_IA64VecBinOp>;
def IA64pcmp2_gt         : SDNode<"IA64ISD::PCMP2_GT",   SDT_IA64VecBinOp>;
def IA64pcmp4_eq         : SDNode<"IA64ISD::PCMP4_EQ",   SDT_IA64VecBinOp>;
def IA64pcmp4_gt         : SDNode<"IA64ISD::PCMP4_GT",   SDT_IA64VecBinOp>;
def IA64unpack1_l        : SDNode<"IA64ISD::UNPACK1_L",  SDT_IA64VecBinOp>;
def IA64unpack1_h        : SDNode<"IA64ISD::UNPACK1_H",  SDT_IA64VecBinOp>;
def IA64unpack2_l        : SDNode<"IA64ISD::UNPACK2_L",  SDT_IA64VecBinOp>;
def IA64unpack2_h        : SDNode<"IA64ISD::UNPACK2_H",  SDT_IA64VecBinOp>;
def IA64unpack4_l        : SDNode<"IA64ISD::UNPACK4_L",  SDT_IA64VecBinOp>;
def IA64unpack4_h        : SDNode<"IA64ISD::UNPACK4_H",  SDT_IA64VecBinOp>;
def IA64mix1_r           : SDNode<"IA64ISD::MIX1_R",     SDT_IA64VecBinOp>;
def IA64mix1_l           : SDNode<"IA64ISD::MIX1_L",     SDT_IA64VecBinOp>;
def IA64mix2_r           : SDNode<"IA64ISD::MIX2_R",     SDT_IA64VecBinOp>;
def IA64mix2_l           : SDNode<"IA64ISD::MIX2_L",     SDT_IA64VecBinOp>;
def IA64mix4_r           : SDNode<"IA64ISD::MIX4_R",     SDT_IA64VecBinOp>;
def IA64mix4_l           : SDNode<"IA64ISD::MIX4_L",     SDT_IA64VecBinOp>;
def IA64mux1             : SDNode<"IA64ISD::MUX1",       SDT_IA64VecImmOp>;
def IA64mux2             : SDNode<"IA64ISD::MUX2",       SDT_IA64VecImmOp>;
def IA64pmpy2_r          : SDNode<"IA64ISD::PMPY2_R",    SDT_IA64Pmpy2>;
def IA64pmpy2_l          : SDNode<"IA64ISD::PMPY2_L",    SDT_IA64Pmpy2>;
def IA64pmpyshr2         : SDNode<"IA64ISD::PMPYSHR2",   SDT_IA64PmpyShr2>;
def IA64pmpyshr2_u       : SDNode<"IA64ISD::PMPYSHR2_U", SDT_IA64PmpyShr2>;
def IA64pshl2_imm        : SDNode<"IA64ISD::PSHL2_IMM",   SDT_IA64VecImmOp>;
def IA64pshr2_imm        : SDNode<"IA64ISD::PSHR2_IMM",   SDT_IA64VecImmOp>;
def IA64pshr2_u_imm      : SDNode<"IA64ISD::PSHR2_U_IMM", SDT_IA64VecImmOp>;
def IA64pshl4_imm        : SDNode<"IA64ISD::PSHL4_IMM",   SDT_IA64VecImmOp>;
def IA64pshr4_imm        : SDNode<"IA64ISD::PSHR4_IMM",   SDT_IA64VecImmOp>;
def IA64pshr4_u_imm      : SDNode<"IA64ISD::PSHR4_U_IMM", SDT_IA64VecImmOp>;

def uimm4_timm   : TImmLeaf<i64, [{ return isUInt<4>(Imm); }]>;
def uimm5_timm   : TImmLeaf<i64, [{ return isUInt<5>(Imm); }]>;
def uimm8_timm   : TImmLeaf<i64, [{ return isUInt<8>(Imm); }]>;
def pmpyshr_timm : TImmLeaf<i64, [{ return Imm == 0 || Imm == 7 || Imm == 15 || Imm == 16; }]>;

def ia64_vzero_v8i8  : PatFrag<(ops), (v8i8  (bitconvert (i64 0)))>;
def ia64_vzero_v4i16 : PatFrag<(ops), (v4i16 (bitconvert (i64 0)))>;
def ia64_vzero_v2i32 : PatFrag<(ops), (v2i32 (bitconvert (i64 0)))>;

def simm8_imm    : ImmLeaf<i64, [{ return isInt<8>(Imm); }]>;
def simm14_imm   : ImmLeaf<i64, [{ return isInt<14>(Imm); }]>;
def simm22_imm   : ImmLeaf<i64, [{ return isInt<22>(Imm); }]>;
def shladd_count : ImmLeaf<i64, [{ return Imm >= 1 && Imm <= 4; }]>;
def uimm6_nz     : ImmLeaf<i64, [{ return Imm >= 1 && Imm <= 63; }]>;
def uimm6_timm   : TImmLeaf<i64, [{ return isUInt<6>(Imm); }]>;

def fpimm_pos0_f32 : FPImmLeaf<f32, [{ return Imm.isPosZero(); }]>;
def fpimm_pos0_f64 : FPImmLeaf<f64, [{ return Imm.isPosZero(); }]>;
def fpimm_pos0_f80 : FPImmLeaf<f80, [{ return Imm.isPosZero(); }]>;
def fpimm_neg1_f32 : FPImmLeaf<f32, [{ return Imm.isExactlyValue(-1.0); }]>;
def fpimm_neg1_f64 : FPImmLeaf<f64, [{ return Imm.isExactlyValue(-1.0); }]>;
def fpimm_neg1_f80 : FPImmLeaf<f80, [{ return Imm.isExactlyValue(-1.0); }]>;

// Outer fneg folding into fnma(..., f0) is IEEE-754 exact on NaNs only when
// the inner fmul/fpextend/fpround has a single use (its own NaN sign bit is
// unobserved) or nnan holds, because IA-64 fnma propagates NaNs without
// inverting their sign bit (Intel SDM Vol. 3, fnma).
def ia64_fneg_fmul : PatFrag<(ops node:$a, node:$b),
                             (fneg (fmul node:$a, node:$b)), [{
  return N->getOperand(0).hasOneUse() || N->getFlags().hasNoNaNs() ||
         N->getOperand(0)->getFlags().hasNoNaNs();
}]>;

def ia64_fneg_fpextend : PatFrag<(ops node:$a),
                                 (fneg (fpextend node:$a)), [{
  return N->getOperand(0).hasOneUse() || N->getFlags().hasNoNaNs() ||
         N->getOperand(0)->getFlags().hasNoNaNs();
}]>;

def ia64_fneg_fpround : PatFrag<(ops node:$a),
                                (fneg (fpround node:$a)), [{
  return N->getOperand(0).hasOneUse() || N->getFlags().hasNoNaNs() ||
         N->getOperand(0)->getFlags().hasNoNaNs();
}]>;

def sub64_xform : SDNodeXForm<imm, [{
  return CurDAG->getTargetConstant(64 - N->getZExtValue(), SDLoc(N), MVT::i64);
}]>;

//===----------------------------------------------------------------------===//
// CodeGen-Only Pseudo Instructions (zero impact on AsmParser / Disassembler)
//===----------------------------------------------------------------------===//

let Defs = [R12], Uses = [R12], hasSideEffects = 1,
    hasNoSchedulingInfo = 1 in {
  def ADJCALLSTACKDOWN : IA64Pseudo<(outs), (ins i64imm:$amt1, i64imm:$amt2),
                                    "", [(callseq_start timm:$amt1, timm:$amt2)]>;
  def ADJCALLSTACKUP   : IA64Pseudo<(outs), (ins i64imm:$amt1, i64imm:$amt2),
                                    "", [(callseq_end timm:$amt1, timm:$amt2)]>;
}

// Direct, long, indirect (Plabel/.opd), and tail call pseudos.
let isCall = 1, Defs = [B0, AR64], Uses = [R1, R12], SchedRW = [WriteBr] in {
  def PSEUDO_CALL_DIRECT : IA64Pseudo<(outs), (ins brtarget25:$target)>;
  def PSEUDO_CALL_LONG   : IA64Pseudo<(outs), (ins brtarget64:$target)>;
  def PSEUDO_CALL_DIRECT_PRED
      : IA64Pseudo<(outs), (ins brtarget25:$target, qp_op:$qp)>;
  def PSEUDO_CALL_LONG_PRED
      : IA64Pseudo<(outs), (ins brtarget64:$target, qp_op:$qp)>;
}

let isCall = 1, mayLoad = 1, Defs = [B0, B6, AR64, R1], Uses = [R1, R12],
    SchedRW = [WriteBr] in
def PSEUDO_CALL_INDIRECT : IA64Pseudo<(outs), (ins GR:$fptr)>;

let isCall = 1, isTerminator = 1, isReturn = 1, isBarrier = 1,
    Uses = [AR64, R1, R12], SchedRW = [WriteBr] in
def PSEUDO_TAIL_CALL : IA64Pseudo<(outs), (ins brtarget25:$target)>;

let isCall = 1, isTerminator = 1, isReturn = 1, isBarrier = 1,
    mayLoad = 1, Defs = [B6, R1], Uses = [AR64, R1, R12],
    SchedRW = [WriteBr] in
def PSEUDO_TAIL_CALL_IND : IA64Pseudo<(outs), (ins GRTailCall:$fptr)>;

// CodeGen-only unconditional branch barriers (identical B1/B4 hardware encoding
// with qp = p0) so MachineVerifier recognizes them as block-ending barriers.
let isCodeGenOnly = 1, isBranch = 1, isTerminator = 1, isBarrier = 1,
    hasSideEffects = 0, SchedRW = [WriteBr] in {
  def BR_UNCOND_SPTK_FEW
      : IA64NoPredInst<(outs), (ins brtarget25:$target25),
                       "br.cond.sptk.few $target25", UnitB, ""> {
    bits<21> target25;
    let Inst{40-37} = 0b0100;
    let Inst{36}    = target25{20};
    let Inst{35}    = 0b0;
    let Inst{34-33} = 0b00;
    let Inst{32-13} = target25{19-0};
    let Inst{12}    = 0b0;
    let Inst{11-9}  = 0b000;
    let Inst{8-6}   = 0b000;
  }

  def BR_UNCOND_SPTK_MANY
      : IA64NoPredInst<(outs), (ins brtarget25:$target25),
                       "br.cond.sptk.many $target25", UnitB, ""> {
    bits<21> target25;
    let Inst{40-37} = 0b0100;
    let Inst{36}    = target25{20};
    let Inst{35}    = 0b0;
    let Inst{34-33} = 0b00;
    let Inst{32-13} = target25{19-0};
    let Inst{12}    = 0b1;
    let Inst{11-9}  = 0b000;
    let Inst{8-6}   = 0b000;
  }

  let isIndirectBranch = 1 in
  def BR_UNCOND_IND_SPTK_FEW
      : IA64NoPredInst<(outs), (ins BR:$b2),
                       "br.cond.sptk.few $b2", UnitB, ""> {
    bits<3> b2;
    let Inst{40-37} = 0b0000;
    let Inst{36}    = 0b0;
    let Inst{35}    = 0b0;
    let Inst{34-33} = 0b00;
    let Inst{32-27} = 0x20;
    let Inst{26-16} = 0;
    let Inst{15-13} = b2;
    let Inst{12}    = 0b0;
    let Inst{11-9}  = 0b000;
    let Inst{8-6}   = 0b000;
  }
}

let isReturn = 1, isTerminator = 1, isBarrier = 1, Uses = [AR64, R12],
    SchedRW = [WriteBr] in
def PSEUDO_RET : IA64Pseudo<(outs), (ins), "", [(IA64retflag)]>;

let isReturn = 1, isTerminator = 1, IsPredicated = 1, Uses = [AR64, R12],
    SchedRW = [WriteBr] in
def PSEUDO_RET_PRED : IA64Pseudo<(outs), (ins qp_op:$qp)>;

// Windows IA-64 EH funclet return pseudos (lowered in IA64AsmPrinter so
// WinException::computeCallSiteTable / getEHScopeMembership can inspect
// isEHScopeReturn and TII::getCatchReturnOpcode).
let isBarrier = 1, isReturn = 1, isTerminator = 1, isEHScopeReturn = 1,
    hasSideEffects = 1, hasCtrlDep = 1, Uses = [AR64, R12],
    SchedRW = [WriteBr] in
def CLEANUPRET : IA64Pseudo<(outs), (ins), "", [(cleanupret bb)]>;

let isBarrier = 1, isReturn = 1, isTerminator = 1, isEHScopeReturn = 1,
    hasSideEffects = 1, hasCtrlDep = 1, Defs = [R8],
    Uses = [R1, AR64, R12], SchedRW = [WriteBr] in
def CATCHRET : IA64Pseudo<(outs), (ins brtarget25:$dst, brtarget25:$from),
                          "", [(catchret bb:$dst, bb:$from)]>;

// 64-bit constant & symbol address materialization pseudos.
// PSEUDO_MOV_IMM64 expands to a 2-slot MLX movl bundle, so it is
// rematerializable under pressure without being marked asCheapAsAMove.
let isMoveImm = 1, isReMaterializable = 1, SchedRW = [WriteMovl] in
def PSEUDO_MOV_IMM64 : IA64Pseudo<(outs GR:$dst), (ins i64imm:$imm), "",
                                  [(set i64:$dst, imm:$imm)]>;

let isReMaterializable = 1, Uses = [R1], SchedRW = [WriteLoad] in {
  def PSEUDO_LOAD_GLOBAL_ADDR
      : IA64Pseudo<(outs GR:$dst), (ins i64imm:$sym), "",
                   [(set GR:$dst, (IA64load_global_addr tglobaladdr:$sym))]>;
  def PSEUDO_LOAD_FPTR
      : IA64Pseudo<(outs GR:$dst), (ins i64imm:$sym), "",
                   [(set GR:$dst, (IA64load_fptr tglobaladdr:$sym))]>;
}

// Windows IA-64 SEH __jump_unwind helpers:
// - PSEUDO_WINEH_PARENT_BSP materializes the parent's BackingStoreFp (expanded
//   per-scope in IA64RSEFrameFinalizer: reloads saved r33 from [entry_sp - 16]
//   inside funclets, or reads ar.bsp in the parent).
// - PSEUDO_LOAD_BB_IMGREL loads a 32-bit zero-extended @imagerel(BlockAddress)
//   from an associative .rdata slot in IA64AsmPrinter.
let hasSideEffects = 1, Uses = [R12], SchedRW = [WriteLoad] in
def PSEUDO_WINEH_PARENT_BSP
    : IA64Pseudo<(outs GR:$dst), (ins), "",
                 [(set GR:$dst, (IA64wineh_parent_bsp))]>;

let hasSideEffects = 0, Uses = [R1], SchedRW = [WriteLoad] in
def PSEUDO_LOAD_BB_IMGREL
    : IA64Pseudo<(outs GR:$dst), (ins i64imm:$ba), "",
                 [(set GR:$dst, (IA64load_bb_imgrel tblockaddress:$ba))]>;

// Inline integer division / remainder via parallel 2-FMA-per-cycle frcpa.s1
// Newton-Raphson + zero-divisor trap ((p15) break.m 1).
// Mark hasSideEffects = 1 because the zero-divisor trap ((p15) break.m 1)
// prevents MachineLICM / post-ISel passes from speculatively hoisting a
// guarded integer divide above a non-zero divisor check.
let hasSideEffects = 1, Constraints = "@earlyclobber $dst",
    Defs = [F6, F7, F11, F12, F13, F14, F15, P6, P15], SchedRW = [WriteFPRec] in {
  def PSEUDO_SDIV32 : IA64Pseudo<(outs GR:$dst), (ins GR:$lhs, GR:$rhs), "",
                                 [(set GR:$dst, (IA64sdiv32 GR:$lhs, GR:$rhs))]>;
  def PSEUDO_UDIV32 : IA64Pseudo<(outs GR:$dst), (ins GR:$lhs, GR:$rhs), "",
                                 [(set GR:$dst, (IA64udiv32 GR:$lhs, GR:$rhs))]>;
  def PSEUDO_SREM32 : IA64Pseudo<(outs GR:$dst), (ins GR:$lhs, GR:$rhs), "",
                                 [(set GR:$dst, (IA64srem32 GR:$lhs, GR:$rhs))]>;
  def PSEUDO_UREM32 : IA64Pseudo<(outs GR:$dst), (ins GR:$lhs, GR:$rhs), "",
                                 [(set GR:$dst, (IA64urem32 GR:$lhs, GR:$rhs))]>;
  def PSEUDO_SDIV64 : IA64Pseudo<(outs GR:$dst), (ins GR:$lhs, GR:$rhs), "",
                                 [(set GR:$dst, (IA64sdiv64 GR:$lhs, GR:$rhs))]>;
  def PSEUDO_UDIV64 : IA64Pseudo<(outs GR:$dst), (ins GR:$lhs, GR:$rhs), "",
                                 [(set GR:$dst, (IA64udiv64 GR:$lhs, GR:$rhs))]>;
}
let hasSideEffects = 1, Constraints = "@earlyclobber $dst",
    Defs = [F6, F7, F10, F11, F12, F13, F14, F15, P6, P15],
    SchedRW = [WriteFPRec] in {
  def PSEUDO_SREM64 : IA64Pseudo<(outs GR:$dst), (ins GR:$lhs, GR:$rhs), "",
                                 [(set GR:$dst, (IA64srem64 GR:$lhs, GR:$rhs))]>;
  def PSEUDO_UREM64 : IA64Pseudo<(outs GR:$dst), (ins GR:$lhs, GR:$rhs), "",
                                 [(set GR:$dst, (IA64urem64 GR:$lhs, GR:$rhs))]>;
}
let hasSideEffects = 1, Constraints = "@earlyclobber $dstQ,@earlyclobber $dstR",
    Defs = [F6, F7, F11, F12, F13, F14, F15, P6, P15],
    SchedRW = [WriteFPRec, WriteDivRem2] in {
  def PSEUDO_SDIVREM32 : IA64Pseudo<(outs GR:$dstQ, GR:$dstR),
                                    (ins GR:$lhs, GR:$rhs), "",
                                    [(set GR:$dstQ, GR:$dstR,
                                          (IA64sdivrem32 GR:$lhs, GR:$rhs))]>;
  def PSEUDO_UDIVREM32 : IA64Pseudo<(outs GR:$dstQ, GR:$dstR),
                                    (ins GR:$lhs, GR:$rhs), "",
                                    [(set GR:$dstQ, GR:$dstR,
                                          (IA64udivrem32 GR:$lhs, GR:$rhs))]>;
}
let hasSideEffects = 1, Constraints = "@earlyclobber $dstQ,@earlyclobber $dstR",
    Defs = [F6, F7, F10, F11, F12, F13, F14, F15, P6, P15],
    SchedRW = [WriteFPRec, WriteDivRem2] in {
  def PSEUDO_SDIVREM64 : IA64Pseudo<(outs GR:$dstQ, GR:$dstR),
                                    (ins GR:$lhs, GR:$rhs), "",
                                    [(set GR:$dstQ, GR:$dstR,
                                          (IA64sdivrem64 GR:$lhs, GR:$rhs))]>;
  def PSEUDO_UDIVREM64 : IA64Pseudo<(outs GR:$dstQ, GR:$dstR),
                                    (ins GR:$lhs, GR:$rhs), "",
                                    [(set GR:$dstQ, GR:$dstR,
                                          (IA64udivrem64 GR:$lhs, GR:$rhs))]>;
}

// Inline FP division & square root via frcpa / frsqrta Newton-Raphson.
// Provide 7 volatile FP scratch registers so 4 scratches remain disjoint even
// when Dst is dead and allocated alongside A and B inside the scratch pool.
let mayRaiseFPException = 1, Constraints = "@earlyclobber $dst",
    Defs = [F6, F7, F11, F12, F13, F14, F15, P6], SchedRW = [WriteFPRec] in {
  def PSEUDO_FDIV_S  : IA64Pseudo<(outs FR:$dst), (ins FR:$lhs, FR:$rhs)>;
  def PSEUDO_FDIV_D  : IA64Pseudo<(outs FR:$dst), (ins FR:$lhs, FR:$rhs)>;
}
let mayRaiseFPException = 1, Constraints = "@earlyclobber $dst",
    Defs = [R14, F6, F7, F11, F12, F13, F14, F15, P6],
    SchedRW = [WriteFPRec] in {
  def PSEUDO_FSQRT_S : IA64Pseudo<(outs FR:$dst), (ins FR:$src)>;
  def PSEUDO_FSQRT_D : IA64Pseudo<(outs FR:$dst), (ins FR:$src)>;
}

// Branch pseudos (lowered to BR_COND_* / MOV_TO_BR + BR_COND_IND_*).
let isBranch = 1, isTerminator = 1, hasSideEffects = 0, SchedRW = [WriteBr] in {
  def PSEUDO_BR_COND : IA64Pseudo<(outs), (ins PR_NO0:$pred, brtarget25:$target),
                                  "", [(IA64br_cond PR_NO0:$pred, bb:$target)]>;
  let isBarrier = 1 in
  def PSEUDO_BR      : IA64Pseudo<(outs), (ins brtarget25:$target),
                                  "", [(br bb:$target)]>;
  let isBarrier = 1, isIndirectBranch = 1, Defs = [B6] in
  def PSEUDO_BR_IND  : IA64Pseudo<(outs), (ins GR:$target),
                                  "", [(brind i64:$target)]>;
}

// Predicated select pseudos (expanded to unconditional false + predicated true).
let isSelect = 1, Constraints = "@earlyclobber $dst" in {
  let SchedRW = [WriteALU] in
  def PSEUDO_SELECT_GR : IA64Pseudo<(outs GR:$dst),
                                    (ins PR_NO0:$pred, GR:$tval, GR:$fval), "",
                                    [(set i64:$dst, (select PR_NO0:$pred, i64:$tval, i64:$fval))]>;
  let SchedRW = [WriteFPMisc] in
  def PSEUDO_SELECT_FR : IA64Pseudo<(outs FR:$dst),
                                    (ins PR_NO0:$pred, FR:$tval, FR:$fval)>;
}

// SSA-safe single-target parallel compare reduction pseudos.
// Tied `$p_out = $p_in` preserves SSA before TwoAddressInstructionPass and
// expands post-RA into native `cmp.*.or` / `cmp.*.and` / `tbit.*.or` /
// `tbit.*.and` targeting `($p, p0)` with an implicit preservation use of `$p`.
let isCompare = 1, hasSideEffects = 0, Constraints = "$p_out = $p_in" in {
  let SchedRW = [WriteCmp] in {
    def PSEUDO_PAR_CMP_RR : IA64Pseudo<
        (outs PR_NO0:$p_out),
        (ins PR_NO0:$p_in, GR:$r2, GR:$r3, i64imm:$opc)>;
    def PSEUDO_PAR_CMP_IR : IA64Pseudo<
        (outs PR_NO0:$p_out),
        (ins PR_NO0:$p_in, simm8:$imm8, GR:$r3, i64imm:$opc)>;
    def PSEUDO_PAR_CMP_Z : IA64Pseudo<
        (outs PR_NO0:$p_out),
        (ins PR_NO0:$p_in, GR:$r3, i64imm:$opc)>;
    def PSEUDO_PAR_PRED : IA64Pseudo<
        (outs PR_NO0:$p_out),
        (ins PR_NO0:$p_in, PR_NO0:$qp, i64imm:$opc)>;
  }
  let SchedRW = [WriteCmpI] in
  def PSEUDO_PAR_TBIT : IA64Pseudo<
      (outs PR_NO0:$p_out),
      (ins PR_NO0:$p_in, GR:$r3, uimm6:$pos6, i64imm:$opc)>;
}

// Windows IA-64 stack probe call (mov r26 = size ;; brl.call b7 = .__chkstk).
let isCall = 1, hasSideEffects = 1, Uses = [R12],
    Defs = [R26, R27, R28, R29, R30, P6, B7, AR64], SchedRW = [WriteBr] in {
  def PSEUDO_CHKSTK     : IA64Pseudo<(outs), (ins i64imm:$size)>;
  def PSEUDO_CHKSTK_REG : IA64Pseudo<(outs), (ins GR:$size)>;
}

// RSE stacked-local save/restore pseudos expanded by IA64RSEFrameFinalizer
// once SaveGpReg / SavePfsReg / SaveRpReg / SaveSpReg / SaveUnatReg are assigned.
let hasSideEffects = 1, SchedRW = [WriteSys] in {
  let Uses = [R1] in
  def PSEUDO_GP_SAVE      : IA64Pseudo<(outs), (ins)>;
  let Defs = [R1] in
  def PSEUDO_GP_RESTORE   : IA64Pseudo<(outs), (ins)>;

  let Uses = [AR64] in
  def PSEUDO_PFS_SAVE     : IA64Pseudo<(outs), (ins)>;
  let Defs = [AR64] in
  def PSEUDO_PFS_RESTORE  : IA64Pseudo<(outs), (ins)>;

  let Uses = [B0] in
  def PSEUDO_RP_SAVE      : IA64Pseudo<(outs), (ins)>;
  let Defs = [B0] in
  def PSEUDO_RP_RESTORE   : IA64Pseudo<(outs), (ins)>;

  let Uses = [R12] in
  def PSEUDO_SP_SAVE      : IA64Pseudo<(outs), (ins)>;
  let Defs = [R12] in
  def PSEUDO_SP_RESTORE   : IA64Pseudo<(outs), (ins)>;

  let Uses = [AR36] in
  def PSEUDO_UNAT_SAVE       : IA64Pseudo<(outs), (ins)>;
  let Defs = [AR36] in
  def PSEUDO_UNAT_RESTORE    : IA64Pseudo<(outs), (ins)>;

  let Uses = [AR36] in
  def PSEUDO_PRIUNAT_SAVE    : IA64Pseudo<(outs), (ins)>;
  let Defs = [AR36] in
  def PSEUDO_PRIUNAT_RESTORE : IA64Pseudo<(outs), (ins)>;

  def PSEUDO_PR_SAVE      : IA64Pseudo<(outs), (ins)>;
  def PSEUDO_PR_RESTORE   : IA64Pseudo<(outs), (ins)>;
  let Uses = [AR65] in
  def PSEUDO_LC_SAVE      : IA64Pseudo<(outs), (ins)>;
  let Defs = [AR65] in
  def PSEUDO_LC_RESTORE   : IA64Pseudo<(outs), (ins)>;
}

// Hardware counted loop counter initialization pseudos (expanded post-RA to
// `mov.i ar.lc = $val` / `mov.i ar.lc = $imm8`).
let hasSideEffects = 1, Defs = [AR65], SchedRW = [WriteSysI] in {
  def PSEUDO_SET_LC     : IA64Pseudo<(outs), (ins GR:$val)>;
  def PSEUDO_SET_LC_IMM : IA64Pseudo<(outs), (ins simm8:$imm8)>;
}

// Frame-index address materialization & register spill/reload pseudos
// eliminated by IA64RegisterInfo::eliminateFrameIndex.
let isReMaterializable = 1, isAsCheapAsAMove = 1, SchedRW = [WriteALU] in
def PSEUDO_FI_ADDR : IA64Pseudo<(outs GR:$dst), (ins i64imm:$fi, i64imm:$off)>;

// Post-RA branch-to-branch copy pseudo (IA-64 has no architectural
// `mov b1 = b2`; expanded via a scratch GR in IA64ExpandPseudoPass).
let SchedRW = [WriteMovToBr] in
def PSEUDO_COPY_BR : IA64Pseudo<(outs BR:$dst), (ins BR:$src)>;

// Architectural register read/write pseudos for llvm.ia64.getreg / setreg / bsp
// (indexed by Microsoft CodeView CV_IA64_* register ID), expanded post-RA in
// IA64ExpandPseudoPass so non-allocatable AR/CR/IP/PSR/PR and indirect registers
// stay out of register allocation while preserving full side-effect ordering.
// PSEUDO_SETREG clobbers R14/R15 so indirect-register index materialization can
// always pick a scratch register disjoint from $val.
let hasSideEffects = 1, SchedRW = [WriteSys] in {
  def PSEUDO_GETREG : IA64Pseudo<(outs GR:$dst), (ins i64imm:$cvreg)>;
  // Include R1 in Defs because __setReg(CV_IA64_IntR1=1025, val) modifies gp,
  // preventing unsafe rematerialization or reordering of R1-dependent ops.
  let Defs = [R1, R14, R15] in
  def PSEUDO_SETREG : IA64Pseudo<(outs), (ins i64imm:$cvreg, GR:$val)>;
}

// Atomic compare-and-exchange pseudos keeping `mov.m ar.ccv = cmp` (and
// `mov.m ar.csd = exch_hi` for 16-byte cmp8xchg16) indivisible across RA.
let mayLoad = 1, mayStore = 1, hasSideEffects = 1, Defs = [AR32],
    SchedRW = [WriteAtomic] in {
  def PSEUDO_CMPXCHG1_ACQ : IA64Pseudo<(outs GR:$dst), (ins GR:$ptr, GR:$cmp, GR:$swap)>;
  def PSEUDO_CMPXCHG2_ACQ : IA64Pseudo<(outs GR:$dst), (ins GR:$ptr, GR:$cmp, GR:$swap)>;
  def PSEUDO_CMPXCHG4_ACQ : IA64Pseudo<(outs GR:$dst), (ins GR:$ptr, GR:$cmp, GR:$swap)>;
  def PSEUDO_CMPXCHG8_ACQ : IA64Pseudo<(outs GR:$dst), (ins GR:$ptr, GR:$cmp, GR:$swap)>;
  def PSEUDO_CMPXCHG1_REL : IA64Pseudo<(outs GR:$dst), (ins GR:$ptr, GR:$cmp, GR:$swap)>;
  def PSEUDO_CMPXCHG2_REL : IA64Pseudo<(outs GR:$dst), (ins GR:$ptr, GR:$cmp, GR:$swap)>;
  def PSEUDO_CMPXCHG4_REL : IA64Pseudo<(outs GR:$dst), (ins GR:$ptr, GR:$cmp, GR:$swap)>;
  def PSEUDO_CMPXCHG8_REL : IA64Pseudo<(outs GR:$dst), (ins GR:$ptr, GR:$cmp, GR:$swap)>;
}

let mayLoad = 1, mayStore = 1, hasSideEffects = 1, Defs = [AR25, AR32],
    SchedRW = [WriteAtomic] in {
  def PSEUDO_CMP8XCHG16_ACQ
      : IA64Pseudo<(outs GR:$dst), (ins GR:$ptr, GR:$exch_hi, GR:$exch_lo, GR:$cmp)>;
  def PSEUDO_CMP8XCHG16_REL
      : IA64Pseudo<(outs GR:$dst), (ins GR:$ptr, GR:$exch_hi, GR:$exch_lo, GR:$cmp)>;
}

let mayStore = 1 in {
  let SchedRW = [WriteStore] in {
    def PSEUDO_ST8_FI       : IA64Pseudo<(outs), (ins GR:$val, i64imm:$fi, i64imm:$off)>;
    let Uses = [AR36], Defs = [AR36] in
    def PSEUDO_ST8_SPILL_FI : IA64Pseudo<(outs), (ins GR:$val, i64imm:$fi, i64imm:$off)>;
    def PSEUDO_STBR_FI      : IA64Pseudo<(outs), (ins BR:$val, i64imm:$fi, i64imm:$off)>;
    def PSEUDO_STPR_FI      : IA64Pseudo<(outs), (ins PR:$val, i64imm:$fi, i64imm:$off)>;
  }
  let SchedRW = [WriteFPStore] in
  def PSEUDO_STF_SPILL_FI   : IA64Pseudo<(outs), (ins FR:$val, i64imm:$fi, i64imm:$off)>;
}

let mayLoad = 1 in {
  let SchedRW = [WriteLoad] in {
    def PSEUDO_LD8_FI       : IA64Pseudo<(outs GR:$val), (ins i64imm:$fi, i64imm:$off)>;
    def PSEUDO_LDBR_FI      : IA64Pseudo<(outs BR:$val), (ins i64imm:$fi, i64imm:$off)>;
    def PSEUDO_LDPR_FI      : IA64Pseudo<(outs PR:$val), (ins i64imm:$fi, i64imm:$off)>;
  }
  let Uses = [AR36], SchedRW = [WriteLoadFill] in
  def PSEUDO_LD8_FILL_FI    : IA64Pseudo<(outs GR:$val), (ins i64imm:$fi, i64imm:$off)>;
  let SchedRW = [WriteFPLoad] in
  def PSEUDO_LDF_FILL_FI    : IA64Pseudo<(outs FR:$val), (ins i64imm:$fi, i64imm:$off)>;
}

// SSA-tied control-speculation check pseudos materialized by
// MachineRegionScheduler (ld*.s -> PSEUDO_CHK_S_*). Kept intact across RA,
// IfConversion, and MachinePredicateRenamer; IA64VLIWBundlerScheduler routes
// PSEUDO_CHK_S_GR to either PSEUDO_CHK_S_M (M-slot) or PSEUDO_CHK_S_I (I-slot),
// and IA64RecoveryEmitter lowers them to hardware chk.s.m / chk.s.i / chk.s
// (FP) + cold recovery stubs. `@earlyclobber $dst` on GR variants enforces
// `DstReg != BaseReg` structurally at the MIR contract level.
let mayLoad = 1, hasSideEffects = 1, IsPredicated = 1, IsPredicableTS = 1,
    isPredicable = 1, SchedRW = [WriteALU] in {
  let Constraints = "@earlyclobber $dst, $dst = $val" in {
    let Unit = UnitA, CheckKind = 1 in
    def PSEUDO_CHK_S_GR
        : IA64Pseudo<(outs GR:$dst),
                     (ins GR:$val, GR:$base, i32imm:$orig_opc, qp_op:$qp)>;
    let Unit = UnitM, SlotClass = 1, CheckKind = 1 in
    def PSEUDO_CHK_S_M
        : IA64Pseudo<(outs GR:$dst),
                     (ins GR:$val, GR:$base, i32imm:$orig_opc, qp_op:$qp)>;
    let Unit = UnitI, SlotClass = 3, CheckKind = 2 in
    def PSEUDO_CHK_S_I
        : IA64Pseudo<(outs GR:$dst),
                     (ins GR:$val, GR:$base, i32imm:$orig_opc, qp_op:$qp)>;

    // 1-hop speculative chain checks:
    //   $alu_first == 0: checks $val = AluOp(ld.s [$base]) and replays
    //                    `ldX $dst = [$base] ;; AluOp $dst = ...`
    //   $alu_first == 1: checks $val = ld.s [AluOp($base)] and replays
    //                    `AluOp $dst = f($base, ...) ;; ldX $dst = [$dst]`
    // `@earlyclobber $dst` structurally guarantees `$dst != $base` and
    // (for binary reg-reg forms) `$dst != $other`.
    let Unit = UnitA, CheckKind = 1 in
    def PSEUDO_CHK_S_CHAIN_IMM_GR
        : IA64Pseudo<(outs GR:$dst),
                     (ins GR:$val, GR:$base, i32imm:$orig_opc, i32imm:$alu_opc,
                          i64imm:$imm1, i64imm:$imm2, i32imm:$alu_first,
                          qp_op:$qp)>;
    let Unit = UnitM, SlotClass = 1, CheckKind = 1 in
    def PSEUDO_CHK_S_CHAIN_IMM_M
        : IA64Pseudo<(outs GR:$dst),
                     (ins GR:$val, GR:$base, i32imm:$orig_opc, i32imm:$alu_opc,
                          i64imm:$imm1, i64imm:$imm2, i32imm:$alu_first,
                          qp_op:$qp)>;
    let Unit = UnitI, SlotClass = 3, CheckKind = 2 in
    def PSEUDO_CHK_S_CHAIN_IMM_I
        : IA64Pseudo<(outs GR:$dst),
                     (ins GR:$val, GR:$base, i32imm:$orig_opc, i32imm:$alu_opc,
                          i64imm:$imm1, i64imm:$imm2, i32imm:$alu_first,
                          qp_op:$qp)>;

    let Unit = UnitA, CheckKind = 1 in
    def PSEUDO_CHK_S_CHAIN_REG_GR
        : IA64Pseudo<(outs GR:$dst),
                     (ins GR:$val, GR:$base, GR:$other, i32imm:$orig_opc,
                          i32imm:$alu_opc, i32imm:$imm1, i32imm:$reg_pos,
                          i32imm:$alu_first, qp_op:$qp)>;
    let Unit = UnitM, SlotClass = 1, CheckKind = 1 in
    def PSEUDO_CHK_S_CHAIN_REG_M
        : IA64Pseudo<(outs GR:$dst),
                     (ins GR:$val, GR:$base, GR:$other, i32imm:$orig_opc,
                          i32imm:$alu_opc, i32imm:$imm1, i32imm:$reg_pos,
                          i32imm:$alu_first, qp_op:$qp)>;
    let Unit = UnitI, SlotClass = 3, CheckKind = 2 in
    def PSEUDO_CHK_S_CHAIN_REG_I
        : IA64Pseudo<(outs GR:$dst),
                     (ins GR:$val, GR:$base, GR:$other, i32imm:$orig_opc,
                          i32imm:$alu_opc, i32imm:$imm1, i32imm:$reg_pos,
                          i32imm:$alu_first, qp_op:$qp)>;
  }
  let Constraints = "$dst = $val", Unit = UnitM, SlotClass = 1, IsFP = 1,
      CheckKind = 1 in
  def PSEUDO_CHK_S_FR
      : IA64Pseudo<(outs FR:$dst),
                   (ins FR:$val, GR:$base, i32imm:$orig_opc, qp_op:$qp)>;
}

// SSA-tied inline data/combined-speculation check-load pseudos materialized by
// MachineRegionScheduler (ld*.a / ld*.sa -> PSEUDO_LD_C_*). Kept intact across
// RA, IfConversion, MachinePredicateRenamer, and RSEFrameFinalizer;
// IA64ExpandPseudo lowers them to hardware ld*.c.clr (or plain non-speculative
// ld* if RA split/spilled the speculative value away from its ALAT register).
// `@earlyclobber $dst` on the GR variant structurally enforces `DstReg != BaseReg`
// so the advanced load never overwrites the check-load base address.
let mayLoad = 1, hasSideEffects = 1, IsPredicated = 1, IsPredicableTS = 1,
    isPredicable = 1, IsCheckLoad = 1, ALATKind = 2, Unit = UnitM,
    SlotClass = 2 in {
  let Constraints = "@earlyclobber $dst, $dst = $val",
      SchedRW = [WriteLoad] in
  def PSEUDO_LD_C_GR
      : IA64Pseudo<(outs GR:$dst),
                   (ins GR:$val, GR:$base, i32imm:$chk_opc, i32imm:$is_nat_spec,
                        qp_op:$qp)>;
  let Constraints = "$dst = $val", IsFP = 1, SchedRW = [WriteFPLoad] in
  def PSEUDO_LD_C_FR
      : IA64Pseudo<(outs FR:$dst),
                   (ins FR:$val, GR:$base, i32imm:$chk_opc, i32imm:$is_nat_spec,
                        qp_op:$qp)>;
}

// CodeGen-only paired floating-point loads enforcing architectural
// opposite-parity FR allocation (`f1` in FR_EVEN, `f2` in FR_ODD, excluding
// hardwired f0/f1 and f1 == f2) across RegisterCoalescer, RAGreedy live-range
// splitting, and recomputeRegClass. Expanded 1:1 to hardware LDFPS/LDFPD/LDFP8
// (Formats M11/M12) by IA64ExpandPseudo after RA.
let mayLoad = 1, IsPredicated = 1, IsPredicableTS = 1, isPredicable = 1,
    IsFP = 1, IsLdfp = 1, Unit = UnitM, SlotClass = 2 in {
  let SchedRW = [WriteFPLoadPair, WriteFPLoad2] in
  def PSEUDO_LDFP
      : IA64Pseudo<(outs FR_EVEN:$f1, FR_ODD:$f2),
                   (ins GR:$r3, i32imm:$real_opc, qp_op:$qp)>;
  let Constraints = "$r3 = $r3_wb", PostIncKind = 1,
      SchedRW = [WriteFPLoadPair, WriteFPLoad2, WriteAdr] in
  def PSEUDO_LDFP_INC
      : IA64Pseudo<(outs FR_EVEN:$f1, FR_ODD:$f2, GR:$r3_wb),
                   (ins GR:$r3, i32imm:$real_opc, qp_op:$qp)>;
}

//===----------------------------------------------------------------------===//
// SelectionDAG Patterns
//===----------------------------------------------------------------------===//

// Constants fitting in 14-bit or 22-bit signed immediates (1-slot A-unit).
let AddedComplexity = 10 in
def : Pat<(i64 simm14_imm:$imm), (ADDS simm14_imm:$imm, (i64 R0))>;
let AddedComplexity = 5 in
def : Pat<(i64 simm22_imm:$imm), (ADDL simm22_imm:$imm, (i64 R0))>;

// Symbol address and function pointer materialization.
def : Pat<(IA64load_global_addr tglobaltlsaddr:$sym), (PSEUDO_LOAD_GLOBAL_ADDR tglobaltlsaddr:$sym)>;
def : Pat<(IA64load_global_addr texternalsym:$sym),   (PSEUDO_LOAD_GLOBAL_ADDR texternalsym:$sym)>;
def : Pat<(IA64load_global_addr tconstpool:$sym),     (PSEUDO_LOAD_GLOBAL_ADDR tconstpool:$sym)>;
def : Pat<(IA64load_global_addr tjumptable:$sym),     (PSEUDO_LOAD_GLOBAL_ADDR tjumptable:$sym)>;
def : Pat<(IA64load_global_addr tblockaddress:$sym),  (PSEUDO_LOAD_GLOBAL_ADDR tblockaddress:$sym)>;
def : Pat<(IA64load_fptr texternalsym:$sym),          (PSEUDO_LOAD_FPTR texternalsym:$sym)>;
let AddedComplexity = 5 in
def : Pat<(add i64:$r2, (IA64get_gp)),                 (ADD i64:$r2, (i64 R1))>;
def : Pat<(IA64get_gp),                                (ADDS 0, (i64 R1))>;

// Integer ALU.
def : Pat<(add i64:$r2, i64:$r3),                  (ADD i64:$r2, i64:$r3)>;
def : Pat<(add i64:$r3, simm14_imm:$imm14),        (ADDS simm14_imm:$imm14, i64:$r3)>;
let AddedComplexity = 10 in
def : Pat<(add (shl i64:$r2, shladd_count:$ct2), i64:$r3),
          (SHLADD i64:$r2, shladd_count:$ct2, i64:$r3)>;
def : Pat<(sub i64:$r2, i64:$r3),                  (SUB i64:$r2, i64:$r3)>;
def : Pat<(sub simm8_imm:$imm8, i64:$r3),          (SUB_IMM simm8_imm:$imm8, i64:$r3)>;
def : Pat<(and i64:$r2, i64:$r3),                  (AND i64:$r2, i64:$r3)>;
def : Pat<(and i64:$r3, simm8_imm:$imm8),          (AND_IMM simm8_imm:$imm8, i64:$r3)>;
def : Pat<(and i64:$r2, (not i64:$r3)),            (ANDCM i64:$r2, i64:$r3)>;
def : Pat<(and (not i64:$r3), simm8_imm:$imm8),    (ANDCM_IMM simm8_imm:$imm8, i64:$r3)>;
def : Pat<(or  i64:$r2, i64:$r3),                  (OR i64:$r2, i64:$r3)>;
def : Pat<(or  i64:$r3, simm8_imm:$imm8),          (OR_IMM simm8_imm:$imm8, i64:$r3)>;
def : Pat<(xor i64:$r2, i64:$r3),                  (XOR i64:$r2, i64:$r3)>;
def : Pat<(xor i64:$r3, simm8_imm:$imm8),          (XOR_IMM simm8_imm:$imm8, i64:$r3)>;

// Variable and constant 64-bit shifts (note SHR / SHR_U take $r2=amt, $r3=val).
def : Pat<(shl i64:$val, i64:$amt), (SHL i64:$val, i64:$amt)>;
def : Pat<(IA64shl i64:$val, i64:$amt), (SHL i64:$val, i64:$amt)>;
def : Pat<(srl i64:$val, i64:$amt), (SHR_U i64:$amt, i64:$val)>;
def : Pat<(sra i64:$val, i64:$amt), (SHR i64:$amt, i64:$val)>;
// Use A-unit shladd r = x, c, r0 for constant left shifts by 1..4 so shifts
// execute on any M/I port (up to 6/cycle) rather than competing for I0 dep.z.
let AddedComplexity = 5 in
def : Pat<(shl i64:$val, shladd_count:$c),
          (SHLADD i64:$val, shladd_count:$c, (i64 R0))>;
def : Pat<(shl i64:$val, uimm6_nz:$c),
          (DEP_Z i64:$val, uimm6_nz:$c, (sub64_xform uimm6_nz:$c))>;
def : Pat<(srl i64:$val, uimm6_nz:$c),
          (EXTR_U i64:$val, uimm6_nz:$c, (sub64_xform uimm6_nz:$c))>;
def : Pat<(sra i64:$val, uimm6_nz:$c),
          (EXTR i64:$val, uimm6_nz:$c, (sub64_xform uimm6_nz:$c))>;
def : Pat<(IA64shrp i64:$r2, i64:$r3, uimm6_timm:$count6),
          (SHRP i64:$r2, i64:$r3, uimm6_timm:$count6)>;

// Sign/zero extension, population count, and bit-counting.
def : Pat<(sext_inreg i64:$r3, i8),  (SXT1 i64:$r3)>;
def : Pat<(sext_inreg i64:$r3, i16), (SXT2 i64:$r3)>;
def : Pat<(sext_inreg i64:$r3, i32), (SXT4 i64:$r3)>;
let AddedComplexity = 5 in {
  def : Pat<(and i64:$r3, 255),        (ZXT1 i64:$r3)>;
  def : Pat<(and i64:$r3, 65535),      (ZXT2 i64:$r3)>;
  // A-unit addp4 r = x, r0 zero-extends bits 31:0 on any M/I port (r0{31:30}=0).
  def : Pat<(and i64:$r3, 4294967295), (ADDP4 i64:$r3, (i64 R0))>;
}
def : Pat<(ctpop i64:$r3), (POPCNT i64:$r3)>;
// cttz(x) = popcnt((x - 1) & ~x): exact for all 64-bit x including x == 0 (64).
def : Pat<(cttz i64:$r3),
          (POPCNT (ANDCM (ADDS -1, i64:$r3), i64:$r3))>;
def : Pat<(cttz_zero_poison i64:$r3),
          (POPCNT (ANDCM (ADDS -1, i64:$r3), i64:$r3))>;
// ctlz_zero_poison(x): normalize unsigned 64-bit x in sf1 (exact 64-bit
// significand, no traps/flags), extract biased exponent (0x1003E - ctlz(x)),
// and subtract from 0x1003E. Uses legal f64 VT over full 82-bit FR hardware.
def : Pat<(ctlz_zero_poison i64:$x),
          (SUB (ADDL 0x1003E, R0),
               (GETF_EXP (f64 (FMA_S1 (f64 (SETF_SIG i64:$x)), (f64 F1), (f64 F0)))))>;

// Integer loads (IA-64 ld1/ld2/ld4 zero-extend to 64 bits).
def : Pat<(i64 (load i64:$ptr)),        (LD8 i64:$ptr)>;
def : Pat<(i64 (extloadi1 i64:$ptr)),   (LD1 i64:$ptr)>;
def : Pat<(i64 (zextloadi8 i64:$ptr)),  (LD1 i64:$ptr)>;
def : Pat<(i64 (extloadi8 i64:$ptr)),   (LD1 i64:$ptr)>;
def : Pat<(i64 (zextloadi16 i64:$ptr)), (LD2 i64:$ptr)>;
def : Pat<(i64 (extloadi16 i64:$ptr)),  (LD2 i64:$ptr)>;
def : Pat<(i64 (zextloadi32 i64:$ptr)), (LD4 i64:$ptr)>;
def : Pat<(i64 (extloadi32 i64:$ptr)),  (LD4 i64:$ptr)>;
def : Pat<(i64 (sextloadi8 i64:$ptr)),  (SXT1 (LD1 i64:$ptr))>;
def : Pat<(i64 (sextloadi16 i64:$ptr)), (SXT2 (LD2 i64:$ptr))>;
def : Pat<(i64 (sextloadi32 i64:$ptr)), (SXT4 (LD4 i64:$ptr))>;

// Integer stores (FmtM4 takes [$r3] = $r2).
def : Pat<(store i64:$val, i64:$ptr),         (ST8 i64:$ptr, i64:$val)>;
def : Pat<(truncstorei8 i64:$val, i64:$ptr),  (ST1 i64:$ptr, i64:$val)>;
def : Pat<(truncstorei16 i64:$val, i64:$ptr), (ST2 i64:$ptr, i64:$val)>;
def : Pat<(truncstorei32 i64:$val, i64:$ptr), (ST4 i64:$ptr, i64:$val)>;

// Floating-point loads and stores.
def : Pat<(f32 (load i64:$ptr)),             (LDFS i64:$ptr)>;
def : Pat<(f64 (load i64:$ptr)),             (LDFD i64:$ptr)>;
def : Pat<(f80 (load i64:$ptr)),             (LDFE i64:$ptr)>;
def : Pat<(f64 (extloadf32 i64:$ptr)),       (LDFS i64:$ptr)>;
def : Pat<(f80 (extloadf32 i64:$ptr)),       (LDFS i64:$ptr)>;
def : Pat<(f80 (extloadf64 i64:$ptr)),       (LDFD i64:$ptr)>;
def : Pat<(store (f32 FR:$val), i64:$ptr),   (STFS i64:$ptr, FR:$val)>;
def : Pat<(store (f64 FR:$val), i64:$ptr),   (STFD i64:$ptr, FR:$val)>;
def : Pat<(store (f80 FR:$val), i64:$ptr),   (STFE i64:$ptr, FR:$val)>;

//===----------------------------------------------------------------------===//
// 64-Bit Packed Integer SIMD Patterns (v8i8, v4i16, v2i32 in GR)
//===----------------------------------------------------------------------===//

// Zero-cost register-class bitcasts between i64, v8i8, v4i16, and v2i32.
foreach DstVT = [i64, v8i8, v4i16, v2i32] in {
  foreach SrcVT = [i64, v8i8, v4i16, v2i32] in {
    if !ne(DstVT, SrcVT) then
      def : Pat<(DstVT (bitconvert SrcVT:$src)),
                (DstVT (COPY_TO_REGCLASS SrcVT:$src, GR))>;
  }
}

// Aligned 64-bit packed SIMD loads, stores, bitwise ops, and selects.
foreach VVT = [v8i8, v4i16, v2i32] in {
  def : Pat<(VVT (load i64:$ptr)),          (LD8 i64:$ptr)>;
  def : Pat<(store VVT:$val, i64:$ptr),     (ST8 i64:$ptr, VVT:$val)>;
  def : Pat<(VVT (and VVT:$r2, VVT:$r3)),   (AND VVT:$r2, VVT:$r3)>;
  def : Pat<(VVT (or  VVT:$r2, VVT:$r3)),   (OR  VVT:$r2, VVT:$r3)>;
  def : Pat<(VVT (xor VVT:$r2, VVT:$r3)),   (XOR VVT:$r2, VVT:$r3)>;
  def : Pat<(VVT (select PR_NO0:$p, VVT:$t, VVT:$f)),
            (PSEUDO_SELECT_GR PR_NO0:$p, VVT:$t, VVT:$f)>;
}

// Parallel multimedia add/sub/saturating/min/max/mul.
def : Pat<(v8i8  (add v8i8:$r2,  v8i8:$r3)),      (PADD1     v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v8i8  (sub v8i8:$r2,  v8i8:$r3)),      (PSUB1     v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v8i8  (saddsat v8i8:$r2, v8i8:$r3)),   (PADD1_SSS v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v8i8  (uaddsat v8i8:$r2, v8i8:$r3)),   (PADD1_UUU v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v8i8  (ssubsat v8i8:$r2, v8i8:$r3)),   (PSUB1_SSS v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v8i8  (usubsat v8i8:$r2, v8i8:$r3)),   (PSUB1_UUU v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v8i8  (umin v8i8:$r2, v8i8:$r3)),      (PMIN1_U   v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v8i8  (umax v8i8:$r2, v8i8:$r3)),      (PMAX1_U   v8i8:$r2,  v8i8:$r3)>;

def : Pat<(v4i16 (add v4i16:$r2, v4i16:$r3)),     (PADD2     v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (sub v4i16:$r2, v4i16:$r3)),     (PSUB2     v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (saddsat v4i16:$r2, v4i16:$r3)), (PADD2_SSS v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (uaddsat v4i16:$r2, v4i16:$r3)), (PADD2_UUU v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (ssubsat v4i16:$r2, v4i16:$r3)), (PSUB2_SSS v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (usubsat v4i16:$r2, v4i16:$r3)), (PSUB2_UUU v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (smin v4i16:$r2, v4i16:$r3)),    (PMIN2     v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (smax v4i16:$r2, v4i16:$r3)),    (PMAX2     v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (mul  v4i16:$r2, v4i16:$r3)),    (PMPYSHR2_U v4i16:$r2, v4i16:$r3, 0)>;

def : Pat<(v2i32 (add v2i32:$r2, v2i32:$r3)),     (PADD4     v2i32:$r2, v2i32:$r3)>;
def : Pat<(v2i32 (sub v2i32:$r2, v2i32:$r3)),     (PSUB4     v2i32:$r2, v2i32:$r3)>;

// Direct hardwired-r0 patterns for zero-vector multimedia operands.
let AddedComplexity = 10 in {
  def : Pat<(v8i8  (IA64pcmp1_gt  ia64_vzero_v8i8,  v8i8:$r3)),  (PCMP1_GT  (v8i8  R0), v8i8:$r3)>;
  def : Pat<(v4i16 (IA64pcmp2_gt  ia64_vzero_v4i16, v4i16:$r3)), (PCMP2_GT  (v4i16 R0), v4i16:$r3)>;
  def : Pat<(v2i32 (IA64pcmp4_gt  ia64_vzero_v2i32, v2i32:$r3)), (PCMP4_GT  (v2i32 R0), v2i32:$r3)>;
  def : Pat<(v8i8  (IA64unpack1_l ia64_vzero_v8i8,  v8i8:$r3)),  (UNPACK1_L (v8i8  R0), v8i8:$r3)>;
  def : Pat<(v8i8  (IA64unpack1_h ia64_vzero_v8i8,  v8i8:$r3)),  (UNPACK1_H (v8i8  R0), v8i8:$r3)>;
  def : Pat<(v4i16 (IA64unpack2_l ia64_vzero_v4i16, v4i16:$r3)), (UNPACK2_L (v4i16 R0), v4i16:$r3)>;
  def : Pat<(v4i16 (IA64unpack2_h ia64_vzero_v4i16, v4i16:$r3)), (UNPACK2_H (v4i16 R0), v4i16:$r3)>;
}

// Target multimedia ISD ops (pcmp, unpack, mix, mux, pmpy2, pmpyshr2, pshl/pshr).
def : Pat<(v8i8  (IA64pcmp1_eq  v8i8:$r2,  v8i8:$r3)),  (PCMP1_EQ  v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v8i8  (IA64pcmp1_gt  v8i8:$r2,  v8i8:$r3)),  (PCMP1_GT  v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v4i16 (IA64pcmp2_eq  v4i16:$r2, v4i16:$r3)), (PCMP2_EQ  v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (IA64pcmp2_gt  v4i16:$r2, v4i16:$r3)), (PCMP2_GT  v4i16:$r2, v4i16:$r3)>;
def : Pat<(v2i32 (IA64pcmp4_eq  v2i32:$r2, v2i32:$r3)), (PCMP4_EQ  v2i32:$r2, v2i32:$r3)>;
def : Pat<(v2i32 (IA64pcmp4_gt  v2i32:$r2, v2i32:$r3)), (PCMP4_GT  v2i32:$r2, v2i32:$r3)>;

def : Pat<(v8i8  (IA64unpack1_l v8i8:$r2,  v8i8:$r3)),  (UNPACK1_L v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v8i8  (IA64unpack1_h v8i8:$r2,  v8i8:$r3)),  (UNPACK1_H v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v4i16 (IA64unpack2_l v4i16:$r2, v4i16:$r3)), (UNPACK2_L v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (IA64unpack2_h v4i16:$r2, v4i16:$r3)), (UNPACK2_H v4i16:$r2, v4i16:$r3)>;
def : Pat<(v2i32 (IA64unpack4_l v2i32:$r2, v2i32:$r3)), (UNPACK4_L v2i32:$r2, v2i32:$r3)>;
def : Pat<(v2i32 (IA64unpack4_h v2i32:$r2, v2i32:$r3)), (UNPACK4_H v2i32:$r2, v2i32:$r3)>;

def : Pat<(v8i8  (IA64mix1_r    v8i8:$r2,  v8i8:$r3)),  (MIX1_R    v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v8i8  (IA64mix1_l    v8i8:$r2,  v8i8:$r3)),  (MIX1_L    v8i8:$r2,  v8i8:$r3)>;
def : Pat<(v4i16 (IA64mix2_r    v4i16:$r2, v4i16:$r3)), (MIX2_R    v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (IA64mix2_l    v4i16:$r2, v4i16:$r3)), (MIX2_L    v4i16:$r2, v4i16:$r3)>;
def : Pat<(v2i32 (IA64mix4_r    v2i32:$r2, v2i32:$r3)), (MIX4_R    v2i32:$r2, v2i32:$r3)>;
def : Pat<(v2i32 (IA64mix4_l    v2i32:$r2, v2i32:$r3)), (MIX4_L    v2i32:$r2, v2i32:$r3)>;

def : Pat<(v8i8  (IA64mux1 v8i8:$r2,  uimm4_timm:$mbt4)), (MUX1 v8i8:$r2,  uimm4_timm:$mbt4)>;
def : Pat<(v4i16 (IA64mux2 v4i16:$r2, uimm8_timm:$mht8)), (MUX2 v4i16:$r2, uimm8_timm:$mht8)>;

def : Pat<(v2i32 (IA64pmpy2_r v4i16:$r2, v4i16:$r3)),     (PMPY2_R v4i16:$r2, v4i16:$r3)>;
def : Pat<(v2i32 (IA64pmpy2_l v4i16:$r2, v4i16:$r3)),     (PMPY2_L v4i16:$r2, v4i16:$r3)>;
def : Pat<(v4i16 (IA64pmpyshr2   v4i16:$r2, v4i16:$r3, pmpyshr_timm:$ct2)),
          (PMPYSHR2   v4i16:$r2, v4i16:$r3, pmpyshr_timm:$ct2)>;
def : Pat<(v4i16 (IA64pmpyshr2_u v4i16:$r2, v4i16:$r3, pmpyshr_timm:$ct2)),
          (PMPYSHR2_U v4i16:$r2, v4i16:$r3, pmpyshr_timm:$ct2)>;

def : Pat<(v4i16 (IA64pshl2_imm   v4i16:$r2, uimm5_timm:$c)), (PSHL2_IMM   v4i16:$r2, uimm5_timm:$c)>;
def : Pat<(v4i16 (IA64pshr2_imm   v4i16:$r3, uimm5_timm:$c)), (PSHR2_IMM   v4i16:$r3, uimm5_timm:$c)>;
def : Pat<(v4i16 (IA64pshr2_u_imm v4i16:$r3, uimm5_timm:$c)), (PSHR2_U_IMM v4i16:$r3, uimm5_timm:$c)>;
def : Pat<(v2i32 (IA64pshl4_imm   v2i32:$r2, uimm5_timm:$c)), (PSHL4_IMM   v2i32:$r2, uimm5_timm:$c)>;
def : Pat<(v2i32 (IA64pshr4_imm   v2i32:$r3, uimm5_timm:$c)), (PSHR4_IMM   v2i32:$r3, uimm5_timm:$c)>;
def : Pat<(v2i32 (IA64pshr4_u_imm v2i32:$r3, uimm5_timm:$c)), (PSHR4_U_IMM v2i32:$r3, uimm5_timm:$c)>;

// Floating-point arithmetic (fma/fms/fnma/fmerge).
def : Pat<(f32 (any_fadd (f32 FR:$a), (f32 FR:$b))), (FMA_S_S0 FR:$a, (f32 F1), FR:$b)>;
def : Pat<(f64 (any_fadd (f64 FR:$a), (f64 FR:$b))), (FMA_D_S0 FR:$a, (f64 F1), FR:$b)>;
def : Pat<(f80 (any_fadd (f80 FR:$a), (f80 FR:$b))), (FMA_S0   FR:$a, (f80 F1), FR:$b)>;

def : Pat<(f32 (any_fsub (f32 FR:$a), (f32 FR:$b))), (FMS_S_S0 FR:$a, (f32 F1), FR:$b)>;
def : Pat<(f64 (any_fsub (f64 FR:$a), (f64 FR:$b))), (FMS_D_S0 FR:$a, (f64 F1), FR:$b)>;
def : Pat<(f80 (any_fsub (f80 FR:$a), (f80 FR:$b))), (FMS_S0   FR:$a, (f80 F1), FR:$b)>;

def : Pat<(f32 (any_fmul (f32 FR:$a), (f32 FR:$b))), (FMA_S_S0 FR:$a, FR:$b, (f32 F0))>;
def : Pat<(f64 (any_fmul (f64 FR:$a), (f64 FR:$b))), (FMA_D_S0 FR:$a, FR:$b, (f64 F0))>;
def : Pat<(f80 (any_fmul (f80 FR:$a), (f80 FR:$b))), (FMA_S0   FR:$a, FR:$b, (f80 F0))>;

def : Pat<(f32 (any_fma (f32 FR:$a), (f32 FR:$b), (f32 FR:$c))), (FMA_S_S0 FR:$a, FR:$b, FR:$c)>;
def : Pat<(f64 (any_fma (f64 FR:$a), (f64 FR:$b), (f64 FR:$c))), (FMA_D_S0 FR:$a, FR:$b, FR:$c)>;
def : Pat<(f80 (any_fma (f80 FR:$a), (f80 FR:$b), (f80 FR:$c))), (FMA_S0   FR:$a, FR:$b, FR:$c)>;

def : Pat<(f32 (fma (f32 FR:$a), (f32 FR:$b), (fneg (f32 FR:$c)))), (FMS_S_S0 FR:$a, FR:$b, FR:$c)>;
def : Pat<(f64 (fma (f64 FR:$a), (f64 FR:$b), (fneg (f64 FR:$c)))), (FMS_D_S0 FR:$a, FR:$b, FR:$c)>;
def : Pat<(f80 (fma (f80 FR:$a), (f80 FR:$b), (fneg (f80 FR:$c)))), (FMS_S0   FR:$a, FR:$b, FR:$c)>;

def : Pat<(f32 (fma (fneg (f32 FR:$a)), (f32 FR:$b), (f32 FR:$c))), (FNMA_S_S0 FR:$a, FR:$b, FR:$c)>;
def : Pat<(f64 (fma (fneg (f64 FR:$a)), (f64 FR:$b), (f64 FR:$c))), (FNMA_D_S0 FR:$a, FR:$b, FR:$c)>;
def : Pat<(f80 (fma (fneg (f80 FR:$a)), (f80 FR:$b), (f80 FR:$c))), (FNMA_S0   FR:$a, FR:$b, FR:$c)>;
def : Pat<(f32 (fma (f32 FR:$a), (fneg (f32 FR:$b)), (f32 FR:$c))), (FNMA_S_S0 FR:$a, FR:$b, FR:$c)>;
def : Pat<(f64 (fma (f64 FR:$a), (fneg (f64 FR:$b)), (f64 FR:$c))), (FNMA_D_S0 FR:$a, FR:$b, FR:$c)>;
def : Pat<(f80 (fma (f80 FR:$a), (fneg (f80 FR:$b)), (f80 FR:$c))), (FNMA_S0   FR:$a, FR:$b, FR:$c)>;

// IEEE-754 exact signed-zero guard for +0.0 addends on fma/fnma: IA-64
// hardware skips fp_add when operand f2 is hardwired f0 (Intel SDM Vol. 3),
// which would return -0.0 instead of +0.0 for (-0.0) + (+0.0). Materialize
// +0.0 in a non-f0 FR via `fmerge.s fTmp = f0, f0` so fp_add executes.
// (Cross-BB COPY $f0 addends are also guarded in IA64OptExt.)
let AddedComplexity = 10 in {
  def : Pat<(f32 (fadd (f32 FR:$a), fpimm_pos0_f32)), (FMA_S_S0 FR:$a, (f32 F1), (FMERGE_S (f32 F0), (f32 F0)))>;
  def : Pat<(f64 (fadd (f64 FR:$a), fpimm_pos0_f64)), (FMA_D_S0 FR:$a, (f64 F1), (FMERGE_S (f64 F0), (f64 F0)))>;
  def : Pat<(f80 (fadd (f80 FR:$a), fpimm_pos0_f80)), (FMA_S0   FR:$a, (f80 F1), (FMERGE_S (f80 F0), (f80 F0)))>;
  def : Pat<(f32 (fadd fpimm_pos0_f32, (f32 FR:$a))), (FMA_S_S0 FR:$a, (f32 F1), (FMERGE_S (f32 F0), (f32 F0)))>;
  def : Pat<(f64 (fadd fpimm_pos0_f64, (f64 FR:$a))), (FMA_D_S0 FR:$a, (f64 F1), (FMERGE_S (f64 F0), (f64 F0)))>;
  def : Pat<(f80 (fadd fpimm_pos0_f80, (f80 FR:$a))), (FMA_S0   FR:$a, (f80 F1), (FMERGE_S (f80 F0), (f80 F0)))>;
  def : Pat<(f32 (fma (f32 FR:$a), (f32 FR:$b), fpimm_pos0_f32)), (FMA_S_S0 FR:$a, FR:$b, (FMERGE_S (f32 F0), (f32 F0)))>;
  def : Pat<(f64 (fma (f64 FR:$a), (f64 FR:$b), fpimm_pos0_f64)), (FMA_D_S0 FR:$a, FR:$b, (FMERGE_S (f64 F0), (f64 F0)))>;
  def : Pat<(f80 (fma (f80 FR:$a), (f80 FR:$b), fpimm_pos0_f80)), (FMA_S0   FR:$a, FR:$b, (FMERGE_S (f80 F0), (f80 F0)))>;
  def : Pat<(f32 (fma (fneg (f32 FR:$a)), (f32 FR:$b), fpimm_pos0_f32)), (FNMA_S_S0 FR:$a, FR:$b, (FMERGE_S (f32 F0), (f32 F0)))>;
  def : Pat<(f64 (fma (fneg (f64 FR:$a)), (f64 FR:$b), fpimm_pos0_f64)), (FNMA_D_S0 FR:$a, FR:$b, (FMERGE_S (f64 F0), (f64 F0)))>;
  def : Pat<(f80 (fma (fneg (f80 FR:$a)), (f80 FR:$b), fpimm_pos0_f80)), (FNMA_S0   FR:$a, FR:$b, (FMERGE_S (f80 F0), (f80 F0)))>;
  def : Pat<(f32 (fma (f32 FR:$a), (fneg (f32 FR:$b)), fpimm_pos0_f32)), (FNMA_S_S0 FR:$a, FR:$b, (FMERGE_S (f32 F0), (f32 F0)))>;
  def : Pat<(f64 (fma (f64 FR:$a), (fneg (f64 FR:$b)), fpimm_pos0_f64)), (FNMA_D_S0 FR:$a, FR:$b, (FMERGE_S (f64 F0), (f64 F0)))>;
  def : Pat<(f80 (fma (f80 FR:$a), (fneg (f80 FR:$b)), fpimm_pos0_f80)), (FNMA_S0   FR:$a, FR:$b, (FMERGE_S (f80 F0), (f80 F0)))>;
  def : Pat<(f32 (fma (f32 FR:$a), fpimm_neg1_f32, fpimm_pos0_f32)), (FNMA_S_S0 FR:$a, (f32 F1), (FMERGE_S (f32 F0), (f32 F0)))>;
  def : Pat<(f64 (fma (f64 FR:$a), fpimm_neg1_f64, fpimm_pos0_f64)), (FNMA_D_S0 FR:$a, (f64 F1), (FMERGE_S (f64 F0), (f64 F0)))>;
  def : Pat<(f80 (fma (f80 FR:$a), fpimm_neg1_f80, fpimm_pos0_f80)), (FNMA_S0   FR:$a, (f80 F1), (FMERGE_S (f80 F0), (f80 F0)))>;
  def : Pat<(f32 (fma fpimm_neg1_f32, (f32 FR:$a), fpimm_pos0_f32)), (FNMA_S_S0 FR:$a, (f32 F1), (FMERGE_S (f32 F0), (f32 F0)))>;
  def : Pat<(f64 (fma fpimm_neg1_f64, (f64 FR:$a), fpimm_pos0_f64)), (FNMA_D_S0 FR:$a, (f64 F1), (FMERGE_S (f64 F0), (f64 F0)))>;
  def : Pat<(f80 (fma fpimm_neg1_f80, (f80 FR:$a), fpimm_pos0_f80)), (FNMA_S0   FR:$a, (f80 F1), (FMERGE_S (f80 F0), (f80 F0)))>;
}

// IEEE-754 exact negation and -1.0 folding into fnma/fms/fma.
// Per Intel SDM Vol. 3, `fnma f1 = f3, f4, f0` (pseudo-op `fnmpy`) skips
// fp_add and rounds -(f3 * f4) directly, preserving signed-zero and rounding
// semantics identically to (-f3) * f4 and single-use -(f3 * f4) in RNE.
let AddedComplexity = 5 in {
  // Negated multiply -> fnma a, b, f0 (eliminates 4-cycle fmerge.ns).
  def : Pat<(f32 (fmul (fneg (f32 FR:$a)), (f32 FR:$b))), (FNMA_S_S0 FR:$a, FR:$b, (f32 F0))>;
  def : Pat<(f64 (fmul (fneg (f64 FR:$a)), (f64 FR:$b))), (FNMA_D_S0 FR:$a, FR:$b, (f64 F0))>;
  def : Pat<(f80 (fmul (fneg (f80 FR:$a)), (f80 FR:$b))), (FNMA_S0   FR:$a, FR:$b, (f80 F0))>;
  def : Pat<(f32 (fmul (f32 FR:$a), (fneg (f32 FR:$b)))), (FNMA_S_S0 FR:$a, FR:$b, (f32 F0))>;
  def : Pat<(f64 (fmul (f64 FR:$a), (fneg (f64 FR:$b)))), (FNMA_D_S0 FR:$a, FR:$b, (f64 F0))>;
  def : Pat<(f80 (fmul (f80 FR:$a), (fneg (f80 FR:$b)))), (FNMA_S0   FR:$a, FR:$b, (f80 F0))>;
  def : Pat<(f32 (ia64_fneg_fmul (f32 FR:$a), (f32 FR:$b))), (FNMA_S_S0 FR:$a, FR:$b, (f32 F0))>;
  def : Pat<(f64 (ia64_fneg_fmul (f64 FR:$a), (f64 FR:$b))), (FNMA_D_S0 FR:$a, FR:$b, (f64 F0))>;
  def : Pat<(f80 (ia64_fneg_fmul (f80 FR:$a), (f80 FR:$b))), (FNMA_S0   FR:$a, FR:$b, (f80 F0))>;
  def : Pat<(f32 (fmul (f32 FR:$a), fpimm_neg1_f32)),     (FNMA_S_S0 FR:$a, (f32 F1), (f32 F0))>;
  def : Pat<(f64 (fmul (f64 FR:$a), fpimm_neg1_f64)),     (FNMA_D_S0 FR:$a, (f64 F1), (f64 F0))>;
  def : Pat<(f80 (fmul (f80 FR:$a), fpimm_neg1_f80)),     (FNMA_S0   FR:$a, (f80 F1), (f80 F0))>;
  def : Pat<(f32 (fmul fpimm_neg1_f32, (f32 FR:$a))),     (FNMA_S_S0 FR:$a, (f32 F1), (f32 F0))>;
  def : Pat<(f64 (fmul fpimm_neg1_f64, (f64 FR:$a))),     (FNMA_D_S0 FR:$a, (f64 F1), (f64 F0))>;
  def : Pat<(f80 (fmul fpimm_neg1_f80, (f80 FR:$a))),     (FNMA_S0   FR:$a, (f80 F1), (f80 F0))>;

  // Add/sub/fma with negation or -1.0 -> fms / fma / fnma.
  def : Pat<(f32 (fadd (f32 FR:$a), (fneg (f32 FR:$b)))), (FMS_S_S0 FR:$a, (f32 F1), FR:$b)>;
  def : Pat<(f64 (fadd (f64 FR:$a), (fneg (f64 FR:$b)))), (FMS_D_S0 FR:$a, (f64 F1), FR:$b)>;
  def : Pat<(f80 (fadd (f80 FR:$a), (fneg (f80 FR:$b)))), (FMS_S0   FR:$a, (f80 F1), FR:$b)>;
  def : Pat<(f32 (fadd (fneg (f32 FR:$b)), (f32 FR:$a))), (FMS_S_S0 FR:$a, (f32 F1), FR:$b)>;
  def : Pat<(f64 (fadd (fneg (f64 FR:$b)), (f64 FR:$a))), (FMS_D_S0 FR:$a, (f64 F1), FR:$b)>;
  def : Pat<(f80 (fadd (fneg (f80 FR:$b)), (f80 FR:$a))), (FMS_S0   FR:$a, (f80 F1), FR:$b)>;
  def : Pat<(f32 (fadd (f32 FR:$a), fpimm_neg1_f32)),     (FMS_S_S0 FR:$a, (f32 F1), (f32 F1))>;
  def : Pat<(f64 (fadd (f64 FR:$a), fpimm_neg1_f64)),     (FMS_D_S0 FR:$a, (f64 F1), (f64 F1))>;
  def : Pat<(f80 (fadd (f80 FR:$a), fpimm_neg1_f80)),     (FMS_S0   FR:$a, (f80 F1), (f80 F1))>;
  def : Pat<(f32 (fadd fpimm_neg1_f32, (f32 FR:$a))),     (FMS_S_S0 FR:$a, (f32 F1), (f32 F1))>;
  def : Pat<(f64 (fadd fpimm_neg1_f64, (f64 FR:$a))),     (FMS_D_S0 FR:$a, (f64 F1), (f64 F1))>;
  def : Pat<(f80 (fadd fpimm_neg1_f80, (f80 FR:$a))),     (FMS_S0   FR:$a, (f80 F1), (f80 F1))>;

  def : Pat<(f32 (fsub (f32 FR:$a), fpimm_neg1_f32)),     (FMA_S_S0 FR:$a, (f32 F1), (f32 F1))>;
  def : Pat<(f64 (fsub (f64 FR:$a), fpimm_neg1_f64)),     (FMA_D_S0 FR:$a, (f64 F1), (f64 F1))>;
  def : Pat<(f80 (fsub (f80 FR:$a), fpimm_neg1_f80)),     (FMA_S0   FR:$a, (f80 F1), (f80 F1))>;
  def : Pat<(f32 (fsub (f32 FR:$a), (fneg (f32 FR:$b)))), (FMA_S_S0 FR:$a, (f32 F1), FR:$b)>;
  def : Pat<(f64 (fsub (f64 FR:$a), (fneg (f64 FR:$b)))), (FMA_D_S0 FR:$a, (f64 F1), FR:$b)>;
  def : Pat<(f80 (fsub (f80 FR:$a), (fneg (f80 FR:$b)))), (FMA_S0   FR:$a, (f80 F1), FR:$b)>;

  def : Pat<(f32 (fma (f32 FR:$a), (f32 FR:$b), fpimm_neg1_f32)), (FMS_S_S0 FR:$a, FR:$b, (f32 F1))>;
  def : Pat<(f64 (fma (f64 FR:$a), (f64 FR:$b), fpimm_neg1_f64)), (FMS_D_S0 FR:$a, FR:$b, (f64 F1))>;
  def : Pat<(f80 (fma (f80 FR:$a), (f80 FR:$b), fpimm_neg1_f80)), (FMS_S0   FR:$a, FR:$b, (f80 F1))>;
  def : Pat<(f32 (fma (f32 FR:$a), fpimm_neg1_f32, (f32 FR:$c))), (FNMA_S_S0 FR:$a, (f32 F1), FR:$c)>;
  def : Pat<(f64 (fma (f64 FR:$a), fpimm_neg1_f64, (f64 FR:$c))), (FNMA_D_S0 FR:$a, (f64 F1), FR:$c)>;
  def : Pat<(f80 (fma (f80 FR:$a), fpimm_neg1_f80, (f80 FR:$c))), (FNMA_S0   FR:$a, (f80 F1), FR:$c)>;
  def : Pat<(f32 (fma fpimm_neg1_f32, (f32 FR:$a), (f32 FR:$c))), (FNMA_S_S0 FR:$a, (f32 F1), FR:$c)>;
  def : Pat<(f64 (fma fpimm_neg1_f64, (f64 FR:$a), (f64 FR:$c))), (FNMA_D_S0 FR:$a, (f64 F1), FR:$c)>;
  def : Pat<(f80 (fma fpimm_neg1_f80, (f80 FR:$a), (f80 FR:$c))), (FNMA_S0   FR:$a, (f80 F1), FR:$c)>;

  // Negated precision conversions -> fnma a, f1, f0.
  def : Pat<(f64 (fpextend (fneg (f32 FR:$a)))),     (FNMA_D_S0 FR:$a, (f64 F1), (f64 F0))>;
  def : Pat<(f80 (fpextend (fneg (f32 FR:$a)))),     (FNMA_S0   FR:$a, (f80 F1), (f80 F0))>;
  def : Pat<(f80 (fpextend (fneg (f64 FR:$a)))),     (FNMA_S0   FR:$a, (f80 F1), (f80 F0))>;
  def : Pat<(f64 (ia64_fneg_fpextend (f32 FR:$a))),  (FNMA_D_S0 FR:$a, (f64 F1), (f64 F0))>;
  def : Pat<(f80 (ia64_fneg_fpextend (f32 FR:$a))),  (FNMA_S0   FR:$a, (f80 F1), (f80 F0))>;
  def : Pat<(f80 (ia64_fneg_fpextend (f64 FR:$a))),  (FNMA_S0   FR:$a, (f80 F1), (f80 F0))>;
  def : Pat<(f32 (fpround  (fneg (f64 FR:$a)))),     (FNMA_S_S0 FR:$a, (f32 F1), (f32 F0))>;
  def : Pat<(f32 (fpround  (fneg (f80 FR:$a)))),     (FNMA_S_S0 FR:$a, (f32 F1), (f32 F0))>;
  def : Pat<(f64 (fpround  (fneg (f80 FR:$a)))),     (FNMA_D_S0 FR:$a, (f64 F1), (f64 F0))>;
  def : Pat<(f32 (ia64_fneg_fpround  (f64 FR:$a))),  (FNMA_S_S0 FR:$a, (f32 F1), (f32 F0))>;
  def : Pat<(f32 (ia64_fneg_fpround  (f80 FR:$a))),  (FNMA_S_S0 FR:$a, (f32 F1), (f32 F0))>;
  def : Pat<(f64 (ia64_fneg_fpround  (f80 FR:$a))),  (FNMA_D_S0 FR:$a, (f64 F1), (f64 F0))>;
}

def : Pat<(f32 (fneg (f32 FR:$a))), (FMERGE_NS FR:$a, FR:$a)>;
def : Pat<(f64 (fneg (f64 FR:$a))), (FMERGE_NS FR:$a, FR:$a)>;
def : Pat<(f80 (fneg (f80 FR:$a))), (FMERGE_NS FR:$a, FR:$a)>;

def : Pat<(f32 (fabs (f32 FR:$a))), (FMERGE_S (f32 F0), FR:$a)>;
def : Pat<(f64 (fabs (f64 FR:$a))), (FMERGE_S (f64 F0), FR:$a)>;
def : Pat<(f80 (fabs (f80 FR:$a))), (FMERGE_S (f80 F0), FR:$a)>;

def : Pat<(f32 (fcopysign (f32 FR:$mag), (f32 FR:$sign))), (FMERGE_S FR:$sign, FR:$mag)>;
def : Pat<(f64 (fcopysign (f64 FR:$mag), (f64 FR:$sign))), (FMERGE_S FR:$sign, FR:$mag)>;
def : Pat<(f80 (fcopysign (f80 FR:$mag), (f80 FR:$sign))), (FMERGE_S FR:$sign, FR:$mag)>;

// FP division, square root, and predicated select.
def : Pat<(f32 (any_fdiv (f32 FR:$a), (f32 FR:$b))), (PSEUDO_FDIV_S FR:$a, FR:$b)>;
def : Pat<(f64 (any_fdiv (f64 FR:$a), (f64 FR:$b))), (PSEUDO_FDIV_D FR:$a, FR:$b)>;
def : Pat<(f32 (any_fsqrt (f32 FR:$a))),             (PSEUDO_FSQRT_S FR:$a)>;
def : Pat<(f64 (any_fsqrt (f64 FR:$a))),             (PSEUDO_FSQRT_D FR:$a)>;

def : Pat<(f32 (select PR_NO0:$p, (f32 FR:$t), (f32 FR:$f))), (PSEUDO_SELECT_FR PR_NO0:$p, FR:$t, FR:$f)>;
def : Pat<(f64 (select PR_NO0:$p, (f64 FR:$t), (f64 FR:$f))), (PSEUDO_SELECT_FR PR_NO0:$p, FR:$t, FR:$f)>;
def : Pat<(f80 (select PR_NO0:$p, (f80 FR:$t), (f80 FR:$f))), (PSEUDO_SELECT_FR PR_NO0:$p, FR:$t, FR:$f)>;

// FP precision conversions (extend / round via fnorm).
def : Pat<(f64 (any_fpextend (f32 FR:$a))), (FMA_D_S0 FR:$a, (f64 F1), (f64 F0))>;
def : Pat<(f80 (any_fpextend (f32 FR:$a))), (FMA_S0   FR:$a, (f80 F1), (f80 F0))>;
def : Pat<(f80 (any_fpextend (f64 FR:$a))), (FMA_S0   FR:$a, (f80 F1), (f80 F0))>;
def : Pat<(f32 (any_fpround  (f64 FR:$a))), (FMA_S_S0 FR:$a, (f32 F1), (f32 F0))>;
def : Pat<(f32 (any_fpround  (f80 FR:$a))), (FMA_S_S0 FR:$a, (f32 F1), (f32 F0))>;
def : Pat<(f64 (any_fpround  (f80 FR:$a))), (FMA_D_S0 FR:$a, (f64 F1), (f64 F0))>;

// Integer <-> FP conversions and bitcasts.
def : Pat<(f32 (any_sint_to_fp i64:$src)),
          (FMA_S_S0 (f80 (FCVT_XF (f80 (SETF_SIG i64:$src)))), (f32 F1), (f32 F0))>;
def : Pat<(f64 (any_sint_to_fp i64:$src)),
          (FMA_D_S0 (f80 (FCVT_XF (f80 (SETF_SIG i64:$src)))), (f64 F1), (f64 F0))>;
def : Pat<(f80 (any_sint_to_fp i64:$src)),
          (FCVT_XF (f80 (SETF_SIG i64:$src)))>;

def : Pat<(f32 (any_uint_to_fp i64:$src)),
          (FMA_S_S0 (f80 (SETF_SIG i64:$src)), (f32 F1), (f32 F0))>;
def : Pat<(f64 (any_uint_to_fp i64:$src)),
          (FMA_D_S0 (f80 (SETF_SIG i64:$src)), (f64 F1), (f64 F0))>;
def : Pat<(f80 (any_uint_to_fp i64:$src)),
          (FMA_S0   (f80 (SETF_SIG i64:$src)), (f80 F1), (f80 F0))>;

def : Pat<(i64 (any_fp_to_sint (f32 FR:$src))), (GETF_SIG (f80 (FCVT_FX_TRUNC_S0 FR:$src)))>;
def : Pat<(i64 (any_fp_to_sint (f64 FR:$src))), (GETF_SIG (f80 (FCVT_FX_TRUNC_S0 FR:$src)))>;
def : Pat<(i64 (any_fp_to_sint (f80 FR:$src))), (GETF_SIG (f80 (FCVT_FX_TRUNC_S0 FR:$src)))>;

def : Pat<(i64 (any_fp_to_uint (f32 FR:$src))), (GETF_SIG (f80 (FCVT_FXU_TRUNC_S0 FR:$src)))>;
def : Pat<(i64 (any_fp_to_uint (f64 FR:$src))), (GETF_SIG (f80 (FCVT_FXU_TRUNC_S0 FR:$src)))>;
def : Pat<(i64 (any_fp_to_uint (f80 FR:$src))), (GETF_SIG (f80 (FCVT_FXU_TRUNC_S0 FR:$src)))>;

def : Pat<(f64 (bitconvert i64:$src)),        (SETF_D i64:$src)>;
def : Pat<(i64 (bitconvert (f64 FR:$src))),   (GETF_D FR:$src)>;

// Target-specific IA-64 intrinsics (IntrinsicsIA64.td).
// Note: int_ia64_ntcurrentteb is selected in IA64ISelDAGToDAG as a chained
// PSEUDO_GETREG(1037) so r13 reads are never hoisted across context switches.
// Note: int_ia64_mulh / int_ia64_umulh are selected in IA64ISelDAGToDAG to
// native virtual-FR SETF_SIG + XMA_{H,HU} + GETF_SIG with in-FR chaining.
def : Pat<(int_ia64_popcnt i64:$r3),          (POPCNT i64:$r3)>;
def : Pat<(int_ia64_mf),                      (MF)>;
def : Pat<(int_ia64_mfa),                     (MF_A)>;
def : Pat<(int_ia64_synci),                   (SYNC_I)>;
def : Pat<(int_ia64_isrlz),                   (SRLZ_I)>;
def : Pat<(int_ia64_dsrlz),                   (SRLZ_D)>;
def : Pat<(int_ia64_invala),                  (INVALA)>;
def : Pat<(int_ia64_fwb),                     (FWB)>;
def : Pat<(int_ia64_flushrs),                 (FLUSHRS)>;
def : Pat<(int_ia64_loadrs),                  (LOADRS)>;
def : Pat<(int_ia64_fc i64:$r3),              (FC i64:$r3)>;
def : Pat<(int_ia64_fci i64:$r3),             (FC_I i64:$r3)>;
def : Pat<(int_ia64_yield),                   (HINT_M 0)>;
def : Pat<(int_ia64_thash i64:$r3),           (THASH i64:$r3)>;
def : Pat<(int_ia64_ttag i64:$r3),            (TTAG i64:$r3)>;
def : Pat<(int_ia64_tpa i64:$r3),             (TPA i64:$r3)>;
def : Pat<(int_ia64_tak i64:$r3),             (TAK i64:$r3)>;
def : Pat<(int_ia64_ptce i64:$r3),            (PTC_E i64:$r3)>;
def : Pat<(int_ia64_ptcl i64:$r3, i64:$r2),   (PTC_L i64:$r3, i64:$r2)>;
def : Pat<(int_ia64_ptcg i64:$r3, i64:$r2),   (PTC_G i64:$r3, i64:$r2)>;
def : Pat<(int_ia64_ptcga i64:$r3, i64:$r2),  (PTC_GA i64:$r3, i64:$r2)>;
def : Pat<(int_ia64_ptri i64:$r3, i64:$r2),   (PTR_I i64:$r3, i64:$r2)>;
def : Pat<(int_ia64_ptrd i64:$r3, i64:$r2),   (PTR_D i64:$r3, i64:$r2)>;
def : Pat<(int_ia64_itcd i64:$r2),            (ITC_D i64:$r2)>;
def : Pat<(int_ia64_itci i64:$r2),            (ITC_I i64:$r2)>;
def : Pat<(int_ia64_itrd i64:$r3, i64:$r2),   (ITR_D i64:$r3, i64:$r2)>;
def : Pat<(int_ia64_itri i64:$r3, i64:$r2),   (ITR_I i64:$r3, i64:$r2)>;
