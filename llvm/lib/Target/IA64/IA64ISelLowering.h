//===-- IA64ISelLowering.h - IA-64 DAG Lowering Interface -------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Declares the IA64ISD SelectionDAG node types, custom calling-convention
// slot assignment hooks referenced by IA64CallingConv.td, and the
// IA64TargetLowering interface.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64ISELLOWERING_H
#define LLVM_LIB_TARGET_IA64_IA64ISELLOWERING_H

#include "IA64.h"
#include "llvm/CodeGen/CallingConvLower.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/TargetLowering.h"

namespace llvm {

class IA64Subtarget;

namespace IA64ISD {

enum NodeType : unsigned {
  FIRST_NUMBER = ISD::BUILTIN_OP_END,

  /// Return from function: (chain, glue, ...) -> chain.
  RET_FLAG,

  /// Direct call: (chain, callee, regmask, ...) -> (chain, glue).
  CALL,

  /// Indirect call via 16-byte function descriptor (Plabel / .opd):
  /// (chain, plabel_ptr, regmask, ...) -> (chain, glue).
  CALL_IND,

  /// Direct tail call: (chain, callee, ...) -> chain.
  TAIL_CALL,

  /// Indirect tail call via 16-byte function descriptor (Plabel / .opd):
  /// (chain, plabel_ptr, ...) -> chain.
  TAIL_CALL_IND,

  /// Windows IA-64 stack probe call (mov r26=size ;; brl.call b7=.__chkstk).
  CHKSTK,

  /// Materialize address of a global, external, constpool, or jump table sym.
  LOAD_GLOBAL_ADDR,

  /// Materialize function pointer (Plabel / .opd descriptor address).
  LOAD_FPTR,

  /// Read the current global pointer `gp` (`r1`).
  GET_GP,

  /// Inline integer divide/remainder via frcpa.s1 parallel Newton-Raphson.
  SDIV32,
  UDIV32,
  SREM32,
  UREM32,
  SDIVREM32,
  UDIVREM32,
  SDIV64,
  UDIV64,
  SREM64,
  UREM64,
  SDIVREM64,
  UDIVREM64,

  /// Inline FP divide and sqrt via frcpa / frsqrta Newton-Raphson.
  FDIV_S,
  FDIV_D,
  FSQRT_S,
  FSQRT_D,

  /// Integer / FP compare producing a predicate register in PR_NO0 (never p0).
  CMP,
  FCMP,
  STRICT_FCMP,

  /// Predicated conditional branch: (chain, pred_reg, dest_bb) -> chain.
  BR_COND,

  /// Hardware counted loop initialization (`mov.i ar.lc = count_minus_1`):
  /// (chain, count_minus_1) -> chain.
  SET_LOOP_COUNT,

  /// Hardware counted loop backedge branch (`br.cloop target`):
  /// (chain, target_bb) -> chain.
  BR_CLOOP,

  /// Indirect branch via branch register: (chain, target_gr) -> chain.
  BR_IND,

  /// Predicated select on GR or FR.
  SELECT_GR,
  SELECT_FR,

  /// Explicit GR <-> FR bit transfers and FP conversions.
  SETF_SIG,
  GETF_SIG,
  SETF_S,
  SETF_D,
  GETF_S,
  GETF_D,
  FCVT_XF,
  FCVT_FX_TRUNC,
  FCVT_FXU_TRUNC,
  FNORM_S,
  FNORM_D,

  /// 32-bit atomic fetchadd (promoted from illegal i32 intrinsic result).
  FETCHADD4_ACQ,
  FETCHADD4_REL,

  /// NaT-safe 8-byte spill store (`st8.spill [ptr] = val`):
  /// (chain, ptr, val) -> chain.
  ST8_SPILL,

  /// Single-cycle 128-bit shift-right-pair (`shrp dst = hi, lo, count6`).
  SHRP,

  /// Variable shift-left (`shl r1 = r2, r3`) with defined architectural
  /// zero-saturation for unsigned shift counts > 63 (Intel SDM Vol. 3).
  SHL,

  /// Materialize parent's EstablisherFrame.BackingStoreFp (ar.bsp) for Windows
  /// IA-64 SEH __jump_unwind.
  WINEH_PARENT_BSP,

