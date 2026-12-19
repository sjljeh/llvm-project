//===- AlphaInstrInfo.td - The Alpha Instruction Set -------*- tablegen -*-===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
//
//===----------------------------------------------------------------------===//

include "AlphaInstrFormats.td"

//********************
//Subtarget Predicates
//********************

def HasBWX : Predicate<"Subtarget->hasBWX()">;
def HasFIX : Predicate<"Subtarget->hasFIX()">;
def NoFIX  : Predicate<"!Subtarget->hasFIX()">;
def HasCT  : Predicate<"Subtarget->hasCT()">;
def IsAlpha32 : Predicate<"Subtarget->isAlpha32()">;
def IsAlpha64 : Predicate<"!Subtarget->isAlpha32()">;
def HasMAX : Predicate<"Subtarget->hasMAX()">;
def HasEV7PrefetchEN : Predicate<"Subtarget->hasEV7PrefetchEN()">;

//********************
//Custom DAG Nodes
//********************

def SDTFPUnaryOpUnC  : SDTypeProfile<1, 1, [
  SDTCisFP<1>, SDTCisFP<0>
]>;
def SDT_AlphaFToIS : SDTypeProfile<1, 1, [
  SDTCisVT<0, i64>, SDTCisVT<1, f32>
]>;
def SDT_AlphaIToFS : SDTypeProfile<1, 1, [
  SDTCisVT<0, f32>, SDTCisVT<1, i64>
]>;
def SDT_AlphaLdQU : SDTypeProfile<1, 1, [
  SDTCisVT<0, i64>, SDTCisVT<1, i64>
]>;
def SDT_AlphaStQU : SDTypeProfile<0, 2, [
  SDTCisVT<0, i64>, SDTCisVT<1, i64>
]>;
def Alpha_cvtqt   : SDNode<"AlphaISD::CVTQT_",    SDTFPUnaryOpUnC, []>;
def Alpha_cvtqs   : SDNode<"AlphaISD::CVTQS_",    SDTFPUnaryOpUnC, []>;
def Alpha_cvttq   : SDNode<"AlphaISD::CVTTQ_"  ,  SDTFPUnaryOp, []>;
def Alpha_ftois   : SDNode<"AlphaISD::FTOIS",     SDT_AlphaFToIS, []>;
def Alpha_itofs   : SDNode<"AlphaISD::ITOFS",     SDT_AlphaIToFS, []>;
def Alpha_gprello : SDNode<"AlphaISD::GPRelLo",   SDTIntBinOp, []>;
def Alpha_gprelhi : SDNode<"AlphaISD::GPRelHi",   SDTIntBinOp, []>;
def Alpha_refq3   : SDNode<"AlphaISD::RefQ3",     SDTIntBinOp, []>;
def Alpha_refq2   : SDNode<"AlphaISD::RefQ2",     SDTIntBinOp, []>;
def Alpha_refq1   : SDNode<"AlphaISD::RefQ1",     SDTIntBinOp, []>;
def Alpha_secrelhi : SDNode<"AlphaISD::SecRelHi", SDTIntBinOp, []>;
def Alpha_secrello : SDNode<"AlphaISD::SecRelLo", SDTIntBinOp, []>;
def Alpha_rellit  : SDNode<"AlphaISD::RelLit",    SDTIntBinOp, [SDNPMayLoad]>;
def Alpha_tprello : SDNode<"AlphaISD::TPRelLo",   SDTIntBinOp, []>;
def Alpha_tprelhi : SDNode<"AlphaISD::TPRelHi",   SDTIntBinOp, []>;
def Alpha_gottprel : SDNode<"AlphaISD::GOTTPRel", SDTIntBinOp,
                            [SDNPMayLoad]>;
def SDT_AlphaReadUnique : SDTypeProfile<1, 0, [SDTCisVT<0, i64>]>;
def Alpha_rdunique : SDNode<"AlphaISD::RDUNIQUE", SDT_AlphaReadUnique, []>;
def Alpha_rdteb    : SDNode<"AlphaISD::RDTEB",    SDT_AlphaReadUnique, []>;
def Alpha_ldq_u : SDNode<"AlphaISD::LDQ_U", SDT_AlphaLdQU,
                         [SDNPHasChain, SDNPMayLoad]>;
def Alpha_stq_u : SDNode<"AlphaISD::STQ_U", SDT_AlphaStQU,
                         [SDNPHasChain, SDNPMayStore]>;
def Alpha_extbl : SDNode<"AlphaISD::EXTBL", SDTIntBinOp, []>;
def Alpha_extwl : SDNode<"AlphaISD::EXTWL", SDTIntBinOp, []>;
def Alpha_extwh : SDNode<"AlphaISD::EXTWH", SDTIntBinOp, []>;
def Alpha_insbl : SDNode<"AlphaISD::INSBL", SDTIntBinOp, []>;
def Alpha_inswl : SDNode<"AlphaISD::INSWL", SDTIntBinOp, []>;
def Alpha_inswh : SDNode<"AlphaISD::INSWH", SDTIntBinOp, []>;
def Alpha_mskbl : SDNode<"AlphaISD::MSKBL", SDTIntBinOp, []>;
def Alpha_mskwl : SDNode<"AlphaISD::MSKWL", SDTIntBinOp, []>;
def Alpha_mskwh : SDNode<"AlphaISD::MSKWH", SDTIntBinOp, []>;

def retflag       : SDNode<"AlphaISD::RET_FLAG", SDTNone,
                           [SDNPHasChain, SDNPOptInGlue, SDNPVariadic]>;

// These are target-independent nodes, but have target-specific formats.
def SDT_AlphaCallSeqStart : SDCallSeqStart<[ SDTCisVT<0, i64> ]>;
def SDT_AlphaCallSeqEnd   : SDCallSeqEnd<[ SDTCisVT<0, i64>,
                                           SDTCisVT<1, i64> ]>;

def callseq_start : SDNode<"ISD::CALLSEQ_START", SDT_AlphaCallSeqStart,
                           [SDNPHasChain, SDNPOutGlue]>;
def callseq_end   : SDNode<"ISD::CALLSEQ_END",   SDT_AlphaCallSeqEnd,
                           [SDNPHasChain, SDNPOptInGlue, SDNPOutGlue]>;

//********************
//Paterns for matching
//********************
def invX : SDNodeXForm<imm, [{ //invert
  return getI64Imm(~N->getZExtValue());
}]>;
def negX : SDNodeXForm<imm, [{ //negate
  return getI64Imm(~N->getZExtValue() + 1);
}]>;
def SExt32 : SDNodeXForm<imm, [{ //signed extend int to long
  return getI64Imm(((int64_t)N->getZExtValue() << 32) >> 32);
}]>;
def SExt16 : SDNodeXForm<imm, [{ //signed extend int to long
  return getI64Imm(((int64_t)N->getZExtValue() << 48) >> 48);
}]>;
def LL16 : SDNodeXForm<imm, [{ //lda part of constant
  return getI64Imm(get_lda16(N->getZExtValue()));
}]>;
def LH16 : SDNodeXForm<imm, [{ //ldah part of constant (or more if too big)
  return getI64Imm(get_ldah16(N->getZExtValue()));
}]>;
def iZAPX : SDNodeXForm<and, [{ // get imm to ZAPi
  ConstantSDNode *RHS = cast<ConstantSDNode>(N->getOperand(1));
  return getI64Imm(get_zapImm(SDValue(), RHS->getZExtValue()));
}]>;
def nearP2X : SDNodeXForm<imm, [{
  return getI64Imm(Log2_64(getNearPower2((uint64_t)N->getZExtValue())));
}]>;
def nearP2RemX : SDNodeXForm<imm, [{
  uint64_t u = (uint64_t)N->getZExtValue();
  uint64_t p = getNearPower2(u);
  uint64_t x = (p > u) ? (p - u) : (u - p);
  return getI64Imm(Log2_64(x));
}]>;

def ByteOffX : SDNodeXForm<imm, [{
  return getI64Imm(N->getZExtValue() >> 3);
}]>;
def immByteShift : PatLeaf<(imm), [{
  uint64_t v = N->getZExtValue();
  return v > 0 && v < 64 && (v & 7) == 0;
}]>;
def immLDAH : PatLeaf<(imm), [{
  int64_t val = (int64_t)N->getZExtValue();
  return val != 0 && (val & 0xFFFF) == 0 && isInt<16>(val >> 16);
}]>;
def immConst2PartAdd : PatLeaf<(imm), [{
  int64_t val = (int64_t)N->getZExtValue();
  return !isInt<16>(val) && (val & 0xFFFF) != 0 &&
         val <= IMM_FULLHIGH && val >= IMM_FULLLOW;
}]>;
def immUExt8  : PatLeaf<(imm), [{ //imm fits in 8 bit zero extended field
  return (uint64_t)N->getZExtValue() == (uint8_t)N->getZExtValue();
}]>;
def immUExt8NonZero : PatLeaf<(imm), [{
  uint64_t v = N->getZExtValue();
  return v != 0 && v <= 255;
}]>;
def immUExt8inv  : PatLeaf<(imm), [{ //inverted imm fits in 8 bit zero extended field
  return (uint64_t)~N->getZExtValue() == (uint8_t)~N->getZExtValue();
}], invX>;
def immUExt8neg  : PatLeaf<(imm), [{ //negated imm fits in 8 bit zero extended field
  return ((uint64_t)~N->getZExtValue() + 1) ==
         (uint8_t)((uint64_t)~N->getZExtValue() + 1);
}], negX>;
def immSExt16  : PatLeaf<(imm), [{ //imm fits in 16 bit sign extended field
  return ((int64_t)N->getZExtValue() << 48) >> 48 ==
         (int64_t)N->getZExtValue();
}]>;
def immSExt16int  : PatLeaf<(imm), [{ //(int)imm fits in a 16 bit sign extended field
  uint64_t uval = N->getZExtValue();
  return (uval >> 32) == 0 &&
         ((int64_t)uval << 48) >> 48 == ((int64_t)uval << 32) >> 32;
}], SExt16>;

def zappat : PatFrag<(ops node:$LHS), (and node:$LHS, imm), [{
  ConstantSDNode *RHS = dyn_cast<ConstantSDNode>(N->getOperand(1));
  if (!RHS) return 0;
  uint64_t build = get_zapImm(N->getOperand(0), (uint64_t)RHS->getZExtValue());
  return build != 0;
}]>;

def immFPZ  : PatLeaf<(fpimm), [{ //matches +/- 0.0
  return N->isZero();
}]>;

def immRem1 :PatLeaf<(imm),[{return chkRemNearPower2(N->getZExtValue(),1,0);}]>;
def immRem2 :PatLeaf<(imm),[{return chkRemNearPower2(N->getZExtValue(),2,0);}]>;
def immRem3 :PatLeaf<(imm),[{return chkRemNearPower2(N->getZExtValue(),3,0);}]>;
def immRem4 :PatLeaf<(imm),[{return chkRemNearPower2(N->getZExtValue(),4,0);}]>;
def immRem5 :PatLeaf<(imm),[{return chkRemNearPower2(N->getZExtValue(),5,0);}]>;
def immRem1n:PatLeaf<(imm),[{return chkRemNearPower2(N->getZExtValue(),1,1);}]>;
def immRem2n:PatLeaf<(imm),[{return chkRemNearPower2(N->getZExtValue(),2,1);}]>;
def immRem3n:PatLeaf<(imm),[{return chkRemNearPower2(N->getZExtValue(),3,1);}]>;
def immRem4n:PatLeaf<(imm),[{return chkRemNearPower2(N->getZExtValue(),4,1);}]>;
def immRem5n:PatLeaf<(imm),[{return chkRemNearPower2(N->getZExtValue(),5,1);}]>;

def immRemP2n : PatLeaf<(imm), [{
  uint64_t u = (uint64_t)N->getZExtValue();
  uint64_t p = getNearPower2(u);
  return p > u && isPowerOf2_64(p - u);
}]>;
def immRemP2 : PatLeaf<(imm), [{
  uint64_t u = (uint64_t)N->getZExtValue();
  uint64_t p = getNearPower2(u);
  return u > p && isPowerOf2_64(u - p);
}]>;
def immUExt8ME : PatLeaf<(imm), [{ //use this imm for mulqi
  int64_t d =  abs64((int64_t)N->getZExtValue() -
               (int64_t)getNearPower2((uint64_t)N->getZExtValue()));
  if (isPowerOf2_64(d)) return false;
  switch (d) {
    case 1: case 3: case 5: return false;
    default: return (uint64_t)N->getZExtValue() == (uint8_t)N->getZExtValue();
  };
}]>;

def intop : PatFrag<(ops node:$op), (sext_inreg node:$op, i32)>;
def add4  : PatFrag<(ops node:$op1, node:$op2),
                    (add (shl node:$op1, 2), node:$op2)>;
def sub4  : PatFrag<(ops node:$op1, node:$op2),
                    (sub (shl node:$op1, 2), node:$op2)>;
def add8  : PatFrag<(ops node:$op1, node:$op2),
                    (add (shl node:$op1, 3), node:$op2)>;
def sub8  : PatFrag<(ops node:$op1, node:$op2),
                    (sub (shl node:$op1, 3), node:$op2)>;
class BinOpFrag<dag res> : PatFrag<(ops node:$LHS, node:$RHS), res>;
class CmpOpFrag<dag res> : PatFrag<(ops node:$R), res>;

//Pseudo ops for selection

let isCodeGenOnly = 1, hasSideEffects = 0, mayLoad = 0, mayStore = 0 in
def UNOP : InstAlpha<0x0B, "unop", s_nop> {
  let OutOperandList = (outs);
  let InOperandList = (ins);
  let Inst{25-21} = 31;
  let Inst{20-16} = 30;
  let Inst{15-0} = 0;
}

let hasCtrlDep = 1, Defs = [R30], Uses = [R30] in {
def ADJUSTSTACKUP : PseudoInstAlpha<(outs), (ins s64imm:$amt1, s64imm:$amt2),
                "; ADJUP $amt1",
                [(callseq_start (i64 timm:$amt1), (i64 timm:$amt2))], s_pseudo>;
def ADJUSTSTACKDOWN : PseudoInstAlpha<(outs), (ins s64imm:$amt1, s64imm:$amt2),
                "; ADJDOWN $amt1",
                [(callseq_end (i64 timm:$amt1), (i64 timm:$amt2))], s_pseudo>;
}

let isCodeGenOnly = 1, hasSideEffects = 1, hasNoSchedulingInfo = 1 in
def SEH_PrologEnd : PseudoInstAlpha<(outs), (ins), "", [], s_pseudo>;

// Windows stack probes. PROBED_ALLOCA_NT touches each page between $30 and
// the new $30, then sets $30 (AlphaTargetLowering::emitProbedAlloca).
// NT_PROBE_STACK marks where the prologue probes the fixed frame; its operands
// are the current and the lowest $30 of the allocation that follows, as
// offsets below the incoming $30 (AlphaFrameLowering::inlineStackProbe).
def Alpha_probed_alloca : SDNode<"AlphaISD::PROBED_ALLOCA",
                                 SDTypeProfile<0, 1, [SDTCisVT<0, i64>]>,
                                 [SDNPHasChain, SDNPMayStore]>;
let isCodeGenOnly = 1, hasSideEffects = 1, hasNoSchedulingInfo = 1,
    usesCustomInserter = 1, Defs = [R30], Uses = [R30] in
def PROBED_ALLOCA_NT : PseudoInstAlpha<(outs), (ins GPRC:$newsp), "",
                                       [(Alpha_probed_alloca GPRC:$newsp)],
                                       s_pseudo>;
let isCodeGenOnly = 1, hasSideEffects = 1, hasNoSchedulingInfo = 1,
    Uses = [R30] in
def NT_PROBE_STACK : PseudoInstAlpha<(outs), (ins s64imm:$cur, s64imm:$final),
                                     "", [], s_pseudo>;

// An assembler-time constant from llvm.localescape: the frame offset that
// llvm.localrecover adds to a parent frame in outlined SEH code.
def AlphaLocalRecover : SDNode<"ISD::LOCAL_RECOVER",
                               SDTypeProfile<1, 1, [SDTCisSameAs<0, 1>,
                                                    SDTCisInt<1>]>>;
let isCodeGenOnly = 1, hasSideEffects = 0 in
def SEH_LocalRecover : PseudoInstAlpha<(outs GPRC:$dst), (ins s64imm:$sym),
    "# SEH_LocalRecover $dst",
    [(set GPRC:$dst, (AlphaLocalRecover mcsym:$sym))], s_pseudo>;

// Integer-conditioned FP select pseudos for pre-EV6 CPUs lacking FIX (itoft).
let usesCustomInserter = 1 in {
  def SELECT_I_F4 : PseudoInstAlpha<
      (outs F4RC:$dst), (ins GPRC:$cond, F4RC:$T, F4RC:$F), "",
      [(set F4RC:$dst, (select GPRC:$cond, F4RC:$T, F4RC:$F))], s_pseudo>,
      Requires<[NoFIX]>;
  def SELECT_I_F8 : PseudoInstAlpha<
      (outs F8RC:$dst), (ins GPRC:$cond, F8RC:$T, F8RC:$F), "",
      [(set F8RC:$dst, (select GPRC:$cond, F8RC:$T, F8RC:$F))], s_pseudo>,
      Requires<[NoFIX]>;
}

// Post-RA LL/SC atomic pseudos (expanded in AlphaExpandPseudoPass after RA so
// no stack spills can ever occur inside the lock window, using a forward-branch
// retry stub per Alpha ARM 5.5.2).
let mayLoad = 1, mayStore = 1, hasSideEffects = 1, Defs = [R28],
    Constraints = "@earlyclobber $dst" in {
def CAS32 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$cmp, GPRC:$swp), "", [], s_pseudo>;
def CAS64 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$cmp, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_cmp_swap_i64 GPRC:$ptr, GPRC:$cmp, GPRC:$swp))], s_pseudo>;

def LAS32 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_add_i32 GPRC:$ptr, GPRC:$swp))], s_pseudo>;
def LAS64 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_add_i64 GPRC:$ptr, GPRC:$swp))], s_pseudo>;

def SWAP32 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_swap_i32 GPRC:$ptr, GPRC:$swp))], s_pseudo>;
def SWAP64 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_swap_i64 GPRC:$ptr, GPRC:$swp))], s_pseudo>;

def ATOMIC_SUB32 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_sub_i32 GPRC:$ptr, GPRC:$swp))], s_pseudo>;
def ATOMIC_SUB64 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_sub_i64 GPRC:$ptr, GPRC:$swp))], s_pseudo>;

def ATOMIC_AND32 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_and_i32 GPRC:$ptr, GPRC:$swp))], s_pseudo>;
def ATOMIC_AND64 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_and_i64 GPRC:$ptr, GPRC:$swp))], s_pseudo>;

def ATOMIC_OR32 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_or_i32 GPRC:$ptr, GPRC:$swp))], s_pseudo>;
def ATOMIC_OR64 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_or_i64 GPRC:$ptr, GPRC:$swp))], s_pseudo>;

def ATOMIC_XOR32 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_xor_i32 GPRC:$ptr, GPRC:$swp))], s_pseudo>;
def ATOMIC_XOR64 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_xor_i64 GPRC:$ptr, GPRC:$swp))], s_pseudo>;

def ATOMIC_NAND32 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_nand_i32 GPRC:$ptr, GPRC:$swp))], s_pseudo>;
def ATOMIC_NAND64 : PseudoInstAlpha<(outs GPRC:$dst), (ins GPRC:$ptr, GPRC:$swp), "",
      [(set GPRC:$dst, (atomic_load_nand_i64 GPRC:$ptr, GPRC:$swp))], s_pseudo>;
}

