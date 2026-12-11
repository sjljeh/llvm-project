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
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/SelectionDAGISel.h"
#include "llvm/CodeGen/SelectionDAGNodes.h"
#include "llvm/IR/IntrinsicsIA64.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Support/MathExtras.h"
#include <cstdint>
#include <limits>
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
    case InlineAsm::ConstraintCode::Q:
    case InlineAsm::ConstraintCode::S:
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

  bool stripSExt32(SDValue V, SDValue &Stripped, bool &DidStrip) const;
  bool stripZExt32(SDValue V, SDValue &Stripped, bool &DidStrip) const;
  bool trySelectTBit(SDNode *N, SDValue LHS, SDValue RHS, ISD::CondCode CC);
  void selectCMP(SDNode *N);
  void selectFCMP(SDNode *N);
  void selectCALL(SDNode *N, unsigned Opcode);
  bool isStackProtectorSlotMemOp(const MemSDNode *MN) const {
    const MachineFrameInfo &MFI = CurDAG->getMachineFunction().getFrameInfo();
    if (!MFI.hasStackProtectorIndex())
      return false;
    const MachineMemOperand *MMO = MN->getMemOperand();
    if (!MMO)
      return false;
    if (const auto *PSV =
            dyn_cast_or_null<FixedStackPseudoSourceValue>(MMO->getPseudoValue()))
      return PSV->getFrameIndex() == MFI.getStackProtectorIndex();
    return false;
  }

  bool selectPostIncLoad(LoadSDNode *LD);
  bool selectPostIncStore(StoreSDNode *ST);
  bool selectNonTemporalLoad(LoadSDNode *LD);
  bool selectNonTemporalStore(StoreSDNode *ST);
  bool trySelectShrpPair(SDNode *N, SDValue Op0, SDValue Op1);
  bool trySelectDisjointDep(SDNode *N, SDValue Op0, SDValue Op1, bool IsAdd);
  bool selectBitfieldAnd(SDNode *N);
  bool selectBitfieldOr(SDNode *N);
  bool selectBitfieldShift(SDNode *N);
  void selectIntDivRem(SDNode *N);
  bool selectIntrinsicWChain(SDNode *N);
  bool selectIntrinsicVoid(SDNode *N);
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

bool IA64DAGToDAGISel::stripSExt32(SDValue V, SDValue &Stripped,
                                   bool &DidStrip) const {
  if (V.getOpcode() == ISD::SIGN_EXTEND_INREG &&
      cast<VTSDNode>(V.getOperand(1))->getVT() == MVT::i32) {
    Stripped = V.getOperand(0);
    DidStrip = true;
    return true;
  }
  if (V.getOpcode() == ISD::AssertSext) {
    EVT VT = cast<VTSDNode>(V.getOperand(1))->getVT();
    if (VT == MVT::i32 || VT == MVT::i16 || VT == MVT::i8) {
      Stripped = V;
      DidStrip = false;
      return true;
    }
  }
  if (auto *CN = dyn_cast<ConstantSDNode>(V)) {
    if (isInt<32>(CN->getSExtValue())) {
      Stripped = V;
      DidStrip = false;
      return true;
    }
    return false;
  }
  if (CurDAG->ComputeNumSignBits(V) >= 33) {
    Stripped = V;
    DidStrip = false;
    return true;
  }
  return false;
}

bool IA64DAGToDAGISel::stripZExt32(SDValue V, SDValue &Stripped,
                                   bool &DidStrip) const {
  if (V.getOpcode() == ISD::AND) {
    if (auto *CN = dyn_cast<ConstantSDNode>(V.getOperand(1));
        CN && CN->getZExtValue() == 0xFFFFFFFFULL) {
      Stripped = V.getOperand(0);
      DidStrip = true;
      return true;
    }
    if (auto *CN = dyn_cast<ConstantSDNode>(V.getOperand(0));
        CN && CN->getZExtValue() == 0xFFFFFFFFULL) {
      Stripped = V.getOperand(1);
      DidStrip = true;
      return true;
    }
  }
  if (V.getOpcode() == ISD::AssertZext) {
    EVT VT = cast<VTSDNode>(V.getOperand(1))->getVT();
    if (VT == MVT::i32 || VT == MVT::i16 || VT == MVT::i8) {
      Stripped = V;
      DidStrip = false;
      return true;
    }
  }
  if (auto *CN = dyn_cast<ConstantSDNode>(V)) {
    if (isUInt<32>(CN->getZExtValue())) {
      Stripped = V;
      DidStrip = false;
      return true;
    }
    return false;
  }
  if (CurDAG->MaskedValueIsZero(V, APInt::getHighBitsSet(64, 32))) {
    Stripped = V;
    DidStrip = false;
    return true;
  }
  return false;
}

bool IA64DAGToDAGISel::trySelectTBit(SDNode *N, SDValue LHS, SDValue RHS,
                                     ISD::CondCode CC) {
  SDLoc DL(N);
  auto emitTBit = [&](SDValue Reg, unsigned Pos, bool TestNonZero) -> bool {
    SDNode *TBit = CurDAG->getMachineNode(IA64::TBIT_Z, DL, MVT::i1, MVT::i1,
                                          Reg, getI64Imm(Pos, DL), getP0());
    ReplaceUses(SDValue(N, 0), SDValue(TBit, TestNonZero ? 1 : 0));
    CurDAG->RemoveDeadNode(N);
    return true;
  };

  // Sign-bit tests: (x < 0) -> tbit.nz bit 63; (x >= 0) -> tbit.z bit 63;
  // (sext32(x) < 0 / >= 0) -> tbit bit 31 (eliminating sxt4).
  auto isZeroConst = [](SDValue V) {
    auto *CN = dyn_cast<ConstantSDNode>(V);
    return CN && CN->isZero();
  };
  if ((CC == ISD::SETLT && isZeroConst(RHS)) ||
      (CC == ISD::SETGT && isZeroConst(LHS))) {
    SDValue Val = (CC == ISD::SETLT) ? LHS : RHS;
    if (Val.getOpcode() == ISD::SIGN_EXTEND_INREG &&
        cast<VTSDNode>(Val.getOperand(1))->getVT() == MVT::i32)
      return emitTBit(Val.getOperand(0), 31, /*TestNonZero=*/true);
    return emitTBit(Val, 63, /*TestNonZero=*/true);
  }
  if ((CC == ISD::SETGE && isZeroConst(RHS)) ||
      (CC == ISD::SETLE && isZeroConst(LHS))) {
    SDValue Val = (CC == ISD::SETGE) ? LHS : RHS;
    if (Val.getOpcode() == ISD::SIGN_EXTEND_INREG &&
        cast<VTSDNode>(Val.getOperand(1))->getVT() == MVT::i32)
      return emitTBit(Val.getOperand(0), 31, /*TestNonZero=*/false);
    return emitTBit(Val, 63, /*TestNonZero=*/false);
  }

  if (CC != ISD::SETEQ && CC != ISD::SETNE)
    return false;

  if (isa<ConstantSDNode>(LHS) && !isa<ConstantSDNode>(RHS))
    std::swap(LHS, RHS);
  auto *CmpCN = dyn_cast<ConstantSDNode>(RHS);
  if (!CmpCN || LHS.getOpcode() != ISD::AND)
    return false;

  SDValue AndLHS = LHS.getOperand(0);
  SDValue AndRHS = LHS.getOperand(1);
  if (isa<ConstantSDNode>(AndLHS) && !isa<ConstantSDNode>(AndRHS))
    std::swap(AndLHS, AndRHS);
  auto *MaskCN = dyn_cast<ConstantSDNode>(AndRHS);
  if (!MaskCN)
    return false;

  uint64_t Mask = MaskCN->getZExtValue();
  uint64_t CmpVal = CmpCN->getZExtValue();
  if (!isPowerOf2_64(Mask))
    return false;
  if (CmpVal != 0 && CmpVal != Mask)
    return false;

  unsigned Pos = llvm::Log2_64(Mask);
  SDValue TestReg = AndLHS;
  // Fold ((x >> k) & 1) ==/!= 0|1 directly to tbit x, k.
  if (Pos == 0 && AndLHS.getOpcode() == ISD::SRL) {
    if (auto *ShCN = dyn_cast<ConstantSDNode>(AndLHS.getOperand(1))) {
      uint64_t Sh = ShCN->getZExtValue();
      if (Sh < 64) {
        TestReg = AndLHS.getOperand(0);
        Pos = static_cast<unsigned>(Sh);
      }
    }
  }

  bool TestNonZero = (CmpVal == 0) ? (CC == ISD::SETNE) : (CC == ISD::SETEQ);
  return emitTBit(TestReg, Pos, TestNonZero);
}