  /// Materialize 32-bit unsigned image-relative RVA (@imagerel(BlockAddress))
  /// into a 64-bit GR on Windows IA-64 COFF.
  LOAD_BB_IMGREL,

  /// 64-bit packed integer SIMD multimedia operations (GR-resident).
  PCMP1_EQ,
  PCMP1_GT,
  PCMP2_EQ,
  PCMP2_GT,
  PCMP4_EQ,
  PCMP4_GT,
  UNPACK1_L,
  UNPACK1_H,
  UNPACK2_L,
  UNPACK2_H,
  UNPACK4_L,
  UNPACK4_H,
  MIX1_R,
  MIX1_L,
  MIX2_R,
  MIX2_L,
  MIX4_R,
  MIX4_L,
  MUX1,
  MUX2,
  PMPY2_R,
  PMPY2_L,
  PMPYSHR2,
  PMPYSHR2_U,
  PSHL2_IMM,
  PSHR2_IMM,
  PSHR2_U_IMM,
  PSHL4_IMM,
  PSHR4_IMM,
  PSHR4_U_IMM,
};

} // end namespace IA64ISD

/// Custom calling-convention hooks invoked by IA64GenCallingConv.inc.
bool CC_IA64_ByVal(unsigned ValNo, MVT ValVT, MVT LocVT,
                   CCValAssign::LocInfo LocInfo, ISD::ArgFlagsTy ArgFlags,
                   CCState &State);

bool CC_IA64_AlignEvenSlot(unsigned ValNo, MVT ValVT, MVT LocVT,
                           CCValAssign::LocInfo LocInfo,
                           ISD::ArgFlagsTy ArgFlags, CCState &State);

bool CC_IA64_AssignFP(unsigned ValNo, MVT ValVT, MVT LocVT,
                      CCValAssign::LocInfo LocInfo, ISD::ArgFlagsTy ArgFlags,
                      CCState &State);

class IA64TargetLowering : public TargetLowering {
  const IA64Subtarget &Subtarget;

public:
  explicit IA64TargetLowering(const TargetMachine &TM,
                              const IA64Subtarget &STI);

  const IA64Subtarget &getSubtarget() const { return Subtarget; }

  const char *getTargetNodeName(unsigned Opcode) const override;

  MVT getScalarShiftAmountTy(const DataLayout &DL, EVT LHSTy) const override {
    return MVT::i64;
  }

  EVT getSetCCResultType(const DataLayout &DL, LLVMContext &Context,
                         EVT VT) const override;

  bool isLegalAddImmediate(int64_t Imm) const override;
  bool isLegalICmpImmediate(int64_t Imm) const override;
  bool isLegalAddressingMode(const DataLayout &DL, const AddrMode &AM, Type *Ty,
                             unsigned AddrSpace,
                             Instruction *I = nullptr) const override;
  bool getPostIndexedAddressParts(SDNode *N, SDNode *Op, SDValue &Base,
                                  SDValue &Offset, ISD::MemIndexedMode &AM,
                                  SelectionDAG &DAG) const override;
  bool isOffsetFoldingLegal(const GlobalAddressSDNode *GA) const override;
  using TargetLowering::isFMAFasterThanFMulAndFAdd;
  bool isFMAFasterThanFMulAndFAdd(const MachineFunction &MF,
                                  EVT VT) const override;
  using TargetLowering::isTruncateFree;
  bool isTruncateFree(Type *FromTy, Type *ToTy) const override;
  bool isTruncateFree(EVT FromVT, EVT ToVT) const override;
  using TargetLowering::isZExtFree;
  bool isZExtFree(SDValue Val, EVT VT2) const override;
  bool hasAndNot(SDValue X) const override;
  bool decomposeMulByConstant(LLVMContext &Context, EVT VT,
                              SDValue C) const override;

  using TargetLowering::getFPImmAction;
  FPImmAction getFPImmAction(const APFloat &Imm, EVT VT,
                             bool ForCodeSize) const override;

  AtomicExpansionKind
  shouldExpandAtomicRMWInIR(const AtomicRMWInst *RMW) const override;

  ISD::NodeType getExtendForAtomicOps() const override {
    return ISD::ZERO_EXTEND;
  }

  ISD::NodeType getExtendForAtomicCmpSwapArg() const override {
    return ISD::ZERO_EXTEND;
  }

  bool needsFixedCatchObjects() const override { return false; }

