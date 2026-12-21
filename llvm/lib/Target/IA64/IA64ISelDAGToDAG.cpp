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
// Legacy and New Pass Manager (IA64DAGToDAGISelPass) pipelines.
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64ISelLowering.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64Subtarget.h"
#include "IA64TargetMachine.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/SelectionDAGISel.h"
#include "llvm/CodeGen/SelectionDAGNodes.h"
#include "llvm/IR/IntrinsicsIA64.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Support/MathExtras.h"
#include <cstdint>
#include <functional>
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
  SDValue getF0() { return CurDAG->getRegister(IA64::F0, MVT::f64); }

  SDValue emitCMPNode(SDNode *N, SDValue QP);
  SDValue emitFCMPNode(SDNode *N, SDValue QP, SDValue *OutChain = nullptr);
  void selectCMP(SDNode *N);
  void selectFCMP(SDNode *N);
  void selectStrictFCMP(SDNode *N);
  void selectPredAndOr(SDNode *N);
  void selectPredXor(SDNode *N);
  void selectCALL(SDNode *N, unsigned Opcode);
  bool isEligibleMulAddend(SDValue Addend, SDValue MulLHS, SDValue MulRHS,
                           bool StayingInFR) const;
  bool matchFusableMulAdd(SDValue V, bool StayingInFR, SDValue &MulLHS,
                          SDValue &MulRHS, SDValue &Addend) const;
  SDValue emitFRValue(SDValue V, const SDLoc &DL, unsigned Depth = 0);
  void selectIntMul(SDNode *N, unsigned XmaOpc, SDValue LHS, SDValue RHS);
  unsigned computeMinLeadingZeros(SDValue V) const;
  unsigned computeMinSignBits(SDValue V) const;
  unsigned getDemandedLowBits(const SDNode *N, unsigned Depth = 0) const;
  bool canSelectIntUnitMul(const SDNode *MulNode) const;
  bool selectIntUnitMul(SDNode *N, SDValue LHS, SDValue RHS);
  bool selectIntMulShift(SDNode *N, bool MaskedTo16);
  bool selectMulAdd(SDNode *N);
  bool selectIndexedLoad(LoadSDNode *LD);
  bool selectIndexedStore(StoreSDNode *ST);
  SDValue maybeSignExtendTruncStoreConst(SDValue Val, EVT MemVT,
                                         const SDLoc &DL);
  bool selectBitfieldAnd(SDNode *N);
  bool selectBitfieldShift(SDNode *N);
  bool isKnownZeroExtended(SDValue V, unsigned WidthBits) const;
  bool selectBytePack(SDNode *N);
  bool selectDep(SDNode *N);
  bool selectCombineOp(SDNode *N);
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

/// Match single-bit tests on integer comparisons:
///   1. `(and X, 1<<k) ==/!= 0` (including `(and (srl/sra X, sh), 1) ==/!= 0`).
///   2. `(and X, 1<<k) ==/!= (1<<k)`.
///   3. Sign-bit of `(sext_inreg X, i8/i16)` compared against 0 or -1.
static bool matchSingleBitCmp(SDValue LHS, SDValue RHS, ISD::CondCode CC,
                              SDValue &OutReg, unsigned &OutBit,
                              bool &OutTestSet) {
  auto matchAndMaskZero = [&](SDValue Val, bool TestSet) -> bool {
    if (Val.getOpcode() != ISD::AND)
      return false;
    SDValue A = Val.getOperand(0);
    SDValue B = Val.getOperand(1);
    if (isa<ConstantSDNode>(A))
      std::swap(A, B);
    auto *CN = dyn_cast<ConstantSDNode>(B);
    if (!CN)
      return false;
    uint64_t Mask = CN->getZExtValue();
    if (!isPowerOf2_64(Mask))
      return false;
    unsigned Bit = llvm::countr_zero(Mask);
    if (Bit == 0 &&
        (A.getOpcode() == ISD::SRL || A.getOpcode() == ISD::SRA)) {
      if (auto *Sh = dyn_cast<ConstantSDNode>(A.getOperand(1))) {
        if (Sh->getZExtValue() < 64) {
          Bit = static_cast<unsigned>(Sh->getZExtValue());
          A = A.getOperand(0);
        }
      }
    }
    OutReg = A;
    OutBit = Bit;
    OutTestSet = TestSet;
    return true;
  };

  if (CC == ISD::SETEQ || CC == ISD::SETNE) {
    SDValue Val =
        isNullConstant(LHS) ? RHS : (isNullConstant(RHS) ? LHS : SDValue());
    if (Val && matchAndMaskZero(Val, CC == ISD::SETNE))
      return true;
    // Also match `(and X, 1<<k) ==/!= (1<<k)`.
    SDValue AndNode;
    const ConstantSDNode *CmpCN = nullptr;
    if (LHS.getOpcode() == ISD::AND && isa<ConstantSDNode>(RHS)) {
      AndNode = LHS;
      CmpCN = cast<ConstantSDNode>(RHS);
    } else if (RHS.getOpcode() == ISD::AND && isa<ConstantSDNode>(LHS)) {
      AndNode = RHS;
      CmpCN = cast<ConstantSDNode>(LHS);
    }
    if (AndNode && CmpCN) {
      uint64_t CmpVal = CmpCN->getZExtValue();
      if (isPowerOf2_64(CmpVal)) {
        SDValue A = AndNode.getOperand(0);
        SDValue B = AndNode.getOperand(1);
        if (isa<ConstantSDNode>(A))
          std::swap(A, B);
        if (auto *MaskCN = dyn_cast<ConstantSDNode>(B)) {
          if (MaskCN->getZExtValue() == CmpVal) {
            unsigned Bit = llvm::countr_zero(CmpVal);
            if (Bit == 0 &&
                (A.getOpcode() == ISD::SRL || A.getOpcode() == ISD::SRA)) {
              if (auto *Sh = dyn_cast<ConstantSDNode>(A.getOperand(1))) {
                if (Sh->getZExtValue() < 64) {
                  Bit = static_cast<unsigned>(Sh->getZExtValue());
                  A = A.getOperand(0);
                }
              }
            }
            OutReg = A;
            OutBit = Bit;
            OutTestSet = (CC == ISD::SETEQ);
            return true;
          }
        }
      }
    }
    return false;
  }

  // Sign-bit test on `(sext_inreg X, i8/i16)` compared against 0 or -1.
  // Note: `i32` sign-bit is already lowered to UnitA `cmp4.lt X, r0` below.
  if (CC != ISD::SETLT && CC != ISD::SETGE && CC != ISD::SETGT &&
      CC != ISD::SETLE)
    return false;
  auto extractNarrowSext = [](SDValue V, SDValue &Inner,
                              unsigned &SignBit) -> bool {
    if (V.getOpcode() != ISD::SIGN_EXTEND_INREG)
      return false;
    EVT VT = cast<VTSDNode>(V.getOperand(1))->getVT();
    if (VT == MVT::i8) {
      Inner = V.getOperand(0);
      SignBit = 7;
      return true;
    }
    if (VT == MVT::i16) {
      Inner = V.getOperand(0);
      SignBit = 15;
      return true;
    }
    return false;
  };

  SDValue SextInner;
  unsigned SignBit = 0;
  const ConstantSDNode *CN = nullptr;
  ISD::CondCode NormCC = CC;
  if (extractNarrowSext(LHS, SextInner, SignBit) && isa<ConstantSDNode>(RHS)) {
    CN = cast<ConstantSDNode>(RHS);
  } else if (extractNarrowSext(RHS, SextInner, SignBit) &&
             isa<ConstantSDNode>(LHS)) {
    CN = cast<ConstantSDNode>(LHS);
    NormCC = ISD::getSetCCSwappedOperands(CC);
  }
  if (!CN)
    return false;
  int64_t CVal = CN->getSExtValue();
  if (CVal == 0 && (NormCC == ISD::SETLT || NormCC == ISD::SETGE)) {
    OutReg = SextInner;
    OutBit = SignBit;
    OutTestSet = (NormCC == ISD::SETLT);
    return true;
  }
  if (CVal == -1 && (NormCC == ISD::SETLE || NormCC == ISD::SETGT)) {
    OutReg = SextInner;
    OutBit = SignBit;
    OutTestSet = (NormCC == ISD::SETLE);
    return true;
  }
  return false;
}

/// Match `(trunc (and (srl/sra X, k), odd_mask) to i1)` -> single-bit test on
/// bit `k` of `X`.
static void matchTruncBitTest(SDValue Val, SDValue &OutReg, unsigned &OutBit) {
  SDValue Cur = Val;
  if (Cur.getOpcode() == ISD::AND) {
    SDValue A = Cur.getOperand(0);
    SDValue B = Cur.getOperand(1);
    if (isa<ConstantSDNode>(A))
      std::swap(A, B);
    if (auto *CN = dyn_cast<ConstantSDNode>(B)) {
      if ((CN->getZExtValue() & 1ULL) != 0)
        Cur = A;
    }
  }
  unsigned Bit = 0;
  if (Cur.getOpcode() == ISD::SRL || Cur.getOpcode() == ISD::SRA) {
    if (auto *Sh = dyn_cast<ConstantSDNode>(Cur.getOperand(1))) {
      if (Sh->getZExtValue() < 64) {
        Bit = static_cast<unsigned>(Sh->getZExtValue());
        Cur = Cur.getOperand(0);
      }
    }
  }
  if (Cur.getOpcode() == ISD::AND) {
    SDValue A = Cur.getOperand(0);
    SDValue B = Cur.getOperand(1);
    if (isa<ConstantSDNode>(A))
      std::swap(A, B);
    if (auto *CN = dyn_cast<ConstantSDNode>(B)) {
      if (((CN->getZExtValue() >> Bit) & 1ULL) != 0)
        Cur = A;
    }
  }
  OutReg = Cur;
  OutBit = Bit;
}

SDValue IA64DAGToDAGISel::emitCMPNode(SDNode *N, SDValue QP) {
  SDLoc DL(N);
  SDValue LHS = N->getOperand(0);
  SDValue RHS = N->getOperand(1);
  auto CC = static_cast<ISD::CondCode>(
      cast<ConstantSDNode>(N->getOperand(2))->getZExtValue());

  SDValue BitReg;
  unsigned BitPos = 0;
  bool TestSet = false;
  if (matchSingleBitCmp(LHS, RHS, CC, BitReg, BitPos, TestSet)) {
    // Bit 63 and bit 31 map to UnitA `cmp.lt.unc`/`cmp4.lt.unc` against r0
    // (4 issue slots/cycle vs UnitI `tbit`'s 2 slots/cycle).
    if (BitPos == 63) {
      SDNode *Cmp = CurDAG->getMachineNode(IA64::CMP_LT_UNC, DL, MVT::i1,
                                           MVT::i1, BitReg, getR0(), QP);
      return SDValue(Cmp, TestSet ? 0 : 1);
    }
    if (BitPos == 31) {
      SDNode *Cmp = CurDAG->getMachineNode(IA64::CMP4_LT_UNC, DL, MVT::i1,
                                           MVT::i1, BitReg, getR0(), QP);
      return SDValue(Cmp, TestSet ? 0 : 1);
    }
    SDNode *TBit = CurDAG->getMachineNode(IA64::TBIT_Z_UNC, DL, MVT::i1,
                                          MVT::i1, BitReg,
                                          getI64Imm(BitPos, DL), QP);
    return SDValue(TBit, TestSet ? 1 : 0);
  }

  // Narrow 32-bit compares to native cmp4.*.unc whenever both operands are
  // proven 32-bit sign-extended or zero-extended under the predicate's exact
  // semantics (Intel SDM Vol. 3):
  //   - Signed order (<, <=, >, >=): both operands must be signed 32-bit
  //     (sext_inreg i32 or ComputeNumSignBits >= 33).
  //   - Unsigned order (<u, <=u, >u, >=u): both operands must be unsigned
  //     32-bit (and x, 0xffffffff or MaskedValueIsZero(High32)).
  //   - Equality (==, !=): both operands must agree on signed-32 OR both must
  //     agree on unsigned-32. Never mix (sxt4 a) with (zxt4 b) unless both
  //     also lie in [0, 2^31 - 1] (where both predicates hold).
  // Always emit cmp4.* even without locally stripping an extension node so
  // sextloadi32 (selected to sxt4(ld4)) and cross-block extensions become
  // 32-bit-demanded for IA64OptExt.
  bool UseCmp4 = false;
  auto unwrapU32 = [&](SDValue V, bool &Stripped) -> SDValue {
    if (V.getOpcode() == ISD::AND) {
      SDValue A = V.getOperand(0);
      SDValue B = V.getOperand(1);
      if (isa<ConstantSDNode>(A))
        std::swap(A, B);
      if (auto *M = dyn_cast<ConstantSDNode>(B)) {
        if (M->getZExtValue() == 0xFFFFFFFFULL) {
          Stripped = true;
          return A;
        }
      }
    }
    if (CurDAG->MaskedValueIsZero(V, APInt(64, 0xFFFFFFFF00000000ULL)))
      return V;
    return SDValue();
  };
  auto unwrapS32 = [&](SDValue V, bool &Stripped) -> SDValue {
    if (V.getOpcode() == ISD::SIGN_EXTEND_INREG &&
        cast<VTSDNode>(V.getOperand(1))->getVT() == MVT::i32) {
      Stripped = true;
      return V.getOperand(0);
    }
    if (CurDAG->ComputeNumSignBits(V) >= 33)
      return V;
    return SDValue();
  };

  if (CC == ISD::SETLT || CC == ISD::SETGE || CC == ISD::SETGT ||
      CC == ISD::SETLE) {
    bool Stripped = false;
    SDValue L32 = unwrapS32(LHS, Stripped);
    SDValue R32 = unwrapS32(RHS, Stripped);
    if (L32 && R32) {
      LHS = L32;
      RHS = R32;
      UseCmp4 = true;
    }
  } else if (CC == ISD::SETULT || CC == ISD::SETUGE || CC == ISD::SETUGT ||
             CC == ISD::SETULE) {
    bool Stripped = false;
    SDValue L32 = unwrapU32(LHS, Stripped);
    SDValue R32 = unwrapU32(RHS, Stripped);
    if (L32 && R32) {
      LHS = L32;
      RHS = R32;
      UseCmp4 = true;
    }
  } else if (CC == ISD::SETEQ || CC == ISD::SETNE) {
    bool StrippedU = false;
    SDValue LU = unwrapU32(LHS, StrippedU);
    SDValue RU = unwrapU32(RHS, StrippedU);
    bool StrippedS = false;
    SDValue LS = unwrapS32(LHS, StrippedS);
    SDValue RS = unwrapS32(RHS, StrippedS);
    bool ValidU = static_cast<bool>(LU && RU);
    bool ValidS = static_cast<bool>(LS && RS);
    if (ValidU && (!ValidS || (StrippedU && !StrippedS))) {
      LHS = LU;
      RHS = RU;
      UseCmp4 = true;
    } else if (ValidS) {
      LHS = LS;
      RHS = RS;
      UseCmp4 = true;
    }
  }

  // Emit .unc by default for unconditional (p0) compares: semantically
  // identical to normal compare when qp == p0 and directly exposes clean
  // predicate partitions for downstream PPG analysis and hyperblock formation.
  static constexpr unsigned CmpOpc[2][3][2] = {
      {{IA64::CMP_EQ_UNC, IA64::CMP_EQ_UNC_IMM},
       {IA64::CMP_LT_UNC, IA64::CMP_LT_UNC_IMM},
       {IA64::CMP_LTU_UNC, IA64::CMP_LTU_UNC_IMM}},
      {{IA64::CMP4_EQ_UNC, IA64::CMP4_EQ_UNC_IMM},
       {IA64::CMP4_LT_UNC, IA64::CMP4_LT_UNC_IMM},
       {IA64::CMP4_LTU_UNC, IA64::CMP4_LTU_UNC_IMM}},
  };
  unsigned Kind = 0;   // 0 = EQ, 1 = LT, 2 = LTU
  unsigned ResIdx = 0; // 0 = p1 (true), 1 = p2 (complement)
  bool Commutative = false;
  switch (CC) {
  case ISD::SETEQ:
    Kind = 0;
    ResIdx = 0;
    Commutative = true;
    break;
  case ISD::SETNE:
    Kind = 0;
    ResIdx = 1;
    Commutative = true;
    break;
  case ISD::SETLT:
    Kind = 1;
    ResIdx = 0;
    break;
  case ISD::SETGE:
    Kind = 1;
    ResIdx = 1;
    break;
  case ISD::SETGT:
    std::swap(LHS, RHS);
    Kind = 1;
    ResIdx = 0;
    break;
  case ISD::SETLE:
    std::swap(LHS, RHS);
    Kind = 1;
    ResIdx = 1;
    break;
  case ISD::SETULT:
    Kind = 2;
    ResIdx = 0;
    break;
  case ISD::SETUGE:
    Kind = 2;
    ResIdx = 1;
    break;
  case ISD::SETUGT:
    std::swap(LHS, RHS);
    Kind = 2;
    ResIdx = 0;
    break;
  case ISD::SETULE:
    std::swap(LHS, RHS);
    Kind = 2;
    ResIdx = 1;
    break;
  default:
    llvm_unreachable("Unexpected integer condition code in IA64ISD::CMP");
  }
  unsigned RegOpc = CmpOpc[UseCmp4][Kind][0];
  unsigned ImmOpc = CmpOpc[UseCmp4][Kind][1];

  auto getCmpImm8 = [&](const ConstantSDNode *CN, int64_t &OutImm) -> bool {
    int64_t Val = UseCmp4 ? SignExtend64<32>(CN->getZExtValue())
                          : CN->getSExtValue();
    if (!isInt<8>(Val))
      return false;
    OutImm = Val;
    return true;
  };
  // Fold RHS constant in non-commutative ordering:
  //   LHS <  C  <=>  !((C - 1) <  LHS)  for signed C in [-127, 128]
  //   LHS <u C  <=>  !((C - 1) <u LHS)  for unsigned C != 0 with (C - 1) in imm8
  auto getCmpRhsImm8 = [&](const ConstantSDNode *CN, int64_t &OutImm) -> bool {
    if (Kind == 1) {
      int64_t Val = UseCmp4 ? SignExtend64<32>(CN->getZExtValue())
                            : CN->getSExtValue();
      // 0 is already free as hardwired r0 (`cmp.lt x, r0`), so only fold
      // non-zero constants that would otherwise require materialization.
      if (Val == 0 || Val < -127 || Val > 128)
        return false;
      OutImm = Val - 1;
      return true;
    }
    if (Kind == 2) {
      if (UseCmp4) {
        uint32_t U = static_cast<uint32_t>(CN->getZExtValue());
        if (U == 0)
          return false;
        int64_t ImmVal = SignExtend64<32>(static_cast<uint64_t>(U - 1));
        if (!isInt<8>(ImmVal))
          return false;
        OutImm = ImmVal;
        return true;
      }
      uint64_t U = CN->getZExtValue();
      if (U == 0)
        return false;
      int64_t ImmVal = static_cast<int64_t>(U - 1);
      if (!isInt<8>(ImmVal))
        return false;
      OutImm = ImmVal;
      return true;
    }
    return false;
  };

  int64_t Imm = 0;
  if (Commutative && !isa<ConstantSDNode>(LHS)) {
    if (auto *CN = dyn_cast<ConstantSDNode>(RHS)) {
      if (getCmpImm8(CN, Imm))
        std::swap(LHS, RHS);
    }
  }

  SDNode *Cmp = nullptr;
  if (auto *CN = dyn_cast<ConstantSDNode>(LHS)) {
    if (getCmpImm8(CN, Imm))
      Cmp = CurDAG->getMachineNode(ImmOpc, DL, MVT::i1, MVT::i1,
                                   getI64Imm(Imm, DL), RHS, QP);
  }
  if (!Cmp && !Commutative) {
    if (auto *CN = dyn_cast<ConstantSDNode>(RHS)) {
      if (getCmpRhsImm8(CN, Imm)) {
        Cmp = CurDAG->getMachineNode(ImmOpc, DL, MVT::i1, MVT::i1,
                                     getI64Imm(Imm, DL), LHS, QP);
        ResIdx ^= 1;
      }
    }
  }
  if (!Cmp)
    Cmp = CurDAG->getMachineNode(RegOpc, DL, MVT::i1, MVT::i1, LHS, RHS, QP);
  return SDValue(Cmp, ResIdx);
}