void IA64DAGToDAGISel::selectCMP(SDNode *N) {
  SDLoc DL(N);
  SDValue LHS = N->getOperand(0);
  SDValue RHS = N->getOperand(1);
  auto CC = static_cast<ISD::CondCode>(
      cast<ConstantSDNode>(N->getOperand(2))->getZExtValue());

  if (trySelectTBit(N, LHS, RHS, CC))
    return;

  // Detect 32-bit comparisons and strip redundant sxt4 / zxt4 via cmp4.*.
  // Also emit cmp4.* whenever both operands are known 32-bit signed/unsigned
  // values (e.g. zextload/sextload i32/i16/i8, AssertSext/AssertZext, or
  // masked 32-bit arithmetic) and at least one is non-constant.
  bool UseCmp4 = false;
  auto fitsSimm8For32 = [](SDValue V) {
    auto *CN = dyn_cast<ConstantSDNode>(V);
    if (!CN)
      return false;
    int64_t Val64 = CN->getSExtValue();
    int64_t Val32 = static_cast<int32_t>(CN->getZExtValue());
    return !isInt<8>(Val64) && isInt<8>(Val32);
  };
  auto hasNonConstOperand = [](SDValue A, SDValue B) {
    return !isa<ConstantSDNode>(A) || !isa<ConstantSDNode>(B);
  };
  if (CC == ISD::SETEQ || CC == ISD::SETNE) {
    SDValue SL, SR;
    bool DidL = false, DidR = false;
    if (stripSExt32(LHS, SL, DidL) && stripSExt32(RHS, SR, DidR) &&
        (DidL || DidR || fitsSimm8For32(LHS) || fitsSimm8For32(RHS) ||
         hasNonConstOperand(SL, SR))) {
      LHS = SL;
      RHS = SR;
      UseCmp4 = true;
    } else if (stripZExt32(LHS, SL, DidL) && stripZExt32(RHS, SR, DidR) &&
               (DidL || DidR || fitsSimm8For32(LHS) || fitsSimm8For32(RHS) ||
                hasNonConstOperand(SL, SR))) {
      LHS = SL;
      RHS = SR;
      UseCmp4 = true;
    }
  } else if (CC == ISD::SETLT || CC == ISD::SETGE || CC == ISD::SETGT ||
             CC == ISD::SETLE) {
    SDValue SL, SR;
    bool DidL = false, DidR = false;
    if (stripSExt32(LHS, SL, DidL) && stripSExt32(RHS, SR, DidR) &&
        (DidL || DidR || hasNonConstOperand(SL, SR))) {
      LHS = SL;
      RHS = SR;
      UseCmp4 = true;
    }
  } else if (CC == ISD::SETULT || CC == ISD::SETUGE || CC == ISD::SETUGT ||
             CC == ISD::SETULE) {
    SDValue SL, SR;
    bool DidL = false, DidR = false;
    if (stripZExt32(LHS, SL, DidL) && stripZExt32(RHS, SR, DidR) &&
        (DidL || DidR || fitsSimm8For32(LHS) || fitsSimm8For32(RHS) ||
         hasNonConstOperand(SL, SR))) {
      LHS = SL;
      RHS = SR;
      UseCmp4 = true;
    }
  }

  unsigned RegOpc = UseCmp4 ? IA64::CMP4_EQ : IA64::CMP_EQ;
  unsigned ImmOpc = UseCmp4 ? IA64::CMP4_EQ_IMM : IA64::CMP_EQ_IMM;
  unsigned ResIdx = 0; // 0 = p1 (true), 1 = p2 (complement)
  bool Commutative = false;

  switch (CC) {
  case ISD::SETEQ:
    RegOpc = UseCmp4 ? IA64::CMP4_EQ : IA64::CMP_EQ;
    ImmOpc = UseCmp4 ? IA64::CMP4_EQ_IMM : IA64::CMP_EQ_IMM;
    ResIdx = 0;
    Commutative = true;
    break;
  case ISD::SETNE:
    RegOpc = UseCmp4 ? IA64::CMP4_EQ : IA64::CMP_EQ;
    ImmOpc = UseCmp4 ? IA64::CMP4_EQ_IMM : IA64::CMP_EQ_IMM;
    ResIdx = 1;
    Commutative = true;
    break;
  case ISD::SETLT:
    RegOpc = UseCmp4 ? IA64::CMP4_LT : IA64::CMP_LT;
    ImmOpc = UseCmp4 ? IA64::CMP4_LT_IMM : IA64::CMP_LT_IMM;
    ResIdx = 0;
    break;
  case ISD::SETGE:
    RegOpc = UseCmp4 ? IA64::CMP4_LT : IA64::CMP_LT;
    ImmOpc = UseCmp4 ? IA64::CMP4_LT_IMM : IA64::CMP_LT_IMM;
    ResIdx = 1;
    break;
  case ISD::SETGT:
    std::swap(LHS, RHS);
    RegOpc = UseCmp4 ? IA64::CMP4_LT : IA64::CMP_LT;
    ImmOpc = UseCmp4 ? IA64::CMP4_LT_IMM : IA64::CMP_LT_IMM;
    ResIdx = 0;
    break;
  case ISD::SETLE:
    std::swap(LHS, RHS);
    RegOpc = UseCmp4 ? IA64::CMP4_LT : IA64::CMP_LT;
    ImmOpc = UseCmp4 ? IA64::CMP4_LT_IMM : IA64::CMP_LT_IMM;
    ResIdx = 1;
    break;
  case ISD::SETULT:
    RegOpc = UseCmp4 ? IA64::CMP4_LTU : IA64::CMP_LTU;
    ImmOpc = UseCmp4 ? IA64::CMP4_LTU_IMM : IA64::CMP_LTU_IMM;
    ResIdx = 0;
    break;
  case ISD::SETUGE:
    RegOpc = UseCmp4 ? IA64::CMP4_LTU : IA64::CMP_LTU;
    ImmOpc = UseCmp4 ? IA64::CMP4_LTU_IMM : IA64::CMP_LTU_IMM;
    ResIdx = 1;
    break;
  case ISD::SETUGT:
    std::swap(LHS, RHS);
    RegOpc = UseCmp4 ? IA64::CMP4_LTU : IA64::CMP_LTU;
    ImmOpc = UseCmp4 ? IA64::CMP4_LTU_IMM : IA64::CMP_LTU_IMM;
    ResIdx = 0;
    break;
  case ISD::SETULE:
    std::swap(LHS, RHS);
    RegOpc = UseCmp4 ? IA64::CMP4_LTU : IA64::CMP_LTU;
    ImmOpc = UseCmp4 ? IA64::CMP4_LTU_IMM : IA64::CMP_LTU_IMM;
    ResIdx = 1;
    break;
  default:
    llvm_unreachable("Unexpected integer condition code in IA64ISD::CMP");
  }

  auto getCmpImm = [&](const ConstantSDNode *CN) -> int64_t {
    return UseCmp4 ? static_cast<int64_t>(static_cast<int32_t>(CN->getZExtValue()))
                   : CN->getSExtValue();
  };

  // Format A8 takes an 8-bit sign-extended immediate as the first operand.
  if (Commutative && !isa<ConstantSDNode>(LHS) && isa<ConstantSDNode>(RHS)) {
    if (isInt<8>(getCmpImm(cast<ConstantSDNode>(RHS))))
      std::swap(LHS, RHS);
  }

  SDNode *Cmp = nullptr;
  if (auto *CN = dyn_cast<ConstantSDNode>(LHS)) {
    int64_t Imm = getCmpImm(CN);
    if (isInt<8>(Imm)) {
      Cmp = CurDAG->getMachineNode(ImmOpc, DL, MVT::i1, MVT::i1,
                                   getI64Imm(Imm, DL), RHS, getP0());
    }
  } else if (!Commutative) {
    if (auto *RCN = dyn_cast<ConstantSDNode>(RHS)) {
      // Intel SDM Vol. 3 Table 2-16: Format A8 compares imm8 against r3.
      // Rewrite `(LHS < R)` as `!((R - 1) < LHS)` (flipping p1/p2 via
      // `ResIdx ^= 1`) whenever `R - 1` does not underflow and fits in the
      // sign-extended imm8 range for the active comparison width.
      if (RegOpc == IA64::CMP_LT || RegOpc == IA64::CMP4_LT) {
        int64_t RImm = getCmpImm(RCN);
        int64_t MinSigned = UseCmp4 ? static_cast<int64_t>(
                                          std::numeric_limits<int32_t>::min())
                                    : std::numeric_limits<int64_t>::min();
        // Preserve `cmp.lt rX, r0` when R == 0 (hardwired r0 is zero-cost and
        // enables Format A7 parallel-compare-against-zero folding).
        if (RImm != 0 && RImm != MinSigned && isInt<8>(RImm - 1)) {
          Cmp = CurDAG->getMachineNode(ImmOpc, DL, MVT::i1, MVT::i1,
                                       getI64Imm(RImm - 1, DL), LHS, getP0());
          ResIdx ^= 1U;
        }
      } else if (RegOpc == IA64::CMP_LTU || RegOpc == IA64::CMP4_LTU) {
        uint64_t RU =
            UseCmp4
                ? static_cast<uint64_t>(
                      static_cast<uint32_t>(RCN->getZExtValue()))
                : RCN->getZExtValue();
        if (RU != 0) {
          uint64_t Rm1 = RU - 1;
          int64_t Adj = UseCmp4
                            ? static_cast<int64_t>(static_cast<int32_t>(Rm1))
                            : static_cast<int64_t>(Rm1);
          if (isInt<8>(Adj)) {
            Cmp = CurDAG->getMachineNode(ImmOpc, DL, MVT::i1, MVT::i1,
                                         getI64Imm(Adj, DL), LHS, getP0());
            ResIdx ^= 1U;
          }
        }
      }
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

bool IA64DAGToDAGISel::selectPostIncLoad(LoadSDNode *LD) {
  if (LD->getAddressingMode() != ISD::POST_INC)
    return false;

  SDLoc DL(LD);
  EVT ValVT = LD->getValueType(0);
  EVT MemVT = LD->getMemoryVT();
  SDValue Base = LD->getBasePtr();
  SDValue Offset = LD->getOffset();
  SDValue Chain = LD->getChain();

  bool IsImm9 = false;
  int64_t Imm9 = 0;
  if (auto *CN = dyn_cast<ConstantSDNode>(Offset)) {
    int64_t Val = CN->getSExtValue();
    if (isInt<9>(Val)) {
      IsImm9 = true;
      Imm9 = Val;
    }
  }

  const bool IsNTA = LD->isNonTemporal();
  unsigned LoadOpc = 0;
  unsigned SExtOpc = 0;
  if (ValVT == MVT::i64) {
    if (MemVT == MVT::i8) {
      LoadOpc = IsImm9 ? (IsNTA ? IA64::LD1_NTA_IMM : IA64::LD1_IMM)
                       : (IsNTA ? IA64::LD1_NTA_REG : IA64::LD1_REG);
      SExtOpc = IA64::SXT1;
    } else if (MemVT == MVT::i16) {
      LoadOpc = IsImm9 ? (IsNTA ? IA64::LD2_NTA_IMM : IA64::LD2_IMM)
                       : (IsNTA ? IA64::LD2_NTA_REG : IA64::LD2_REG);
      SExtOpc = IA64::SXT2;
    } else if (MemVT == MVT::i32) {
      LoadOpc = IsImm9 ? (IsNTA ? IA64::LD4_NTA_IMM : IA64::LD4_IMM)
                       : (IsNTA ? IA64::LD4_NTA_REG : IA64::LD4_REG);
      SExtOpc = IA64::SXT4;
    } else if (MemVT == MVT::i64) {
      LoadOpc = IsImm9 ? (IsNTA ? IA64::LD8_NTA_IMM : IA64::LD8_IMM)
                       : (IsNTA ? IA64::LD8_NTA_REG : IA64::LD8_REG);
    }
  } else if (ValVT.isFloatingPoint()) {
    if (MemVT == MVT::f32)
      LoadOpc = IsImm9 ? (IsNTA ? IA64::LDFS_NTA_IMM : IA64::LDFS_IMM)
                       : (IsNTA ? IA64::LDFS_NTA_REG : IA64::LDFS_REG);
    else if (MemVT == MVT::f64)
      LoadOpc = IsImm9 ? (IsNTA ? IA64::LDFD_NTA_IMM : IA64::LDFD_IMM)
                       : (IsNTA ? IA64::LDFD_NTA_REG : IA64::LDFD_REG);
    else if (MemVT == MVT::f80)
      LoadOpc = IsImm9 ? (IsNTA ? IA64::LDFE_NTA_IMM : IA64::LDFE_IMM)
                       : (IsNTA ? IA64::LDFE_NTA_REG : IA64::LDFE_REG);
  }
  if (LoadOpc == 0)
    return false;

  SDValue IncOp = IsImm9 ? getI64Imm(Imm9, DL) : Offset;
  SDValue Ops[] = {Base, IncOp, getP0(), Chain};
  SDNode *LoadNode = CurDAG->getMachineNode(
      LoadOpc, DL, CurDAG->getVTList(ValVT, MVT::i64, MVT::Other), Ops);
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(LoadNode), {LD->getMemOperand()});

  SDValue Val(LoadNode, 0);
  if (ValVT == MVT::i64 && LD->getExtensionType() == ISD::SEXTLOAD &&
      SExtOpc != 0)
    Val = SDValue(CurDAG->getMachineNode(SExtOpc, DL, MVT::i64, Val, getP0()),
                  0);

  ReplaceUses(SDValue(LD, 0), Val);
  ReplaceUses(SDValue(LD, 1), SDValue(LoadNode, 1));
  ReplaceUses(SDValue(LD, 2), SDValue(LoadNode, 2));
  CurDAG->RemoveDeadNode(LD);
  return true;
}

bool IA64DAGToDAGISel::selectPostIncStore(StoreSDNode *ST) {
  if (ST->getAddressingMode() != ISD::POST_INC)
    return false;

  SDLoc DL(ST);
  EVT ValVT = ST->getValue().getValueType();
  EVT MemVT = ST->getMemoryVT();
  auto *CN = dyn_cast<ConstantSDNode>(ST->getOffset());
  if (!CN || !isInt<9>(CN->getSExtValue()))
    return false;
  int64_t Imm9 = CN->getSExtValue();

  const bool IsNTA = ST->isNonTemporal();
  unsigned StoreOpc = 0;
  if (ValVT == MVT::i64) {
    if (MemVT == MVT::i8)
      StoreOpc = IsNTA ? IA64::ST1_NTA_IMM : IA64::ST1_IMM;
    else if (MemVT == MVT::i16)
      StoreOpc = IsNTA ? IA64::ST2_NTA_IMM : IA64::ST2_IMM;
    else if (MemVT == MVT::i32)
      StoreOpc = IsNTA ? IA64::ST4_NTA_IMM : IA64::ST4_IMM;
    else if (MemVT == MVT::i64)
      StoreOpc = IsNTA ? IA64::ST8_NTA_IMM : IA64::ST8_IMM;
  } else if (!ST->isTruncatingStore() && ValVT.isFloatingPoint()) {
    if (MemVT == MVT::f32)
      StoreOpc = IsNTA ? IA64::STFS_NTA_IMM : IA64::STFS_IMM;
    else if (MemVT == MVT::f64)
      StoreOpc = IsNTA ? IA64::STFD_NTA_IMM : IA64::STFD_IMM;
    else if (MemVT == MVT::f80)
      StoreOpc = IsNTA ? IA64::STFE_NTA_IMM : IA64::STFE_IMM;
  }
  if (StoreOpc == 0)
    return false;

  SDValue Ops[] = {ST->getBasePtr(), ST->getValue(), getI64Imm(Imm9, DL),
                   getP0(), ST->getChain()};
  SDNode *StoreNode = CurDAG->getMachineNode(
      StoreOpc, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(StoreNode), {ST->getMemOperand()});

  ReplaceUses(SDValue(ST, 0), SDValue(StoreNode, 0));
  ReplaceUses(SDValue(ST, 1), SDValue(StoreNode, 1));
  CurDAG->RemoveDeadNode(ST);
  return true;
}

bool IA64DAGToDAGISel::selectNonTemporalLoad(LoadSDNode *LD) {
  if (!LD->isNonTemporal() || LD->isIndexed() || LD->isVolatile() ||
      isAcquireOrStronger(LD->getSuccessOrdering()))
    return false;

  SDLoc DL(LD);
  EVT ValVT = LD->getValueType(0);
  EVT MemVT = LD->getMemoryVT();
  unsigned LoadOpc = 0;
  unsigned SExtOpc = 0;
  if (ValVT == MVT::i64) {
    if (MemVT == MVT::i1 && LD->getExtensionType() == ISD::EXTLOAD) {
      LoadOpc = IA64::LD1_NTA;
    } else if (MemVT == MVT::i8) {
      LoadOpc = IA64::LD1_NTA;
      SExtOpc = IA64::SXT1;
    } else if (MemVT == MVT::i16) {
      LoadOpc = IA64::LD2_NTA;
      SExtOpc = IA64::SXT2;
    } else if (MemVT == MVT::i32) {
      LoadOpc = IA64::LD4_NTA;
      SExtOpc = IA64::SXT4;
    } else if (MemVT == MVT::i64) {
      LoadOpc = IA64::LD8_NTA;
    }
  } else if (ValVT.isFloatingPoint()) {
    if (MemVT == MVT::f32)
      LoadOpc = IA64::LDFS_NTA;
    else if (MemVT == MVT::f64)
      LoadOpc = IA64::LDFD_NTA;
    else if (MemVT == MVT::f80)
      LoadOpc = IA64::LDFE_NTA;
  }
  if (LoadOpc == 0)
    return false;

  SDValue Ops[] = {LD->getBasePtr(), getP0(), LD->getChain()};
  SDNode *LoadNode = CurDAG->getMachineNode(
      LoadOpc, DL, CurDAG->getVTList(ValVT, MVT::Other), Ops);
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(LoadNode), {LD->getMemOperand()});
  SDValue Val(LoadNode, 0);
  if (ValVT == MVT::i64 && LD->getExtensionType() == ISD::SEXTLOAD &&
      SExtOpc != 0)
    Val = SDValue(CurDAG->getMachineNode(SExtOpc, DL, MVT::i64, Val, getP0()),
                  0);
  ReplaceUses(SDValue(LD, 0), Val);
  ReplaceUses(SDValue(LD, 1), SDValue(LoadNode, 1));
  CurDAG->RemoveDeadNode(LD);
  return true;
}

bool IA64DAGToDAGISel::selectNonTemporalStore(StoreSDNode *ST) {
  if (!ST->isNonTemporal() || ST->isIndexed() || ST->isVolatile() ||
      isReleaseOrStronger(ST->getSuccessOrdering()))
    return false;

  SDLoc DL(ST);
  EVT ValVT = ST->getValue().getValueType();
  EVT MemVT = ST->getMemoryVT();
  unsigned StoreOpc = 0;
  if (ValVT == MVT::i64) {
    if (MemVT == MVT::i8)
      StoreOpc = IA64::ST1_NTA;
    else if (MemVT == MVT::i16)
      StoreOpc = IA64::ST2_NTA;
    else if (MemVT == MVT::i32)
      StoreOpc = IA64::ST4_NTA;
    else if (MemVT == MVT::i64)
      StoreOpc = IA64::ST8_NTA;
  } else if (!ST->isTruncatingStore() && ValVT.isFloatingPoint()) {
    if (MemVT == MVT::f32)
      StoreOpc = IA64::STFS_NTA;
    else if (MemVT == MVT::f64)
      StoreOpc = IA64::STFD_NTA;
    else if (MemVT == MVT::f80)
      StoreOpc = IA64::STFE_NTA;
  }
  if (StoreOpc == 0)
    return false;

  SDValue Ops[] = {ST->getBasePtr(), ST->getValue(), getP0(), ST->getChain()};
  SDNode *StoreNode = CurDAG->getMachineNode(StoreOpc, DL, MVT::Other, Ops);
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(StoreNode), {ST->getMemOperand()});
  ReplaceUses(SDValue(ST, 0), SDValue(StoreNode, 0));
  CurDAG->RemoveDeadNode(ST);
  return true;
}

