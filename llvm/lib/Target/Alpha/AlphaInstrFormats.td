//===- AlphaInstrFormats.td - Alpha Instruction Formats ----*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Alpha Architecture Reference Manual (Section 3.3) instruction formats:
//   - Memory (MForm, MfcForm, MfcPForm, MbrForm, MbrpForm)
//   - Branch (BFormN, BFormD)
//   - Operate (OForm, OForm2, OForm4, OFormL, OForm4L)
//   - Floating-point (FPForm, FPForm4)
//   - PALcode (PALForm)
//
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// Assembly Operand Match Classes
//===----------------------------------------------------------------------===//

def Imm64AsmOperand : AsmOperandClass {
  let Name = "Imm64";
  let DiagnosticType = "InvalidImm64";
  let RenderMethod = "addConstantImmOperands";
}

def AnyExprAsmOperand : AsmOperandClass {
  let Name = "AnyExpr";
  let RenderMethod = "addImmOperands";
}

def UImm8AsmOperand : AsmOperandClass {
  let Name = "UImm8";
  let SuperClasses = [Imm64AsmOperand];
  let DiagnosticType = "InvalidUImm8";
  let RenderMethod = "addConstantImmOperands";
}

def SImm14AsmOperand : AsmOperandClass {
  let Name = "SImm14";
  let DiagnosticType = "InvalidSImm14";
  let RenderMethod = "addConstantImmOperands";
}

def MemDispAsmOperand : AsmOperandClass {
  let Name = "MemDisp";
  let DiagnosticType = "InvalidMemDisp";
  let ParserMethod = "parseMemDispOperand";
  let RenderMethod = "addImmOperands";
}

def BranchTargetAsmOperand : AsmOperandClass {
  let Name = "BranchTarget";
  let DiagnosticType = "InvalidBranchTarget";
  let ParserMethod = "parseBranchTarget";
  let RenderMethod = "addImmOperands";
}

def CallPalAsmOperand : AsmOperandClass {
  let Name = "CallPal";
  let DiagnosticType = "InvalidCallPal";
  let ParserMethod = "parseCallPalOperand";
  let RenderMethod = "addConstantImmOperands";
}

def imm64 : Operand<i64> {
  let ParserMatchClass = Imm64AsmOperand;
}

def anyexpr : Operand<i64> {
  let ParserMatchClass = AnyExprAsmOperand;
}

def u8imm : Operand<i64> {
  let ParserMatchClass = UImm8AsmOperand;
  let EncoderMethod = "getUImm8OpValue";
  let DecoderMethod = "decodeUImm8";
}

def s14imm : Operand<i64> {
  let ParserMatchClass = SImm14AsmOperand;
  let EncoderMethod = "getHintTargetOpValue";
  let DecoderMethod = "decodeHintTarget";
}

def s16imm : Operand<i64> {
  let ParserMatchClass = MemDispAsmOperand;
  let EncoderMethod = "getMemDispOpValue";
  let DecoderMethod = "decodeSImm16";
}

def s21imm : Operand<i64>;

def s64imm : Operand<i64> {
  let ParserMatchClass = MemDispAsmOperand;
  let EncoderMethod = "getMemDispOpValue";
  let DecoderMethod = "decodeSImm16";
}

def u64imm : Operand<i64>;

def callpalimm : Operand<i64> {
  let ParserMatchClass = CallPalAsmOperand;
  let EncoderMethod = "getCallPalOpValue";
  let DecoderMethod = "decodeCallPal";
}

def brtarget : Operand<OtherVT>;

def target : Operand<OtherVT> {
  let ParserMatchClass = BranchTargetAsmOperand;
  let EncoderMethod = "getBranchTargetOpValue";
  let DecoderMethod = "decodeBranchTarget";
}

//===----------------------------------------------------------------------===//
// Instruction format superclass
//===----------------------------------------------------------------------===//

class InstAlpha<bits<6> op, string asmstr, SchedWrite itin> : Instruction {
  field bits<32> Inst;
  let Namespace = "Alpha";
  let AsmString = asmstr;
  let Inst{31-26} = op;
  let Itinerary = NoItinerary;
  let SchedRW = [itin];
  let Size = 4;
}

//===----------------------------------------------------------------------===//
// 3.3.1 Memory Instruction Formats
//===----------------------------------------------------------------------===//