void IA64DAGToDAGISel::selectCMP(SDNode *N) {
  SDValue Res = emitCMPNode(N, getP0());
  ReplaceUses(SDValue(N, 0), Res);
  CurDAG->RemoveDeadNode(N);
}

SDValue IA64DAGToDAGISel::emitFCMPNode(SDNode *N, SDValue QP,
                                       SDValue *OutChain) {
  SDLoc DL(N);
  bool IsStrict = N->getOpcode() == IA64ISD::STRICT_FCMP;
  SDValue Chain = IsStrict ? N->getOperand(0) : SDValue();
  SDValue LHS = N->getOperand(IsStrict ? 1 : 0);
  SDValue RHS = N->getOperand(IsStrict ? 2 : 1);
  auto CC = static_cast<ISD::CondCode>(
      cast<ConstantSDNode>(N->getOperand(IsStrict ? 3 : 2))->getZExtValue());

  unsigned Opc = IA64::FCMP_EQ_UNC_S0;
  unsigned ResIdx = 0;
  switch (CC) {
  case ISD::SETOEQ:
  case ISD::SETEQ:
    Opc = IA64::FCMP_EQ_UNC_S0;
    ResIdx = 0;
    break;
  case ISD::SETUNE:
  case ISD::SETNE:
    Opc = IA64::FCMP_EQ_UNC_S0;
    ResIdx = 1;
    break;
  case ISD::SETOLT:
  case ISD::SETLT:
    Opc = IA64::FCMP_LT_UNC_S0;
    ResIdx = 0;
    break;
  case ISD::SETUGE:
    Opc = IA64::FCMP_LT_UNC_S0;
    ResIdx = 1;
    break;
  case ISD::SETOLE:
  case ISD::SETLE:
    Opc = IA64::FCMP_LE_UNC_S0;
    ResIdx = 0;
    break;
  case ISD::SETUGT:
    Opc = IA64::FCMP_LE_UNC_S0;
    ResIdx = 1;
    break;
  case ISD::SETOGT:
  case ISD::SETGT:
    std::swap(LHS, RHS);
    Opc = IA64::FCMP_LT_UNC_S0;
    ResIdx = 0;
    break;
  case ISD::SETULE:
    std::swap(LHS, RHS);
    Opc = IA64::FCMP_LT_UNC_S0;
    ResIdx = 1;
    break;
  case ISD::SETOGE:
  case ISD::SETGE:
    std::swap(LHS, RHS);
    Opc = IA64::FCMP_LE_UNC_S0;
    ResIdx = 0;
    break;
  case ISD::SETULT:
    std::swap(LHS, RHS);
    Opc = IA64::FCMP_LE_UNC_S0;
    ResIdx = 1;
    break;
  case ISD::SETUO:
    Opc = IA64::FCMP_UNORD_UNC_S0;
    ResIdx = 0;
    break;
  case ISD::SETO:
    Opc = IA64::FCMP_UNORD_UNC_S0;
    ResIdx = 1;
    break;
  default:
    llvm_unreachable("Unexpected FP condition code in IA64ISD::FCMP");
  }

  if (IsStrict) {
    SDVTList VTs = CurDAG->getVTList(MVT::i1, MVT::i1, MVT::Other);
    SDValue Ops[] = {LHS, RHS, QP, Chain};
    SDNode *Cmp = CurDAG->getMachineNode(Opc, DL, VTs, Ops);
    if (OutChain)
      *OutChain = SDValue(Cmp, 2);
    return SDValue(Cmp, ResIdx);
  }
  SDNode *Cmp = CurDAG->getMachineNode(Opc, DL, MVT::i1, MVT::i1, LHS, RHS, QP);
  return SDValue(Cmp, ResIdx);
}

void IA64DAGToDAGISel::selectFCMP(SDNode *N) {
  SDValue Res = emitFCMPNode(N, getP0());
  ReplaceUses(SDValue(N, 0), Res);
  CurDAG->RemoveDeadNode(N);
}

void IA64DAGToDAGISel::selectStrictFCMP(SDNode *N) {
  SDValue OutChain;
  SDValue Res = emitFCMPNode(N, getP0(), &OutChain);
  ReplaceUses(SDValue(N, 0), Res);
  ReplaceUses(SDValue(N, 1), OutChain);
  CurDAG->RemoveDeadNode(N);
}

void IA64DAGToDAGISel::selectPredXor(SDNode *N) {
  SDLoc DL(N);
  SDValue LHS = N->getOperand(0);
  SDValue RHS = N->getOperand(1);
  if (isNullConstant(RHS)) {
    ReplaceUses(SDValue(N, 0), LHS);
    CurDAG->RemoveDeadNode(N);
    return;
  }
  if (isNullConstant(LHS)) {
    ReplaceUses(SDValue(N, 0), RHS);
    CurDAG->RemoveDeadNode(N);
    return;
  }
  if (isOneConstant(LHS))
    std::swap(LHS, RHS);
  if (isOneConstant(RHS)) {
    if (LHS.getOpcode() == IA64ISD::CMP && LHS.hasOneUse()) {
      SDValue Res = emitCMPNode(LHS.getNode(), getP0());
      ReplaceUses(SDValue(N, 0), SDValue(Res.getNode(), 1 - Res.getResNo()));
      CurDAG->RemoveDeadNode(N);
      return;
    }
    if (LHS.getOpcode() == IA64ISD::FCMP && LHS.hasOneUse()) {
      SDValue Res = emitFCMPNode(LHS.getNode(), getP0());
      ReplaceUses(SDValue(N, 0), SDValue(Res.getNode(), 1 - Res.getResNo()));
      CurDAG->RemoveDeadNode(N);
      return;
    }
    // Compute `!LHS` directly in predicate registers:
    //   cmp.eq.unc pNot, p0 = r0, r0      (pNot = 1, zero dependency)
    //   (LHS) cmp.ne.and pNot, p0 = r0, r0 (clears pNot if LHS == 1)
    SDNode *One = CurDAG->getMachineNode(IA64::CMP_EQ_UNC, DL, MVT::i1, MVT::i1,
                                         getR0(), getR0(), getP0());
    CurDAG->SelectNodeTo(N, IA64::PSEUDO_PAR_PRED, MVT::i1, SDValue(One, 0),
                         LHS, getI64Imm(IA64::CMP_NE_AND, DL));
    return;
  }
  // General `A ^ B` on two arbitrary MVT::i1 predicates: materialize 0/1 in
  // GRs and compare `rA != rB`.
  SDValue OneVal(CurDAG->getMachineNode(IA64::ADDS, DL, MVT::i64,
                                        getI64Imm(1, DL), getR0(), getP0()),
                 0);
  SDValue ZeroVal =
      CurDAG->getCopyFromReg(CurDAG->getEntryNode(), DL, IA64::R0, MVT::i64);
  SDValue ExtL(CurDAG->getMachineNode(IA64::PSEUDO_SELECT_GR, DL, MVT::i64, LHS,
                                      OneVal, ZeroVal),
               0);
  SDValue ExtR(CurDAG->getMachineNode(IA64::PSEUDO_SELECT_GR, DL, MVT::i64, RHS,
                                      OneVal, ZeroVal),
               0);
  SDNode *Cmp = CurDAG->getMachineNode(IA64::CMP_EQ_UNC, DL, MVT::i1, MVT::i1,
                                       ExtL, ExtR, getP0());
  ReplaceUses(SDValue(N, 0), SDValue(Cmp, 1));
  CurDAG->RemoveDeadNode(N);
}