bool IA64DAGToDAGISel::trySelectShrpPair(SDNode *N, SDValue Op0, SDValue Op1) {
  SDLoc DL(N);
  auto matchRight = [](SDValue V, SDValue &Src, uint64_t &ShR) -> bool {
    if (V.getOpcode() == ISD::SRL) {
      auto *K = dyn_cast<ConstantSDNode>(V.getOperand(1));
      if (!K)
        return false;
      uint64_t Sh = K->getZExtValue();
      if (Sh < 1 || Sh > 63)
        return false;
      SDValue Inner = V.getOperand(0);
      if (Inner.getOpcode() == ISD::AND) {
        SDValue A = Inner.getOperand(0);
        SDValue B = Inner.getOperand(1);
        if (isa<ConstantSDNode>(A) && !isa<ConstantSDNode>(B))
          std::swap(A, B);
        if (auto *M = dyn_cast<ConstantSDNode>(B);
            M && (M->getZExtValue() & (~0ULL << Sh)) == (~0ULL << Sh))
          Inner = A;
      }
      Src = Inner;
      ShR = Sh;
      return true;
    }
    if (V.getOpcode() == ISD::AND) {
      SDValue A = V.getOperand(0);
      SDValue B = V.getOperand(1);
      if (isa<ConstantSDNode>(A) && !isa<ConstantSDNode>(B))
        std::swap(A, B);
      auto *MaskCN = dyn_cast<ConstantSDNode>(B);
      if (!MaskCN || (A.getOpcode() != ISD::SRL && A.getOpcode() != ISD::SRA))
        return false;
      auto *K = dyn_cast<ConstantSDNode>(A.getOperand(1));
      if (!K)
        return false;
      uint64_t Sh = K->getZExtValue();
      if (Sh < 1 || Sh > 63)
        return false;
      uint64_t LowMask = (1ULL << (64 - Sh)) - 1;
      if (MaskCN->getZExtValue() != LowMask)
        return false;
      Src = A.getOperand(0);
      ShR = Sh;
      return true;
    }
    return false;
  };

  auto matchLeft = [](SDValue V, SDValue &Src, uint64_t &ShL) -> bool {
    if (V.getOpcode() == ISD::SHL) {
      auto *K = dyn_cast<ConstantSDNode>(V.getOperand(1));
      if (!K)
        return false;
      uint64_t Sh = K->getZExtValue();
      if (Sh < 1 || Sh > 63)
        return false;
      SDValue Inner = V.getOperand(0);
      if (Inner.getOpcode() == ISD::AND) {
        SDValue A = Inner.getOperand(0);
        SDValue B = Inner.getOperand(1);
        if (isa<ConstantSDNode>(A) && !isa<ConstantSDNode>(B))
          std::swap(A, B);
        uint64_t LowMask = (1ULL << (64 - Sh)) - 1;
        if (auto *M = dyn_cast<ConstantSDNode>(B);
            M && (M->getZExtValue() & LowMask) == LowMask)
          Inner = A;
      }
      Src = Inner;
      ShL = Sh;
      return true;
    }
    if (V.getOpcode() == ISD::AND) {
      SDValue A = V.getOperand(0);
      SDValue B = V.getOperand(1);
      if (isa<ConstantSDNode>(A) && !isa<ConstantSDNode>(B))
        std::swap(A, B);
      auto *MaskCN = dyn_cast<ConstantSDNode>(B);
      if (!MaskCN || A.getOpcode() != ISD::SHL)
        return false;
      auto *K = dyn_cast<ConstantSDNode>(A.getOperand(1));
      if (!K)
        return false;
      uint64_t Sh = K->getZExtValue();
      if (Sh < 1 || Sh > 63)
        return false;
      if (MaskCN->getZExtValue() != (~0ULL << Sh))
        return false;
      Src = A.getOperand(0);
      ShL = Sh;
      return true;
    }
    return false;
  };

  auto matchPair = [&](SDValue A, SDValue B) -> bool {
    SDValue LoSrc, HiSrc;
    uint64_t ShR = 0, ShL = 0;
    if (matchRight(A, LoSrc, ShR) && matchLeft(B, HiSrc, ShL) &&
        ShR + ShL == 64) {
      CurDAG->SelectNodeTo(N, IA64::SHRP, MVT::i64,
                           {HiSrc, LoSrc, getI64Imm(ShR, DL), getP0()});
      return true;
    }
    // 32-bit word packing into 64-bit GR:
    //   (or/xor/add (shl Hi, 32), Lo32) -> mix4.r Hi, LoRaw
    // where Lo32 has upper 32 bits known zero.
    if (matchLeft(B, HiSrc, ShL) && ShL == 32) {
      SDValue LoRaw;
      if (A.getOpcode() == ISD::AND) {
        SDValue X = A.getOperand(0);
        SDValue Y = A.getOperand(1);
        if (isa<ConstantSDNode>(X) && !isa<ConstantSDNode>(Y))
          std::swap(X, Y);
        if (auto *M = dyn_cast<ConstantSDNode>(Y);
            M && M->getZExtValue() == 0xFFFFFFFFULL)
          LoRaw = X;
      }
      if (!LoRaw && CurDAG->MaskedValueIsZero(A, APInt(64, 0xFFFFFFFF00000000ULL)))
        LoRaw = A;
      if (LoRaw) {
        CurDAG->SelectNodeTo(N, IA64::MIX4_R, MVT::i64,
                             {HiSrc, LoRaw, getP0()});
        return true;
      }
    }
    return false;
  };
  return matchPair(Op0, Op1) || matchPair(Op1, Op0);
}

bool IA64DAGToDAGISel::selectBitfieldAnd(SDNode *N) {
  SDLoc DL(N);
  SDValue LHS = N->getOperand(0);
  SDValue RHS = N->getOperand(1);
  if (isa<ConstantSDNode>(LHS) && !isa<ConstantSDNode>(RHS))
    std::swap(LHS, RHS);
  auto *MaskCN = dyn_cast<ConstantSDNode>(RHS);
  if (!MaskCN)
    return false;

  uint64_t Mask = MaskCN->getZExtValue();
  // (and (srl X, pos), (1 << len) - 1) -> extr.u X, pos, len
  if (LHS.getOpcode() == ISD::SRL && isMask_64(Mask)) {
    if (auto *ShCN = dyn_cast<ConstantSDNode>(LHS.getOperand(1))) {
      unsigned Pos = static_cast<unsigned>(ShCN->getZExtValue());
      unsigned Len = static_cast<unsigned>(llvm::popcount(Mask));
      if (Pos < 64 && Len >= 1 && Pos + Len <= 64) {
        CurDAG->SelectNodeTo(N, IA64::EXTR_U, MVT::i64,
                             {LHS.getOperand(0), getI64Imm(Pos, DL),
                              getI64Imm(Len, DL), getP0()});
        return true;
      }
    }
  }
  // (and (shl X, pos), ((1 << len) - 1) << pos) -> dep.z X, pos, len
  if (LHS.getOpcode() == ISD::SHL && Mask != 0 && isShiftedMask_64(Mask)) {
    if (auto *ShCN = dyn_cast<ConstantSDNode>(LHS.getOperand(1))) {
      unsigned Pos = static_cast<unsigned>(ShCN->getZExtValue());
      unsigned MaskPos = static_cast<unsigned>(llvm::countr_zero(Mask));
      unsigned Len = static_cast<unsigned>(llvm::popcount(Mask));
      if (Pos == MaskPos && Pos < 64 && Len >= 1 && Pos + Len <= 64) {
        CurDAG->SelectNodeTo(N, IA64::DEP_Z, MVT::i64,
                             {LHS.getOperand(0), getI64Imm(Pos, DL),
                              getI64Imm(Len, DL), getP0()});
        return true;
      }
    }
  }

  // Zero-extended 32-bit funnel shift / rotate:
  //   (and (or/xor/add (shl Hi, ShL), (srl Lo32, ShR)), 0xffffffff)
  //   with ShL + ShR == 32 -> mix4.r Pair = Hi, LoRaw ;; extr.u Pair, ShR, 32.
  if (Mask == 0xFFFFFFFFULL &&
      (LHS.getOpcode() == ISD::OR || LHS.getOpcode() == ISD::XOR ||
       LHS.getOpcode() == ISD::ADD)) {
    auto tryMatchZExt32Funnel = [&](SDValue A, SDValue B) -> bool {
      if (A.getOpcode() != ISD::SHL || B.getOpcode() != ISD::SRL)
        return false;
      auto *ShLCN = dyn_cast<ConstantSDNode>(A.getOperand(1));
      auto *ShRCN = dyn_cast<ConstantSDNode>(B.getOperand(1));
      if (!ShLCN || !ShRCN)
        return false;
      uint64_t ShL = ShLCN->getZExtValue();
      uint64_t ShR = ShRCN->getZExtValue();
      if (ShL < 1 || ShL > 31 || ShR < 1 || ShR > 31 || ShL + ShR != 32)
        return false;
      SDValue LoVal = B.getOperand(0);
      SDValue LoRaw;
      if (LoVal.getOpcode() == ISD::AND) {
        SDValue X = LoVal.getOperand(0);
        SDValue Y = LoVal.getOperand(1);
        if (isa<ConstantSDNode>(X) && !isa<ConstantSDNode>(Y))
          std::swap(X, Y);
        if (auto *M = dyn_cast<ConstantSDNode>(Y);
            M && M->getZExtValue() == 0xFFFFFFFFULL)
          LoRaw = X;
      }
      if (!LoRaw &&
          CurDAG->MaskedValueIsZero(LoVal, APInt(64, 0xFFFFFFFF00000000ULL)))
        LoRaw = LoVal;
      if (!LoRaw)
        return false;
      SDValue HiVal = A.getOperand(0);
      SDNode *Pair = CurDAG->getMachineNode(IA64::MIX4_R, DL, MVT::i64,
                                            {HiVal, LoRaw, getP0()});
      CurDAG->SelectNodeTo(N, IA64::EXTR_U, MVT::i64,
                           {SDValue(Pair, 0), getI64Imm(ShR, DL),
                            getI64Imm(32, DL), getP0()});
      return true;
    };
    if (tryMatchZExt32Funnel(LHS.getOperand(0), LHS.getOperand(1)) ||
        tryMatchZExt32Funnel(LHS.getOperand(1), LHS.getOperand(0)))
      return true;
  }

  // Skip masks already handled by 1-cycle A-unit and imm8 or zxt1/2/4.
  if (isInt<8>(MaskCN->getSExtValue()) || Mask == 0xFFULL ||
      Mask == 0xFFFFULL || Mask == 0xFFFFFFFFULL)
    return false;

  // Arbitrary low-bit mask (1 << len) - 1 -> extr.u X, 0, len (1 I-op).
  if (Mask != 0 && Mask != ~0ULL && isMask_64(Mask)) {
    unsigned Len = static_cast<unsigned>(llvm::popcount(Mask));
    CurDAG->SelectNodeTo(N, IA64::EXTR_U, MVT::i64,
                         {LHS, getI64Imm(0, DL), getI64Imm(Len, DL), getP0()});
    return true;
  }

  // Clear contiguous bitfield ~(Mask << pos) -> dep 0, X, pos, len (1 I-op).
  uint64_t InvMask = ~Mask;
  if (InvMask != 0 && InvMask != ~0ULL && isShiftedMask_64(InvMask)) {
    unsigned Pos = static_cast<unsigned>(llvm::countr_zero(InvMask));
    unsigned Len = static_cast<unsigned>(llvm::popcount(InvMask));
    if (Pos < 64 && Len >= 1 && Pos + Len <= 64) {
      CurDAG->SelectNodeTo(N, IA64::DEP_IMM1, MVT::i64,
                           {getI64Imm(0, DL), LHS, getI64Imm(Pos, DL),
                            getI64Imm(Len, DL), getP0()});
      return true;
    }
  }
  return false;
}

