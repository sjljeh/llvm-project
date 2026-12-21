//===-- IA64InstrFormats.td - IA-64 Instruction Formats ----*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Intel Itanium (IA-64) 41-bit instruction format definitions, TSFlags layout,
// and assembly operand classes (Intel Itanium Architecture SDM, Vol. 3, Ch. 4).
//
// Each instruction occupies a 41-bit slot stored in bits [40:0] of a 64-bit
// `Inst` field (bits [63:41] = 0, Size = 8) so LLVM's FixedLenDecoderEmitter
// generates 64-bit tables per execution unit namespace (DecoderTable{A,M,I,F,B,X}64)
// and CodeEmitterGen returns uint64_t directly.
//
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// Execution Unit Classification (must match IA64::UnitKind in IA64BaseInfo.h)
//===----------------------------------------------------------------------===//

class IA64Unit<bits<3> val> {
  bits<3> Value = val;
}

def UnitNone : IA64Unit<0>;
def UnitM    : IA64Unit<1>;
def UnitI    : IA64Unit<2>;
def UnitF    : IA64Unit<3>;
def UnitB    : IA64Unit<4>;
def UnitL    : IA64Unit<5>;
def UnitX    : IA64Unit<6>;
def UnitA    : IA64Unit<7>;

//===----------------------------------------------------------------------===//
// Assembly Operand Match Classes & Operands
//===----------------------------------------------------------------------===//

def QPredAsmOperand : AsmOperandClass {
  let Name = "QPred";
  let RenderMethod = "addRegOperands";
  let DefaultMethod = "defaultQPredOp";
  let IsOptional = true;
}

def qp_op : PredicateOperand<i1, (ops PR), (ops (i1 P0))> {
  let PrintMethod = "printPredicateOperand";
  let ParserMatchClass = QPredAsmOperand;
  let DecoderMethod = "DecodePRRegisterClass";
}

class IA64ImmAsmOperand<string name, list<AsmOperandClass> supers = [ImmAsmOperand]>
    : AsmOperandClass {
  let Name = name;
  let SuperClasses = supers;
  let RenderMethod = "addImmOperands";
  let DiagnosticType = "Invalid" # name;
}

def Imm64AsmOperand      : IA64ImmAsmOperand<"Imm64">;
def Imm62AsmOperand      : IA64ImmAsmOperand<"Imm62", [Imm64AsmOperand]>;
def SImm22AsmOperand     : IA64ImmAsmOperand<"SImm22", [Imm64AsmOperand]>;
def SImm14AsmOperand     : IA64ImmAsmOperand<"SImm14", [SImm22AsmOperand]>;
def SImm9AsmOperand      : IA64ImmAsmOperand<"SImm9", [SImm14AsmOperand]>;
def SImm8AsmOperand      : IA64ImmAsmOperand<"SImm8", [SImm9AsmOperand]>;
def SImm1AsmOperand      : IA64ImmAsmOperand<"SImm1", [SImm8AsmOperand]>;

def UImm24AsmOperand     : IA64ImmAsmOperand<"UImm24", [Imm64AsmOperand]>;
def UImm21AsmOperand     : IA64ImmAsmOperand<"UImm21", [UImm24AsmOperand]>;
def UImm9AsmOperand      : IA64ImmAsmOperand<"UImm9", [UImm21AsmOperand]>;
def UImm8AsmOperand      : IA64ImmAsmOperand<"UImm8", [UImm9AsmOperand]>;
def UImm7AsmOperand      : IA64ImmAsmOperand<"UImm7", [UImm8AsmOperand]>;
def UImm6AsmOperand      : IA64ImmAsmOperand<"UImm6", [UImm7AsmOperand]>;
def UImm5AsmOperand      : IA64ImmAsmOperand<"UImm5", [UImm6AsmOperand]>;
def UImm4AsmOperand      : IA64ImmAsmOperand<"UImm4", [UImm5AsmOperand]>;
def UImm2AsmOperand      : IA64ImmAsmOperand<"UImm2", [UImm4AsmOperand]>;

def Len6AsmOperand       : IA64ImmAsmOperand<"Len6", [UImm7AsmOperand]>;
def Len4AsmOperand       : IA64ImmAsmOperand<"Len4", [Len6AsmOperand]>;
def Count2AsmOperand     : IA64ImmAsmOperand<"Count2", [Len4AsmOperand]>;
def Count2_3AsmOperand   : IA64ImmAsmOperand<"Count2_3", [Count2AsmOperand]>;
def CCount5AsmOperand    : IA64ImmAsmOperand<"CCount5", [UImm5AsmOperand]>;
def PmpyShrCountAsmOperand : IA64ImmAsmOperand<"PmpyShrCount", [UImm6AsmOperand]>;
def TFImm5AsmOperand     : IA64ImmAsmOperand<"TFImm5", [UImm6AsmOperand]>;
def LfetchStrideAsmOperand : IA64ImmAsmOperand<"LfetchStride", [SImm14AsmOperand]>;
def Inc3AsmOperand       : IA64ImmAsmOperand<"Inc3", [SImm8AsmOperand]>;
def Mask17AsmOperand     : IA64ImmAsmOperand<"Mask17", [Imm64AsmOperand]>;
def Imm44AsmOperand      : IA64ImmAsmOperand<"Imm44", [Imm64AsmOperand]>;
def Tag13AsmOperand      : IA64ImmAsmOperand<"Tag13", [Imm64AsmOperand]>;
def BrTarget25AsmOperand : IA64ImmAsmOperand<"BrTarget25", [Imm64AsmOperand]>;
def BrTarget64AsmOperand : IA64ImmAsmOperand<"BrTarget64", [Imm64AsmOperand]>;

def simm1 : Operand<i64> {
  let ParserMatchClass = SImm1AsmOperand;
  let DecoderMethod = "decodeSImm1";
}

def simm8 : Operand<i64> {
  let ParserMatchClass = SImm8AsmOperand;
  let DecoderMethod = "decodeSImm8";
}

def simm9 : Operand<i64> {
  let ParserMatchClass = SImm9AsmOperand;
  let DecoderMethod = "decodeSImm9";
}

def simm14 : Operand<i64> {
  let ParserMatchClass = SImm14AsmOperand;
  let EncoderMethod = "getSImm14OpValue";
  let DecoderMethod = "decodeSImm14";
}

def simm22 : Operand<i64> {
  let ParserMatchClass = SImm22AsmOperand;
  let EncoderMethod = "getSImm22OpValue";
  let DecoderMethod = "decodeSImm22";
}

def imm64 : Operand<i64> {
  let ParserMatchClass = Imm64AsmOperand;
  let EncoderMethod = "getImm64OpValue";
  let DecoderMethod = "decodeImm64";
}

def imm62 : Operand<i64> {
  let ParserMatchClass = Imm62AsmOperand;
  let EncoderMethod = "getImm62OpValue";
  let DecoderMethod = "decodeImm62";
}

def uimm2 : Operand<i64> { let ParserMatchClass = UImm2AsmOperand; }
def uimm4 : Operand<i64> { let ParserMatchClass = UImm4AsmOperand; }
def uimm5 : Operand<i64> { let ParserMatchClass = UImm5AsmOperand; }
def uimm6 : Operand<i64> { let ParserMatchClass = UImm6AsmOperand; }
def uimm7 : Operand<i64> { let ParserMatchClass = UImm7AsmOperand; }
def uimm8 : Operand<i64> { let ParserMatchClass = UImm8AsmOperand; }
def uimm9 : Operand<i64> { let ParserMatchClass = UImm9AsmOperand; }
def uimm21 : Operand<i64> { let ParserMatchClass = UImm21AsmOperand; }
def uimm24 : Operand<i64> { let ParserMatchClass = UImm24AsmOperand; }

def count2 : Operand<i64> {
  let ParserMatchClass = Count2AsmOperand;
  let EncoderMethod = "getCount2OpValue";
  let DecoderMethod = "decodeCount2";
}

def count2_3 : Operand<i64> {
  let ParserMatchClass = Count2_3AsmOperand;
  let EncoderMethod = "getCount2_3OpValue";
  let DecoderMethod = "decodeCount2_3";
}

def ccount5 : Operand<i64> {
  let ParserMatchClass = CCount5AsmOperand;
  let EncoderMethod = "getCCount5OpValue";
  let DecoderMethod = "decodeCCount5";
}

def pmpyshr_count2 : Operand<i64> {
  let ParserMatchClass = PmpyShrCountAsmOperand;
  let EncoderMethod = "getPmpyShrCountOpValue";
  let DecoderMethod = "decodePmpyShrCount";
}

def tf_imm5 : Operand<i64> {
  let ParserMatchClass = TFImm5AsmOperand;
  let EncoderMethod = "getTFImm5OpValue";
  let DecoderMethod = "decodeTFImm5";
}

def lfetch_stride : Operand<i64> {
  let ParserMatchClass = LfetchStrideAsmOperand;
  let EncoderMethod = "getLfetchStrideOpValue";
  let DecoderMethod = "decodeLfetchStride";
}

def len4 : Operand<i64> {
  let ParserMatchClass = Len4AsmOperand;
  let EncoderMethod = "getLen4OpValue";
  let DecoderMethod = "decodeLen4";
}

def len6 : Operand<i64> {
  let ParserMatchClass = Len6AsmOperand;
  let EncoderMethod = "getLen6OpValue";
  let DecoderMethod = "decodeLen6";
}

def cpos6 : Operand<i64> {
  let ParserMatchClass = UImm6AsmOperand;
  let EncoderMethod = "getCPos6OpValue";
  let DecoderMethod = "decodeCPos6";
}

def inc3 : Operand<i64> {
  let ParserMatchClass = Inc3AsmOperand;
  let EncoderMethod = "getInc3OpValue";
  let DecoderMethod = "decodeInc3";
}

def mask17 : Operand<i64> {
  let ParserMatchClass = Mask17AsmOperand;
  let EncoderMethod = "getMask17OpValue";
  let DecoderMethod = "decodeMask17";
}

def imm44 : Operand<i64> {
  let ParserMatchClass = Imm44AsmOperand;
  let EncoderMethod = "getImm44OpValue";
  let DecoderMethod = "decodeImm44";
}

def tag13 : Operand<i64> {
  let ParserMatchClass = Tag13AsmOperand;
  let EncoderMethod = "getTag13OpValue";
  let DecoderMethod = "decodeTag13";
}

def brtarget25 : Operand<OtherVT> {
  let ParserMatchClass = BrTarget25AsmOperand;
  let EncoderMethod = "getBranchTarget25OpValue";
  let DecoderMethod = "decodeBranchTarget25";
}

def chktarget25m : Operand<OtherVT> {
  let ParserMatchClass = BrTarget25AsmOperand;
  let EncoderMethod = "getChkTarget25MOpValue";
  let DecoderMethod = "decodeBranchTarget25";
}

def chktarget25f : Operand<OtherVT> {
  let ParserMatchClass = BrTarget25AsmOperand;
  let EncoderMethod = "getChkTarget25FOpValue";
  let DecoderMethod = "decodeBranchTarget25";
}

def brtarget64 : Operand<OtherVT> {
  let ParserMatchClass = BrTarget64AsmOperand;
  let EncoderMethod = "getBranchTarget64OpValue";
  let DecoderMethod = "decodeBranchTarget64";
}