void IA64DAGToDAGISel::selectPredAndOr(SDNode *N) {
  SDLoc DL(N);
  const unsigned RootOpc = N->getOpcode();
  const bool IsOr = (RootOpc == ISD::OR);

  // Flatten associative tree of same-opcode MVT::i1 nodes (preserving order,
  // stopping at multi-use intermediate nodes to avoid duplicating subtrees).
  SmallVector<SDValue, 16> Leaves;
  SmallVector<SDValue, 16> Stack;
  Stack.push_back(N->getOperand(1));
  Stack.push_back(N->getOperand(0));
  while (!Stack.empty()) {
    SDValue Cur = Stack.pop_back_val();
    if (Cur.getOpcode() == RootOpc && Cur.getValueType() == MVT::i1 &&
        Cur.hasOneUse() && Leaves.size() + Stack.size() < 16) {
      Stack.push_back(Cur.getOperand(1));
      Stack.push_back(Cur.getOperand(0));
      continue;
    }
    if (auto *CN = dyn_cast<ConstantSDNode>(Cur)) {
      bool Val = CN->getZExtValue() != 0;
      if (Val == IsOr) {
        // Short-circuit constant: `... || 1 -> 1`, `... && 0 -> 0`.
        SDNode *C = CurDAG->getMachineNode(IA64::CMP_EQ_UNC, DL, MVT::i1,
                                           MVT::i1, getR0(), getR0(), getP0());
        ReplaceUses(SDValue(N, 0), SDValue(C, Val ? 0 : 1));
        CurDAG->RemoveDeadNode(N);
        return;
      }
      // Identity constant: `x || 0 -> x`, `x && 1 -> x`.
      continue;
    }
    if (!llvm::is_contained(Leaves, Cur))
      Leaves.push_back(Cur);
  }

  if (Leaves.empty()) {
    // All leaves were identity constants (`0` for OR, `1` for AND).
    SDNode *C = CurDAG->getMachineNode(IA64::CMP_EQ_UNC, DL, MVT::i1, MVT::i1,
                                       getR0(), getR0(), getP0());
    ReplaceUses(SDValue(N, 0), SDValue(C, IsOr ? 1 : 0));
    CurDAG->RemoveDeadNode(N);
    return;
  }
  if (Leaves.size() == 1) {
    ReplaceUses(SDValue(N, 0), Leaves[0]);
    CurDAG->RemoveDeadNode(N);
    return;
  }

  enum class LeafKind : uint8_t {
    CmpRR,
    CmpImm,
    CmpZ,
    TBit,
    NonParCmp,
    NonParFCmp,
    OpaquePred,
  };
  struct ClassifiedLeaf {
    SDValue Orig;
    LeafKind Kind = LeafKind::OpaquePred;
    unsigned ParOpc = 0;
    SDValue OpA;
    SDValue OpB;
    int64_t Imm = 0;
  };

  auto unwrapU32 = [&](SDValue V, bool &Stripped) -> SDValue {
    if (V.getOpcode() == ISD::AND) {
      SDValue A = V.getOperand(0);
      SDValue B = V.getOperand(1);
      if (isa<ConstantSDNode>(A))
        std::swap(A, B);
      if (auto *M = dyn_cast<ConstantSDNode>(B)) {
        if (M->getZExtValue() == 0xFFFFFFFFULL) {
          Stripped = true;
          return A;
        }
      }
    }
    if (CurDAG->MaskedValueIsZero(V, APInt(64, 0xFFFFFFFF00000000ULL)))
      return V;
    return SDValue();
  };
  auto unwrapS32 = [&](SDValue V, bool &Stripped) -> SDValue {
    if (V.getOpcode() == ISD::SIGN_EXTEND_INREG &&
        cast<VTSDNode>(V.getOperand(1))->getVT() == MVT::i32) {
      Stripped = true;
      return V.getOperand(0);
    }
    if (CurDAG->ComputeNumSignBits(V) >= 33)
      return V;
    return SDValue();
  };

  auto classifyBitLeaf = [&](SDValue Orig, SDValue BitReg, unsigned BitPos,
                             bool TestSet) -> ClassifiedLeaf {
    ClassifiedLeaf CL;
    CL.Orig = Orig;
    if (BitPos == 63) {
      CL.Kind = LeafKind::CmpZ;
      CL.OpA = BitReg;
      CL.ParOpc = IsOr ? (TestSet ? IA64::CMP_GT_OR_Z : IA64::CMP_LE_OR_Z)
                       : (TestSet ? IA64::CMP_GT_AND_Z : IA64::CMP_LE_AND_Z);
      return CL;
    }
    if (BitPos == 31) {
      CL.Kind = LeafKind::CmpZ;
      CL.OpA = BitReg;
      CL.ParOpc = IsOr ? (TestSet ? IA64::CMP4_GT_OR_Z : IA64::CMP4_LE_OR_Z)
                       : (TestSet ? IA64::CMP4_GT_AND_Z : IA64::CMP4_LE_AND_Z);
      return CL;
    }
    CL.Kind = LeafKind::TBit;
    CL.OpA = BitReg;
    CL.Imm = BitPos;
    CL.ParOpc = IsOr ? (TestSet ? IA64::TBIT_NZ_OR : IA64::TBIT_Z_OR)
                     : (TestSet ? IA64::TBIT_NZ_AND : IA64::TBIT_Z_AND);
    return CL;
  };

  auto classifyLeaf = [&](SDValue L) -> ClassifiedLeaf {
    ClassifiedLeaf CL;
    CL.Orig = L;

    if (L.getOpcode() == ISD::TRUNCATE &&
        L.getOperand(0).getValueType() == MVT::i64) {
      SDValue BitReg;
      unsigned BitPos = 0;
      matchTruncBitTest(L.getOperand(0), BitReg, BitPos);
      return classifyBitLeaf(L, BitReg, BitPos, /*TestSet=*/true);
    }

    if (L.getOpcode() == IA64ISD::FCMP) {
      if (L.hasOneUse())
        CL.Kind = LeafKind::NonParFCmp;
      return CL;
    }

    if (L.getOpcode() != IA64ISD::CMP)
      return CL;

    SDValue LHS = L.getOperand(0);
    SDValue RHS = L.getOperand(1);
    auto CC = static_cast<ISD::CondCode>(
        cast<ConstantSDNode>(L.getOperand(2))->getZExtValue());

    // Single-bit or narrow sign-bit test -> parallel tbit / cmp*_z.
    SDValue BitReg;
    unsigned BitPos = 0;
    bool TestSet = false;
    if (matchSingleBitCmp(LHS, RHS, CC, BitReg, BitPos, TestSet))
      return classifyBitLeaf(L, BitReg, BitPos, TestSet);

    // Narrow 32-bit comparisons identically to emitCMPNode.
    bool UseCmp4 = false;
    if (CC == ISD::SETLT || CC == ISD::SETGE || CC == ISD::SETGT ||
        CC == ISD::SETLE) {
      bool Stripped = false;
      SDValue L32 = unwrapS32(LHS, Stripped);
      SDValue R32 = unwrapS32(RHS, Stripped);
      if (L32 && R32) {
        LHS = L32;
        RHS = R32;
        UseCmp4 = true;
      }
    } else if (CC == ISD::SETULT || CC == ISD::SETUGE || CC == ISD::SETUGT ||
               CC == ISD::SETULE) {
      bool Stripped = false;
      SDValue L32 = unwrapU32(LHS, Stripped);
      SDValue R32 = unwrapU32(RHS, Stripped);
      if (L32 && R32) {
        LHS = L32;
        RHS = R32;
        UseCmp4 = true;
      }
    } else if (CC == ISD::SETEQ || CC == ISD::SETNE) {
      bool StrippedU = false;
      SDValue LU = unwrapU32(LHS, StrippedU);
      SDValue RU = unwrapU32(RHS, StrippedU);
      bool StrippedS = false;
      SDValue LS = unwrapS32(LHS, StrippedS);
      SDValue RS = unwrapS32(RHS, StrippedS);
      bool ValidU = static_cast<bool>(LU && RU);
      bool ValidS = static_cast<bool>(LS && RS);
      if (ValidU && (!ValidS || (StrippedU && !StrippedS))) {
        LHS = LU;
        RHS = RU;
        UseCmp4 = true;
      } else if (ValidS) {
        LHS = LS;
        RHS = RS;
        UseCmp4 = true;
      }
    }

    auto makeEqPar = [&](bool IsEq, SDValue A, SDValue B) -> ClassifiedLeaf {
      ClassifiedLeaf Out;
      Out.Orig = L;
      auto getImm8 = [&](const ConstantSDNode *CN, int64_t &Val) -> bool {
        int64_t V = UseCmp4 ? SignExtend64<32>(CN->getZExtValue())
                            : CN->getSExtValue();
        if (!isInt<8>(V))
          return false;
        Val = V;
        return true;
      };
      int64_t Imm = 0;
      if (!isa<ConstantSDNode>(A)) {
        if (auto *CN = dyn_cast<ConstantSDNode>(B)) {
          if (getImm8(CN, Imm))
            std::swap(A, B);
        }
      }
      if (auto *CN = dyn_cast<ConstantSDNode>(A)) {
        if (getImm8(CN, Imm)) {
          Out.Kind = LeafKind::CmpImm;
          Out.Imm = Imm;
          Out.OpA = B;
          Out.ParOpc =
              UseCmp4
                  ? (IsOr ? (IsEq ? IA64::CMP4_EQ_OR_IMM : IA64::CMP4_NE_OR_IMM)
                          : (IsEq ? IA64::CMP4_EQ_AND_IMM
                                  : IA64::CMP4_NE_AND_IMM))
                  : (IsOr ? (IsEq ? IA64::CMP_EQ_OR_IMM : IA64::CMP_NE_OR_IMM)
                          : (IsEq ? IA64::CMP_EQ_AND_IMM
                                  : IA64::CMP_NE_AND_IMM));
          return Out;
        }
      }
      Out.Kind = LeafKind::CmpRR;
      Out.OpA = A;
      Out.OpB = B;
      Out.ParOpc =
          UseCmp4
              ? (IsOr ? (IsEq ? IA64::CMP4_EQ_OR : IA64::CMP4_NE_OR)
                      : (IsEq ? IA64::CMP4_EQ_AND : IA64::CMP4_NE_AND))
              : (IsOr ? (IsEq ? IA64::CMP_EQ_OR : IA64::CMP_NE_OR)
                      : (IsEq ? IA64::CMP_EQ_AND : IA64::CMP_NE_AND));
      return Out;
    };

    // Equality / inequality: always parallel-eligible (FmtA6 / FmtA8).
    if (CC == ISD::SETEQ || CC == ISD::SETNE)
      return makeEqPar(CC == ISD::SETEQ, LHS, RHS);

    // Signed inequality against 0, -1, or 1 -> Format A7 (`r0 <rel> r3`).
    if (CC == ISD::SETLT || CC == ISD::SETGE || CC == ISD::SETGT ||
        CC == ISD::SETLE) {
      SDValue RegOp;
      const ConstantSDNode *CN = nullptr;
      ISD::CondCode ZeroRelCC = CC;
      if (auto *LC = dyn_cast<ConstantSDNode>(LHS)) {
        CN = LC;
        RegOp = RHS;
      } else if (auto *RC = dyn_cast<ConstantSDNode>(RHS)) {
        CN = RC;
        RegOp = LHS;
        ZeroRelCC = ISD::getSetCCSwappedOperands(CC);
      }
      if (CN) {
        int64_t CVal = UseCmp4 ? SignExtend64<32>(CN->getZExtValue())
                               : CN->getSExtValue();
        // Normalize `C <ZeroRelCC> RegOp` to `0 <Rel> RegOp`:
        //   0: GT (r<0), 1: LE (r>=0), 2: GE (r<=0), 3: LT (r>0).
        int ZeroRel = -1;
        if (CVal == 0) {
          switch (ZeroRelCC) {
          case ISD::SETGT: ZeroRel = 0; break;
          case ISD::SETLE: ZeroRel = 1; break;
          case ISD::SETGE: ZeroRel = 2; break;
          case ISD::SETLT: ZeroRel = 3; break;
          default: break;
          }
        } else if (CVal == -1) {
          if (ZeroRelCC == ISD::SETGE) ZeroRel = 0;      // -1 >= r <=> 0 > r
          else if (ZeroRelCC == ISD::SETLT) ZeroRel = 1; // -1 <  r <=> 0 <= r
        } else if (CVal == 1) {
          if (ZeroRelCC == ISD::SETGT) ZeroRel = 2;      //  1 >  r <=> 0 >= r
          else if (ZeroRelCC == ISD::SETLE) ZeroRel = 3; //  1 <= r <=> 0 <  r
        }
        if (ZeroRel >= 0) {
          static constexpr unsigned ZOpcs[2][2][4] = {
              {{IA64::CMP_GT_AND_Z, IA64::CMP_LE_AND_Z, IA64::CMP_GE_AND_Z,
                IA64::CMP_LT_AND_Z},
               {IA64::CMP_GT_OR_Z, IA64::CMP_LE_OR_Z, IA64::CMP_GE_OR_Z,
                IA64::CMP_LT_OR_Z}},
              {{IA64::CMP4_GT_AND_Z, IA64::CMP4_LE_AND_Z, IA64::CMP4_GE_AND_Z,
                IA64::CMP4_LT_AND_Z},
               {IA64::CMP4_GT_OR_Z, IA64::CMP4_LE_OR_Z, IA64::CMP4_GE_OR_Z,
                IA64::CMP4_LT_OR_Z}},
          };
          CL.Kind = LeafKind::CmpZ;
          CL.OpA = RegOp;
          CL.ParOpc = ZOpcs[UseCmp4][IsOr][ZeroRel];
          return CL;
        }
      }
    }

    // Unsigned inequality against 0 or 1 reduces to eq/ne 0 (FmtA8).
    if (CC == ISD::SETULT || CC == ISD::SETUGE || CC == ISD::SETUGT ||
        CC == ISD::SETULE) {
      SDValue RegOp;
      const ConstantSDNode *CN = nullptr;
      ISD::CondCode NormCC = CC;
      if (auto *LC = dyn_cast<ConstantSDNode>(LHS)) {
        CN = LC;
        RegOp = RHS;
      } else if (auto *RC = dyn_cast<ConstantSDNode>(RHS)) {
        CN = RC;
        RegOp = LHS;
        NormCC = ISD::getSetCCSwappedOperands(CC);
      }
      if (CN) {
        uint64_t UVal = UseCmp4 ? static_cast<uint32_t>(CN->getZExtValue())
                                : CN->getZExtValue();
        if (UVal == 0 && (NormCC == ISD::SETULT || NormCC == ISD::SETUGE)) {
          // 0 <u r <=> r != 0; 0 >=u r <=> r == 0.
          SDValue Zero = CurDAG->getConstant(0, DL, MVT::i64);
          return makeEqPar(NormCC == ISD::SETUGE, Zero, RegOp);
        }
        if (UVal == 1 && (NormCC == ISD::SETUGT || NormCC == ISD::SETULE)) {
          // 1 >u r <=> r == 0; 1 <=u r <=> r != 0.
          SDValue Zero = CurDAG->getConstant(0, DL, MVT::i64);
          return makeEqPar(NormCC == ISD::SETUGT, Zero, RegOp);
        }
      }
    }

    if (L.hasOneUse())
      CL.Kind = LeafKind::NonParCmp;
    return CL;
  };

  SmallVector<ClassifiedLeaf, 16> Items;
  Items.reserve(Leaves.size());
  for (SDValue L : Leaves)
    Items.push_back(classifyLeaf(L));

  // Pick optimal anchor leaf:
  //   1) OpaquePred (already computed in a PR, 0 extra ops to anchor)
  //   2) NonParCmp / NonParFCmp (runs as normal `.unc` anchor so parallel
  //      leaves combine onto it)
  //   3) Leaves[0] (emitted as normal `.unc`; IA64VLIWBundlerScheduler's
  //      promoteParallelCompareInits promotes it when preceded by local work).
  unsigned AnchorIdx = 0;
  bool FoundAnchor = false;
  for (unsigned I = 0; I < Items.size(); ++I) {
    if (Items[I].Kind == LeafKind::OpaquePred) {
      AnchorIdx = I;
      FoundAnchor = true;
      break;
    }
  }
  if (!FoundAnchor) {
    for (unsigned I = 0; I < Items.size(); ++I) {
      if (Items[I].Kind == LeafKind::NonParCmp ||
          Items[I].Kind == LeafKind::NonParFCmp) {
        AnchorIdx = I;
        FoundAnchor = true;
        break;
      }
    }
  }

  auto emitStandalone = [&](const ClassifiedLeaf &CL, SDValue QP) -> SDValue {
    SDValue Orig = CL.Orig;
    if (Orig.getOpcode() == IA64ISD::CMP)
      return emitCMPNode(Orig.getNode(), QP);
    if (Orig.getOpcode() == IA64ISD::FCMP)
      return emitFCMPNode(Orig.getNode(), QP);
    if (Orig.getOpcode() == ISD::TRUNCATE &&
        Orig.getOperand(0).getValueType() == MVT::i64) {
      SDValue BitReg;
      unsigned BitPos = 0;
      matchTruncBitTest(Orig.getOperand(0), BitReg, BitPos);
      if (BitPos == 63) {
        SDNode *Cmp = CurDAG->getMachineNode(IA64::CMP_LT_UNC, DL, MVT::i1,
                                             MVT::i1, BitReg, getR0(), QP);
        return SDValue(Cmp, 0);
      }
      if (BitPos == 31) {
        SDNode *Cmp = CurDAG->getMachineNode(IA64::CMP4_LT_UNC, DL, MVT::i1,
                                             MVT::i1, BitReg, getR0(), QP);
        return SDValue(Cmp, 0);
      }
      SDNode *TBit = CurDAG->getMachineNode(IA64::TBIT_Z_UNC, DL, MVT::i1,
                                            MVT::i1, BitReg,
                                            getI64Imm(BitPos, DL), QP);
      return SDValue(TBit, 1);
    }
    return Orig;
  };

  SDValue Acc = emitStandalone(Items[AnchorIdx], getP0());

  // In AND mode, chain any additional single-use NonParCmp / NonParFCmp first
  // via predicated `.unc` (`(Acc) cmp.unc pNext, p0 = ...`) so all trailing
  // parallel `cmp.*.and` / `tbit.*.and` leaves target the final accumulator
  // and co-issue in one cycle.
  if (!IsOr) {
    for (unsigned I = 0; I < Items.size(); ++I) {
      if (I == AnchorIdx)
        continue;
      if (Items[I].Kind == LeafKind::NonParCmp ||
          Items[I].Kind == LeafKind::NonParFCmp) {
        Acc = emitStandalone(Items[I], Acc);
      }
    }
  }

  for (unsigned I = 0; I < Items.size(); ++I) {
    if (I == AnchorIdx)
      continue;
    const ClassifiedLeaf &CL = Items[I];
    switch (CL.Kind) {
    case LeafKind::CmpRR:
      Acc = SDValue(
          CurDAG->getMachineNode(IA64::PSEUDO_PAR_CMP_RR, DL, MVT::i1,
                                 {Acc, CL.OpA, CL.OpB,
                                  getI64Imm(CL.ParOpc, DL)}),
          0);
      break;
    case LeafKind::CmpImm:
      Acc = SDValue(CurDAG->getMachineNode(
                        IA64::PSEUDO_PAR_CMP_IR, DL, MVT::i1,
                        {Acc, getI64Imm(CL.Imm, DL), CL.OpA,
                         getI64Imm(CL.ParOpc, DL)}),
                    0);
      break;
    case LeafKind::CmpZ:
      Acc = SDValue(CurDAG->getMachineNode(IA64::PSEUDO_PAR_CMP_Z, DL, MVT::i1,
                                           Acc, CL.OpA,
                                           getI64Imm(CL.ParOpc, DL)),
                    0);
      break;
    case LeafKind::TBit:
      Acc = SDValue(CurDAG->getMachineNode(
                        IA64::PSEUDO_PAR_TBIT, DL, MVT::i1,
                        {Acc, CL.OpA, getI64Imm(CL.Imm, DL),
                         getI64Imm(CL.ParOpc, DL)}),
                    0);
      break;
    case LeafKind::NonParCmp:
    case LeafKind::NonParFCmp:
      if (IsOr) {
        SDValue Q = emitStandalone(CL, getP0());
        Acc = SDValue(CurDAG->getMachineNode(IA64::PSEUDO_PAR_PRED, DL, MVT::i1,
                                             Acc, Q,
                                             getI64Imm(IA64::CMP_EQ_OR, DL)),
                      0);
      }
      break;
    case LeafKind::OpaquePred:
      if (IsOr) {
        Acc = SDValue(CurDAG->getMachineNode(IA64::PSEUDO_PAR_PRED, DL, MVT::i1,
                                             Acc, CL.Orig,
                                             getI64Imm(IA64::CMP_EQ_OR, DL)),
                      0);
      } else {
        SDNode *One = CurDAG->getMachineNode(IA64::CMP_EQ_UNC, DL, MVT::i1,
                                             MVT::i1, getR0(), getR0(), getP0());
        SDValue NotQ(CurDAG->getMachineNode(IA64::PSEUDO_PAR_PRED, DL, MVT::i1,
                                            SDValue(One, 0), CL.Orig,
                                            getI64Imm(IA64::CMP_NE_AND, DL)),
                     0);
        Acc = SDValue(CurDAG->getMachineNode(IA64::PSEUDO_PAR_PRED, DL, MVT::i1,
                                             Acc, NotQ,
                                             getI64Imm(IA64::CMP_NE_AND, DL)),
                      0);
      }
      break;
    }
  }

  ReplaceUses(SDValue(N, 0), Acc);
  CurDAG->RemoveDeadNode(N);
}

void IA64DAGToDAGISel::selectCALL(SDNode *N, unsigned Opcode) {
  SDLoc DL(N);
  // Extract any MemSDNode MMO before morphing or replacing N.
  MachineMemOperand *MMO = nullptr;
  if (auto *MN = dyn_cast<MemSDNode>(N))
    MMO = MN->getMemOperand();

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

  const bool IsTail =
      Opcode == IA64::PSEUDO_TAIL_CALL || Opcode == IA64::PSEUDO_TAIL_CALL_IND;

  if (MMO) {
    // Allocate a fresh MachineSDNode rather than morphing MemSDNode in place so
    // SDNodeBits.IsMemIntrinsic is never left stale on the MachineSDNode.
    SDVTList VTs = IsTail ? CurDAG->getVTList(MVT::Other)
                          : CurDAG->getVTList(MVT::Other, MVT::Glue);
    MachineSDNode *Res = CurDAG->getMachineNode(Opcode, DL, VTs, Ops);
    CurDAG->setNodeMemRefs(Res, {MMO});
    ReplaceUses(N, Res);
    CurDAG->RemoveDeadNode(N);
    return;
  }

  if (IsTail) {
    CurDAG->SelectNodeTo(N, Opcode, MVT::Other, Ops);
  } else {
    CurDAG->SelectNodeTo(N, Opcode, CurDAG->getVTList(MVT::Other, MVT::Glue),
                         Ops);
  }
}

bool IA64DAGToDAGISel::selectIndexedLoad(LoadSDNode *LD) {
  if (LD->getAddressingMode() != ISD::POST_INC)
    return false;

  SDLoc DL(LD);
  EVT ValVT = LD->getValueType(0);
  EVT MemVT = LD->getMemoryVT();
  auto *CN = dyn_cast<ConstantSDNode>(LD->getOffset());
  bool IsImm9 = CN && isInt<9>(CN->getSExtValue());
  SDValue IncOp = IsImm9 ? getI64Imm(CN->getSExtValue(), DL) : LD->getOffset();

  unsigned LoadOpc = 0;
  unsigned SExtOpc = 0;
  if (ValVT == MVT::i64) {
    switch (MemVT.getSimpleVT().SimpleTy) {
    case MVT::i8:
      LoadOpc = IsImm9 ? IA64::LD1_IMM : IA64::LD1_REG;
      SExtOpc = IA64::SXT1;
      break;
    case MVT::i16:
      LoadOpc = IsImm9 ? IA64::LD2_IMM : IA64::LD2_REG;
      SExtOpc = IA64::SXT2;
      break;
    case MVT::i32:
      LoadOpc = IsImm9 ? IA64::LD4_IMM : IA64::LD4_REG;
      SExtOpc = IA64::SXT4;
      break;
    case MVT::i64:
      LoadOpc = IsImm9 ? IA64::LD8_IMM : IA64::LD8_REG;
      break;
    default:
      return false;
    }
  } else if ((ValVT == MVT::v8i8 || ValVT == MVT::v4i16 ||
              ValVT == MVT::v2i32) &&
             MemVT == ValVT) {
    LoadOpc = IsImm9 ? IA64::LD8_IMM : IA64::LD8_REG;
  } else if (ValVT.isFloatingPoint()) {
    switch (MemVT.getSimpleVT().SimpleTy) {
    case MVT::f32:
      LoadOpc = IsImm9 ? IA64::LDFS_IMM : IA64::LDFS_REG;
      break;
    case MVT::f64:
      LoadOpc = IsImm9 ? IA64::LDFD_IMM : IA64::LDFD_REG;
      break;
    case MVT::f80:
      LoadOpc = IsImm9 ? IA64::LDFE_IMM : IA64::LDFE_REG;
      break;
    default:
      return false;
    }
  } else {
    return false;
  }

  SDNode *LoadNode = CurDAG->getMachineNode(
      LoadOpc, DL, CurDAG->getVTList(ValVT, MVT::i64, MVT::Other),
      {LD->getBasePtr(), IncOp, getP0(), LD->getChain()});
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(LoadNode), {LD->getMemOperand()});
  SDValue Val(LoadNode, 0);
  if (ValVT == MVT::i64 && LD->getExtensionType() == ISD::SEXTLOAD && SExtOpc)
    Val = SDValue(
        CurDAG->getMachineNode(SExtOpc, DL, MVT::i64, Val, getP0()), 0);
  ReplaceUses(SDValue(LD, 0), Val);
  ReplaceUses(SDValue(LD, 1), SDValue(LoadNode, 1));
  ReplaceUses(SDValue(LD, 2), SDValue(LoadNode, 2));
  CurDAG->RemoveDeadNode(LD);
  return true;
}