bool IA64DAGToDAGISel::trySelectDisjointDep(SDNode *N, SDValue Op0, SDValue Op1,
                                            bool IsAdd) {
  SDLoc DL(N);
  auto matchDep = [&](SDValue Base, SDValue InsPart) -> bool {
    // Only fold when InsPart has a single use so we eliminate the shift/mask
    // instead of keeping it live for another consumer.
    if (!InsPart.hasOneUse())
      return false;

    SDValue Src;
    unsigned Pos = 0;
    unsigned Len = 0;
    uint64_t FieldMask = 0;

    if (InsPart.getOpcode() == ISD::AND) {
      SDValue A = InsPart.getOperand(0);
      SDValue B = InsPart.getOperand(1);
      if (isa<ConstantSDNode>(A) && !isa<ConstantSDNode>(B))
        std::swap(A, B);
      auto *MaskCN = dyn_cast<ConstantSDNode>(B);
      if (!MaskCN)
        return false;
      uint64_t Mask = MaskCN->getZExtValue();
      if (Mask == 0 || !isShiftedMask_64(Mask))
        return false;
      unsigned MPos = static_cast<unsigned>(llvm::countr_zero(Mask));
      unsigned MLen = static_cast<unsigned>(llvm::popcount(Mask));
      if (MLen < 1 || MLen > 16 || MPos >= 64 || MPos + MLen > 64)
        return false;
      if (A.getOpcode() == ISD::SHL && MPos >= 1) {
        auto *Sh = dyn_cast<ConstantSDNode>(A.getOperand(1));
        if (!Sh || Sh->getZExtValue() != MPos)
          return false;
        Src = A.getOperand(0);
        Pos = MPos;
        Len = MLen;
        FieldMask = Mask;
      } else if (MPos == 0 && !IsAdd) {
        Src = A;
        Pos = 0;
        Len = MLen;
        FieldMask = Mask;
      } else {
        return false;
      }
    } else if (InsPart.getOpcode() == ISD::SHL) {
      auto *Sh = dyn_cast<ConstantSDNode>(InsPart.getOperand(1));
      if (!Sh)
        return false;
      uint64_t ShVal = Sh->getZExtValue();
      if (ShVal < 1 || ShVal >= 64)
        return false;
      Pos = static_cast<unsigned>(ShVal);
      // On ISD::ADD with shift 1..4, keep 1-cycle A-unit `shladd`.
      if (IsAdd && Pos <= 4)
        return false;
      SDValue Inner = InsPart.getOperand(0);
      if (Inner.getOpcode() == ISD::AND) {
        SDValue A = Inner.getOperand(0);
        SDValue B = Inner.getOperand(1);
        if (isa<ConstantSDNode>(A) && !isa<ConstantSDNode>(B))
          std::swap(A, B);
        if (auto *MaskCN = dyn_cast<ConstantSDNode>(B)) {
          uint64_t Mask = MaskCN->getZExtValue();
          if (Mask != 0 && isMask_64(Mask)) {
            unsigned MLen = static_cast<unsigned>(llvm::popcount(Mask));
            if (MLen >= 1 && MLen <= 16 && Pos + MLen <= 64) {
              Src = A;
              Len = MLen;
              FieldMask = Mask << Pos;
            }
          }
        }
      }
      if (!Src && Pos >= 48) {
        Len = 64 - Pos;
        Src = Inner;
        uint64_t LowMask = maskTrailingOnes<uint64_t>(Len);
        if (Inner.getOpcode() == ISD::AND) {
          SDValue A = Inner.getOperand(0);
          SDValue B = Inner.getOperand(1);
          if (isa<ConstantSDNode>(A) && !isa<ConstantSDNode>(B))
            std::swap(A, B);
          if (auto *MaskCN = dyn_cast<ConstantSDNode>(B);
              MaskCN && (MaskCN->getZExtValue() & LowMask) == LowMask)
            Src = A;
        }
        FieldMask = (~0ULL << Pos);
      }
      if (!Src) {
        KnownBits KB = CurDAG->computeKnownBits(Inner);
        unsigned ActiveBits = 64 - KB.countMinLeadingZeros();
        if (ActiveBits >= 1 && ActiveBits <= 16 && Pos + ActiveBits <= 64) {
          Src = Inner;
          Len = ActiveBits;
          FieldMask = maskTrailingOnes<uint64_t>(Len) << Pos;
        }
      }
    } else {
      return false;
    }

    if (!Src || Len < 1 || Len > 16 || Pos >= 64 || Pos + Len > 64)
      return false;
    if (IsAdd && Pos <= 4)
      return false;

    if (!CurDAG->MaskedValueIsZero(Base, APInt(64, FieldMask)))
      return false;

    CurDAG->SelectNodeTo(N, IA64::DEP, MVT::i64,
                         {Src, Base, getI64Imm(Pos, DL), getI64Imm(Len, DL),
                          getP0()});
    return true;
  };
  return matchDep(Op0, Op1) || matchDep(Op1, Op0);
}

bool IA64DAGToDAGISel::selectBitfieldOr(SDNode *N) {
  SDLoc DL(N);
  SDValue Op0 = N->getOperand(0);
  SDValue Op1 = N->getOperand(1);

  // Funnel shift / rotate: (or (srl Lo, k), (shl Hi, 64 - k)) -> shrp Hi, Lo, k.
  if (trySelectShrpPair(N, Op0, Op1))
    return true;

  // Bitfield insert (dep r1 = r2, r3, pos6, len4; len in 1..16):
  //   (or (and Dst, ~(Mask << pos)), (shl (and Src, Mask), pos))
  auto tryMatchDep = [&](SDValue ClrPart, SDValue InsPart) -> bool {
    if (ClrPart.getOpcode() != ISD::AND)
      return false;
    SDValue Dst = ClrPart.getOperand(0);
    SDValue ClrMaskV = ClrPart.getOperand(1);
    if (isa<ConstantSDNode>(Dst) && !isa<ConstantSDNode>(ClrMaskV))
      std::swap(Dst, ClrMaskV);
    auto *ClrCN = dyn_cast<ConstantSDNode>(ClrMaskV);
    if (!ClrCN)
      return false;

    uint64_t FieldMask = ~ClrCN->getZExtValue();
    if (FieldMask == 0 || !isShiftedMask_64(FieldMask))
      return false;
    unsigned Pos = static_cast<unsigned>(llvm::countr_zero(FieldMask));
    unsigned Len = static_cast<unsigned>(llvm::popcount(FieldMask));
    if (Len < 1 || Len > 16 || Pos >= 64 || Pos + Len > 64)
      return false;
    uint64_t LowMask = (1ULL << Len) - 1;

    SDValue Src;
    if (Pos == 0) {
      if (InsPart.getOpcode() == ISD::AND) {
        if (auto *M = dyn_cast<ConstantSDNode>(InsPart.getOperand(1));
            M && M->getZExtValue() == LowMask)
          Src = InsPart.getOperand(0);
        else if (auto *M = dyn_cast<ConstantSDNode>(InsPart.getOperand(0));
                 M && M->getZExtValue() == LowMask)
          Src = InsPart.getOperand(1);
      } else if (CurDAG->MaskedValueIsZero(InsPart, APInt(64, ~LowMask))) {
        Src = InsPart;
      }
    } else {
      // Case 1: (and (shl X, Pos), FieldMask)
      if (InsPart.getOpcode() == ISD::AND) {
        SDValue A = InsPart.getOperand(0);
        SDValue B = InsPart.getOperand(1);
        if (isa<ConstantSDNode>(A) && !isa<ConstantSDNode>(B))
          std::swap(A, B);
        if (auto *M = dyn_cast<ConstantSDNode>(B);
            M && M->getZExtValue() == FieldMask && A.getOpcode() == ISD::SHL) {
          if (auto *Sh = dyn_cast<ConstantSDNode>(A.getOperand(1));
              Sh && Sh->getZExtValue() == Pos)
            Src = A.getOperand(0);
        }
      }
      // Case 2: (shl (and X, LowMask), Pos) or (shl X, Pos) when high bits 0
      // or Pos + Len == 64.
      if (!Src && InsPart.getOpcode() == ISD::SHL) {
        if (auto *Sh = dyn_cast<ConstantSDNode>(InsPart.getOperand(1));
            Sh && Sh->getZExtValue() == Pos) {
          SDValue Inner = InsPart.getOperand(0);
          if (Inner.getOpcode() == ISD::AND) {
            if (auto *M = dyn_cast<ConstantSDNode>(Inner.getOperand(1));
                M && M->getZExtValue() == LowMask)
              Src = Inner.getOperand(0);
            else if (auto *M = dyn_cast<ConstantSDNode>(Inner.getOperand(0));
                     M && M->getZExtValue() == LowMask)
              Src = Inner.getOperand(1);
          } else if (Pos + Len == 64 ||
                     CurDAG->MaskedValueIsZero(Inner, APInt(64, ~LowMask))) {
            Src = Inner;
          }
        }
      }
    }
    if (!Src)
      return false;

    CurDAG->SelectNodeTo(N, IA64::DEP, MVT::i64,
                         {Src, Dst, getI64Imm(Pos, DL), getI64Imm(Len, DL),
                          getP0()});
    return true;
  };
  if (tryMatchDep(Op0, Op1) || tryMatchDep(Op1, Op0))
    return true;

  // Disjoint bitfield insertion & byte-assembly without an explicit clearing
  // mask: `(or Base, (shl Val, Pos))` -> `dep Val, Base, Pos, Len` when
  // `Base[Pos+Len-1:Pos]` is known zero (halves unaligned load combine chains).
  if (trySelectDisjointDep(N, Op0, Op1, /*IsAdd=*/false))
    return true;

  // Set contiguous bitfield: (or X, ShiftedMask) -> dep -1, X, pos, len.
  if (isa<ConstantSDNode>(Op0) && !isa<ConstantSDNode>(Op1))
    std::swap(Op0, Op1);
  if (auto *MaskCN = dyn_cast<ConstantSDNode>(Op1)) {
    if (!isInt<8>(MaskCN->getSExtValue())) {
      uint64_t Mask = MaskCN->getZExtValue();
      if (Mask != 0 && Mask != ~0ULL && isShiftedMask_64(Mask)) {
        unsigned Pos = static_cast<unsigned>(llvm::countr_zero(Mask));
        unsigned Len = static_cast<unsigned>(llvm::popcount(Mask));
        if (Pos < 64 && Len >= 1 && Pos + Len <= 64) {
          CurDAG->SelectNodeTo(N, IA64::DEP_IMM1, MVT::i64,
                               {getI64Imm(-1, DL), Op0, getI64Imm(Pos, DL),
                                getI64Imm(Len, DL), getP0()});
          return true;
        }
      }
    }
  }
  return false;
}