// Atomic min/max pseudos use a second earlyclobber temporary for cmov.
let mayLoad = 1, mayStore = 1, hasSideEffects = 1, Defs = [R28],
    Constraints = "@earlyclobber $dst,@earlyclobber $tmp" in {
def ATOMIC_MIN32  : PseudoInstAlpha<(outs GPRC:$dst, GPRC:$tmp), (ins GPRC:$ptr, GPRC:$swp), "", [], s_pseudo>;
def ATOMIC_MIN64  : PseudoInstAlpha<(outs GPRC:$dst, GPRC:$tmp), (ins GPRC:$ptr, GPRC:$swp), "", [], s_pseudo>;
def ATOMIC_MAX32  : PseudoInstAlpha<(outs GPRC:$dst, GPRC:$tmp), (ins GPRC:$ptr, GPRC:$swp), "", [], s_pseudo>;
def ATOMIC_MAX64  : PseudoInstAlpha<(outs GPRC:$dst, GPRC:$tmp), (ins GPRC:$ptr, GPRC:$swp), "", [], s_pseudo>;
def ATOMIC_UMIN32 : PseudoInstAlpha<(outs GPRC:$dst, GPRC:$tmp), (ins GPRC:$ptr, GPRC:$swp), "", [], s_pseudo>;
def ATOMIC_UMIN64 : PseudoInstAlpha<(outs GPRC:$dst, GPRC:$tmp), (ins GPRC:$ptr, GPRC:$swp), "", [], s_pseudo>;
def ATOMIC_UMAX32 : PseudoInstAlpha<(outs GPRC:$dst, GPRC:$tmp), (ins GPRC:$ptr, GPRC:$swp), "", [], s_pseudo>;
def ATOMIC_UMAX64 : PseudoInstAlpha<(outs GPRC:$dst, GPRC:$tmp), (ins GPRC:$ptr, GPRC:$swp), "", [], s_pseudo>;
}

// Post-RA non-BWX sub-word read-modify-write store pseudos (expanded in
// AlphaExpandPseudoPass after scheduling and RA so no other store or stack
// spill can interleave between ldq_u and stq_u on the same 8-byte quadword,
// per Alpha ARM Section 4.6.4).
let mayLoad = 1, mayStore = 1, hasSideEffects = 0, Defs = [R28],
    Constraints = "@earlyclobber $tmp" in {
def STB_RMW : PseudoInstAlpha<(outs GPRC:$tmp),
                              (ins GPRC:$val, GPRC:$ptr), "", [], s_pseudo>;
def STW_RMW : PseudoInstAlpha<(outs GPRC:$tmp),
                              (ins GPRC:$val, GPRC:$ptr), "", [], s_pseudo>;
}
let mayLoad = 1, mayStore = 1, hasSideEffects = 0, Defs = [R28],
    Constraints = "@earlyclobber $tmp1,@earlyclobber $tmp2" in
def STW_U_RMW : PseudoInstAlpha<(outs GPRC:$tmp1, GPRC:$tmp2),
                                (ins GPRC:$val, GPRC:$ptr), "", [], s_pseudo>;

//***********************
//Real instructions
//***********************

//Operation Form:

//conditional moves, int

multiclass cmov_inst<bits<7> fun, string asmstr, PatFrag OpNode> {
def r : OForm4<0x11, fun, !strconcat(asmstr, " $RCOND,$RTRUE,$RDEST"),
             [(set GPRC:$RDEST, (select (OpNode GPRC:$RCOND), GPRC:$RTRUE, GPRC:$RFALSE))], s_cmov>;
def i : OForm4L<0x11, fun, !strconcat(asmstr, " $RCOND,$RTRUE,$RDEST"),
             [(set GPRC:$RDEST, (select (OpNode GPRC:$RCOND), immUExt8:$RTRUE, GPRC:$RFALSE))], s_cmov>;
}

defm CMOVEQ  : cmov_inst<0x24, "cmoveq",  CmpOpFrag<(i64 (seteq node:$R, (i64 0)))>>;
defm CMOVNE  : cmov_inst<0x26, "cmovne",  CmpOpFrag<(i64 (setne node:$R, (i64 0)))>>;
defm CMOVLT  : cmov_inst<0x44, "cmovlt",  CmpOpFrag<(i64 (setlt node:$R, (i64 0)))>>;
defm CMOVLE  : cmov_inst<0x64, "cmovle",  CmpOpFrag<(i64 (setle node:$R, (i64 0)))>>;
defm CMOVGT  : cmov_inst<0x66, "cmovgt",  CmpOpFrag<(i64 (setgt node:$R, (i64 0)))>>;
defm CMOVGE  : cmov_inst<0x46, "cmovge",  CmpOpFrag<(i64 (setge node:$R, (i64 0)))>>;
defm CMOVLBC : cmov_inst<0x16, "cmovlbc", CmpOpFrag<(i64 (xor   node:$R, (i64 1)))>>;
defm CMOVLBS : cmov_inst<0x14, "cmovlbs", CmpOpFrag<(i64 (and   node:$R, (i64 1)))>>;

//General pattern for cmov
def : Pat<(select GPRC:$which, GPRC:$src1, GPRC:$src2),
      (CMOVNEr GPRC:$which, GPRC:$src1, GPRC:$src2)>;
def : Pat<(select GPRC:$which, GPRC:$src1, immUExt8:$src2),
      (CMOVEQi GPRC:$which, immUExt8:$src2, GPRC:$src1)>;

//Invert sense when we can for constants:
def : Pat<(select (i64 (seteq GPRC:$RCOND, 0)), GPRC:$RTRUE, immUExt8:$RFALSE),
          (CMOVNEi GPRC:$RCOND, immUExt8:$RFALSE, GPRC:$RTRUE)>;
def : Pat<(select (i64 (setne GPRC:$RCOND, 0)), GPRC:$RTRUE, immUExt8:$RFALSE),
          (CMOVEQi GPRC:$RCOND, immUExt8:$RFALSE, GPRC:$RTRUE)>;
def : Pat<(select (i64 (setgt GPRC:$RCOND, 0)), GPRC:$RTRUE, immUExt8:$RFALSE),
          (CMOVLEi GPRC:$RCOND, immUExt8:$RFALSE, GPRC:$RTRUE)>;
def : Pat<(select (i64 (setge GPRC:$RCOND, 0)), GPRC:$RTRUE, immUExt8:$RFALSE),
          (CMOVLTi GPRC:$RCOND, immUExt8:$RFALSE, GPRC:$RTRUE)>;
def : Pat<(select (i64 (setlt GPRC:$RCOND, 0)), GPRC:$RTRUE, immUExt8:$RFALSE),
          (CMOVGEi GPRC:$RCOND, immUExt8:$RFALSE, GPRC:$RTRUE)>;
def : Pat<(select (i64 (setle GPRC:$RCOND, 0)), GPRC:$RTRUE, immUExt8:$RFALSE),
          (CMOVGTi GPRC:$RCOND, immUExt8:$RFALSE, GPRC:$RTRUE)>;

multiclass all_inst<bits<6> opc, bits<7> funl, bits<7> funq,
                    string asmstr, PatFrag OpNode, SchedWrite itin,
                    bit isComm = 0> {
  let isCommutable = isComm in
  def Lr : OForm< opc, funl, !strconcat(asmstr, "l $RA,$RB,$RC"),
               [(set GPRC:$RC, (intop (OpNode GPRC:$RA, GPRC:$RB)))], itin>;
  def Li : OFormL<opc, funl, !strconcat(asmstr, "l $RA,$L,$RC"),
               [(set GPRC:$RC, (intop (OpNode GPRC:$RA, immUExt8:$L)))], itin>;
  let isCommutable = isComm in
  def Qr : OForm< opc, funq, !strconcat(asmstr, "q $RA,$RB,$RC"),
               [(set GPRC:$RC, (OpNode GPRC:$RA, GPRC:$RB))], itin>;
  def Qi : OFormL<opc, funq, !strconcat(asmstr, "q $RA,$L,$RC"),
               [(set GPRC:$RC, (OpNode GPRC:$RA, immUExt8:$L))], itin>;
}

let isCommutable = 1 in
def MULLr : OForm< 0x13, 0x00, "mull $RA,$RB,$RC",
                   [(set GPRC:$RC, (intop (mul GPRC:$RA, GPRC:$RB)))], s_imull>;
def MULLi : OFormL<0x13, 0x00, "mull $RA,$L,$RC",
                   [(set GPRC:$RC, (intop (mul GPRC:$RA, immUExt8:$L)))], s_imull>;
let isCommutable = 1 in
def MULQr : OForm< 0x13, 0x20, "mulq $RA,$RB,$RC",
                   [(set GPRC:$RC, (mul GPRC:$RA, GPRC:$RB))], s_imulq>;
def MULQi : OFormL<0x13, 0x20, "mulq $RA,$L,$RC",
                   [(set GPRC:$RC, (mul GPRC:$RA, immUExt8:$L))], s_imulq>;
// Integer arithmetic with overflow trap (/v, Alpha ARM Section 4.4).
def ADDLVr : OForm< 0x10, 0x40, "addl/v $RA,$RB,$RC", [], s_iadd>;
def ADDLVi : OFormL<0x10, 0x40, "addl/v $RA,$L,$RC",  [], s_iadd>;
def ADDQVr : OForm< 0x10, 0x60, "addq/v $RA,$RB,$RC", [], s_iadd>;
def ADDQVi : OFormL<0x10, 0x60, "addq/v $RA,$L,$RC",  [], s_iadd>;
def SUBLVr : OForm< 0x10, 0x49, "subl/v $RA,$RB,$RC", [], s_iadd>;
def SUBLVi : OFormL<0x10, 0x49, "subl/v $RA,$L,$RC",  [], s_iadd>;
def SUBQVr : OForm< 0x10, 0x69, "subq/v $RA,$RB,$RC", [], s_iadd>;
def SUBQVi : OFormL<0x10, 0x69, "subq/v $RA,$L,$RC",  [], s_iadd>;
def MULLVr : OForm< 0x13, 0x40, "mull/v $RA,$RB,$RC", [], s_imull>;
def MULLVi : OFormL<0x13, 0x40, "mull/v $RA,$L,$RC",  [], s_imull>;
def MULQVr : OForm< 0x13, 0x60, "mulq/v $RA,$RB,$RC", [], s_imulq>;
def MULQVi : OFormL<0x13, 0x60, "mulq/v $RA,$L,$RC",  [], s_imulq>;
defm ADD   : all_inst<0x10, 0x00, 0x20, "add",   BinOpFrag<(add node:$LHS, node:$RHS)>, s_iadd, 1>;
defm S4ADD : all_inst<0x10, 0x02, 0x22, "s4add", add4, s_iadd>;
defm S8ADD : all_inst<0x10, 0x12, 0x32, "s8add", add8, s_iadd>;
defm S4SUB : all_inst<0x10, 0x0B, 0x2B, "s4sub", sub4, s_iadd>;
defm S8SUB : all_inst<0x10, 0x1B, 0x3B, "s8sub", sub8, s_iadd>;
defm SUB   : all_inst<0x10, 0x09, 0x29, "sub",   BinOpFrag<(sub node:$LHS, node:$RHS)>, s_iadd>;
//Const cases since legalize does sub x, int -> add x, inv(int) + 1
def : Pat<(intop (add GPRC:$RA, immUExt8neg:$L)), (SUBLi GPRC:$RA, immUExt8neg:$L)>;
def : Pat<(add GPRC:$RA, immUExt8neg:$L), (SUBQi GPRC:$RA, immUExt8neg:$L)>;
def : Pat<(intop (add4 GPRC:$RA, immUExt8neg:$L)), (S4SUBLi GPRC:$RA, immUExt8neg:$L)>;
def : Pat<(add4 GPRC:$RA, immUExt8neg:$L), (S4SUBQi GPRC:$RA, immUExt8neg:$L)>;
def : Pat<(intop (add8 GPRC:$RA, immUExt8neg:$L)), (S8SUBLi GPRC:$RA, immUExt8neg:$L)>;
def : Pat<(add8 GPRC:$RA, immUExt8neg:$L), (S8SUBQi GPRC:$RA, immUExt8neg:$L)>;

multiclass log_inst<bits<6> opc, bits<7> fun, string asmstr, SDNode OpNode,
                    SchedWrite itin, bit isComm = 0> {
let isCommutable = isComm in
def r : OForm<opc, fun, !strconcat(asmstr, " $RA,$RB,$RC"),
              [(set GPRC:$RC, (OpNode GPRC:$RA, GPRC:$RB))], itin>;
def i : OFormL<opc, fun, !strconcat(asmstr, " $RA,$L,$RC"),
              [(set GPRC:$RC, (OpNode GPRC:$RA, immUExt8:$L))], itin>;
}
multiclass inv_inst<bits<6> opc, bits<7> fun, string asmstr, SDNode OpNode,
                    SchedWrite itin, bit isComm = 0> {
let isCommutable = isComm in
def r : OForm<opc, fun, !strconcat(asmstr, " $RA,$RB,$RC"),
              [(set GPRC:$RC, (OpNode GPRC:$RA, (not GPRC:$RB)))], itin>;
def i : OFormL<opc, fun, !strconcat(asmstr, " $RA,$L,$RC"),
              [(set GPRC:$RC, (OpNode GPRC:$RA, immUExt8inv:$L))], itin>;
}

defm AND   : log_inst<0x11, 0x00, "and",   and,   s_ilog, 1>;
defm BIC   : inv_inst<0x11, 0x08, "bic",   and,   s_ilog>;
defm BIS   : log_inst<0x11, 0x20, "bis",   or,    s_ilog, 1>;
defm ORNOT : inv_inst<0x11, 0x28, "ornot", or,    s_ilog>;
defm XOR   : log_inst<0x11, 0x40, "xor",   xor,   s_ilog, 1>;
defm EQV   : inv_inst<0x11, 0x48, "eqv",   xor,   s_ilog, 1>;

defm SL    : log_inst<0x12, 0x39, "sll",   shl,   s_ishf>;
defm SRA   : log_inst<0x12, 0x3c, "sra",   sra,   s_ishf>;
defm SRL   : log_inst<0x12, 0x34, "srl",   srl,   s_ishf>;
defm UMULH : log_inst<0x13, 0x30, "umulh", mulhu, s_imulh, 1>;
def : Pat<(int_alpha_umulh GPRC:$RA, GPRC:$RB), (UMULHr GPRC:$RA, GPRC:$RB)>;
def : Pat<(int_alpha_umulh GPRC:$RA, immUExt8:$L), (UMULHi GPRC:$RA, immUExt8:$L)>;

def CTLZ     : OForm2<0x1C, 0x32, "ctlz $RB,$RC",
                      [(set GPRC:$RC, (ctlz GPRC:$RB))], s_imisc>,
               Requires<[HasCT]>;
def CTPOP    : OForm2<0x1C, 0x30, "ctpop $RB,$RC",
                      [(set GPRC:$RC, (ctpop GPRC:$RB))], s_imisc>,
               Requires<[HasCT]>;
def CTTZ     : OForm2<0x1C, 0x33, "cttz $RB,$RC",
                      [(set GPRC:$RC, (cttz GPRC:$RB))], s_imisc>,
               Requires<[HasCT]>;
def : Pat<(ctlz_zero_poison GPRC:$RB), (CTLZ GPRC:$RB)>, Requires<[HasCT]>;
def : Pat<(cttz_zero_poison GPRC:$RB), (CTTZ GPRC:$RB)>, Requires<[HasCT]>;

// Byte-manipulation instructions (base Alpha ISA: opcode 0x12).
let hasSideEffects = 0 in {
def EXTBL    : OForm< 0x12, 0x06, "extbl $RA,$RB,$RC",
                      [(set GPRC:$RC, (Alpha_extbl GPRC:$RA, GPRC:$RB))], s_ishf>;
def EXTWL    : OForm< 0x12, 0x16, "extwl $RA,$RB,$RC",
                      [(set GPRC:$RC, (Alpha_extwl GPRC:$RA, GPRC:$RB))], s_ishf>;
def EXTLL    : OForm< 0x12, 0x26, "extll $RA,$RB,$RC",
                      [(set GPRC:$RC, (and (srl GPRC:$RA, (shl GPRC:$RB, 3)), 4294967295))], s_ishf>;
def EXTQL    : OForm< 0x12, 0x36, "extql $RA,$RB,$RC", [], s_ishf>;
def EXTWH    : OForm< 0x12, 0x5A, "extwh $RA,$RB,$RC",
                      [(set GPRC:$RC, (Alpha_extwh GPRC:$RA, GPRC:$RB))], s_ishf>;
def EXTLH    : OForm< 0x12, 0x6A, "extlh $RA,$RB,$RC", [], s_ishf>;
def EXTQH    : OForm< 0x12, 0x7A, "extqh $RA,$RB,$RC", [], s_ishf>;
def EXTBLi   : OFormL<0x12, 0x06, "extbl $RA,$L,$RC", [], s_ishf>;
def EXTWLi   : OFormL<0x12, 0x16, "extwl $RA,$L,$RC", [], s_ishf>;
def EXTLLi   : OFormL<0x12, 0x26, "extll $RA,$L,$RC", [], s_ishf>;
def EXTQLi   : OFormL<0x12, 0x36, "extql $RA,$L,$RC", [], s_ishf>;
def EXTWHi   : OFormL<0x12, 0x5A, "extwh $RA,$L,$RC", [], s_ishf>;
def EXTLHi   : OFormL<0x12, 0x6A, "extlh $RA,$L,$RC", [], s_ishf>;
def EXTQHi   : OFormL<0x12, 0x7A, "extqh $RA,$L,$RC", [], s_ishf>;
}

def : Pat<(and (srl GPRC:$RA, (shl GPRC:$RB, 3)), 255),
          (EXTBL GPRC:$RA, GPRC:$RB)>;
def : Pat<(and (srl GPRC:$RA, (shl GPRC:$RB, 3)), 65535),
          (EXTWL GPRC:$RA, GPRC:$RB)>;

let hasSideEffects = 0 in {
def INSBL    : OForm< 0x12, 0x0B, "insbl $RA,$RB,$RC",
                      [(set GPRC:$RC, (Alpha_insbl GPRC:$RA, GPRC:$RB))], s_ishf>;
def INSWL    : OForm< 0x12, 0x1B, "inswl $RA,$RB,$RC",
                      [(set GPRC:$RC, (Alpha_inswl GPRC:$RA, GPRC:$RB))], s_ishf>;
def INSLL    : OForm< 0x12, 0x2B, "insll $RA,$RB,$RC", [], s_ishf>;
def INSQL    : OForm< 0x12, 0x3B, "insql $RA,$RB,$RC", [], s_ishf>;
def INSWH    : OForm< 0x12, 0x57, "inswh $RA,$RB,$RC",
                      [(set GPRC:$RC, (Alpha_inswh GPRC:$RA, GPRC:$RB))], s_ishf>;
def INSLH    : OForm< 0x12, 0x67, "inslh $RA,$RB,$RC", [], s_ishf>;
def INSQH    : OForm< 0x12, 0x77, "insqh $RA,$RB,$RC", [], s_ishf>;
def INSBLi   : OFormL<0x12, 0x0B, "insbl $RA,$L,$RC", [], s_ishf>;
def INSWLi   : OFormL<0x12, 0x1B, "inswl $RA,$L,$RC", [], s_ishf>;
def INSLLi   : OFormL<0x12, 0x2B, "insll $RA,$L,$RC", [], s_ishf>;
def INSQLi   : OFormL<0x12, 0x3B, "insql $RA,$L,$RC", [], s_ishf>;
def INSWHi   : OFormL<0x12, 0x57, "inswh $RA,$L,$RC", [], s_ishf>;
def INSLHi   : OFormL<0x12, 0x67, "inslh $RA,$L,$RC", [], s_ishf>;
def INSQHi   : OFormL<0x12, 0x77, "insqh $RA,$L,$RC", [], s_ishf>;
}

// 1-instruction byte/word/longword insert for byte-aligned left shifts of
// masked low bytes/words/longwords (Alpha ARM 4.6.2).
def : Pat<(shl (and GPRC:$RA, 255), immByteShift:$L),
          (INSBLi GPRC:$RA, (ByteOffX immByteShift:$L))>;
def : Pat<(shl (and GPRC:$RA, 65535), immByteShift:$L),
          (INSWLi GPRC:$RA, (ByteOffX immByteShift:$L))>;
def : Pat<(shl (and GPRC:$RA, 4294967295), immByteShift:$L),
          (INSLLi GPRC:$RA, (ByteOffX immByteShift:$L))>;
def : Pat<(shl (and GPRC:$RA, 255), (shl GPRC:$RB, 3)),
          (INSBL GPRC:$RA, GPRC:$RB)>;
def : Pat<(shl (and GPRC:$RA, 65535), (shl GPRC:$RB, 3)),
          (INSWL GPRC:$RA, GPRC:$RB)>;
def : Pat<(shl (and GPRC:$RA, 4294967295), (shl GPRC:$RB, 3)),
          (INSLL GPRC:$RA, GPRC:$RB)>;