  bool useLoadStackGuardNode(const Module &M) const override { return true; }

  std::pair<const char *, ArgListTy>
  getWinSEHLocalUnwindCallArgs(SelectionDAG &DAG, const SDLoc &DL,
                               BasicBlock *HandlerBB,
                               MachineBasicBlock *HandlerMBB) const override;

  Register
  getExceptionPointerRegister(ExceptionHandling EH,
                              const Constant *PersonalityFn) const override;
  Register
  getExceptionSelectorRegister(ExceptionHandling EH,
                               const Constant *PersonalityFn) const override;

  bool CanLowerReturn(CallingConv::ID CallConv, MachineFunction &MF,
                      bool IsVarArg,
                      const SmallVectorImpl<ISD::OutputArg> &Outs,
                      LLVMContext &Context, const Type *RetTy) const override;

  LegalizeAction getCustomLoadAction(EVT ValVT, EVT MemVT, Align Alignment,
                                     unsigned AddrSpace,
                                     unsigned ExtType) const override;

  SDValue LowerOperation(SDValue Op, SelectionDAG &DAG) const override;
  void ReplaceNodeResults(SDNode *N, SmallVectorImpl<SDValue> &Results,
                          SelectionDAG &DAG) const override;
  SDValue PerformDAGCombine(SDNode *N, DAGCombinerInfo &DCI) const override;
  std::pair<SDValue, SDValue>
  expandUnalignedLoad(LoadSDNode *LD, SelectionDAG &DAG) const override;

  ConstraintType getConstraintType(StringRef Constraint) const override;
  InlineAsm::ConstraintCode
  getInlineAsmMemConstraint(StringRef ConstraintCode) const override;
  ConstraintWeight
  getSingleConstraintMatchWeight(AsmOperandInfo &Info,
                                 const char *Constraint) const override;
  void LowerAsmOperandForConstraint(SDValue Op, StringRef Constraint,
                                    std::vector<SDValue> &Ops,
                                    SelectionDAG &DAG) const override;
  std::pair<unsigned, const TargetRegisterClass *>
  getRegForInlineAsmConstraint(const TargetRegisterInfo *TRI,
                               StringRef Constraint, MVT VT) const override;

  bool hasInlineStackProbe(const MachineFunction &MF) const override;
  unsigned getStackProbeSize(const MachineFunction &MF) const;

  unsigned getMinimumJumpTableEntries() const override;
  unsigned getJumpTableEncoding() const override;
  bool isJumpTableRelative() const override;
  SDValue getPICJumpTableRelocBase(SDValue Table,
                                   SelectionDAG &DAG) const override;
  const MCExpr *LowerCustomJumpTableEntry(const MachineJumpTableInfo *MJTI,
                                          const MachineBasicBlock *MBB,
                                          unsigned uid,
                                          MCContext &Ctx) const override;

private:
  SDValue LowerFormalArguments(SDValue Chain, CallingConv::ID CallConv,
                               bool IsVarArg,
                               const SmallVectorImpl<ISD::InputArg> &Ins,
                               const SDLoc &DL, SelectionDAG &DAG,
                               SmallVectorImpl<SDValue> &InVals) const override;

  SDValue LowerCall(TargetLowering::CallLoweringInfo &CLI,
                    SmallVectorImpl<SDValue> &InVals) const override;

  SDValue LowerReturn(SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
                      const SmallVectorImpl<ISD::OutputArg> &Outs,
                      const SmallVectorImpl<SDValue> &OutVals, const SDLoc &DL,
                      SelectionDAG &DAG) const override;

  SDValue lowerGlobalAddress(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerExternalSymbol(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerConstantPool(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerJumpTable(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerBlockAddress(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerBR_CC(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerSELECT_CC(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerSETCC(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerStrictFSETCC(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerVASTART(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerVAARG(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerDYNAMIC_STACKALLOC(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerGlobalTLSAddress(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerBUILD_VECTOR(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerSPLAT_VECTOR(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerEXTRACT_VECTOR_ELT(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerINSERT_VECTOR_ELT(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerVECTOR_SHUFFLE(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerVectorExtendInReg(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerVectorMUL(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerVectorShift(SDValue Op, SelectionDAG &DAG) const;
  SDValue lowerVECREDUCE_ADD(SDValue Op, SelectionDAG &DAG) const;
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64ISELLOWERING_H