//===----------------------------------------------------------------------===//
// Base IA-64 Instruction Classes
//===----------------------------------------------------------------------===//

// Base class for all IA-64 instructions (unpredicated by default; see
// IA64PredInst for predicated instructions with trailing `qp_op:$qp`).
class IA64BaseInst<dag outs, dag ins, string asmstr, IA64Unit unit,
                   string decNS, list<dag> pattern = []> : Instruction {
  field bits<64> Inst;
  field bits<64> SoftFail = 0;

  let Inst{63-41} = 0;
  let Namespace = "IA64";
  let DecoderNamespace = decNS;
  let OutOperandList = outs;
  let InOperandList = ins;
  let AsmString = asmstr;
  let Pattern = pattern;
  let Size = 8;

  // Map encoding unit to the 11-unit DFA itinerary class (overridden to
  // IIC_MLd / IIC_MSt / IIC_I0 / IIC_Nop on specialized formats).
  let Itinerary = !cond(
      !eq(unit.Value, 1): IIC_M,
      !eq(unit.Value, 2): IIC_I,
      !eq(unit.Value, 3): IIC_F,
      !eq(unit.Value, 4): IIC_B,
      !eq(unit.Value, 6): IIC_I,
      !eq(unit.Value, 7): IIC_ALU,
      true: NoItinerary);

  // 41-bit TSFlags fields (must match IA64::TSFlagsBits in IA64BaseInfo.h).
  IA64Unit Unit = unit;
  bit PlaceFirst = 0;
  bit PlaceLast = 0;
  bit PlaceSlot2 = 0;
  bit PlaceStopBefore = 0;
  bit PlaceStopAfter = 0;
  bit IsPredicated = 0;
  bit IsMLX = 0;
  bit IsUncondPredWriter = 0;
  bit IsCheckLoad = 0;
  bit IsFP = 0;
  bits<3> SlotClass = 0; // 0=Any, 1=M0Only, 2=M0M1, 3=I0Only, 4=B0Only, 5=F0F1
  bit IsA9MMALU = 0;
  bit IsModSchedBranch = 0;
  bit IsCountedBranch = 0;
  bit IsDirectBrCond = 0;
  bit IsDualComplementCompare = 0;
  bits<3> ParallelCmpKind = 0; // 0=None, 1=And, 2=Or, 3=AndCm, 4=OrCm, 5=OrAndCm, 6=AndOrCm
  bit IsNopOrHint = 0;
  bit IsLdfp = 0;
  bit IsFPArithFlagWriter = 0;
  bits<3> FPSRStatusField = 0; // 0=None, 1=S0, 2=S1, 3=S2, 4=S3
  bits<3> ALATKind = 0;        // 0=None, 1=Alloc, 2=CheckClr, 3=CheckNC, 4=InvalAll, 5=InvalEntry, 6=Store
  bits<2> SpecKind = 0;        // 0=None, 1=Control, 2=Data, 3=ControlData
  bit IsPredicableTS = 0;
  bits<2> PostIncKind = 0;     // 0=None, 1=Imm, 2=Reg
  bits<3> CheckKind = 0;       // 0=None, 1=ChkSM, 2=ChkSI, 3=ChkAM, 4=ChkAF

  let TSFlags{2-0}   = Unit.Value;
  let TSFlags{3}     = PlaceFirst;
  let TSFlags{4}     = PlaceLast;
  let TSFlags{5}     = PlaceSlot2;
  let TSFlags{6}     = PlaceStopBefore;
  let TSFlags{7}     = PlaceStopAfter;
  let TSFlags{8}     = IsPredicated;
  let TSFlags{9}     = IsMLX;
  let TSFlags{10}    = IsUncondPredWriter;
  let TSFlags{11}    = IsCheckLoad;
  let TSFlags{12}    = IsFP;
  let TSFlags{15-13} = SlotClass;
  let TSFlags{16}    = IsA9MMALU;
  let TSFlags{17}    = IsModSchedBranch;
  let TSFlags{18}    = IsCountedBranch;
  let TSFlags{19}    = IsDirectBrCond;
  let TSFlags{20}    = IsDualComplementCompare;
  let TSFlags{23-21} = ParallelCmpKind;
  let TSFlags{24}    = IsNopOrHint;
  let TSFlags{25}    = IsLdfp;
  let TSFlags{26}    = IsFPArithFlagWriter;
  let TSFlags{29-27} = FPSRStatusField;
  let TSFlags{32-30} = ALATKind;
  let TSFlags{34-33} = SpecKind;
  let TSFlags{35}    = IsPredicableTS;
  let TSFlags{37-36} = PostIncKind;
  let TSFlags{40-38} = CheckKind;

  let hasSideEffects = 0;
  let mayLoad = 0;
  let mayStore = 0;
}

// Predicated IA-64 instruction: appends `qp_op:$qp` as the final input
// operand and maps bits [5:0] to `qp`.
class IA64PredInst<dag oops, dag iops, string asmstr, IA64Unit unit,
                   string decNS, list<dag> pattern = []>
    : IA64BaseInst<oops, !con(iops, (ins qp_op:$qp)), asmstr, unit, decNS,
                   pattern> {
  bits<6> qp;
  let Inst{5-0} = qp;
  let IsPredicated = 1;
  let IsPredicableTS = 1;
}

// Unpredicatable IA-64 instruction: bits [5:0] are hardwired to 0 (p0).
class IA64NoPredInst<dag outs, dag ins, string asmstr, IA64Unit unit,
                     string decNS, list<dag> pattern = []>
    : IA64BaseInst<outs, ins, asmstr, unit, decNS, pattern> {
  let Inst{5-0} = 0b000000;
  let IsPredicated = 0;
  let isUnpredicable = 1;
}

// Pseudo / Meta instruction base class.
class IA64Pseudo<dag outs, dag ins, string asmstr = "",
                 list<dag> pattern = []>
    : IA64BaseInst<outs, ins, asmstr, UnitNone, "", pattern> {
  let isPseudo = 1;
  let isCodeGenOnly = 1;
  let Size = 0;
}

//===----------------------------------------------------------------------===//
// A-Unit Instruction Formats (DecoderNamespace = "A", executes on M or I)
//===----------------------------------------------------------------------===//

// Format A1: Integer ALU reg-reg (op=8, x2a=0, ve=0).
class FmtA1<bits<4> x4, bits<2> x2b, string asmstr, list<dag> pattern = []>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r2, GR:$r3), asmstr, UnitA, "A",
                   pattern> {
  bits<7> r1;
  bits<7> r2;
  bits<7> r3;

  let Inst{40-37} = 0b1000;
  let Inst{36}    = 0b0;
  let Inst{35-34} = 0b00;
  let Inst{33}    = 0b0;
  let Inst{32-29} = x4;
  let Inst{28-27} = x2b;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let SchedRW = [WriteALU];
}

// Format A2: Shift Left and Add (op=8, x2a=0, ve=0, x4=4/6).
class FmtA2<bits<4> x4, string asmstr, list<dag> pattern = []>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r2, count2:$ct2, GR:$r3), asmstr,
                   UnitA, "A", pattern> {
  bits<7> r1;
  bits<7> r2;
  bits<2> ct2;
  bits<7> r3;

  let Inst{40-37} = 0b1000;
  let Inst{36}    = 0b0;
  let Inst{35-34} = 0b00;
  let Inst{33}    = 0b0;
  let Inst{32-29} = x4;
  let Inst{28-27} = ct2;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let SchedRW = [WriteShlAdd];
}

// Format A3: Integer ALU imm8-reg (op=8, x2a=0, ve=0, x4=9/11).
class FmtA3<bits<4> x4, bits<2> x2b, string asmstr, list<dag> pattern = []>
    : IA64PredInst<(outs GR:$r1), (ins simm8:$imm8, GR:$r3), asmstr, UnitA, "A",
                   pattern> {
  bits<7> r1;
  bits<8> imm8;
  bits<7> r3;

  let Inst{40-37} = 0b1000;
  let Inst{36}    = imm8{7};
  let Inst{35-34} = 0b00;
  let Inst{33}    = 0b0;
  let Inst{32-29} = x4;
  let Inst{28-27} = x2b;
  let Inst{26-20} = r3;
  let Inst{19-13} = imm8{6-0};
  let Inst{12-6}  = r1;
  let SchedRW = [WriteALU];
}

// Format A4: Add Imm14 (adds: x2a=2, addp4: x2a=3).
class FmtA4<bits<2> x2a, string asmstr, list<dag> pattern = []>
    : IA64PredInst<(outs GR:$r1), (ins simm14:$imm14, GR:$r3), asmstr, UnitA,
                   "A", pattern> {
  bits<7>  r1;
  bits<14> imm14;
  bits<7>  r3;

  let Inst{40-37} = 0b1000;
  let Inst{36}    = imm14{13};
  let Inst{35-34} = x2a;
  let Inst{33}    = 0b0;
  let Inst{32-27} = imm14{12-7};
  let Inst{26-20} = r3;
  let Inst{19-13} = imm14{6-0};
  let Inst{12-6}  = r1;
  let SchedRW = [WriteALU];
}

// Format A5: Add Imm22 (addl: op=9, r3 is 2-bit GR0_3).
class FmtA5<string asmstr, list<dag> pattern = []>
    : IA64PredInst<(outs GR:$r1), (ins simm22:$imm22, GR0_3:$r3), asmstr, UnitA,
                   "A", pattern> {
  bits<7>  r1;
  bits<22> imm22;
  bits<2>  r3;

  let Inst{40-37} = 0b1001;
  let Inst{36}    = imm22{21};
  let Inst{35-27} = imm22{15-7};
  let Inst{26-22} = imm22{20-16};
  let Inst{21-20} = r3;
  let Inst{19-13} = imm22{6-0};
  let Inst{12-6}  = r1;
  let SchedRW = [WriteALU];
}

// Format A6: Integer Compare reg-reg (op=C/D/E, tb=0, x2=0/1).
class FmtA6<bits<4> op, bits<2> x2, bit ta, bit c, string asmstr>
    : IA64PredInst<(outs PR:$p1, PR:$p2), (ins GR:$r2, GR:$r3), asmstr, UnitA,
                   "A"> {
  bits<6> p1;
  bits<6> p2;
  bits<7> r2;
  bits<7> r3;

  let Inst{40-37} = op;
  let Inst{36}    = 0b0;
  let Inst{35-34} = x2;
  let Inst{33}    = ta;
  let Inst{32-27} = p2;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12}    = c;
  let Inst{11-6}  = p1;
  let isCompare = 1;
  let SchedRW = [WriteCmp, WriteCmp2];
}

// Format A7: Integer Parallel Compare against r0 (op=C/D/E, tb=1, x2=0/1).
class FmtA7<bits<4> op, bits<2> x2, bit ta, bit c, string asmstr>
    : IA64PredInst<(outs PR:$p1, PR:$p2), (ins GR:$r3), asmstr, UnitA, "A"> {
  bits<6> p1;
  bits<6> p2;
  bits<7> r3;

  let Inst{40-37} = op;
  let Inst{36}    = 0b1;
  let Inst{35-34} = x2;
  let Inst{33}    = ta;
  let Inst{32-27} = p2;
  let Inst{26-20} = r3;
  let Inst{19-13} = 0b0000000;
  let Inst{12}    = c;
  let Inst{11-6}  = p1;
  let isCompare = 1;
  let SchedRW = [WriteCmp, WriteCmp2];
}