let hasSideEffects = 0 in {
def MSKBL    : OForm< 0x12, 0x02, "mskbl $RA,$RB,$RC",
                      [(set GPRC:$RC, (Alpha_mskbl GPRC:$RA, GPRC:$RB))], s_ishf>;
def MSKWL    : OForm< 0x12, 0x12, "mskwl $RA,$RB,$RC",
                      [(set GPRC:$RC, (Alpha_mskwl GPRC:$RA, GPRC:$RB))], s_ishf>;
def MSKLL    : OForm< 0x12, 0x22, "mskll $RA,$RB,$RC", [], s_ishf>;
def MSKQL    : OForm< 0x12, 0x32, "mskql $RA,$RB,$RC", [], s_ishf>;
def MSKWH    : OForm< 0x12, 0x52, "mskwh $RA,$RB,$RC",
                      [(set GPRC:$RC, (Alpha_mskwh GPRC:$RA, GPRC:$RB))], s_ishf>;
def MSKLH    : OForm< 0x12, 0x62, "msklh $RA,$RB,$RC", [], s_ishf>;
def MSKQH    : OForm< 0x12, 0x72, "mskqh $RA,$RB,$RC", [], s_ishf>;
def MSKBLi   : OFormL<0x12, 0x02, "mskbl $RA,$L,$RC", [], s_ishf>;
def MSKWLi   : OFormL<0x12, 0x12, "mskwl $RA,$L,$RC", [], s_ishf>;
def MSKLLi   : OFormL<0x12, 0x22, "mskll $RA,$L,$RC", [], s_ishf>;
def MSKQLi   : OFormL<0x12, 0x32, "mskql $RA,$L,$RC", [], s_ishf>;
def MSKWHi   : OFormL<0x12, 0x52, "mskwh $RA,$L,$RC", [], s_ishf>;
def MSKLHi   : OFormL<0x12, 0x62, "msklh $RA,$L,$RC", [], s_ishf>;
def MSKQHi   : OFormL<0x12, 0x72, "mskqh $RA,$L,$RC", [], s_ishf>;

def SEXTB    : OForm2<0x1C, 0x00, "sextb $RB,$RC",
                      [(set GPRC:$RC, (sext_inreg GPRC:$RB, i8))], s_isext>,
               Requires<[HasBWX]>;
def SEXTW    : OForm2<0x1C, 0x01, "sextw $RB,$RC",
                      [(set GPRC:$RC, (sext_inreg GPRC:$RB, i16))], s_isext>,
               Requires<[HasBWX]>;

def ZAPr     : OForm< 0x12, 0x30, "zap $RA,$RB,$RC", [], s_ishf>;
def ZAPi     : OFormL<0x12, 0x30, "zap $RA,$L,$RC", [], s_ishf>;
def ZAPNOTr  : OForm< 0x12, 0x31, "zapnot $RA,$RB,$RC", [], s_ishf>;
def ZAPNOTi  : OFormL<0x12, 0x31, "zapnot $RA,$L,$RC", [], s_ishf>;
}

// Define the pattern that produces ZAPNOTi.
def : Pat<(zappat:$imm GPRC:$RA),
          (ZAPNOTi GPRC:$RA, (iZAPX GPRC:$imm))>;


//Comparison, int
// cmpbge performs 8 parallel byte comparisons (writing bits 0..7), so it must
// not be matched to a single-byte boolean setuge.
let hasSideEffects = 0 in {
def CMPBGE  : OForm< 0x10, 0x0F, "cmpbge $RA,$RB,$RC", [], s_icomp>;
def CMPBGEi : OFormL<0x10, 0x0F, "cmpbge $RA,$L,$RC", [], s_icomp>;
}
let isCommutable = 1 in
def CMPEQ   : OForm< 0x10, 0x2D, "cmpeq $RA,$RB,$RC",
                     [(set GPRC:$RC, (seteq GPRC:$RA, GPRC:$RB))], s_icomp>;
def CMPEQi  : OFormL<0x10, 0x2D, "cmpeq $RA,$L,$RC",
                     [(set GPRC:$RC, (seteq GPRC:$RA, immUExt8:$L))], s_icomp>;
def CMPLE   : OForm< 0x10, 0x6D, "cmple $RA,$RB,$RC",
                     [(set GPRC:$RC, (setle GPRC:$RA, GPRC:$RB))], s_icomp>;
def CMPLEi  : OFormL<0x10, 0x6D, "cmple $RA,$L,$RC",
                     [(set GPRC:$RC, (setle GPRC:$RA, immUExt8:$L))], s_icomp>;
def CMPLT   : OForm< 0x10, 0x4D, "cmplt $RA,$RB,$RC",
                     [(set GPRC:$RC, (setlt GPRC:$RA, GPRC:$RB))], s_icomp>;
def CMPLTi  : OFormL<0x10, 0x4D, "cmplt $RA,$L,$RC",
                     [(set GPRC:$RC, (setlt GPRC:$RA, immUExt8:$L))], s_icomp>;
def CMPULE  : OForm< 0x10, 0x3D, "cmpule $RA,$RB,$RC",
                     [(set GPRC:$RC, (setule GPRC:$RA, GPRC:$RB))], s_icomp>;
def CMPULEi : OFormL<0x10, 0x3D, "cmpule $RA,$L,$RC",
                     [(set GPRC:$RC, (setule GPRC:$RA, immUExt8:$L))], s_icomp>;
def CMPULT  : OForm< 0x10, 0x1D, "cmpult $RA,$RB,$RC",
                     [(set GPRC:$RC, (setult GPRC:$RA, GPRC:$RB))], s_icomp>;
def CMPULTi : OFormL<0x10, 0x1D, "cmpult $RA,$L,$RC",
                     [(set GPRC:$RC, (setult GPRC:$RA, immUExt8:$L))], s_icomp>;

//Patterns for unsupported int comparisons
def : Pat<(setueq GPRC:$X, GPRC:$Y), (CMPEQ GPRC:$X, GPRC:$Y)>;
def : Pat<(setueq GPRC:$X, immUExt8:$Y), (CMPEQi GPRC:$X, immUExt8:$Y)>;

def : Pat<(setugt GPRC:$X, GPRC:$Y), (CMPULT GPRC:$Y, GPRC:$X)>;
def : Pat<(setugt immUExt8:$X, GPRC:$Y), (CMPULTi GPRC:$Y, immUExt8:$X)>;

def : Pat<(setuge GPRC:$X, GPRC:$Y), (CMPULE GPRC:$Y, GPRC:$X)>;
def : Pat<(setuge immUExt8:$X, GPRC:$Y), (CMPULEi GPRC:$Y, immUExt8:$X)>;

def : Pat<(setgt GPRC:$X, GPRC:$Y), (CMPLT GPRC:$Y, GPRC:$X)>;
def : Pat<(setgt immUExt8:$X, GPRC:$Y), (CMPLTi GPRC:$Y, immUExt8:$X)>;

def : Pat<(setge GPRC:$X, GPRC:$Y), (CMPLE GPRC:$Y, GPRC:$X)>;
def : Pat<(setge immUExt8:$X, GPRC:$Y), (CMPLEi GPRC:$Y, immUExt8:$X)>;

let AddedComplexity = 2 in {
def : Pat<(setne GPRC:$X, 0), (CMPULT R31, GPRC:$X)>;
def : Pat<(setune GPRC:$X, 0), (CMPULT R31, GPRC:$X)>;
}
def : Pat<(setne GPRC:$X, GPRC:$Y), (CMPEQi (CMPEQ GPRC:$X, GPRC:$Y), 0)>;

// Fold (select (setne X, Y), T, F) into 2 instructions instead of 3.
// Non-zero imm8 avoids shadowing 1-instruction CMOVNEr/CMOVEQi when Y == 0.
def : Pat<(select (i64 (setne GPRC:$X, GPRC:$Y)), GPRC:$T, GPRC:$F),
          (CMOVEQr (CMPEQ GPRC:$X, GPRC:$Y), GPRC:$T, GPRC:$F)>;
def : Pat<(select (i64 (setne GPRC:$X, immUExt8NonZero:$Y)), GPRC:$T, GPRC:$F),
          (CMOVEQr (CMPEQi GPRC:$X, immUExt8NonZero:$Y), GPRC:$T, GPRC:$F)>;
def : Pat<(select (i64 (setne GPRC:$X, GPRC:$Y)), GPRC:$T, immUExt8:$F),
          (CMOVNEi (CMPEQ GPRC:$X, GPRC:$Y), immUExt8:$F, GPRC:$T)>;
def : Pat<(select (i64 (setne GPRC:$X, immUExt8NonZero:$Y)), GPRC:$T, immUExt8:$F),
          (CMOVNEi (CMPEQi GPRC:$X, immUExt8NonZero:$Y), immUExt8:$F, GPRC:$T)>;
def : Pat<(select (i64 (setne GPRC:$X, GPRC:$Y)), immUExt8:$T, GPRC:$F),
          (CMOVEQi (CMPEQ GPRC:$X, GPRC:$Y), immUExt8:$T, GPRC:$F)>;
def : Pat<(select (i64 (setne GPRC:$X, immUExt8NonZero:$Y)), immUExt8:$T, GPRC:$F),
          (CMOVEQi (CMPEQi GPRC:$X, immUExt8NonZero:$Y), immUExt8:$T, GPRC:$F)>;
def : Pat<(setne GPRC:$X, immUExt8:$Y), (CMPEQi (CMPEQi GPRC:$X, immUExt8:$Y), 0)>;

def : Pat<(setune GPRC:$X, GPRC:$Y), (CMPEQi (CMPEQ GPRC:$X, GPRC:$Y), 0)>;
def : Pat<(setune GPRC:$X, immUExt8:$Y), (CMPEQi (CMPEQi GPRC:$X, immUExt8:$Y), 0)>;


// RETDAGp omits Uses = [R26] until PEI inserts callee-saved $26 spills and
// restores (see AlphaFrameLowering::processFunctionBeforeFrameFinalized), so
// MachineVerifier does not see an undefined $26 use after calls and
// shrink-wrapping is not pinned to return blocks.
let isCodeGenOnly = 1, isReturn = 1, isTerminator = 1, isBarrier = 1,
    hasSideEffects = 0, RA = 31, RB = 26, DISP = 1,
    SchedRW = [s_jsr, AlphaReadBaseAddr] in {
  let Uses = [R26] in
  def RETDAG : MbrForm< 0x1A, 0x02, (ins), "ret $$31,($$26),1", s_jsr>; //Return from subroutine
  def RETDAGp : MbrpForm< 0x1A, 0x02, (ins), "ret $$31,($$26),1", [(retflag)], s_jsr>; //Return from subroutine
}

// Tail calls: direct `br $31,callee` (COFF) or indirect `jmp $31,($27),0`
// after the epilogue. The argument registers follow as implicit uses.
let isCall = 1, isTerminator = 1, isReturn = 1, isBarrier = 1,
    isCodeGenOnly = 1, hasNoSchedulingInfo = 1, Uses = [R30] in
  def TCRETURNdi : PseudoInstAlpha<(outs), (ins i64imm:$dst, variable_ops),
                                   "# TCRETURNdi $dst", [], s_jsr>;
let isCall = 1, isTerminator = 1, isReturn = 1, isBarrier = 1,
    isCodeGenOnly = 1, hasNoSchedulingInfo = 1, Uses = [R27, R30] in
  def TCRETURNri : PseudoInstAlpha<(outs), (ins variable_ops),
                                   "# TCRETURNri", [], s_jsr>;

// Returns from Windows exception-handling funclets.  A catch funclet returns
// its continuation address in v0 (R0); both forms return through ra (R26)
// (implicit $r26 is attached by PEI once $26 spills/restores are in place).
let isTerminator = 1, hasSideEffects = 1, isBarrier = 1, hasCtrlDep = 1,
    isCodeGenOnly = 1, isReturn = 1, isEHScopeReturn = 1,
    hasNoSchedulingInfo = 1 in {
  def CLEANUPRET : PseudoInstAlpha<(outs), (ins), "# CLEANUPRET",
                                   [(cleanupret bb)], s_jsr>;
  let Defs = [R0] in
  def CATCHRET : PseudoInstAlpha<
      (outs), (ins brtarget:$dst, brtarget:$from), "# CATCHRET $dst",
      [(catchret bb:$dst, bb:$from)], s_jsr>;
}

let isCodeGenOnly = 1, isBranch = 1, isTerminator = 1, isBarrier = 1,
    isIndirectBranch = 1, RA = 31, DISP = 0,
    SchedRW = [s_jsr, AlphaReadBaseAddr] in
def JMP : MbrpForm< 0x1A, 0x00, (ins GPRC:$RB), "jmp $$31,($RB),0",
          [(brind GPRC:$RB)], s_jsr>; //Jump

// BFormD is the branch format and marks its instructions as terminators, but
// a call is not one: PEI must place callee-saved reloads after it.
let isCodeGenOnly = 1, isCall = 1, isBranch = 0, isTerminator = 0, RA = 26,
    Defs = [R0, R1, R2, R3, R4, R5, R6, R7, R8, R16, R17, R18, R19,
            R20, R21, R22, R23, R24, R25, R26, R27, R28, R29,
            F0, F1,
            F10, F11, F12, F13, F14, F15, F16, F17, F18, F19,
            F20, F21, F22, F23, F24, F25, F26, F27, F28, F29, F30] in {
    def BSR : BFormD<0x34, "bsr $$26,$$$DISP..ng", [], s_jsr>; //Branch to subroutine
}
let isCodeGenOnly = 1, isCall = 1, RA = 26, RB = 27, DISP = 0,
    Defs = [R0, R1, R2, R3, R4, R5, R6, R7, R8, R16, R17, R18, R19,
            R20, R21, R22, R23, R24, R25, R26, R27, R28, R29,
            F0, F1,
            F10, F11, F12, F13, F14, F15, F16, F17, F18, F19,
            F20, F21, F22, F23, F24, F25, F26, F27, F28, F29, F30],
    Uses = [R27], SchedRW = [s_jsr, AlphaReadBaseAddr] in {
    def JSR : MbrForm< 0x1A, 0x01, (ins), "jsr $$26,($$27),0", s_jsr>; //Jump to subroutine
    let Uses = [R27, R29] in
    def JSRl : MbrForm<0x1A, 0x01, (ins),
                       "jsr $$26,($$27),0\t\t!lituse_jsr", s_jsr>;
}

// Atomic ELF direct call pseudo: expanded in AlphaAsmPrinter into
// `ldq $27, callee($29) !literal; jsr $26,($27),0 !lituse_jsr;
//  ldah $29,0($26) !gpdisp!N; lda $29,0($29) !gpdisp!N` so LITERAL and
// LITUSE_JSR can never be separated and $gp is always reloaded after calls.
let isCall = 1, isCodeGenOnly = 1, hasNoSchedulingInfo = 1,
    Defs = [R0, R1, R2, R3, R4, R5, R6, R7, R8, R16, R17, R18, R19,
            R20, R21, R22, R23, R24, R25, R26, R27, R28,
            F0, F1,
            F10, F11, F12, F13, F14, F15, F16, F17, F18, F19,
            F20, F21, F22, F23, F24, F25, F26, F27, F28, F29, F30],
    Uses = [R29] in
  def CALL_ELF_LIT : PseudoInstAlpha<(outs), (ins i64imm:$callee, variable_ops),
                                     "# CALL_ELF_LIT $callee", [], s_jsr>;

// ELF OSF/ABI division/remainder helpers (__divq/__divqu/__remq/__remqu)
// take inputs in $24/$25, return in $27, link in $23, and preserve $24/$25/$26/$29.
let isCodeGenOnly = 1, isCall = 1, RA = 23, RB = 27, DISP = 0,
    Defs = [R23, R27, R28], Uses = [R24, R25, R27],
    SchedRW = [s_jsr, ReadDefault, ReadDefault, AlphaReadBaseAddr] in
  def JSRs : MbrForm< 0x1A, 0x01, (ins), "jsr $$23,($$27),0", s_jsr>; //Jump to div or rem

// Architectural 3-operand jump / call / return / coroutine forms (Alpha ARM 4.3).
let SchedRW = [s_jsr, ReadDefault, AlphaReadBaseAddr] in {
def JMP_R         : MbrForm<0x1A, 0x00, (ins GPRC:$RA, GPRC:$RB, s14imm:$DISP),
                            "jmp $RA,($RB),$DISP", s_jsr>;
def JSR_R         : MbrForm<0x1A, 0x01, (ins GPRC:$RA, GPRC:$RB, s14imm:$DISP),
                            "jsr $RA,($RB),$DISP", s_jsr>;
def RET_R         : MbrForm<0x1A, 0x02, (ins GPRC:$RA, GPRC:$RB, s14imm:$DISP),
                            "ret $RA,($RB),$DISP", s_jsr>;
def JSR_COROUTINE : MbrForm<0x1A, 0x03, (ins GPRC:$RA, GPRC:$RB, s14imm:$DISP),
                            "jsr_coroutine $RA,($RB),$DISP", s_jsr>;
}


let OutOperandList = (outs GPRC:$RA), InOperandList = (ins s64imm:$DISP, GPRC:$RB),
    SchedRW = [s_ild, AlphaReadBaseAddr] in {
def LDQ   : MForm<0x29, 1, "ldq $RA,$DISP($RB)",
                 [(set GPRC:$RA, (load (add GPRC:$RB, immSExt16:$DISP)))], s_ild>;
let mayLoad = 1, DecoderMethod = "decodeLDQU" in
def LDQ_U : MForm<0x0B, 0, "ldq_u $RA,$DISP($RB)",
                 [(set GPRC:$RA, (Alpha_ldq_u (add GPRC:$RB, immSExt16:$DISP)))], s_ild>;
let isCodeGenOnly = 1 in {
def LDQr  : MForm<0x29, 1, "ldq $RA,$DISP($RB)\t\t!gprellow",
                 [(set GPRC:$RA, (load (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB)))], s_ild>;
def LDQq1 : MForm<0x29, 1, "ldq $RA,$DISP($RB)\t\t!refq1",
                 [(set GPRC:$RA, (load (Alpha_refq1 tglobaladdr:$DISP, GPRC:$RB)))], s_ild>;
}
def LDL   : MForm<0x28, 1, "ldl $RA,$DISP($RB)",
                 [(set GPRC:$RA, (sextloadi32 (add GPRC:$RB, immSExt16:$DISP)))], s_ild>;
let isCodeGenOnly = 1 in
def LDLr  : MForm<0x28, 1, "ldl $RA,$DISP($RB)\t\t!gprellow",
                 [(set GPRC:$RA, (sextloadi32 (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB)))], s_ild>;
let Predicates = [HasBWX] in {
def LDBU  : MForm<0x0A, 1, "ldbu $RA,$DISP($RB)",
                 [(set GPRC:$RA, (zextloadi8 (add GPRC:$RB, immSExt16:$DISP)))], s_ild>;
let isCodeGenOnly = 1 in
def LDBUr : MForm<0x0A, 1, "ldbu $RA,$DISP($RB)\t\t!gprellow",
                 [(set GPRC:$RA, (zextloadi8 (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB)))], s_ild>;
def LDWU  : MForm<0x0C, 1, "ldwu $RA,$DISP($RB)",
                 [(set GPRC:$RA, (zextloadi16 (add GPRC:$RB, immSExt16:$DISP)))], s_ild>;
let isCodeGenOnly = 1 in
def LDWUr : MForm<0x0C, 1, "ldwu $RA,$DISP($RB)\t\t!gprellow",
                 [(set GPRC:$RA, (zextloadi16 (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB)))], s_ild>;
}
}