bool IA64DAGToDAGISel::selectIndexedStore(StoreSDNode *ST) {
  if (ST->getAddressingMode() != ISD::POST_INC)
    return false;
  auto *CN = dyn_cast<ConstantSDNode>(ST->getOffset());
  if (!CN || !isInt<9>(CN->getSExtValue()))
    return false;

  SDLoc DL(ST);
  EVT ValVT = ST->getValue().getValueType();
  EVT MemVT = ST->getMemoryVT();
  unsigned StoreOpc = 0;
  if (ValVT == MVT::i64) {
    switch (MemVT.getSimpleVT().SimpleTy) {
    case MVT::i8:
      StoreOpc = IA64::ST1_IMM;
      break;
    case MVT::i16:
      StoreOpc = IA64::ST2_IMM;
      break;
    case MVT::i32:
      StoreOpc = IA64::ST4_IMM;
      break;
    case MVT::i64:
      StoreOpc = IA64::ST8_IMM;
      break;
    default:
      return false;
    }
  } else if ((ValVT == MVT::v8i8 || ValVT == MVT::v4i16 ||
              ValVT == MVT::v2i32) &&
             MemVT == ValVT && !ST->isTruncatingStore()) {
    StoreOpc = IA64::ST8_IMM;
  } else if (ValVT.isFloatingPoint() && !ST->isTruncatingStore()) {
    switch (MemVT.getSimpleVT().SimpleTy) {
    case MVT::f32:
      StoreOpc = IA64::STFS_IMM;
      break;
    case MVT::f64:
      StoreOpc = IA64::STFD_IMM;
      break;
    case MVT::f80:
      StoreOpc = IA64::STFE_IMM;
      break;
    default:
      return false;
    }
  } else {
    return false;
  }

  SDValue StoreVal =
      ST->isTruncatingStore()
          ? maybeSignExtendTruncStoreConst(ST->getValue(), MemVT, DL)
          : ST->getValue();
  SDNode *StoreNode = CurDAG->getMachineNode(
      StoreOpc, DL, CurDAG->getVTList(MVT::i64, MVT::Other),
      {ST->getBasePtr(), StoreVal, getI64Imm(CN->getSExtValue(), DL),
       getP0(), ST->getChain()});
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(StoreNode), {ST->getMemOperand()});
  ReplaceUses(SDValue(ST, 0), SDValue(StoreNode, 0));
  ReplaceUses(SDValue(ST, 1), SDValue(StoreNode, 1));
  CurDAG->RemoveDeadNode(ST);
  return true;
}

SDValue IA64DAGToDAGISel::maybeSignExtendTruncStoreConst(SDValue Val, EVT MemVT,
                                                         const SDLoc &DL) {
  if (Val.getValueType() != MVT::i64)
    return Val;
  auto *CN = dyn_cast<ConstantSDNode>(Val);
  if (!CN || !CN->hasOneUse())
    return Val;
  unsigned MemBits = MemVT.getSizeInBits();
  if (MemBits != 8 && MemBits != 16 && MemBits != 32)
    return Val;
  int64_t OrigVal = CN->getSExtValue();
  int64_t SExtVal = SignExtend64(CN->getZExtValue(), MemBits);
  if (SExtVal == OrigVal)
    return Val;
  if (SExtVal == 0)
    return getR0();
  if (!isInt<14>(OrigVal) && isInt<14>(SExtVal))
    return SDValue(CurDAG->getMachineNode(IA64::ADDS, DL, MVT::i64,
                                          getI64Imm(SExtVal, DL), getR0(),
                                          getP0()),
                   0);
  if (!isInt<22>(OrigVal) && isInt<22>(SExtVal))
    return SDValue(CurDAG->getMachineNode(IA64::ADDL, DL, MVT::i64,
                                          getI64Imm(SExtVal, DL), getR0(),
                                          getP0()),
                   0);
  return Val;
}

bool IA64DAGToDAGISel::selectBitfieldAnd(SDNode *N) {
  SDLoc DL(N);
  SDValue LHS = N->getOperand(0);
  SDValue RHS = N->getOperand(1);
  if (isa<ConstantSDNode>(LHS))
    std::swap(LHS, RHS);
  auto *MaskCN = dyn_cast<ConstantSDNode>(RHS);
  if (!MaskCN)
    return false;
  uint64_t Mask = MaskCN->getZExtValue();

  // (and (srl/sra (mul A, B), 7/15/16), 0xFFFF) -> 1-op pmpyshr2{.u}.
  if (Mask == 0xFFFFULL &&
      (LHS.getOpcode() == ISD::SRL || LHS.getOpcode() == ISD::SRA) &&
      selectIntMulShift(N, /*MaskedTo16=*/true))
    return true;

  // (and (srl X, pos), (1 << len) - 1) -> extr.u X, pos, len.
  if (LHS.getOpcode() == ISD::SRL && isMask_64(Mask)) {
    if (auto *Sh = dyn_cast<ConstantSDNode>(LHS.getOperand(1))) {
      uint64_t ShiftAmt = Sh->getZExtValue();
      unsigned Len = static_cast<unsigned>(llvm::popcount(Mask));
      if (ShiftAmt < 64 && Len >= 1 && ShiftAmt + Len <= 64) {
        CurDAG->SelectNodeTo(N, IA64::EXTR_U, MVT::i64,
                             {LHS.getOperand(0), getI64Imm(ShiftAmt, DL),
                              getI64Imm(Len, DL), getP0()});
        return true;
      }
    }
  }

  // (and (shl X, pos), ((1 << len) - 1) << pos) -> dep.z X, pos, len.
  if (LHS.getOpcode() == ISD::SHL && Mask != 0 && isShiftedMask_64(Mask)) {
    if (auto *Sh = dyn_cast<ConstantSDNode>(LHS.getOperand(1))) {
      uint64_t ShiftAmt = Sh->getZExtValue();
      unsigned Len = static_cast<unsigned>(llvm::popcount(Mask));
      if (ShiftAmt < 64 &&
          ShiftAmt == static_cast<uint64_t>(llvm::countr_zero(Mask)) &&
          Len >= 1 && ShiftAmt + Len <= 64) {
        CurDAG->SelectNodeTo(N, IA64::DEP_Z, MVT::i64,
                             {LHS.getOperand(0), getI64Imm(ShiftAmt, DL),
                              getI64Imm(Len, DL), getP0()});
        return true;
      }
    }
  }

  // Fuse 32-bit zero-extending add/shladd into 1-cycle A-unit addp4/shladdp4
  // whenever r3{31:30} == 0 (Intel SDM Vol. 3: addp4/shladdp4 zero-extends
  // bits {31:0} and then copies GR[r3]{31:30} to r1{62:61}). Try fused
  // SHLADDP4 / ADDP4_IMM across both operand orders before falling back to
  // register ADDP4.
  if (Mask == 0xFFFFFFFFULL && LHS.getOpcode() == ISD::ADD) {
    auto bits31_30Zero = [&](SDValue V) {
      return CurDAG->MaskedValueIsZero(V, APInt(64, 0x00000000C0000000ULL));
    };
    SDValue A = LHS.getOperand(0);
    SDValue B = LHS.getOperand(1);
    for (int Pass = 0; Pass < 2; ++Pass, std::swap(A, B)) {
      if (A.getOpcode() == ISD::SHL && bits31_30Zero(B)) {
        if (auto *Sh = dyn_cast<ConstantSDNode>(A.getOperand(1))) {
          uint64_t Shift = Sh->getZExtValue();
          if (Shift >= 1 && Shift <= 4) {
            CurDAG->SelectNodeTo(N, IA64::SHLADDP4, MVT::i64,
                                 {A.getOperand(0), getI64Imm(Shift, DL), B,
                                  getP0()});
            return true;
          }
        }
      }
      if (auto *Imm = dyn_cast<ConstantSDNode>(B)) {
        if (isInt<14>(Imm->getSExtValue()) && bits31_30Zero(A)) {
          CurDAG->SelectNodeTo(N, IA64::ADDP4_IMM, MVT::i64,
                               {getI64Imm(Imm->getSExtValue(), DL), A,
                                getP0()});
          return true;
        }
      }
    }
    if (bits31_30Zero(B)) {
      CurDAG->SelectNodeTo(N, IA64::ADDP4, MVT::i64, {A, B, getP0()});
      return true;
    }
    if (bits31_30Zero(A)) {
      CurDAG->SelectNodeTo(N, IA64::ADDP4, MVT::i64, {B, A, getP0()});
      return true;
    }
    return false;
  }

  // Skip masks handled by 1-cycle and imm8, zxt1/zxt2, or addp4 r0.
  if (isInt<8>(MaskCN->getSExtValue()) || Mask == 0xFFULL ||
      Mask == 0xFFFFULL || Mask == 0xFFFFFFFFULL)
    return false;

  // Exploit bits of LHS already proven zero to shrink masks into 1-cycle UnitA
  // `and imm8` (preferred: 6 ports/cycle) or 1-cycle UnitI `dep 0` / `extr.u`.
  uint64_t KnownZero = CurDAG->computeKnownBits(LHS).Zero.getZExtValue();
  if (isKnownZeroExtended(LHS, 8))
    KnownZero |= 0xFFFFFFFFFFFFFF00ULL;
  else if (isKnownZeroExtended(LHS, 16))
    KnownZero |= 0xFFFFFFFFFFFF0000ULL;
  else if (isKnownZeroExtended(LHS, 32))
    KnownZero |= 0xFFFFFFFF00000000ULL;

  uint64_t Clear = (~Mask) & (~KnownZero);
  uint64_t Keep = Mask & (~KnownZero);
  if (Clear != 0 && Keep != 0) {
    if ((Keep >> 7) == 0) {
      CurDAG->SelectNodeTo(N, IA64::AND_IMM, MVT::i64,
                           {getI64Imm(static_cast<int64_t>(Keep), DL), LHS,
                            getP0()});
      return true;
    }
    if ((Clear >> 7) == 0) {
      int64_t Imm8 = static_cast<int64_t>((~Clear) & 0x7FULL) - 128;
      CurDAG->SelectNodeTo(N, IA64::AND_IMM, MVT::i64,
                           {getI64Imm(Imm8, DL), LHS, getP0()});
      return true;
    }
  }

  // Contiguous low-bit mask -> extr.u X, 0, len.
  if (Mask != 0 && Mask != ~0ULL && isMask_64(Mask)) {
    CurDAG->SelectNodeTo(N, IA64::EXTR_U, MVT::i64,
                         {LHS, getI64Imm(0, DL),
                          getI64Imm(llvm::popcount(Mask), DL), getP0()});
    return true;
  }

  // Contiguous cleared bitfield (modulo known-zero bits of LHS) ->
  // dep 0, X, pos, len.
  if (Clear != 0 && Keep != 0) {
    unsigned Pos = static_cast<unsigned>(llvm::countr_zero(Clear));
    unsigned Hi = 63u - static_cast<unsigned>(llvm::countl_zero(Clear));
    unsigned Len = Hi - Pos + 1u;
    if (Len < 64u) {
      uint64_t FieldMask = ((1ULL << Len) - 1ULL) << Pos;
      if ((FieldMask & Keep) == 0) {
        CurDAG->SelectNodeTo(N, IA64::DEP_IMM1, MVT::i64,
                             {getI64Imm(0, DL), LHS, getI64Imm(Pos, DL),
                              getI64Imm(Len, DL), getP0()});
        return true;
      }
    }
  }
  return false;
}

bool IA64DAGToDAGISel::selectBitfieldShift(SDNode *N) {
  SDLoc DL(N);
  SDValue Inner = N->getOperand(0);
  auto *Sh2 = dyn_cast<ConstantSDNode>(N->getOperand(1));
  if (!Sh2)
    return false;
  uint64_t ShiftRight = Sh2->getZExtValue();

  // (srl (and X, Mask), Pos) -> extr.u X, Pos, Len whenever (Mask >> Pos) is
  // a non-zero contiguous low-bit mask (folding mask + shift into 1 op).
  if (N->getOpcode() == ISD::SRL && Inner.getOpcode() == ISD::AND &&
      ShiftRight >= 1 && ShiftRight < 64) {
    SDValue A = Inner.getOperand(0);
    SDValue B = Inner.getOperand(1);
    if (isa<ConstantSDNode>(A))
      std::swap(A, B);
    if (auto *MaskCN = dyn_cast<ConstantSDNode>(B)) {
      uint64_t ShiftedMask = MaskCN->getZExtValue() >> ShiftRight;
      if (ShiftedMask != 0 && isMask_64(ShiftedMask)) {
        unsigned Len = static_cast<unsigned>(llvm::popcount(ShiftedMask));
        CurDAG->SelectNodeTo(N, IA64::EXTR_U, MVT::i64,
                             {A, getI64Imm(ShiftRight, DL),
                              getI64Imm(Len, DL), getP0()});
        return true;
      }
    }
  }

  if (Inner.getOpcode() != ISD::SHL)
    return false;
  auto *Sh1 = dyn_cast<ConstantSDNode>(Inner.getOperand(1));
  if (!Sh1)
    return false;
  uint64_t ShiftLeft = Sh1->getZExtValue();
  if (ShiftLeft < 1 || ShiftRight < ShiftLeft || ShiftRight >= 64)
    return false;

  unsigned Opc = (N->getOpcode() == ISD::SRA) ? IA64::EXTR : IA64::EXTR_U;
  CurDAG->SelectNodeTo(N, Opc, MVT::i64,
                       {Inner.getOperand(0),
                        getI64Imm(ShiftRight - ShiftLeft, DL),
                        getI64Imm(64 - ShiftRight, DL), getP0()});
  return true;
}

bool IA64DAGToDAGISel::isKnownZeroExtended(SDValue V,
                                           unsigned WidthBits) const {
  if (WidthBits >= 64)
    return true;
  APInt HighMask = APInt::getHighBitsSet(64, 64 - WidthBits);
  if (CurDAG->MaskedValueIsZero(V, HighMask))
    return true;
  // IA-64 ld1/ld2/ld4 (and their acquire/indexed variants) architecturally
  // zero-extend to 64 bits even when SelectionDAG represents the node as an
  // any-extending EXTLOAD. Always verify ResNo == 0 so a post-increment load's
  // updated 64-bit address output (ResNo == 1) is never mistaken for data.
  if (V.getResNo() == 0) {
    if (auto *LD = dyn_cast<LoadSDNode>(V)) {
      ISD::LoadExtType Ext = LD->getExtensionType();
      if (Ext == ISD::ZEXTLOAD || Ext == ISD::EXTLOAD) {
        EVT MemVT = LD->getMemoryVT();
        if ((MemVT == MVT::i1 || MemVT == MVT::i8) && WidthBits >= 8)
          return true;
        if (MemVT == MVT::i16 && WidthBits >= 16)
          return true;
        if (MemVT == MVT::i32 && WidthBits >= 32)
          return true;
      }
    } else if (auto *AN = dyn_cast<AtomicSDNode>(V)) {
      if (AN->getOpcode() == ISD::ATOMIC_LOAD) {
        ISD::LoadExtType Ext = AN->getExtensionType();
        if (Ext == ISD::ZEXTLOAD || Ext == ISD::EXTLOAD) {
          EVT MemVT = AN->getMemoryVT();
          if (MemVT == MVT::i8 && WidthBits >= 8)
            return true;
          if (MemVT == MVT::i16 && WidthBits >= 16)
            return true;
          if (MemVT == MVT::i32 && WidthBits >= 32)
            return true;
        }
      }
    } else if (V.isMachineOpcode()) {
      switch (V.getMachineOpcode()) {
      case IA64::LD1:
      case IA64::LD1_ACQ:
      case IA64::LD1_IMM:
      case IA64::LD1_REG:
      case IA64::ZXT1:
        return WidthBits >= 8;
      case IA64::LD2:
      case IA64::LD2_ACQ:
      case IA64::LD2_IMM:
      case IA64::LD2_REG:
      case IA64::ZXT2:
        return WidthBits >= 16;
      case IA64::LD4:
      case IA64::LD4_ACQ:
      case IA64::LD4_IMM:
      case IA64::LD4_REG:
      case IA64::ZXT4:
        return WidthBits >= 32;
      case IA64::ADDP4:
        if (V.getNumOperands() >= 2) {
          if (auto *R3 = dyn_cast<RegisterSDNode>(V.getOperand(1)))
            if (R3->getReg() == IA64::R0)
              return WidthBits >= 32;
        }
        break;
      default:
        break;
      }
    }
  }
  return false;
}

static SDValue stripLow32Mask(SDValue V, bool &Stripped,
                              bool &SingleUseStripped) {
  Stripped = false;
  SingleUseStripped = false;
  if (V.getOpcode() == ISD::AND) {
    SDValue X = V.getOperand(0);
    SDValue Y = V.getOperand(1);
    if (isa<ConstantSDNode>(X))
      std::swap(X, Y);
    if (auto *M = dyn_cast<ConstantSDNode>(Y)) {
      if (M->getZExtValue() == 0xFFFFFFFFULL) {
        Stripped = true;
        SingleUseStripped = V.hasOneUse();
        return X;
      }
    }
  }
  return V;
}