// Format A8: Integer Compare imm8-reg (op=C/D/E, x2=2/3).
class FmtA8<bits<4> op, bits<2> x2, bit ta, bit c, string asmstr>
    : IA64PredInst<(outs PR:$p1, PR:$p2), (ins simm8:$imm8, GR:$r3), asmstr,
                   UnitA, "A"> {
  bits<6> p1;
  bits<6> p2;
  bits<8> imm8;
  bits<7> r3;

  let Inst{40-37} = op;
  let Inst{36}    = imm8{7};
  let Inst{35-34} = x2;
  let Inst{33}    = ta;
  let Inst{32-27} = p2;
  let Inst{26-20} = r3;
  let Inst{19-13} = imm8{6-0};
  let Inst{12}    = c;
  let Inst{11-6}  = p1;
  let isCompare = 1;
  let SchedRW = [WriteCmp, WriteCmp2];
}

// Format A9: Parallel Multimedia Integer ALU (op=8, x2a=1).
class FmtA9<bit za, bit zb, bits<4> x4, bits<2> x2b, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r2, GR:$r3), asmstr, UnitA, "A"> {
  bits<7> r1;
  bits<7> r2;
  bits<7> r3;

  let Inst{40-37} = 0b1000;
  let Inst{36}    = za;
  let Inst{35-34} = 0b01;
  let Inst{33}    = zb;
  let Inst{32-29} = x4;
  let Inst{28-27} = x2b;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let IsA9MMALU = 1;
  let SchedRW = [WriteMMALU, ReadMM, ReadMM];
}

// Format A10: Parallel Multimedia Shift and Add (pshladd2/pshradd2, op=8,
// za=0, x2a=1, zb=1, ct2d=count-1 where count in 1..3).
class FmtA10<bits<4> x4, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r2, count2_3:$ct2, GR:$r3), asmstr,
                   UnitA, "A"> {
  bits<7> r1;
  bits<7> r2;
  bits<2> ct2;
  bits<7> r3;

  let Inst{40-37} = 0b1000;
  let Inst{36}    = 0b0;
  let Inst{35-34} = 0b01;
  let Inst{33}    = 0b1;
  let Inst{32-29} = x4;
  let Inst{28-27} = ct2;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let IsA9MMALU = 1;
  let SchedRW = [WriteMMALU, ReadMM, ReadMM];
}

//===----------------------------------------------------------------------===//
// M-Unit Instruction Formats (DecoderNamespace = "M")
//===----------------------------------------------------------------------===//

// Format M1: Integer Load (op=4, m=0, x=0).
class FmtM1<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3), asmstr, UnitM, "M"> {
  bits<7> r1;
  bits<7> r3;

  let Inst{40-37} = 0b0100;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = 0b0000000;
  let Inst{12-6}  = r1;
  let mayLoad = 1;
  let SlotClass = 2; // SlotM0M1
  let SchedRW = [WriteLoad];
}

// Format M2: Integer Load with Reg Post-Increment (op=4, m=1, x=0).
class FmtM2<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs GR:$r1, GR:$r3_wb), (ins GR:$r3, GR:$r2), asmstr,
                   UnitM, "M"> {
  bits<7> r1;
  bits<7> r2;
  bits<7> r3;

  let Constraints = "@earlyclobber $r1, $r3 = $r3_wb";
  let Inst{40-37} = 0b0100;
  let Inst{36}    = 0b1;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let mayLoad = 1;
  let SlotClass = 2; // SlotM0M1
  let PostIncKind = 2; // PostInc_Reg
  let SchedRW = [WriteLoad, WriteAdr];
}

// Format M3: Integer Load with Imm9 Post-Increment (op=5).
class FmtM3<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs GR:$r1, GR:$r3_wb), (ins GR:$r3, simm9:$imm9), asmstr,
                   UnitM, "M"> {
  bits<7> r1;
  bits<7> r3;
  bits<9> imm9;

  let Constraints = "@earlyclobber $r1, $r3 = $r3_wb";
  let Inst{40-37} = 0b0101;
  let Inst{36}    = imm9{8};
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = imm9{7};
  let Inst{26-20} = r3;
  let Inst{19-13} = imm9{6-0};
  let Inst{12-6}  = r1;
  let mayLoad = 1;
  let SlotClass = 2; // SlotM0M1
  let PostIncKind = 1; // PostInc_Imm
  let SchedRW = [WriteLoad, WriteAdr];
}

// Format M4: Integer Store (op=4, m=0, x=0).
class FmtM4<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs), (ins GR:$r3, GR:$r2), asmstr, UnitM, "M"> {
  bits<7> r2;
  bits<7> r3;

  let Inst{40-37} = 0b0100;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = 0b0000000;
  let mayStore = 1;
  let ALATKind = 6; // ALAT_Store
  let SchedRW = [WriteStore];
}

// Format M5: Integer Store with Imm9 Post-Increment (op=5).
class FmtM5<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs GR:$r3_wb), (ins GR:$r3, GR:$r2, simm9:$imm9), asmstr,
                   UnitM, "M"> {
  bits<7> r2;
  bits<7> r3;
  bits<9> imm9;

  let Constraints = "$r3 = $r3_wb";
  let Inst{40-37} = 0b0101;
  let Inst{36}    = imm9{8};
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = imm9{7};
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = imm9{6-0};
  let mayStore = 1;
  let ALATKind = 6; // ALAT_Store
  let PostIncKind = 1; // PostInc_Imm
  let SchedRW = [WriteStore];
}

// Format M6: Floating-Point Load (op=6, m=0, x=0).
class FmtM6<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs FR:$f1), (ins GR:$r3), asmstr, UnitM, "M"> {
  bits<7> f1;
  bits<7> r3;

  let Inst{40-37} = 0b0110;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = 0b0000000;
  let Inst{12-6}  = f1;
  let mayLoad = 1;
  let SchedRW = [WriteFPLoad];
}

// Format M7: Floating-Point Load with Reg Post-Increment (op=6, m=1, x=0).
class FmtM7<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs FR:$f1, GR:$r3_wb), (ins GR:$r3, GR:$r2), asmstr,
                   UnitM, "M"> {
  bits<7> f1;
  bits<7> r2;
  bits<7> r3;

  let Constraints = "$r3 = $r3_wb";
  let Inst{40-37} = 0b0110;
  let Inst{36}    = 0b1;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = f1;
  let mayLoad = 1;
  let PostIncKind = 2; // PostInc_Reg
  let SchedRW = [WriteFPLoad, WriteAdr];
}

// Format M8: Floating-Point Load with Imm9 Post-Increment (op=7).
class FmtM8<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs FR:$f1, GR:$r3_wb), (ins GR:$r3, simm9:$imm9), asmstr,
                   UnitM, "M"> {
  bits<7> f1;
  bits<7> r3;
  bits<9> imm9;

  let Constraints = "$r3 = $r3_wb";
  let Inst{40-37} = 0b0111;
  let Inst{36}    = imm9{8};
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = imm9{7};
  let Inst{26-20} = r3;
  let Inst{19-13} = imm9{6-0};
  let Inst{12-6}  = f1;
  let mayLoad = 1;
  let PostIncKind = 1; // PostInc_Imm
  let SchedRW = [WriteFPLoad, WriteAdr];
}

// Format M9: Floating-Point Store (op=6, m=0, x=0).
class FmtM9<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs), (ins GR:$r3, FR:$f2), asmstr, UnitM, "M"> {
  bits<7> f2;
  bits<7> r3;

  let Inst{40-37} = 0b0110;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = f2;
  let Inst{12-6}  = 0b0000000;
  let mayStore = 1;
  let ALATKind = 6; // ALAT_Store
  let SchedRW = [WriteFPStore];
}

// Format M10: Floating-Point Store with Imm9 Post-Increment (op=7).
class FmtM10<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs GR:$r3_wb), (ins GR:$r3, FR:$f2, simm9:$imm9), asmstr,
                   UnitM, "M"> {
  bits<7> f2;
  bits<7> r3;
  bits<9> imm9;

  let Constraints = "$r3 = $r3_wb";
  let Inst{40-37} = 0b0111;
  let Inst{36}    = imm9{8};
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = imm9{7};
  let Inst{26-20} = r3;
  let Inst{19-13} = f2;
  let Inst{12-6}  = imm9{6-0};
  let mayStore = 1;
  let ALATKind = 6; // ALAT_Store
  let PostIncKind = 1; // PostInc_Imm
  let SchedRW = [WriteFPStore];
}

// Format M11: Floating-Point Load Pair (op=6, m=0, x=1).
class FmtM11<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs FR:$f1, FR:$f2), (ins GR:$r3), asmstr, UnitM, "M"> {
  bits<7> f1;
  bits<7> f2;
  bits<7> r3;

  let Inst{40-37} = 0b0110;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b1;
  let Inst{26-20} = r3;
  let Inst{19-13} = f2;
  let Inst{12-6}  = f1;
  let mayLoad = 1;
  let IsFP = 1;
  let IsLdfp = 1;
  let SlotClass = 2; // SlotM0M1
  let Itinerary = IIC_MLd;
  let SchedRW = [WriteFPLoadPair, WriteFPLoad2];
}

// Format M12: Floating-Point Load Pair with Implicit Post-Inc (op=6, m=1, x=1).
class FmtM12<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs FR:$f1, FR:$f2, GR:$r3_wb), (ins GR:$r3), asmstr,
                   UnitM, "M"> {
  bits<7> f1;
  bits<7> f2;
  bits<7> r3;

  let Constraints = "$r3 = $r3_wb";
  let Inst{40-37} = 0b0110;
  let Inst{36}    = 0b1;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b1;
  let Inst{26-20} = r3;
  let Inst{19-13} = f2;
  let Inst{12-6}  = f1;
  let mayLoad = 1;
  let IsFP = 1;
  let IsLdfp = 1;
  let SlotClass = 2; // SlotM0M1
  let Itinerary = IIC_MLd;
  let PostIncKind = 1; // PostInc_Imm
  let SchedRW = [WriteFPLoadPair, WriteFPLoad2, WriteAdr];
}