let OutOperandList = (outs), InOperandList = (ins GPRC:$RA, s64imm:$DISP, GPRC:$RB),
    SchedRW = [s_ist, AlphaReadIStoreData, AlphaReadBaseAddr] in {
let Predicates = [HasBWX] in {
def STB   : MForm<0x0E, 0, "stb $RA,$DISP($RB)",
                 [(truncstorei8 GPRC:$RA, (add GPRC:$RB, immSExt16:$DISP))], s_ist>;
let isCodeGenOnly = 1 in
def STBr  : MForm<0x0E, 0, "stb $RA,$DISP($RB)\t\t!gprellow",
                 [(truncstorei8 GPRC:$RA, (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB))], s_ist>;
def STW   : MForm<0x0D, 0, "stw $RA,$DISP($RB)",
                 [(truncstorei16 GPRC:$RA, (add GPRC:$RB, immSExt16:$DISP))], s_ist>;
let isCodeGenOnly = 1 in
def STWr  : MForm<0x0D, 0, "stw $RA,$DISP($RB)\t\t!gprellow",
                 [(truncstorei16 GPRC:$RA, (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB))], s_ist>;
}
def STL   : MForm<0x2C, 0, "stl $RA,$DISP($RB)",
                 [(truncstorei32 GPRC:$RA, (add GPRC:$RB, immSExt16:$DISP))], s_ist>;
let isCodeGenOnly = 1 in
def STLr  : MForm<0x2C, 0, "stl $RA,$DISP($RB)\t\t!gprellow",
                 [(truncstorei32 GPRC:$RA, (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB))], s_ist>;
def STQ   : MForm<0x2D, 0, "stq $RA,$DISP($RB)",
                 [(store GPRC:$RA, (add GPRC:$RB, immSExt16:$DISP))], s_ist>;
let isCodeGenOnly = 1 in
def STQr  : MForm<0x2D, 0, "stq $RA,$DISP($RB)\t\t!gprellow",
                 [(store GPRC:$RA, (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB))], s_ist>;
let mayStore = 1 in
def STQ_U : MForm<0x0F, 0, "stq_u $RA,$DISP($RB)",
                 [(Alpha_stq_u GPRC:$RA, (add GPRC:$RB, immSExt16:$DISP))], s_ist>;
}

// Non-BWX 0-displacement unaligned quadword load/store patterns.
def : Pat<(Alpha_ldq_u GPRC:$RB), (LDQ_U 0, GPRC:$RB)>;
def : Pat<(Alpha_stq_u GPRC:$RA, GPRC:$RB), (STQ_U GPRC:$RA, 0, GPRC:$RB)>;

//Load address
let OutOperandList = (outs GPRC:$RA), InOperandList = (ins s64imm:$DISP, GPRC:$RB),
    hasSideEffects = 0, isReMaterializable = 1 in {
def LDA   : MForm<0x08, 0, "lda $RA,$DISP($RB)",
                 [(set GPRC:$RA, (add GPRC:$RB, immSExt16:$DISP))], s_lda>;
def LDAH  : MForm<0x09, 0, "ldah $RA,$DISP($RB)",
                 [], s_lda>;  //Load address high
let isCodeGenOnly = 1 in {
def LDAr  : MForm<0x08, 0, "lda $RA,$DISP($RB)\t\t!gprellow",
                 [(set GPRC:$RA, (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB))], s_lda>;  //Load address
def LDAHr : MForm<0x09, 0, "ldah $RA,$DISP($RB)\t\t!gprelhigh",
                 [(set GPRC:$RA, (Alpha_gprelhi tglobaladdr:$DISP, GPRC:$RB))], s_lda>;  //Load address high
// Alpha64 COFF 48-bit address relocations (REFQ3 -> sll 32 -> REFQ2 -> REFQ1).
def LDAq3  : MForm<0x08, 0, "lda $RA,$DISP($RB)\t\t!refq3",
                  [(set GPRC:$RA, (Alpha_refq3 tglobaladdr:$DISP, GPRC:$RB))], s_lda>;
def LDAHq2 : MForm<0x09, 0, "ldah $RA,$DISP($RB)\t\t!refq2",
                  [(set GPRC:$RA, (Alpha_refq2 tglobaladdr:$DISP, GPRC:$RB))], s_lda>;
def LDAq1  : MForm<0x08, 0, "lda $RA,$DISP($RB)\t\t!refq1",
                  [(set GPRC:$RA, (Alpha_refq1 tglobaladdr:$DISP, GPRC:$RB))], s_lda>;
// Windows COFF section-relative TLS relocations (SECRELHI / SECRELLO).
def LDAHsr : MForm<0x09, 0, "ldah $RA,$DISP($RB)\t\t!secrelhi",
                  [(set GPRC:$RA, (Alpha_secrelhi tglobaltlsaddr:$DISP, GPRC:$RB))], s_lda>;
def LDAsr  : MForm<0x08, 0, "lda $RA,$DISP($RB)\t\t!secrello",
                  [(set GPRC:$RA, (Alpha_secrello tglobaltlsaddr:$DISP, GPRC:$RB))], s_lda>;
def LDAt  : MForm<0x08, 0, "lda $RA,$DISP($RB)\t\t!tprello",
                 [(set GPRC:$RA, (Alpha_tprello tglobaltlsaddr:$DISP,
                                  GPRC:$RB))], s_lda>;
def LDAHt : MForm<0x09, 0, "ldah $RA,$DISP($RB)\t\t!tprelhi",
                  [(set GPRC:$RA, (Alpha_tprelhi tglobaltlsaddr:$DISP,
                                   GPRC:$RB))], s_lda>;
}
}

// High-16 shifted add (`ldah`) and 2-part 32-bit immediate add (`ldah`+`lda`).
def : Pat<(add GPRC:$RB, immLDAH:$imm),
          (LDAH (LH16 immLDAH:$imm), GPRC:$RB)>;
def : Pat<(add GPRC:$RB, immConst2PartAdd:$imm),
          (LDA (LL16 immConst2PartAdd:$imm),
               (LDAH (LH16 immConst2PartAdd:$imm), GPRC:$RB))>;

let OutOperandList = (outs), InOperandList = (ins F4RC:$RA, s64imm:$DISP, GPRC:$RB),
    SchedRW = [s_fst, AlphaReadFStoreData, AlphaReadBaseAddr] in {
def STS  : MForm<0x26, 0, "sts $RA,$DISP($RB)",
                [(store F4RC:$RA, (add GPRC:$RB, immSExt16:$DISP))], s_fst>;
let isCodeGenOnly = 1 in
def STSr : MForm<0x26, 0, "sts $RA,$DISP($RB)\t\t!gprellow",
                [(store F4RC:$RA, (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB))], s_fst>;
}
let OutOperandList = (outs F4RC:$RA), InOperandList = (ins s64imm:$DISP, GPRC:$RB),
    SchedRW = [s_fld, AlphaReadBaseAddr] in {
def LDS  : MForm<0x22, 1, "lds $RA,$DISP($RB)",
                [(set F4RC:$RA, (load (add GPRC:$RB, immSExt16:$DISP)))], s_fld>;
let isCodeGenOnly = 1 in
def LDSr : MForm<0x22, 1, "lds $RA,$DISP($RB)\t\t!gprellow",
                [(set F4RC:$RA, (load (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB)))], s_fld>;
}
let OutOperandList = (outs), InOperandList = (ins F8RC:$RA, s64imm:$DISP, GPRC:$RB),
    SchedRW = [s_fst, AlphaReadFStoreData, AlphaReadBaseAddr] in {
def STT  : MForm<0x27, 0, "stt $RA,$DISP($RB)",
                 [(store F8RC:$RA, (add GPRC:$RB, immSExt16:$DISP))], s_fst>;
let isCodeGenOnly = 1 in
def STTr : MForm<0x27, 0, "stt $RA,$DISP($RB)\t\t!gprellow",
                 [(store F8RC:$RA, (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB))], s_fst>;
}
let OutOperandList = (outs F8RC:$RA), InOperandList = (ins s64imm:$DISP, GPRC:$RB),
    SchedRW = [s_fld, AlphaReadBaseAddr] in {
def LDT  : MForm<0x23, 1, "ldt $RA,$DISP($RB)",
                [(set F8RC:$RA, (load (add GPRC:$RB, immSExt16:$DISP)))], s_fld>;
let isCodeGenOnly = 1 in
def LDTr : MForm<0x23, 1, "ldt $RA,$DISP($RB)\t\t!gprellow",
                [(set F8RC:$RA, (load (Alpha_gprello tglobaladdr:$DISP, GPRC:$RB)))], s_fld>;
}

// VAX floating-point memory operations (Alpha ARM Section 4.3).
let mayStore = 1, hasSideEffects = 0,
    OutOperandList = (outs), InOperandList = (ins F4RC:$RA, s64imm:$DISP, GPRC:$RB),
    SchedRW = [s_fst, AlphaReadFStoreData, AlphaReadBaseAddr] in
def STF  : MForm<0x24, 0, "stf $RA,$DISP($RB)", [], s_fst>;
let mayLoad = 1, hasSideEffects = 0,
    OutOperandList = (outs F4RC:$RA), InOperandList = (ins s64imm:$DISP, GPRC:$RB),
    SchedRW = [s_fld, AlphaReadBaseAddr] in
def LDF  : MForm<0x20, 1, "ldf $RA,$DISP($RB)", [], s_fld>;
let mayStore = 1, hasSideEffects = 0,
    OutOperandList = (outs), InOperandList = (ins F8RC:$RA, s64imm:$DISP, GPRC:$RB),
    SchedRW = [s_fst, AlphaReadFStoreData, AlphaReadBaseAddr] in
def STG  : MForm<0x25, 0, "stg $RA,$DISP($RB)", [], s_fst>;
let mayLoad = 1, hasSideEffects = 0,
    OutOperandList = (outs F8RC:$RA), InOperandList = (ins s64imm:$DISP, GPRC:$RB),
    SchedRW = [s_fld, AlphaReadBaseAddr] in
def LDG  : MForm<0x21, 1, "ldg $RA,$DISP($RB)", [], s_fld>;


//constpool rels
def : Pat<(i64 (load (Alpha_gprello tconstpool:$DISP, GPRC:$RB))),
          (LDQr tconstpool:$DISP, GPRC:$RB)>;
def : Pat<(i64 (sextloadi32 (Alpha_gprello tconstpool:$DISP, GPRC:$RB))),
          (LDLr tconstpool:$DISP, GPRC:$RB)>;
def : Pat<(i64 (zextloadi8 (Alpha_gprello tconstpool:$DISP, GPRC:$RB))),
          (LDBUr tconstpool:$DISP, GPRC:$RB)>, Requires<[HasBWX]>;
def : Pat<(i64 (zextloadi16 (Alpha_gprello tconstpool:$DISP, GPRC:$RB))),
          (LDWUr tconstpool:$DISP, GPRC:$RB)>, Requires<[HasBWX]>;
def : Pat<(i64 (Alpha_gprello tconstpool:$DISP, GPRC:$RB)),
          (LDAr tconstpool:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_gprelhi tconstpool:$DISP, GPRC:$RB)),
          (LDAHr tconstpool:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_gprello texternalsym:$DISP, GPRC:$RB)),
          (LDAr texternalsym:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_gprelhi texternalsym:$DISP, GPRC:$RB)),
          (LDAHr texternalsym:$DISP, GPRC:$RB)>;
def : Pat<(f32 (load (Alpha_gprello tconstpool:$DISP, GPRC:$RB))),
          (LDSr tconstpool:$DISP, GPRC:$RB)>;
def : Pat<(f64 (load (Alpha_gprello tconstpool:$DISP, GPRC:$RB))),
          (LDTr tconstpool:$DISP, GPRC:$RB)>;

// Alpha64 REFQ3/REFQ2/REFQ1 rels for constpool, externalsym, and jumptable.
def : Pat<(i64 (Alpha_refq3 tconstpool:$DISP, GPRC:$RB)),
          (LDAq3 tconstpool:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_refq2 tconstpool:$DISP, GPRC:$RB)),
          (LDAHq2 tconstpool:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_refq1 tconstpool:$DISP, GPRC:$RB)),
          (LDAq1 tconstpool:$DISP, GPRC:$RB)>;
def : Pat<(i64 (load (Alpha_refq1 tconstpool:$DISP, GPRC:$RB))),
          (LDQq1 tconstpool:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_refq3 texternalsym:$DISP, GPRC:$RB)),
          (LDAq3 texternalsym:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_refq2 texternalsym:$DISP, GPRC:$RB)),
          (LDAHq2 texternalsym:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_refq1 texternalsym:$DISP, GPRC:$RB)),
          (LDAq1 texternalsym:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_refq3 tjumptable:$DISP, GPRC:$RB)),
          (LDAq3 tjumptable:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_refq2 tjumptable:$DISP, GPRC:$RB)),
          (LDAHq2 tjumptable:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_refq1 tjumptable:$DISP, GPRC:$RB)),
          (LDAq1 tjumptable:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_refq3 tblockaddress:$DISP, GPRC:$RB)),
          (LDAq3 tblockaddress:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_refq2 tblockaddress:$DISP, GPRC:$RB)),
          (LDAHq2 tblockaddress:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_refq1 tblockaddress:$DISP, GPRC:$RB)),
          (LDAq1 tblockaddress:$DISP, GPRC:$RB)>;

//jumptable and blockaddress rels
def : Pat<(i64 (Alpha_gprelhi tjumptable:$DISP, GPRC:$RB)),
          (LDAHr tjumptable:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_gprello tjumptable:$DISP, GPRC:$RB)),
          (LDAr tjumptable:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_gprelhi tblockaddress:$DISP, GPRC:$RB)),
          (LDAHr tblockaddress:$DISP, GPRC:$RB)>;
def : Pat<(i64 (Alpha_gprello tblockaddress:$DISP, GPRC:$RB)),
          (LDAr tblockaddress:$DISP, GPRC:$RB)>;


//misc ext patterns
def : Pat<(i64 (extloadi8 (add GPRC:$RB, immSExt16:$DISP))),
          (LDBU   immSExt16:$DISP, GPRC:$RB)>, Requires<[HasBWX]>;
def : Pat<(i64 (extloadi16 (add GPRC:$RB, immSExt16:$DISP))),
          (LDWU  immSExt16:$DISP, GPRC:$RB)>, Requires<[HasBWX]>;
def : Pat<(i64 (extloadi32 (add GPRC:$RB, immSExt16:$DISP))),
          (LDL   immSExt16:$DISP, GPRC:$RB)>;

//0 disp patterns
def : Pat<(i64 (load GPRC:$addr)),
          (LDQ  0, GPRC:$addr)>;
def : Pat<(f64 (load GPRC:$addr)),
          (LDT  0, GPRC:$addr)>;
def : Pat<(f32 (load GPRC:$addr)),
          (LDS  0, GPRC:$addr)>;
def : Pat<(i64 (sextloadi32 GPRC:$addr)),
          (LDL  0, GPRC:$addr)>;
def : Pat<(i64 (zextloadi16 GPRC:$addr)),
          (LDWU 0, GPRC:$addr)>, Requires<[HasBWX]>;
def : Pat<(i64 (zextloadi8 GPRC:$addr)),
          (LDBU 0, GPRC:$addr)>, Requires<[HasBWX]>;
def : Pat<(i64 (extloadi8 GPRC:$addr)),
          (LDBU 0, GPRC:$addr)>, Requires<[HasBWX]>;
def : Pat<(i64 (extloadi16 GPRC:$addr)),
          (LDWU 0, GPRC:$addr)>, Requires<[HasBWX]>;
def : Pat<(i64 (extloadi32 GPRC:$addr)),
          (LDL  0, GPRC:$addr)>;

def : Pat<(store GPRC:$DATA, GPRC:$addr),
          (STQ  GPRC:$DATA, 0, GPRC:$addr)>;
def : Pat<(store F8RC:$DATA, GPRC:$addr),
          (STT  F8RC:$DATA, 0, GPRC:$addr)>;
def : Pat<(store F4RC:$DATA, GPRC:$addr),
          (STS  F4RC:$DATA, 0, GPRC:$addr)>;
def : Pat<(truncstorei32 GPRC:$DATA, GPRC:$addr),
          (STL  GPRC:$DATA, 0, GPRC:$addr)>;
def : Pat<(truncstorei16 GPRC:$DATA, GPRC:$addr),
          (STW GPRC:$DATA, 0, GPRC:$addr)>, Requires<[HasBWX]>;
def : Pat<(truncstorei8 GPRC:$DATA, GPRC:$addr),
          (STB GPRC:$DATA, 0, GPRC:$addr)>, Requires<[HasBWX]>;


//load address, relocated gpdisp form
let isCodeGenOnly = 1, OutOperandList = (outs GPRC:$RA),
    InOperandList = (ins s16imm:$DISP, GPRC:$RB, s16imm:$NUM) in {
def LDAg  : MForm<0x08, 0, "lda $RA,0($RB)\t\t!gpdisp!$NUM", [], s_lda>;  //Load address
def LDAHg : MForm<0x09, 0, "ldah $RA,0($RB)\t\t!gpdisp!$NUM", [], s_lda>;  //Load address
}

//Load quad, relocated literal / TLS GOT form
let isCodeGenOnly = 1, OutOperandList = (outs GPRC:$RA),
    InOperandList = (ins s64imm:$DISP, GPRC:$RB),
    SchedRW = [s_ild, AlphaReadBaseAddr] in {
let isReMaterializable = 1 in
def LDQl : MForm<0x29, 1, "ldq $RA,$DISP($RB)\t\t!literal",
                 [(set GPRC:$RA, (Alpha_rellit tglobaladdr:$DISP, GPRC:$RB))], s_ild>;
def LDQt : MForm<0x29, 1, "ldq $RA,$DISP($RB)\t\t!gottprel",
                 [(set GPRC:$RA, (Alpha_gottprel tglobaltlsaddr:$DISP,
                                  GPRC:$RB))], s_ild>;
}
def : Pat<(Alpha_rellit texternalsym:$ext, GPRC:$RB),
          (LDQl texternalsym:$ext, GPRC:$RB)>;

let OutOperandList = (outs GPRC:$RR),
    InOperandList = (ins GPRC:$RA, s64imm:$DISP, GPRC:$RB),
    Constraints = "$RA = $RR", mayStore = 1, hasSideEffects = 1,
    SchedRW = [s_ist, AlphaReadIStoreData, AlphaReadBaseAddr] in {
def STQ_C : MForm<0x2F, 0, "stq_c $RA,$DISP($RB)", [], s_ist>;
def STL_C : MForm<0x2E, 0, "stl_c $RA,$DISP($RB)", [], s_ist>;
}
let OutOperandList = (outs GPRC:$RA),
    InOperandList = (ins s64imm:$DISP, GPRC:$RB),
    mayLoad = 1, hasSideEffects = 1,
    SchedRW = [s_ild, AlphaReadBaseAddr] in {
def LDQ_L : MForm<0x2B, 0, "ldq_l $RA,$DISP($RB)", [], s_ild>;
def LDL_L : MForm<0x2A, 0, "ldl_l $RA,$DISP($RB)", [], s_ild>;
}

let isCodeGenOnly = 1, hasSideEffects = 1 in
def RPCC : MfcForm<0x18, 0xC000, "rpcc $RA", s_rpcc>; //Read process cycle counter
let hasSideEffects = 1, DecoderMethod = "decodeRPCC" in
def RPCC_R : InstAlpha<0x18, "rpcc $RA,($RB)", s_rpcc> {
  let OutOperandList = (outs GPRC:$RA);
  let InOperandList = (ins GPRC:$RB);
  bits<5> RA;
  bits<5> RB;
  let Inst{25-21} = RA;
  let Inst{20-16} = RB;
  let Inst{15-0} = 0xC000;
}
def AMASK : OForm2<0x11, 0x61, "amask $RB,$RC", [(set GPRC:$RC, (int_alpha_amask GPRC:$RB))], s_imisc>;
def AMASKi : InstAlpha<0x11, "amask $L,$RC", s_imisc> {
  let OutOperandList = (outs GPRC:$RC);
  let InOperandList = (ins u8imm:$L);
  bits<5> RC;
  bits<8> L;
  let Inst{25-21} = 31;
  let Inst{20-13} = L;
  let Inst{12} = 1;
  let Inst{11-5} = 0x61;
  let Inst{4-0} = RC;
}
def IMPLVER : InstAlpha<0x11, "implver $RC", s_imisc> {
  let OutOperandList = (outs GPRC:$RC);
  let InOperandList = (ins);
  let Pattern = [(set GPRC:$RC, (int_alpha_implver))];
  bits<5> RC;
  let Inst{25-21} = 31;
  let Inst{20-13} = 1;
  let Inst{12} = 1;
  let Inst{11-5} = 0x6C;
  let Inst{4-0} = RC;
}
let hasSideEffects = 1 in
def CALL_PAL : PALForm<0x00, (ins callpalimm:$FUNCTION), "call_pal $FUNCTION", s_imisc>;
let isCodeGenOnly = 1, hasSideEffects = 1, OutOperandList = (outs R0RC:$RA), InOperandList = (ins) in {
  def RDUNIQUE : InstAlpha<0x00, "call_pal 0x9e", s_imisc> {
    let Pattern = [(set R0RC:$RA, (Alpha_rdunique))];
    let Inst{25-0} = 0x9e;
  }
  def RDTEB : InstAlpha<0x00, "call_pal 0xae", s_imisc>,
              Requires<[IsAlpha64]> {
    let Pattern = [(set R0RC:$RA, (Alpha_rdteb))];
    let Inst{25-0} = 0xae;
  }
  def RDTEB32 : InstAlpha<0x00, "call_pal 0xab", s_imisc>,
                Requires<[IsAlpha32]> {
    let Pattern = [(set R0RC:$RA, (Alpha_rdteb))];
    let Inst{25-0} = 0xab;
  }
}
let isCodeGenOnly = 1, hasSideEffects = 1, OutOperandList = (outs), InOperandList = (ins R16RC:$CODE) in {
  def GENTRAP : InstAlpha<0x00, "call_pal 0xaa", s_imisc> {
    let Pattern = [(int_alpha_gentrap R16RC:$CODE)];
    let Inst{25-0} = 0xaa;
  }
}
let hasSideEffects = 1 in {
def TRAPB : MfcPForm<0x18, 0x0000, "trapb", s_trapb>;    //Trap barrier
def EXCB  : MfcPForm<0x18, 0x0400, "excb",  s_trapb>;    //Exception barrier
def MB    : MfcPForm<0x18, 0x4000, "mb",    s_barrier>;  //Memory barrier
def WMB   : MfcPForm<0x18, 0x4400, "wmb",   s_mem_misc>; //Write memory barrier
}