bool IA64DAGToDAGISel::selectBytePack(SDNode *N) {
  // Decompose any OR / XOR / ADD tree of disjoint byte/halfword/word-aligned
  // pieces into an 8-byte lane table and synthesize a balanced tree of native
  // IA-64 mix1.r -> mix2.r -> mix4.r (and dep / dep.z for sparse lanes).
  //
  // Soundness (Intel SDM Vol. 3):
  //   - mix1.r r1 = hi, lo requires hi[63:8]==0 and lo[63:8]==0 -> result[63:16]==0
  //   - mix2.r r1 = hi, lo requires hi[63:16]==0 and lo[63:16]==0 -> result[63:32]==0
  //   - mix4.r r1 = hi, lo ignores upper 32 bits of both hi and lo unconditionally
  //   - All leaves occupy strictly disjoint byte lanes, so OR == XOR == ADD
  //     with zero carry across lanes.
  struct BytePackState {
    SDValue Slot1[8];
    SDValue Slot2[4];
    SDValue Slot4[2];
    uint8_t UsedMask = 0;
    unsigned NumLeaves = 0;
    unsigned OrigOps = 0;
    bool Slot4LoStrippedMask = false;
  };

  auto tryPlaceLeaf = [&](BytePackState &St, SDValue Val, unsigned StartByte,
                          unsigned NumBytes, bool LoStripped = false) -> bool {
    if (StartByte + NumBytes > 8 || (StartByte % NumBytes) != 0)
      return false;
    uint8_t Mask = static_cast<uint8_t>(((1u << NumBytes) - 1u) << StartByte);
    if ((St.UsedMask & Mask) != 0)
      return false;
    St.UsedMask |= Mask;
    ++St.NumLeaves;
    if (NumBytes == 1)
      St.Slot1[StartByte] = Val;
    else if (NumBytes == 2)
      St.Slot2[StartByte / 2] = Val;
    else {
      St.Slot4[StartByte / 4] = Val;
      if (StartByte == 0)
        St.Slot4LoStrippedMask = LoStripped;
    }
    return true;
  };

  auto isCombineOpc = [](unsigned Opc) {
    return Opc == ISD::OR || Opc == ISD::XOR || Opc == ISD::ADD;
  };

  std::function<bool(SDValue, unsigned, unsigned, bool, BytePackState &)>
      collect = [&](SDValue V, unsigned BaseByte, unsigned Depth, bool IsRoot,
                    BytePackState &St) -> bool {
    if (Depth > 16 || BaseByte >= 8 || St.NumLeaves > 8)
      return false;

    unsigned Opc = V.getOpcode();
    if (isCombineOpc(Opc) && (IsRoot || V.hasOneUse())) {
      BytePackState Saved = St;
      ++St.OrigOps;
      if (collect(V.getOperand(0), BaseByte, Depth + 1, false, St) &&
          collect(V.getOperand(1), BaseByte, Depth + 1, false, St))
        return true;
      St = Saved;
      if (IsRoot)
        return false;
    }

    if (Opc == ISD::SHL) {
      if (auto *ShC = dyn_cast<ConstantSDNode>(V.getOperand(1))) {
        uint64_t Shift = ShC->getZExtValue();
        if (Shift >= 8 && Shift <= 56 && (Shift & 7) == 0) {
          unsigned NewBase = BaseByte + static_cast<unsigned>(Shift / 8);
          if (NewBase >= 8)
            return false;
          SDValue Inner = V.getOperand(0);
          bool SingleUseShl = V.hasOneUse();
          if ((IsRoot || SingleUseShl) && Inner.hasOneUse() &&
              isCombineOpc(Inner.getOpcode())) {
            BytePackState Saved = St;
            if (SingleUseShl)
              ++St.OrigOps;
            if (collect(Inner, NewBase, Depth + 1, false, St))
              return true;
            St = Saved;
          }
          if (isa<ConstantSDNode>(Inner))
            return false;
          if (isKnownZeroExtended(Inner, 8)) {
            if (SingleUseShl)
              ++St.OrigOps;
            return tryPlaceLeaf(St, Inner, NewBase, 1);
          }
          if ((NewBase & 1) == 0 && isKnownZeroExtended(Inner, 16)) {
            if (SingleUseShl)
              ++St.OrigOps;
            return tryPlaceLeaf(St, Inner, NewBase, 2);
          }
          if (NewBase == 4) {
            bool Stripped = false, SingleUseStripped = false;
            SDValue Raw = stripLow32Mask(Inner, Stripped, SingleUseStripped);
            if (SingleUseShl)
              ++St.OrigOps;
            if (SingleUseStripped)
              ++St.OrigOps;
            return tryPlaceLeaf(St, Raw, 4, 4);
          }
          return false;
        }
      }
    }

    if (IsRoot || isa<ConstantSDNode>(V))
      return false;

    if (isKnownZeroExtended(V, 8))
      return tryPlaceLeaf(St, V, BaseByte, 1);
    if ((BaseByte & 1) == 0 && isKnownZeroExtended(V, 16))
      return tryPlaceLeaf(St, V, BaseByte, 2);
    if (BaseByte == 0) {
      bool Stripped = false, SingleUseStripped = false;
      SDValue Raw = stripLow32Mask(V, Stripped, SingleUseStripped);
      if (Stripped) {
        if (SingleUseStripped)
          ++St.OrigOps;
        return tryPlaceLeaf(St, Raw, 0, 4, /*LoStripped=*/true);
      }
      if (isKnownZeroExtended(V, 32))
        return tryPlaceLeaf(St, V, 0, 4, /*LoStripped=*/false);
    }
    return false;
  };

  BytePackState St;
  if (!collect(SDValue(N, 0), 0, 0, /*IsRoot=*/true, St) || St.NumLeaves < 2)
    return false;

  bool HasHalf[4];
  for (unsigned H = 0; H < 4; ++H)
    HasHalf[H] = bool(St.Slot2[H]) || bool(St.Slot1[2 * H]) ||
                 bool(St.Slot1[2 * H + 1]);
  bool HasWord[2];
  for (unsigned W = 0; W < 2; ++W)
    HasWord[W] = bool(St.Slot4[W]) || HasHalf[2 * W] || HasHalf[2 * W + 1];

  auto isLoneOddByteHalf = [&](unsigned H) {
    return !St.Slot2[H] && !St.Slot1[2 * H] && bool(St.Slot1[2 * H + 1]);
  };

  SDLoc DL(N);
  auto synthesize = [&](bool Emit) -> unsigned {
    unsigned OpsEmitted = 0;
    auto emitOp = [&](bool IsRoot, unsigned Opc,
                      ArrayRef<SDValue> Ops) -> SDValue {
      ++OpsEmitted;
      if (!Emit)
        return SDValue();
      if (IsRoot) {
        CurDAG->SelectNodeTo(N, Opc, MVT::i64, Ops);
        return SDValue(N, 0);
      }
      return SDValue(CurDAG->getMachineNode(Opc, DL, MVT::i64, Ops), 0);
    };

    auto buildHalf = [&](unsigned H, bool IsRoot) -> SDValue {
      if (St.Slot2[H]) {
        assert(!IsRoot && "Single Slot2 cannot be root");
        return St.Slot2[H];
      }
      SDValue Even = St.Slot1[2 * H];
      SDValue Odd = St.Slot1[2 * H + 1];
      if (Even && Odd)
        return emitOp(IsRoot, IA64::MIX1_R, {Odd, Even, getP0()});
      if (Even) {
        assert(!IsRoot && "Single even byte cannot be root");
        return Even;
      }
      assert(Odd && "Expected populated halfword");
      return emitOp(IsRoot, IA64::DEP_Z,
                    {Odd, getI64Imm(8, DL), getI64Imm(8, DL), getP0()});
    };

    auto buildWord = [&](unsigned W, bool IsRoot) -> SDValue {
      if (St.Slot4[W]) {
        assert(!IsRoot && "Single Slot4 cannot be root");
        return St.Slot4[W];
      }
      unsigned LoH = 2 * W;
      unsigned HiH = 2 * W + 1;
      if (HasHalf[LoH] && HasHalf[HiH]) {
        SDValue LoVal = buildHalf(LoH, false);
        if (isLoneOddByteHalf(HiH))
          return emitOp(IsRoot, IA64::DEP,
                        {St.Slot1[2 * HiH + 1], LoVal, getI64Imm(24, DL),
                         getI64Imm(8, DL), getP0()});
        SDValue HiVal = buildHalf(HiH, false);
        return emitOp(IsRoot, IA64::MIX2_R, {HiVal, LoVal, getP0()});
      }
      if (HasHalf[LoH])
        return buildHalf(LoH, IsRoot);
      assert(HasHalf[HiH] && "Expected populated word");
      if (isLoneOddByteHalf(HiH))
        return emitOp(IsRoot, IA64::DEP_Z,
                      {St.Slot1[2 * HiH + 1], getI64Imm(24, DL),
                       getI64Imm(8, DL), getP0()});
      SDValue HiVal = buildHalf(HiH, false);
      return emitOp(IsRoot, IA64::DEP_Z,
                    {HiVal, getI64Imm(16, DL), getI64Imm(16, DL), getP0()});
    };

    if (HasWord[0] && HasWord[1]) {
      SDValue W0 = buildWord(0, false);
      if (!St.Slot4LoStrippedMask && !St.Slot4[1]) {
        if (!HasHalf[2] && HasHalf[3]) {
          if (isLoneOddByteHalf(3)) {
            emitOp(true, IA64::DEP,
                   {St.Slot1[7], W0, getI64Imm(56, DL), getI64Imm(8, DL),
                    getP0()});
          } else {
            SDValue H3 = buildHalf(3, false);
            emitOp(true, IA64::DEP,
                   {H3, W0, getI64Imm(48, DL), getI64Imm(16, DL), getP0()});
          }
          return OpsEmitted;
        }
        if (HasHalf[2] && !HasHalf[3] && isLoneOddByteHalf(2)) {
          emitOp(true, IA64::DEP,
                 {St.Slot1[5], W0, getI64Imm(40, DL), getI64Imm(8, DL),
                  getP0()});
          return OpsEmitted;
        }
      }
      SDValue W1 = buildWord(1, false);
      emitOp(true, IA64::MIX4_R, {W1, W0, getP0()});
      return OpsEmitted;
    }
    if (HasWord[0]) {
      buildWord(0, true);
      return OpsEmitted;
    }
    assert(HasWord[1] && "Expected populated upper word");
    if (!St.Slot4[1] && !HasHalf[2] && HasHalf[3]) {
      SDValue H3 = buildHalf(3, false);
      emitOp(true, IA64::DEP_Z,
             {H3, getI64Imm(48, DL), getI64Imm(16, DL), getP0()});
      return OpsEmitted;
    }
    if (!St.Slot4[1] && HasHalf[2] && !HasHalf[3]) {
      SDValue H2 = buildHalf(2, false);
      emitOp(true, IA64::DEP_Z,
             {H2, getI64Imm(32, DL), getI64Imm(16, DL), getP0()});
      return OpsEmitted;
    }
    SDValue W1 = buildWord(1, false);
    emitOp(true, IA64::DEP_Z,
           {W1, getI64Imm(32, DL), getI64Imm(32, DL), getP0()});
    return OpsEmitted;
  };

  unsigned NewOps = synthesize(/*Emit=*/false);
  if (NewOps == 0 || NewOps >= St.OrigOps)
    return false;
  synthesize(/*Emit=*/true);
  return true;
}

bool IA64DAGToDAGISel::selectDep(SDNode *N) {
  // General bitfield deposit: Format I15 `dep r1 = r2, r3, pos6, len4`
  // with pos6 in [0..63], len4 in [1..16], pos6 + len4 <= 64.
  // Copies r2[len-1:0] into r1[pos+len-1:pos] and preserves all other bits
  // of r3. Valid for OR / XOR / ADD whenever Inserted is confined to
  // FieldMask and Base is zero across FieldMask (so Inserted & Base == 0).
  SDLoc DL(N);
  SDValue A = N->getOperand(0);
  SDValue B = N->getOperand(1);

  for (int Pass = 0; Pass < 2; ++Pass, std::swap(A, B)) {
    SDValue SrcVal;
    unsigned Pos = 0;
    unsigned Len = 0;
    unsigned ReplacedOps = 1; // Root OR/XOR/ADD.

    if (A.getOpcode() == ISD::SHL) {
      auto *ShC = dyn_cast<ConstantSDNode>(A.getOperand(1));
      if (!ShC)
        continue;
      uint64_t Shift = ShC->getZExtValue();
      if (Shift < 1 || Shift > 63)
        continue;
      Pos = static_cast<unsigned>(Shift);
      if (A.hasOneUse())
        ++ReplacedOps;
      SDValue Inner = A.getOperand(0);
      bool MatchedMask = false;
      if (Inner.getOpcode() == ISD::AND) {
        SDValue X = Inner.getOperand(0);
        SDValue Y = Inner.getOperand(1);
        if (isa<ConstantSDNode>(X))
          std::swap(X, Y);
        if (auto *M = dyn_cast<ConstantSDNode>(Y)) {
          uint64_t Mask = M->getZExtValue();
          if (Mask != 0 && isMask_64(Mask)) {
            unsigned K = static_cast<unsigned>(llvm::popcount(Mask));
            unsigned EffLen = std::min(K, 64u - Pos);
            if (EffLen >= 1 && EffLen <= 16) {
              SrcVal = X;
              Len = EffLen;
              if (Inner.hasOneUse())
                ++ReplacedOps;
              MatchedMask = true;
            }
          }
        }
      }
      if (!MatchedMask) {
        unsigned ActiveBits =
            64u - CurDAG->computeKnownBits(Inner).countMinLeadingZeros();
        if (isKnownZeroExtended(Inner, 8))
          ActiveBits = std::min(ActiveBits, 8u);
        else if (isKnownZeroExtended(Inner, 16))
          ActiveBits = std::min(ActiveBits, 16u);
        unsigned EffLen = std::min(ActiveBits, 64u - Pos);
        if (EffLen < 1 || EffLen > 16)
          continue;
        SrcVal = Inner;
        Len = EffLen;
      }
    } else if (A.getOpcode() == ISD::AND) {
      SDValue X = A.getOperand(0);
      SDValue Y = A.getOperand(1);
      if (isa<ConstantSDNode>(X))
        std::swap(X, Y);
      auto *M = dyn_cast<ConstantSDNode>(Y);
      if (!M)
        continue;
      uint64_t Mask = M->getZExtValue();
      if (Mask == 0 || Mask == ~0ULL)
        continue;
      if (X.getOpcode() == ISD::SHL) {
        auto *ShC = dyn_cast<ConstantSDNode>(X.getOperand(1));
        if (!ShC)
          continue;
        uint64_t Shift = ShC->getZExtValue();
        if (Shift < 1 || Shift > 63)
          continue;
        uint64_t EffMask = Mask & (~0ULL << Shift);
        if (EffMask == 0 || !isShiftedMask_64(EffMask))
          continue;
        unsigned MPos = static_cast<unsigned>(llvm::countr_zero(EffMask));
        unsigned MLen = static_cast<unsigned>(llvm::popcount(EffMask));
        if (MPos != Shift || MLen < 1 || MLen > 16 || MPos + MLen > 64)
          continue;
        SrcVal = X.getOperand(0);
        Pos = MPos;
        Len = MLen;
        if (A.hasOneUse())
          ++ReplacedOps;
        if (X.hasOneUse())
          ++ReplacedOps;
      } else if (isMask_64(Mask)) {
        // Low-bit insertion at pos 0: (Base & ~LowMask) | (Src & LowMask).
        unsigned MLen = static_cast<unsigned>(llvm::popcount(Mask));
        if (MLen < 1 || MLen > 16)
          continue;
        SrcVal = X;
        Pos = 0;
        Len = MLen;
        if (A.hasOneUse())
          ++ReplacedOps;
      } else {
        continue;
      }
    } else {
      // Unshifted zero-extended value inserted at pos 0 into a cleared field.
      if (isKnownZeroExtended(A, 8)) {
        SrcVal = A;
        Pos = 0;
        Len = 8;
      } else if (isKnownZeroExtended(A, 16)) {
        SrcVal = A;
        Pos = 0;
        Len = 16;
      } else {
        continue;
      }
    }

    if (!SrcVal || isa<ConstantSDNode>(SrcVal) || Len < 1 || Len > 16 ||
        Pos + Len > 64)
      continue;

    uint64_t FieldMask = ((1ULL << Len) - 1ULL) << Pos;
    SDValue BaseVal;
    bool StrippedBaseAnd = false;
    if (B.getOpcode() == ISD::AND) {
      SDValue BX = B.getOperand(0);
      SDValue BY = B.getOperand(1);
      if (isa<ConstantSDNode>(BX))
        std::swap(BX, BY);
      if (auto *BM = dyn_cast<ConstantSDNode>(BY)) {
        uint64_t BaseMask = BM->getZExtValue();
        uint64_t NeedZeroInField = BaseMask & FieldMask;
        uint64_t NeedZeroOutside = (~BaseMask) & (~FieldMask);
        if ((NeedZeroInField == 0 ||
             CurDAG->MaskedValueIsZero(BX, APInt(64, NeedZeroInField))) &&
            (NeedZeroOutside == 0 ||
             CurDAG->MaskedValueIsZero(BX, APInt(64, NeedZeroOutside)))) {
          BaseVal = BX;
          StrippedBaseAnd = true;
          if (B.hasOneUse())
            ++ReplacedOps;
        }
      }
    }
    if (!BaseVal) {
      if (CurDAG->MaskedValueIsZero(B, APInt(64, FieldMask)) ||
          (Pos > 0 && isKnownZeroExtended(B, Pos)))
        BaseVal = B;
    }
    if (!BaseVal)
      continue;

    // Require strict op reduction. Prefer 1-cycle UnitA shladd over UnitI dep
    // when DEP only replaces (shl X, 1..4) + add/disjoint-or/xor without
    // stripping any mask. Also avoid replacing (shl + or imm8) with
    // (adds imm8 + dep) when BaseVal is a non-zero imm8 and no mask was
    // stripped.
    if (ReplacedOps < 2)
      continue;
    if (Pos >= 1 && Pos <= 4 && ReplacedOps == 2 && A.getOpcode() == ISD::SHL &&
        !StrippedBaseAnd &&
        (N->getOpcode() == ISD::ADD || CurDAG->haveNoCommonBitsSet(A, B))) {
      auto *BC = dyn_cast<ConstantSDNode>(BaseVal);
      if (!BC || !isInt<8>(BC->getSExtValue()))
        continue;
    }
    // Likewise, if pos == 0 only strips an imm8 AND while Base is (shl X, 1..4),
    // `and imm8` + `shladd` uses two UnitA ops instead of `shladd` + UnitI `dep`.
    if (Pos == 0 && ReplacedOps == 2 && !StrippedBaseAnd && Len <= 7 &&
        B.getOpcode() == ISD::SHL &&
        (N->getOpcode() == ISD::ADD || CurDAG->haveNoCommonBitsSet(A, B))) {
      if (auto *ShC = dyn_cast<ConstantSDNode>(B.getOperand(1))) {
        uint64_t Shift = ShC->getZExtValue();
        if (Shift >= 1 && Shift <= 4)
          continue;
      }
    }
    if (auto *BC = dyn_cast<ConstantSDNode>(BaseVal)) {
      if (BC->getSExtValue() != 0 && isInt<8>(BC->getSExtValue()) &&
          !StrippedBaseAnd && ReplacedOps == 2)
        continue;
    }

    CurDAG->SelectNodeTo(N, IA64::DEP, MVT::i64,
                         {SrcVal, BaseVal, getI64Imm(Pos, DL),
                          getI64Imm(Len, DL), getP0()});
    return true;
  }
  return false;
}