// Format M13/M14/M15: Line Prefetch (lfetch) and counted lfetch.count.
class FmtM13<bits<6> x6, bits<2> hint, string asmstr, bit d_hi = 0>
    : IA64PredInst<(outs), (ins GR:$r3), asmstr, UnitM, "M"> {
  bits<7> r3;

  let Inst{40-37} = 0b0110;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = 0b0000000;
  let Inst{12}    = d_hi;
  let Inst{11-6}  = 0b000000;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M13 (counted prefetch): lfetch.count [r3], count, stride.
class FmtM13_Count<bits<2> hint, bit d_hi, string asmstr>
    : IA64PredInst<(outs), (ins GR:$r3, len6:$count6, lfetch_stride:$stride5),
                   asmstr, UnitM, "M"> {
  bits<7> r3;
  bits<6> count6;
  bits<5> stride5;

  let Inst{40-37} = 0b0110;
  let Inst{36}    = 0b0;
  let Inst{35-30} = 0b101100;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19}    = 0b1;
  let Inst{18}    = 0b0;
  let Inst{17-13} = stride5;
  let Inst{12}    = d_hi;
  let Inst{11-6}  = count6;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

class FmtM14<bits<6> x6, bits<2> hint, string asmstr, bit d_hi = 0>
    : IA64PredInst<(outs GR:$r3_wb), (ins GR:$r3, GR:$r2), asmstr, UnitM, "M"> {
  bits<7> r2;
  bits<7> r3;

  let Constraints = "$r3 = $r3_wb";
  let Inst{40-37} = 0b0110;
  let Inst{36}    = 0b1;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12}    = d_hi;
  let Inst{11-6}  = 0b000000;
  let PostIncKind = 2; // PostInc_Reg
  let SchedRW = [WriteSys];
}

class FmtM15<bits<6> x6, bits<2> hint, string asmstr, bit d_hi = 0>
    : IA64PredInst<(outs GR:$r3_wb), (ins GR:$r3, simm9:$imm9), asmstr, UnitM,
                   "M"> {
  bits<7> r3;
  bits<9> imm9;

  let Constraints = "$r3 = $r3_wb";
  let Inst{40-37} = 0b0111;
  let Inst{36}    = imm9{8};
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = imm9{7};
  let Inst{26-20} = r3;
  let Inst{19-13} = imm9{6-0};
  let Inst{12}    = d_hi;
  let Inst{11-6}  = 0b000000;
  let PostIncKind = 1; // PostInc_Imm
  let SchedRW = [WriteSys];
}

// Format M16: Exchange / Compare-and-Exchange (op=4, m=0, x=1).
class FmtM16<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3, GR:$r2), asmstr, UnitM, "M"> {
  bits<7> r1;
  bits<7> r2;
  bits<7> r3;

  let Inst{40-37} = 0b0100;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b1;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let mayLoad = 1;
  let mayStore = 1;
  let SlotClass = 2; // SlotM0M1
  let ALATKind = 6;  // ALAT_Store
  let SchedRW = [WriteAtomic];
}

// Format M17: Fetch and Add Immediate (op=4, m=0, x=1).
class FmtM17<bits<6> x6, bits<2> hint, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3, inc3:$inc3), asmstr, UnitM, "M"> {
  bits<7> r1;
  bits<7> r3;
  bits<3> inc3;

  let Inst{40-37} = 0b0100;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = hint;
  let Inst{27}    = 0b1;
  let Inst{26-20} = r3;
  let Inst{19-16} = 0b0000;
  let Inst{15-13} = inc3;
  let Inst{12-6}  = r1;
  let mayLoad = 1;
  let mayStore = 1;
  let SlotClass = 2; // SlotM0M1
  let ALATKind = 6;  // ALAT_Store
  let SchedRW = [WriteAtomic];
}

// Format M18: Set FR from GR (op=6, m=0, x=1).
class FmtM18<bits<6> x6, string asmstr>
    : IA64PredInst<(outs FR:$f1), (ins GR:$r2), asmstr, UnitM, "M"> {
  bits<7> f1;
  bits<7> r2;

  let Inst{40-37} = 0b0110;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = 0b00;
  let Inst{27}    = 0b1;
  let Inst{26-20} = 0b0000000;
  let Inst{19-13} = r2;
  let Inst{12-6}  = f1;
  let isReMaterializable = 1;
  let SchedRW = [WriteSetf];
}

// Format M19: Get GR from FR (op=4, m=0, x=1).
class FmtM19<bits<6> x6, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins FR:$f2), asmstr, UnitM, "M"> {
  bits<7> r1;
  bits<7> f2;

  let Inst{40-37} = 0b0100;
  let Inst{36}    = 0b0;
  let Inst{35-30} = x6;
  let Inst{29-28} = 0b00;
  let Inst{27}    = 0b1;
  let Inst{26-20} = 0b0000000;
  let Inst{19-13} = f2;
  let Inst{12-6}  = r1;
  let SlotClass = 2; // SlotM0M1
  let SchedRW = [WriteGetf];
}

// Format M20/M21: Speculation Check (chk.s.m / chk.s FP, op=1, x3=1/3).
class FmtM20<bits<3> x3, RegisterClass RC, string asmstr>
    : IA64PredInst<(outs), (ins RC:$r2, chktarget25m:$target25), asmstr, UnitM,
                   "M"> {
  bits<7>  r2;
  bits<21> target25;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = target25{20};
  let Inst{35-33} = x3;
  let Inst{32-20} = target25{19-7};
  let Inst{19-13} = r2;
  let Inst{12-6}  = target25{6-0};
  let hasSideEffects = 1;
  let SlotClass = 1; // SlotM0Only
  let CheckKind = 1; // Check_ChkSM
  let SchedRW = [WriteSys];
}

// Format M22/M23: Advanced Load Check (chk.a, op=0, x3=4..7).
class FmtM22<bits<3> x3, RegisterClass RC, string asmstr>
    : IA64PredInst<(outs), (ins RC:$r1, brtarget25:$target25), asmstr, UnitM,
                   "M"> {
  bits<7>  r1;
  bits<21> target25;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = target25{20};
  let Inst{35-33} = x3;
  let Inst{32-13} = target25{19-0};
  let Inst{12-6}  = r1;
  let hasSideEffects = 1;
  let SlotClass = 1; // SlotM0Only
  let SchedRW = [WriteSys];
}

// Format M24: Memory / Serialization Management (op=0, x3=0).
class FmtM24<bits<2> x2, bits<4> x4, string asmstr>
    : IA64PredInst<(outs), (ins), asmstr, UnitM, "M"> {
  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-31} = x2;
  let Inst{30-27} = x4;
  let Inst{26-6}  = 0;
  let hasSideEffects = 1;
  let SlotClass = 1; // SlotM0Only
  let SchedRW = [WriteSys];
}

// Format M25: RSE Flush / Load (flushrs / loadrs, op=0, x3=0, x2=0, unpred).
class FmtM25<bits<4> x4, string asmstr>
    : IA64NoPredInst<(outs), (ins), asmstr, UnitM, "M"> {
  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-31} = 0b00;
  let Inst{30-27} = x4;
  let Inst{26-6}  = 0;
  let PlaceFirst = 1;
  let hasSideEffects = 1;
  let SlotClass = 1; // SlotM0Only
  let SchedRW = [WriteSys];
}

// Format M26/M27: ALAT Entry Invalidate (invala.e r1 / f1, op=0, x3=0, x2=0).
class FmtM26<bits<4> x4, RegisterClass RC, string asmstr>
    : IA64PredInst<(outs), (ins RC:$r1), asmstr, UnitM, "M"> {
  bits<7> r1;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-31} = 0b01;
  let Inst{30-27} = x4;
  let Inst{26-13} = 0;
  let Inst{12-6}  = r1;
  let hasSideEffects = 1;
  let SlotClass = 1; // SlotM0Only
  let ALATKind = 5;  // ALAT_InvalEntry
  let SchedRW = [WriteSys];
}