bool IA64DAGToDAGISel::selectBitfieldShift(SDNode *N) {
  SDLoc DL(N);
  unsigned Opc = N->getOpcode();
  auto *ShCN = dyn_cast<ConstantSDNode>(N->getOperand(1));
  if (!ShCN)
    return false;
  uint64_t Sh = ShCN->getZExtValue();
  if (Sh == 0 || Sh >= 64)
    return false;

  SDValue Inner = N->getOperand(0);
  if (Opc == ISD::SHL) {
    // (shl (and X, (1 << len) - 1), pos) -> dep.z X, pos, len
    if (Inner.getOpcode() == ISD::AND) {
      SDValue X = Inner.getOperand(0);
      SDValue M = Inner.getOperand(1);
      if (isa<ConstantSDNode>(X) && !isa<ConstantSDNode>(M))
        std::swap(X, M);
      if (auto *MaskCN = dyn_cast<ConstantSDNode>(M)) {
        uint64_t Mask = MaskCN->getZExtValue();
        if (Mask != 0 && isMask_64(Mask)) {
          unsigned Len = static_cast<unsigned>(llvm::popcount(Mask));
          unsigned Pos = static_cast<unsigned>(Sh);
          if (Len >= 1 && Pos + Len <= 64) {
            CurDAG->SelectNodeTo(N, IA64::DEP_Z, MVT::i64,
                                 {X, getI64Imm(Pos, DL), getI64Imm(Len, DL),
                                  getP0()});
            return true;
          }
        }
      }
    }
    return false;
  }

  if (Opc == ISD::SRL) {
    // (srl (and X, ShiftedMask), pos) -> extr.u X, pos, len
    if (Inner.getOpcode() == ISD::AND) {
      SDValue X = Inner.getOperand(0);
      SDValue M = Inner.getOperand(1);
      if (isa<ConstantSDNode>(X) && !isa<ConstantSDNode>(M))
        std::swap(X, M);
      if (auto *MaskCN = dyn_cast<ConstantSDNode>(M)) {
        uint64_t Mask = MaskCN->getZExtValue();
        if (Mask != 0 && isShiftedMask_64(Mask)) {
          unsigned Pos = static_cast<unsigned>(llvm::countr_zero(Mask));
          unsigned Len = static_cast<unsigned>(llvm::popcount(Mask));
          if (Pos == Sh && Len >= 1 && Pos + Len <= 64) {
            CurDAG->SelectNodeTo(N, IA64::EXTR_U, MVT::i64,
                                 {X, getI64Imm(Pos, DL), getI64Imm(Len, DL),
                                  getP0()});
            return true;
          }
        }
      }
    }
    // (srl (shl X, L), R) with R >= L -> extr.u X, R - L, 64 - R
    if (Inner.getOpcode() == ISD::SHL) {
      if (auto *LCN = dyn_cast<ConstantSDNode>(Inner.getOperand(1))) {
        uint64_t L = LCN->getZExtValue();
        if (L > 0 && L <= Sh && Sh < 64) {
          unsigned Pos = static_cast<unsigned>(Sh - L);
          unsigned Len = static_cast<unsigned>(64 - Sh);
          CurDAG->SelectNodeTo(N, IA64::EXTR_U, MVT::i64,
                               {Inner.getOperand(0), getI64Imm(Pos, DL),
                                getI64Imm(Len, DL), getP0()});
          return true;
        }
      }
    }
    return false;
  }

  if (Opc == ISD::SRA && Inner.getOpcode() == ISD::SHL) {
    // (sra (shl X, L), R) with R >= L -> extr X, R - L, 64 - R (or sxt1/2/4).
    if (auto *LCN = dyn_cast<ConstantSDNode>(Inner.getOperand(1))) {
      uint64_t L = LCN->getZExtValue();
      if (L > 0 && L <= Sh && Sh < 64) {
        unsigned Pos = static_cast<unsigned>(Sh - L);
        unsigned Len = static_cast<unsigned>(64 - Sh);
        if (Pos == 0 && (Len == 8 || Len == 16 || Len == 32)) {
          unsigned SxtOpc =
              (Len == 8) ? IA64::SXT1 : ((Len == 16) ? IA64::SXT2 : IA64::SXT4);
          CurDAG->SelectNodeTo(N, SxtOpc, MVT::i64, Inner.getOperand(0),
                               getP0());
          return true;
        }
        CurDAG->SelectNodeTo(N, IA64::EXTR, MVT::i64,
                             {Inner.getOperand(0), getI64Imm(Pos, DL),
                              getI64Imm(Len, DL), getP0()});
        return true;
      }
    }
  }

  return false;
}

/// Select 64-bit and 32-bit-proven integer division / remainder / divrem into
/// pure SSA FP setup (`setf.sig`, `fcvt.xf`/`fma.s1`, `setf.exp 0xffdd`, `-b`)
/// + pre-sched `PSEUDO_DIV_CORE{32,64}` + `fcvt.fx{,u}.trunc.s1` + fused
/// `xma.l` remainder. Keeping operand conversions and `xma.l` in SSA lets
/// MachineLICM/MachineCSE hoist invariant divisor setup across loops and sites.
void IA64DAGToDAGISel::selectIntDivRem(SDNode *N) {
  SDLoc DL(N);
  unsigned Opc = N->getOpcode();
  bool IsSigned =
      (Opc == ISD::SDIV || Opc == ISD::SREM || Opc == ISD::SDIVREM);
  bool IsDivRem = (Opc == ISD::SDIVREM || Opc == ISD::UDIVREM);
  bool NeedQuot = (Opc == ISD::SDIV || Opc == ISD::UDIV) ||
                  (IsDivRem && N->hasAnyUseOfValue(0));
  bool NeedRem = (Opc == ISD::SREM || Opc == ISD::UREM) ||
                 (IsDivRem && N->hasAnyUseOfValue(1));

  SDValue LHS = N->getOperand(0);
  SDValue RHS = N->getOperand(1);

  bool Is32Bit = false;
  if (IsSigned) {
    Is32Bit = CurDAG->ComputeNumSignBits(LHS) >= 33 &&
              CurDAG->ComputeNumSignBits(RHS) >= 33;
  } else {
    Is32Bit = CurDAG->computeKnownBits(LHS).countMinLeadingZeros() >= 32 &&
              CurDAG->computeKnownBits(RHS).countMinLeadingZeros() >= 32;
  }

  SDValue P0 = getP0();
  SDValue R0 = getR0();
  SDValue F0 = CurDAG->getRegister(IA64::F0, MVT::f64);
  SDValue F1 = CurDAG->getRegister(IA64::F1, MVT::f64);

  SDValue FAInt(CurDAG->getMachineNode(IA64::SETF_SIG, DL, MVT::f64, LHS, P0),
                0);
  SDValue FBInt =
      (LHS == RHS)
          ? FAInt
          : SDValue(
                CurDAG->getMachineNode(IA64::SETF_SIG, DL, MVT::f64, RHS, P0),
                0);

  SDValue FAFp, FBFp;
  if (IsSigned) {
    FAFp = SDValue(
        CurDAG->getMachineNode(IA64::FCVT_XF, DL, MVT::f64, FAInt, P0), 0);
    FBFp =
        (LHS == RHS)
            ? FAFp
            : SDValue(
                  CurDAG->getMachineNode(IA64::FCVT_XF, DL, MVT::f64, FBInt, P0),
                  0);
  } else {
    // fcvt.xuf.s1 = fma.s1 f, f1, f0 (exact 64-bit unsigned -> 82-bit FP).
    FAFp = SDValue(
        CurDAG->getMachineNode(IA64::FMA_S1, DL, MVT::f64, {FAInt, F1, F0, P0}),
        0);
    FBFp = (LHS == RHS)
               ? FAFp
               : SDValue(CurDAG->getMachineNode(IA64::FMA_S1, DL, MVT::f64,
                                                {FBInt, F1, F0, P0}),
                         0);
  }

  SDValue FQFp;
  if (Is32Bit) {
    // 2^-34 in IA-64 register-format exponent (bias 0xFFFF: 0xFFFF - 34 = 0xFFDD).
    SDValue EpsImm = getI64Imm(0xFFDD, DL);
    SDValue REps(
        CurDAG->getMachineNode(IA64::ADDL, DL, MVT::i64, {EpsImm, R0, P0}), 0);
    SDValue FEps(
        CurDAG->getMachineNode(IA64::SETF_EXP, DL, MVT::f64, REps, P0), 0);
    FQFp = SDValue(CurDAG->getMachineNode(IA64::PSEUDO_DIV_CORE32, DL, MVT::f64,
                                          {FAFp, FBFp, FEps, RHS}),
                   0);
  } else {
    FQFp = SDValue(CurDAG->getMachineNode(IA64::PSEUDO_DIV_CORE64, DL, MVT::f64,
                                          {FAFp, FBFp, RHS}),
                   0);
  }

  unsigned CvtOpc =
      IsSigned ? IA64::FCVT_FX_TRUNC_S1 : IA64::FCVT_FXU_TRUNC_S1;
  SDValue FQInt(CurDAG->getMachineNode(CvtOpc, DL, MVT::f64, FQFp, P0), 0);

  SDValue Quot, Rem;
  if (NeedQuot)
    Quot = SDValue(
        CurDAG->getMachineNode(IA64::GETF_SIG, DL, MVT::i64, FQInt, P0), 0);

  if (NeedRem) {
    // Fused remainder: xma.l(q, -b, a) = q * (-b) + a = a - q * b (mod 2^64).
    SDValue NegB(CurDAG->getMachineNode(IA64::SUB, DL, MVT::i64, {R0, RHS, P0}),
                 0);
    SDValue FNegB(
        CurDAG->getMachineNode(IA64::SETF_SIG, DL, MVT::f64, NegB, P0), 0);
    SDValue FRem(CurDAG->getMachineNode(IA64::XMA_L, DL, MVT::f64,
                                        {FQInt, FNegB, FAInt, P0}),
                 0);
    Rem = SDValue(
        CurDAG->getMachineNode(IA64::GETF_SIG, DL, MVT::i64, FRem, P0), 0);
  }

  if (IsDivRem) {
    if (NeedQuot)
      ReplaceUses(SDValue(N, 0), Quot);
    if (NeedRem)
      ReplaceUses(SDValue(N, 1), Rem);
  } else {
    ReplaceUses(SDValue(N, 0), NeedRem ? Rem : Quot);
  }
  CurDAG->RemoveDeadNode(N);
}

static bool isValidIA64Inc3(int64_t Inc) {
  switch (Inc) {
  case -16:
  case -8:
  case -4:
  case -1:
  case 1:
  case 4:
  case 8:
  case 16:
    return true;
  default:
    return false;
  }
}