bool IA64DAGToDAGISel::selectCombineOp(SDNode *N) {
  SDLoc DL(N);
  SDValue A = N->getOperand(0);
  SDValue B = N->getOperand(1);
  for (int Pass = 0; Pass < 2; ++Pass, std::swap(A, B)) {
    if (A.getOpcode() != ISD::SHL)
      continue;
    auto *ShL = dyn_cast<ConstantSDNode>(A.getOperand(1));
    if (!ShL)
      continue;
    uint64_t ShiftL = ShL->getZExtValue();

    // 64-bit funnel shift / rotate: (or/xor/add (shl Hi, L), (srl Lo, R))
    // with L + R == 64 -> shrp Hi, Lo, R.
    if (B.getOpcode() == ISD::SRL) {
      if (auto *ShR = dyn_cast<ConstantSDNode>(B.getOperand(1))) {
        uint64_t ShiftR = ShR->getZExtValue();
        if (ShiftL >= 1 && ShiftR >= 1 && ShiftL + ShiftR == 64) {
          CurDAG->SelectNodeTo(N, IA64::SHRP, MVT::i64,
                               {A.getOperand(0), B.getOperand(0),
                                getI64Imm(ShiftR, DL), getP0()});
          return true;
        }
      }
    }
  }

  // Balanced native mix1.r / mix2.r / mix4.r byte/halfword/word pack trees.
  if (selectBytePack(N))
    return true;

  // General bitfield insertion via Format I15 dep (declines 2-op non-stripping
  // shifts of 1..4 so 1-cycle UnitA shladd wins below / in TableGen).
  if (selectDep(N))
    return true;

  // Disjoint (or/xor (shl X, 1..4), Y) -> 1-cycle UnitA shladd X, c, Y.
  // (ISD::ADD falls through to TableGen's SHLADD pattern.)
  if (N->getOpcode() == ISD::OR || N->getOpcode() == ISD::XOR) {
    A = N->getOperand(0);
    B = N->getOperand(1);
    for (int Pass = 0; Pass < 2; ++Pass, std::swap(A, B)) {
      if (A.getOpcode() == ISD::SHL) {
        if (auto *ShL = dyn_cast<ConstantSDNode>(A.getOperand(1))) {
          uint64_t ShiftL = ShL->getZExtValue();
          if (ShiftL >= 1 && ShiftL <= 4 && CurDAG->haveNoCommonBitsSet(A, B)) {
            auto *CN = dyn_cast<ConstantSDNode>(B);
            if (!CN || !isInt<8>(CN->getSExtValue())) {
              CurDAG->SelectNodeTo(N, IA64::SHLADD, MVT::i64,
                                   {A.getOperand(0), getI64Imm(ShiftL, DL), B,
                                    getP0()});
              return true;
            }
          }
        }
      }
    }
  }

  // Contiguous set bitfield: (or X, Mask) -> or imm8 / dep -1, X, pos, len,
  // exploiting bits of X already proven one.
  if (N->getOpcode() == ISD::OR) {
    SDValue X = N->getOperand(0);
    SDValue Y = N->getOperand(1);
    if (isa<ConstantSDNode>(X))
      std::swap(X, Y);
    if (auto *CN = dyn_cast<ConstantSDNode>(Y)) {
      uint64_t Mask = CN->getZExtValue();
      if (Mask != 0 && Mask != ~0ULL && !isInt<8>(CN->getSExtValue())) {
        uint64_t KnownOne = CurDAG->computeKnownBits(X).One.getZExtValue();
        uint64_t Set = Mask & (~KnownOne);
        uint64_t Preserve = (~Mask) & (~KnownOne);
        if (Set != 0 && Preserve != 0) {
          if ((Set >> 7) == 0) {
            CurDAG->SelectNodeTo(N, IA64::OR_IMM, MVT::i64,
                                 {getI64Imm(static_cast<int64_t>(Set), DL), X,
                                  getP0()});
            return true;
          }
          if ((Preserve >> 7) == 0) {
            int64_t Imm8 = static_cast<int64_t>((~Preserve) & 0x7FULL) - 128;
            CurDAG->SelectNodeTo(N, IA64::OR_IMM, MVT::i64,
                                 {getI64Imm(Imm8, DL), X, getP0()});
            return true;
          }
          unsigned Pos = static_cast<unsigned>(llvm::countr_zero(Set));
          unsigned Hi = 63u - static_cast<unsigned>(llvm::countl_zero(Set));
          unsigned Len = Hi - Pos + 1u;
          if (Len < 64u) {
            uint64_t FieldMask = ((1ULL << Len) - 1ULL) << Pos;
            if ((FieldMask & Preserve) == 0) {
              CurDAG->SelectNodeTo(N, IA64::DEP_IMM1, MVT::i64,
                                   {getI64Imm(-1, DL), X, getI64Imm(Pos, DL),
                                    getI64Imm(Len, DL), getP0()});
              return true;
            }
          }
        }
      }
    }
  }
  return false;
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
  default:
    return false;
  }
}

static bool matchIntMulNode(SDValue V, unsigned &XmaOpc, SDValue &LHS,
                            SDValue &RHS) {
  if (V.getValueType() != MVT::i64)
    return false;
  switch (V.getOpcode()) {
  case ISD::MUL:
    XmaOpc = IA64::XMA_L;
    LHS = V.getOperand(0);
    RHS = V.getOperand(1);
    return true;
  case ISD::MULHS:
    XmaOpc = IA64::XMA_H;
    LHS = V.getOperand(0);
    RHS = V.getOperand(1);
    return true;
  case ISD::MULHU:
    XmaOpc = IA64::XMA_HU;
    LHS = V.getOperand(0);
    RHS = V.getOperand(1);
    return true;
  case ISD::INTRINSIC_WO_CHAIN: {
    unsigned IntNo = V->getConstantOperandVal(0);
    if (IntNo == Intrinsic::ia64_mulh) {
      XmaOpc = IA64::XMA_H;
      LHS = V.getOperand(1);
      RHS = V.getOperand(2);
      return true;
    }
    if (IntNo == Intrinsic::ia64_umulh) {
      XmaOpc = IA64::XMA_HU;
      LHS = V.getOperand(1);
      RHS = V.getOperand(2);
      return true;
    }
    return false;
  }
  default:
    return false;
  }
}

static bool dependsOnPHI(SDValue V, const MachineRegisterInfo &MRI,
                         unsigned Depth = 3) {
  if (V.getOpcode() == ISD::CopyFromReg) {
    Register Reg = cast<RegisterSDNode>(V.getOperand(1))->getReg();
    if (Reg.isVirtual()) {
      if (const MachineInstr *Def = MRI.getUniqueVRegDef(Reg))
        return Def->isPHI();
    }
    return false;
  }
  if (Depth == 0)
    return false;
  switch (V.getOpcode()) {
  case ISD::ADD:
  case ISD::SUB:
  case ISD::AND:
  case ISD::OR:
  case ISD::XOR:
  case ISD::SHL:
  case ISD::SRL:
  case ISD::SRA:
  case ISD::SIGN_EXTEND_INREG:
    for (const SDValue &Op : V->ops()) {
      if (dependsOnPHI(Op, MRI, Depth - 1))
        return true;
    }
    return false;
  default:
    return false;
  }
}

bool IA64DAGToDAGISel::isEligibleMulAddend(SDValue Addend, SDValue MulLHS,
                                           SDValue MulRHS,
                                           bool StayingInFR) const {
  if (isNullConstant(Addend))
    return true;
  // Reusing an operand already transferred via setf.sig (a * b + a) costs zero
  // extra setf.sig ops and eliminates the post-getf.sig add cycle.
  if (Addend == MulLHS || Addend == MulRHS)
    return true;
  // Never pull a loop-carried PHI accumulator or induction variable across the
  // 15-cycle setf.sig -> xma.l -> getf.sig boundary.
  if (dependsOnPHI(Addend, MF->getRegInfo()))
    return false;
  if (Addend.getOpcode() == IA64ISD::GET_GP)
    return false;
  if (StayingInFR)
    return true;

  // At a GR-producing root (a * b + c), fusing into xma.l adds a 6-cycle
  // setf.sig on c. Only fuse when c is already available at BB entry (non-PHI
  // live-in CopyFromReg from EntryToken, so setf.sig issues at cycle 0 in
  // parallel with a/b and can be hoisted by MachineLICM) or under OptSize when
  // c is already in FR from another single-use multiply.
  if (Addend.getOpcode() == ISD::CopyFromReg && Addend.getNumOperands() == 2 &&
      Addend.getOperand(0).getOpcode() == ISD::EntryToken) {
    Register Reg = cast<RegisterSDNode>(Addend.getOperand(1))->getReg();
    if (Reg.isVirtual() || Reg == IA64::R0)
      return true;
  }
  if (MF->getFunction().hasOptSize()) {
    unsigned DummyOpc = 0;
    SDValue DummyL, DummyR;
    if (Addend.hasOneUse() && matchIntMulNode(Addend, DummyOpc, DummyL, DummyR))
      return true;
  }
  return false;
}

bool IA64DAGToDAGISel::matchFusableMulAdd(SDValue V, bool StayingInFR,
                                          SDValue &MulLHS, SDValue &MulRHS,
                                          SDValue &Addend) const {
  if (V.getOpcode() != ISD::ADD || V.getValueType() != MVT::i64)
    return false;
  SDValue A = V.getOperand(0);
  SDValue B = V.getOperand(1);
  for (int Pass = 0; Pass < 2; ++Pass, std::swap(A, B)) {
    if (A.getOpcode() == ISD::MUL && A.hasOneUse() &&
        (StayingInFR || !canSelectIntUnitMul(A.getNode())) &&
        isEligibleMulAddend(B, A.getOperand(0), A.getOperand(1), StayingInFR)) {
      MulLHS = A.getOperand(0);
      MulRHS = A.getOperand(1);
      Addend = B;
      return true;
    }
  }
  return false;
}

SDValue IA64DAGToDAGISel::emitFRValue(SDValue V, const SDLoc &DL,
                                      unsigned Depth) {
  if (isNullConstant(V) ||
      (V.getOpcode() == ISD::CopyFromReg && V.getNumOperands() == 2 &&
       V.getOperand(0).getOpcode() == ISD::EntryToken &&
       cast<RegisterSDNode>(V.getOperand(1))->getReg() == IA64::R0))
    return getF0();
  if (Depth < 8 && V.hasOneUse() && V.getValueType() == MVT::i64) {
    unsigned XmaOpc = 0;
    SDValue LHS, RHS;
    if (matchIntMulNode(V, XmaOpc, LHS, RHS)) {
      SDValue FA = emitFRValue(LHS, DL, Depth + 1);
      SDValue FB = emitFRValue(RHS, DL, Depth + 1);
      return SDValue(CurDAG->getMachineNode(XmaOpc, DL, MVT::f64,
                                            {FA, FB, getF0(), getP0()}),
                     0);
    }
    SDValue MulLHS, MulRHS, Addend;
    if (matchFusableMulAdd(V, /*StayingInFR=*/true, MulLHS, MulRHS, Addend)) {
      SDValue FA = emitFRValue(MulLHS, DL, Depth + 1);
      SDValue FB = emitFRValue(MulRHS, DL, Depth + 1);
      SDValue FC = emitFRValue(Addend, DL, Depth + 1);
      return SDValue(CurDAG->getMachineNode(IA64::XMA_L, DL, MVT::f64,
                                            {FA, FB, FC, getP0()}),
                     0);
    }
  }
  return SDValue(
      CurDAG->getMachineNode(IA64::SETF_SIG, DL, MVT::f64, V, getP0()), 0);
}

static bool isCmp4MachineOpcode(unsigned Opc) {
  switch (Opc) {
  case IA64::CMP4_EQ:
  case IA64::CMP4_EQ_UNC:
  case IA64::CMP4_LT:
  case IA64::CMP4_LT_UNC:
  case IA64::CMP4_LTU:
  case IA64::CMP4_LTU_UNC:
  case IA64::CMP4_EQ_AND:
  case IA64::CMP4_NE_AND:
  case IA64::CMP4_EQ_OR:
  case IA64::CMP4_NE_OR:
  case IA64::CMP4_EQ_OR_ANDCM:
  case IA64::CMP4_NE_OR_ANDCM:
  case IA64::CMP4_GT_AND_Z:
  case IA64::CMP4_LE_AND_Z:
  case IA64::CMP4_GE_AND_Z:
  case IA64::CMP4_LT_AND_Z:
  case IA64::CMP4_GT_OR_Z:
  case IA64::CMP4_LE_OR_Z:
  case IA64::CMP4_GE_OR_Z:
  case IA64::CMP4_LT_OR_Z:
  case IA64::CMP4_GT_OR_ANDCM_Z:
  case IA64::CMP4_LE_OR_ANDCM_Z:
  case IA64::CMP4_GE_OR_ANDCM_Z:
  case IA64::CMP4_LT_OR_ANDCM_Z:
  case IA64::CMP4_EQ_IMM:
  case IA64::CMP4_EQ_UNC_IMM:
  case IA64::CMP4_LT_IMM:
  case IA64::CMP4_LT_UNC_IMM:
  case IA64::CMP4_LTU_IMM:
  case IA64::CMP4_LTU_UNC_IMM:
  case IA64::CMP4_EQ_AND_IMM:
  case IA64::CMP4_NE_AND_IMM:
  case IA64::CMP4_EQ_OR_IMM:
  case IA64::CMP4_NE_OR_IMM:
  case IA64::CMP4_EQ_OR_ANDCM_IMM:
  case IA64::CMP4_NE_OR_ANDCM_IMM:
    return true;
  default:
    return false;
  }
}

unsigned IA64DAGToDAGISel::computeMinLeadingZeros(SDValue V) const {
  unsigned Z = CurDAG->computeKnownBits(V).countMinLeadingZeros();
  if (isKnownZeroExtended(V, 8))
    Z = std::max(Z, 56u);
  else if (isKnownZeroExtended(V, 16))
    Z = std::max(Z, 48u);
  else if (isKnownZeroExtended(V, 32))
    Z = std::max(Z, 32u);
  return Z;
}

unsigned IA64DAGToDAGISel::computeMinSignBits(SDValue V) const {
  unsigned S = CurDAG->ComputeNumSignBits(V);
  unsigned Z = computeMinLeadingZeros(V);
  if (Z > S)
    S = Z;
  if (V.isMachineOpcode() && V.getResNo() == 0) {
    switch (V.getMachineOpcode()) {
    case IA64::SXT1:
      S = std::max(S, 57u);
      break;
    case IA64::SXT2:
      S = std::max(S, 49u);
      break;
    case IA64::SXT4:
      S = std::max(S, 33u);
      break;
    default:
      break;
    }
  }
  return S;
}