// Format M28: Flush Cache / Purge TC Entry (fc / fc.i / ptc.e, op=1, x3=0).
class FmtM28<bits<6> x6, string asmstr, bit x = 0>
    : IA64PredInst<(outs), (ins GR:$r3), asmstr, UnitM, "M"> {
  bits<7> r3;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = x;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = r3;
  let Inst{19-6}  = 0;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M29/M32: Move GR to M-AR / CR (op=1, x3=0, x6=0x2A / 0x2C).
class FmtM29<bits<6> x6, RegisterClass DstRC, string asmstr>
    : IA64PredInst<(outs DstRC:$ar3), (ins GR:$r2), asmstr, UnitM, "M"> {
  bits<7> ar3;
  bits<7> r2;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = ar3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = 0b0000000;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M30: Move Imm8 to M-AR (op=0, x3=0, x2=2, x4=8).
class FmtM30<string asmstr>
    : IA64PredInst<(outs AR_M:$ar3), (ins simm8:$imm8), asmstr, UnitM, "M"> {
  bits<7> ar3;
  bits<8> imm8;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = imm8{7};
  let Inst{35-33} = 0b000;
  let Inst{32-31} = 0b10;
  let Inst{30-27} = 0b1000;
  let Inst{26-20} = ar3;
  let Inst{19-13} = imm8{6-0};
  let Inst{12-6}  = 0b0000000;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M31/M33: Move M-AR / CR to GR (op=1, x3=0, x6=0x22 / 0x24).
class FmtM31<bits<6> x6, RegisterClass SrcRC, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins SrcRC:$ar3), asmstr, UnitM, "M"> {
  bits<7> r1;
  bits<7> ar3;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = ar3;
  let Inst{19-13} = 0b0000000;
  let Inst{12-6}  = r1;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M34: Allocate Stack Frame (alloc, op=1, x3=6, unpredicated, first).
class FmtM34<string asmstr>
    : IA64NoPredInst<(outs GR:$r1), (ins uimm7:$sof, uimm7:$sol, uimm4:$sor),
                     asmstr, UnitM, "M"> {
  bits<7> r1;
  bits<7> sof;
  bits<7> sol;
  bits<4> sor;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b110;
  let Inst{32-31} = 0b00;
  let Inst{30-27} = sor;
  let Inst{26-20} = sol;
  let Inst{19-13} = sof;
  let Inst{12-6}  = r1;
  let PlaceFirst = 1;
  let hasSideEffects = 1;
  let SlotClass = 1; // SlotM0Only
  let SchedRW = [WriteAlloc];
}

// Format M35: Move to PSR.l / PSR.um (op=1, x3=0, x6=0x2D / 0x29).
class FmtM35<bits<6> x6, string asmstr>
    : IA64PredInst<(outs), (ins GR:$r2), asmstr, UnitM, "M"> {
  bits<7> r2;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = 0b0000000;
  let Inst{19-13} = r2;
  let Inst{12-6}  = 0b0000000;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M36: Move from PSR / PSR.um (op=1, x3=0, x6=0x25 / 0x21).
class FmtM36<bits<6> x6, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins), asmstr, UnitM, "M"> {
  bits<7> r1;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-13} = 0;
  let Inst{12-6}  = r1;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M37/M48: Break / NOP / Hint (M-unit, op=0, x3=0, x2=0, x4=0/1).
class FmtM37<bits<4> x4, bit y, string asmstr>
    : IA64PredInst<(outs), (ins uimm21:$imm21), asmstr, UnitM, "M"> {
  bits<21> imm21;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = imm21{20};
  let Inst{35-33} = 0b000;
  let Inst{32-31} = 0b00;
  let Inst{30-27} = x4;
  let Inst{26}    = y;
  let Inst{25-6}  = imm21{19-0};
  let SchedRW = [WriteNop];
}

// Format M38/M39/M40: Probe Access (op=1, x3=0).
class FmtM38<bits<6> x6, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3, GR:$r2), asmstr, UnitM, "M"> {
  bits<7> r1;
  bits<7> r2;
  bits<7> r3;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

class FmtM39<bits<6> x6, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3, uimm2:$imm2), asmstr, UnitM,
                   "M"> {
  bits<7> r1;
  bits<7> r3;
  bits<2> imm2;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = r3;
  let Inst{19-15} = 0b00000;
  let Inst{14-13} = imm2;
  let Inst{12-6}  = r1;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

class FmtM40<bits<6> x6, string asmstr>
    : IA64PredInst<(outs), (ins GR:$r3, uimm2:$imm2), asmstr, UnitM, "M"> {
  bits<7> r3;
  bits<2> imm2;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = r3;
  let Inst{19-15} = 0b00000;
  let Inst{14-13} = imm2;
  let Inst{12-6}  = 0b0000000;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M41: Translation Cache Insert (itc.d / itc.i, op=1, x3=0, PlaceLast).
class FmtM41<bits<6> x6, string asmstr>
    : IA64PredInst<(outs), (ins GR:$r2), asmstr, UnitM, "M"> {
  bits<7> r2;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = 0b0000000;
  let Inst{19-13} = r2;
  let Inst{12-6}  = 0b0000000;
  let PlaceLast = 1;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M42: Move to Indirect Register / Translation Register Insert
// (mov reg[r3] = r2, itr.d dtr[r3] = r2, itr.i itr[r3] = r2; op=1, x3=0).
class FmtM42<bits<6> x6, string asmstr>
    : IA64PredInst<(outs), (ins GR:$r3, GR:$r2), asmstr, UnitM, "M"> {
  bits<7> r2;
  bits<7> r3;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = 0b0000000;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M43: Move from Indirect Register (mov r1 = reg[r3]; op=1, x3=0).
class FmtM43<bits<6> x6, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3), asmstr, UnitM, "M"> {
  bits<7> r1;
  bits<7> r3;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = r3;
  let Inst{19-13} = 0b0000000;
  let Inst{12-6}  = r1;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M44: Set/Reset System/User Mask (sum/rum/ssm/rsm, op=0, x3=0).
class FmtM44<bits<4> x4, string asmstr>
    : IA64PredInst<(outs), (ins uimm24:$imm24), asmstr, UnitM, "M"> {
  bits<24> imm24;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = imm24{23};
  let Inst{35-33} = 0b000;
  let Inst{32-31} = imm24{22-21};
  let Inst{30-27} = x4;
  let Inst{26-6}  = imm24{20-0};
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M45: Translation Cache/Register Purge (ptc.l/g/ga, ptr.d/i).
class FmtM45<bits<6> x6, string asmstr>
    : IA64PredInst<(outs), (ins GR:$r3, GR:$r2), asmstr, UnitM, "M"> {
  bits<7> r2;
  bits<7> r3;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = 0b0000000;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

// Format M46: Translation Access (thash, ttag, tpa, tak; op=1, x3=0).
class FmtM46<bits<6> x6, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3), asmstr, UnitM, "M"> {
  bits<7> r1;
  bits<7> r3;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = r3;
  let Inst{19-13} = 0b0000000;
  let Inst{12-6}  = r1;
  let hasSideEffects = 1;
  let SchedRW = [WriteSys];
}

//===----------------------------------------------------------------------===//
// I-Unit Instruction Formats (DecoderNamespace = "I")
//===----------------------------------------------------------------------===//

// Format I1..I7: Multimedia ALU / Variable Shifts (op=7).
// Bits [31:30] = x2c, bits [29:28] = x2b per SDM Vol. 3 Table 4-4.
class FmtI_Op7_RR<bit za, bits<2> x2a, bit zb, bits<2> x2c, bits<2> x2b,
                  string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r2, GR:$r3), asmstr, UnitI, "I"> {
  bits<7> r1;
  bits<7> r2;
  bits<7> r3;

  let Inst{40-37} = 0b0111;
  let Inst{36}    = za;
  let Inst{35-34} = x2a;
  let Inst{33}    = zb;
  let Inst{32}    = 0b0;
  let Inst{31-30} = x2c;
  let Inst{29-28} = x2b;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let SchedRW = [WriteShiftVar];
}

// Format I1: pmpyshr2 / pmpyshr2.u (op=7, za=0, x2a=0, zb=1, ct2d[31:30], x2b[29:28]).
// Per Intel SDM Vol. 3 Table 4-74, count2 in {0, 7, 15, 16} maps to ct2d in {0, 1, 2, 3}.
class FmtI1<bits<2> x2b, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r2, GR:$r3, pmpyshr_count2:$ct2),
                   asmstr, UnitI, "I"> {
  bits<7> r1;
  bits<7> r2;
  bits<7> r3;
  bits<2> ct2;

  let Inst{40-37} = 0b0111;
  let Inst{36}    = 0b0;
  let Inst{35-34} = 0b00;
  let Inst{33}    = 0b1;
  let Inst{32}    = 0b0;
  let Inst{31-30} = ct2;
  let Inst{29-28} = x2b;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let SlotClass = 3; // SlotI0Only
  let Itinerary = IIC_I0;
  let SchedRW = [WriteMul, ReadMM, ReadMM];
}

// Format I3: mux1 (op=7, za=0, x2a=3, zb=0, ve=0, x2c=2, x2b=2).
class FmtI3<string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r2, uimm4:$mbt4), asmstr, UnitI,
                   "I"> {
  bits<7> r1;
  bits<7> r2;
  bits<4> mbt4;

  let Inst{40-37} = 0b0111;
  let Inst{36}    = 0b0;
  let Inst{35-34} = 0b11;
  let Inst{33}    = 0b0;
  let Inst{32}    = 0b0;
  let Inst{31-30} = 0b10;
  let Inst{29-28} = 0b10;
  let Inst{27-24} = 0b0000;
  let Inst{23-20} = mbt4;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let SlotClass = 3; // SlotI0Only
  let Itinerary = IIC_I0;
  let SchedRW = [WriteMMI, ReadMM];
}

// Format I4: mux2 (op=7, za=0, x2a=3, zb=1, ve=0, x2c=2, x2b=2).
class FmtI4<string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r2, uimm8:$mht8), asmstr, UnitI,
                   "I"> {
  bits<7> r1;
  bits<7> r2;
  bits<8> mht8;

  let Inst{40-37} = 0b0111;
  let Inst{36}    = 0b0;
  let Inst{35-34} = 0b11;
  let Inst{33}    = 0b1;
  let Inst{32}    = 0b0;
  let Inst{31-30} = 0b10;
  let Inst{29-28} = 0b10;
  let Inst{27-20} = mht8;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let SlotClass = 3; // SlotI0Only
  let Itinerary = IIC_I0;
  let SchedRW = [WriteMMI, ReadMM];
}

// Format I6: Multimedia Shift Right Fixed (pshr2/pshr4{.u} imm5, op=7,
// x2a=1, ve=0, x2c=0, x2b=1(.u)/3(signed), count5b[18:14]).
class FmtI6<bit za, bit zb, bits<2> x2b, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3, uimm5:$count5), asmstr, UnitI,
                   "I"> {
  bits<7> r1;
  bits<7> r3;
  bits<5> count5;

  let Inst{40-37} = 0b0111;
  let Inst{36}    = za;
  let Inst{35-34} = 0b01;
  let Inst{33}    = zb;
  let Inst{32}    = 0b0;
  let Inst{31-30} = 0b00;
  let Inst{29-28} = x2b;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19}    = 0b0;
  let Inst{18-14} = count5;
  let Inst{13}    = 0b0;
  let Inst{12-6}  = r1;
  let SchedRW = [WriteMMI, ReadMM];
}

// Format I8: Multimedia Shift Left Fixed (pshl2/pshl4 imm5, op=7, x2a=3,
// ve=0, x2c=1, x2b=1, ccount5c[24:20] = 31 - count5).
class FmtI8<bit za, bit zb, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r2, ccount5:$count5), asmstr, UnitI,
                   "I"> {
  bits<7> r1;
  bits<7> r2;
  bits<5> count5;

  let Inst{40-37} = 0b0111;
  let Inst{36}    = za;
  let Inst{35-34} = 0b11;
  let Inst{33}    = zb;
  let Inst{32}    = 0b0;
  let Inst{31-30} = 0b01;
  let Inst{29-28} = 0b01;
  let Inst{27-25} = 0b000;
  let Inst{24-20} = count5;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let SchedRW = [WriteMMI, ReadMM];
}

// Format I9: Bit Strings (popcnt: x2c=2, clz: x2c=3; op=7, za=0, x2a=1, zb=1,
// ve=0, x2b=1).
class FmtI9<string asmstr, bits<2> x2c = 0b10>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3), asmstr, UnitI, "I"> {
  bits<7> r1;
  bits<7> r3;

  let Inst{40-37} = 0b0111;
  let Inst{36}    = 0b0;
  let Inst{35-34} = 0b01;
  let Inst{33}    = 0b1;
  let Inst{32}    = 0b0;
  let Inst{31-30} = x2c;
  let Inst{29-28} = 0b01;
  let Inst{27}    = 0b0;
  let Inst{26-20} = r3;
  let Inst{19-13} = 0b0000000;
  let Inst{12-6}  = r1;
  let SlotClass = 3; // SlotI0Only
  let SchedRW = [WriteShiftVar];
}

// Format I10: Shift Right Pair (shrp, op=5, x2=3, x=0).
class FmtI10<string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r2, GR:$r3, uimm6:$count6), asmstr,
                   UnitI, "I"> {
  bits<7> r1;
  bits<7> r2;
  bits<7> r3;
  bits<6> count6;

  let Inst{40-37} = 0b0101;
  let Inst{36}    = 0b0;
  let Inst{35-34} = 0b11;
  let Inst{33}    = 0b0;
  let Inst{32-27} = count6;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let SchedRW = [WriteShift];
}

// Format I11: Extract (extr.u: y=0, extr: y=1; op=5, x2=1, x=0).
class FmtI11<bit y, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3, uimm6:$pos6, len6:$len6), asmstr,
                   UnitI, "I"> {
  bits<7> r1;
  bits<7> r3;
  bits<6> pos6;
  bits<6> len6;

  let Inst{40-37} = 0b0101;
  let Inst{36}    = 0b0;
  let Inst{35-34} = 0b01;
  let Inst{33}    = 0b0;
  let Inst{32-27} = len6;
  let Inst{26-20} = r3;
  let Inst{19-14} = pos6;
  let Inst{13}    = y;
  let Inst{12-6}  = r1;
  let SchedRW = [WriteShift];
}

// Format I12: Zero and Deposit Reg (dep.z reg, op=5, x2=1, x=1, y=0).
class FmtI12<string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r2, cpos6:$pos6, len6:$len6), asmstr,
                   UnitI, "I"> {
  bits<7> r1;
  bits<7> r2;
  bits<6> pos6;
  bits<6> len6;

  let Inst{40-37} = 0b0101;
  let Inst{36}    = 0b0;
  let Inst{35-34} = 0b01;
  let Inst{33}    = 0b1;
  let Inst{32-27} = len6;
  let Inst{26}    = 0b0;
  let Inst{25-20} = pos6;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let SchedRW = [WriteShift];
}

