//===-- IA64ISelDAGToDAG.cpp - IA-64 Pattern Matching Inst Selector -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Defines the pattern matching instruction selector for Intel Itanium (IA-64),
// converting a legalized SelectionDAG into IA-64 machine instructions for both
// Legacy and LLVM 24 New Pass Manager (IA64DAGToDAGISelPass) pipelines.
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64ISelLowering.h"
#include "IA64Subtarget.h"
#include "IA64TargetMachine.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/SelectionDAGISel.h"
#include "llvm/CodeGen/SelectionDAGNodes.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <cstdint>
#include <memory>
#include <vector>

#define DEBUG_TYPE "ia64-isel"
#define PASS_NAME "IA-64 DAG->DAG Pattern Instruction Selection"

using namespace llvm;

namespace {

class IA64DAGToDAGISel : public SelectionDAGISel {
  const IA64Subtarget *Subtarget = nullptr;

public:
  IA64DAGToDAGISel() = delete;

  explicit IA64DAGToDAGISel(IA64TargetMachine &TM, CodeGenOptLevel OptLevel)
      : SelectionDAGISel(TM, OptLevel) {}

  bool runOnMachineFunction(MachineFunction &MF) override {
    Subtarget = &MF.getSubtarget<IA64Subtarget>();
    return SelectionDAGISel::runOnMachineFunction(MF);
  }

  void Select(SDNode *N) override;

  bool SelectInlineAsmMemoryOperand(const SDValue &Op,
                                    InlineAsm::ConstraintCode ConstraintCode,
                                    std::vector<SDValue> &OutOps) override {
    switch (ConstraintCode) {
    default:
      return true;
    case InlineAsm::ConstraintCode::m:
      OutOps.push_back(Op);
      return false;
    }
  }

// Include TableGen-generated instruction selector.
#include "IA64GenDAGISel.inc"

private:
  const IA64TargetMachine &getTargetMachine() const {
    return static_cast<const IA64TargetMachine &>(TM);
  }

  SDValue getI64Imm(int64_t Imm, const SDLoc &DL) {
    return CurDAG->getTargetConstant(static_cast<uint64_t>(Imm), DL, MVT::i64);
  }

  SDValue getP0() { return CurDAG->getRegister(IA64::P0, MVT::i1); }
  SDValue getR0() { return CurDAG->getRegister(IA64::R0, MVT::i64); }

  void selectCMP(SDNode *N);
  void selectFCMP(SDNode *N);
  void selectCALL(SDNode *N, unsigned Opcode);
};

class IA64DAGToDAGISelLegacy : public SelectionDAGISelLegacy {
public:
  static char ID;