unsigned IA64DAGToDAGISel::getDemandedLowBits(const SDNode *N,
                                              unsigned Depth) const {
  if (!N || N->use_empty() || Depth > 3)
    return 64u;
  unsigned MaxBits = 0u;
  for (const SDUse &Use : N->uses()) {
    if (Use.getResNo() != 0)
      continue;
    const SDNode *U = Use.getUser();
    unsigned OpNo = Use.getOperandNo();
    unsigned Need = 64u;

    if (U->isMachineOpcode()) {
      unsigned Opc = U->getMachineOpcode();
      switch (Opc) {
      case IA64::SXT1:
      case IA64::ZXT1:
        if (OpNo == 0)
          Need = 8u;
        break;
      case IA64::SXT2:
      case IA64::ZXT2:
        if (OpNo == 0)
          Need = 16u;
        break;
      case IA64::SXT4:
      case IA64::ZXT4:
        if (OpNo == 0)
          Need = 32u;
        break;
      case IA64::ST1:
      case IA64::ST1_NTA:
      case IA64::ST1_REL:
      case IA64::ST1_IMM:
      case IA64::ST1_NTA_IMM:
        if (OpNo == 1)
          Need = 8u;
        break;
      case IA64::ST2:
      case IA64::ST2_NTA:
      case IA64::ST2_REL:
      case IA64::ST2_IMM:
      case IA64::ST2_NTA_IMM:
        if (OpNo == 1)
          Need = 16u;
        break;
      case IA64::ST4:
      case IA64::ST4_NTA:
      case IA64::ST4_REL:
      case IA64::ST4_IMM:
      case IA64::ST4_NTA_IMM:
        if (OpNo == 1)
          Need = 32u;
        break;
      case IA64::ADDP4:
      case IA64::SHLADDP4:
        // r2 only contributes to bits [31:0]; conservatively treat r3 as 64-bit.
        if (OpNo == 0)
          Need = 32u;
        break;
      case IA64::MIX4_R:
        if (OpNo == 0 || OpNo == 1)
          Need = 32u;
        break;
      case IA64::MUX2:
        if (OpNo == 0 && U->getNumOperands() >= 2) {
          if (auto *CN = dyn_cast<ConstantSDNode>(U->getOperand(1)))
            if (CN->getZExtValue() == 0)
              Need = 16u;
        }
        break;
      case IA64::EXTR:
      case IA64::EXTR_U:
        if (OpNo == 0 && U->getNumOperands() >= 3) {
          if (auto *PosC = dyn_cast<ConstantSDNode>(U->getOperand(1))) {
            if (auto *LenC = dyn_cast<ConstantSDNode>(U->getOperand(2))) {
              uint64_t Pos = PosC->getZExtValue();
              uint64_t Len = LenC->getZExtValue();
              if (Pos < 64 && Len >= 1 && Pos + Len <= 64)
                Need = static_cast<unsigned>(Pos + Len);
            }
          }
        }
        break;
      case IA64::DEP_Z:
        if (OpNo == 0 && U->getNumOperands() >= 3) {
          if (auto *PosC = dyn_cast<ConstantSDNode>(U->getOperand(1))) {
            if (auto *LenC = dyn_cast<ConstantSDNode>(U->getOperand(2))) {
              uint64_t Pos = PosC->getZExtValue();
              uint64_t Len = LenC->getZExtValue();
              if (Pos < 64 && Len >= 1)
                Need = static_cast<unsigned>(std::min<uint64_t>(Len, 64 - Pos));
            }
          }
        }
        break;
      case IA64::DEP:
        if (OpNo == 0 && U->getNumOperands() >= 4) {
          if (auto *LenC = dyn_cast<ConstantSDNode>(U->getOperand(3))) {
            uint64_t Len = LenC->getZExtValue();
            if (Len >= 1 && Len <= 16)
              Need = static_cast<unsigned>(Len);
          }
        } else if (OpNo == 1) {
          Need = getDemandedLowBits(U, Depth + 1);
        }
        break;
      case IA64::AND_IMM:
        if (OpNo == 1 && U->getNumOperands() >= 2) {
          if (auto *ImmC = dyn_cast<ConstantSDNode>(U->getOperand(0))) {
            int64_t Imm = ImmC->getSExtValue();
            if (isInt<8>(Imm)) {
              if (Imm >= 0) {
                uint64_t UImm = static_cast<uint64_t>(Imm);
                Need = UImm
                           ? (64u - static_cast<unsigned>(llvm::countl_zero(UImm)))
                           : 0u;
              } else {
                Need = getDemandedLowBits(U, Depth + 1);
              }
            }
          }
        }
        break;
      case IA64::TBIT_Z:
      case IA64::TBIT_Z_UNC:
      case IA64::TBIT_Z_AND:
      case IA64::TBIT_NZ_AND:
      case IA64::TBIT_Z_OR:
      case IA64::TBIT_NZ_OR:
      case IA64::TBIT_Z_OR_ANDCM:
      case IA64::TBIT_NZ_OR_ANDCM:
        if (OpNo == 0 && U->getNumOperands() >= 2) {
          if (auto *PosC = dyn_cast<ConstantSDNode>(U->getOperand(1))) {
            uint64_t Pos = PosC->getZExtValue();
            if (Pos < 64)
              Need = static_cast<unsigned>(Pos + 1);
          }
        }
        break;
      case IA64::ADD:
      case IA64::SUB:
      case IA64::AND:
      case IA64::ANDCM:
      case IA64::OR:
      case IA64::XOR:
        if (OpNo == 0 || OpNo == 1)
          Need = getDemandedLowBits(U, Depth + 1);
        break;
      case IA64::ADDS:
      case IA64::ADDL:
      case IA64::SUB_IMM:
      case IA64::ANDCM_IMM:
      case IA64::OR_IMM:
      case IA64::XOR_IMM:
        if (OpNo == 1)
          Need = getDemandedLowBits(U, Depth + 1);
        break;
      case IA64::SHLADD:
        if (OpNo == 0 || OpNo == 2)
          Need = getDemandedLowBits(U, Depth + 1);
        break;
      case IA64::PMPY2_R:
        if (OpNo == 0 || OpNo == 1) {
          unsigned UD = getDemandedLowBits(U, Depth + 1);
          if (UD == 0)
            Need = 0u;
          else if (UD <= 32u)
            Need = 16u;
        }
        break;
      case IA64::PMPYSHR2:
      case IA64::PMPYSHR2_U:
        if (OpNo == 0 || OpNo == 1) {
          unsigned UD = getDemandedLowBits(U, Depth + 1);
          if (UD == 0)
            Need = 0u;
          else if (UD <= 16u)
            Need = 16u;
          else if (UD <= 32u)
            Need = 32u;
          else if (UD <= 48u)
            Need = 48u;
        }
        break;
      default:
        if (isCmp4MachineOpcode(Opc)) {
          // Format A6 (r2, r3, qp), A7 (r3, qp), A8 (imm8, r3, qp): all
          // non-predicate GR inputs only inspect bits [31:0].
          if (U->getOperand(OpNo).getValueType() == MVT::i64)
            Need = 32u;
        }
        break;
      }
    } else {
      switch (U->getOpcode()) {
      case ISD::STORE:
        if (auto *ST = dyn_cast<StoreSDNode>(U)) {
          if (ST->isTruncatingStore() && OpNo == 1)
            Need = ST->getMemoryVT().getSizeInBits();
        }
        break;
      case ISD::TRUNCATE:
        if (OpNo == 0)
          Need = U->getValueType(0).getSizeInBits();
        break;
      case ISD::SIGN_EXTEND_INREG:
        if (OpNo == 0)
          Need = cast<VTSDNode>(U->getOperand(1))->getVT().getSizeInBits();
        break;
      case ISD::AND:
        if (OpNo == 0 || OpNo == 1) {
          if (auto *CN = dyn_cast<ConstantSDNode>(U->getOperand(OpNo ^ 1))) {
            Need = 64u - CN->getAPIntValue().countLeadingZeros();
          } else {
            Need = getDemandedLowBits(U, Depth + 1);
          }
        }
        break;
      case ISD::SHL:
        if (OpNo == 0) {
          if (auto *CN = dyn_cast<ConstantSDNode>(U->getOperand(1))) {
            uint64_t Sh = CN->getZExtValue();
            if (Sh < 64) {
              unsigned UD = getDemandedLowBits(U, Depth + 1);
              Need = (UD > Sh) ? static_cast<unsigned>(UD - Sh) : 0u;
            }
          }
        }
        break;
      case ISD::SRL:
        if (OpNo == 0) {
          if (auto *CN = dyn_cast<ConstantSDNode>(U->getOperand(1))) {
            uint64_t Sh = CN->getZExtValue();
            if (Sh < 64) {
              unsigned UD = getDemandedLowBits(U, Depth + 1);
              Need = static_cast<unsigned>(std::min<uint64_t>(64ULL, UD + Sh));
            }
          }
        }
        break;
      case ISD::ADD:
      case ISD::SUB:
      case ISD::OR:
      case ISD::XOR:
      case ISD::MUL:
        if (OpNo == 0 || OpNo == 1)
          Need = getDemandedLowBits(U, Depth + 1);
        break;
      default:
        break;
      }
    }

    MaxBits = std::max(MaxBits, Need);
    if (MaxBits >= 64u)
      return 64u;
  }
  return MaxBits;
}

bool IA64DAGToDAGISel::canSelectIntUnitMul(const SDNode *MulNode) const {
  if (!MulNode || MulNode->getOpcode() != ISD::MUL ||
      MulNode->getValueType(0) != MVT::i64)
    return false;
  SDValue LHS = MulNode->getOperand(0);
  SDValue RHS = MulNode->getOperand(1);
  unsigned Demanded = getDemandedLowBits(MulNode);
  if (Demanded <= 16u)
    return true;
  unsigned Z0 = computeMinLeadingZeros(LHS);
  unsigned Z1 = computeMinLeadingZeros(RHS);
  unsigned S0 = computeMinSignBits(LHS);
  unsigned S1 = computeMinSignBits(RHS);
  if (S0 >= 49u && S1 >= 49u)
    return true;
  if (Z0 >= 48u && Z1 >= 48u)
    return true;
  if (Demanded <= 32u && !MF->getFunction().hasOptSize() &&
      !MF->getFunction().hasMinSize() && (Z0 >= 48u || Z1 >= 48u)) {
    SDValue Small = (Z0 >= 48u) ? LHS : RHS;
    if (!isa<ConstantSDNode>(Small))
      return true;
  }
  return false;
}

bool IA64DAGToDAGISel::selectIntUnitMul(SDNode *N, SDValue LHS, SDValue RHS) {
  SDLoc DL(N);
  unsigned Demanded = getDemandedLowBits(N);
  unsigned Z0 = computeMinLeadingZeros(LHS);
  unsigned Z1 = computeMinLeadingZeros(RHS);
  unsigned S0 = computeMinSignBits(LHS);
  unsigned S1 = computeMinSignBits(RHS);

  // 1. Low-16-bit multiply: pmpyshr2.u r1 = a, b, 0 computes (a*b)[15:0] in
  //    lane 0 in 2 cycles (and leaves lanes 1..3 zero if either input is u16).
  if (Demanded <= 16u) {
    CurDAG->SelectNodeTo(N, IA64::PMPYSHR2_U, MVT::i64,
                         {LHS, RHS, getI64Imm(0, DL), getP0()});
    return true;
  }

  // 2. Signed 16x16 -> 32 multiply: pmpy2.r computes sext16(a)*sext16(b) in
  //    bits [31:0] (every int16*int16 product fits in int32 without overflow).
  //    Upper lane [63:32] holds sext16(a[47:32])*sext16(b[47:32]) (0 or +1),
  //    so append sxt4 when bits [63:32] are demanded unless both inputs are in
  //    [0, 32767] (where [63:32] == 0 and bit 31 == 0).
  if (S0 >= 49u && S1 >= 49u) {
    if (Demanded <= 32u || (Z0 >= 49u && Z1 >= 49u)) {
      CurDAG->SelectNodeTo(N, IA64::PMPY2_R, MVT::i64, {LHS, RHS, getP0()});
      return true;
    }
    SDNode *Pmpy = CurDAG->getMachineNode(IA64::PMPY2_R, DL, MVT::i64,
                                          {LHS, RHS, getP0()});
    CurDAG->SelectNodeTo(N, IA64::SXT4, MVT::i64, {SDValue(Pmpy, 0), getP0()});
    return true;
  }

  // 3. Unsigned 16x16 -> 32 multiply: pmpyshr2.u(0) + pmpyshr2.u(16) + dep.
  //    Lanes 1..3 of both inputs are 0, so lo[63:16] == 0 and dep produces the
  //    exact 64-bit zero-extended product in 3 ops / 4 cycles.
  if (Z0 >= 48u && Z1 >= 48u) {
    SDNode *Lo = CurDAG->getMachineNode(
        IA64::PMPYSHR2_U, DL, MVT::i64, {LHS, RHS, getI64Imm(0, DL), getP0()});
    SDNode *Hi = CurDAG->getMachineNode(
        IA64::PMPYSHR2_U, DL, MVT::i64, {LHS, RHS, getI64Imm(16, DL), getP0()});
    CurDAG->SelectNodeTo(N, IA64::DEP, MVT::i64,
                         {SDValue(Hi, 0), SDValue(Lo, 0), getI64Imm(16, DL),
                          getI64Imm(16, DL), getP0()});
    return true;
  }

  // 4. Unsigned 16x32 -> 32 multiply (only when bits [63:32] are not demanded):
  //    acast = mux2(u16, 0x0)
  //    p0    = pmpyshr2.u(acast, wide, 0)   -> {..., (u16*wide1)&ffff, (u16*wide0)&ffff}
  //    c0    = pmpyshr2.u(u16, wide, 16)    -> {0, 0, 0, (u16*wide0)>>16}
  //    c0sh  = dep.z(c0, 16, 16)            -> ((u16*wide0)>>16) << 16
  //    res   = add(p0, c0sh)                -> res[31:0] == (u16 * wide)[31:0]
  if (Demanded <= 32u && !MF->getFunction().hasOptSize() &&
      !MF->getFunction().hasMinSize() && (Z0 >= 48u || Z1 >= 48u)) {
    SDValue Small = (Z0 >= 48u) ? LHS : RHS;
    SDValue Wide = (Z0 >= 48u) ? RHS : LHS;
    // Skip complex 16-bit constant multipliers (declined by lowerMulConstant):
    // mux2 + Small would hold two live GRs across loops/blocks, whereas a
    // single loop-invariant setf.sig + xmpy.l is more compact.
    if (isa<ConstantSDNode>(Small))
      return false;
    SDNode *ACast = CurDAG->getMachineNode(IA64::MUX2, DL, MVT::i64,
                                           {Small, getI64Imm(0, DL), getP0()});
    SDNode *P0 = CurDAG->getMachineNode(
        IA64::PMPYSHR2_U, DL, MVT::i64,
        {SDValue(ACast, 0), Wide, getI64Imm(0, DL), getP0()});
    SDNode *C0 = CurDAG->getMachineNode(
        IA64::PMPYSHR2_U, DL, MVT::i64,
        {Small, Wide, getI64Imm(16, DL), getP0()});
    SDNode *C0Sh = CurDAG->getMachineNode(
        IA64::DEP_Z, DL, MVT::i64,
        {SDValue(C0, 0), getI64Imm(16, DL), getI64Imm(16, DL), getP0()});
    CurDAG->SelectNodeTo(N, IA64::ADD, MVT::i64,
                         {SDValue(P0, 0), SDValue(C0Sh, 0), getP0()});
    return true;
  }

  return false;
}

bool IA64DAGToDAGISel::selectIntMulShift(SDNode *N, bool MaskedTo16) {
  SDLoc DL(N);
  SDValue ShiftVal;
  if (MaskedTo16) {
    SDValue L = N->getOperand(0);
    SDValue R = N->getOperand(1);
    if (isa<ConstantSDNode>(L))
      std::swap(L, R);
    auto *MaskCN = dyn_cast<ConstantSDNode>(R);
    if (!MaskCN || MaskCN->getZExtValue() != 0xFFFFULL || !L.hasOneUse())
      return false;
    ShiftVal = L;
  } else {
    ShiftVal = SDValue(N, 0);
  }

  unsigned ShiftOpc = ShiftVal.getOpcode();
  if (ShiftOpc != ISD::SRL && ShiftOpc != ISD::SRA)
    return false;
  auto *ShC = dyn_cast<ConstantSDNode>(ShiftVal.getOperand(1));
  if (!ShC)
    return false;
  uint64_t ShiftAmt = ShC->getZExtValue();
  if (ShiftAmt != 7 && ShiftAmt != 15 && ShiftAmt != 16)
    return false;

  SDValue Inner = ShiftVal.getOperand(0);
  bool HasMask32 = false;
  bool HasSext32 = false;
  if (Inner.getOpcode() == ISD::AND && Inner.hasOneUse()) {
    SDValue X = Inner.getOperand(0);
    SDValue Y = Inner.getOperand(1);
    if (isa<ConstantSDNode>(X))
      std::swap(X, Y);
    if (auto *M = dyn_cast<ConstantSDNode>(Y)) {
      uint64_t InnerMask = M->getZExtValue();
      if (InnerMask == 0xFFFFFFFFULL) {
        Inner = X;
        HasMask32 = true;
      } else if (ShiftOpc == ISD::SRL && (InnerMask >> ShiftAmt) == 0xFFFFULL) {
        // DAGCombiner's SimplifyDemandedBits shrinks (srl (and X, 0xFFFFFFFF), 16)
        // into (srl (and X, 0xFFFF0000), 16), which extracts bits [(C+15):C]
        // zero-extended to 64 bits.
        Inner = X;
        MaskedTo16 = true;
      }
    }
  } else if (Inner.getOpcode() == ISD::SIGN_EXTEND_INREG &&
             Inner.hasOneUse() &&
             cast<VTSDNode>(Inner.getOperand(1))->getVT() == MVT::i32) {
    Inner = Inner.getOperand(0);
    HasSext32 = true;
  }

  if (Inner.getOpcode() != ISD::MUL || !Inner.hasOneUse())
    return false;

  SDValue A = Inner.getOperand(0);
  SDValue B = Inner.getOperand(1);
  unsigned Demanded = getDemandedLowBits(N);
  unsigned Z0 = computeMinLeadingZeros(A);
  unsigned Z1 = computeMinLeadingZeros(B);
  unsigned S0 = computeMinSignBits(A);
  unsigned S1 = computeMinSignBits(B);

  // 1. Unsigned 16x16 shifted right by 7/15/16 -> 1-op pmpyshr2.u.
  //    Lanes 1..3 of A and B are zero, so upper 48 bits of the result are 0.
  if (Z0 >= 48u && Z1 >= 48u) {
    if (MaskedTo16 || Demanded <= 16u) {
      CurDAG->SelectNodeTo(N, IA64::PMPYSHR2_U, MVT::i64,
                           {A, B, getI64Imm(ShiftAmt, DL), getP0()});
      return true;
    }
    if (!HasSext32 || Z0 + Z1 >= 97u) {
      bool Fits16 = (ShiftAmt == 16) || (ShiftAmt == 15 && Z0 + Z1 >= 97u) ||
                    (ShiftAmt == 7 && Z0 + Z1 >= 105u);
      if (Fits16) {
        CurDAG->SelectNodeTo(N, IA64::PMPYSHR2_U, MVT::i64,
                             {A, B, getI64Imm(ShiftAmt, DL), getP0()});
        return true;
      }
    }
  }

  // 2. Signed 16x16 shifted right by 7/15/16 -> pmpyshr2 (+ sxt2 for full sra).
  //    For signed 16-bit inputs, lanes 1..3 hold 0 or -1, so their product is
  //    0 or +1 and any shift > 0 guarantees bits [63:16] == 0.
  if (S0 >= 49u && S1 >= 49u) {
    if (MaskedTo16 || Demanded <= 16u) {
      CurDAG->SelectNodeTo(N, IA64::PMPYSHR2, MVT::i64,
                           {A, B, getI64Imm(ShiftAmt, DL), getP0()});
      return true;
    }
    if (HasMask32) {
      if (ShiftAmt == 16) {
        CurDAG->SelectNodeTo(N, IA64::PMPYSHR2, MVT::i64,
                             {A, B, getI64Imm(16, DL), getP0()});
        return true;
      }
      return false;
    }
    if (ShiftOpc == ISD::SRA) {
      // -32768 * -32768 >> 15 = +32768 overflows signed i16, so require
      // proof that at least one operand is strictly inside [-16384, 32767].
      bool FitsS16 =
          (ShiftAmt == 16) ||
          (ShiftAmt == 15 &&
           (S0 >= 50u || S1 >= 50u || Z0 >= 49u || Z1 >= 49u)) ||
          (ShiftAmt == 7 && S0 + S1 >= 107u);
      if (FitsS16) {
        SDNode *Pmpy = CurDAG->getMachineNode(
            IA64::PMPYSHR2, DL, MVT::i64,
            {A, B, getI64Imm(ShiftAmt, DL), getP0()});
        CurDAG->SelectNodeTo(N, IA64::SXT2, MVT::i64,
                             {SDValue(Pmpy, 0), getP0()});
        return true;
      }
    }
  }

  return false;
}