// Format I13: Zero and Deposit Imm8 (dep.z imm8, op=5, x2=1, x=1, y=1).
class FmtI13<string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins simm8:$imm8, cpos6:$pos6, len6:$len6),
                   asmstr, UnitI, "I"> {
  bits<7> r1;
  bits<8> imm8;
  bits<6> pos6;
  bits<6> len6;

  let Inst{40-37} = 0b0101;
  let Inst{36}    = imm8{7};
  let Inst{35-34} = 0b01;
  let Inst{33}    = 0b1;
  let Inst{32-27} = len6;
  let Inst{26}    = 0b1;
  let Inst{25-20} = pos6;
  let Inst{19-13} = imm8{6-0};
  let Inst{12-6}  = r1;
  let SchedRW = [WriteShift];
}

// Format I14: Deposit Imm1 (dep imm1, op=5, x2=3, x=1).
class FmtI14<string asmstr>
    : IA64PredInst<(outs GR:$r1),
                   (ins simm1:$imm1, GR:$r3, cpos6:$pos6, len6:$len6), asmstr,
                   UnitI, "I"> {
  bits<7> r1;
  bits<1> imm1;
  bits<7> r3;
  bits<6> pos6;
  bits<6> len6;

  let Inst{40-37} = 0b0101;
  let Inst{36}    = imm1;
  let Inst{35-34} = 0b11;
  let Inst{33}    = 0b1;
  let Inst{32-27} = len6;
  let Inst{26-20} = r3;
  let Inst{19-14} = pos6;
  let Inst{13}    = 0b0;
  let Inst{12-6}  = r1;
  let SchedRW = [WriteShift];
}

// Format I15: Deposit Reg-Reg (dep, op=4).
class FmtI15<string asmstr>
    : IA64PredInst<(outs GR:$r1),
                   (ins GR:$r2, GR:$r3, cpos6:$pos6, len4:$len4), asmstr, UnitI,
                   "I"> {
  bits<7> r1;
  bits<7> r2;
  bits<7> r3;
  bits<6> pos6;
  bits<4> len4;

  let Inst{40-37} = 0b0100;
  let Inst{36-31} = pos6;
  let Inst{30-27} = len4;
  let Inst{26-20} = r3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = r1;
  let SchedRW = [WriteShift];
}

// Format I16: Test Bit (tbit, op=5, x2=0, y=0).
class FmtI16<bit tb, bit ta, bit c, string asmstr>
    : IA64PredInst<(outs PR:$p1, PR:$p2), (ins GR:$r3, uimm6:$pos6), asmstr,
                   UnitI, "I"> {
  bits<6> p1;
  bits<6> p2;
  bits<7> r3;
  bits<6> pos6;

  let Inst{40-37} = 0b0101;
  let Inst{36}    = tb;
  let Inst{35-34} = 0b00;
  let Inst{33}    = ta;
  let Inst{32-27} = p2;
  let Inst{26-20} = r3;
  let Inst{19-14} = pos6;
  let Inst{13}    = 0b0;
  let Inst{12}    = c;
  let Inst{11-6}  = p1;
  let isCompare = 1;
  let SchedRW = [WriteCmpI, WriteCmp2];
}

// Format I17: Test NaT (tnat, op=5, x2=0, y=1, pos6=0).
class FmtI17<bit tb, bit ta, bit c, string asmstr>
    : IA64PredInst<(outs PR:$p1, PR:$p2), (ins GR:$r3), asmstr, UnitI, "I"> {
  bits<6> p1;
  bits<6> p2;
  bits<7> r3;

  let Inst{40-37} = 0b0101;
  let Inst{36}    = tb;
  let Inst{35-34} = 0b00;
  let Inst{33}    = ta;
  let Inst{32-27} = p2;
  let Inst{26-20} = r3;
  let Inst{19-14} = 0b000000;
  let Inst{13}    = 0b1;
  let Inst{12}    = c;
  let Inst{11-6}  = p1;
  let isCompare = 1;
  let SchedRW = [WriteCmpI, WriteCmp2];
}

// Format I30 (Rev. 2.3): Test Feature (tf, op=5, x2=0, y=1, x[19]=1,
// imm5b[18:14] encoding imm5 - 32 where imm5 in 32..63).
class FmtI30<bit tb, bit ta, bit c, string asmstr>
    : IA64PredInst<(outs PR:$p1, PR:$p2), (ins tf_imm5:$imm5), asmstr, UnitI,
                   "I"> {
  bits<6> p1;
  bits<6> p2;
  bits<5> imm5;

  let Inst{40-37} = 0b0101;
  let Inst{36}    = tb;
  let Inst{35-34} = 0b00;
  let Inst{33}    = ta;
  let Inst{32-27} = p2;
  let Inst{26-20} = 0b0000000;
  let Inst{19}    = 0b1;
  let Inst{18-14} = imm5;
  let Inst{13}    = 0b1;
  let Inst{12}    = c;
  let Inst{11-6}  = p1;
  let isCompare = 1;
  let SchedRW = [WriteCmpI, WriteCmp2];
}

// Format I18/I19: Break / NOP / Hint (I-unit, op=0, x3=0, x6=0/1).
class FmtI18<bits<6> x6, bit y, string asmstr>
    : IA64PredInst<(outs), (ins uimm21:$imm21), asmstr, UnitI, "I"> {
  bits<21> imm21;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = imm21{20};
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26}    = y;
  let Inst{25-6}  = imm21{19-0};
  let SchedRW = [WriteNop];
}

// Format I20: Speculation Check (chk.s.i, op=0, x3=1).
class FmtI20<string asmstr>
    : IA64PredInst<(outs), (ins GR:$r2, chktarget25m:$target25), asmstr, UnitI,
                   "I"> {
  bits<7>  r2;
  bits<21> target25;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = target25{20};
  let Inst{35-33} = 0b001;
  let Inst{32-20} = target25{19-7};
  let Inst{19-13} = r2;
  let Inst{12-6}  = target25{6-0};
  let hasSideEffects = 1;
  let SlotClass = 3; // SlotI0Only
  let CheckKind = 2; // Check_ChkSI
  let SchedRW = [WriteSysI];
}

// Format I21: Move to BR (mov b1 = r2 / mov.ret b1 = r2, op=0, x3=7).
class FmtI21<bit ih, bit x, bits<2> wh, string asmstr>
    : IA64PredInst<(outs BR:$b1), (ins GR:$r2, tag13:$tag13), asmstr, UnitI,
                   "I"> {
  bits<3> b1;
  bits<7> r2;
  bits<9> tag13;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b111;
  let Inst{32-24} = tag13;
  let Inst{23}    = ih;
  let Inst{22}    = x;
  let Inst{21-20} = wh;
  let Inst{19-13} = r2;
  let Inst{12-9}  = 0b0000;
  let Inst{8-6}   = b1;
  let SlotClass = 3; // SlotI0Only
  let SchedRW = [WriteMovToBr];
}

// Format I22: Move from BR (mov r1 = b2, op=0, x3=0, x6=0x31).
class FmtI22<string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins BR:$b2), asmstr, UnitI, "I"> {
  bits<7> r1;
  bits<3> b2;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = 0b110001;
  let Inst{26-16} = 0;
  let Inst{15-13} = b2;
  let Inst{12-6}  = r1;
  let SlotClass = 3; // SlotI0Only
  let SchedRW = [WriteMovFromBr];
}

// Format I23: Move to PR (mov pr = r2, mask17, op=0, x3=3).
class FmtI23<string asmstr>
    : IA64PredInst<(outs), (ins GR:$r2, mask17:$mask17), asmstr, UnitI, "I"> {
  bits<7>  r2;
  bits<16> mask17; // bits [16:1] of mask17 (bit 0 is always 0/ignored)

  let Inst{40-37} = 0b0000;
  let Inst{36}    = mask17{15};
  let Inst{35-33} = 0b011;
  let Inst{32}    = 0b0;
  let Inst{31-24} = mask17{14-7};
  let Inst{23-20} = 0b0000;
  let Inst{19-13} = r2;
  let Inst{12-6}  = mask17{6-0};
  let hasSideEffects = 1;
  let SlotClass = 3; // SlotI0Only
  let IsPredicableTS = 0;
  let Itinerary = IIC_I0;
  let SchedRW = [WriteSysI];
}

// Format I24: Move to PR.rot (mov pr.rot = imm44, op=0, x3=2).
class FmtI24<string asmstr>
    : IA64PredInst<(outs), (ins imm44:$imm44), asmstr, UnitI, "I"> {
  bits<28> imm44; // bits [43:16] of imm44

  let Inst{40-37} = 0b0000;
  let Inst{36}    = imm44{27};
  let Inst{35-33} = 0b010;
  let Inst{32-6}  = imm44{26-0};
  let hasSideEffects = 1;
  let SlotClass = 3; // SlotI0Only
  let IsPredicableTS = 0;
  let Itinerary = IIC_I0;
  let SchedRW = [WriteSysI];
}

// Format I25: Move from IP / PR (op=0, x3=0, x6=0x30 / 0x33).
class FmtI25<bits<6> x6, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins), asmstr, UnitI, "I"> {
  bits<7> r1;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-13} = 0;
  let Inst{12-6}  = r1;
  let hasSideEffects = 1;
  let SlotClass = 3; // SlotI0Only
  let SchedRW = [WriteSysI];
}

// Format I26: Move GR to I-AR (op=0, x3=0, x6=0x2A).
class FmtI26<string asmstr>
    : IA64PredInst<(outs AR_I:$ar3), (ins GR:$r2), asmstr, UnitI, "I"> {
  bits<7> ar3;
  bits<7> r2;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = 0b101010;
  let Inst{26-20} = ar3;
  let Inst{19-13} = r2;
  let Inst{12-6}  = 0b0000000;
  let hasSideEffects = 1;
  let SlotClass = 3; // SlotI0Only
  let SchedRW = [WriteSysI];
}

// Format I27: Move Imm8 to I-AR (op=0, x3=0, x6=0x0A).
class FmtI27<string asmstr>
    : IA64PredInst<(outs AR_I:$ar3), (ins simm8:$imm8), asmstr, UnitI, "I"> {
  bits<7> ar3;
  bits<8> imm8;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = imm8{7};
  let Inst{35-33} = 0b000;
  let Inst{32-27} = 0b001010;
  let Inst{26-20} = ar3;
  let Inst{19-13} = imm8{6-0};
  let Inst{12-6}  = 0b0000000;
  let hasSideEffects = 1;
  let SlotClass = 3; // SlotI0Only
  let SchedRW = [WriteSysI];
}

// Format I28: Move I-AR to GR (op=0, x3=0, x6=0x32).
class FmtI28<string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins AR_I:$ar3), asmstr, UnitI, "I"> {
  bits<7> r1;
  bits<7> ar3;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = 0b110010;
  let Inst{26-20} = ar3;
  let Inst{19-13} = 0b0000000;
  let Inst{12-6}  = r1;
  let hasSideEffects = 1;
  let SlotClass = 3; // SlotI0Only
  let SchedRW = [WriteSysI];
}

// Format I29: Sign/Zero Extend and Compute Zero Index (op=0, x3=0).
class FmtI29<bits<6> x6, string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins GR:$r3), asmstr, UnitI, "I"> {
  bits<7> r1;
  bits<7> r3;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26-20} = r3;
  let Inst{19-13} = 0b0000000;
  let Inst{12-6}  = r1;
  let SchedRW = [WriteShift];
}