// First-class LLVM intrinsic selection patterns for Alpha system/ALU builtins.
def : Pat<(int_alpha_rdteb), (RDTEB)>, Requires<[IsAlpha64]>;
def : Pat<(int_alpha_rdteb), (RDTEB32)>, Requires<[IsAlpha32]>;
def : Pat<(int_alpha_mb), (MB)>;
def : Pat<(int_alpha_wmb), (WMB)>;
def : Pat<(int_alpha_trapb), (TRAPB)>;
def : Pat<(int_alpha_excb), (EXCB)>;
def : Pat<(int_alpha_rpcc), (RPCC)>;
def : Pat<(int_alpha_callpal timm:$FUNC), (CALL_PAL timm:$FUNC)>;
def : Pat<(int_alpha_cmpbge GPRC:$RA, GPRC:$RB), (CMPBGE GPRC:$RA, GPRC:$RB)>;
def : Pat<(int_alpha_cmpbge GPRC:$RA, immUExt8:$L), (CMPBGEi GPRC:$RA, immUExt8:$L)>;
def : Pat<(int_alpha_zap GPRC:$RA, GPRC:$RB), (ZAPr GPRC:$RA, GPRC:$RB)>;
def : Pat<(int_alpha_zap GPRC:$RA, immUExt8:$L), (ZAPi GPRC:$RA, immUExt8:$L)>;
def : Pat<(int_alpha_zapnot GPRC:$RA, GPRC:$RB), (ZAPNOTr GPRC:$RA, GPRC:$RB)>;
def : Pat<(int_alpha_zapnot GPRC:$RA, immUExt8:$L), (ZAPNOTi GPRC:$RA, immUExt8:$L)>;

// Hardware cache prefetch & write-hint instructions (Alpha ARM 4.2 / 4.11).
let isCodeGenOnly = 1, OutOperandList = (outs),
    InOperandList = (ins s64imm:$DISP, GPRC:$RB), RA = 31, mayLoad = 1 in {
  let SchedRW = [s_ild, AlphaReadBaseAddr] in {
    def PREFETCH     : MForm<0x28, 0, "ldl $$31,$DISP($RB)",  [], s_ild>;
    def PREFETCH_EN  : MForm<0x29, 0, "ldq $$31,$DISP($RB)",  [], s_ild>;
  }
  let SchedRW = [s_fld, AlphaReadBaseAddr] in {
    def PREFETCH_M   : MForm<0x22, 0, "lds $$f31,$DISP($RB)", [], s_fld>;
    def PREFETCH_MEN : MForm<0x23, 0, "ldt $$f31,$DISP($RB)", [], s_fld>;
  }
}
let OutOperandList = (outs), InOperandList = (ins GPRC:$RB),
    RA = 31, hasSideEffects = 1,
    SchedRW = [s_mem_misc, AlphaReadBaseAddr] in {
  let DISP = 0x8000 in def FETCH   : MForm<0x18, 0, "fetch 0($RB)",   [], s_mem_misc>;
  let DISP = 0xA000 in def FETCH_M : MForm<0x18, 0, "fetch_m 0($RB)", [], s_mem_misc>;
  let DISP = 0xE800 in def ECB     : MForm<0x18, 0, "ecb ($RB)",      [], s_mem_misc>;
  let DISP = 0xF800 in def WH64    : MForm<0x18, 0, "wh64 ($RB)",     [], s_mem_misc>;
  let DISP = 0xFC00 in def WH64EN  : MForm<0x18, 0, "wh64en ($RB)",   [], s_mem_misc>;
}

def : Pat<(atomic_fence (timm), (timm)), (MB)>;

//===----------------------------------------------------------------------===//
// IEEE Floating-Point Operations & Qualifier Multiclasses (Alpha ARM 4.10)
//===----------------------------------------------------------------------===//
//
// Function code bit layout (bits 15-5, 11 bits):
//   bits 10-8: trap enable (000=none, 001=/u or /v, 101=/su or /sv,
//                           111=/sui or /svi)
//   bits  7-6: rounding mode (00=/c, 01=/m, 10=normal, 11=/d)
//   bits  5-0: base operation code

multiclass IEEEFP3Op<bits<6> base, string mnem, RegisterClass RC,
                     SDPatternOperator OpNode, SchedWrite itin, bit isComm = 0> {
  let OutOperandList = (outs RC:$RC), InOperandList = (ins RC:$RA, RC:$RB),
      hasSideEffects = 0, mayRaiseFPException = 1 in {
    // Default CodeGen /su (normal rounding) keeps the canonical record name.
    let isCommutable = isComm in
    def ""    : FPForm<0x16, {0b101, 0b10, base}, mnem # "/su $RA,$RB,$RC",
                       [(set RC:$RC, (OpNode RC:$RA, RC:$RB))], itin>;
    def _NONE : FPForm<0x16, {0b000, 0b10, base}, mnem # " $RA,$RB,$RC",    [], itin>;
    def _C    : FPForm<0x16, {0b000, 0b00, base}, mnem # "/c $RA,$RB,$RC",  [], itin>;
    def _M    : FPForm<0x16, {0b000, 0b01, base}, mnem # "/m $RA,$RB,$RC",  [], itin>;
    def _D    : FPForm<0x16, {0b000, 0b11, base}, mnem # "/d $RA,$RB,$RC",  [], itin>;
    def _U    : FPForm<0x16, {0b001, 0b10, base}, mnem # "/u $RA,$RB,$RC",  [], itin>;
    def _UC   : FPForm<0x16, {0b001, 0b00, base}, mnem # "/uc $RA,$RB,$RC", [], itin>;
    def _UM   : FPForm<0x16, {0b001, 0b01, base}, mnem # "/um $RA,$RB,$RC", [], itin>;
    def _UD   : FPForm<0x16, {0b001, 0b11, base}, mnem # "/ud $RA,$RB,$RC", [], itin>;
    def _SUC  : FPForm<0x16, {0b101, 0b00, base}, mnem # "/suc $RA,$RB,$RC",[], itin>;
    def _SUM  : FPForm<0x16, {0b101, 0b01, base}, mnem # "/sum $RA,$RB,$RC",[], itin>;
    def _SUD  : FPForm<0x16, {0b101, 0b11, base}, mnem # "/sud $RA,$RB,$RC",[], itin>;
    def _SUI  : FPForm<0x16, {0b111, 0b10, base}, mnem # "/sui $RA,$RB,$RC",[], itin>;
    def _SUIC : FPForm<0x16, {0b111, 0b00, base}, mnem # "/suic $RA,$RB,$RC",[], itin>;
    def _SUIM : FPForm<0x16, {0b111, 0b01, base}, mnem # "/suim $RA,$RB,$RC",[], itin>;
    def _SUID : FPForm<0x16, {0b111, 0b11, base}, mnem # "/suid $RA,$RB,$RC",[], itin>;
  }
}

multiclass IEEEFP2OpSU<bits<6> opc, bits<6> base, string mnem,
                       RegisterClass DstRC, RegisterClass SrcRC,
                       list<dag> pat, SchedWrite itin> {
  let OutOperandList = (outs DstRC:$RC), InOperandList = (ins SrcRC:$RB),
      RA = 31, mayRaiseFPException = 1 in {
    def ""    : FPForm<opc, {0b101, 0b10, base}, mnem # "/su $RB,$RC",  pat, itin>;
    def _NONE : FPForm<opc, {0b000, 0b10, base}, mnem # " $RB,$RC",     [],  itin>;
    def _C    : FPForm<opc, {0b000, 0b00, base}, mnem # "/c $RB,$RC",   [],  itin>;
    def _M    : FPForm<opc, {0b000, 0b01, base}, mnem # "/m $RB,$RC",   [],  itin>;
    def _D    : FPForm<opc, {0b000, 0b11, base}, mnem # "/d $RB,$RC",   [],  itin>;
    def _U    : FPForm<opc, {0b001, 0b10, base}, mnem # "/u $RB,$RC",   [],  itin>;
    def _UC   : FPForm<opc, {0b001, 0b00, base}, mnem # "/uc $RB,$RC",  [],  itin>;
    def _UM   : FPForm<opc, {0b001, 0b01, base}, mnem # "/um $RB,$RC",  [],  itin>;
    def _UD   : FPForm<opc, {0b001, 0b11, base}, mnem # "/ud $RB,$RC",  [],  itin>;
    def _SUC  : FPForm<opc, {0b101, 0b00, base}, mnem # "/suc $RB,$RC", [],  itin>;
    def _SUM  : FPForm<opc, {0b101, 0b01, base}, mnem # "/sum $RB,$RC", [],  itin>;
    def _SUD  : FPForm<opc, {0b101, 0b11, base}, mnem # "/sud $RB,$RC", [],  itin>;
    def _SUI  : FPForm<opc, {0b111, 0b10, base}, mnem # "/sui $RB,$RC", [],  itin>;
    def _SUIC : FPForm<opc, {0b111, 0b00, base}, mnem # "/suic $RB,$RC",[],  itin>;
    def _SUIM : FPForm<opc, {0b111, 0b01, base}, mnem # "/suim $RB,$RC",[],  itin>;
    def _SUID : FPForm<opc, {0b111, 0b11, base}, mnem # "/suid $RB,$RC",[],  itin>;
  }
}

multiclass IEEEFP2OpBase<bits<6> base, string mnem, RegisterClass DstRC,
                         RegisterClass SrcRC, list<dag> pat, SchedWrite itin> {
  let OutOperandList = (outs DstRC:$RC), InOperandList = (ins SrcRC:$RB),
      RA = 31 in {
    def ""    : FPForm<0x16, {0b000, 0b10, base}, mnem # " $RB,$RC",     pat, itin>;
    def _C    : FPForm<0x16, {0b000, 0b00, base}, mnem # "/c $RB,$RC",   [],  itin>;
    def _M    : FPForm<0x16, {0b000, 0b01, base}, mnem # "/m $RB,$RC",   [],  itin>;
    def _D    : FPForm<0x16, {0b000, 0b11, base}, mnem # "/d $RB,$RC",   [],  itin>;
    let mayRaiseFPException = 1 in {
    def _U    : FPForm<0x16, {0b001, 0b10, base}, mnem # "/u $RB,$RC",   [],  itin>;
    def _UC   : FPForm<0x16, {0b001, 0b00, base}, mnem # "/uc $RB,$RC",  [],  itin>;
    def _UM   : FPForm<0x16, {0b001, 0b01, base}, mnem # "/um $RB,$RC",  [],  itin>;
    def _UD   : FPForm<0x16, {0b001, 0b11, base}, mnem # "/ud $RB,$RC",  [],  itin>;
    def _SU   : FPForm<0x16, {0b101, 0b10, base}, mnem # "/su $RB,$RC",  [],  itin>;
    def _SUC  : FPForm<0x16, {0b101, 0b00, base}, mnem # "/suc $RB,$RC", [],  itin>;
    def _SUM  : FPForm<0x16, {0b101, 0b01, base}, mnem # "/sum $RB,$RC", [],  itin>;
    def _SUD  : FPForm<0x16, {0b101, 0b11, base}, mnem # "/sud $RB,$RC", [],  itin>;
    def _SUI  : FPForm<0x16, {0b111, 0b10, base}, mnem # "/sui $RB,$RC", [],  itin>;
    def _SUIC : FPForm<0x16, {0b111, 0b00, base}, mnem # "/suic $RB,$RC",[],  itin>;
    def _SUIM : FPForm<0x16, {0b111, 0b01, base}, mnem # "/suim $RB,$RC",[],  itin>;
    def _SUID : FPForm<0x16, {0b111, 0b11, base}, mnem # "/suid $RB,$RC",[],  itin>;
    }
  }
}

multiclass IEEEFP2OpV<bits<6> base, string mnem, RegisterClass DstRC,
                      RegisterClass SrcRC, list<dag> pat, SchedWrite itin> {
  let OutOperandList = (outs DstRC:$RC), InOperandList = (ins SrcRC:$RB),
      RA = 31, mayRaiseFPException = 1 in {
    def ""    : FPForm<0x16, {0b101, 0b00, base}, mnem # "/svc $RB,$RC", pat, itin>;
    def _NONE : FPForm<0x16, {0b000, 0b10, base}, mnem # " $RB,$RC",     [],  itin>;
    def _C    : FPForm<0x16, {0b000, 0b00, base}, mnem # "/c $RB,$RC",   [],  itin>;
    def _M    : FPForm<0x16, {0b000, 0b01, base}, mnem # "/m $RB,$RC",   [],  itin>;
    def _D    : FPForm<0x16, {0b000, 0b11, base}, mnem # "/d $RB,$RC",   [],  itin>;
    def _V    : FPForm<0x16, {0b001, 0b10, base}, mnem # "/v $RB,$RC",   [],  itin>;
    def _VC   : FPForm<0x16, {0b001, 0b00, base}, mnem # "/vc $RB,$RC",  [],  itin>;
    def _VM   : FPForm<0x16, {0b001, 0b01, base}, mnem # "/vm $RB,$RC",  [],  itin>;
    def _VD   : FPForm<0x16, {0b001, 0b11, base}, mnem # "/vd $RB,$RC",  [],  itin>;
    def _SV   : FPForm<0x16, {0b101, 0b10, base}, mnem # "/sv $RB,$RC",  [],  itin>;
    def _SVM  : FPForm<0x16, {0b101, 0b01, base}, mnem # "/svm $RB,$RC", [],  itin>;
    def _SVD  : FPForm<0x16, {0b101, 0b11, base}, mnem # "/svd $RB,$RC", [],  itin>;
    def _SVI  : FPForm<0x16, {0b111, 0b10, base}, mnem # "/svi $RB,$RC", [],  itin>;
    def _SVIC : FPForm<0x16, {0b111, 0b00, base}, mnem # "/svic $RB,$RC",[],  itin>;
    def _SVIM : FPForm<0x16, {0b111, 0b01, base}, mnem # "/svim $RB,$RC",[],  itin>;
    def _SVID : FPForm<0x16, {0b111, 0b11, base}, mnem # "/svid $RB,$RC",[],  itin>;
  }
}

// Floats (S_floating)
let Predicates = [HasFIX] in
defm SQRTS : IEEEFP2OpSU<0x14, 0x0B, "sqrts", F4RC, F4RC,
                         [(set F4RC:$RC, (any_fsqrt F4RC:$RB))], s_fsqrts>;
defm ADDS  : IEEEFP3Op<0x00, "adds", F4RC, any_fadd, s_fadd, 1>;
defm SUBS  : IEEEFP3Op<0x01, "subs", F4RC, any_fsub, s_fadd>;
defm MULS  : IEEEFP3Op<0x02, "muls", F4RC, any_fmul, s_fmul, 1>;
defm DIVS  : IEEEFP3Op<0x03, "divs", F4RC, any_fdiv, s_fdivs>;

let isCodeGenOnly = 1, OutOperandList = (outs F4RC:$RC),
    InOperandList = (ins F4RC:$RA, F4RC:$RB), hasSideEffects = 0 in {
def CPYSS  : FPForm<0x17, 0x020, "cpys $RA,$RB,$RC",
                   [(set F4RC:$RC, (fcopysign F4RC:$RB, F4RC:$RA))], s_fcpys>;
def CPYSES : FPForm<0x17, 0x022, "cpyse $RA,$RB,$RC", [], s_fcpys>;
def CPYSNS : FPForm<0x17, 0x021, "cpysn $RA,$RB,$RC",
                   [(set F4RC:$RC, (fneg (fcopysign F4RC:$RB, F4RC:$RA)))], s_fcpys>;
}

// Doubles (T_floating)
let Predicates = [HasFIX] in
defm SQRTT : IEEEFP2OpSU<0x14, 0x2B, "sqrtt", F8RC, F8RC,
                         [(set F8RC:$RC, (any_fsqrt F8RC:$RB))], s_fsqrtt>;
defm ADDT  : IEEEFP3Op<0x20, "addt", F8RC, any_fadd, s_fadd, 1>;
defm SUBT  : IEEEFP3Op<0x21, "subt", F8RC, any_fsub, s_fadd>;
defm MULT  : IEEEFP3Op<0x22, "mult", F8RC, any_fmul, s_fmul, 1>;
defm DIVT  : IEEEFP3Op<0x23, "divt", F8RC, any_fdiv, s_fdivt>;

let OutOperandList = (outs F8RC:$RC), InOperandList = (ins F8RC:$RA, F8RC:$RB),
    hasSideEffects = 0 in {
def CPYST  : FPForm<0x17, 0x020, "cpys $RA,$RB,$RC",
                   [(set F8RC:$RC, (fcopysign F8RC:$RB, F8RC:$RA))], s_fcpys>;
def CPYSET : FPForm<0x17, 0x022, "cpyse $RA,$RB,$RC", [], s_fcpys>;
def CPYSNT : FPForm<0x17, 0x021, "cpysn $RA,$RB,$RC",
                   [(set F8RC:$RC, (fneg (fcopysign F8RC:$RB, F8RC:$RA)))], s_fcpys>;

let mayRaiseFPException = 1 in {
let isCommutable = 1 in
def CMPTEQ      : FPForm<0x16, 0x5A5, "cmpteq/su $RA,$RB,$RC", [], s_fadd>;
def CMPTEQ_NONE : FPForm<0x16, 0x0A5, "cmpteq $RA,$RB,$RC",    [], s_fadd>;
def CMPTLE      : FPForm<0x16, 0x5A7, "cmptle/su $RA,$RB,$RC", [], s_fadd>;
def CMPTLE_NONE : FPForm<0x16, 0x0A7, "cmptle $RA,$RB,$RC",    [], s_fadd>;
def CMPTLT      : FPForm<0x16, 0x5A6, "cmptlt/su $RA,$RB,$RC", [], s_fadd>;
def CMPTLT_NONE : FPForm<0x16, 0x0A6, "cmptlt $RA,$RB,$RC",    [], s_fadd>;
let isCommutable = 1 in
def CMPTUN      : FPForm<0x16, 0x5A4, "cmptun/su $RA,$RB,$RC", [], s_fadd>;
def CMPTUN_NONE : FPForm<0x16, 0x0A4, "cmptun $RA,$RB,$RC",    [], s_fadd>;
}
}