  explicit IA64DAGToDAGISelLegacy(IA64TargetMachine &TM,
                                  CodeGenOptLevel OptLevel)
      : SelectionDAGISelLegacy(
            ID, std::make_unique<IA64DAGToDAGISel>(TM, OptLevel)) {
    initializeIA64DAGToDAGISelLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override { return PASS_NAME; }
};

} // end anonymous namespace

char IA64DAGToDAGISelLegacy::ID = 0;

INITIALIZE_PASS(IA64DAGToDAGISelLegacy, DEBUG_TYPE, PASS_NAME, false, false)

void IA64DAGToDAGISel::selectCMP(SDNode *N) {
  SDLoc DL(N);
  SDValue LHS = N->getOperand(0);
  SDValue RHS = N->getOperand(1);
  auto CC = static_cast<ISD::CondCode>(
      cast<ConstantSDNode>(N->getOperand(2))->getZExtValue());

  unsigned RegOpc = IA64::CMP_EQ;
  unsigned ImmOpc = IA64::CMP_EQ_IMM;
  unsigned ResIdx = 0; // 0 = p1 (true), 1 = p2 (complement)
  bool Commutative = false;

  switch (CC) {
  case ISD::SETEQ:
    RegOpc = IA64::CMP_EQ;
    ImmOpc = IA64::CMP_EQ_IMM;
    ResIdx = 0;
    Commutative = true;
    break;
  case ISD::SETNE:
    RegOpc = IA64::CMP_EQ;
    ImmOpc = IA64::CMP_EQ_IMM;
    ResIdx = 1;
    Commutative = true;
    break;
  case ISD::SETLT:
    RegOpc = IA64::CMP_LT;
    ImmOpc = IA64::CMP_LT_IMM;
    ResIdx = 0;
    break;
  case ISD::SETGE:
    RegOpc = IA64::CMP_LT;
    ImmOpc = IA64::CMP_LT_IMM;
    ResIdx = 1;
    break;
  case ISD::SETGT:
    std::swap(LHS, RHS);
    RegOpc = IA64::CMP_LT;
    ImmOpc = IA64::CMP_LT_IMM;
    ResIdx = 0;
    break;
  case ISD::SETLE:
    std::swap(LHS, RHS);
    RegOpc = IA64::CMP_LT;
    ImmOpc = IA64::CMP_LT_IMM;
    ResIdx = 1;
    break;
  case ISD::SETULT:
    RegOpc = IA64::CMP_LTU;
    ImmOpc = IA64::CMP_LTU_IMM;
    ResIdx = 0;
    break;
  case ISD::SETUGE:
    RegOpc = IA64::CMP_LTU;
    ImmOpc = IA64::CMP_LTU_IMM;
    ResIdx = 1;
    break;
  case ISD::SETUGT:
    std::swap(LHS, RHS);
    RegOpc = IA64::CMP_LTU;
    ImmOpc = IA64::CMP_LTU_IMM;
    ResIdx = 0;
    break;
  case ISD::SETULE:
    std::swap(LHS, RHS);
    RegOpc = IA64::CMP_LTU;
    ImmOpc = IA64::CMP_LTU_IMM;
    ResIdx = 1;
    break;
  default:
    llvm_unreachable("Unexpected integer condition code in IA64ISD::CMP");
  }

  // Format A8 takes an 8-bit sign-extended immediate as the first operand.
  if (Commutative && !isa<ConstantSDNode>(LHS) && isa<ConstantSDNode>(RHS)) {
    if (isInt<8>(cast<ConstantSDNode>(RHS)->getSExtValue()))
      std::swap(LHS, RHS);
  }

  SDNode *Cmp = nullptr;
  if (auto *CN = dyn_cast<ConstantSDNode>(LHS)) {
    int64_t Imm = CN->getSExtValue();
    if (isInt<8>(Imm)) {
      Cmp = CurDAG->getMachineNode(ImmOpc, DL, MVT::i1, MVT::i1,
                                   getI64Imm(Imm, DL), RHS, getP0());
    }
  }
  if (!Cmp)
    Cmp = CurDAG->getMachineNode(RegOpc, DL, MVT::i1, MVT::i1, LHS, RHS,
                                 getP0());

  ReplaceUses(SDValue(N, 0), SDValue(Cmp, ResIdx));
  CurDAG->RemoveDeadNode(N);
}

void IA64DAGToDAGISel::selectFCMP(SDNode *N) {
  SDLoc DL(N);
  SDValue LHS = N->getOperand(0);
  SDValue RHS = N->getOperand(1);
  auto CC = static_cast<ISD::CondCode>(
      cast<ConstantSDNode>(N->getOperand(2))->getZExtValue());

  unsigned Opc = IA64::FCMP_EQ_S0;
  unsigned ResIdx = 0;

  switch (CC) {
  case ISD::SETOEQ:
  case ISD::SETEQ:
    Opc = IA64::FCMP_EQ_S0;
    ResIdx = 0;
    break;
  case ISD::SETUNE:
  case ISD::SETNE:
    Opc = IA64::FCMP_EQ_S0;
    ResIdx = 1;
    break;
  case ISD::SETOLT:
  case ISD::SETLT:
    Opc = IA64::FCMP_LT_S0;
    ResIdx = 0;
    break;
  case ISD::SETUGE:
    Opc = IA64::FCMP_LT_S0;
    ResIdx = 1;
    break;
  case ISD::SETOLE:
  case ISD::SETLE:
    Opc = IA64::FCMP_LE_S0;
    ResIdx = 0;
    break;
  case ISD::SETUGT:
    Opc = IA64::FCMP_LE_S0;
    ResIdx = 1;
    break;
  case ISD::SETOGT:
  case ISD::SETGT:
    std::swap(LHS, RHS);
    Opc = IA64::FCMP_LT_S0;
    ResIdx = 0;
    break;
  case ISD::SETULE:
    std::swap(LHS, RHS);
    Opc = IA64::FCMP_LT_S0;
    ResIdx = 1;
    break;
  case ISD::SETOGE:
  case ISD::SETGE:
    std::swap(LHS, RHS);
    Opc = IA64::FCMP_LE_S0;
    ResIdx = 0;
    break;
  case ISD::SETULT:
    std::swap(LHS, RHS);
    Opc = IA64::FCMP_LE_S0;
    ResIdx = 1;
    break;
  case ISD::SETUO:
    Opc = IA64::FCMP_UNORD_S0;
    ResIdx = 0;
    break;
  case ISD::SETO:
    Opc = IA64::FCMP_UNORD_S0;
    ResIdx = 1;
    break;
  default:
    llvm_unreachable("Unexpected FP condition code in IA64ISD::FCMP");
  }

  SDNode *Cmp =
      CurDAG->getMachineNode(Opc, DL, MVT::i1, MVT::i1, LHS, RHS, getP0());
  ReplaceUses(SDValue(N, 0), SDValue(Cmp, ResIdx));
  CurDAG->RemoveDeadNode(N);
}

void IA64DAGToDAGISel::selectCALL(SDNode *N, unsigned Opcode) {
  SDLoc DL(N);
  SDValue Chain = N->getOperand(0);
  SDValue Target = N->getOperand(1);
  unsigned NumOps = N->getNumOperands();
  SDValue InGlue;
  if (NumOps > 2 && N->getOperand(NumOps - 1).getValueType() == MVT::Glue) {
    InGlue = N->getOperand(NumOps - 1);
    --NumOps;
  }

  SmallVector<SDValue, 16> Ops;
  Ops.push_back(Target);
  for (unsigned I = 2; I < NumOps; ++I)
    Ops.push_back(N->getOperand(I));
  Ops.push_back(Chain);
  if (InGlue)
    Ops.push_back(InGlue);

  if (Opcode == IA64::PSEUDO_TAIL_CALL) {
    CurDAG->SelectNodeTo(N, Opcode, MVT::Other, Ops);
    return;
  }

  CurDAG->SelectNodeTo(N, Opcode, CurDAG->getVTList(MVT::Other, MVT::Glue),
                       Ops);
}

void IA64DAGToDAGISel::Select(SDNode *N) {
  if (N->isMachineOpcode()) {
    N->setNodeId(-1);
    return;
  }

  SDLoc DL(N);

  switch (N->getOpcode()) {
  default:
    break;

  case ISD::FrameIndex: {
    int FI = cast<FrameIndexSDNode>(N)->getIndex();
    SDValue TFI = CurDAG->getTargetFrameIndex(FI, MVT::i64);
    CurDAG->SelectNodeTo(N, IA64::PSEUDO_FI_ADDR, MVT::i64, TFI,
                         getI64Imm(0, DL));
    return;
  }

  case ISD::ADD: {
    // Fold (add FrameIndex, Constant) directly into PSEUDO_FI_ADDR.
    if (auto *FIN = dyn_cast<FrameIndexSDNode>(N->getOperand(0))) {
      if (auto *CN = dyn_cast<ConstantSDNode>(N->getOperand(1))) {
        SDValue TFI = CurDAG->getTargetFrameIndex(FIN->getIndex(), MVT::i64);
        CurDAG->SelectNodeTo(N, IA64::PSEUDO_FI_ADDR, MVT::i64, TFI,
                             getI64Imm(CN->getSExtValue(), DL));
        return;
      }
    }
    break;
  }

  case ISD::Constant: {
    auto *CN = cast<ConstantSDNode>(N);
    EVT VT = N->getValueType(0);

    if (VT == MVT::i1) {
      bool Val = CN->getZExtValue() != 0;
      SDNode *Cmp = CurDAG->getMachineNode(IA64::CMP_EQ_UNC, DL, MVT::i1,
                                           MVT::i1, getR0(), getR0(), getP0());
      ReplaceUses(SDValue(N, 0), SDValue(Cmp, Val ? 0 : 1));
      CurDAG->RemoveDeadNode(N);
      return;
    }

    int64_t Val = CN->getSExtValue();
    if (Val == 0) {
      SDValue Zero =
          CurDAG->getCopyFromReg(CurDAG->getEntryNode(), DL, IA64::R0, MVT::i64);
      ReplaceUses(SDValue(N, 0), Zero);
      CurDAG->RemoveDeadNode(N);
      return;
    }
    if (isInt<14>(Val)) {
      CurDAG->SelectNodeTo(N, IA64::ADDS, MVT::i64, getI64Imm(Val, DL),
                           getR0(), getP0());
      return;
    }
    if (isInt<22>(Val)) {
      CurDAG->SelectNodeTo(N, IA64::ADDL, MVT::i64, getI64Imm(Val, DL),
                           getR0(), getP0());
      return;
    }
    CurDAG->SelectNodeTo(N, IA64::PSEUDO_MOV_IMM64, MVT::i64,
                         getI64Imm(Val, DL));
    return;
  }

  case ISD::ConstantFP: {
    auto *CFP = cast<ConstantFPSDNode>(N);
    EVT VT = N->getValueType(0);
    const APFloat &APF = CFP->getValueAPF();

    if (APF.isPosZero()) {
      SDValue Zero =
          CurDAG->getCopyFromReg(CurDAG->getEntryNode(), DL, IA64::F0, VT);
      ReplaceUses(SDValue(N, 0), Zero);
      CurDAG->RemoveDeadNode(N);
      return;
    }
    if (APF.isNegZero()) {
      SDValue F0 = CurDAG->getRegister(IA64::F0, VT);
      CurDAG->SelectNodeTo(N, IA64::FMERGE_NS, VT, F0, F0, getP0());
      return;
    }
    if (APF.isExactlyValue(1.0)) {
      SDValue One =
          CurDAG->getCopyFromReg(CurDAG->getEntryNode(), DL, IA64::F1, VT);
      ReplaceUses(SDValue(N, 0), One);
      CurDAG->RemoveDeadNode(N);
      return;
    }
    if (APF.isExactlyValue(-1.0)) {
      SDValue F1 = CurDAG->getRegister(IA64::F1, VT);
      CurDAG->SelectNodeTo(N, IA64::FMERGE_NS, VT, F1, F1, getP0());
      return;
    }
    report_fatal_error("Unexpected non-legal ConstantFP in IA64DAGToDAGISel");
  }

  case ISD::TRUNCATE: {
    if (N->getValueType(0) == MVT::i1 &&
        N->getOperand(0).getValueType() == MVT::i64) {
      // tbit.z p1, p2 = r3, 0 sets p2 = bit 0 of r3.
      SDNode *TBit = CurDAG->getMachineNode(IA64::TBIT_Z, DL, MVT::i1, MVT::i1,
                                            N->getOperand(0), getI64Imm(0, DL),
                                            getP0());
      ReplaceUses(SDValue(N, 0), SDValue(TBit, 1));
      CurDAG->RemoveDeadNode(N);
      return;
    }
    break;
  }

  case ISD::ZERO_EXTEND:
  case ISD::ANY_EXTEND:
  case ISD::SIGN_EXTEND: {
    if (N->getValueType(0) == MVT::i64 &&
        N->getOperand(0).getValueType() == MVT::i1) {
      bool IsSExt = (N->getOpcode() == ISD::SIGN_EXTEND);
      SDValue TrueVal = SDValue(
          CurDAG->getMachineNode(IA64::ADDS, DL, MVT::i64,
                                 getI64Imm(IsSExt ? -1 : 1, DL), getR0(),
                                 getP0()),
          0);
      SDValue FalseVal =
          CurDAG->getCopyFromReg(CurDAG->getEntryNode(), DL, IA64::R0, MVT::i64);
      CurDAG->SelectNodeTo(N, IA64::PSEUDO_SELECT_GR, MVT::i64,
                           N->getOperand(0), TrueVal, FalseVal);
      return;
    }
    break;
  }

  case IA64ISD::CMP:
    selectCMP(N);
    return;

  case IA64ISD::FCMP:
    selectFCMP(N);
    return;

  case IA64ISD::CALL: {
    unsigned Opc = (getTargetMachine().getCodeModel() == CodeModel::Large &&
                    Subtarget->hasBrLong())
                       ? IA64::PSEUDO_CALL_LONG
                       : IA64::PSEUDO_CALL_DIRECT;
    selectCALL(N, Opc);
    return;
  }

  case IA64ISD::CALL_IND:
    selectCALL(N, IA64::PSEUDO_CALL_INDIRECT);
    return;

  case IA64ISD::TAIL_CALL:
    selectCALL(N, IA64::PSEUDO_TAIL_CALL);
    return;

  case IA64ISD::CHKSTK: {
    SDValue Chain = N->getOperand(0);
    SDValue Size = N->getOperand(1);
    if (auto *CN = dyn_cast<ConstantSDNode>(Size)) {
      CurDAG->SelectNodeTo(N, IA64::PSEUDO_CHKSTK, MVT::Other,
                           getI64Imm(CN->getSExtValue(), DL), Chain);
    } else {
      CurDAG->SelectNodeTo(N, IA64::PSEUDO_CHKSTK_REG, MVT::Other, Size, Chain);
    }
    return;
  }

  case IA64ISD::GETF_S:
    CurDAG->SelectNodeTo(N, IA64::GETF_S, MVT::i64, N->getOperand(0), getP0());
    return;

  case IA64ISD::SETF_S:
    CurDAG->SelectNodeTo(N, IA64::SETF_S, MVT::f32, N->getOperand(0), getP0());
    return;

  case ISD::BSWAP:
    if (N->getValueType(0) == MVT::i64) {
      // mux1 r1 = r2, @rev (mbtype4 = 0xB) reverses all 8 bytes in 1 cycle.
      CurDAG->SelectNodeTo(N, IA64::MUX1, MVT::i64, N->getOperand(0),
                           getI64Imm(0xB, DL), getP0());
      return;
    }
    break;

  case ISD::TRAP:
    CurDAG->SelectNodeTo(N, IA64::BREAK_M, MVT::Other, getI64Imm(0, DL),
                         getP0(), N->getOperand(0));
    return;

  case ISD::DEBUGTRAP:
    CurDAG->SelectNodeTo(N, IA64::BREAK_M, MVT::Other, getI64Imm(0x80000, DL),
                         getP0(), N->getOperand(0));
    return;

  case ISD::ATOMIC_FENCE:
    CurDAG->SelectNodeTo(N, IA64::MF, MVT::Other, getP0(), N->getOperand(0));
    return;

  case ISD::ATOMIC_SWAP: {
    auto *AN = cast<AtomicSDNode>(N);
    SDValue Chain = AN->getChain();
    SDValue Ptr = AN->getBasePtr();
    SDValue Val = AN->getVal();
    AtomicOrdering Ord = AN->getSuccessOrdering();
    unsigned Opc = IA64::XCHG8;
    switch (AN->getMemoryVT().getSimpleVT().SimpleTy) {
    case MVT::i8:
      Opc = IA64::XCHG1;
      break;
    case MVT::i16:
      Opc = IA64::XCHG2;
      break;
    case MVT::i32:
      Opc = IA64::XCHG4;
      break;
    case MVT::i64:
      Opc = IA64::XCHG8;
      break;
    default:
      llvm_unreachable("Unsupported ATOMIC_SWAP memory type on IA-64");
    }
    // IA-64 xchg has acquire semantics only; emit leading mf for release/seq_cst.
    if (isReleaseOrStronger(Ord))
      Chain = SDValue(
          CurDAG->getMachineNode(IA64::MF, DL, MVT::Other, getP0(), Chain), 0);

    SDValue Ops[] = {Ptr, Val, getP0(), Chain};
    SDNode *Res = CurDAG->getMachineNode(
        Opc, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Res), {AN->getMemOperand()});
    SDValue OutChain(Res, 1);
    if (Ord == AtomicOrdering::SequentiallyConsistent)
      OutChain = SDValue(
          CurDAG->getMachineNode(IA64::MF, DL, MVT::Other, getP0(), OutChain),
          0);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    ReplaceUses(SDValue(N, 1), OutChain);
    CurDAG->RemoveDeadNode(N);
    return;
  }

  case ISD::ATOMIC_CMP_SWAP: {
    auto *AN = cast<AtomicSDNode>(N);
    SDValue Chain = AN->getChain();
    SDValue Ptr = AN->getBasePtr();
    SDValue CmpVal = AN->getOperand(2);
    SDValue SwapVal = AN->getOperand(3);
    AtomicOrdering Ord = AN->getSuccessOrdering();

    unsigned Opc = IA64::CMPXCHG8_ACQ;
    unsigned ZxtOpc = 0;
    bool IsRelease = (Ord == AtomicOrdering::Release);
    switch (AN->getMemoryVT().getSimpleVT().SimpleTy) {
    case MVT::i8:
      Opc = IsRelease ? IA64::CMPXCHG1_REL : IA64::CMPXCHG1_ACQ;
      ZxtOpc = IA64::ZXT1;
      break;
    case MVT::i16:
      Opc = IsRelease ? IA64::CMPXCHG2_REL : IA64::CMPXCHG2_ACQ;
      ZxtOpc = IA64::ZXT2;
      break;
    case MVT::i32:
      Opc = IsRelease ? IA64::CMPXCHG4_REL : IA64::CMPXCHG4_ACQ;
      ZxtOpc = IA64::ZXT4;
      break;
    case MVT::i64:
      Opc = IsRelease ? IA64::CMPXCHG8_REL : IA64::CMPXCHG8_ACQ;
      break;
    default:
      llvm_unreachable("Unsupported ATOMIC_CMP_SWAP memory type on IA-64");
    }

    // cmpxchg{1,2,4} compares zero-extended value in ar.ccv against memory.
    if (ZxtOpc != 0)
      CmpVal = SDValue(
          CurDAG->getMachineNode(ZxtOpc, DL, MVT::i64, CmpVal, getP0()), 0);

    if (Ord == AtomicOrdering::SequentiallyConsistent ||
        Ord == AtomicOrdering::AcquireRelease)
      Chain = SDValue(
          CurDAG->getMachineNode(IA64::MF, DL, MVT::Other, getP0(), Chain), 0);

    Chain = CurDAG->getCopyToReg(Chain, DL, IA64::AR32, CmpVal, SDValue());
    SDValue Glue = Chain.getValue(1);
    SDValue Ops[] = {Ptr, SwapVal, getP0(), Chain, Glue};
    SDNode *Res = CurDAG->getMachineNode(
        Opc, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Res), {AN->getMemOperand()});
    SDValue OutChain(Res, 1);
    if (Ord == AtomicOrdering::SequentiallyConsistent)
      OutChain = SDValue(
          CurDAG->getMachineNode(IA64::MF, DL, MVT::Other, getP0(), OutChain),
          0);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    ReplaceUses(SDValue(N, 1), OutChain);
    CurDAG->RemoveDeadNode(N);
    return;
  }