//===----------------------------------------------------------------------===//
// F-Unit Instruction Formats (DecoderNamespace = "F")
//===----------------------------------------------------------------------===//

// Format F1: Floating-Point Multiply-Add (fma/fms/fnma, op=8..D).
class FmtF1<bits<4> op, bit x, bits<2> sf, string asmstr>
    : IA64PredInst<(outs FR:$f1), (ins FR:$f3, FR:$f4, FR:$f2), asmstr, UnitF,
                   "F"> {
  bits<7> f1;
  bits<7> f2;
  bits<7> f3;
  bits<7> f4;

  let Inst{40-37} = op;
  let Inst{36}    = x;
  let Inst{35-34} = sf;
  let Inst{33-27} = f4;
  let Inst{26-20} = f3;
  let Inst{19-13} = f2;
  let Inst{12-6}  = f1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let IsFPArithFlagWriter = 1;
  let FPSRStatusField = !add(sf, 1);
  let IsPredicableTS = !if(!eq(sf, 1), 0, 1);
  let mayRaiseFPException = 1;
  let SchedRW = [WriteFMAC];
}

// Format F2/F3: Fixed-Point Multiply-Add (xma, op=E, x=1) & fselect (op=E, x=0).
class FmtF2<bit x, bits<2> x2, string asmstr>
    : IA64PredInst<(outs FR:$f1), (ins FR:$f3, FR:$f4, FR:$f2), asmstr, UnitF,
                   "F"> {
  bits<7> f1;
  bits<7> f2;
  bits<7> f3;
  bits<7> f4;

  let Inst{40-37} = 0b1110;
  let Inst{36}    = x;
  let Inst{35-34} = x2;
  let Inst{33-27} = f4;
  let Inst{26-20} = f3;
  let Inst{19-13} = f2;
  let Inst{12-6}  = f1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let SchedRW = [WriteXMA];
}

// Format F4: Floating-Point Compare (fcmp, op=4).
class FmtF4<bit rb, bits<2> sf, bit ra, bit ta, string asmstr>
    : IA64PredInst<(outs PR:$p1, PR:$p2), (ins FR:$f2, FR:$f3), asmstr, UnitF,
                   "F"> {
  bits<6> p1;
  bits<6> p2;
  bits<7> f2;
  bits<7> f3;

  let Inst{40-37} = 0b0100;
  let Inst{36}    = rb;
  let Inst{35-34} = sf;
  let Inst{33}    = ra;
  let Inst{32-27} = p2;
  let Inst{26-20} = f3;
  let Inst{19-13} = f2;
  let Inst{12}    = ta;
  let Inst{11-6}  = p1;
  let isCompare = 1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let IsUncondPredWriter = ta;
  let IsDualComplementCompare = 1;
  let IsFPArithFlagWriter = 1;
  let FPSRStatusField = !add(sf, 1);
  let IsPredicableTS = 0;
  let mayRaiseFPException = 1;
  let SchedRW = [WriteFPCmp, WriteFPCmp2];
}

// Format F5: Floating-Point Class (fclass.m / fclass.m.unc, op=5).
class FmtF5<bit ta, string asmstr>
    : IA64PredInst<(outs PR:$p1, PR:$p2), (ins FR:$f2, uimm9:$fclass9), asmstr,
                   UnitF, "F"> {
  bits<6> p1;
  bits<6> p2;
  bits<7> f2;
  bits<9> fclass9;

  let Inst{40-37} = 0b0101;
  let Inst{36-35} = 0b00;
  let Inst{34-33} = fclass9{1-0};
  let Inst{32-27} = p2;
  let Inst{26-20} = fclass9{8-2};
  let Inst{19-13} = f2;
  let Inst{12}    = ta;
  let Inst{11-6}  = p1;
  let isCompare = 1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let IsUncondPredWriter = ta;
  let IsDualComplementCompare = 1;
  let SchedRW = [WriteFPCmp, WriteFPCmp2];
}

// Format F6: FP Reciprocal Approximation (frcpa op=0, fprcpa op=1; q=0, x=1).
class FmtF6<bits<2> sf, string asmstr, bits<4> op = 0b0000>
    : IA64PredInst<(outs FR:$f1, PR:$p2), (ins FR:$f2, FR:$f3), asmstr, UnitF,
                   "F"> {
  bits<7> f1;
  bits<6> p2;
  bits<7> f2;
  bits<7> f3;

  let Inst{40-37} = op;
  let Inst{36}    = 0b0;
  let Inst{35-34} = sf;
  let Inst{33}    = 0b1;
  let Inst{32-27} = p2;
  let Inst{26-20} = f3;
  let Inst{19-13} = f2;
  let Inst{12-6}  = f1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let IsUncondPredWriter = 1;
  let IsFPArithFlagWriter = 1;
  let FPSRStatusField = !add(sf, 1);
  let IsPredicableTS = 0;
  let mayRaiseFPException = 1;
  let SchedRW = [WriteFPRec, WriteFPCmp2];
}

// Format F7: FP Reciprocal Sqrt Approx (frsqrta op=0, fprsqrta op=1; q=1, x=1).
class FmtF7<bits<2> sf, string asmstr, bits<4> op = 0b0000>
    : IA64PredInst<(outs FR:$f1, PR:$p2), (ins FR:$f3), asmstr, UnitF, "F"> {
  bits<7> f1;
  bits<6> p2;
  bits<7> f3;

  let Inst{40-37} = op;
  let Inst{36}    = 0b1;
  let Inst{35-34} = sf;
  let Inst{33}    = 0b1;
  let Inst{32-27} = p2;
  let Inst{26-20} = f3;
  let Inst{19-13} = 0b0000000;
  let Inst{12-6}  = f1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let IsUncondPredWriter = 1;
  let IsFPArithFlagWriter = 1;
  let FPSRStatusField = !add(sf, 1);
  let IsPredicableTS = 0;
  let mayRaiseFPException = 1;
  let SchedRW = [WriteFPRec, WriteFPCmp2];
}

// Format F8: FP Min/Max & Parallel FP Min/Max/Compare (op=0/1, x=0, sf[35:34]).
class FmtF8<bits<2> sf, bits<6> x6, string asmstr, bits<4> op = 0b0000>
    : IA64PredInst<(outs FR:$f1), (ins FR:$f2, FR:$f3), asmstr, UnitF, "F"> {
  bits<7> f1;
  bits<7> f2;
  bits<7> f3;

  let Inst{40-37} = op;
  let Inst{36}    = 0b0;
  let Inst{35-34} = sf;
  let Inst{33}    = 0b0;
  let Inst{32-27} = x6;
  let Inst{26-20} = f3;
  let Inst{19-13} = f2;
  let Inst{12-6}  = f1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let IsFPArithFlagWriter = 1;
  let FPSRStatusField = !add(sf, 1);
  let IsPredicableTS = !if(!eq(sf, 1), 0, 1);
  let mayRaiseFPException = 1;
  let SchedRW = [WriteFPMisc];
}

// Format F9: FP Merge / Logical / Mix / Pack / Swap / Sxt (op=0/1, x=0, sf=0).
class FmtF9<bits<6> x6, string asmstr, bits<4> op = 0b0000>
    : IA64PredInst<(outs FR:$f1), (ins FR:$f2, FR:$f3), asmstr, UnitF, "F"> {
  bits<7> f1;
  bits<7> f2;
  bits<7> f3;

  let Inst{40-37} = op;
  let Inst{36}    = 0b0;
  let Inst{35-34} = 0b00;
  let Inst{33}    = 0b0;
  let Inst{32-27} = x6;
  let Inst{26-20} = f3;
  let Inst{19-13} = f2;
  let Inst{12-6}  = f1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let SchedRW = [WriteFPMisc];
}

// Format F10/F11: FP <-> Fixed-Point Convert (scalar op=0, parallel op=1; x=0).
class FmtF10<bits<2> sf, bits<6> x6, string asmstr, bits<4> op = 0b0000>
    : IA64PredInst<(outs FR:$f1), (ins FR:$f2), asmstr, UnitF, "F"> {
  bits<7> f1;
  bits<7> f2;

  let Inst{40-37} = op;
  let Inst{36}    = 0b0;
  let Inst{35-34} = sf;
  let Inst{33}    = 0b0;
  let Inst{32-27} = x6;
  let Inst{26-20} = 0b0000000;
  let Inst{19-13} = f2;
  let Inst{12-6}  = f1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let IsFPArithFlagWriter = 1;
  let FPSRStatusField = !add(sf, 1);
  let IsPredicableTS = !if(!eq(sf, 1), 0, 1);
  let mayRaiseFPException = 1;
  let SchedRW = [WriteFMAC];
}

// Format F12: Set FP Controls (fsetc, op=0, x=0, x6=0x04).
class FmtF12<bits<2> sf, string asmstr>
    : IA64PredInst<(outs), (ins uimm7:$amask7, uimm7:$omask7), asmstr, UnitF,
                   "F"> {
  bits<7> amask7;
  bits<7> omask7;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-34} = sf;
  let Inst{33}    = 0b0;
  let Inst{32-27} = 0b000100;
  let Inst{26-20} = omask7;
  let Inst{19-13} = amask7;
  let Inst{12-6}  = 0b0000000;
  let hasSideEffects = 1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let FPSRStatusField = !add(sf, 1);
  let SchedRW = [WriteSysF];
}

// Format F13: Clear FP Flags (fclrf, op=0, x=0, x6=0x05).
class FmtF13<bits<2> sf, string asmstr>
    : IA64PredInst<(outs), (ins), asmstr, UnitF, "F"> {
  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35-34} = sf;
  let Inst{33}    = 0b0;
  let Inst{32-27} = 0b000101;
  let Inst{26-6}  = 0;
  let hasSideEffects = 1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let FPSRStatusField = !add(sf, 1);
  let SchedRW = [WriteSysF];
}

// Format F14: Check FP Flags (fchkf, op=0, x=0, x6=0x08).
class FmtF14<bits<2> sf, string asmstr>
    : IA64PredInst<(outs), (ins chktarget25f:$target25), asmstr, UnitF, "F"> {
  bits<21> target25;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = target25{20};
  let Inst{35-34} = sf;
  let Inst{33}    = 0b0;
  let Inst{32-27} = 0b001000;
  let Inst{26}    = 0b0;
  let Inst{25-6}  = target25{19-0};
  let hasSideEffects = 1;
  let IsFP = 1;
  let SlotClass = 5; // SlotF0F1
  let FPSRStatusField = !add(sf, 1);
  let SchedRW = [WriteSysF];
}

// Format F15/F16: Break / NOP / Hint (F-unit, op=0, x=0, x6=0/1).
class FmtF15<bits<6> x6, bit y, string asmstr>
    : IA64PredInst<(outs), (ins uimm21:$imm21), asmstr, UnitF, "F"> {
  bits<21> imm21;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = imm21{20};
  let Inst{35-34} = 0b00;
  let Inst{33}    = 0b0;
  let Inst{32-27} = x6;
  let Inst{26}    = y;
  let Inst{25-6}  = imm21{19-0};
  let SchedRW = [WriteNop];
}

//===----------------------------------------------------------------------===//
// B-Unit Instruction Formats (DecoderNamespace = "B")
//===----------------------------------------------------------------------===//