// Floating-Point Control Register moves (Alpha ARM Section 4.10.6).
let hasSideEffects = 1, DecoderMethod = "decodeFPCR" in {
def MF_FPCR : InstAlpha<0x17, "mf_fpcr $FA", s_fpcr> {
  let OutOperandList = (outs F8RC:$FA);
  let InOperandList = (ins);
  bits<5> FA;
  let Inst{25-21} = FA;
  let Inst{20-16} = FA;
  let Inst{15-5}  = 0x025;
  let Inst{4-0}   = FA;
}
def MT_FPCR : InstAlpha<0x17, "mt_fpcr $FA", s_fpcr> {
  let OutOperandList = (outs);
  let InOperandList = (ins F8RC:$FA);
  bits<5> FA;
  let Inst{25-21} = FA;
  let Inst{20-16} = FA;
  let Inst{15-5}  = 0x024;
  let Inst{4-0}   = FA;
}
}
let isCodeGenOnly = 1, hasSideEffects = 1 in {
def MF_FPCR3 : FPForm<0x17, 0x025, "mf_fpcr $RA,$RB,$RC", [], s_fpcr> {
  let OutOperandList = (outs F8RC:$RC);
  let InOperandList = (ins F8RC:$RA, F8RC:$RB);
}
def MT_FPCR3 : FPForm<0x17, 0x024, "mt_fpcr $RA,$RB,$RC", [], s_fpcr> {
  let OutOperandList = (outs);
  let InOperandList = (ins F8RC:$RA, F8RC:$RB, F8RC:$RC);
}
}

// Single-precision (S_floating) registers hold canonical T_floating values on
// Alpha (Alpha ARM 4.10), so cmpt*/su compares F4RC directly without cvtst/s.
let OutOperandList = (outs F8RC:$RC), InOperandList = (ins F4RC:$RA, F4RC:$RB),
    isCodeGenOnly = 1, hasSideEffects = 0, mayRaiseFPException = 1 in {
let isCommutable = 1 in
def CMPTEQs : FPForm<0x16, 0x5A5, "cmpteq/su $RA,$RB,$RC", [], s_fadd>;
def CMPTLEs : FPForm<0x16, 0x5A7, "cmptle/su $RA,$RB,$RC", [], s_fadd>;
def CMPTLTs : FPForm<0x16, 0x5A6, "cmptlt/su $RA,$RB,$RC", [], s_fadd>;
let isCommutable = 1 in
def CMPTUNs : FPForm<0x16, 0x5A4, "cmptun/su $RA,$RB,$RC", [], s_fadd>;
}

//More CPYS forms (CodeGen mixed F4RC/F8RC views of the same encoding):
let isCodeGenOnly = 1, OutOperandList = (outs F8RC:$RC),
    InOperandList = (ins F4RC:$RA, F8RC:$RB), hasSideEffects = 0 in {
def CPYSTs  : FPForm<0x17, 0x020, "cpys $RA,$RB,$RC",
                   [(set F8RC:$RC, (fcopysign F8RC:$RB, F4RC:$RA))], s_fcpys>;
def CPYSNTs : FPForm<0x17, 0x021, "cpysn $RA,$RB,$RC",
                   [(set F8RC:$RC, (fneg (fcopysign F8RC:$RB, F4RC:$RA)))], s_fcpys>;
}
let isCodeGenOnly = 1, OutOperandList = (outs F4RC:$RC),
    InOperandList = (ins F8RC:$RA, F4RC:$RB), hasSideEffects = 0 in {
def CPYSSt  : FPForm<0x17, 0x020, "cpys $RA,$RB,$RC",
                   [(set F4RC:$RC, (fcopysign F4RC:$RB, F8RC:$RA))], s_fcpys>;
def CPYSESt : FPForm<0x17, 0x022, "cpyse $RA,$RB,$RC", [], s_fcpys>;
def CPYSNSt : FPForm<0x17, 0x021, "cpysn $RA,$RB,$RC",
                   [(set F4RC:$RC, (fneg (fcopysign F4RC:$RB, F8RC:$RA)))], s_fcpys>;
}

//conditional moves, floats (CodeGen F4RC view)
let isCodeGenOnly = 1, OutOperandList = (outs F4RC:$RDEST),
    InOperandList = (ins F4RC:$RFALSE, F4RC:$RTRUE, F8RC:$RCOND),
    Constraints = "$RFALSE = $RDEST" in {
def FCMOVEQS : FPForm4<0x17, 0x02A, "fcmoveq $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
def FCMOVGES : FPForm4<0x17, 0x02D, "fcmovge $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
def FCMOVGTS : FPForm4<0x17, 0x02F, "fcmovgt $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
def FCMOVLES : FPForm4<0x17, 0x02E, "fcmovle $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
def FCMOVLTS : FPForm4<0x17, 0x02C, "fcmovlt $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
def FCMOVNES : FPForm4<0x17, 0x02B, "fcmovne $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
}
//conditional moves, doubles (canonical architectural encoding)
let OutOperandList = (outs F8RC:$RDEST),
    InOperandList = (ins F8RC:$RFALSE, F8RC:$RTRUE, F8RC:$RCOND),
    Constraints = "$RFALSE = $RDEST" in {
def FCMOVEQT : FPForm4<0x17, 0x02A, "fcmoveq $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
def FCMOVGET : FPForm4<0x17, 0x02D, "fcmovge $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
def FCMOVGTT : FPForm4<0x17, 0x02F, "fcmovgt $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
def FCMOVLET : FPForm4<0x17, 0x02E, "fcmovle $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
def FCMOVLTT : FPForm4<0x17, 0x02C, "fcmovlt $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
def FCMOVNET : FPForm4<0x17, 0x02B, "fcmovne $RCOND,$RTRUE,$RDEST", [], s_fcmov>;
}