bool IA64DAGToDAGISel::selectIntrinsicWChain(SDNode *N) {
  SDLoc DL(N);
  SDValue Chain = N->getOperand(0);
  unsigned IntNo = N->getConstantOperandVal(1);

  switch (IntNo) {
  case Intrinsic::ia64_getreg: {
    uint64_t CVReg = cast<ConstantSDNode>(N->getOperand(2))->getZExtValue();
    SDValue Ops[] = {getI64Imm(static_cast<int64_t>(CVReg), DL), Chain};
    SDNode *Res = CurDAG->getMachineNode(
        IA64::PSEUDO_GETREG, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    ReplaceUses(SDValue(N, 1), SDValue(Res, 1));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  case Intrinsic::ia64_ntcurrentteb: {
    // CodeView CV_IA64_IntR13 = 1037 (r13 / tp / Windows TEB).
    // Selecting via chained PSEUDO_GETREG preserves ordering across calls in
    // both SelectionDAG and MachineIR passes before expanding to `adds 0, r13`.
    SDValue Ops[] = {getI64Imm(1037, DL), Chain};
    SDNode *Res = CurDAG->getMachineNode(
        IA64::PSEUDO_GETREG, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    ReplaceUses(SDValue(N, 1), SDValue(Res, 1));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  case Intrinsic::ia64_bsp: {
    // CodeView CV_IA64_ApBSP = 3089 (ar.bsp = AR17).
    SDValue Ops[] = {getI64Imm(3089, DL), Chain};
    SDNode *Res = CurDAG->getMachineNode(
        IA64::PSEUDO_GETREG, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    ReplaceUses(SDValue(N, 1), SDValue(Res, 1));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  case Intrinsic::ia64_cmp8xchg16_acq:
  case Intrinsic::ia64_cmp8xchg16_rel: {
    unsigned Opc = (IntNo == Intrinsic::ia64_cmp8xchg16_acq)
                       ? IA64::PSEUDO_CMP8XCHG16_ACQ
                       : IA64::PSEUDO_CMP8XCHG16_REL;
    SDValue Ops[] = {N->getOperand(2), N->getOperand(3), N->getOperand(4),
                     N->getOperand(5), Chain};
    SDNode *Res = CurDAG->getMachineNode(
        Opc, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    if (auto *MN = dyn_cast<MemSDNode>(N))
      CurDAG->setNodeMemRefs(cast<MachineSDNode>(Res), {MN->getMemOperand()});
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    ReplaceUses(SDValue(N, 1), SDValue(Res, 1));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  case Intrinsic::ia64_fetchadd8_acq:
  case Intrinsic::ia64_fetchadd8_rel: {
    SDValue Ptr = N->getOperand(2);
    int64_t Inc = cast<ConstantSDNode>(N->getOperand(3))->getSExtValue();
    if (!isValidIA64Inc3(Inc))
      report_fatal_error(
          "IA-64 fetchadd8 immediate must be one of {-16,-8,-4,-1,1,4,8,16}");
    unsigned Opc = (IntNo == Intrinsic::ia64_fetchadd8_acq)
                       ? IA64::FETCHADD8_ACQ
                       : IA64::FETCHADD8_REL;
    SDValue Ops[] = {Ptr, getI64Imm(Inc, DL), getP0(), Chain};
    SDNode *Res = CurDAG->getMachineNode(
        Opc, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    if (auto *MN = dyn_cast<MemSDNode>(N))
      CurDAG->setNodeMemRefs(cast<MachineSDNode>(Res), {MN->getMemOperand()});
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    ReplaceUses(SDValue(N, 1), SDValue(Res, 1));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  case Intrinsic::test_set_loop_iterations: {
    SDValue Count = N->getOperand(2);
    SDNode *Setup = nullptr;
    if (auto *CN = dyn_cast<ConstantSDNode>(Count);
        CN && CN->getZExtValue() >= 1) {
      SDValue Ops[] = {getI64Imm(CN->getSExtValue(), DL), Chain};
      Setup = CurDAG->getMachineNode(IA64::PSEUDO_LOOP_SETUP_IMM, DL,
                                     CurDAG->getVTList(MVT::i64, MVT::Other),
                                     Ops);
    } else {
      SDValue Ops[] = {Count, Chain};
      Setup = CurDAG->getMachineNode(IA64::PSEUDO_LOOP_SETUP_REG, DL,
                                     CurDAG->getVTList(MVT::i64, MVT::Other),
                                     Ops);
    }
    SDNode *Cmp = CurDAG->getMachineNode(IA64::CMP_EQ, DL, MVT::i1, MVT::i1,
                                         Count, getR0(), getP0());
    // Cmp result 1 (p2) is true iff Count != 0.
    ReplaceUses(SDValue(N, 0), SDValue(Cmp, 1));
    ReplaceUses(SDValue(N, 1), SDValue(Setup, 1));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  case Intrinsic::loop_decrement: {
    // Standalone fallback when loop_decrement was not fused into BRCOND ->
    // PSEUDO_BR_CLOOP.
    SDNode *Dec = CurDAG->getMachineNode(
        IA64::PSEUDO_LOOP_DEC, DL,
        CurDAG->getVTList(MVT::i1, MVT::i64, MVT::Other), Chain);
    ReplaceUses(SDValue(N, 0), SDValue(Dec, 0));
    ReplaceUses(SDValue(N, 1), SDValue(Dec, 2));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  case Intrinsic::loop_decrement_reg: {
    SDValue Rem = N->getOperand(2);
    SDValue Dec = N->getOperand(3);
    SDNode *Sub = nullptr;
    if (auto *CN = dyn_cast<ConstantSDNode>(Dec);
        CN && !CN->getAPIntValue().isMinSignedValue() &&
        isInt<14>(-CN->getSExtValue())) {
      Sub = CurDAG->getMachineNode(IA64::ADDS, DL, MVT::i64,
                                   getI64Imm(-CN->getSExtValue(), DL), Rem,
                                   getP0());
    } else {
      Sub = CurDAG->getMachineNode(IA64::SUB, DL, MVT::i64, Rem, Dec, getP0());
    }
    ReplaceUses(SDValue(N, 0), SDValue(Sub, 0));
    ReplaceUses(SDValue(N, 1), Chain);
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  default:
    return false;
  }
}

bool IA64DAGToDAGISel::selectIntrinsicVoid(SDNode *N) {
  SDLoc DL(N);
  SDValue Chain = N->getOperand(0);
  unsigned IntNo = N->getConstantOperandVal(1);

  switch (IntNo) {
  case Intrinsic::ia64_setreg: {
    uint64_t CVReg = cast<ConstantSDNode>(N->getOperand(2))->getZExtValue();
    SDValue Val = N->getOperand(3);
    SDValue Ops[] = {getI64Imm(static_cast<int64_t>(CVReg), DL), Val, Chain};
    SDNode *Res =
        CurDAG->getMachineNode(IA64::PSEUDO_SETREG, DL, MVT::Other, Ops);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  case Intrinsic::ia64_break: {
    uint64_t Imm =
        cast<ConstantSDNode>(N->getOperand(2))->getZExtValue() & 0x1FFFFFULL;
    SDValue Ops[] = {getI64Imm(static_cast<int64_t>(Imm), DL), getP0(), Chain};
    SDNode *Res = CurDAG->getMachineNode(IA64::BREAK_M, DL, MVT::Other, Ops);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  case Intrinsic::ia64_rsm:
  case Intrinsic::ia64_ssm:
  case Intrinsic::ia64_rum:
  case Intrinsic::ia64_sum: {
    uint64_t Imm =
        cast<ConstantSDNode>(N->getOperand(2))->getZExtValue() & 0xFFFFFFULL;
    unsigned Opc = IA64::RSM;
    if (IntNo == Intrinsic::ia64_ssm)
      Opc = IA64::SSM;
    else if (IntNo == Intrinsic::ia64_rum)
      Opc = IA64::RUM;
    else if (IntNo == Intrinsic::ia64_sum)
      Opc = IA64::SUM;
    SDValue Ops[] = {getI64Imm(static_cast<int64_t>(Imm), DL), getP0(), Chain};
    SDNode *Res = CurDAG->getMachineNode(Opc, DL, MVT::Other, Ops);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  case Intrinsic::ia64_lfetch: {
    SDValue Ptr = N->getOperand(2);
    uint64_t Hint = cast<ConstantSDNode>(N->getOperand(3))->getZExtValue();
    static constexpr unsigned LFetchOpc[16] = {
        IA64::LFETCH,               IA64::LFETCH_NT1,
        IA64::LFETCH_NT2,           IA64::LFETCH_NTA,
        IA64::LFETCH_EXCL,          IA64::LFETCH_EXCL_NT1,
        IA64::LFETCH_EXCL_NT2,      IA64::LFETCH_EXCL_NTA,
        IA64::LFETCH_FAULT,         IA64::LFETCH_FAULT_NT1,
        IA64::LFETCH_FAULT_NT2,     IA64::LFETCH_FAULT_NTA,
        IA64::LFETCH_FAULT_EXCL,    IA64::LFETCH_FAULT_EXCL_NT1,
        IA64::LFETCH_FAULT_EXCL_NT2, IA64::LFETCH_FAULT_EXCL_NTA,
    };
    unsigned Opc = LFetchOpc[Hint & 0xFU];
    SDValue Ops[] = {Ptr, getP0(), Chain};
    SDNode *Res = CurDAG->getMachineNode(Opc, DL, MVT::Other, Ops);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  case Intrinsic::set_loop_iterations: {
    SDValue Count = N->getOperand(2);
    SDNode *Setup = nullptr;
    if (auto *CN = dyn_cast<ConstantSDNode>(Count);
        CN && CN->getZExtValue() >= 1) {
      SDValue Ops[] = {getI64Imm(CN->getSExtValue(), DL), Chain};
      Setup = CurDAG->getMachineNode(IA64::PSEUDO_LOOP_SETUP_IMM, DL,
                                     CurDAG->getVTList(MVT::i64, MVT::Other),
                                     Ops);
    } else {
      SDValue Ops[] = {Count, Chain};
      Setup = CurDAG->getMachineNode(IA64::PSEUDO_LOOP_SETUP_REG, DL,
                                     CurDAG->getVTList(MVT::i64, MVT::Other),
                                     Ops);
    }
    ReplaceUses(SDValue(N, 0), SDValue(Setup, 1));
    CurDAG->RemoveDeadNode(N);
    return true;
  }
  default:
    return false;
  }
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
    if (N->getValueType(0) == MVT::i64 &&
        (trySelectShrpPair(N, N->getOperand(0), N->getOperand(1)) ||
         trySelectDisjointDep(N, N->getOperand(0), N->getOperand(1),
                              /*IsAdd=*/true)))
      return;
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
    // Try single-slot dep.z imm8, pos6, len6 before falling back to 2-slot movl.
    uint64_t UVal = static_cast<uint64_t>(Val);
    unsigned Pos = static_cast<unsigned>(llvm::countr_zero(UVal));
    uint64_t Shifted = UVal >> Pos;
    if (Shifted <= 127) {
      unsigned Len =
          std::max(1U, static_cast<unsigned>(llvm::bit_width(Shifted)));
      if (Pos + Len <= 64) {
        CurDAG->SelectNodeTo(N, IA64::DEP_Z_IMM, MVT::i64,
                             {getI64Imm(static_cast<int64_t>(Shifted), DL),
                              getI64Imm(Pos, DL), getI64Imm(Len, DL),
                              getP0()});
        return;
      }
    } else if (isMask_64(Shifted)) {
      unsigned Len = static_cast<unsigned>(llvm::popcount(Shifted));
      if (Pos + Len <= 64) {
        CurDAG->SelectNodeTo(N, IA64::DEP_Z_IMM, MVT::i64,
                             {getI64Imm(-1, DL), getI64Imm(Pos, DL),
                              getI64Imm(Len, DL), getP0()});
        return;
      }
    } else if (int64_t ArithShifted =
                   static_cast<int64_t>(SignExtend64(Shifted, 64 - Pos));
               isInt<8>(ArithShifted)) {
      unsigned Len = 64 - Pos;
      CurDAG->SelectNodeTo(N, IA64::DEP_Z_IMM, MVT::i64,
                           {getI64Imm(ArithShifted, DL), getI64Imm(Pos, DL),
                            getI64Imm(Len, DL), getP0()});
      return;
    }
    CurDAG->SelectNodeTo(N, IA64::PSEUDO_MOV_IMM64, MVT::i64,
                         getI64Imm(Val, DL));
    return;
  }

  case ISD::AND: {
    if (N->getValueType(0) == MVT::i1) {
      SDNode *Res = CurDAG->getMachineNode(IA64::PSEUDO_PRED_AND, DL, MVT::i1,
                                           MVT::i1, N->getOperand(0),
                                           N->getOperand(1));
      ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
      CurDAG->RemoveDeadNode(N);
      return;
    }
    if (N->getValueType(0) == MVT::i64 && selectBitfieldAnd(N))
      return;
    break;
  }

  case ISD::OR: {
    if (N->getValueType(0) == MVT::i1) {
      CurDAG->SelectNodeTo(N, IA64::PSEUDO_PRED_OR, MVT::i1, N->getOperand(0),
                           N->getOperand(1));
      return;
    }
    if (N->getValueType(0) == MVT::i64 && selectBitfieldOr(N))
      return;
    break;
  }

  case ISD::XOR: {
    if (N->getValueType(0) == MVT::i1) {
      SDValue LHS = N->getOperand(0);
      SDValue RHS = N->getOperand(1);
      if (auto *CN = dyn_cast<ConstantSDNode>(RHS); CN && CN->getZExtValue()) {
        CurDAG->SelectNodeTo(N, IA64::PSEUDO_PRED_NOT, MVT::i1, LHS);
        return;
      }
      if (auto *CN = dyn_cast<ConstantSDNode>(LHS); CN && CN->getZExtValue()) {
        CurDAG->SelectNodeTo(N, IA64::PSEUDO_PRED_NOT, MVT::i1, RHS);
        return;
      }
      SDNode *Res = CurDAG->getMachineNode(IA64::PSEUDO_PRED_XOR, DL, MVT::i1,
                                           MVT::i1, LHS, RHS);
      ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
      CurDAG->RemoveDeadNode(N);
      return;
    }
    if (N->getValueType(0) == MVT::i64 &&
        (trySelectShrpPair(N, N->getOperand(0), N->getOperand(1)) ||
         trySelectDisjointDep(N, N->getOperand(0), N->getOperand(1),
                              /*IsAdd=*/false)))
      return;
    break;
  }

  case ISD::SHL:
  case ISD::SRL:
  case ISD::SRA: {
    if (N->getValueType(0) == MVT::i64 && selectBitfieldShift(N))
      return;
    break;
  }

  case ISD::MUL: {
    if (Subtarget->hasPoulson() && N->getValueType(0) == MVT::i64) {
      SDValue SL, SR;
      bool DidL = false, DidR = false;
      if (stripSExt32(N->getOperand(0), SL, DidL) &&
          stripSExt32(N->getOperand(1), SR, DidR)) {
        CurDAG->SelectNodeTo(N, IA64::MPY4, MVT::i64, SL, SR, getP0());
        return;
      }
    }
    break;
  }

  case ISD::SMUL_LOHI:
  case ISD::UMUL_LOHI: {
    if (N->getValueType(0) == MVT::i64) {
      SDValue LHS = N->getOperand(0);
      SDValue RHS = N->getOperand(1);
      SDValue P0 = getP0();
      SDValue F0 = CurDAG->getRegister(IA64::F0, MVT::f64);
      SDValue FL(CurDAG->getMachineNode(IA64::SETF_SIG, DL, MVT::f64, LHS, P0),
                 0);
      SDValue FR =
          (LHS == RHS)
              ? FL
              : SDValue(CurDAG->getMachineNode(IA64::SETF_SIG, DL, MVT::f64,
                                               RHS, P0),
                        0);
      unsigned HiOpc =
          (N->getOpcode() == ISD::SMUL_LOHI) ? IA64::XMA_H : IA64::XMA_HU;
      SDValue FLo(
          CurDAG->getMachineNode(IA64::XMA_L, DL, MVT::f64, {FL, FR, F0, P0}),
          0);
      SDValue FHi(
          CurDAG->getMachineNode(HiOpc, DL, MVT::f64, {FL, FR, F0, P0}), 0);
      SDValue Lo(CurDAG->getMachineNode(IA64::GETF_SIG, DL, MVT::i64, FLo, P0),
                 0);
      SDValue Hi(CurDAG->getMachineNode(IA64::GETF_SIG, DL, MVT::i64, FHi, P0),
                 0);
      ReplaceUses(SDValue(N, 0), Lo);
      ReplaceUses(SDValue(N, 1), Hi);
      CurDAG->RemoveDeadNode(N);
      return;
    }
    break;
  }

  case ISD::SDIV:
  case ISD::UDIV:
  case ISD::SREM:
  case ISD::UREM:
  case ISD::SDIVREM:
  case ISD::UDIVREM: {
    if (N->getValueType(0) == MVT::i64) {
      selectIntDivRem(N);
      return;
    }
    break;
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

  case ISD::DEBUGTRAP: {
    // Windows IA-64 uses break 0x80016 (DEBUG_STOP_BREAKPOINT); ELF uses
    // 0x80000 (software breakpoint immediate).
    int64_t BreakImm = Subtarget->isTargetWindows() ? 0x80016 : 0x80000;
    CurDAG->SelectNodeTo(N, IA64::BREAK_M, MVT::Other, getI64Imm(BreakImm, DL),
                         getP0(), N->getOperand(0));
    return;
  }

  case ISD::PREFETCH: {
    SDValue Chain = N->getOperand(0);
    SDValue Addr = N->getOperand(1);
    bool IsWrite = cast<ConstantSDNode>(N->getOperand(2))->getZExtValue() != 0;
    uint64_t Locality = cast<ConstantSDNode>(N->getOperand(3))->getZExtValue();
    bool IsData = cast<ConstantSDNode>(N->getOperand(4))->getZExtValue() != 0;
    if (!IsData) {
      // IA-64 lfetch is data-cache only; elide instruction-cache prefetches.
      ReplaceUses(SDValue(N, 0), Chain);
      CurDAG->RemoveDeadNode(N);
      return;
    }
    unsigned Opc = IA64::LFETCH;
    if (Locality == 0)
      Opc = IsWrite ? IA64::LFETCH_EXCL_NTA : IA64::LFETCH_NTA;
    else if (Locality == 1)
      Opc = IsWrite ? IA64::LFETCH_EXCL_NT2 : IA64::LFETCH_NT2;
    else if (Locality == 2)
      Opc = IsWrite ? IA64::LFETCH_EXCL_NT1 : IA64::LFETCH_NT1;
    else
      Opc = IsWrite ? IA64::LFETCH_EXCL : IA64::LFETCH;
    CurDAG->SelectNodeTo(N, Opc, MVT::Other, Addr, getP0(), Chain);
    return;
  }

  case ISD::LOCAL_RECOVER: {
    // FrameAllocSym is an absolute signed frame offset emitted by LOCAL_ESCAPE;
    // movl resolves all 64-bit signed offsets without a linker relocation.
    CurDAG->SelectNodeTo(N, IA64::MOVL, MVT::i64, N->getOperand(0), getP0());
    return;
  }

  case ISD::ATOMIC_FENCE: {
    auto SSID = static_cast<SyncScope::ID>(N->getConstantOperandVal(2));
    if (SSID == SyncScope::SingleThread) {
      ReplaceUses(SDValue(N, 0), N->getOperand(0));
      CurDAG->RemoveDeadNode(N);
      return;
    }
    CurDAG->SelectNodeTo(N, IA64::MF, MVT::Other, getP0(), N->getOperand(0));
    return;
  }

  case ISD::ATOMIC_LOAD: {
    auto *AN = cast<AtomicSDNode>(N);
    EVT MemVT = AN->getMemoryVT();
    ISD::LoadExtType ExtType = AN->getExtensionType();
    AtomicOrdering Ord = AN->getSuccessOrdering();
    bool NeedAcq = isAcquireOrStronger(Ord);
    bool NeedLeadMF = (Ord == AtomicOrdering::SequentiallyConsistent);

    unsigned LoadOpc = 0;
    unsigned SExtOpc = 0;
    bool IsI1 = (MemVT == MVT::i1);
    if (IsI1 || MemVT == MVT::i8) {
      LoadOpc = NeedAcq ? IA64::LD1_ACQ : IA64::LD1;
      SExtOpc = IsI1 ? 0 : IA64::SXT1;
    } else if (MemVT == MVT::i16) {
      LoadOpc = NeedAcq ? IA64::LD2_ACQ : IA64::LD2;
      SExtOpc = IA64::SXT2;
    } else if (MemVT == MVT::i32) {
      LoadOpc = NeedAcq ? IA64::LD4_ACQ : IA64::LD4;
      SExtOpc = IA64::SXT4;
    } else if (MemVT == MVT::i64) {
      LoadOpc = NeedAcq ? IA64::LD8_ACQ : IA64::LD8;
    } else {
      llvm_unreachable("Unsupported ATOMIC_LOAD memory type on IA-64");
    }

    SDValue Chain = AN->getChain();
    if (NeedLeadMF)
      Chain = SDValue(
          CurDAG->getMachineNode(IA64::MF, DL, MVT::Other, getP0(), Chain), 0);

    SDValue Ops[] = {AN->getBasePtr(), getP0(), Chain};
    SDNode *LoadNode = CurDAG->getMachineNode(
        LoadOpc, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(LoadNode),
                           {AN->getMemOperand()});
    SDValue Val(LoadNode, 0);
    if (IsI1) {
      if (ExtType == ISD::ZEXTLOAD)
        Val = SDValue(CurDAG->getMachineNode(IA64::AND_IMM, DL, MVT::i64,
                                             getI64Imm(1, DL), Val, getP0()),
                      0);
      else if (ExtType == ISD::SEXTLOAD)
        Val = SDValue(
            CurDAG->getMachineNode(IA64::EXTR, DL, MVT::i64,
                                   {Val, getI64Imm(0, DL), getI64Imm(1, DL),
                                    getP0()}),
            0);
    } else if (ExtType == ISD::SEXTLOAD && SExtOpc != 0) {
      Val = SDValue(
          CurDAG->getMachineNode(SExtOpc, DL, MVT::i64, Val, getP0()), 0);
    }
    ReplaceUses(SDValue(N, 0), Val);
    ReplaceUses(SDValue(N, 1), SDValue(LoadNode, 1));
    CurDAG->RemoveDeadNode(N);
    return;
  }

  case ISD::ATOMIC_STORE: {
    auto *AN = cast<AtomicSDNode>(N);
    EVT MemVT = AN->getMemoryVT();
    AtomicOrdering Ord = AN->getSuccessOrdering();
    bool NeedRel = isReleaseOrStronger(Ord);
    bool NeedTrailMF = (Ord == AtomicOrdering::SequentiallyConsistent);

    unsigned StoreOpc = 0;
    if (MemVT == MVT::i1 || MemVT == MVT::i8)
      StoreOpc = NeedRel ? IA64::ST1_REL : IA64::ST1;
    else if (MemVT == MVT::i16)
      StoreOpc = NeedRel ? IA64::ST2_REL : IA64::ST2;
    else if (MemVT == MVT::i32)
      StoreOpc = NeedRel ? IA64::ST4_REL : IA64::ST4;
    else if (MemVT == MVT::i64)
      StoreOpc = NeedRel ? IA64::ST8_REL : IA64::ST8;
    else
      llvm_unreachable("Unsupported ATOMIC_STORE memory type on IA-64");

    SDValue Ops[] = {AN->getBasePtr(), AN->getVal(), getP0(), AN->getChain()};
    SDNode *StoreNode =
        CurDAG->getMachineNode(StoreOpc, DL, MVT::Other, Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(StoreNode),
                           {AN->getMemOperand()});
    SDValue OutChain(StoreNode, 0);
    if (NeedTrailMF)
      OutChain = SDValue(
          CurDAG->getMachineNode(IA64::MF, DL, MVT::Other, getP0(), OutChain),
          0);
    ReplaceUses(SDValue(N, 0), OutChain);
    CurDAG->RemoveDeadNode(N);
    return;
  }

  case ISD::ATOMIC_LOAD_ADD:
  case ISD::ATOMIC_LOAD_SUB: {
    auto *AN = cast<AtomicSDNode>(N);
    EVT MemVT = AN->getMemoryVT();
    AtomicOrdering Ord = AN->getSuccessOrdering();
    auto *CN = cast<ConstantSDNode>(AN->getVal());
    int64_t RawVal = (MemVT == MVT::i32)
                         ? static_cast<int64_t>(
                               static_cast<int32_t>(CN->getZExtValue()))
                         : CN->getSExtValue();
    int64_t Inc = (N->getOpcode() == ISD::ATOMIC_LOAD_SUB) ? -RawVal : RawVal;
    assert(isValidIA64Inc3(Inc) &&
           "Expected valid IA-64 fetchadd inc3 immediate");

    bool IsPureRelease = (Ord == AtomicOrdering::Release);
    bool NeedLeadMF = (Ord == AtomicOrdering::AcquireRelease ||
                       Ord == AtomicOrdering::SequentiallyConsistent);
    bool NeedTrailMF = (Ord == AtomicOrdering::SequentiallyConsistent);

    unsigned Opc = 0;
    if (MemVT == MVT::i32)
      Opc = IsPureRelease ? IA64::FETCHADD4_REL : IA64::FETCHADD4_ACQ;
    else if (MemVT == MVT::i64)
      Opc = IsPureRelease ? IA64::FETCHADD8_REL : IA64::FETCHADD8_ACQ;
    else
      llvm_unreachable("Unsupported fetchadd memory type on IA-64");

    SDValue Chain = AN->getChain();
    if (NeedLeadMF)
      Chain = SDValue(
          CurDAG->getMachineNode(IA64::MF, DL, MVT::Other, getP0(), Chain), 0);

    SDValue Ops[] = {AN->getBasePtr(), getI64Imm(Inc, DL), getP0(), Chain};
    SDNode *Res = CurDAG->getMachineNode(
        Opc, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Res), {AN->getMemOperand()});
    SDValue OutChain(Res, 1);
    if (NeedTrailMF)
      OutChain = SDValue(
          CurDAG->getMachineNode(IA64::MF, DL, MVT::Other, getP0(), OutChain),
          0);
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    ReplaceUses(SDValue(N, 1), OutChain);
    CurDAG->RemoveDeadNode(N);
    return;
  }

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

  case ISD::INTRINSIC_W_CHAIN:
    if (selectIntrinsicWChain(N))
      return;
    break;

  case ISD::INTRINSIC_VOID:
    if (selectIntrinsicVoid(N))
      return;
    break;

  case IA64ISD::FETCHADD4_ACQ:
  case IA64ISD::FETCHADD4_REL: {
    SDValue Chain = N->getOperand(0);
    SDValue Ptr = N->getOperand(1);
    int64_t Inc = cast<ConstantSDNode>(N->getOperand(2))->getSExtValue();
    if (!isValidIA64Inc3(Inc))
      report_fatal_error(
          "IA-64 fetchadd4 immediate must be one of {-16,-8,-4,-1,1,4,8,16}");
    unsigned Opc = (N->getOpcode() == IA64ISD::FETCHADD4_ACQ)
                       ? IA64::FETCHADD4_ACQ
                       : IA64::FETCHADD4_REL;
    SDValue Ops[] = {Ptr, getI64Imm(Inc, DL), getP0(), Chain};
    SDNode *Res = CurDAG->getMachineNode(
        Opc, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
    if (auto *MN = dyn_cast<MemSDNode>(N))
      CurDAG->setNodeMemRefs(cast<MachineSDNode>(Res), {MN->getMemOperand()});
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
    ReplaceUses(SDValue(N, 1), SDValue(Res, 1));
    CurDAG->RemoveDeadNode(N);
    return;
  }

  case IA64ISD::ST8_SPILL: {
    auto *MN = cast<MemIntrinsicSDNode>(N);
    SDValue Ops[] = {N->getOperand(1), N->getOperand(2), getP0(),
                     N->getOperand(0)};
    SDNode *Res =
        CurDAG->getMachineNode(IA64::ST8_SPILL, DL, MVT::Other, Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Res), {MN->getMemOperand()});
    ReplaceUses(SDValue(N, 0), SDValue(Res, 0));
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
    AtomicOrdering FailOrd = AN->getFailureOrdering();

    bool IsPureRelease =
        (Ord == AtomicOrdering::Release && !isAcquireOrStronger(FailOrd));
    bool NeedLeadMF =
        (Ord == AtomicOrdering::SequentiallyConsistent ||
         Ord == AtomicOrdering::AcquireRelease ||
         (Ord == AtomicOrdering::Release && isAcquireOrStronger(FailOrd)));

    unsigned Opc = IA64::PSEUDO_CMPXCHG8_ACQ;
    unsigned ZxtOpc = 0;
    switch (AN->getMemoryVT().getSimpleVT().SimpleTy) {
    case MVT::i8:
      Opc = IsPureRelease ? IA64::PSEUDO_CMPXCHG1_REL
                          : IA64::PSEUDO_CMPXCHG1_ACQ;
      ZxtOpc = IA64::ZXT1;
      break;
    case MVT::i16:
      Opc = IsPureRelease ? IA64::PSEUDO_CMPXCHG2_REL
                          : IA64::PSEUDO_CMPXCHG2_ACQ;
      ZxtOpc = IA64::ZXT2;
      break;
    case MVT::i32:
      Opc = IsPureRelease ? IA64::PSEUDO_CMPXCHG4_REL
                          : IA64::PSEUDO_CMPXCHG4_ACQ;
      ZxtOpc = IA64::ADDP4;
      break;
    case MVT::i64:
      Opc = IsPureRelease ? IA64::PSEUDO_CMPXCHG8_REL
                          : IA64::PSEUDO_CMPXCHG8_ACQ;
      break;
    default:
      llvm_unreachable("Unsupported ATOMIC_CMP_SWAP memory type on IA-64");
    }

    // cmpxchg{1,2,4} compares the full 64-bit ar.ccv against the zero-extended
    // memory value, so zero-extend CmpVal before PSEUDO_CMPXCHG*.
    if (ZxtOpc == IA64::ADDP4)
      CmpVal = SDValue(CurDAG->getMachineNode(IA64::ADDP4, DL, MVT::i64,
                                              CmpVal, getR0(), getP0()),
                       0);
    else if (ZxtOpc != 0)
      CmpVal = SDValue(
          CurDAG->getMachineNode(ZxtOpc, DL, MVT::i64, CmpVal, getP0()), 0);

    if (NeedLeadMF)
      Chain = SDValue(
          CurDAG->getMachineNode(IA64::MF, DL, MVT::Other, getP0(), Chain), 0);

    SDValue Ops[] = {Ptr, CmpVal, SwapVal, Chain};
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
    if (LD->isIndexed() && selectPostIncLoad(LD))
      return;
    if (selectNonTemporalLoad(LD))
      return;
    if (isStackProtectorSlotMemOp(LD) &&
        LD->getSuccessOrdering() == AtomicOrdering::NotAtomic &&
        LD->getValueType(0) == MVT::i64 && LD->getMemoryVT() == MVT::i64) {
      // Stack-protector cookie slot reloads do not require IA-64 acquire
      // semantics; emit plain ld8 with a non-volatile MMO so scheduling and
      // control speculation are not artificially serialized.
      MachineFunction &MF = CurDAG->getMachineFunction();
      MachineMemOperand *OrigMMO = LD->getMemOperand();
      MachineMemOperand *PlainMMO = MF.getMachineMemOperand(
          OrigMMO, OrigMMO->getFlags() & ~MachineMemOperand::MOVolatile);
      SDValue Ops[] = {LD->getBasePtr(), getP0(), LD->getChain()};
      SDNode *LoadNode = CurDAG->getMachineNode(
          IA64::LD8, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
      CurDAG->setNodeMemRefs(cast<MachineSDNode>(LoadNode), {PlainMMO});
      ReplaceUses(SDValue(N, 0), SDValue(LoadNode, 0));
      ReplaceUses(SDValue(N, 1), SDValue(LoadNode, 1));
      CurDAG->RemoveDeadNode(N);
      return;
    }
    if (LD->isVolatile() || isAcquireOrStronger(LD->getSuccessOrdering())) {
      EVT ValVT = LD->getValueType(0);
      EVT MemVT = LD->getMemoryVT();
      SDValue Chain = LD->getChain();
      if (LD->getSuccessOrdering() == AtomicOrdering::SequentiallyConsistent)
        Chain = SDValue(
            CurDAG->getMachineNode(IA64::MF, DL, MVT::Other, getP0(), Chain),
            0);

      // Ordered volatile/acquire integer loads use ld{1,2,4,8}.acq.
      if (ValVT == MVT::i64) {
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
          SDValue Ops[] = {LD->getBasePtr(), getP0(), Chain};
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

      // Ordered volatile/acquire FP loads:
      //   f32 -> ld4.acq + setf.s
      //   f64 -> ld8.acq + setf.d
      //   f80 -> ldfe + trailing mf (IA-64 has no ldfe.acq)
      if (ValVT == MVT::f32 || ValVT == MVT::f64 || ValVT == MVT::f80) {
        if (MemVT == MVT::f32 || MemVT == MVT::f64) {
          unsigned LoadOpc = (MemVT == MVT::f32) ? IA64::LD4_ACQ : IA64::LD8_ACQ;
          unsigned SetfOpc = (MemVT == MVT::f32) ? IA64::SETF_S : IA64::SETF_D;
          SDValue Ops[] = {LD->getBasePtr(), getP0(), Chain};
          SDNode *LoadNode = CurDAG->getMachineNode(
              LoadOpc, DL, CurDAG->getVTList(MVT::i64, MVT::Other), Ops);
          CurDAG->setNodeMemRefs(cast<MachineSDNode>(LoadNode),
                                 {LD->getMemOperand()});
          SDValue FPVal(
              CurDAG->getMachineNode(SetfOpc, DL, ValVT, SDValue(LoadNode, 0),
                                     getP0()),
              0);
          ReplaceUses(SDValue(N, 0), FPVal);
          ReplaceUses(SDValue(N, 1), SDValue(LoadNode, 1));
          CurDAG->RemoveDeadNode(N);
          return;
        }
        if (MemVT == MVT::f80) {
          SDValue Ops[] = {LD->getBasePtr(), getP0(), Chain};
          SDNode *LoadNode = CurDAG->getMachineNode(
              IA64::LDFE, DL, CurDAG->getVTList(MVT::f80, MVT::Other), Ops);
          CurDAG->setNodeMemRefs(cast<MachineSDNode>(LoadNode),
                                 {LD->getMemOperand()});
          SDValue OutChain(CurDAG->getMachineNode(IA64::MF, DL, MVT::Other,
                                                  getP0(), SDValue(LoadNode, 1)),
                           0);
          ReplaceUses(SDValue(N, 0), SDValue(LoadNode, 0));
          ReplaceUses(SDValue(N, 1), OutChain);
          CurDAG->RemoveDeadNode(N);
          return;
        }
      }
    }
    break;
  }

  case ISD::STORE: {
    auto *ST = cast<StoreSDNode>(N);
    if (ST->isIndexed() && selectPostIncStore(ST))
      return;
    if (selectNonTemporalStore(ST))
      return;
    if (isStackProtectorSlotMemOp(ST) &&
        ST->getSuccessOrdering() == AtomicOrdering::NotAtomic &&
        ST->getValue().getValueType() == MVT::i64 &&
        ST->getMemoryVT() == MVT::i64) {
      // Stack-protector cookie slot stores do not require IA-64 release
      // semantics; emit plain st8 with a non-volatile MMO so prologue
      // scheduling and control speculation are not artificially serialized.
      MachineFunction &MF = CurDAG->getMachineFunction();
      MachineMemOperand *OrigMMO = ST->getMemOperand();
      MachineMemOperand *PlainMMO = MF.getMachineMemOperand(
          OrigMMO, OrigMMO->getFlags() & ~MachineMemOperand::MOVolatile);
      SDValue Ops[] = {ST->getBasePtr(), ST->getValue(), getP0(),
                       ST->getChain()};
      SDNode *StoreNode =
          CurDAG->getMachineNode(IA64::ST8, DL, MVT::Other, Ops);
      CurDAG->setNodeMemRefs(cast<MachineSDNode>(StoreNode), {PlainMMO});
      ReplaceUses(SDValue(N, 0), SDValue(StoreNode, 0));
      CurDAG->RemoveDeadNode(N);
      return;
    }
    if (ST->isVolatile() || isReleaseOrStronger(ST->getSuccessOrdering())) {
      EVT ValVT = ST->getValue().getValueType();
      EVT MemVT = ST->getMemoryVT();

      // Ordered volatile/release integer stores use st{1,2,4,8}.rel, with a
      // trailing mf on SeqCst to prevent StoreLoad reordering against ld.acq.
      if (ValVT == MVT::i64) {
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

      // Ordered volatile/release FP stores:
      //   f32 -> getf.s + st4.rel
      //   f64 -> getf.d + st8.rel
      //   f80 -> leading mf + stfe (IA-64 has no stfe.rel)
      if (!ST->isTruncatingStore() &&
          (ValVT == MVT::f32 || ValVT == MVT::f64 || ValVT == MVT::f80)) {
        if (MemVT == MVT::f32 || MemVT == MVT::f64) {
          unsigned GetfOpc = (MemVT == MVT::f32) ? IA64::GETF_S : IA64::GETF_D;
          unsigned StoreOpc =
              (MemVT == MVT::f32) ? IA64::ST4_REL : IA64::ST8_REL;
          SDValue Bits(CurDAG->getMachineNode(GetfOpc, DL, MVT::i64,
                                              ST->getValue(), getP0()),
                       0);
          SDValue Ops[] = {ST->getBasePtr(), Bits, getP0(), ST->getChain()};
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
        if (MemVT == MVT::f80) {
          SDValue LeadChain(CurDAG->getMachineNode(IA64::MF, DL, MVT::Other,
                                                   getP0(), ST->getChain()),
                            0);
          SDValue Ops[] = {ST->getBasePtr(), ST->getValue(), getP0(),
                           LeadChain};
          SDNode *StoreNode =
              CurDAG->getMachineNode(IA64::STFE, DL, MVT::Other, Ops);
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