void IA64DAGToDAGISel::selectIntMul(SDNode *N, unsigned XmaOpc, SDValue LHS,
                                    SDValue RHS) {
  SDLoc DL(N);
  SDValue FA = emitFRValue(LHS, DL);
  SDValue FB = emitFRValue(RHS, DL);
  SDNode *Xma = CurDAG->getMachineNode(XmaOpc, DL, MVT::f64,
                                       {FA, FB, getF0(), getP0()});
  SDNode *Getf = CurDAG->getMachineNode(IA64::GETF_SIG, DL, MVT::i64,
                                        SDValue(Xma, 0), getP0());
  ReplaceUses(SDValue(N, 0), SDValue(Getf, 0));
  CurDAG->RemoveDeadNode(N);
}

bool IA64DAGToDAGISel::selectMulAdd(SDNode *N) {
  SDValue MulLHS, MulRHS, Addend;
  if (!matchFusableMulAdd(SDValue(N, 0), /*StayingInFR=*/false, MulLHS, MulRHS,
                          Addend))
    return false;
  SDLoc DL(N);
  SDValue FA = emitFRValue(MulLHS, DL);
  SDValue FB = emitFRValue(MulRHS, DL);
  SDValue FC = emitFRValue(Addend, DL);
  SDNode *Xma = CurDAG->getMachineNode(IA64::XMA_L, DL, MVT::f64,
                                       {FA, FB, FC, getP0()});
  SDNode *Getf = CurDAG->getMachineNode(IA64::GETF_SIG, DL, MVT::i64,
                                        SDValue(Xma, 0), getP0());
  ReplaceUses(SDValue(N, 0), SDValue(Getf, 0));
  CurDAG->RemoveDeadNode(N);
  return true;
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

  case ISD::TRAPPING_SDIV:
  case ISD::TRAPPING_UDIV:
  case ISD::TRAPPING_SREM:
  case ISD::TRAPPING_UREM: {
    unsigned Opc = N->getOpcode();
    SDValue Chain = N->getOperand(0);
    SDValue LHS = N->getOperand(1);
    SDValue RHS = N->getOperand(2);
    bool IsSigned = (Opc == ISD::TRAPPING_SDIV || Opc == ISD::TRAPPING_SREM);
    APInt High32 = APInt::getHighBitsSet(64, 32);
    bool Is32 = false;
    if (IsSigned) {
      bool LHS32 = CurDAG->ComputeNumSignBits(LHS) >= 33 ||
                   CurDAG->MaskedValueIsZero(LHS, High32);
      bool RHS32 = CurDAG->ComputeNumSignBits(RHS) >= 33 ||
                   CurDAG->MaskedValueIsZero(RHS, High32);
      Is32 = LHS32 && RHS32;
    } else {
      Is32 = CurDAG->MaskedValueIsZero(LHS, High32) &&
             CurDAG->MaskedValueIsZero(RHS, High32);
    }
    unsigned TargetOpc = 0;
    switch (Opc) {
    case ISD::TRAPPING_SDIV:
      TargetOpc = Is32 ? IA64::PSEUDO_SDIV32 : IA64::PSEUDO_SDIV64;
      break;
    case ISD::TRAPPING_UDIV:
      TargetOpc = Is32 ? IA64::PSEUDO_UDIV32 : IA64::PSEUDO_UDIV64;
      break;
    case ISD::TRAPPING_SREM:
      TargetOpc = Is32 ? IA64::PSEUDO_SREM32 : IA64::PSEUDO_SREM64;
      break;
    case ISD::TRAPPING_UREM:
      TargetOpc = Is32 ? IA64::PSEUDO_UREM32 : IA64::PSEUDO_UREM64;
      break;
    default:
      llvm_unreachable("Unexpected trapping div/rem opcode");
    }
    CurDAG->SelectNodeTo(N, TargetOpc, MVT::i64, MVT::Other,
                         {LHS, RHS, Chain});
    return;
  }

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
        (selectCombineOp(N) || selectMulAdd(N)))
      return;
    break;
  }

  case ISD::MUL:
    if (N->getValueType(0) == MVT::i64) {
      if (selectIntUnitMul(N, N->getOperand(0), N->getOperand(1)))
        return;
      selectIntMul(N, IA64::XMA_L, N->getOperand(0), N->getOperand(1));
      return;
    }
    break;

  case ISD::MULHS:
    if (N->getValueType(0) == MVT::i64) {
      selectIntMul(N, IA64::XMA_H, N->getOperand(0), N->getOperand(1));
      return;
    }
    break;

  case ISD::MULHU:
    if (N->getValueType(0) == MVT::i64) {
      selectIntMul(N, IA64::XMA_HU, N->getOperand(0), N->getOperand(1));
      return;
    }
    break;

  case ISD::INTRINSIC_WO_CHAIN: {
    unsigned IntNo = N->getConstantOperandVal(0);
    if (IntNo == Intrinsic::ia64_mulh && N->getValueType(0) == MVT::i64) {
      selectIntMul(N, IA64::XMA_H, N->getOperand(1), N->getOperand(2));
      return;
    }
    if (IntNo == Intrinsic::ia64_umulh && N->getValueType(0) == MVT::i64) {
      selectIntMul(N, IA64::XMA_HU, N->getOperand(1), N->getOperand(2));
      return;
    }
    break;
  }

  case ISD::AND:
    if (N->getValueType(0) == MVT::i1) {
      selectPredAndOr(N);
      return;
    }
    if (N->getValueType(0) == MVT::i64 && selectBitfieldAnd(N))
      return;
    break;

  case ISD::OR:
    if (N->getValueType(0) == MVT::i1) {
      selectPredAndOr(N);
      return;
    }
    if (N->getValueType(0) == MVT::i64 && selectCombineOp(N))
      return;
    break;

  case ISD::XOR:
    if (N->getValueType(0) == MVT::i1) {
      selectPredXor(N);
      return;
    }
    if (N->getValueType(0) == MVT::i64 && selectCombineOp(N))
      return;
    break;

  case ISD::SHL:
    if (N->getValueType(0) == MVT::i64) {
      if (auto *Sh = dyn_cast<ConstantSDNode>(N->getOperand(1))) {
        uint64_t Pos = Sh->getZExtValue();
        SDValue Inner = N->getOperand(0);
        if (Pos >= 1 && Pos < 64 && Inner.getOpcode() == ISD::AND &&
            Inner.hasOneUse()) {
          SDValue A = Inner.getOperand(0);
          SDValue B = Inner.getOperand(1);
          if (isa<ConstantSDNode>(A))
            std::swap(A, B);
          if (auto *MaskCN = dyn_cast<ConstantSDNode>(B)) {
            uint64_t EffMask = MaskCN->getZExtValue() & (~0ULL >> Pos);
            if (EffMask != 0 && isMask_64(EffMask)) {
              unsigned Len = static_cast<unsigned>(llvm::popcount(EffMask));
              if (Len == 64 - Pos && Pos <= 4) {
                CurDAG->SelectNodeTo(N, IA64::SHLADD, MVT::i64,
                                     {A, getI64Imm(Pos, DL), getR0(),
                                      getP0()});
                return;
              }
              CurDAG->SelectNodeTo(N, IA64::DEP_Z, MVT::i64,
                                   {A, getI64Imm(Pos, DL),
                                    getI64Imm(Len, DL), getP0()});
              return;
            }
          }
        }
      }
    }
    break;

  case ISD::SRL:
  case ISD::SRA:
    if (N->getValueType(0) == MVT::i64 &&
        (selectIntMulShift(N, /*MaskedTo16=*/false) || selectBitfieldShift(N)))
      return;
    break;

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
    int64_t DepImm8 = 0;
    unsigned DepPos = 0;
    unsigned DepLen = 0;
    if (IA64::matchDepZImm(static_cast<uint64_t>(Val), DepImm8, DepPos,
                           DepLen)) {
      CurDAG->SelectNodeTo(N, IA64::DEP_Z_IMM, MVT::i64,
                           {getI64Imm(DepImm8, DL), getI64Imm(DepPos, DL),
                            getI64Imm(DepLen, DL), getP0()});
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
      SDValue BitReg;
      unsigned BitPos = 0;
      matchTruncBitTest(N->getOperand(0), BitReg, BitPos);
      if (BitPos == 63) {
        SDNode *Cmp = CurDAG->getMachineNode(IA64::CMP_LT_UNC, DL, MVT::i1,
                                             MVT::i1, BitReg, getR0(), getP0());
        ReplaceUses(SDValue(N, 0), SDValue(Cmp, 0));
        CurDAG->RemoveDeadNode(N);
        return;
      }
      if (BitPos == 31) {
        SDNode *Cmp = CurDAG->getMachineNode(IA64::CMP4_LT_UNC, DL, MVT::i1,
                                             MVT::i1, BitReg, getR0(), getP0());
        ReplaceUses(SDValue(N, 0), SDValue(Cmp, 0));
        CurDAG->RemoveDeadNode(N);
        return;
      }
      // tbit.z.unc p1, p2 = r3, pos6 sets p2 = bit pos6 of r3.
      SDNode *TBit = CurDAG->getMachineNode(IA64::TBIT_Z_UNC, DL, MVT::i1,
                                            MVT::i1, BitReg,
                                            getI64Imm(BitPos, DL), getP0());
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

  case IA64ISD::STRICT_FCMP:
    selectStrictFCMP(N);
    return;

  case IA64ISD::SET_LOOP_COUNT: {
    MF->getInfo<IA64MachineFunctionInfo>()->setNeedsLcSave(true);
    SDValue Chain = N->getOperand(0);
    SDValue LCVal = N->getOperand(1);
    if (auto *CN = dyn_cast<ConstantSDNode>(LCVal)) {
      int64_t Imm = CN->getSExtValue();
      if (isInt<8>(Imm)) {
        CurDAG->SelectNodeTo(N, IA64::PSEUDO_SET_LC_IMM, MVT::Other,
                             getI64Imm(Imm, DL), Chain);
        return;
      }
    }
    CurDAG->SelectNodeTo(N, IA64::PSEUDO_SET_LC, MVT::Other, LCVal, Chain);
    return;
  }

  case IA64ISD::BR_CLOOP: {
    MF->getInfo<IA64MachineFunctionInfo>()->setNeedsLcSave(true);
    CurDAG->SelectNodeTo(N, IA64::BR_CLOOP_SPTK_MANY, MVT::Other,
                         N->getOperand(1), N->getOperand(0));
    return;
  }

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
  case IA64ISD::TAIL_CALL_IND:
    selectCALL(N, IA64::PSEUDO_TAIL_CALL_IND);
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

    SDValue StoreVal =
        maybeSignExtendTruncStoreConst(AN->getVal(), MemVT, DL);
    SDValue Ops[] = {AN->getBasePtr(), StoreVal, getP0(), AN->getChain()};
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
      ZxtOpc = IA64::ZXT4;
      break;
    case MVT::i64:
      Opc = IsPureRelease ? IA64::PSEUDO_CMPXCHG8_REL
                          : IA64::PSEUDO_CMPXCHG8_ACQ;
      break;
    default:
      llvm_unreachable("Unsupported ATOMIC_CMP_SWAP memory type on IA-64");
    }

    // cmpxchg{1,2,4} compares the full 64-bit ar.ccv against the zero-extended
    // memory value, so zero-extend CmpVal before PSEUDO_CMPXCHG* unless its
    // upper bits are already known zero.
    if (ZxtOpc != 0) {
      unsigned MemBits = AN->getMemoryVT().getSizeInBits();
      APInt HighMask = APInt::getHighBitsSet(64, 64 - MemBits);
      if (!CurDAG->MaskedValueIsZero(CmpVal, HighMask))
        CmpVal = SDValue(
            CurDAG->getMachineNode(ZxtOpc, DL, MVT::i64, CmpVal, getP0()), 0);
    }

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
    if (LD->isIndexed()) {
      bool Selected = selectIndexedLoad(LD);
      assert(Selected && "Unhandled indexed LOAD in IA64DAGToDAGISel");
      (void)Selected;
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

      // Ordered volatile/acquire integer & 64-bit packed SIMD loads use ld{1,2,4,8}.acq.
      if (ValVT == MVT::i64 || ValVT == MVT::v8i8 || ValVT == MVT::v4i16 ||
          ValVT == MVT::v2i32) {
        ISD::LoadExtType ExtType = LD->getExtensionType();
        unsigned LoadOpc = 0;
        unsigned SExtOpc = 0;
        if (ValVT != MVT::i64) {
          if (MemVT == ValVT)
            LoadOpc = IA64::LD8_ACQ;
        } else if (MemVT == MVT::i1 && ExtType == ISD::EXTLOAD) {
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
              LoadOpc, DL, CurDAG->getVTList(ValVT, MVT::Other), Ops);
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
    if (ST->isIndexed()) {
      bool Selected = selectIndexedStore(ST);
      assert(Selected && "Unhandled indexed STORE in IA64DAGToDAGISel");
      (void)Selected;
      return;
    }
    if (ST->isVolatile() || isReleaseOrStronger(ST->getSuccessOrdering())) {
      EVT ValVT = ST->getValue().getValueType();
      EVT MemVT = ST->getMemoryVT();

      // Ordered volatile/release integer & 64-bit packed SIMD stores use st{1,2,4,8}.rel.
      if (ValVT == MVT::i64 || ValVT == MVT::v8i8 || ValVT == MVT::v4i16 ||
          ValVT == MVT::v2i32) {
        unsigned StoreOpc = 0;
        if (ValVT != MVT::i64) {
          if (MemVT == ValVT && !ST->isTruncatingStore())
            StoreOpc = IA64::ST8_REL;
        } else if (MemVT == MVT::i8)
          StoreOpc = IA64::ST1_REL;
        else if (MemVT == MVT::i16)
          StoreOpc = IA64::ST2_REL;
        else if (MemVT == MVT::i32)
          StoreOpc = IA64::ST4_REL;
        else if (MemVT == MVT::i64)
          StoreOpc = IA64::ST8_REL;
        if (StoreOpc != 0) {
          SDValue StoreVal =
              ST->isTruncatingStore()
                  ? maybeSignExtendTruncStoreConst(ST->getValue(), MemVT, DL)
                  : ST->getValue();
          SDValue Ops[] = {ST->getBasePtr(), StoreVal, getP0(),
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
    if (ST->isTruncatingStore() && ST->getValue().getValueType() == MVT::i64) {
      EVT MemVT = ST->getMemoryVT();
      SDValue StoreVal =
          maybeSignExtendTruncStoreConst(ST->getValue(), MemVT, DL);
      if (StoreVal != ST->getValue()) {
        unsigned StoreOpc = 0;
        if (MemVT == MVT::i8)
          StoreOpc = IA64::ST1;
        else if (MemVT == MVT::i16)
          StoreOpc = IA64::ST2;
        else if (MemVT == MVT::i32)
          StoreOpc = IA64::ST4;
        if (StoreOpc != 0) {
          SDValue Ops[] = {ST->getBasePtr(), StoreVal, getP0(),
                           ST->getChain()};
          SDNode *StoreNode =
              CurDAG->getMachineNode(StoreOpc, DL, MVT::Other, Ops);
          CurDAG->setNodeMemRefs(cast<MachineSDNode>(StoreNode),
                                 {ST->getMemOperand()});
          ReplaceUses(SDValue(N, 0), SDValue(StoreNode, 0));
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