//misc FP selects (IEEE-754 NaN-safe)
// Direct FCMOVEQ/FCMOVNE against +/-0.0 (NaN-safe: bits<62:0> == 0 is false for
// NaN, matching seteq/setoeq 0.0; bits<62:0> != 0 is true for NaN, matching
// setne/setune 0.0).
let AddedComplexity = 2 in {
def : Pat<(select (i64 (seteq F8RC:$RA, immFPZ)), F8RC:$st, F8RC:$sf),
      (FCMOVEQT F8RC:$sf, F8RC:$st, F8RC:$RA)>;
def : Pat<(select (i64 (setoeq F8RC:$RA, immFPZ)), F8RC:$st, F8RC:$sf),
      (FCMOVEQT F8RC:$sf, F8RC:$st, F8RC:$RA)>;
def : Pat<(select (i64 (setne F8RC:$RA, immFPZ)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, F8RC:$RA)>;
def : Pat<(select (i64 (setune F8RC:$RA, immFPZ)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, F8RC:$RA)>;
def : Pat<(select (i64 (seteq F8RC:$RA, immFPZ)), F4RC:$st, F4RC:$sf),
      (FCMOVEQS F4RC:$sf, F4RC:$st, F8RC:$RA)>;
def : Pat<(select (i64 (setoeq F8RC:$RA, immFPZ)), F4RC:$st, F4RC:$sf),
      (FCMOVEQS F4RC:$sf, F4RC:$st, F8RC:$RA)>;
def : Pat<(select (i64 (setne F8RC:$RA, immFPZ)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, F8RC:$RA)>;
def : Pat<(select (i64 (setune F8RC:$RA, immFPZ)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, F8RC:$RA)>;
}
//Select double

def : Pat<(select (i64 (seteq F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (CMPTEQ F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setoeq F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (CMPTEQ F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setueq F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (ADDT (CMPTEQ F8RC:$RA, F8RC:$RB),
                                          (CMPTUN F8RC:$RA, F8RC:$RB)))>;

def : Pat<(select (i64 (setne F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVEQT F8RC:$sf, F8RC:$st, (CMPTEQ F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setone F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (ADDT (CMPTLT F8RC:$RA, F8RC:$RB),
                                          (CMPTLT F8RC:$RB, F8RC:$RA)))>;
def : Pat<(select (i64 (setune F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVEQT F8RC:$sf, F8RC:$st, (CMPTEQ F8RC:$RA, F8RC:$RB))>;

def : Pat<(select (i64 (setgt F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (CMPTLT F8RC:$RB, F8RC:$RA))>;
def : Pat<(select (i64 (setogt F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (CMPTLT F8RC:$RB, F8RC:$RA))>;
def : Pat<(select (i64 (setugt F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVEQT F8RC:$sf, F8RC:$st, (CMPTLE F8RC:$RA, F8RC:$RB))>;

def : Pat<(select (i64 (setge F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (CMPTLE F8RC:$RB, F8RC:$RA))>;
def : Pat<(select (i64 (setoge F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (CMPTLE F8RC:$RB, F8RC:$RA))>;
def : Pat<(select (i64 (setuge F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVEQT F8RC:$sf, F8RC:$st, (CMPTLT F8RC:$RA, F8RC:$RB))>;

def : Pat<(select (i64 (setlt F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (CMPTLT F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setolt F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (CMPTLT F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setult F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVEQT F8RC:$sf, F8RC:$st, (CMPTLE F8RC:$RB, F8RC:$RA))>;

def : Pat<(select (i64 (setle F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (CMPTLE F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setole F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (CMPTLE F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setule F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVEQT F8RC:$sf, F8RC:$st, (CMPTLT F8RC:$RB, F8RC:$RA))>;

def : Pat<(select (i64 (seto F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVEQT F8RC:$sf, F8RC:$st, (CMPTUN F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setuo F8RC:$RA, F8RC:$RB)), F8RC:$st, F8RC:$sf),
      (FCMOVNET F8RC:$sf, F8RC:$st, (CMPTUN F8RC:$RA, F8RC:$RB))>;

//Select single
def : Pat<(select (i64 (seteq F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (CMPTEQ F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setoeq F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (CMPTEQ F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setueq F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (ADDT (CMPTEQ F8RC:$RA, F8RC:$RB),
                                          (CMPTUN F8RC:$RA, F8RC:$RB)))>;

def : Pat<(select (i64 (setne F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVEQS F4RC:$sf, F4RC:$st, (CMPTEQ F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setone F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (ADDT (CMPTLT F8RC:$RA, F8RC:$RB),
                                          (CMPTLT F8RC:$RB, F8RC:$RA)))>;
def : Pat<(select (i64 (setune F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVEQS F4RC:$sf, F4RC:$st, (CMPTEQ F8RC:$RA, F8RC:$RB))>;

def : Pat<(select (i64 (setgt F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (CMPTLT F8RC:$RB, F8RC:$RA))>;
def : Pat<(select (i64 (setogt F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (CMPTLT F8RC:$RB, F8RC:$RA))>;
def : Pat<(select (i64 (setugt F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVEQS F4RC:$sf, F4RC:$st, (CMPTLE F8RC:$RA, F8RC:$RB))>;

def : Pat<(select (i64 (setge F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (CMPTLE F8RC:$RB, F8RC:$RA))>;
def : Pat<(select (i64 (setoge F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (CMPTLE F8RC:$RB, F8RC:$RA))>;
def : Pat<(select (i64 (setuge F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVEQS F4RC:$sf, F4RC:$st, (CMPTLT F8RC:$RA, F8RC:$RB))>;

def : Pat<(select (i64 (setlt F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (CMPTLT F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setolt F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (CMPTLT F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setult F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVEQS F4RC:$sf, F4RC:$st, (CMPTLE F8RC:$RB, F8RC:$RA))>;

def : Pat<(select (i64 (setle F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (CMPTLE F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setole F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (CMPTLE F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setule F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVEQS F4RC:$sf, F4RC:$st, (CMPTLT F8RC:$RB, F8RC:$RA))>;

def : Pat<(select (i64 (seto F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVEQS F4RC:$sf, F4RC:$st, (CMPTUN F8RC:$RA, F8RC:$RB))>;
def : Pat<(select (i64 (setuo F8RC:$RA, F8RC:$RB)), F4RC:$st, F4RC:$sf),
      (FCMOVNES F4RC:$sf, F4RC:$st, (CMPTUN F8RC:$RA, F8RC:$RB))>;



// Direct f32-conditioned FP selects (no cvtst/s needed).
multiclass f32_select_pats<RegisterClass ValRC, Instruction FCMOVNE, Instruction FCMOVEQ> {
  def : Pat<(select (i64 (seteq F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (CMPTEQs F4RC:$RA, F4RC:$RB))>;
  def : Pat<(select (i64 (setoeq F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (CMPTEQs F4RC:$RA, F4RC:$RB))>;
  def : Pat<(select (i64 (setueq F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (ADDT (CMPTEQs F4RC:$RA, F4RC:$RB),
                                             (CMPTUNs F4RC:$RA, F4RC:$RB)))>;
  def : Pat<(select (i64 (setne F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVEQ ValRC:$sf, ValRC:$st, (CMPTEQs F4RC:$RA, F4RC:$RB))>;
  def : Pat<(select (i64 (setone F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (ADDT (CMPTLTs F4RC:$RA, F4RC:$RB),
                                             (CMPTLTs F4RC:$RB, F4RC:$RA)))>;
  def : Pat<(select (i64 (setune F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVEQ ValRC:$sf, ValRC:$st, (CMPTEQs F4RC:$RA, F4RC:$RB))>;
  def : Pat<(select (i64 (setgt F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (CMPTLTs F4RC:$RB, F4RC:$RA))>;
  def : Pat<(select (i64 (setogt F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (CMPTLTs F4RC:$RB, F4RC:$RA))>;
  def : Pat<(select (i64 (setugt F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVEQ ValRC:$sf, ValRC:$st, (CMPTLEs F4RC:$RA, F4RC:$RB))>;
  def : Pat<(select (i64 (setge F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (CMPTLEs F4RC:$RB, F4RC:$RA))>;
  def : Pat<(select (i64 (setoge F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (CMPTLEs F4RC:$RB, F4RC:$RA))>;
  def : Pat<(select (i64 (setuge F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVEQ ValRC:$sf, ValRC:$st, (CMPTLTs F4RC:$RA, F4RC:$RB))>;
  def : Pat<(select (i64 (setlt F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (CMPTLTs F4RC:$RA, F4RC:$RB))>;
  def : Pat<(select (i64 (setolt F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (CMPTLTs F4RC:$RA, F4RC:$RB))>;
  def : Pat<(select (i64 (setult F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVEQ ValRC:$sf, ValRC:$st, (CMPTLEs F4RC:$RB, F4RC:$RA))>;
  def : Pat<(select (i64 (setle F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (CMPTLEs F4RC:$RA, F4RC:$RB))>;
  def : Pat<(select (i64 (setole F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (CMPTLEs F4RC:$RA, F4RC:$RB))>;
  def : Pat<(select (i64 (setule F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVEQ ValRC:$sf, ValRC:$st, (CMPTLTs F4RC:$RB, F4RC:$RA))>;
  def : Pat<(select (i64 (seto F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVEQ ValRC:$sf, ValRC:$st, (CMPTUNs F4RC:$RA, F4RC:$RB))>;
  def : Pat<(select (i64 (setuo F4RC:$RA, F4RC:$RB)), ValRC:$st, ValRC:$sf),
        (FCMOVNE ValRC:$sf, ValRC:$st, (CMPTUNs F4RC:$RA, F4RC:$RB))>;
}
defm : f32_select_pats<F4RC, FCMOVNES, FCMOVEQS>;
defm : f32_select_pats<F8RC, FCMOVNET, FCMOVEQT>;


let OutOperandList = (outs GPRC:$RC), InOperandList = (ins F4RC:$RA), RB = 31,
    SchedRW = [s_ftoi, AlphaReadFStoreData] in
def FTOIS : FPForm<0x1C, 0x078, "ftois $RA,$RC",
        [(set GPRC:$RC, (Alpha_ftois F4RC:$RA))], s_ftoi>,
            Requires<[HasFIX]>; //Floating to integer move, S_floating
let OutOperandList = (outs GPRC:$RC), InOperandList = (ins F8RC:$RA), RB = 31,
    SchedRW = [s_ftoi, AlphaReadFStoreData] in
def FTOIT : FPForm<0x1C, 0x070, "ftoit $RA,$RC",
        [(set GPRC:$RC, (bitconvert F8RC:$RA))], s_ftoi>,
            Requires<[HasFIX]>; //Floating to integer move
let OutOperandList = (outs F4RC:$RC), InOperandList = (ins GPRC:$RA), RB = 31 in
def ITOFS : FPForm<0x14, 0x004, "itofs $RA,$RC",
        [(set F4RC:$RC, (Alpha_itofs GPRC:$RA))], s_itof>,
            Requires<[HasFIX]>; //Integer to floating move, S_floating
let OutOperandList = (outs F8RC:$RC), InOperandList = (ins GPRC:$RA), RB = 31 in
def ITOFT : FPForm<0x14, 0x024, "itoft $RA,$RC",
        [(set F8RC:$RC, (bitconvert GPRC:$RA))], s_itof>,
            Requires<[HasFIX]>; //Integer to floating move


// Default IEEE conversions omit /i (inexact trap enable): cvtqs/cvtqt cannot
// underflow or overflow (Alpha ARM 4.10.4), and cvtts uses /su.
defm CVTQS : IEEEFP2OpBase<0x3C, "cvtqs", F4RC, F8RC,
                           [(set F4RC:$RC, (Alpha_cvtqs F8RC:$RB))], s_fadd>;
defm CVTQT : IEEEFP2OpBase<0x3E, "cvtqt", F8RC, F8RC,
                           [(set F8RC:$RC, (Alpha_cvtqt F8RC:$RB))], s_fadd>;
defm CVTTQ : IEEEFP2OpV<0x2F, "cvttq", F8RC, F8RC,
                        [(set F8RC:$RC, (Alpha_cvttq F8RC:$RB))], s_fadd>;
defm CVTTS : IEEEFP2OpSU<0x16, 0x2C, "cvtts", F4RC, F8RC,
                         [(set F4RC:$RC, (any_fpround F8RC:$RB))], s_fadd>;

let OutOperandList = (outs F8RC:$RC), InOperandList = (ins F4RC:$RB), RA = 31,
    mayRaiseFPException = 1 in {
def CVTST      : FPForm<0x16, 0x6AC, "cvtst/s $RB,$RC",
                        [(set F8RC:$RC, (any_fpextend F4RC:$RB))], s_fadd>;
def CVTST_NONE : FPForm<0x16, 0x2AC, "cvtst $RB,$RC", [], s_fadd>;
}
let OutOperandList = (outs F8RC:$RC), InOperandList = (ins F8RC:$RB), RA = 31 in {
let hasSideEffects = 0 in {
def CVTLQ    : FPForm<0x17, 0x010, "cvtlq $RB,$RC",    [], s_fadd>;
def CVTQL    : FPForm<0x17, 0x030, "cvtql $RB,$RC",    [], s_fadd>;
}
let mayRaiseFPException = 1 in {
def CVTQL_V  : FPForm<0x17, 0x130, "cvtql/v $RB,$RC",  [], s_fadd>;
def CVTQL_SV : FPForm<0x17, 0x530, "cvtql/sv $RB,$RC", [], s_fadd>;
}
}

// Integer-conditioned FP selects with FIX (+fix): normalize via cmpeq $RC, 0
// so bit 63 (0x8000000000000000 -> -0.0) can never be mistaken for zero by
// fcmoveq/fcmovne.
def : Pat<(select (i64 (seteq GPRC:$RA, 0)), F8RC:$st, F8RC:$sf),
      (f64 (FCMOVNET F8RC:$sf, F8RC:$st, (ITOFT (CMPEQi GPRC:$RA, 0))))>,
      Requires<[HasFIX]>;
def : Pat<(select (i64 (setne GPRC:$RA, 0)), F8RC:$st, F8RC:$sf),
      (f64 (FCMOVNET F8RC:$st, F8RC:$sf, (ITOFT (CMPEQi GPRC:$RA, 0))))>,
      Requires<[HasFIX]>;
def : Pat<(select (i64 (seteq GPRC:$RA, 0)), F4RC:$st, F4RC:$sf),
      (f32 (FCMOVNES F4RC:$sf, F4RC:$st, (ITOFT (CMPEQi GPRC:$RA, 0))))>,
      Requires<[HasFIX]>;
def : Pat<(select (i64 (setne GPRC:$RA, 0)), F4RC:$st, F4RC:$sf),
      (f32 (FCMOVNES F4RC:$st, F4RC:$sf, (ITOFT (CMPEQi GPRC:$RA, 0))))>,
      Requires<[HasFIX]>;
def : Pat<(select GPRC:$RC, F8RC:$st, F8RC:$sf),
      (f64 (FCMOVNET F8RC:$st, F8RC:$sf, (ITOFT (CMPEQi GPRC:$RC, 0))))>,
      Requires<[HasFIX]>;
def : Pat<(select GPRC:$RC, F4RC:$st, F4RC:$sf),
      (f32 (FCMOVNES F4RC:$st, F4RC:$sf, (ITOFT (CMPEQi GPRC:$RC, 0))))>,
      Requires<[HasFIX]>;

/////////////////////////////////////////////////////////
//Branching
/////////////////////////////////////////////////////////
// AlphaBranchSelector turns COND_BRANCH_* into these by dropping the
// pseudo's opcode operand, so they take only the register and the target.
class br_icc<bits<6> opc, string asmstr>
  : BFormN<opc, (ins GPRC:$RA, target:$DISP),
    !strconcat(asmstr, " $RA,$DISP"),  s_icbr> {
  let SchedRW = [s_icbr, AlphaReadIBrCond];
  let hasSideEffects = 0;
}
class br_fcc<bits<6> opc, string asmstr>
  : BFormN<opc, (ins F8RC:$RA, target:$DISP),
    !strconcat(asmstr, " $RA,$DISP"),  s_fbr> {
  let hasSideEffects = 0;
}

let isBranch = 1, isTerminator = 1, hasCtrlDep = 1 in {
let isCodeGenOnly = 1, RA = 31, isBarrier = 1, hasSideEffects = 0 in
def BR : BFormD<0x30, "br $$31,$DISP", [(br bb:$DISP)], s_ubr>;

let isBarrier = 1, hasSideEffects = 0 in
def BR_R : BFormN<0x30, (ins GPRC:$RA, target:$DISP), "br $RA,$DISP", s_ubr>;

let isCall = 1, isBranch = 0, isTerminator = 0 in
def BSR_R : BFormN<0x34, (ins GPRC:$RA, target:$DISP), "bsr $RA,$DISP", s_jsr>;

let isCodeGenOnly = 1, hasSideEffects = 0 in {
let SchedRW = [s_icbr, AlphaReadIBrCond] in
def COND_BRANCH_I : BFormN<0, (ins u64imm:$opc, GPRC:$RA, target:$DISP),
                    "{:comment} COND_BRANCH imm:$opc, GPRC:$RA, bb:$DISP",
                    s_icbr>;
def COND_BRANCH_F : BFormN<0, (ins u64imm:$opc, F8RC:$RA, target:$DISP),
                    "{:comment} COND_BRANCH imm:$opc, F8RC:$RA, bb:$DISP",
                    s_fbr>;
}
//Branches, int
def BEQ  : br_icc<0x39, "beq">;
def BGE  : br_icc<0x3E, "bge">;
def BGT  : br_icc<0x3F, "bgt">;
def BLBC : br_icc<0x38, "blbc">;
def BLBS : br_icc<0x3C, "blbs">;
def BLE  : br_icc<0x3B, "ble">;
def BLT  : br_icc<0x3A, "blt">;
def BNE  : br_icc<0x3D, "bne">;

//Branches, float
def FBEQ : br_fcc<0x31, "fbeq">;
def FBGE : br_fcc<0x36, "fbge">;
def FBGT : br_fcc<0x37, "fbgt">;
def FBLE : br_fcc<0x33, "fble">;
def FBLT : br_fcc<0x32, "fblt">;
def FBNE : br_fcc<0x35, "fbne">;
}

//An ugly trick to get the opcode as an imm I can use
def immBRCond : SDNodeXForm<imm, [{
  switch((uint64_t)N->getZExtValue()) {
    default: llvm_unreachable("Unknown branch type");
    case 0:  return getI64Imm(Alpha::BEQ);
    case 1:  return getI64Imm(Alpha::BNE);
    case 2:  return getI64Imm(Alpha::BGE);
    case 3:  return getI64Imm(Alpha::BGT);
    case 4:  return getI64Imm(Alpha::BLE);
    case 5:  return getI64Imm(Alpha::BLT);
    case 6:  return getI64Imm(Alpha::BLBS);
    case 7:  return getI64Imm(Alpha::BLBC);
    case 20: return getI64Imm(Alpha::FBEQ);
    case 21: return getI64Imm(Alpha::FBNE);
    case 22: return getI64Imm(Alpha::FBGE);
    case 23: return getI64Imm(Alpha::FBGT);
    case 24: return getI64Imm(Alpha::FBLE);
    case 25: return getI64Imm(Alpha::FBLT);
  }
}]>;

//Int cond patterns
def : Pat<(brcond (i64 (seteq GPRC:$RA, 0)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 0)),  GPRC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (setge GPRC:$RA, 0)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 2)),  GPRC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (setgt GPRC:$RA, 0)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 3)),  GPRC:$RA, bb:$DISP)>;
def : Pat<(brcond (and GPRC:$RA, 1), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 6)),  GPRC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (setne (and GPRC:$RA, 1), 0)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 6)),  GPRC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (seteq (and GPRC:$RA, 1), 0)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 7)),  GPRC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (xor (and GPRC:$RA, 1), 1)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 7)),  GPRC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (setle GPRC:$RA, 0)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 4)),  GPRC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (setlt GPRC:$RA, 0)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 5)),  GPRC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (setne GPRC:$RA, 0)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 1)),  GPRC:$RA, bb:$DISP)>;

def : Pat<(brcond GPRC:$RA, bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 1)), GPRC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (setne GPRC:$RA, GPRC:$RB)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 0)), (CMPEQ GPRC:$RA, GPRC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setne GPRC:$RA, immUExt8:$L)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 0)), (CMPEQi GPRC:$RA, immUExt8:$L), bb:$DISP)>;
def : Pat<(brcond (i64 (setune GPRC:$RA, GPRC:$RB)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 0)), (CMPEQ GPRC:$RA, GPRC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setune GPRC:$RA, immUExt8:$L)), bb:$DISP),
      (COND_BRANCH_I (immBRCond (i64 0)), (CMPEQi GPRC:$RA, immUExt8:$L), bb:$DISP)>;

//FP cond patterns (IEEE-754 NaN-safe)
// Direct FBcc against 0.0 is NaN-safe ONLY for FBEQ (seteq/setoeq: bits<62:0> == 0
// is false for NaN) and FBNE (setne/setune: bits<62:0> != 0 is true for NaN).
def : Pat<(brcond (i64 (seteq F8RC:$RA, immFPZ)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), F8RC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (setoeq F8RC:$RA, immFPZ)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), F8RC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (setne F8RC:$RA, immFPZ)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), F8RC:$RA, bb:$DISP)>;
def : Pat<(brcond (i64 (setune F8RC:$RA, immFPZ)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), F8RC:$RA, bb:$DISP)>;

def : Pat<(brcond (i64 (seteq F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTEQ F8RC:$RA, F8RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setoeq F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTEQ F8RC:$RA, F8RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setueq F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)),
                     (ADDT (CMPTEQ F8RC:$RA, F8RC:$RB),
                           (CMPTUN F8RC:$RA, F8RC:$RB)), bb:$DISP)>;

def : Pat<(brcond (i64 (setlt F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLT F8RC:$RA, F8RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setolt F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLT F8RC:$RA, F8RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setult F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTLE F8RC:$RB, F8RC:$RA), bb:$DISP)>;

def : Pat<(brcond (i64 (setle F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLE F8RC:$RA, F8RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setole F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLE F8RC:$RA, F8RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setule F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTLT F8RC:$RB, F8RC:$RA), bb:$DISP)>;

def : Pat<(brcond (i64 (setgt F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLT F8RC:$RB, F8RC:$RA), bb:$DISP)>;
def : Pat<(brcond (i64 (setogt F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLT F8RC:$RB, F8RC:$RA), bb:$DISP)>;
def : Pat<(brcond (i64 (setugt F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTLE F8RC:$RA, F8RC:$RB), bb:$DISP)>;

def : Pat<(brcond (i64 (setge F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLE F8RC:$RB, F8RC:$RA), bb:$DISP)>;
def : Pat<(brcond (i64 (setoge F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLE F8RC:$RB, F8RC:$RA), bb:$DISP)>;
def : Pat<(brcond (i64 (setuge F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTLT F8RC:$RA, F8RC:$RB), bb:$DISP)>;

def : Pat<(brcond (i64 (setne F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTEQ F8RC:$RA, F8RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setone F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)),
                     (ADDT (CMPTLT F8RC:$RA, F8RC:$RB),
                           (CMPTLT F8RC:$RB, F8RC:$RA)), bb:$DISP)>;
def : Pat<(brcond (i64 (setune F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTEQ F8RC:$RA, F8RC:$RB), bb:$DISP)>;

def : Pat<(brcond (i64 (seto F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTUN F8RC:$RA, F8RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setuo F8RC:$RA, F8RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTUN F8RC:$RA, F8RC:$RB), bb:$DISP)>;

// Direct f32 FP branch patterns (no cvtst/s needed).
def : Pat<(brcond (i64 (seteq F4RC:$RA, immFPZ)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (COPY_TO_REGCLASS F4RC:$RA, F8RC), bb:$DISP)>;
def : Pat<(brcond (i64 (setoeq F4RC:$RA, immFPZ)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (COPY_TO_REGCLASS F4RC:$RA, F8RC), bb:$DISP)>;
def : Pat<(brcond (i64 (setne F4RC:$RA, immFPZ)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (COPY_TO_REGCLASS F4RC:$RA, F8RC), bb:$DISP)>;
def : Pat<(brcond (i64 (setune F4RC:$RA, immFPZ)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (COPY_TO_REGCLASS F4RC:$RA, F8RC), bb:$DISP)>;
def : Pat<(brcond (i64 (seteq F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTEQs F4RC:$RA, F4RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setoeq F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTEQs F4RC:$RA, F4RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setueq F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)),
                     (ADDT (CMPTEQs F4RC:$RA, F4RC:$RB),
                           (CMPTUNs F4RC:$RA, F4RC:$RB)), bb:$DISP)>;
def : Pat<(brcond (i64 (setlt F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLTs F4RC:$RA, F4RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setolt F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLTs F4RC:$RA, F4RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setult F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTLEs F4RC:$RB, F4RC:$RA), bb:$DISP)>;
def : Pat<(brcond (i64 (setle F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLEs F4RC:$RA, F4RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setole F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLEs F4RC:$RA, F4RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setule F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTLTs F4RC:$RB, F4RC:$RA), bb:$DISP)>;
def : Pat<(brcond (i64 (setgt F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLTs F4RC:$RB, F4RC:$RA), bb:$DISP)>;
def : Pat<(brcond (i64 (setogt F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLTs F4RC:$RB, F4RC:$RA), bb:$DISP)>;
def : Pat<(brcond (i64 (setugt F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTLEs F4RC:$RA, F4RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setge F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLEs F4RC:$RB, F4RC:$RA), bb:$DISP)>;
def : Pat<(brcond (i64 (setoge F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTLEs F4RC:$RB, F4RC:$RA), bb:$DISP)>;
def : Pat<(brcond (i64 (setuge F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTLTs F4RC:$RA, F4RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setne F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTEQs F4RC:$RA, F4RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setone F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)),
                     (ADDT (CMPTLTs F4RC:$RA, F4RC:$RB),
                           (CMPTLTs F4RC:$RB, F4RC:$RA)), bb:$DISP)>;
def : Pat<(brcond (i64 (setune F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTEQs F4RC:$RA, F4RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (seto F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 20)), (CMPTUNs F4RC:$RA, F4RC:$RB), bb:$DISP)>;
def : Pat<(brcond (i64 (setuo F4RC:$RA, F4RC:$RB)), bb:$DISP),
      (COND_BRANCH_F (immBRCond (i64 21)), (CMPTUNs F4RC:$RA, F4RC:$RB), bb:$DISP)>;

//End Branches

// Motion Video Instructions (MVI / MAX extension, Alpha ARM 4.13, opcode 0x1C).
let Predicates = [HasMAX] in {
  let hasSideEffects = 0 in {
  let isCommutable = 1 in
  def PERR    : OForm< 0x1C, 0x31, "perr $RA,$RB,$RC",    [], s_imisc>;
  def UNPKBW  : OForm2<0x1C, 0x34, "unpkbw $RB,$RC",      [], s_imisc>;
  def UNPKBL  : OForm2<0x1C, 0x35, "unpkbl $RB,$RC",      [], s_imisc>;
  def PKWB    : OForm2<0x1C, 0x36, "pkwb $RB,$RC",        [], s_imisc>;
  def PKLB    : OForm2<0x1C, 0x37, "pklb $RB,$RC",        [], s_imisc>;
  let isCommutable = 1 in
  def MINSB8  : OForm< 0x1C, 0x38, "minsb8 $RA,$RB,$RC",  [], s_imisc>;
  def MINSB8i : OFormL<0x1C, 0x38, "minsb8 $RA,$L,$RC",   [], s_imisc>;
  let isCommutable = 1 in
  def MINSW4  : OForm< 0x1C, 0x39, "minsw4 $RA,$RB,$RC",  [], s_imisc>;
  def MINSW4i : OFormL<0x1C, 0x39, "minsw4 $RA,$L,$RC",   [], s_imisc>;
  let isCommutable = 1 in
  def MINUB8  : OForm< 0x1C, 0x3A, "minub8 $RA,$RB,$RC",  [], s_imisc>;
  def MINUB8i : OFormL<0x1C, 0x3A, "minub8 $RA,$L,$RC",   [], s_imisc>;
  let isCommutable = 1 in
  def MINUW4  : OForm< 0x1C, 0x3B, "minuw4 $RA,$RB,$RC",  [], s_imisc>;
  def MINUW4i : OFormL<0x1C, 0x3B, "minuw4 $RA,$L,$RC",   [], s_imisc>;
  let isCommutable = 1 in
  def MAXUB8  : OForm< 0x1C, 0x3C, "maxub8 $RA,$RB,$RC",  [], s_imisc>;
  def MAXUB8i : OFormL<0x1C, 0x3C, "maxub8 $RA,$L,$RC",   [], s_imisc>;
  let isCommutable = 1 in
  def MAXUW4  : OForm< 0x1C, 0x3D, "maxuw4 $RA,$RB,$RC",  [], s_imisc>;
  def MAXUW4i : OFormL<0x1C, 0x3D, "maxuw4 $RA,$L,$RC",   [], s_imisc>;
  let isCommutable = 1 in
  def MAXSB8  : OForm< 0x1C, 0x3E, "maxsb8 $RA,$RB,$RC",  [], s_imisc>;
  def MAXSB8i : OFormL<0x1C, 0x3E, "maxsb8 $RA,$L,$RC",   [], s_imisc>;
  let isCommutable = 1 in
  def MAXSW4  : OForm< 0x1C, 0x3F, "maxsw4 $RA,$RB,$RC",  [], s_imisc>;
  def MAXSW4i : OFormL<0x1C, 0x3F, "maxsw4 $RA,$L,$RC",   [], s_imisc>;
  }

  def : Pat<(v8i8  (smin V64RC:$RA, V64RC:$RB)),
            (COPY_TO_REGCLASS (MINSB8 (COPY_TO_REGCLASS V64RC:$RA, GPRC),
                                      (COPY_TO_REGCLASS V64RC:$RB, GPRC)), V64RC)>;
  def : Pat<(v8i8  (smax V64RC:$RA, V64RC:$RB)),
            (COPY_TO_REGCLASS (MAXSB8 (COPY_TO_REGCLASS V64RC:$RA, GPRC),
                                      (COPY_TO_REGCLASS V64RC:$RB, GPRC)), V64RC)>;
  def : Pat<(v8i8  (umin V64RC:$RA, V64RC:$RB)),
            (COPY_TO_REGCLASS (MINUB8 (COPY_TO_REGCLASS V64RC:$RA, GPRC),
                                      (COPY_TO_REGCLASS V64RC:$RB, GPRC)), V64RC)>;
  def : Pat<(v8i8  (umax V64RC:$RA, V64RC:$RB)),
            (COPY_TO_REGCLASS (MAXUB8 (COPY_TO_REGCLASS V64RC:$RA, GPRC),
                                      (COPY_TO_REGCLASS V64RC:$RB, GPRC)), V64RC)>;
  def : Pat<(v4i16 (smin V64RC:$RA, V64RC:$RB)),
            (COPY_TO_REGCLASS (MINSW4 (COPY_TO_REGCLASS V64RC:$RA, GPRC),
                                      (COPY_TO_REGCLASS V64RC:$RB, GPRC)), V64RC)>;
  def : Pat<(v4i16 (smax V64RC:$RA, V64RC:$RB)),
            (COPY_TO_REGCLASS (MAXSW4 (COPY_TO_REGCLASS V64RC:$RA, GPRC),
                                      (COPY_TO_REGCLASS V64RC:$RB, GPRC)), V64RC)>;
  def : Pat<(v4i16 (umin V64RC:$RA, V64RC:$RB)),
            (COPY_TO_REGCLASS (MINUW4 (COPY_TO_REGCLASS V64RC:$RA, GPRC),
                                      (COPY_TO_REGCLASS V64RC:$RB, GPRC)), V64RC)>;
  def : Pat<(v4i16 (umax V64RC:$RA, V64RC:$RB)),
            (COPY_TO_REGCLASS (MAXUW4 (COPY_TO_REGCLASS V64RC:$RA, GPRC),
                                      (COPY_TO_REGCLASS V64RC:$RB, GPRC)), V64RC)>;

  // First-class MVI intrinsic selection patterns (reg-reg and reg-imm8).
  def : Pat<(int_alpha_perr   GPRC:$RA, GPRC:$RB), (PERR   GPRC:$RA, GPRC:$RB)>;
  def : Pat<(int_alpha_unpkbw GPRC:$RB),           (UNPKBW GPRC:$RB)>;
  def : Pat<(int_alpha_unpkbl GPRC:$RB),           (UNPKBL GPRC:$RB)>;
  def : Pat<(int_alpha_pkwb   GPRC:$RB),           (PKWB   GPRC:$RB)>;
  def : Pat<(int_alpha_pklb   GPRC:$RB),           (PKLB   GPRC:$RB)>;
  def : Pat<(int_alpha_minsb8 GPRC:$RA, GPRC:$RB), (MINSB8 GPRC:$RA, GPRC:$RB)>;
  def : Pat<(int_alpha_minsb8 GPRC:$RA, immUExt8:$L), (MINSB8i GPRC:$RA, immUExt8:$L)>;
  def : Pat<(int_alpha_minsw4 GPRC:$RA, GPRC:$RB), (MINSW4 GPRC:$RA, GPRC:$RB)>;
  def : Pat<(int_alpha_minsw4 GPRC:$RA, immUExt8:$L), (MINSW4i GPRC:$RA, immUExt8:$L)>;
  def : Pat<(int_alpha_minub8 GPRC:$RA, GPRC:$RB), (MINUB8 GPRC:$RA, GPRC:$RB)>;
  def : Pat<(int_alpha_minub8 GPRC:$RA, immUExt8:$L), (MINUB8i GPRC:$RA, immUExt8:$L)>;
  def : Pat<(int_alpha_minuw4 GPRC:$RA, GPRC:$RB), (MINUW4 GPRC:$RA, GPRC:$RB)>;
  def : Pat<(int_alpha_minuw4 GPRC:$RA, immUExt8:$L), (MINUW4i GPRC:$RA, immUExt8:$L)>;
  def : Pat<(int_alpha_maxub8 GPRC:$RA, GPRC:$RB), (MAXUB8 GPRC:$RA, GPRC:$RB)>;
  def : Pat<(int_alpha_maxub8 GPRC:$RA, immUExt8:$L), (MAXUB8i GPRC:$RA, immUExt8:$L)>;
  def : Pat<(int_alpha_maxuw4 GPRC:$RA, GPRC:$RB), (MAXUW4 GPRC:$RA, GPRC:$RB)>;
  def : Pat<(int_alpha_maxuw4 GPRC:$RA, immUExt8:$L), (MAXUW4i GPRC:$RA, immUExt8:$L)>;
  def : Pat<(int_alpha_maxsb8 GPRC:$RA, GPRC:$RB), (MAXSB8 GPRC:$RA, GPRC:$RB)>;
  def : Pat<(int_alpha_maxsb8 GPRC:$RA, immUExt8:$L), (MAXSB8i GPRC:$RA, immUExt8:$L)>;
  def : Pat<(int_alpha_maxsw4 GPRC:$RA, GPRC:$RB), (MAXSW4 GPRC:$RA, GPRC:$RB)>;
  def : Pat<(int_alpha_maxsw4 GPRC:$RA, immUExt8:$L), (MAXSW4i GPRC:$RA, immUExt8:$L)>;
}

// 64-bit packed integer vector bitcasts & memory access via V64RC <-> GPRC.
def : Pat<(v8i8  (bitconvert GPRC:$RA)),  (COPY_TO_REGCLASS GPRC:$RA, V64RC)>;
def : Pat<(v4i16 (bitconvert GPRC:$RA)),  (COPY_TO_REGCLASS GPRC:$RA, V64RC)>;
def : Pat<(i64   (bitconvert (v8i8 V64RC:$RA))),  (COPY_TO_REGCLASS V64RC:$RA, GPRC)>;
def : Pat<(i64   (bitconvert (v4i16 V64RC:$RA))), (COPY_TO_REGCLASS V64RC:$RA, GPRC)>;
def : Pat<(v8i8  (bitconvert (v4i16 V64RC:$RA))), (COPY_TO_REGCLASS V64RC:$RA, V64RC)>;
def : Pat<(v4i16 (bitconvert (v8i8 V64RC:$RA))),  (COPY_TO_REGCLASS V64RC:$RA, V64RC)>;
let Predicates = [HasFIX] in {
  def : Pat<(v8i8  (bitconvert F8RC:$RA)),
            (COPY_TO_REGCLASS (FTOIT F8RC:$RA), V64RC)>;
  def : Pat<(v4i16 (bitconvert F8RC:$RA)),
            (COPY_TO_REGCLASS (FTOIT F8RC:$RA), V64RC)>;
  def : Pat<(f64   (bitconvert (v8i8 V64RC:$RA))),
            (ITOFT (COPY_TO_REGCLASS V64RC:$RA, GPRC))>;
  def : Pat<(f64   (bitconvert (v4i16 V64RC:$RA))),
            (ITOFT (COPY_TO_REGCLASS V64RC:$RA, GPRC))>;
}

foreach VecVT = [v8i8, v4i16] in {
  def : Pat<(VecVT (load (add GPRC:$RB, immSExt16:$DISP))),
            (COPY_TO_REGCLASS (LDQ immSExt16:$DISP, GPRC:$RB), V64RC)>;
  def : Pat<(VecVT (load GPRC:$addr)),
            (COPY_TO_REGCLASS (LDQ 0, GPRC:$addr), V64RC)>;
  def : Pat<(store (VecVT V64RC:$DATA), (add GPRC:$RB, immSExt16:$DISP)),
            (STQ (COPY_TO_REGCLASS V64RC:$DATA, GPRC), immSExt16:$DISP, GPRC:$RB)>;
  def : Pat<(store (VecVT V64RC:$DATA), GPRC:$addr),
            (STQ (COPY_TO_REGCLASS V64RC:$DATA, GPRC), 0, GPRC:$addr)>;
}

//===----------------------------------------------------------------------===//
// Constant Materialization & Miscellaneous Selection Patterns
//===----------------------------------------------------------------------===//

def immConst2Part  : PatLeaf<(imm), [{
  //true if imm fits in a LDAH LDA pair
  int64_t val = (int64_t)N->getZExtValue();
  return (val <= IMM_FULLHIGH  && val >= IMM_FULLLOW);
}]>;
def immConst2PartInt  : PatLeaf<(imm), [{
  //true if imm fits in a LDAH LDA pair with zeroext
  uint64_t uval = N->getZExtValue();
  int32_t val32 = (int32_t)uval;
  return ((uval >> 32) == 0 && //empty upper bits
          val32 <= IMM_FULLHIGH);
//          val32 >= IMM_FULLLOW  + IMM_LOW  * IMM_MULT); //Always True
}], SExt32>;

def : Pat<(i64 immConst2Part:$imm),
          (LDA (LL16 immConst2Part:$imm), (LDAH (LH16 immConst2Part:$imm), R31))>;

def : Pat<(i64 immSExt16:$imm),
          (LDA immSExt16:$imm, R31)>;

def : Pat<(i64 immSExt16int:$imm),
          (ZAPNOTi (LDA (SExt16 immSExt16int:$imm), R31), 15)>;
def : Pat<(i64 immConst2PartInt:$imm),
          (ZAPNOTi (LDA (LL16 (i64 (SExt32 immConst2PartInt:$imm))),
                        (LDAH (LH16 (i64 (SExt32 immConst2PartInt:$imm))), R31)), 15)>;


// Misc Patterns:

def : Pat<(sext_inreg GPRC:$RB, i32),
          (ADDLi GPRC:$RB, 0)>;

// 32-bit scaled shifts execute in 1 instruction on all integer pipes (instead
// of upper-only sll + addl 0).
let AddedComplexity = 2 in {
def : Pat<(intop (shl GPRC:$RA, 1)), (ADDLr GPRC:$RA, GPRC:$RA)>;
def : Pat<(intop (shl GPRC:$RA, 2)), (S4ADDLr GPRC:$RA, R31)>;
def : Pat<(intop (shl GPRC:$RA, 3)), (S8ADDLr GPRC:$RA, R31)>;
}

def : Pat<(fabs F8RC:$RB),
          (CPYST F31, F8RC:$RB)>;
def : Pat<(fabs F4RC:$RB),
          (CPYSS F31, F4RC:$RB)>;
def : Pat<(fneg F8RC:$RB),
          (CPYSNT F8RC:$RB, F8RC:$RB)>;
def : Pat<(fneg F4RC:$RB),
          (CPYSNS F4RC:$RB, F4RC:$RB)>;

def : Pat<(fcopysign F4RC:$A, (fneg F4RC:$B)),
          (CPYSNS F4RC:$B, F4RC:$A)>;
def : Pat<(fcopysign F8RC:$A, (fneg F8RC:$B)),
          (CPYSNT F8RC:$B, F8RC:$A)>;
def : Pat<(fcopysign F4RC:$A, (fneg F8RC:$B)),
          (CPYSNSt F8RC:$B, F4RC:$A)>;
def : Pat<(fcopysign F8RC:$A, (fneg F4RC:$B)),
          (CPYSNTs F4RC:$B, F8RC:$A)>;

// Branchless integer abs via cmov (2 instructions: subq + cmovge).
// Sign-extend expected value for 32-bit CAS before entering LL/SC since ldl_l
// sign-extends its 32-bit result to 64 bits.
def : Pat<(atomic_cmp_swap_i32 GPRC:$ptr, GPRC:$cmp, GPRC:$swp),
          (CAS32 GPRC:$ptr, (ADDLi GPRC:$cmp, 0), GPRC:$swp)>;

def : Pat<(abs GPRC:$RA),
          (CMOVGEr GPRC:$RA, GPRC:$RA, (SUBQr R31, GPRC:$RA))>;

// Scaled add/sub & multiply-by-constant strength reduction.
let AddedComplexity = 2 in {
def : Pat<(mul GPRC:$RA, 5), (S4ADDQr GPRC:$RA, GPRC:$RA)>;
def : Pat<(mul GPRC:$RA, 9), (S8ADDQr GPRC:$RA, GPRC:$RA)>;
def : Pat<(mul GPRC:$RA, 3), (S4SUBQr GPRC:$RA, GPRC:$RA)>;
def : Pat<(mul GPRC:$RA, 7), (S8SUBQr GPRC:$RA, GPRC:$RA)>;
def : Pat<(intop (mul GPRC:$RA, 5)), (S4ADDLr GPRC:$RA, GPRC:$RA)>;
def : Pat<(intop (mul GPRC:$RA, 9)), (S8ADDLr GPRC:$RA, GPRC:$RA)>;
def : Pat<(intop (mul GPRC:$RA, 3)), (S4SUBLr GPRC:$RA, GPRC:$RA)>;
def : Pat<(intop (mul GPRC:$RA, 7)), (S8SUBLr GPRC:$RA, GPRC:$RA)>;
}

let AddedComplexity = 1 in {
// Near-power-of-2 multiply: n above a power of 2.
def : Pat<(mul GPRC:$RA, immRem1:$imm),
          (ADDQr (SLi GPRC:$RA, (nearP2X immRem1:$imm)), GPRC:$RA)>;
def : Pat<(mul GPRC:$RA, immRem2:$imm),
          (ADDQr (SLi GPRC:$RA, (nearP2X immRem2:$imm)), (ADDQr GPRC:$RA, GPRC:$RA))>;
def : Pat<(mul GPRC:$RA, immRem3:$imm),
          (ADDQr (SLi GPRC:$RA, (nearP2X immRem3:$imm)), (S4SUBQr GPRC:$RA, GPRC:$RA))>;
def : Pat<(mul GPRC:$RA, immRem4:$imm),
          (S4ADDQr GPRC:$RA, (SLi GPRC:$RA, (nearP2X immRem4:$imm)))>;
def : Pat<(mul GPRC:$RA, immRem5:$imm),
          (ADDQr (SLi GPRC:$RA, (nearP2X immRem5:$imm)), (S4ADDQr GPRC:$RA, GPRC:$RA))>;
def : Pat<(mul GPRC:$RA, immRemP2:$imm),
          (ADDQr (SLi GPRC:$RA, (nearP2X immRemP2:$imm)), (SLi GPRC:$RA, (nearP2RemX immRemP2:$imm)))>;

// Near-power-of-2 multiply: n below a power of 2 (using immediate shift SLi).
def : Pat<(mul GPRC:$RA, immRem1n:$imm),
          (SUBQr (SLi GPRC:$RA, (nearP2X immRem1n:$imm)), GPRC:$RA)>;
def : Pat<(mul GPRC:$RA, immRem2n:$imm),
          (SUBQr (SLi GPRC:$RA, (nearP2X immRem2n:$imm)), (ADDQr GPRC:$RA, GPRC:$RA))>;
def : Pat<(mul GPRC:$RA, immRem3n:$imm),
          (SUBQr (SLi GPRC:$RA, (nearP2X immRem3n:$imm)), (S4SUBQr GPRC:$RA, GPRC:$RA))>;
def : Pat<(mul GPRC:$RA, immRem4n:$imm),
          (SUBQr (SLi GPRC:$RA, (nearP2X immRem4n:$imm)), (SLi GPRC:$RA, 2))>;
def : Pat<(mul GPRC:$RA, immRem5n:$imm),
          (SUBQr (SLi GPRC:$RA, (nearP2X immRem5n:$imm)), (S4ADDQr GPRC:$RA, GPRC:$RA))>;
def : Pat<(mul GPRC:$RA, immRemP2n:$imm),
          (SUBQr (SLi GPRC:$RA, (nearP2X immRemP2n:$imm)), (SLi GPRC:$RA, (nearP2RemX immRemP2n:$imm)))>;
} //Added complexity

//===----------------------------------------------------------------------===//
// Assembly-Only Synthetic Pseudo Instructions (expanded in AlphaAsmParser)
//===----------------------------------------------------------------------===//

def PseudoLDIL   : AsmPseudoAlpha<(outs GPRC:$RA), (ins imm64:$IMM), "ldil $RA,$IMM">;
def PseudoLDIQ   : AsmPseudoAlpha<(outs GPRC:$RA), (ins imm64:$IMM), "ldiq $RA,$IMM">;
def PseudoMOVi   : AsmPseudoAlpha<(outs GPRC:$RC), (ins imm64:$IMM), "mov $IMM,$RC">;
def PseudoLDAImm : AsmPseudoAlpha<(outs GPRC:$RA), (ins anyexpr:$IMM), "lda $RA,$IMM">;

//===----------------------------------------------------------------------===//
// Assembly Instruction Aliases (Alpha Assembly Language Programmer's Guide)
//===----------------------------------------------------------------------===//

def : InstAlias<"nop",             (BISr R31, R31, R31), 0>;
def : InstAlias<"fnop",            (CPYST F31, F31, F31), 0>;
def : InstAlias<"unop",            (UNOP), 0>;
def : InstAlias<"clr $RC",         (BISr GPRC:$RC, R31, R31), 0>;
def : InstAlias<"mov $RB, $RC",    (BISr GPRC:$RC, R31, GPRC:$RB), 0>;
def : InstAlias<"mov $L, $RC",     (BISi GPRC:$RC, R31, u8imm:$L), 0>;
def : InstAlias<"fmov $FA, $FC",   (CPYST F8RC:$FC, F8RC:$FA, F8RC:$FA), 0>;
def : InstAlias<"fabs $FB, $FC",   (CPYST F8RC:$FC, F31, F8RC:$FB), 0>;
def : InstAlias<"fneg $FA, $FC",   (CPYSNT F8RC:$FC, F8RC:$FA, F8RC:$FA), 0>;
def : InstAlias<"not $RC",         (ORNOTr GPRC:$RC, R31, GPRC:$RC), 0>;
def : InstAlias<"not $RB, $RC",    (ORNOTr GPRC:$RC, R31, GPRC:$RB), 0>;
def : InstAlias<"negl $RC",        (SUBLr GPRC:$RC, R31, GPRC:$RC), 0>;
def : InstAlias<"negl $RB, $RC",   (SUBLr GPRC:$RC, R31, GPRC:$RB), 0>;
def : InstAlias<"negl $L, $RC",    (SUBLi GPRC:$RC, R31, u8imm:$L), 0>;
def : InstAlias<"negq $RC",        (SUBQr GPRC:$RC, R31, GPRC:$RC), 0>;
def : InstAlias<"negq $RB, $RC",   (SUBQr GPRC:$RC, R31, GPRC:$RB), 0>;
def : InstAlias<"negq $L, $RC",    (SUBQi GPRC:$RC, R31, u8imm:$L), 0>;
def : InstAlias<"sextl $RC",       (ADDLr GPRC:$RC, GPRC:$RC, R31), 0>;
def : InstAlias<"sextl $RA, $RC",  (ADDLr GPRC:$RC, GPRC:$RA, R31), 0>;

// Alternate logical mnemonics (Alpha Assembly Language Programmer's Guide).
def : InstAlias<"andnot $RA, $RB, $RC", (BICr GPRC:$RC, GPRC:$RA, GPRC:$RB), 0>;
def : InstAlias<"andnot $RA, $L, $RC",  (BICi GPRC:$RC, GPRC:$RA, u8imm:$L), 0>;
def : InstAlias<"or $RA, $RB, $RC",     (BISr GPRC:$RC, GPRC:$RA, GPRC:$RB), 0>;
def : InstAlias<"or $RA, $L, $RC",      (BISi GPRC:$RC, GPRC:$RA, u8imm:$L), 0>;
def : InstAlias<"xornot $RA, $RB, $RC", (EQVr GPRC:$RC, GPRC:$RA, GPRC:$RB), 0>;
def : InstAlias<"xornot $RA, $L, $RC",  (EQVi GPRC:$RC, GPRC:$RA, u8imm:$L), 0>;

// Slash-less integer arithmetic overflow trap mnemonics.
def : InstAlias<"addlv $RA, $RB, $RC", (ADDLVr GPRC:$RC, GPRC:$RA, GPRC:$RB), 0>;
def : InstAlias<"addlv $RA, $L, $RC",  (ADDLVi GPRC:$RC, GPRC:$RA, u8imm:$L), 0>;
def : InstAlias<"addqv $RA, $RB, $RC", (ADDQVr GPRC:$RC, GPRC:$RA, GPRC:$RB), 0>;
def : InstAlias<"addqv $RA, $L, $RC",  (ADDQVi GPRC:$RC, GPRC:$RA, u8imm:$L), 0>;
def : InstAlias<"sublv $RA, $RB, $RC", (SUBLVr GPRC:$RC, GPRC:$RA, GPRC:$RB), 0>;
def : InstAlias<"sublv $RA, $L, $RC",  (SUBLVi GPRC:$RC, GPRC:$RA, u8imm:$L), 0>;
def : InstAlias<"subqv $RA, $RB, $RC", (SUBQVr GPRC:$RC, GPRC:$RA, GPRC:$RB), 0>;
def : InstAlias<"subqv $RA, $L, $RC",  (SUBQVi GPRC:$RC, GPRC:$RA, u8imm:$L), 0>;
def : InstAlias<"mullv $RA, $RB, $RC", (MULLVr GPRC:$RC, GPRC:$RA, GPRC:$RB), 0>;
def : InstAlias<"mullv $RA, $L, $RC",  (MULLVi GPRC:$RC, GPRC:$RA, u8imm:$L), 0>;
def : InstAlias<"mulqv $RA, $RB, $RC", (MULQVr GPRC:$RC, GPRC:$RA, GPRC:$RB), 0>;
def : InstAlias<"mulqv $RA, $L, $RC",  (MULQVi GPRC:$RC, GPRC:$RA, u8imm:$L), 0>;

// Optional-operand jump, branch, system, FPCR, and cache-hint forms.
def : InstAlias<"ret",                       (RETDAG), 0>;
def : InstAlias<"ret ($RB)",                 (RET_R R31, GPRC:$RB, 1), 0>;
def : InstAlias<"ret ($RB), $DISP",          (RET_R R31, GPRC:$RB, s14imm:$DISP), 0>;
def : InstAlias<"ret $RA, ($RB)",            (RET_R GPRC:$RA, GPRC:$RB, 1), 0>;
def : InstAlias<"jmp ($RB)",                 (JMP_R R31, GPRC:$RB, 0), 0>;
def : InstAlias<"jmp ($RB), $DISP",          (JMP_R R31, GPRC:$RB, s14imm:$DISP), 0>;
def : InstAlias<"jmp $RA, ($RB)",            (JMP_R GPRC:$RA, GPRC:$RB, 0), 0>;
def : InstAlias<"jsr $RA, ($RB)",            (JSR_R GPRC:$RA, GPRC:$RB, 0), 0>;
def : InstAlias<"jsr_coroutine $RA, ($RB)",  (JSR_COROUTINE GPRC:$RA, GPRC:$RB, 0), 0>;
def : InstAlias<"rpcc $RA",                  (RPCC GPRC:$RA), 0>;
def : InstAlias<"br $DISP",                  (BR_R R31, target:$DISP), 0>;
def : InstAlias<"bsr $DISP",                 (BSR_R R26, target:$DISP), 0>;
def : InstAlias<"mf_fpcr $RA, $RB, $RC",     (MF_FPCR3 F8RC:$RC, F8RC:$RA, F8RC:$RB), 0>;
def : InstAlias<"mt_fpcr $RA, $RB, $RC",     (MT_FPCR3 F8RC:$RA, F8RC:$RB, F8RC:$RC), 0>;
def : InstAlias<"fetch ($RB)",               (FETCH GPRC:$RB), 0>;
def : InstAlias<"fetch_m ($RB)",             (FETCH_M GPRC:$RB), 0>;
def : InstAlias<"ecb 0($RB)",                (ECB GPRC:$RB), 0>;
def : InstAlias<"wh64 0($RB)",               (WH64 GPRC:$RB), 0>;
def : InstAlias<"wh64en 0($RB)",             (WH64EN GPRC:$RB), 0>;

// Zero-displacement memory operand shorthand: op $Ra, ($Rb) -> op $Ra, 0($Rb).
def : InstAlias<"lda $RA, ($RB)",   (LDA GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"ldah $RA, ($RB)",  (LDAH GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"ldbu $RA, ($RB)",  (LDBU GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"ldwu $RA, ($RB)",  (LDWU GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"ldl $RA, ($RB)",   (LDL GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"ldl_l $RA, ($RB)", (LDL_L GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"ldq $RA, ($RB)",   (LDQ GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"ldq_l $RA, ($RB)", (LDQ_L GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"ldq_u $RA, ($RB)", (LDQ_U GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"stb $RA, ($RB)",   (STB GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"stw $RA, ($RB)",   (STW GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"stl $RA, ($RB)",   (STL GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"stl_c $RA, ($RB)", (STL_C GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"stq $RA, ($RB)",   (STQ GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"stq_c $RA, ($RB)", (STQ_C GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"stq_u $RA, ($RB)", (STQ_U GPRC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"lds $RA, ($RB)",   (LDS F4RC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"sts $RA, ($RB)",   (STS F4RC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"ldt $RA, ($RB)",   (LDT F8RC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"stt $RA, ($RB)",   (STT F8RC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"ldf $RA, ($RB)",   (LDF F4RC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"stf $RA, ($RB)",   (STF F4RC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"ldg $RA, ($RB)",   (LDG F8RC:$RA, 0, GPRC:$RB), 0>;
def : InstAlias<"stg $RA, ($RB)",   (STG F8RC:$RA, 0, GPRC:$RB), 0>;