// Format B1: IP-Relative Branch (predicated: br.cond, br.wexit, br.wtop; op=4).
class FmtB1<bits<3> btype, bits<2> wh, bit p, bit d, string asmstr>
    : IA64PredInst<(outs), (ins brtarget25:$target25), asmstr, UnitB, "B"> {
  bits<21> target25;

  let Inst{40-37} = 0b0100;
  let Inst{36}    = target25{20};
  let Inst{35}    = d;
  let Inst{34-33} = wh;
  let Inst{32-13} = target25{19-0};
  let Inst{12}    = p;
  let Inst{11-9}  = 0b000;
  let Inst{8-6}   = btype;
  let isBranch = 1;
  let isTerminator = 1;
  let SchedRW = [WriteBr];
}

// Format B2: IP-Relative Counted/Modulo Branch (unpred: cloop/cexit/ctop; op=4).
class FmtB2<bits<3> btype, bits<2> wh, bit p, bit d, string asmstr>
    : IA64NoPredInst<(outs), (ins brtarget25:$target25), asmstr, UnitB, "B"> {
  bits<21> target25;

  let Inst{40-37} = 0b0100;
  let Inst{36}    = target25{20};
  let Inst{35}    = d;
  let Inst{34-33} = wh;
  let Inst{32-13} = target25{19-0};
  let Inst{12}    = p;
  let Inst{11-9}  = 0b000;
  let Inst{8-6}   = btype;
  let isBranch = 1;
  let isTerminator = 1;
  let isNotDuplicable = 1;
  let PlaceSlot2 = 1;
  let SchedRW = [WriteBr];
}

// Format B3: IP-Relative Call (br.call b1 = target25, op=5).
class FmtB3<bits<2> wh, bit p, bit d, string asmstr>
    : IA64PredInst<(outs BR:$b1), (ins brtarget25:$target25), asmstr, UnitB,
                   "B"> {
  bits<3>  b1;
  bits<21> target25;

  let Inst{40-37} = 0b0101;
  let Inst{36}    = target25{20};
  let Inst{35}    = d;
  let Inst{34-33} = wh;
  let Inst{32-13} = target25{19-0};
  let Inst{12}    = p;
  let Inst{11-9}  = 0b000;
  let Inst{8-6}   = b1;
  let isCall = 1;
  let SlotClass = 4; // SlotB0Only
  let SchedRW = [WriteBr];
}

// Format B4: Indirect Branch / Return (br.cond / br.ret, op=0, x6=0x20/0x21).
class FmtB4<bits<6> x6, bits<3> btype, bits<2> wh, bit p, bit d, string asmstr>
    : IA64PredInst<(outs), (ins BR:$b2), asmstr, UnitB, "B"> {
  bits<3> b2;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35}    = d;
  let Inst{34-33} = wh;
  let Inst{32-27} = x6;
  let Inst{26-16} = 0;
  let Inst{15-13} = b2;
  let Inst{12}    = p;
  let Inst{11-9}  = 0b000;
  let Inst{8-6}   = btype;
  let isBranch = 1;
  let isIndirectBranch = 1;
  let isTerminator = 1;
  let SlotClass = 4; // SlotB0Only
  let SchedRW = [WriteBr];
}

// Format B4 (unpredicated): br.ia (op=0, x6=0x20, btype=1).
class FmtB4_IA<bits<2> wh, bit p, bit d, string asmstr>
    : IA64NoPredInst<(outs), (ins BR:$b2), asmstr, UnitB, "B"> {
  bits<3> b2;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = 0b0;
  let Inst{35}    = d;
  let Inst{34-33} = wh;
  let Inst{32-27} = 0b100000;
  let Inst{26-16} = 0;
  let Inst{15-13} = b2;
  let Inst{12}    = p;
  let Inst{11-9}  = 0b000;
  let Inst{8-6}   = 0b001;
  let isBranch = 1;
  let isIndirectBranch = 1;
  let isTerminator = 1;
  let hasSideEffects = 1;
  let SlotClass = 4; // SlotB0Only
  let SchedRW = [WriteBr];
}

// Format B5: Indirect Call (br.call b1 = b2, op=1, wh[34:32] has bit 32 = 1).
class FmtB5<bits<2> wh, bit p, bit d, string asmstr>
    : IA64PredInst<(outs BR:$b1), (ins BR:$b2), asmstr, UnitB, "B"> {
  bits<3> b1;
  bits<3> b2;

  let Inst{40-37} = 0b0001;
  let Inst{36}    = 0b0;
  let Inst{35}    = d;
  let Inst{34-33} = wh;
  let Inst{32}    = 0b1;
  let Inst{31-16} = 0;
  let Inst{15-13} = b2;
  let Inst{12}    = p;
  let Inst{11-9}  = 0b000;
  let Inst{8-6}   = b1;
  let isCall = 1;
  let SlotClass = 4; // SlotB0Only
  let SchedRW = [WriteBr];
}

// Format B6: IP-Relative Branch Predict (brp, op=7, unpredicated).
class FmtB6<bit ih, bits<2> wh, string asmstr>
    : IA64BaseInst<(outs), (ins brtarget25:$target25, tag13:$tag13), asmstr,
                   UnitB, "B"> {
  bits<21> target25;
  bits<9>  tag13;

  let Inst{40-37} = 0b0111;
  let Inst{36}    = target25{20};
  let Inst{35}    = ih;
  let Inst{34-33} = tag13{8-7};
  let Inst{32-13} = target25{19-0};
  let Inst{12-6}  = tag13{6-0};
  let Inst{5}     = 0b0;
  let Inst{4-3}   = wh;
  let Inst{2-0}   = 0b000;
  let IsPredicated = 0;
  let isUnpredicable = 1;
  let SchedRW = [WriteNop];
}

// Format B7: Indirect Branch Predict (brp / brp.ret, op=2, x6=0x10/0x11, unpred).
class FmtB7<bits<6> x6, bit ih, bits<2> wh, string asmstr>
    : IA64BaseInst<(outs), (ins BR:$b2, tag13:$tag13), asmstr, UnitB, "B"> {
  bits<3> b2;
  bits<9> tag13;

  let Inst{40-37} = 0b0010;
  let Inst{36}    = 0b0;
  let Inst{35}    = ih;
  let Inst{34-33} = tag13{8-7};
  let Inst{32-27} = x6;
  let Inst{26-16} = 0;
  let Inst{15-13} = b2;
  let Inst{12-6}  = tag13{6-0};
  let Inst{5}     = 0b0;
  let Inst{4-3}   = wh;
  let Inst{2-0}   = 0b000;
  let IsPredicated = 0;
  let isUnpredicable = 1;
  let SchedRW = [WriteNop];
}

// Format B8: Misc B-Unit System Ops (cover, clrrrb, rfi, bsw, epc; op=0, unpred).
class FmtB8<bits<6> x6, string asmstr>
    : IA64NoPredInst<(outs), (ins), asmstr, UnitB, "B"> {
  let Inst{40-37} = 0b0000;
  let Inst{36-33} = 0b0000;
  let Inst{32-27} = x6;
  let Inst{26-6}  = 0;
  let hasSideEffects = 1;
  let SlotClass = 4; // SlotB0Only
  let SchedRW = [WriteSysB];
}

// Format B9: Break / NOP / Hint (B-unit: break.b op=0 x6=0; nop.b op=2 x6=0;
// hint.b op=2 x6=1).
class FmtB9<bits<4> op, bits<6> x6, string asmstr>
    : IA64PredInst<(outs), (ins uimm21:$imm21), asmstr, UnitB, "B"> {
  bits<21> imm21;

  let Inst{40-37} = op;
  let Inst{36}    = imm21{20};
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26}    = 0b0;
  let Inst{25-6}  = imm21{19-0};
  let SchedRW = [WriteNop];
}

//===----------------------------------------------------------------------===//
// X-Unit Instruction Formats (DecoderNamespace = "X", IsMLX = 1)
//===----------------------------------------------------------------------===//

// Format X1/X5: Break / NOP / Hint (X-unit, op=0, x3=0, x6=0/1; L-slot holds
// imm62[61:21], X-slot holds imm62[20:0]).
class FmtX1<bits<6> x6, bit y, string asmstr>
    : IA64PredInst<(outs), (ins imm62:$imm62), asmstr, UnitX, "X"> {
  bits<62> imm62;

  let Inst{40-37} = 0b0000;
  let Inst{36}    = imm62{20};
  let Inst{35-33} = 0b000;
  let Inst{32-27} = x6;
  let Inst{26}    = y;
  let Inst{25-6}  = imm62{19-0};
  let IsMLX = 1;
  let SchedRW = [WriteNop];
}

// Format X2: Move Long Immediate (movl r1 = imm64, op=6, vc=0; L-slot holds
// imm64[62:22], X-slot holds imm64[63] and imm64[21:0]).
class FmtX2<string asmstr>
    : IA64PredInst<(outs GR:$r1), (ins imm64:$imm64), asmstr, UnitX, "X"> {
  bits<7>  r1;
  bits<64> imm64;

  let Inst{40-37} = 0b0110;
  let Inst{36}    = imm64{63};
  let Inst{35-27} = imm64{15-7};
  let Inst{26-22} = imm64{20-16};
  let Inst{21}    = imm64{21};
  let Inst{20}    = 0b0;
  let Inst{19-13} = imm64{6-0};
  let Inst{12-6}  = r1;
  let IsMLX = 1;
  let isMoveImm = 1;
  let SchedRW = [WriteMovl];
}

// Format X3: Long IP-Relative Branch (brl.cond, op=C, PlaceLast=1; L-slot holds
// disp60[58:20] in L[40:2], X-slot holds disp60[59] and disp60[19:0]).
class FmtX3<bits<2> wh, bit p, bit d, string asmstr>
    : IA64PredInst<(outs), (ins brtarget64:$target64), asmstr, UnitX, "X"> {
  bits<60> target64;

  let Inst{40-37} = 0b1100;
  let Inst{36}    = target64{59};
  let Inst{35}    = d;
  let Inst{34-33} = wh;
  let Inst{32-13} = target64{19-0};
  let Inst{12}    = p;
  let Inst{11-9}  = 0b000;
  let Inst{8-6}   = 0b000;
  let IsMLX = 1;
  let PlaceLast = 1;
  let isBranch = 1;
  let isTerminator = 1;
  let SchedRW = [WriteBr];
}

// Format X4: Long IP-Relative Call (brl.call b1 = target64, op=D, PlaceLast=1).
class FmtX4<bits<2> wh, bit p, bit d, string asmstr>
    : IA64PredInst<(outs BR:$b1), (ins brtarget64:$target64), asmstr, UnitX,
                   "X"> {
  bits<3>  b1;
  bits<60> target64;

  let Inst{40-37} = 0b1101;
  let Inst{36}    = target64{59};
  let Inst{35}    = d;
  let Inst{34-33} = wh;
  let Inst{32-13} = target64{19-0};
  let Inst{12}    = p;
  let Inst{11-9}  = 0b000;
  let Inst{8-6}   = b1;
  let IsMLX = 1;
  let PlaceLast = 1;
  let isCall = 1;
  let SchedRW = [WriteBr];
}