class MForm<bits<6> opcode, bit load, string asmstr, list<dag> pattern,
            SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let Pattern = pattern;
  let canFoldAsLoad = load;

  bits<5> RA;
  bits<16> DISP;
  bits<5> RB;

  let Inst{25-21} = RA;
  let Inst{20-16} = RB;
  let Inst{15-0} = DISP;
}

class MfcForm<bits<6> opcode, bits<16> fc, string asmstr, SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  bits<5> RA;

  let OutOperandList = (outs GPRC:$RA);
  let InOperandList = (ins);
  let Inst{25-21} = RA;
  let Inst{20-16} = 31; // Canonical Rb = $31 (avoids false EV6/EV7 dependency)
  let Inst{15-0} = fc;
}

// Memory-function barriers (TRAPB, EXCB, MB, WMB): Ra and Rb are SBZ (0) per
// Alpha ARM Section 4.11.
class MfcPForm<bits<6> opcode, bits<16> fc, string asmstr, SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let OutOperandList = (outs);
  let InOperandList = (ins);
  let Inst{25-21} = 0;
  let Inst{20-16} = 0;
  let Inst{15-0} = fc;
}

class MbrForm<bits<6> opcode, bits<2> TB, dag OL, string asmstr,
              SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  bits<5> RA;
  bits<5> RB;
  bits<14> DISP;

  let OutOperandList = (outs);
  let InOperandList = OL;

  let Inst{25-21} = RA;
  let Inst{20-16} = RB;
  let Inst{15-14} = TB;
  let Inst{13-0} = DISP;
}

class MbrpForm<bits<6> opcode, bits<2> TB, dag OL, string asmstr,
               list<dag> pattern, SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let Pattern = pattern;
  bits<5> RA;
  bits<5> RB;
  bits<14> DISP;

  let OutOperandList = (outs);
  let InOperandList = OL;

  let Inst{25-21} = RA;
  let Inst{20-16} = RB;
  let Inst{15-14} = TB;
  let Inst{13-0} = DISP;
}

//===----------------------------------------------------------------------===//
// 3.3.2 Branch Instruction Formats
//===----------------------------------------------------------------------===//

let isBranch = 1, isTerminator = 1, hasCtrlDep = 1 in {
class BFormN<bits<6> opcode, dag OL, string asmstr, SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let OutOperandList = (outs);
  let InOperandList = OL;
  bits<5> RA;
  bits<21> DISP;

  let Inst{25-21} = RA;
  let Inst{20-0} = DISP;
}
}

let isBranch = 1, isTerminator = 1 in
class BFormD<bits<6> opcode, string asmstr, list<dag> pattern, SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let Pattern = pattern;
  let OutOperandList = (outs);
  let InOperandList = (ins target:$DISP);
  bits<5> RA;
  bits<21> DISP;

  let Inst{25-21} = RA;
  let Inst{20-0} = DISP;
}

//===----------------------------------------------------------------------===//
// 3.3.3 Operate Instruction Formats
//===----------------------------------------------------------------------===//

class OForm<bits<6> opcode, bits<7> fun, string asmstr, list<dag> pattern,
            SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let Pattern = pattern;
  let OutOperandList = (outs GPRC:$RC);
  let InOperandList = (ins GPRC:$RA, GPRC:$RB);

  bits<5> RC;
  bits<5> RA;
  bits<5> RB;
  bits<7> Function = fun;

  let Inst{25-21} = RA;
  let Inst{20-16} = RB;
  let Inst{15-13} = 0;
  let Inst{12} = 0;
  let Inst{11-5} = Function;
  let Inst{4-0} = RC;
}

class OForm2<bits<6> opcode, bits<7> fun, string asmstr, list<dag> pattern,
             SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let Pattern = pattern;
  let OutOperandList = (outs GPRC:$RC);
  let InOperandList = (ins GPRC:$RB);

  bits<5> RC;
  bits<5> RB;
  bits<7> Function = fun;

  let Inst{25-21} = 31;
  let Inst{20-16} = RB;
  let Inst{15-13} = 0;
  let Inst{12} = 0;
  let Inst{11-5} = Function;
  let Inst{4-0} = RC;
}