  case ISD::LOAD: {
    auto *LD = cast<LoadSDNode>(N);
    // Emit .acq loads for volatile or acquire/seq_cst integer loads.
    if (LD->getValueType(0) == MVT::i64 &&
        (LD->isVolatile() ||
         isAcquireOrStronger(LD->getSuccessOrdering()))) {
      EVT MemVT = LD->getMemoryVT();
      ISD::LoadExtType ExtType = LD->getExtensionType();
      unsigned LoadOpc = 0;
      unsigned SExtOpc = 0;
      if (MemVT == MVT::i1 && ExtType == ISD::EXTLOAD) {
        LoadOpc = IA64::LD1_ACQ;
      } else if (MemVT == MVT::i8) {
        LoadOpc = IA64::LD1_ACQ;
        SExtOpc = IA64::SXT1;
      } else if (MemVT == MVT::i16) {
        LoadOpc = IA64::LD2_ACQ;
        SExtOpc = IA64::SXT2;
      } else if (MemVT == MVT::i32) {
        LoadOpc = IA64::LD4_ACQ;
        SExtOpc = IA64::SXT4;
      } else if (MemVT == MVT::i64) {
        LoadOpc = IA64::LD8_ACQ;
      }
      if (LoadOpc != 0) {
        SDValue Ops[] = {LD->getBasePtr(), getP0(), LD->getChain()};
        SDNode *LoadNode = CurDAG->getMachineNode(
            LoadOpc, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
        CurDAG->setNodeMemRefs(cast<MachineSDNode>(LoadNode),
                               {LD->getMemOperand()});
        SDValue Val(LoadNode, 0);
        if (ExtType == ISD::SEXTLOAD && SExtOpc != 0)
          Val = SDValue(
              CurDAG->getMachineNode(SExtOpc, DL, MVT::i64, Val, getP0()), 0);
        ReplaceUses(SDValue(N, 0), Val);
        ReplaceUses(SDValue(N, 1), SDValue(LoadNode, 1));
        CurDAG->RemoveDeadNode(N);
        return;
      }
    }
    break;
  }

  case ISD::STORE: {
    auto *ST = cast<StoreSDNode>(N);
    // Emit .rel stores for volatile or release/seq_cst integer stores, with a
    // trailing mf on SeqCst to prevent StoreLoad reordering against ld.acq.
    if (ST->getValue().getValueType() == MVT::i64 &&
        (ST->isVolatile() ||
         isReleaseOrStronger(ST->getSuccessOrdering()))) {
      EVT MemVT = ST->getMemoryVT();
      unsigned StoreOpc = 0;
      if (MemVT == MVT::i8)
        StoreOpc = IA64::ST1_REL;
      else if (MemVT == MVT::i16)
        StoreOpc = IA64::ST2_REL;
      else if (MemVT == MVT::i32)
        StoreOpc = IA64::ST4_REL;
      else if (MemVT == MVT::i64)
        StoreOpc = IA64::ST8_REL;
      if (StoreOpc != 0) {
        SDValue Ops[] = {ST->getBasePtr(), ST->getValue(), getP0(),
                         ST->getChain()};
        SDNode *StoreNode =
            CurDAG->getMachineNode(StoreOpc, DL, MVT::Other, Ops);
        CurDAG->setNodeMemRefs(cast<MachineSDNode>(StoreNode),
                               {ST->getMemOperand()});
        SDValue OutChain(StoreNode, 0);
        if (ST->getSuccessOrdering() == AtomicOrdering::SequentiallyConsistent)
          OutChain = SDValue(CurDAG->getMachineNode(IA64::MF, DL, MVT::Other,
                                                    getP0(), OutChain),
                             0);
        ReplaceUses(SDValue(N, 0), OutChain);
        CurDAG->RemoveDeadNode(N);
        return;
      }
    }
    break;
  }
  }

  SelectCode(N);
}

IA64DAGToDAGISelPass::IA64DAGToDAGISelPass(IA64TargetMachine &TM,
                                           CodeGenOptLevel OptLevel)
    : SelectionDAGISelPass(std::make_unique<IA64DAGToDAGISel>(TM, OptLevel)) {}

FunctionPass *llvm::createIA64ISelDag(IA64TargetMachine &TM,
                                      CodeGenOptLevel OptLevel) {
  return new IA64DAGToDAGISelLegacy(TM, OptLevel);
}