class OForm4<bits<6> opcode, bits<7> fun, string asmstr, list<dag> pattern,
             SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let Pattern = pattern;
  let OutOperandList = (outs GPRC:$RDEST);
  let InOperandList = (ins GPRC:$RCOND, GPRC:$RTRUE, GPRC:$RFALSE);
  let Constraints = "$RFALSE = $RDEST";
  let isSelect = 1;
  let isCommutable = 1;
  let hasSideEffects = 0;

  bits<5> RDEST;
  bits<5> RCOND;
  bits<5> RTRUE;
  bits<7> Function = fun;

  let Inst{25-21} = RCOND;
  let Inst{20-16} = RTRUE;
  let Inst{15-13} = 0;
  let Inst{12} = 0;
  let Inst{11-5} = Function;
  let Inst{4-0} = RDEST;
}

class OFormL<bits<6> opcode, bits<7> fun, string asmstr, list<dag> pattern,
             SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let Pattern = pattern;
  let OutOperandList = (outs GPRC:$RC);
  let InOperandList = (ins GPRC:$RA, u8imm:$L);

  bits<5> RC;
  bits<5> RA;
  bits<8> L;
  bits<7> Function = fun;

  let Inst{25-21} = RA;
  let Inst{20-13} = L;
  let Inst{12} = 1;
  let Inst{11-5} = Function;
  let Inst{4-0} = RC;
}

class OForm4L<bits<6> opcode, bits<7> fun, string asmstr, list<dag> pattern,
              SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let Pattern = pattern;
  let OutOperandList = (outs GPRC:$RDEST);
  let InOperandList = (ins GPRC:$RCOND, u8imm:$RTRUE, GPRC:$RFALSE);
  let Constraints = "$RFALSE = $RDEST";
  let isSelect = 1;
  let hasSideEffects = 0;

  bits<5> RDEST;
  bits<5> RCOND;
  bits<8> RTRUE;
  bits<7> Function = fun;

  let Inst{25-21} = RCOND;
  let Inst{20-13} = RTRUE;
  let Inst{12} = 1;
  let Inst{11-5} = Function;
  let Inst{4-0} = RDEST;
}

//===----------------------------------------------------------------------===//
// 3.3.4 Floating-Point Instruction Formats
//===----------------------------------------------------------------------===//

class FPForm<bits<6> opcode, bits<11> fun, string asmstr, list<dag> pattern,
             SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let Pattern = pattern;

  bits<5> RC;
  bits<5> RA;
  bits<5> RB;
  bits<11> Function = fun;

  let Inst{25-21} = RA;
  let Inst{20-16} = RB;
  let Inst{15-5} = Function;
  let Inst{4-0} = RC;
}

class FPForm4<bits<6> opcode, bits<11> fun, string asmstr, list<dag> pattern,
              SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let Pattern = pattern;
  let isSelect = 1;
  let isCommutable = 1;
  let hasSideEffects = 0;

  bits<5> RCOND;
  bits<5> RTRUE;
  bits<5> RDEST;
  bits<11> Function = fun;

  let Inst{25-21} = RCOND;
  let Inst{20-16} = RTRUE;
  let Inst{15-5} = Function;
  let Inst{4-0} = RDEST;
}

//===----------------------------------------------------------------------===//
// 3.3.5 PALcode Instruction Format
//===----------------------------------------------------------------------===//

class PALForm<bits<6> opcode, dag OL, string asmstr, SchedWrite itin>
    : InstAlpha<opcode, asmstr, itin> {
  let OutOperandList = (outs);
  let InOperandList = OL;
  bits<26> FUNCTION;

  let Inst{25-0} = FUNCTION;
}

//===----------------------------------------------------------------------===//
// Pseudo Instructions
//===----------------------------------------------------------------------===//

class PseudoInstAlpha<dag OOL, dag IOL, string nm, list<dag> pattern,
                      SchedWrite itin>
    : InstAlpha<0, nm, itin> {
  let OutOperandList = OOL;
  let InOperandList = IOL;
  let Pattern = pattern;
  let isPseudo = 1;
  let isCodeGenOnly = 1;
  let hasNoSchedulingInfo = 1;
  let SchedRW = [];
  let Size = 0;
}

class AsmPseudoAlpha<dag OOL, dag IOL, string asmstr>
    : InstAlpha<0, asmstr, s_pseudo> {
  let OutOperandList = OOL;
  let InOperandList = IOL;
  let isPseudo = 1;
  let isCodeGenOnly = 0;
  let isAsmParserOnly = 1;
  let hasNoSchedulingInfo = 1;
  let SchedRW = [];
  let Size = 0;
}
