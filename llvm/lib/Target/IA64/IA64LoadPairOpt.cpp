//===-- IA64LoadPairOpt.cpp - IA-64 Floating-Point Load Pair Fusion Pass --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Post-RA / post-IfConverter, pre-PostMachineScheduler optimization pass that
// fuses adjacent aligned single floating-point loads (`ldfs`, `ldfd`, `ldf8`)
// from consecutive offsets into a single architectural IA-64 floating-point
// load-pair instruction (`ldfps`, `ldfpd`, `ldfp8`, including post-increment
// M12 forms), halving M-port pressure.
//
// Enforces all Intel Itanium SDM Vol. 3 hardware requirements for `ldfp*`:
//  - Opposite destination register parity: `((f1_num ^ f2_num) & 1) == 1`,
//    with `f1 != f2` and neither `f0` nor `f1`
//  - Natural pair alignment: >= 8 bytes for `ldfps`, >= 16 bytes for
//    `ldfpd` / `ldfp8` (never volatile or atomic)
//  - Identical qualifying predicate and cache hint (`.nt1` / `.nta` / default)
//  - Exact liveness verification via LivePhysRegs before removing dead address
//    increments or writebacks
//
// Supports both Legacy Pass Manager and LLVM 24 New Pass Manager (NPM).
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalValue.h"
#include "llvm/InitializePasses.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <array>
#include <cstdint>

#define DEBUG_TYPE "ia64-load-pair-opt"

using namespace llvm;

namespace {

enum class FPLoadKind : uint8_t { None, Single, Double, Int64 };
enum class CacheHint : uint8_t { None, NT1, NTA };

struct FPLoadInfo {
  FPLoadKind Kind = FPLoadKind::None;
  CacheHint Hint = CacheHint::None;
  bool IsPostInc = false;
  int64_t PostIncImm = 0;
  unsigned ElemSize = 0;
  Align ReqAlign = Align(8);
  unsigned PairOpc = 0;
  unsigned PairIncOpc = 0;
  MCRegister DstReg;
  MCRegister BaseReg;
  MCRegister QPReg;
  bool DstIsDead = false;
  bool WbIsDead = false;
};

static bool classifyFPLoad(const MachineInstr &MI, FPLoadInfo &Info) {
  Info = FPLoadInfo{};
  switch (MI.getOpcode()) {
  // Single-precision (4-byte elements, 8-byte pair alignment).
  case IA64::LDFS:
    Info.Kind = FPLoadKind::Single;
    Info.Hint = CacheHint::None;
    Info.PairOpc = IA64::LDFPS;
    Info.PairIncOpc = IA64::LDFPS_INC;
    break;
  case IA64::LDFS_NT1:
    Info.Kind = FPLoadKind::Single;
    Info.Hint = CacheHint::NT1;
    Info.PairOpc = IA64::LDFPS_NT1;
    Info.PairIncOpc = IA64::LDFPS_NT1_INC;
    break;
  case IA64::LDFS_NTA:
    Info.Kind = FPLoadKind::Single;
    Info.Hint = CacheHint::NTA;
    Info.PairOpc = IA64::LDFPS_NTA;
    Info.PairIncOpc = IA64::LDFPS_NTA_INC;
    break;
  case IA64::LDFS_IMM:
    Info.Kind = FPLoadKind::Single;
    Info.Hint = CacheHint::None;
    Info.IsPostInc = true;
    Info.PairOpc = IA64::LDFPS;
    Info.PairIncOpc = IA64::LDFPS_INC;
    break;
  case IA64::LDFS_NT1_IMM:
    Info.Kind = FPLoadKind::Single;
    Info.Hint = CacheHint::NT1;
    Info.IsPostInc = true;
    Info.PairOpc = IA64::LDFPS_NT1;
    Info.PairIncOpc = IA64::LDFPS_NT1_INC;
    break;
  case IA64::LDFS_NTA_IMM:
    Info.Kind = FPLoadKind::Single;
    Info.Hint = CacheHint::NTA;
    Info.IsPostInc = true;
    Info.PairOpc = IA64::LDFPS_NTA;
    Info.PairIncOpc = IA64::LDFPS_NTA_INC;
    break;

  // Double-precision (8-byte elements, 16-byte pair alignment).
  case IA64::LDFD:
    Info.Kind = FPLoadKind::Double;
    Info.Hint = CacheHint::None;
    Info.PairOpc = IA64::LDFPD;
    Info.PairIncOpc = IA64::LDFPD_INC;
    break;
  case IA64::LDFD_NT1:
    Info.Kind = FPLoadKind::Double;
    Info.Hint = CacheHint::NT1;
    Info.PairOpc = IA64::LDFPD_NT1;
    Info.PairIncOpc = IA64::LDFPD_NT1_INC;
    break;
  case IA64::LDFD_NTA:
    Info.Kind = FPLoadKind::Double;
    Info.Hint = CacheHint::NTA;
    Info.PairOpc = IA64::LDFPD_NTA;
    Info.PairIncOpc = IA64::LDFPD_NTA_INC;
    break;
  case IA64::LDFD_IMM:
    Info.Kind = FPLoadKind::Double;
    Info.Hint = CacheHint::None;
    Info.IsPostInc = true;
    Info.PairOpc = IA64::LDFPD;
    Info.PairIncOpc = IA64::LDFPD_INC;
    break;
  case IA64::LDFD_NT1_IMM:
    Info.Kind = FPLoadKind::Double;
    Info.Hint = CacheHint::NT1;
    Info.IsPostInc = true;
    Info.PairOpc = IA64::LDFPD_NT1;
    Info.PairIncOpc = IA64::LDFPD_NT1_INC;
    break;
  case IA64::LDFD_NTA_IMM:
    Info.Kind = FPLoadKind::Double;
    Info.Hint = CacheHint::NTA;
    Info.IsPostInc = true;
    Info.PairOpc = IA64::LDFPD_NTA;
    Info.PairIncOpc = IA64::LDFPD_NTA_INC;
    break;

  // 8-byte integer-in-FP (8-byte elements, 16-byte pair alignment).
  case IA64::LDF8:
    Info.Kind = FPLoadKind::Int64;
    Info.Hint = CacheHint::None;
    Info.PairOpc = IA64::LDFP8;
    Info.PairIncOpc = IA64::LDFP8_INC;
    break;
  case IA64::LDF8_NT1:
    Info.Kind = FPLoadKind::Int64;
    Info.Hint = CacheHint::NT1;
    Info.PairOpc = IA64::LDFP8_NT1;
    Info.PairIncOpc = IA64::LDFP8_NT1_INC;
    break;
  case IA64::LDF8_NTA:
    Info.Kind = FPLoadKind::Int64;
    Info.Hint = CacheHint::NTA;
    Info.PairOpc = IA64::LDFP8_NTA;
    Info.PairIncOpc = IA64::LDFP8_NTA_INC;
    break;
  case IA64::LDF8_IMM:
    Info.Kind = FPLoadKind::Int64;
    Info.Hint = CacheHint::None;
    Info.IsPostInc = true;
    Info.PairOpc = IA64::LDFP8;
    Info.PairIncOpc = IA64::LDFP8_INC;
    break;
  case IA64::LDF8_NT1_IMM:
    Info.Kind = FPLoadKind::Int64;
    Info.Hint = CacheHint::NT1;
    Info.IsPostInc = true;
    Info.PairOpc = IA64::LDFP8_NT1;
    Info.PairIncOpc = IA64::LDFP8_NT1_INC;
    break;
  case IA64::LDF8_NTA_IMM:
    Info.Kind = FPLoadKind::Int64;
    Info.Hint = CacheHint::NTA;
    Info.IsPostInc = true;
    Info.PairOpc = IA64::LDFP8_NTA;
    Info.PairIncOpc = IA64::LDFP8_NTA_INC;
    break;

  default:
    return false;
  }

  if (MI.hasOrderedMemoryRef() || MI.hasUnmodeledSideEffects() ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return false;

  Info.ElemSize = (Info.Kind == FPLoadKind::Single) ? 4U : 8U;
  Info.ReqAlign = (Info.Kind == FPLoadKind::Single) ? Align(8) : Align(16);

  if (Info.IsPostInc) {
    if (MI.getNumOperands() < 5 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg() || !MI.getOperand(2).isReg() ||
        !MI.getOperand(3).isImm() || !MI.getOperand(4).isReg())
      return false;
    if (!MI.getOperand(0).getReg().isPhysical() ||
        !MI.getOperand(2).getReg().isPhysical() ||
        !MI.getOperand(4).getReg().isPhysical())
      return false;
    Info.DstReg = MI.getOperand(0).getReg().asMCReg();
    Info.DstIsDead = MI.getOperand(0).isDead();
    Info.WbIsDead = MI.getOperand(1).isDead();
    Info.BaseReg = MI.getOperand(2).getReg().asMCReg();
    Info.PostIncImm = MI.getOperand(3).getImm();
    Info.QPReg = MI.getOperand(4).getReg().asMCReg();
  } else {
    if (MI.getNumOperands() < 3 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg() || !MI.getOperand(2).isReg())
      return false;
    if (!MI.getOperand(0).getReg().isPhysical() ||
        !MI.getOperand(1).getReg().isPhysical() ||
        !MI.getOperand(2).getReg().isPhysical())
      return false;
    Info.DstReg = MI.getOperand(0).getReg().asMCReg();
    Info.DstIsDead = MI.getOperand(0).isDead();
    Info.BaseReg = MI.getOperand(1).getReg().asMCReg();
    Info.QPReg = MI.getOperand(2).getReg().asMCReg();
  }

  // Restrict load-pair fusion to unpredicated loads (qp == p0) targeting
  // writable FP registers f2..f127 from writable GRs r1..r127.
  return Info.QPReg == IA64::P0 && Info.DstReg >= IA64::F2 &&
         Info.DstReg <= IA64::F127 && Info.BaseReg >= IA64::R1 &&
         Info.BaseReg <= IA64::R127;
}

static bool haveOppositeFPParity(MCRegister F1, MCRegister F2) {
  if (F1 < IA64::F2 || F1 > IA64::F127 || F2 < IA64::F2 || F2 > IA64::F127)
    return false;
  if (F1 == F2)
    return false;
  unsigned N1 = F1 - IA64::F0;
  unsigned N2 = F2 - IA64::F0;
  return ((N1 ^ N2) & 1U) == 1U;
}

static bool hasValidPairMemOperands(const MachineInstr &FirstLD,
                                    const MachineInstr &SecondLD,
                                    Align ReqAlign) {
  if (!FirstLD.hasOneMemOperand() || !SecondLD.hasOneMemOperand())
    return false;
  const MachineMemOperand *MMO1 = *FirstLD.memoperands_begin();
  const MachineMemOperand *MMO2 = *SecondLD.memoperands_begin();
  if (!MMO1 || !MMO2 || MMO1->isVolatile() || MMO2->isVolatile() ||
      MMO1->isAtomic() || MMO2->isAtomic())
    return false;
  return MMO1->getAlign() >= ReqAlign;
}

static bool isBarrierForLoadMotion(const MachineInstr &MI) {
  return MI.isCall() || MI.isBranch() || MI.isReturn() || MI.isTerminator() ||
         MI.isInlineAsm() || MI.mayStore() || MI.hasOrderedMemoryRef() ||
         MI.hasUnmodeledSideEffects() || MI.getDesc().isTrap() ||
         MI.isPosition();
}

static bool isAddsOffset(const MachineInstr &MI, MCRegister &Dst,
                         MCRegister &Src, int64_t &Imm, MCRegister &QP) {
  if (MI.getOpcode() != IA64::ADDS || MI.getNumOperands() < 4)
    return false;
  if (!MI.getOperand(0).isReg() || !MI.getOperand(1).isImm() ||
      !MI.getOperand(2).isReg() || !MI.getOperand(3).isReg())
    return false;
  if (!MI.getOperand(0).getReg().isPhysical() ||
      !MI.getOperand(2).getReg().isPhysical() ||
      !MI.getOperand(3).getReg().isPhysical())
    return false;
  Dst = MI.getOperand(0).getReg().asMCReg();
  Imm = MI.getOperand(1).getImm();
  Src = MI.getOperand(2).getReg().asMCReg();
  QP = MI.getOperand(3).getReg().asMCReg();
  return true;
}

static bool isRegLiveAfter(const MachineBasicBlock &MBB,
                           const MachineInstr &AfterMI, MCRegister Reg,
                           const TargetRegisterInfo *TRI) {
  LivePhysRegs LPR(*TRI);
  LPR.addLiveOuts(MBB);
  for (auto It = MBB.end(); It != MBB.begin();) {
    --It;
    if (&*It == &AfterMI)
      return LPR.contains(Reg);
    LPR.stepBackward(*It);
  }
  return true;
}

static bool isRangeSafeForLoadPullUp(MachineBasicBlock::iterator Begin,
                                     MachineBasicBlock::iterator End,
                                     MCRegister LaterDst, MCRegister BaseReg,
                                     MCRegister QPReg,
                                     const TargetRegisterInfo *TRI,
                                     bool ForbidBaseRead,
                                     const MachineInstr *SkipMI = nullptr) {
  for (auto It = Begin; It != End; ++It) {
    if (&*It == SkipMI || It->isDebugInstr() || It->isMetaInstruction())
      continue;
    if (isBarrierForLoadMotion(*It))
      return false;
    if (It->modifiesRegister(LaterDst, TRI) || It->readsRegister(LaterDst, TRI))
      return false;
    if (It->modifiesRegister(BaseReg, TRI))
      return false;
    if (ForbidBaseRead && It->readsRegister(BaseReg, TRI))
      return false;
    if (QPReg != IA64::P0 && It->modifiesRegister(QPReg, TRI))
      return false;
  }
  return true;
}

static void clearKillFlagsInRange(MachineBasicBlock::iterator Begin,
                                  MachineBasicBlock::iterator End,
                                  MCRegister Reg,
                                  const TargetRegisterInfo *TRI) {
  for (auto It = Begin; It != End; ++It) {
    if (It->isDebugInstr())
      continue;
    for (MachineOperand &MO : It->operands()) {
      if (MO.isReg() && MO.isUse() && MO.isKill() && MO.getReg().isPhysical() &&
          TRI->regsOverlap(MO.getReg().asMCReg(), Reg))
        MO.setIsKill(false);
    }
  }
}

static bool optimizeMBBLoadPairs(MachineBasicBlock &MBB,
                                 const IA64InstrInfo &TII,
                                 const TargetRegisterInfo *TRI) {
  constexpr unsigned MaxWindow = 8;
  bool Changed = false;
  bool LocalChanged = true;

  while (LocalChanged) {
    LocalChanged = false;

    for (auto It = MBB.begin(); It != MBB.end(); ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction())
        continue;

      FPLoadInfo L1;
      if (!classifyFPLoad(*It, L1))
        continue;

      MachineInstr &MI1 = *It;

      // Pattern 1: Post-increment chain:
      //   ldfs f1 = [rBase], ElemSize  ; ... ; ldfs f2 = [rBase](, ElemSize)
      if (L1.IsPostInc && L1.PostIncImm == static_cast<int64_t>(L1.ElemSize)) {
        unsigned Steps = 0;
        for (auto Jt = std::next(It); Jt != MBB.end() && Steps < MaxWindow;
             ++Jt) {
          if (Jt->isDebugInstr() || Jt->isMetaInstruction())
            continue;
          ++Steps;

          FPLoadInfo L2;
          if (classifyFPLoad(*Jt, L2) && L2.Kind == L1.Kind &&
              L2.Hint == L1.Hint && L2.BaseReg == L1.BaseReg &&
              L2.QPReg == L1.QPReg &&
              haveOppositeFPParity(L1.DstReg, L2.DstReg) &&
              hasValidPairMemOperands(MI1, *Jt, L1.ReqAlign)) {
            bool BothPostInc =
                L2.IsPostInc &&
                L2.PostIncImm == static_cast<int64_t>(L1.ElemSize);
            bool DropPostInc =
                !L2.IsPostInc &&
                !isRegLiveAfter(MBB, *Jt, L1.BaseReg, TRI);
            if ((BothPostInc || DropPostInc) &&
                isRangeSafeForLoadPullUp(std::next(It), Jt, L2.DstReg,
                                         L1.BaseReg, L1.QPReg, TRI,
                                         /*ForbidBaseRead=*/true)) {
              DebugLoc DL = MI1.getDebugLoc();
              MachineInstr *MI2 = &*Jt;
              if (BothPostInc) {
                auto Pair =
                    BuildMI(MBB, It, DL, TII.get(L1.PairIncOpc))
                        .addReg(L1.DstReg,
                                RegState::Define | getDeadRegState(L1.DstIsDead))
                        .addReg(L2.DstReg,
                                RegState::Define | getDeadRegState(L2.DstIsDead))
                        .addReg(L1.BaseReg,
                                RegState::Define | getDeadRegState(L2.WbIsDead))
                        .addReg(L1.BaseReg)
                        .addReg(L1.QPReg);
                Pair.addMemOperand(*MI1.memoperands_begin());
                Pair.addMemOperand(*MI2->memoperands_begin());
              } else {
                auto Pair =
                    BuildMI(MBB, It, DL, TII.get(L1.PairOpc))
                        .addReg(L1.DstReg,
                                RegState::Define | getDeadRegState(L1.DstIsDead))
                        .addReg(L2.DstReg,
                                RegState::Define | getDeadRegState(L2.DstIsDead))
                        .addReg(L1.BaseReg)
                        .addReg(L1.QPReg);
                Pair.addMemOperand(*MI1.memoperands_begin());
                Pair.addMemOperand(*MI2->memoperands_begin());
              }
              MI1.eraseFromParent();
              MI2->eraseFromParent();
              Changed = true;
              LocalChanged = true;
              break;
            }
          }

          if (isBarrierForLoadMotion(*Jt) ||
              Jt->modifiesRegister(L1.BaseReg, TRI) ||
              Jt->readsRegister(L1.BaseReg, TRI) ||
              (L1.QPReg != IA64::P0 && Jt->modifiesRegister(L1.QPReg, TRI)))
            break;
        }
        if (LocalChanged)
          break;
        continue;
      }

      if (L1.IsPostInc)
        continue;

      // Pattern 2: `ldfs f1 = [rBase]` followed by `adds rTmp = ElemSize, rBase`
      // (or preceded by `adds rTmp = ElemSize, rBase`) and `ldfs f2 = [rTmp]`.
      // Also handles in-place increment `adds rBase = ElemSize, rBase`.
      MachineInstr *PriorAddMI = nullptr;
      MCRegister PriorTmpReg;
      {
        unsigned BackSteps = 0;
        for (auto BIt = It; BIt != MBB.begin() && BackSteps < MaxWindow;) {
          --BIt;
          if (BIt->isDebugInstr() || BIt->isMetaInstruction())
            continue;
          ++BackSteps;
          MCRegister Dst, Src, QP;
          int64_t Imm = 0;
          if (isAddsOffset(*BIt, Dst, Src, Imm, QP) && Dst != Src &&
              Src == L1.BaseReg &&
              Imm == static_cast<int64_t>(L1.ElemSize) && QP == L1.QPReg) {
            // Verify Dst is not clobbered between BIt and It.
            bool Clobbered = false;
            for (auto CIt = std::next(BIt); CIt != It; ++CIt) {
              if (CIt->isDebugInstr() || CIt->isMetaInstruction())
                continue;
              if (CIt->modifiesRegister(Dst, TRI)) {
                Clobbered = true;
                break;
              }
            }
            if (!Clobbered) {
              PriorAddMI = &*BIt;
              PriorTmpReg = Dst;
            }
            break;
          }
          if (BIt->modifiesRegister(L1.BaseReg, TRI) ||
              (L1.QPReg != IA64::P0 && BIt->modifiesRegister(L1.QPReg, TRI)))
            break;
        }
      }

      // Pattern 2a: Reverse-order pair:
      //   adds rTmp = ElemSize, rBase ; ... ; ldfs f2 = [rTmp] ; ... ; ldfs f1 = [rBase]
      if (PriorAddMI) {
        for (auto Jt = std::next(PriorAddMI->getIterator()); Jt != It; ++Jt) {
          if (Jt->isDebugInstr() || Jt->isMetaInstruction())
            continue;
          FPLoadInfo L2;
          if (classifyFPLoad(*Jt, L2) && !L2.IsPostInc &&
              L2.Kind == L1.Kind && L2.Hint == L1.Hint &&
              L2.BaseReg == PriorTmpReg && L2.QPReg == L1.QPReg &&
              haveOppositeFPParity(L1.DstReg, L2.DstReg) &&
              hasValidPairMemOperands(MI1, *Jt, L1.ReqAlign) &&
              isRangeSafeForLoadPullUp(std::next(Jt), It, L1.DstReg,
                                       L1.BaseReg, L1.QPReg, TRI,
                                       /*ForbidBaseRead=*/false)) {
            bool TmpUsedElsewhere = false;
            bool TmpClobbered = false;
            for (auto CIt = std::next(PriorAddMI->getIterator()); CIt != It;
                 ++CIt) {
              if (CIt == Jt || CIt->isDebugInstr() || CIt->isMetaInstruction())
                continue;
              if (CIt->modifiesRegister(PriorTmpReg, TRI)) {
                TmpClobbered = true;
                break;
              }
              if (CIt->readsRegister(PriorTmpReg, TRI))
                TmpUsedElsewhere = true;
            }
            DebugLoc DL = Jt->getDebugLoc();
            MachineInstr *MI2 = &*Jt;
            auto Pair =
                BuildMI(MBB, Jt, DL, TII.get(L1.PairOpc))
                    .addReg(L1.DstReg,
                            RegState::Define | getDeadRegState(L1.DstIsDead))
                    .addReg(L2.DstReg,
                            RegState::Define | getDeadRegState(L2.DstIsDead))
                    .addReg(L1.BaseReg)
                    .addReg(L1.QPReg);
            Pair.addMemOperand(*MI1.memoperands_begin());
            Pair.addMemOperand(*MI2->memoperands_begin());
            clearKillFlagsInRange(PriorAddMI->getIterator(), Jt, L1.BaseReg,
                                  TRI);
            bool EraseAdd =
                !TmpUsedElsewhere && !TmpClobbered &&
                !isRegLiveAfter(MBB, MI1, PriorTmpReg, TRI);
            if (EraseAdd)
              PriorAddMI->eraseFromParent();
            MI1.eraseFromParent();
            MI2->eraseFromParent();
            Changed = true;
            LocalChanged = true;
            break;
          }
        }
        if (LocalChanged)
          break;
      }

      MachineInstr *MidAddMI = nullptr;
      MCRegister MidTmpReg;
      bool MidIsInPlace = false;
      unsigned FwdSteps = 0;
      for (auto Jt = std::next(It); Jt != MBB.end() && FwdSteps < MaxWindow;
           ++Jt) {
        if (Jt->isDebugInstr() || Jt->isMetaInstruction())
          continue;
        ++FwdSteps;

        MCRegister AddDst, AddSrc, AddQP;
        int64_t AddImm = 0;
        if (!MidAddMI && isAddsOffset(*Jt, AddDst, AddSrc, AddImm, AddQP) &&
            AddSrc == L1.BaseReg &&
            AddImm == static_cast<int64_t>(L1.ElemSize) &&
            AddQP == L1.QPReg) {
          MidAddMI = &*Jt;
          MidTmpReg = AddDst;
          MidIsInPlace = (AddDst == L1.BaseReg);
          continue;
        }

        FPLoadInfo L2;
        if (classifyFPLoad(*Jt, L2) && L2.Kind == L1.Kind &&
            L2.Hint == L1.Hint && L2.QPReg == L1.QPReg &&
            haveOppositeFPParity(L1.DstReg, L2.DstReg) &&
            hasValidPairMemOperands(MI1, *Jt, L1.ReqAlign)) {
          MachineInstr *UseAdd = nullptr;
          bool IsInPlaceChain = false;
          if (MidAddMI && L2.BaseReg == MidTmpReg) {
            UseAdd = MidAddMI;
            IsInPlaceChain = MidIsInPlace;
          } else if (!MidIsInPlace && PriorAddMI && L2.BaseReg == PriorTmpReg) {
            UseAdd = PriorAddMI;
          }

          if (UseAdd) {
            bool CanFuseInPlaceInc =
                IsInPlaceChain && L2.IsPostInc &&
                L2.PostIncImm == static_cast<int64_t>(L1.ElemSize);
            bool CanFuseNonInc = !L2.IsPostInc;
            if (IsInPlaceChain && CanFuseNonInc &&
                isRegLiveAfter(MBB, *Jt, L1.BaseReg, TRI))
              CanFuseNonInc = false;

            if ((CanFuseInPlaceInc || CanFuseNonInc) &&
                isRangeSafeForLoadPullUp(
                    std::next(It), Jt, L2.DstReg, L1.BaseReg, L1.QPReg, TRI,
                    /*ForbidBaseRead=*/IsInPlaceChain,
                    /*SkipMI=*/IsInPlaceChain ? UseAdd : nullptr)) {
              // Ensure UseAdd's destination was not clobbered before Jt.
              bool AddDstClean = true;
              bool AddDstUsedElsewhere = false;
              for (auto CIt = std::next(UseAdd->getIterator()); CIt != Jt;
                   ++CIt) {
                if (CIt->isDebugInstr() || CIt->isMetaInstruction())
                  continue;
                if (CIt->modifiesRegister(L2.BaseReg, TRI)) {
                  AddDstClean = false;
                  break;
                }
                if (CIt->readsRegister(L2.BaseReg, TRI))
                  AddDstUsedElsewhere = true;
              }
              if (AddDstClean) {
                DebugLoc DL = MI1.getDebugLoc();
                MachineInstr *MI2 = &*Jt;
                if (CanFuseInPlaceInc) {
                  auto Pair =
                      BuildMI(MBB, It, DL, TII.get(L1.PairIncOpc))
                          .addReg(L1.DstReg, RegState::Define |
                                                 getDeadRegState(L1.DstIsDead))
                          .addReg(L2.DstReg, RegState::Define |
                                                 getDeadRegState(L2.DstIsDead))
                          .addReg(L1.BaseReg, RegState::Define |
                                                  getDeadRegState(L2.WbIsDead))
                          .addReg(L1.BaseReg)
                          .addReg(L1.QPReg);
                  Pair.addMemOperand(*MI1.memoperands_begin());
                  Pair.addMemOperand(*MI2->memoperands_begin());
                } else {
                  auto Pair =
                      BuildMI(MBB, It, DL, TII.get(L1.PairOpc))
                          .addReg(L1.DstReg, RegState::Define |
                                                 getDeadRegState(L1.DstIsDead))
                          .addReg(L2.DstReg, RegState::Define |
                                                 getDeadRegState(L2.DstIsDead))
                          .addReg(L1.BaseReg)
                          .addReg(L1.QPReg);
                  Pair.addMemOperand(*MI1.memoperands_begin());
                  Pair.addMemOperand(*MI2->memoperands_begin());
                }

                bool EraseAdd =
                    IsInPlaceChain ||
                    (!AddDstUsedElsewhere &&
                     !isRegLiveAfter(MBB, *MI2, L2.BaseReg, TRI));
                if (!EraseAdd && UseAdd == PriorAddMI)
                  clearKillFlagsInRange(UseAdd->getIterator(), It, L1.BaseReg,
                                        TRI);
                if (EraseAdd)
                  UseAdd->eraseFromParent();
                MI1.eraseFromParent();
                MI2->eraseFromParent();
                Changed = true;
                LocalChanged = true;
                break;
              }
            }
          }
        }

        if (isBarrierForLoadMotion(*Jt) ||
            Jt->modifiesRegister(L1.BaseReg, TRI) ||
            (L1.QPReg != IA64::P0 && Jt->modifiesRegister(L1.QPReg, TRI)))
          break;
        if (MidAddMI && !MidIsInPlace && Jt->modifiesRegister(MidTmpReg, TRI))
          MidAddMI = nullptr;
        if (PriorAddMI && Jt->modifiesRegister(PriorTmpReg, TRI))
          PriorAddMI = nullptr;
      }

      if (LocalChanged)
        break;
    }
  }

  return Changed;
}

//===----------------------------------------------------------------------===//
// Post-RA Struct-Walking Post-Increment Load/Store Chaining
//===----------------------------------------------------------------------===//

struct PostIncMemInfo {
  bool IsLoad = false;
  bool IsIntLoad = false;
  unsigned PostIncOpc = 0;
  unsigned PostIncRegOpc = 0;
  MCRegister DataReg; // DstReg for loads, ValReg for stores.
  MCRegister BaseReg;
  MCRegister QPReg;
  unsigned BaseOpIdx = 0;
};

static bool classifyPostIncMemOp(const MachineInstr &MI, PostIncMemInfo &Info) {
  Info = PostIncMemInfo{};
  switch (MI.getOpcode()) {
  // Integer loads (Format M1 -> Format M3 / M2), including speculative (.s),
  // advanced (.a), and speculative-advanced (.sa) variants.
#define IA64_CASE_INT_LD(BASE)                                                 \
  case IA64::BASE:                                                             \
    Info.IsLoad = true;                                                        \
    Info.IsIntLoad = true;                                                     \
    Info.PostIncOpc = IA64::BASE##_IMM;                                        \
    Info.PostIncRegOpc = IA64::BASE##_REG;                                     \
    break;                                                                     \
  case IA64::BASE##_NT1:                                                       \
    Info.IsLoad = true;                                                        \
    Info.IsIntLoad = true;                                                     \
    Info.PostIncOpc = IA64::BASE##_NT1_IMM;                                    \
    Info.PostIncRegOpc = IA64::BASE##_NT1_REG;                                 \
    break;                                                                     \
  case IA64::BASE##_NTA:                                                       \
    Info.IsLoad = true;                                                        \
    Info.IsIntLoad = true;                                                     \
    Info.PostIncOpc = IA64::BASE##_NTA_IMM;                                    \
    Info.PostIncRegOpc = IA64::BASE##_NTA_REG;                                 \
    break;

  IA64_CASE_INT_LD(LD1)
  IA64_CASE_INT_LD(LD2)
  IA64_CASE_INT_LD(LD4)
  IA64_CASE_INT_LD(LD8)
  IA64_CASE_INT_LD(LD1_S)
  IA64_CASE_INT_LD(LD2_S)
  IA64_CASE_INT_LD(LD4_S)
  IA64_CASE_INT_LD(LD8_S)
  IA64_CASE_INT_LD(LD1_A)
  IA64_CASE_INT_LD(LD2_A)
  IA64_CASE_INT_LD(LD4_A)
  IA64_CASE_INT_LD(LD8_A)
  IA64_CASE_INT_LD(LD1_SA)
  IA64_CASE_INT_LD(LD2_SA)
  IA64_CASE_INT_LD(LD4_SA)
  IA64_CASE_INT_LD(LD8_SA)
#undef IA64_CASE_INT_LD

  // Floating-point loads (Format M6 -> Format M8 / M7), including .s/.a/.sa.
#define IA64_CASE_FP_LD(BASE)                                                  \
  case IA64::BASE:                                                             \
    Info.IsLoad = true;                                                        \
    Info.PostIncOpc = IA64::BASE##_IMM;                                        \
    Info.PostIncRegOpc = IA64::BASE##_REG;                                     \
    break;                                                                     \
  case IA64::BASE##_NT1:                                                       \
    Info.IsLoad = true;                                                        \
    Info.PostIncOpc = IA64::BASE##_NT1_IMM;                                    \
    Info.PostIncRegOpc = IA64::BASE##_NT1_REG;                                 \
    break;                                                                     \
  case IA64::BASE##_NTA:                                                       \
    Info.IsLoad = true;                                                        \
    Info.PostIncOpc = IA64::BASE##_NTA_IMM;                                    \
    Info.PostIncRegOpc = IA64::BASE##_NTA_REG;                                 \
    break;

  IA64_CASE_FP_LD(LDFS)
  IA64_CASE_FP_LD(LDFD)
  IA64_CASE_FP_LD(LDF8)
  IA64_CASE_FP_LD(LDFE)
  IA64_CASE_FP_LD(LDFS_S)
  IA64_CASE_FP_LD(LDFD_S)
  IA64_CASE_FP_LD(LDF8_S)
  IA64_CASE_FP_LD(LDFE_S)
  IA64_CASE_FP_LD(LDFS_A)
  IA64_CASE_FP_LD(LDFD_A)
  IA64_CASE_FP_LD(LDF8_A)
  IA64_CASE_FP_LD(LDFE_A)
  IA64_CASE_FP_LD(LDFS_SA)
  IA64_CASE_FP_LD(LDFD_SA)
  IA64_CASE_FP_LD(LDF8_SA)
  IA64_CASE_FP_LD(LDFE_SA)
#undef IA64_CASE_FP_LD

  // Integer stores (Format M4 -> Format M5).
  case IA64::ST1:
    Info.PostIncOpc = IA64::ST1_IMM;
    break;
  case IA64::ST1_NTA:
    Info.PostIncOpc = IA64::ST1_NTA_IMM;
    break;
  case IA64::ST2:
    Info.PostIncOpc = IA64::ST2_IMM;
    break;
  case IA64::ST2_NTA:
    Info.PostIncOpc = IA64::ST2_NTA_IMM;
    break;
  case IA64::ST4:
    Info.PostIncOpc = IA64::ST4_IMM;
    break;
  case IA64::ST4_NTA:
    Info.PostIncOpc = IA64::ST4_NTA_IMM;
    break;
  case IA64::ST8:
    Info.PostIncOpc = IA64::ST8_IMM;
    break;
  case IA64::ST8_NTA:
    Info.PostIncOpc = IA64::ST8_NTA_IMM;
    break;

  // Floating-point stores (Format M9 -> Format M10).
  case IA64::STFS:
    Info.PostIncOpc = IA64::STFS_IMM;
    break;
  case IA64::STFS_NTA:
    Info.PostIncOpc = IA64::STFS_NTA_IMM;
    break;
  case IA64::STFD:
    Info.PostIncOpc = IA64::STFD_IMM;
    break;
  case IA64::STFD_NTA:
    Info.PostIncOpc = IA64::STFD_NTA_IMM;
    break;
  case IA64::STF8:
    Info.PostIncOpc = IA64::STF8_IMM;
    break;
  case IA64::STF8_NTA:
    Info.PostIncOpc = IA64::STF8_NTA_IMM;
    break;
  case IA64::STFE:
    Info.PostIncOpc = IA64::STFE_IMM;
    break;
  case IA64::STFE_NTA:
    Info.PostIncOpc = IA64::STFE_NTA_IMM;
    break;

  default:
    return false;
  }

  if (MI.hasOrderedMemoryRef() || MI.hasUnmodeledSideEffects() ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) ||
      MI.getNumOperands() != MI.getDesc().getNumOperands() ||
      MI.memoperands_empty())
    return false;

  for (const MachineMemOperand *MMO : MI.memoperands()) {
    if (!MMO || MMO->isVolatile() || MMO->isAtomic())
      return false;
  }

  if (MI.getNumOperands() < 3 || !MI.getOperand(0).isReg() ||
      !MI.getOperand(1).isReg() || !MI.getOperand(2).isReg())
    return false;
  if (!MI.getOperand(0).getReg().isPhysical() ||
      !MI.getOperand(1).getReg().isPhysical() ||
      !MI.getOperand(2).getReg().isPhysical())
    return false;

  if (Info.IsLoad) {
    Info.DataReg = MI.getOperand(0).getReg().asMCReg();
    Info.BaseReg = MI.getOperand(1).getReg().asMCReg();
    Info.BaseOpIdx = 1;
  } else {
    Info.BaseReg = MI.getOperand(0).getReg().asMCReg();
    Info.DataReg = MI.getOperand(1).getReg().asMCReg();
    Info.BaseOpIdx = 0;
  }
  Info.QPReg = MI.getOperand(2).getReg().asMCReg();

  if (MI.getOperand(Info.BaseOpIdx).isUndef())
    return false;

  return Info.QPReg >= IA64::P0 && Info.QPReg <= IA64::P63 &&
         Info.BaseReg >= IA64::R1 && Info.BaseReg <= IA64::R127;
}

static bool isWritableWalkBase(MCRegister Reg, const MachineRegisterInfo &MRI) {
  return Reg >= IA64::R2 && Reg <= IA64::R127 && Reg != IA64::R12 &&
         Reg != IA64::R13 && !MRI.isReserved(Reg);
}

static bool isPostIncBarrier(const MachineInstr &MI) {
  return MI.isCall() || MI.isBranch() || MI.isReturn() || MI.isTerminator() ||
         MI.isInlineAsm() || MI.hasUnmodeledSideEffects() ||
         MI.getDesc().isTrap() || MI.isPosition() ||
         MI.getFlag(MachineInstr::FrameSetup) ||
         MI.getFlag(MachineInstr::FrameDestroy);
}

static void buildPostIncMemOp(MachineBasicBlock &MBB, MachineInstr &OldMI,
                              const PostIncMemInfo &Info, MCRegister WalkReg,
                              int64_t Delta, bool WbIsDead,
                              const IA64InstrInfo &TII) {
  DebugLoc DL = OldMI.getDebugLoc();
  uint32_t MIFlags = OldMI.getFlags();
  if (Info.IsLoad) {
    const MachineOperand &DstOp = OldMI.getOperand(0);
    RegState DstState = RegState::Define | getDeadRegState(DstOp.isDead()) |
                        getRenamableRegState(DstOp.isRenamable());
    RegState WbState =
        RegState::Define |
        (Info.IsIntLoad ? RegState::EarlyClobber : RegState::NoFlags) |
        getDeadRegState(WbIsDead);
    auto NewMI = BuildMI(MBB, OldMI, DL, TII.get(Info.PostIncOpc))
                     .addReg(Info.DataReg, DstState)
                     .addReg(WalkReg, WbState)
                     .addReg(WalkReg)
                     .addImm(Delta)
                     .addReg(Info.QPReg)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(OldMI);
  } else {
    const MachineOperand &ValOp = OldMI.getOperand(1);
    bool KeepKill = ValOp.isKill() && (!ValOp.getReg().isPhysical() ||
                                       ValOp.getReg().asMCReg() != WalkReg);
    RegState ValState = getKillRegState(KeepKill) |
                        getUndefRegState(ValOp.isUndef()) |
                        getRenamableRegState(ValOp.isRenamable());
    auto NewMI = BuildMI(MBB, OldMI, DL, TII.get(Info.PostIncOpc))
                     .addReg(WalkReg,
                             RegState::Define | getDeadRegState(WbIsDead))
                     .addReg(WalkReg)
                     .addReg(Info.DataReg, ValState)
                     .addImm(Delta)
                     .addReg(Info.QPReg)
                     .setMIFlags(MIFlags);
    NewMI.cloneMemRefs(OldMI);
  }
}

static void buildPostIncRegMemOp(MachineBasicBlock &MBB, MachineInstr &OldMI,
                                 const PostIncMemInfo &Info, MCRegister WalkReg,
                                 MCRegister StrideReg, bool WbIsDead,
                                 const IA64InstrInfo &TII) {
  assert(Info.IsLoad && Info.PostIncRegOpc != 0 &&
         "Register post-increment requires a load instruction");
  DebugLoc DL = OldMI.getDebugLoc();
  uint32_t MIFlags = OldMI.getFlags();
  const MachineOperand &DstOp = OldMI.getOperand(0);
  RegState DstState = RegState::Define | getDeadRegState(DstOp.isDead()) |
                      getRenamableRegState(DstOp.isRenamable());
  RegState WbState =
      RegState::Define |
      (Info.IsIntLoad ? RegState::EarlyClobber : RegState::NoFlags) |
      getDeadRegState(WbIsDead);
  auto NewMI = BuildMI(MBB, OldMI, DL, TII.get(Info.PostIncRegOpc))
                   .addReg(Info.DataReg, DstState)
                   .addReg(WalkReg, WbState)
                   .addReg(WalkReg)
                   .addReg(StrideReg)
                   .addReg(Info.QPReg)
                   .setMIFlags(MIFlags);
  NewMI.cloneMemRefs(OldMI);
}

static bool tryChainFieldWalk(MachineBasicBlock &MBB,
                              MachineBasicBlock::iterator RootIt,
                              const PostIncMemInfo &M0, MCRegister WalkReg,
                              MCRegister RootBase, int64_t StartOff,
                              const IA64InstrInfo &TII,
                              const TargetRegisterInfo *TRI) {
  constexpr unsigned MaxBackWindow = 16;
  constexpr unsigned MaxFwdWindow = 32;

  struct DerivedEntry {
    MachineInstr *AddMI = nullptr;
    MCRegister Reg;
    int64_t Offset = 0;
    bool UsedOutside = false;
    SmallVector<unsigned, 2> ChainIndices;
  };

  struct ChainStep {
    MachineInstr *MI = nullptr;
    PostIncMemInfo Info;
    int64_t Offset = 0;
    int DerivedIdx = -1; // -1 for root step M0.
  };

  SmallVector<DerivedEntry, 8> Entries;
  DenseMap<MCRegister, unsigned> ActiveEntry;

  // Scan backward from RootIt to pick up `adds rTk = off_k, RootBase` hoisted
  // ahead of M0 whose destination rTk is not read or clobbered before M0.
  SmallDenseSet<MCRegister, 16> TouchedBeforeM0;
  for (const MachineOperand &MO : RootIt->operands()) {
    if (MO.isReg() && MO.getReg().isPhysical())
      TouchedBeforeM0.insert(MO.getReg().asMCReg());
  }

  unsigned BackSteps = 0;
  for (auto BIt = RootIt; BIt != MBB.begin() && BackSteps < MaxBackWindow;) {
    --BIt;
    if (BIt->isDebugInstr() || BIt->isMetaInstruction())
      continue;
    ++BackSteps;
    if (isPostIncBarrier(*BIt) || BIt->modifiesRegister(RootBase, TRI) ||
        (M0.QPReg != IA64::P0 && BIt->modifiesRegister(M0.QPReg, TRI)))
      break;

    MCRegister AddDst, AddSrc, AddQP;
    int64_t AddImm = 0;
    if (isAddsOffset(*BIt, AddDst, AddSrc, AddImm, AddQP) &&
        (AddQP == M0.QPReg || AddQP == IA64::P0) && AddSrc == RootBase &&
        AddDst != WalkReg && AddDst != RootBase &&
        !TouchedBeforeM0.count(AddDst) && !ActiveEntry.count(AddDst)) {
      unsigned Idx = Entries.size();
      Entries.push_back({&*BIt, AddDst, AddImm, false, {}});
      ActiveEntry[AddDst] = Idx;
    }

    for (const MachineOperand &MO : BIt->operands()) {
      if (MO.isReg() && MO.getReg().isPhysical())
        TouchedBeforeM0.insert(MO.getReg().asMCReg());
    }
  }

  SmallVector<ChainStep, 8> Chain;
  Chain.push_back({&*RootIt, M0, StartOff, -1});

  bool RootBaseModified = false;
  unsigned FwdSteps = 0;
  for (auto Jt = std::next(RootIt); Jt != MBB.end() && FwdSteps < MaxFwdWindow;
       ++Jt) {
    if (Jt->isDebugInstr() || Jt->isMetaInstruction())
      continue;
    ++FwdSteps;
    if (isPostIncBarrier(*Jt) ||
        (M0.QPReg != IA64::P0 && Jt->modifiesRegister(M0.QPReg, TRI)))
      break;

    MCRegister AddDst, AddSrc, AddQP;
    int64_t AddImm = 0;
    if (!RootBaseModified &&
        isAddsOffset(*Jt, AddDst, AddSrc, AddImm, AddQP) &&
        (AddQP == M0.QPReg || AddQP == IA64::P0) && AddSrc == RootBase &&
        AddDst != RootBase) {
      unsigned Idx = Entries.size();
      Entries.push_back({&*Jt, AddDst, AddImm, false, {}});
      ActiveEntry[AddDst] = Idx;
      continue;
    }

    PostIncMemInfo Acc;
    auto Found = ActiveEntry.end();
    if (classifyPostIncMemOp(*Jt, Acc) && Acc.QPReg == M0.QPReg)
      Found = ActiveEntry.find(Acc.BaseReg);

    if (Found != ActiveEntry.end()) {
      DerivedEntry &E = Entries[Found->second];
      int64_t Delta = E.Offset - Chain.back().Offset;
      bool ValUsesBase = !Acc.IsLoad && Acc.DataReg == Acc.BaseReg;
      bool PrevClobberedWalk =
          Chain.back().Info.IsIntLoad && Chain.back().Info.DataReg == WalkReg;
      bool WalkReadSafe = (Acc.BaseReg == WalkReg)
                              ? !ValUsesBase
                              : !Jt->readsRegister(WalkReg, TRI);
      if (!E.UsedOutside && !ValUsesBase && !PrevClobberedWalk &&
          WalkReadSafe && isInt<9>(Delta)) {
        unsigned StepIdx = Chain.size();
        Chain.push_back({&*Jt, Acc, E.Offset, static_cast<int>(Found->second)});
        E.ChainIndices.push_back(StepIdx);

        // Track reads/clobbers of other active derived registers by this step
        // (e.g. storing another derived pointer as the value operand).
        SmallVector<MCRegister, 4> ToErase;
        for (const auto &KV : ActiveEntry) {
          if (KV.first != Acc.BaseReg && Jt->readsRegister(KV.first, TRI))
            Entries[KV.second].UsedOutside = true;
          if (Jt->modifiesRegister(KV.first, TRI))
            ToErase.push_back(KV.first);
        }
        for (MCRegister R : ToErase)
          ActiveEntry.erase(R);

        if (Jt->modifiesRegister(RootBase, TRI))
          RootBaseModified = true;
        if (Jt->modifiesRegister(WalkReg, TRI))
          break; // WalkReg overwritten: valid only as final step of chain.
        continue;
      }
    }

    if (Jt->readsRegister(WalkReg, TRI) || Jt->modifiesRegister(WalkReg, TRI))
      break;
    if (Jt->modifiesRegister(RootBase, TRI))
      RootBaseModified = true;

    SmallVector<MCRegister, 4> ToErase;
    for (const auto &KV : ActiveEntry) {
      if (Jt->readsRegister(KV.first, TRI))
        Entries[KV.second].UsedOutside = true;
      if (Jt->modifiesRegister(KV.first, TRI))
        ToErase.push_back(KV.first);
    }
    for (MCRegister R : ToErase)
      ActiveEntry.erase(R);
  }

  if (Chain.size() < 2)
    return false;

  // Validate longest valid prefix Chain[0..Len-1] (Len >= 2).
  unsigned ValidLen = 0;
  SmallPtrSet<MachineInstr *, 8> ValidAdds;
  for (unsigned Len = Chain.size(); Len >= 2; --Len) {
    SmallVector<unsigned, 8> UsedEntryIds;
    SmallPtrSet<MachineInstr *, 8> CandidateAdds;
    DenseMap<const MachineInstr *, unsigned> ChainStepByMI;
    for (unsigned I = 0; I < Len; ++I) {
      ChainStepByMI[Chain[I].MI] = I;
      if (Chain[I].DerivedIdx >= 0) {
        unsigned EIdx = static_cast<unsigned>(Chain[I].DerivedIdx);
        if (CandidateAdds.insert(Entries[EIdx].AddMI).second)
          UsedEntryIds.push_back(EIdx);
      }
    }
    if (UsedEntryIds.empty())
      continue;

    bool OK = true;
    // Check intermediate deltas and @earlyclobber legality.
    for (unsigned I = 0; I + 1 < Len; ++I) {
      int64_t Delta = Chain[I + 1].Offset - Chain[I].Offset;
      if (!isInt<9>(Delta)) {
        OK = false;
        break;
      }
      if (Chain[I].Info.IsIntLoad && Chain[I].Info.DataReg == WalkReg) {
        OK = false;
        break;
      }
    }
    if (!OK)
      continue;

    // Verify WalkReg is not read by any surviving non-chain instruction in
    // (M0, Chain[Len-1]) and is not modified before Chain[Len-1].
    MachineInstr *LastMI = Chain[Len - 1].MI;
    for (auto It = std::next(RootIt); &*It != LastMI; ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction())
        continue;
      if (M0.QPReg != IA64::P0 && It->modifiesRegister(M0.QPReg, TRI)) {
        OK = false;
        break;
      }
      if (CandidateAdds.count(&*It))
        continue;
      if (ChainStepByMI.count(&*It)) {
        if (It->modifiesRegister(WalkReg, TRI)) {
          OK = false;
          break;
        }
        continue;
      }
      if (It->readsRegister(WalkReg, TRI) ||
          It->modifiesRegister(WalkReg, TRI)) {
        OK = false;
        break;
      }
    }
    if (!OK)
      continue;

    // WalkReg must be dead after LastMI (unless LastMI is an unpredicated
    // integer load defining WalkReg, in which case LastMI unconditionally
    // consumes the walking address and writes the loaded result into WalkReg).
    bool LastOverwritesWalk = M0.QPReg == IA64::P0 &&
                              Chain[Len - 1].Info.IsIntLoad &&
                              Chain[Len - 1].Info.DataReg == WalkReg;
    if (!LastOverwritesWalk && isRegLiveAfter(MBB, *LastMI, WalkReg, TRI))
      continue;

    // Verify every candidate AddMI's destination register is used ONLY by
    // Chain[1..Len-1] (as base operand) and is dead after its last use.
    for (unsigned EIdx : UsedEntryIds) {
      const DerivedEntry &E = Entries[EIdx];
      if (E.UsedOutside) {
        OK = false;
        break;
      }
      MachineInstr *LastUseMI = nullptr;
      bool LastUseOverwrites = false;
      for (unsigned StepIdx : E.ChainIndices) {
        if (StepIdx < Len) {
          LastUseMI = Chain[StepIdx].MI;
          LastUseOverwrites = M0.QPReg == IA64::P0 &&
                              Chain[StepIdx].Info.IsIntLoad &&
                              Chain[StepIdx].Info.DataReg == E.Reg;
        }
      }
      if (!LastUseMI) {
        OK = false;
        break;
      }
      for (auto It = std::next(E.AddMI->getIterator()); &*It != LastUseMI;
           ++It) {
        if (It->isDebugInstr() || It->isMetaInstruction())
          continue;
        if (It->modifiesRegister(E.Reg, TRI)) {
          OK = false;
          break;
        }
        if (It->readsRegister(E.Reg, TRI)) {
          auto SIt = ChainStepByMI.find(&*It);
          if (SIt == ChainStepByMI.end() ||
              Chain[SIt->second].DerivedIdx != static_cast<int>(EIdx)) {
            OK = false;
            break;
          }
        }
      }
      if (!OK)
        break;
      if (E.Reg != WalkReg && !LastUseOverwrites &&
          isRegLiveAfter(MBB, *LastUseMI, E.Reg, TRI)) {
        OK = false;
        break;
      }
    }
    if (!OK)
      continue;

    ValidLen = Len;
    ValidAdds = std::move(CandidateAdds);
    break;
  }

  if (ValidLen < 2)
    return false;

  auto RewriteLane = [&](ArrayRef<unsigned> Lane, MCRegister LaneWalkReg) {
    for (unsigned K = 0; K < Lane.size(); ++K) {
      unsigned Idx = Lane[K];
      MachineInstr *OldMI = Chain[Idx].MI;
      int64_t Delta =
          (K + 1 < Lane.size())
              ? (Chain[Lane[K + 1]].Offset - Chain[Idx].Offset)
              : 0;
      if (Delta != 0) {
        buildPostIncMemOp(MBB, *OldMI, Chain[Idx].Info, LaneWalkReg, Delta,
                          /*WbIsDead=*/false, TII);
        OldMI->eraseFromParent();
      } else {
        MachineOperand &BaseOp = OldMI->getOperand(Chain[Idx].Info.BaseOpIdx);
        BaseOp.setReg(LaneWalkReg);
        for (MachineOperand &MO : OldMI->operands()) {
          if (MO.isReg() && MO.isUse() && MO.isKill() &&
              MO.getReg().isPhysical() &&
              TRI->regsOverlap(MO.getReg().asMCReg(), LaneWalkReg))
            MO.setIsKill(false);
        }
      }
    }
  };

  // Preserve 2-wide M-port ILP on Itanium 2 / Poulson (2 load ports, 2 store
  // ports):
  //  - For ValidLen == 2, fold when Delta == 0, when Chain[0] -> Chain[1] is
  //    already RAW-serialized, or under -Os/-Oz. At -O2, do NOT treat RA
  //    reusing WalkReg (`AddDst == WalkReg`) as serialized: leave unchained so
  //    PostMachineScheduler's AntiDepBreaker can break the WAW anti-dep and
  //    co-issue both memory operations 2-wide.
  //  - For ValidLen >= 3, prefer Dual-Lane Stride-2 chaining (scavenging a
  //    free volatile scratch GR when OddEntry.Reg == WalkReg or OddEntry.Reg
  //    is clobbered/live across Lane 1), falling back to Single-Lane walking
  //    only under OptSize.
  if (ValidLen == 2) {
    int64_t Delta = Chain[1].Offset - Chain[0].Offset;
    if (Delta != 0) {
      bool AlreadySerialized = MBB.getParent()->getFunction().hasOptSize();
      if (!AlreadySerialized) {
        MCRegister LoadedReg =
            Chain[0].Info.IsLoad ? Chain[0].Info.DataReg : MCRegister();
        bool LoadedRedef = false;
        for (auto It = std::next(Chain[0].MI->getIterator());; ++It) {
          if (!It->isDebugInstr() && !It->isMetaInstruction()) {
            if (LoadedReg.isValid() && !LoadedRedef) {
              if (It->readsRegister(LoadedReg, TRI)) {
                AlreadySerialized = true;
                break;
              }
              if (&*It != Chain[1].MI && It->modifiesRegister(LoadedReg, TRI))
                LoadedRedef = true;
            }
            if (&*It != Chain[1].MI && It->mayStore()) {
              AlreadySerialized = true;
              break;
            }
          }
          if (&*It == Chain[1].MI)
            break;
        }
        if (!AlreadySerialized &&
            (Chain[0].Info.IsLoad != Chain[1].Info.IsLoad) &&
            !TII.areMemAccessesTriviallyDisjoint(*Chain[0].MI, *Chain[1].MI))
          AlreadySerialized = true;
      }

      if (!AlreadySerialized)
        return false;
    }

    SmallVector<unsigned, 2> PairLane = {0, 1};
    RewriteLane(PairLane, WalkReg);
    for (MachineInstr *AddMI : ValidAdds)
      AddMI->eraseFromParent();
    return true;
  }

  // Try Dual-Lane Stride-2 Chaining for ValidLen >= 3. When OddEntry.Reg
  // collides with WalkReg or cannot survive across Lane 1 (e.g. self-clobbering
  // loads `ld r14 = [r14]`), scavenge a free volatile scratch GR for Lane 1 and
  // rewrite KeepAddMI's destination to that scratch register.
  auto tryDualLane = [&]() -> bool {
    int OddEntryIdx = Chain[1].DerivedIdx;
    if (OddEntryIdx < 0)
      return false;
    const DerivedEntry &OddEntry = Entries[static_cast<unsigned>(OddEntryIdx)];
    MachineInstr *KeepAddMI = OddEntry.AddMI;

    SmallVector<unsigned, 8> Lane0, Lane1;
    for (unsigned I = 0; I < ValidLen; ++I) {
      if ((I & 1) == 0)
        Lane0.push_back(I);
      else
        Lane1.push_back(I);
    }

    for (unsigned Idx : Lane0) {
      if (Chain[Idx].DerivedIdx == OddEntryIdx)
        return false;
    }

    for (unsigned K = 0; K + 1 < Lane0.size(); ++K) {
      unsigned Cur = Lane0[K], Nxt = Lane0[K + 1];
      int64_t Delta = Chain[Nxt].Offset - Chain[Cur].Offset;
      if (!isInt<9>(Delta))
        return false;
      if (Delta != 0 && Chain[Cur].Info.IsIntLoad &&
          Chain[Cur].Info.DataReg == WalkReg)
        return false;
    }

    bool KeepBeforeM0 = false;
    for (auto It = MBB.begin(); &*It != Chain[0].MI; ++It) {
      if (&*It == KeepAddMI) {
        KeepBeforeM0 = true;
        break;
      }
    }
    bool NeedHoistKeepAdd = (WalkReg == RootBase) && !KeepBeforeM0;

    SmallPtrSet<MachineInstr *, 8> AddsToErase;
    for (MachineInstr *AddMI : ValidAdds) {
      if (AddMI != KeepAddMI)
        AddsToErase.insert(AddMI);
    }
    if (AddsToErase.empty())
      return false;

    // For >= 4 independent loads at -O2, require enough non-memory ALU work
    // in MBB so erasing address `adds` does not starve `.mmi` I-slots into
    // 2-op `[ld | ld | nop.i]` bundles.
    if (ValidLen >= 4 && !MBB.getParent()->getFunction().hasOptSize()) {
      bool AllLoads = true;
      for (unsigned I = 0; I < ValidLen; ++I) {
        if (!Chain[I].Info.IsLoad) {
          AllLoads = false;
          break;
        }
      }
      if (AllLoads) {
        unsigned NonMemALUs = 0;
        for (const MachineInstr &BMI : MBB) {
          if (BMI.isDebugInstr() || BMI.isMetaInstruction() ||
              BMI.mayLoadOrStore() || BMI.isBranch() || BMI.isCall() ||
              BMI.isReturn() || BMI.isTerminator() ||
              AddsToErase.contains(&BMI))
            continue;
          ++NonMemALUs;
        }
        if (NonMemALUs < 2)
          return false;
      }
    }

    const MachineRegisterInfo &MRI = MBB.getParent()->getRegInfo();

    auto validateWalkReg1 = [&](MCRegister Cand, bool IsScavenged) -> bool {
      if (!Cand.isValid() || Cand == WalkReg || Cand == RootBase ||
          Cand == M0.QPReg)
        return false;
      if (NeedHoistKeepAdd) {
        for (auto It = Chain[0].MI->getIterator(); &*It != KeepAddMI; ++It) {
          if (It->isDebugInstr() || It->isMetaInstruction())
            continue;
          if (It->readsRegister(Cand, TRI) || It->modifiesRegister(Cand, TRI))
            return false;
          if (&*It != Chain[0].MI && It->modifiesRegister(RootBase, TRI))
            return false;
        }
      }
      if (Lane1.size() >= 2) {
        if (!isWritableWalkBase(Cand, MRI))
          return false;
        for (unsigned K = 0; K + 1 < Lane1.size(); ++K) {
          unsigned Cur = Lane1[K], Nxt = Lane1[K + 1];
          int64_t Delta = Chain[Nxt].Offset - Chain[Cur].Offset;
          if (!isInt<9>(Delta))
            return false;
          if (Delta != 0 && Chain[Cur].Info.IsIntLoad &&
              Chain[Cur].Info.DataReg == Cand)
            return false;
        }
        MachineInstr *LastOddMI = Chain[Lane1.back()].MI;
        SmallPtrSet<const MachineInstr *, 8> Lane1MIs;
        for (unsigned Idx : Lane1)
          Lane1MIs.insert(Chain[Idx].MI);
        auto StartIt = NeedHoistKeepAdd ? Chain[0].MI->getIterator()
                                        : std::next(KeepAddMI->getIterator());
        for (auto It = StartIt; &*It != LastOddMI; ++It) {
          if (It->isDebugInstr() || It->isMetaInstruction())
            continue;
          if (&*It == KeepAddMI || AddsToErase.count(&*It) ||
              Lane1MIs.count(&*It))
            continue;
          if (It->readsRegister(Cand, TRI) || It->modifiesRegister(Cand, TRI))
            return false;
        }
        bool LastOddOverwrites = M0.QPReg == IA64::P0 &&
                                 Chain[Lane1.back()].Info.IsIntLoad &&
                                 Chain[Lane1.back()].Info.DataReg == Cand;
        if (!LastOddOverwrites && isRegLiveAfter(MBB, *LastOddMI, Cand, TRI))
          return false;
      } else if (IsScavenged) {
        auto StartIt = NeedHoistKeepAdd ? Chain[0].MI->getIterator()
                                        : std::next(KeepAddMI->getIterator());
        for (auto It = StartIt; &*It != Chain[1].MI; ++It) {
          if (It->isDebugInstr() || It->isMetaInstruction())
            continue;
          if (&*It == KeepAddMI || AddsToErase.count(&*It))
            continue;
          if (It->readsRegister(Cand, TRI) || It->modifiesRegister(Cand, TRI))
            return false;
        }
        if (isRegLiveAfter(MBB, *Chain[1].MI, Cand, TRI))
          return false;
      }
      return true;
    };

    MCRegister WalkReg1 = OddEntry.Reg;
    bool ScavengedWalkReg1 = false;
    if (!validateWalkReg1(WalkReg1, /*IsScavenged=*/false)) {
      static constexpr MCRegister ScratchCands[] = {
          IA64::R14, IA64::R15, IA64::R16, IA64::R17, IA64::R18, IA64::R19,
          IA64::R20, IA64::R21, IA64::R22, IA64::R23, IA64::R24, IA64::R25,
          IA64::R26, IA64::R27, IA64::R28, IA64::R29, IA64::R30, IA64::R31,
          IA64::R8,  IA64::R9,  IA64::R10, IA64::R11, IA64::R2,  IA64::R3};

      auto RangeBegin =
          KeepBeforeM0 ? KeepAddMI->getIterator() : Chain[0].MI->getIterator();
      auto RangeEnd = Chain[ValidLen - 1].MI->getIterator();

      LivePhysRegs LPR(*TRI);
      LPR.addLiveOuts(MBB);
      for (auto RIt = MBB.end(); RIt != std::next(RangeEnd);) {
        --RIt;
        LPR.stepBackward(*RIt);
      }
      SmallDenseSet<MCRegister, 32> BusyRegs;
      auto markLive = [&]() {
        for (MCRegister R : ScratchCands)
          if (LPR.contains(R))
            BusyRegs.insert(R);
      };
      markLive();
      for (auto RIt = std::next(RangeEnd); RIt != RangeBegin;) {
        --RIt;
        for (const MachineOperand &MO : RIt->operands()) {
          if (MO.isReg() && MO.getReg().isPhysical())
            BusyRegs.insert(MO.getReg().asMCReg());
          else if (MO.isRegMask()) {
            for (MCRegister R : ScratchCands)
              if (MO.clobbersPhysReg(R))
                BusyRegs.insert(R);
          }
        }
        LPR.stepBackward(*RIt);
        markLive();
      }

      MCRegister NewWalkReg1;
      for (MCRegister Cand : ScratchCands) {
        if (!isWritableWalkBase(Cand, MRI) || BusyRegs.count(Cand))
          continue;
        if (validateWalkReg1(Cand, /*IsScavenged=*/true)) {
          NewWalkReg1 = Cand;
          break;
        }
      }
      if (!NewWalkReg1.isValid())
        return false;
      WalkReg1 = NewWalkReg1;
      ScavengedWalkReg1 = true;
    }

    if (ScavengedWalkReg1) {
      KeepAddMI->getOperand(0).setReg(WalkReg1);
      KeepAddMI->getOperand(0).setIsDead(false);
    }

    if (NeedHoistKeepAdd) {
      for (MachineOperand &MO : KeepAddMI->operands()) {
        if (MO.isReg() && MO.isUse() && MO.isKill() &&
            MO.getReg().isPhysical() &&
            TRI->regsOverlap(MO.getReg().asMCReg(), RootBase))
          MO.setIsKill(false);
      }
      MBB.splice(Chain[0].MI->getIterator(), &MBB, KeepAddMI->getIterator());
    }

    RewriteLane(Lane0, WalkReg);
    if (Lane1.size() >= 2 || ScavengedWalkReg1)
      RewriteLane(Lane1, WalkReg1);
    for (MachineInstr *AddMI : AddsToErase)
      AddMI->eraseFromParent();
    return true;
  };

  if (tryDualLane())
    return true;

  // Single-lane fallback for ValidLen >= 3 ONLY under OptSize; at -O2 leave
  // independent `adds + mem` unchained so PostMachineScheduler's AntiDepBreaker
  // can break WAW anti-deps and co-issue 2-wide.
  if (!MBB.getParent()->getFunction().hasOptSize())
    return false;

  SmallVector<unsigned, 8> AllSteps;
  for (unsigned I = 0; I < ValidLen; ++I)
    AllSteps.push_back(I);
  RewriteLane(AllSteps, WalkReg);
  for (MachineInstr *AddMI : ValidAdds)
    AddMI->eraseFromParent();
  return true;
}

/// When `M0` is an unpredicated self-clobbering integer load
/// (`adds WalkReg = off0, RootBase ; ld* WalkReg = [WalkReg]`), scan
/// LivePhysRegs across `[SeedAdd, WindowEnd]` for a free writable volatile
/// scratch GR `NewWalkReg` (disjoint from every load destination in the chain)
/// and rename `SeedAdd` + `M0` to unlock post-increment field walking.
static bool tryRenameWalkRegForLoadChain(MachineBasicBlock &MBB,
                                         MachineBasicBlock::iterator RootIt,
                                         const PostIncMemInfo &M0,
                                         MCRegister WalkReg,
                                         const IA64InstrInfo &TII,
                                         const TargetRegisterInfo *TRI,
                                         const MachineRegisterInfo &MRI) {
  if (!M0.IsIntLoad || M0.DataReg != WalkReg || M0.QPReg != IA64::P0)
    return false;

  // Find the defining `adds WalkReg = off0, RootBase` within 16 instructions.
  SmallDenseSet<MCRegister, 16> ModBetween;
  unsigned BackSteps = 0;
  MachineInstr *SeedAdd = nullptr;
  MCRegister RootBase;
  int64_t StartOff = 0;
  for (auto BIt = RootIt; BIt != MBB.begin() && BackSteps < 16;) {
    --BIt;
    if (BIt->isDebugInstr() || BIt->isMetaInstruction())
      continue;
    ++BackSteps;
    if (isPostIncBarrier(*BIt))
      break;
    MCRegister AddDst, AddSrc, AddQP;
    int64_t AddImm = 0;
    if (isAddsOffset(*BIt, AddDst, AddSrc, AddImm, AddQP) &&
        AddDst == WalkReg) {
      if (AddQP == IA64::P0 && AddSrc != IA64::R0 && AddSrc != WalkReg &&
          !ModBetween.count(AddSrc)) {
        SeedAdd = &*BIt;
        RootBase = AddSrc;
        StartOff = AddImm;
      }
      break;
    }
    if (BIt->readsRegister(WalkReg, TRI) || BIt->modifiesRegister(WalkReg, TRI))
      break;
    for (const MachineOperand &MO : BIt->operands()) {
      if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical())
        ModBetween.insert(MO.getReg().asMCReg());
    }
  }
  if (!SeedAdd || !RootBase.isValid())
    return false;

  // Determine the forward window (up to MaxFwdWindow = 32 non-debug steps) and
  // check that at least one follow-up `adds` from RootBase exists so we only
  // rename when a chain can actually form.
  constexpr unsigned MaxFwdWindow = 32;
  MachineBasicBlock::iterator WindowEnd = RootIt;
  SmallDenseSet<MCRegister, 16> ForbiddenRegs;
  ForbiddenRegs.insert(RootBase);
  ForbiddenRegs.insert(WalkReg);
  ForbiddenRegs.insert(M0.DataReg);
  bool SawFollowUpAdd = false;
  unsigned FwdSteps = 0;
  for (auto Jt = std::next(RootIt); Jt != MBB.end() && FwdSteps < MaxFwdWindow;
       ++Jt) {
    if (Jt->isDebugInstr() || Jt->isMetaInstruction())
      continue;
    ++FwdSteps;
    if (isPostIncBarrier(*Jt))
      break;
    WindowEnd = Jt;

    MCRegister AddDst, AddSrc, AddQP;
    int64_t AddImm = 0;
    if (isAddsOffset(*Jt, AddDst, AddSrc, AddImm, AddQP) &&
        AddQP == IA64::P0 && AddSrc == RootBase && AddDst != RootBase)
      SawFollowUpAdd = true;

    PostIncMemInfo Acc;
    if (classifyPostIncMemOp(*Jt, Acc) && Acc.IsIntLoad)
      ForbiddenRegs.insert(Acc.DataReg);
  }
  // Also allow backward-hoisted `adds` from RootBase before M0.
  if (!SawFollowUpAdd) {
    unsigned BackScan = 0;
    for (auto BIt = RootIt; BIt != MBB.begin() && BackScan < 16;) {
      --BIt;
      if (BIt->isDebugInstr() || BIt->isMetaInstruction())
        continue;
      ++BackScan;
      if (isPostIncBarrier(*BIt) || BIt->modifiesRegister(RootBase, TRI))
        break;
      MCRegister AddDst, AddSrc, AddQP;
      int64_t AddImm = 0;
      if (&*BIt != SeedAdd &&
          isAddsOffset(*BIt, AddDst, AddSrc, AddImm, AddQP) &&
          AddQP == IA64::P0 && AddSrc == RootBase && AddDst != WalkReg &&
          AddDst != RootBase) {
        SawFollowUpAdd = true;
        break;
      }
    }
  }
  if (!SawFollowUpAdd || WindowEnd == RootIt)
    return false;

  static constexpr MCRegister ScratchCands[] = {
      IA64::R14, IA64::R15, IA64::R16, IA64::R17, IA64::R18, IA64::R19,
      IA64::R20, IA64::R21, IA64::R22, IA64::R23, IA64::R24, IA64::R25,
      IA64::R26, IA64::R27, IA64::R28, IA64::R29, IA64::R30, IA64::R31,
      IA64::R8,  IA64::R9,  IA64::R10, IA64::R11, IA64::R2,  IA64::R3};

  // Compute registers live or touched anywhere across [SeedAdd, WindowEnd].
  LivePhysRegs LPR(*TRI);
  LPR.addLiveOuts(MBB);
  for (auto RIt = MBB.end(); RIt != std::next(WindowEnd);) {
    --RIt;
    LPR.stepBackward(*RIt);
  }
  SmallDenseSet<MCRegister, 32> BusyRegs;
  auto markLive = [&]() {
    for (MCRegister R : ScratchCands)
      if (LPR.contains(R))
        BusyRegs.insert(R);
  };
  markLive();
  auto SeedIt = SeedAdd->getIterator();
  for (auto RIt = std::next(WindowEnd); RIt != SeedIt;) {
    --RIt;
    for (const MachineOperand &MO : RIt->operands()) {
      if (MO.isReg() && MO.getReg().isPhysical())
        BusyRegs.insert(MO.getReg().asMCReg());
      else if (MO.isRegMask()) {
        for (MCRegister R : ScratchCands)
          if (MO.clobbersPhysReg(R))
            BusyRegs.insert(R);
      }
    }
    LPR.stepBackward(*RIt);
    markLive();
  }

  MCRegister NewWalkReg;
  for (MCRegister Cand : ScratchCands) {
    if (!isWritableWalkBase(Cand, MRI))
      continue;
    if (BusyRegs.count(Cand) || ForbiddenRegs.count(Cand))
      continue;
    NewWalkReg = Cand;
    break;
  }
  if (!NewWalkReg.isValid())
    return false;

  // Tentatively rename SeedAdd + M0 to NewWalkReg and run tryChainFieldWalk.
  MachineOperand &SeedDstOp = SeedAdd->getOperand(0);
  MachineOperand &M0BaseOp = RootIt->getOperand(M0.BaseOpIdx);
  bool OrigSeedDead = SeedDstOp.isDead();
  bool OrigBaseKill = M0BaseOp.isKill();

  SeedDstOp.setReg(NewWalkReg);
  SeedDstOp.setIsDead(false);
  M0BaseOp.setReg(NewWalkReg);
  M0BaseOp.setIsKill(false);

  PostIncMemInfo M0Renamed = M0;
  M0Renamed.BaseReg = NewWalkReg;
  if (tryChainFieldWalk(MBB, RootIt, M0Renamed, NewWalkReg, RootBase, StartOff,
                        TII, TRI))
    return true;

  // Restore original operands if no chain formed.
  SeedDstOp.setReg(WalkReg);
  SeedDstOp.setIsDead(OrigSeedDead);
  M0BaseOp.setReg(WalkReg);
  M0BaseOp.setIsKill(OrigBaseKill);
  return false;
}

static bool optimizeMBBPostInc(MachineBasicBlock &MBB,
                               const IA64InstrInfo &TII,
                               const TargetRegisterInfo *TRI,
                               const MachineRegisterInfo &MRI) {
  constexpr unsigned MaxPtrAdvWindow = 16;
  bool Changed = false;
  bool LocalChanged = true;

  while (LocalChanged) {
    LocalChanged = false;

    for (auto It = MBB.begin(); It != MBB.end(); ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction())
        continue;

      PostIncMemInfo M0;
      if (!classifyPostIncMemOp(*It, M0))
        continue;

      MCRegister WalkReg = M0.BaseReg;
      if (!isWritableWalkBase(WalkReg, MRI))
        continue;
      if (M0.IsIntLoad && M0.DataReg == WalkReg) {
        if (tryRenameWalkRegForLoadChain(MBB, It, M0, WalkReg, TII, TRI, MRI)) {
          Changed = true;
          LocalChanged = true;
          break;
        }
        continue;
      }

      // Pattern 1a: Dead-base struct walk starting at offset 0 on WalkReg.
      if (tryChainFieldWalk(MBB, It, M0, WalkReg, WalkReg, /*StartOff=*/0, TII,
                            TRI)) {
        Changed = true;
        LocalChanged = true;
        break;
      }

      // Pattern 1b: Non-zero-offset struct walk where WalkReg was derived from
      // `adds WalkReg = off0, RootBase` (allows chaining even when RootBase is
      // r12 SP or a live parameter register without ever mutating RootBase).
      {
        SmallDenseSet<MCRegister, 16> ModBetween;
        unsigned BackSteps = 0;
        MCRegister RootBase;
        int64_t StartOff = 0;
        for (auto BIt = It; BIt != MBB.begin() && BackSteps < 16;) {
          --BIt;
          if (BIt->isDebugInstr() || BIt->isMetaInstruction())
            continue;
          ++BackSteps;
          if (isPostIncBarrier(*BIt) ||
              (M0.QPReg != IA64::P0 && BIt->modifiesRegister(M0.QPReg, TRI)))
            break;
          MCRegister AddDst, AddSrc, AddQP;
          int64_t AddImm = 0;
          if (isAddsOffset(*BIt, AddDst, AddSrc, AddImm, AddQP) &&
              AddDst == WalkReg) {
            if ((AddQP == M0.QPReg || AddQP == IA64::P0) &&
                AddSrc != IA64::R0 && AddSrc != WalkReg &&
                !ModBetween.count(AddSrc)) {
              RootBase = AddSrc;
              StartOff = AddImm;
            }
            break;
          }
          if (BIt->modifiesRegister(WalkReg, TRI))
            break;
          for (const MachineOperand &MO : BIt->operands()) {
            if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical())
              ModBetween.insert(MO.getReg().asMCReg());
          }
        }
        if (RootBase.isValid() &&
            tryChainFieldWalk(MBB, It, M0, WalkReg, RootBase, StartOff, TII,
                              TRI)) {
          Changed = true;
          LocalChanged = true;
          break;
        }
      }

      // Pattern 2: Explicit pointer advance:
      //   ld/st [rB] ; ... ; adds rB = simm9, rB -> ld/st [rB], simm9
      //   ld    [rB] ; ... ; add  rB = rB, rS    -> ld    [rB], rS
      unsigned Steps = 0;
      SmallDenseSet<MCRegister, 16> ModInWindow;
      for (auto Jt = std::next(It);
           Jt != MBB.end() && Steps < MaxPtrAdvWindow; ++Jt) {
        if (Jt->isDebugInstr() || Jt->isMetaInstruction())
          continue;
        ++Steps;
        if (isPostIncBarrier(*Jt) ||
            (M0.QPReg != IA64::P0 && Jt->modifiesRegister(M0.QPReg, TRI)))
          break;

        MCRegister AddDst, AddSrc, AddQP;
        int64_t AddImm = 0;
        if (isAddsOffset(*Jt, AddDst, AddSrc, AddImm, AddQP) &&
            AddQP == M0.QPReg && AddDst == WalkReg && AddSrc == WalkReg &&
            AddImm != 0 && isInt<9>(AddImm)) {
          bool WbIsDead = Jt->getOperand(0).isDead();
          buildPostIncMemOp(MBB, *It, M0, WalkReg, AddImm, WbIsDead, TII);
          Jt->eraseFromParent();
          It->eraseFromParent();
          Changed = true;
          LocalChanged = true;
          break;
        }

        // Register-increment `add rB = rB, rStride` / `add rB = rStride, rB`
        // folded into Format M2/M7 `ld* [rB], rStride`.
        if (M0.PostIncRegOpc != 0 && Jt->getOpcode() == IA64::ADD &&
            Jt->getNumOperands() >= 4 && Jt->getOperand(0).isReg() &&
            Jt->getOperand(1).isReg() && Jt->getOperand(2).isReg() &&
            Jt->getOperand(3).isReg() &&
            Jt->getOperand(0).getReg().isPhysical() &&
            Jt->getOperand(1).getReg().isPhysical() &&
            Jt->getOperand(2).getReg().isPhysical() &&
            Jt->getOperand(3).getReg().isPhysical() &&
            Jt->getOperand(3).getReg().asMCReg() == M0.QPReg &&
            Jt->getOperand(0).getReg().asMCReg() == WalkReg) {
          MCRegister Op1 = Jt->getOperand(1).getReg().asMCReg();
          MCRegister Op2 = Jt->getOperand(2).getReg().asMCReg();
          MCRegister StrideReg;
          if (Op1 == WalkReg && Op2 != WalkReg)
            StrideReg = Op2;
          else if (Op2 == WalkReg && Op1 != WalkReg)
            StrideReg = Op1;
          if (StrideReg.isValid() && StrideReg >= IA64::R1 &&
              StrideReg <= IA64::R127 && StrideReg != M0.DataReg &&
              !ModInWindow.count(StrideReg)) {
            bool WbIsDead = Jt->getOperand(0).isDead();
            buildPostIncRegMemOp(MBB, *It, M0, WalkReg, StrideReg, WbIsDead,
                                 TII);
            Jt->eraseFromParent();
            It->eraseFromParent();
            Changed = true;
            LocalChanged = true;
            break;
          }
        }

        if (Jt->readsRegister(WalkReg, TRI) ||
            Jt->modifiesRegister(WalkReg, TRI))
          break;

        for (const MachineOperand &MO : Jt->operands()) {
          if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical())
            ModInWindow.insert(MO.getReg().asMCReg());
        }
      }

      if (LocalChanged)
        break;
    }
  }

  return Changed;
}

/// Safe 2-MBB Loop-Latch Post-Inc Folding:
/// When `Header` executes an unpredicated `ld/st [rPtr]` (`rPtr` unread after
/// the access in `Header` and dead on all non-Latch exits from `Header`) and
/// `Latch` (unique predecessor `Header`, unique successor `Header`) executes
/// `adds rPtr = simm9, rPtr` with no prior reads/writes of `rPtr`, fold the
/// pointer advance directly into `Header`'s memory operation.
static bool optimizeLoopLatchPostInc(MachineFunction &MF,
                                     const IA64InstrInfo &TII,
                                     const TargetRegisterInfo *TRI,
                                     const MachineRegisterInfo &MRI) {
  bool Changed = false;
  for (MachineBasicBlock &Latch : MF) {
    if (Latch.pred_size() != 1 || Latch.succ_size() != 1 || Latch.isEHPad())
      continue;
    MachineBasicBlock *Header = *Latch.pred_begin();
    if (!Header || Header == &Latch || *Latch.succ_begin() != Header ||
        Header->isEHPad())
      continue;

    bool LatchChanged = true;
    while (LatchChanged) {
      LatchChanged = false;
      SmallDenseSet<MCRegister, 16> TouchedInLatch;

      for (auto LIt = Latch.begin(); LIt != Latch.end(); ++LIt) {
        if (LIt->isDebugInstr() || LIt->isMetaInstruction())
          continue;
        if (LIt->isTerminator())
          break;
        if (isPostIncBarrier(*LIt))
          break;

        MCRegister WalkReg, AddSrc, AddQP;
        int64_t AddImm = 0;
        if (isAddsOffset(*LIt, WalkReg, AddSrc, AddImm, AddQP) &&
            AddQP == IA64::P0 && WalkReg == AddSrc && AddImm != 0 &&
            isInt<9>(AddImm) && isWritableWalkBase(WalkReg, MRI) &&
            !TouchedInLatch.count(WalkReg) && !LIt->getOperand(0).isDead() &&
            isRegLiveAfter(Latch, *LIt, WalkReg, TRI)) {
          // Verify WalkReg is dead on every non-Latch successor of Header.
          bool DeadOnOtherExits = true;
          for (const MachineBasicBlock *Succ : Header->successors()) {
            if (Succ == &Latch)
              continue;
            if (Succ->isEHPad()) {
              DeadOnOtherExits = false;
              break;
            }
            LivePhysRegs LPR(*TRI);
            LPR.addLiveIns(*Succ);
            if (LPR.contains(WalkReg)) {
              DeadOnOtherExits = false;
              break;
            }
          }

          if (DeadOnOtherExits) {
            // Scan Header backward for an unpredicated load/store on WalkReg
            // with no subsequent reads/writes of WalkReg or barriers.
            for (auto HIt = Header->end(); HIt != Header->begin();) {
              --HIt;
              if (HIt->isDebugInstr() || HIt->isMetaInstruction())
                continue;
              if (HIt->isTerminator()) {
                if (HIt->isIndirectBranch() ||
                    HIt->readsRegister(WalkReg, TRI) ||
                    HIt->modifiesRegister(WalkReg, TRI))
                  break;
                continue;
              }
              if (isPostIncBarrier(*HIt))
                break;

              PostIncMemInfo M0;
              if (classifyPostIncMemOp(*HIt, M0) && M0.QPReg == IA64::P0 &&
                  M0.BaseReg == WalkReg &&
                  !(M0.IsIntLoad && M0.DataReg == WalkReg) &&
                  !(!M0.IsLoad && M0.DataReg == WalkReg)) {
                buildPostIncMemOp(*Header, *HIt, M0, WalkReg, AddImm,
                                  /*WbIsDead=*/false, TII);
                HIt->eraseFromParent();
                LIt->eraseFromParent();
                Changed = true;
                LatchChanged = true;
                break;
              }

              if (HIt->readsRegister(WalkReg, TRI) ||
                  HIt->modifiesRegister(WalkReg, TRI))
                break;
            }
          }
          if (LatchChanged)
            break;
        }

        for (const MachineOperand &MO : LIt->operands()) {
          if (MO.isReg() && MO.getReg().isPhysical())
            TouchedInLatch.insert(MO.getReg().asMCReg());
        }
      }
    }
  }
  return Changed;
}

/// Return the guaranteed zero-extended bit width (8, 16, or 32) of Op0 of an
/// unconditional IA-64 instruction, or 64 if unknown.
static uint8_t getZeroExtDefWidth(const MachineInstr &MI) {
  switch (MI.getOpcode()) {
  case IA64::LD1:
  case IA64::LD1_NT1:
  case IA64::LD1_NTA:
  case IA64::LD1_REG:
  case IA64::LD1_NT1_REG:
  case IA64::LD1_NTA_REG:
  case IA64::LD1_IMM:
  case IA64::LD1_NT1_IMM:
  case IA64::LD1_NTA_IMM:
  case IA64::LD1_S:
  case IA64::LD1_S_NT1:
  case IA64::LD1_S_NTA:
  case IA64::LD1_S_REG:
  case IA64::LD1_S_NT1_REG:
  case IA64::LD1_S_NTA_REG:
  case IA64::LD1_S_IMM:
  case IA64::LD1_S_NT1_IMM:
  case IA64::LD1_S_NTA_IMM:
  case IA64::LD1_A:
  case IA64::LD1_A_NT1:
  case IA64::LD1_A_NTA:
  case IA64::LD1_A_REG:
  case IA64::LD1_A_NT1_REG:
  case IA64::LD1_A_NTA_REG:
  case IA64::LD1_A_IMM:
  case IA64::LD1_A_NT1_IMM:
  case IA64::LD1_A_NTA_IMM:
  case IA64::LD1_SA:
  case IA64::LD1_SA_NT1:
  case IA64::LD1_SA_NTA:
  case IA64::LD1_SA_REG:
  case IA64::LD1_SA_NT1_REG:
  case IA64::LD1_SA_NTA_REG:
  case IA64::LD1_SA_IMM:
  case IA64::LD1_SA_NT1_IMM:
  case IA64::LD1_SA_NTA_IMM:
  case IA64::LD1_BIAS:
  case IA64::LD1_BIAS_NT1:
  case IA64::LD1_BIAS_NTA:
  case IA64::LD1_BIAS_REG:
  case IA64::LD1_BIAS_NT1_REG:
  case IA64::LD1_BIAS_NTA_REG:
  case IA64::LD1_BIAS_IMM:
  case IA64::LD1_BIAS_NT1_IMM:
  case IA64::LD1_BIAS_NTA_IMM:
  case IA64::LD1_ACQ:
  case IA64::LD1_ACQ_NT1:
  case IA64::LD1_ACQ_NTA:
  case IA64::LD1_ACQ_REG:
  case IA64::LD1_ACQ_NT1_REG:
  case IA64::LD1_ACQ_NTA_REG:
  case IA64::LD1_ACQ_IMM:
  case IA64::LD1_ACQ_NT1_IMM:
  case IA64::LD1_ACQ_NTA_IMM:
  case IA64::LD1_C_CLR:
  case IA64::LD1_C_CLR_NT1:
  case IA64::LD1_C_CLR_NTA:
  case IA64::LD1_C_NC:
  case IA64::LD1_C_NC_NT1:
  case IA64::LD1_C_NC_NTA:
  case IA64::LD1_C_CLR_ACQ:
  case IA64::LD1_C_CLR_ACQ_NT1:
  case IA64::LD1_C_CLR_ACQ_NTA:
  case IA64::CMPXCHG1_ACQ:
  case IA64::CMPXCHG1_ACQ_NT1:
  case IA64::CMPXCHG1_ACQ_NTA:
  case IA64::CMPXCHG1_REL:
  case IA64::CMPXCHG1_REL_NT1:
  case IA64::CMPXCHG1_REL_NTA:
  case IA64::XCHG1:
  case IA64::XCHG1_NT1:
  case IA64::XCHG1_NTA:
  case IA64::ZXT1:
    return 8;

  case IA64::LD2:
  case IA64::LD2_NT1:
  case IA64::LD2_NTA:
  case IA64::LD2_REG:
  case IA64::LD2_NT1_REG:
  case IA64::LD2_NTA_REG:
  case IA64::LD2_IMM:
  case IA64::LD2_NT1_IMM:
  case IA64::LD2_NTA_IMM:
  case IA64::LD2_S:
  case IA64::LD2_S_NT1:
  case IA64::LD2_S_NTA:
  case IA64::LD2_S_REG:
  case IA64::LD2_S_NT1_REG:
  case IA64::LD2_S_NTA_REG:
  case IA64::LD2_S_IMM:
  case IA64::LD2_S_NT1_IMM:
  case IA64::LD2_S_NTA_IMM:
  case IA64::LD2_A:
  case IA64::LD2_A_NT1:
  case IA64::LD2_A_NTA:
  case IA64::LD2_A_REG:
  case IA64::LD2_A_NT1_REG:
  case IA64::LD2_A_NTA_REG:
  case IA64::LD2_A_IMM:
  case IA64::LD2_A_NT1_IMM:
  case IA64::LD2_A_NTA_IMM:
  case IA64::LD2_SA:
  case IA64::LD2_SA_NT1:
  case IA64::LD2_SA_NTA:
  case IA64::LD2_SA_REG:
  case IA64::LD2_SA_NT1_REG:
  case IA64::LD2_SA_NTA_REG:
  case IA64::LD2_SA_IMM:
  case IA64::LD2_SA_NT1_IMM:
  case IA64::LD2_SA_NTA_IMM:
  case IA64::LD2_BIAS:
  case IA64::LD2_BIAS_NT1:
  case IA64::LD2_BIAS_NTA:
  case IA64::LD2_BIAS_REG:
  case IA64::LD2_BIAS_NT1_REG:
  case IA64::LD2_BIAS_NTA_REG:
  case IA64::LD2_BIAS_IMM:
  case IA64::LD2_BIAS_NT1_IMM:
  case IA64::LD2_BIAS_NTA_IMM:
  case IA64::LD2_ACQ:
  case IA64::LD2_ACQ_NT1:
  case IA64::LD2_ACQ_NTA:
  case IA64::LD2_ACQ_REG:
  case IA64::LD2_ACQ_NT1_REG:
  case IA64::LD2_ACQ_NTA_REG:
  case IA64::LD2_ACQ_IMM:
  case IA64::LD2_ACQ_NT1_IMM:
  case IA64::LD2_ACQ_NTA_IMM:
  case IA64::LD2_C_CLR:
  case IA64::LD2_C_CLR_NT1:
  case IA64::LD2_C_CLR_NTA:
  case IA64::LD2_C_NC:
  case IA64::LD2_C_NC_NT1:
  case IA64::LD2_C_NC_NTA:
  case IA64::LD2_C_CLR_ACQ:
  case IA64::LD2_C_CLR_ACQ_NT1:
  case IA64::LD2_C_CLR_ACQ_NTA:
  case IA64::CMPXCHG2_ACQ:
  case IA64::CMPXCHG2_ACQ_NT1:
  case IA64::CMPXCHG2_ACQ_NTA:
  case IA64::CMPXCHG2_REL:
  case IA64::CMPXCHG2_REL_NT1:
  case IA64::CMPXCHG2_REL_NTA:
  case IA64::XCHG2:
  case IA64::XCHG2_NT1:
  case IA64::XCHG2_NTA:
  case IA64::ZXT2:
    return 16;

  case IA64::LD4:
  case IA64::LD4_NT1:
  case IA64::LD4_NTA:
  case IA64::LD4_REG:
  case IA64::LD4_NT1_REG:
  case IA64::LD4_NTA_REG:
  case IA64::LD4_IMM:
  case IA64::LD4_NT1_IMM:
  case IA64::LD4_NTA_IMM:
  case IA64::LD4_S:
  case IA64::LD4_S_NT1:
  case IA64::LD4_S_NTA:
  case IA64::LD4_S_REG:
  case IA64::LD4_S_NT1_REG:
  case IA64::LD4_S_NTA_REG:
  case IA64::LD4_S_IMM:
  case IA64::LD4_S_NT1_IMM:
  case IA64::LD4_S_NTA_IMM:
  case IA64::LD4_A:
  case IA64::LD4_A_NT1:
  case IA64::LD4_A_NTA:
  case IA64::LD4_A_REG:
  case IA64::LD4_A_NT1_REG:
  case IA64::LD4_A_NTA_REG:
  case IA64::LD4_A_IMM:
  case IA64::LD4_A_NT1_IMM:
  case IA64::LD4_A_NTA_IMM:
  case IA64::LD4_SA:
  case IA64::LD4_SA_NT1:
  case IA64::LD4_SA_NTA:
  case IA64::LD4_SA_REG:
  case IA64::LD4_SA_NT1_REG:
  case IA64::LD4_SA_NTA_REG:
  case IA64::LD4_SA_IMM:
  case IA64::LD4_SA_NT1_IMM:
  case IA64::LD4_SA_NTA_IMM:
  case IA64::LD4_BIAS:
  case IA64::LD4_BIAS_NT1:
  case IA64::LD4_BIAS_NTA:
  case IA64::LD4_BIAS_REG:
  case IA64::LD4_BIAS_NT1_REG:
  case IA64::LD4_BIAS_NTA_REG:
  case IA64::LD4_BIAS_IMM:
  case IA64::LD4_BIAS_NT1_IMM:
  case IA64::LD4_BIAS_NTA_IMM:
  case IA64::LD4_ACQ:
  case IA64::LD4_ACQ_NT1:
  case IA64::LD4_ACQ_NTA:
  case IA64::LD4_ACQ_REG:
  case IA64::LD4_ACQ_NT1_REG:
  case IA64::LD4_ACQ_NTA_REG:
  case IA64::LD4_ACQ_IMM:
  case IA64::LD4_ACQ_NT1_IMM:
  case IA64::LD4_ACQ_NTA_IMM:
  case IA64::LD4_C_CLR:
  case IA64::LD4_C_CLR_NT1:
  case IA64::LD4_C_CLR_NTA:
  case IA64::LD4_C_NC:
  case IA64::LD4_C_NC_NT1:
  case IA64::LD4_C_NC_NTA:
  case IA64::LD4_C_CLR_ACQ:
  case IA64::LD4_C_CLR_ACQ_NT1:
  case IA64::LD4_C_CLR_ACQ_NTA:
  case IA64::CMPXCHG4_ACQ:
  case IA64::CMPXCHG4_ACQ_NT1:
  case IA64::CMPXCHG4_ACQ_NTA:
  case IA64::CMPXCHG4_REL:
  case IA64::CMPXCHG4_REL_NT1:
  case IA64::CMPXCHG4_REL_NTA:
  case IA64::XCHG4:
  case IA64::XCHG4_NT1:
  case IA64::XCHG4_NTA:
  case IA64::FETCHADD4_ACQ:
  case IA64::FETCHADD4_ACQ_NT1:
  case IA64::FETCHADD4_ACQ_NTA:
  case IA64::FETCHADD4_REL:
  case IA64::FETCHADD4_REL_NT1:
  case IA64::FETCHADD4_REL_NTA:
  case IA64::ZXT4:
    return 32;

  case IA64::ADDP4:
    if (MI.getNumOperands() >= 3 && MI.getOperand(2).isReg() &&
        MI.getOperand(2).getReg() == IA64::R0)
      return 32;
    return 64;

  case IA64::AND_IMM:
    if (MI.getOperand(1).isImm() && MI.getOperand(1).getImm() >= 0)
      return 8;
    return 64;

  case IA64::EXTR_U:
    if (MI.getOperand(3).isImm()) {
      int64_t Len = MI.getOperand(3).getImm();
      if (Len <= 8)
        return 8;
      if (Len <= 16)
        return 16;
      if (Len <= 32)
        return 32;
    }
    return 64;

  case IA64::ADDS:
  case IA64::ADDL:
    if (MI.getOperand(1).isImm() && MI.getOperand(2).isReg() &&
        MI.getOperand(2).getReg() == IA64::R0) {
      int64_t Imm = MI.getOperand(1).getImm();
      if (Imm >= 0 && Imm <= 0xFF)
        return 8;
      if (Imm >= 0 && Imm <= 0xFFFF)
        return 16;
      if (Imm >= 0 && Imm <= 0xFFFFFFFFLL)
        return 32;
    }
    return 64;

  default:
    return 64;
  }
}

/// Return true if every read of \p Reg by \p MI strictly consumes only bits
/// [31:0] (ignoring bits [63:32]) per Intel Itanium SDM Vol. 3.
static bool is32BitOnlyConsumer(const MachineInstr &MI, MCRegister Reg,
                                const TargetRegisterInfo *TRI) {
  if (MI.isInlineAsm() || MI.isCall() || MI.isReturn() || MI.isBranch())
    return false;

  unsigned Opc = MI.getOpcode();
  auto isAllowedUseOpIdx = [&](unsigned Idx) -> bool {
    switch (Opc) {
    case IA64::CMP4_EQ:
    case IA64::CMP4_EQ_UNC:
    case IA64::CMP4_EQ_AND:
    case IA64::CMP4_EQ_OR:
    case IA64::CMP4_EQ_OR_ANDCM:
    case IA64::CMP4_NE_AND:
    case IA64::CMP4_NE_OR:
    case IA64::CMP4_NE_OR_ANDCM:
    case IA64::CMP4_LT:
    case IA64::CMP4_LT_UNC:
    case IA64::CMP4_LTU:
    case IA64::CMP4_LTU_UNC:
      return Idx == 2 || Idx == 3;

    case IA64::CMP4_EQ_IMM:
    case IA64::CMP4_EQ_UNC_IMM:
    case IA64::CMP4_EQ_AND_IMM:
    case IA64::CMP4_EQ_OR_IMM:
    case IA64::CMP4_EQ_OR_ANDCM_IMM:
    case IA64::CMP4_NE_AND_IMM:
    case IA64::CMP4_NE_OR_IMM:
    case IA64::CMP4_NE_OR_ANDCM_IMM:
    case IA64::CMP4_LT_IMM:
    case IA64::CMP4_LT_UNC_IMM:
    case IA64::CMP4_LTU_IMM:
    case IA64::CMP4_LTU_UNC_IMM:
      return Idx == 3;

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
      return Idx == 2;

    // FmtM4 stores: Op0 = [$r3] (addr), Op1 = $r2 (value).
    case IA64::ST1:
    case IA64::ST1_NTA:
    case IA64::ST1_REL:
    case IA64::ST1_REL_NTA:
    case IA64::ST2:
    case IA64::ST2_NTA:
    case IA64::ST2_REL:
    case IA64::ST2_REL_NTA:
    case IA64::ST4:
    case IA64::ST4_NTA:
    case IA64::ST4_REL:
    case IA64::ST4_REL_NTA:
      return Idx == 1;

    // FmtM5 post-inc stores: Op0 = $r3_wb, Op1 = [$r3] (addr), Op2 = $r2 (value).
    case IA64::ST1_IMM:
    case IA64::ST1_NTA_IMM:
    case IA64::ST1_REL_IMM:
    case IA64::ST1_REL_NTA_IMM:
    case IA64::ST2_IMM:
    case IA64::ST2_NTA_IMM:
    case IA64::ST2_REL_IMM:
    case IA64::ST2_REL_NTA_IMM:
    case IA64::ST4_IMM:
    case IA64::ST4_NTA_IMM:
    case IA64::ST4_REL_IMM:
    case IA64::ST4_REL_NTA_IMM:
      return Idx == 2;

    case IA64::SXT1:
    case IA64::SXT2:
    case IA64::SXT4:
    case IA64::ZXT1:
    case IA64::ZXT2:
    case IA64::ZXT4:
      return Idx == 1;

    case IA64::TBIT_Z:
    case IA64::TBIT_Z_UNC:
    case IA64::TBIT_Z_AND:
    case IA64::TBIT_NZ_AND:
    case IA64::TBIT_Z_OR:
    case IA64::TBIT_NZ_OR:
    case IA64::TBIT_Z_OR_ANDCM:
    case IA64::TBIT_NZ_OR_ANDCM:
      return Idx == 2 && MI.getOperand(3).isImm() &&
             MI.getOperand(3).getImm() < 32;

    case IA64::MPY4:
    case IA64::MPYSHL4:
      return Idx == 1 || Idx == 2;

    // `addp4 r1 = r2, r3` computes {r3[63:61], 0^29, (r2 + r3)[31:0]}; bits
    // [63:32] of r2 (Idx 1) are always ignored, while r3[63:61] (Idx 2) are read.
    case IA64::ADDP4:
      return Idx == 1;

    // `dep r1 = r2, r3, pos6, len4` reads only bits [len4-1:0] (len4 <= 16) of r2.
    case IA64::DEP:
      return Idx == 1;

    // `dep.z r1 = r2, pos6, len6` reads only bits [len6-1:0] of r2.
    case IA64::DEP_Z:
      return Idx == 1 && MI.getNumOperands() >= 4 &&
             MI.getOperand(3).isImm() && MI.getOperand(3).getImm() <= 32;

    // `extr`/`extr.u r1 = r3, pos6, len6` reads bits [pos6+len6-1:pos6] of r3.
    case IA64::EXTR:
    case IA64::EXTR_U:
      return Idx == 1 && MI.getNumOperands() >= 4 &&
             MI.getOperand(2).isImm() && MI.getOperand(3).isImm() &&
             MI.getOperand(2).getImm() + MI.getOperand(3).getImm() <= 32;

    // `mix4.r r1 = r2, r3` reads only bits [31:0] of r2 and r3.
    case IA64::MIX4_R:
      return Idx == 1 || Idx == 2;

    // `setf.s f1 = r2` converts only bits [31:0] of r2.
    case IA64::SETF_S:
      return Idx == 1;

    default:
      return false;
    }
  };

  bool SawUse = false;
  for (unsigned Idx = 0, E = MI.getNumOperands(); Idx < E; ++Idx) {
    const MachineOperand &MO = MI.getOperand(Idx);
    if (!MO.isReg() || !MO.isUse() || !MO.getReg().isPhysical())
      continue;
    if (!TRI->regsOverlap(MO.getReg(), Reg))
      continue;
    if (MO.isImplicit() || !isAllowedUseOpIdx(Idx))
      return false;
    SawUse = true;
  }
  return SawUse;
}

/// Post-RA pre-PostMachineScheduler narrowing peephole:
///  1. Erase redundant `zxt1`/`zxt2`/`zxt4` after zero-extending `ld1`/`ld2`/
///     `ld4` (or earlier `zxt*`/`extr.u`/small constants).
///  2. Erase dead local `zxt4` whose consumers only inspect bits [31:0]
///     (`cmp4.*`, `st1`/`st2`/`st4` value, `sxt*`/`zxt*`, low `tbit`, `mpy4`).
///  3. Narrow 2-slot `.mlx` `movl rD = C` -> 1-slot `adds rD = SignExt32(C), r0`
///     when `isInt<14>(SignExt32(C))` and all local uses are 32-bit-only.
using ZExtWidthState = std::array<uint8_t, 128>;

static bool isPhysGR(Register R) {
  return R.isPhysical() && R >= IA64::R0 && R <= IA64::R127;
}

static void transferZExtWidth(const MachineInstr &MI, const IA64InstrInfo &TII,
                              ZExtWidthState &KnownZExtWidth) {
  if (MI.isDebugInstr() || MI.isMetaInstruction())
    return;
  if (MI.isInlineAsm()) {
    std::fill(KnownZExtWidth.begin() + 1, KnownZExtWidth.end(), 64);
    KnownZExtWidth[0] = 0;
    return;
  }

  unsigned Opc = MI.getOpcode();
  bool IsPred = TII.isPredicated(MI);

  // Propagate width through `adds rD = 0, rS` (`mov rD = rS`).
  uint8_t CopyWidth = 64;
  if (Opc == IA64::ADDS && MI.getNumOperands() >= 3 &&
      MI.getOperand(1).isImm() && MI.getOperand(1).getImm() == 0 &&
      MI.getOperand(2).isReg() && isPhysGR(MI.getOperand(2).getReg())) {
    CopyWidth = KnownZExtWidth[MI.getOperand(2).getReg().asMCReg() - IA64::R0];
  }

  uint8_t Def0Width = 64;
  MCRegister Def0Reg;
  if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
      MI.getOperand(0).isDef() && isPhysGR(MI.getOperand(0).getReg())) {
    Def0Reg = MI.getOperand(0).getReg().asMCReg();
    if (Def0Reg != IA64::R0)
      Def0Width = (CopyWidth < 64) ? CopyWidth : getZeroExtDefWidth(MI);
  }

  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask()) {
      for (unsigned R = 1; R < 128; ++R) {
        if (MO.clobbersPhysReg(IA64::R0 + R))
          KnownZExtWidth[R] = 64;
      }
      continue;
    }
    if (!MO.isReg() || !MO.isDef() || !isPhysGR(MO.getReg()))
      continue;
    MCRegister DefR = MO.getReg().asMCReg();
    if (DefR == IA64::R0)
      continue;
    if (IsPred && DefR == Def0Reg && Def0Width < 64)
      KnownZExtWidth[DefR - IA64::R0] =
          std::max(KnownZExtWidth[DefR - IA64::R0], Def0Width);
    else if (!IsPred && DefR == Def0Reg && Def0Width < 64)
      KnownZExtWidth[DefR - IA64::R0] = Def0Width;
    else
      KnownZExtWidth[DefR - IA64::R0] = 64;
  }

  KnownZExtWidth[0] = 0;
}

static uint8_t getSignExtDefWidth(const MachineInstr &MI) {
  switch (MI.getOpcode()) {
  case IA64::SXT1:
  case IA64::POPCNT:
  case IA64::CLZ:
    return 8;
  case IA64::SXT2:
    return 16;
  case IA64::SXT4:
    return 32;
  case IA64::AND_IMM:
    if (MI.getNumOperands() >= 2 && MI.getOperand(1).isImm() &&
        MI.getOperand(1).getImm() >= 0)
      return 8;
    return 64;
  case IA64::EXTR:
    if (MI.getNumOperands() >= 4 && MI.getOperand(3).isImm()) {
      int64_t Len = MI.getOperand(3).getImm();
      if (Len <= 8)
        return 8;
      if (Len <= 16)
        return 16;
      if (Len <= 32)
        return 32;
    }
    return 64;
  case IA64::EXTR_U:
    if (MI.getNumOperands() >= 4 && MI.getOperand(3).isImm()) {
      int64_t Len = MI.getOperand(3).getImm();
      if (Len <= 7)
        return 8;
      if (Len <= 15)
        return 16;
      if (Len <= 31)
        return 32;
    }
    return 64;
  case IA64::ADDS:
  case IA64::ADDL:
    if (MI.getNumOperands() >= 3 && MI.getOperand(1).isImm() &&
        MI.getOperand(2).isReg() && MI.getOperand(2).getReg() == IA64::R0) {
      int64_t Imm = MI.getOperand(1).getImm();
      if (isInt<8>(Imm))
        return 8;
      if (isInt<16>(Imm))
        return 16;
      if (isInt<32>(Imm))
        return 32;
    }
    return 64;
  default: {
    // Zero-extended 8-bit values [0, 255] are sign-extended from 16 bits, and
    // zero-extended 16-bit values [0, 65535] are sign-extended from 32 bits.
    // 32-bit zero-extending ops (LD4/ZXT4/ADDP4) do NOT sign-extend bit 31.
    uint8_t ZW = getZeroExtDefWidth(MI);
    if (ZW <= 8)
      return 16;
    if (ZW <= 16)
      return 32;
    return 64;
  }
  }
}

static void transferSExtWidth(const MachineInstr &MI, const IA64InstrInfo &TII,
                              ZExtWidthState &KnownSExtWidth) {
  if (MI.isDebugInstr() || MI.isMetaInstruction())
    return;
  if (MI.isInlineAsm()) {
    std::fill(KnownSExtWidth.begin() + 1, KnownSExtWidth.end(), 64);
    KnownSExtWidth[0] = 8;
    return;
  }

  unsigned Opc = MI.getOpcode();
  bool IsPred = TII.isPredicated(MI);

  uint8_t CopyWidth = 64;
  if (Opc == IA64::ADDS && MI.getNumOperands() >= 3 &&
      MI.getOperand(1).isImm() && MI.getOperand(1).getImm() == 0 &&
      MI.getOperand(2).isReg() && isPhysGR(MI.getOperand(2).getReg())) {
    CopyWidth = KnownSExtWidth[MI.getOperand(2).getReg().asMCReg() - IA64::R0];
  }

  uint8_t Def0Width = 64;
  MCRegister Def0Reg;
  if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
      MI.getOperand(0).isDef() && isPhysGR(MI.getOperand(0).getReg())) {
    Def0Reg = MI.getOperand(0).getReg().asMCReg();
    if (Def0Reg != IA64::R0)
      Def0Width = (CopyWidth < 64) ? CopyWidth : getSignExtDefWidth(MI);
  }

  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask()) {
      for (unsigned R = 1; R < 128; ++R) {
        if (MO.clobbersPhysReg(IA64::R0 + R))
          KnownSExtWidth[R] = 64;
      }
      continue;
    }
    if (!MO.isReg() || !MO.isDef() || !isPhysGR(MO.getReg()))
      continue;
    MCRegister DefR = MO.getReg().asMCReg();
    if (DefR == IA64::R0)
      continue;
    if (IsPred && DefR == Def0Reg && Def0Width < 64)
      KnownSExtWidth[DefR - IA64::R0] =
          std::max(KnownSExtWidth[DefR - IA64::R0], Def0Width);
    else if (!IsPred && DefR == Def0Reg && Def0Width < 64)
      KnownSExtWidth[DefR - IA64::R0] = Def0Width;
    else
      KnownSExtWidth[DefR - IA64::R0] = 64;
  }

  KnownSExtWidth[0] = 8;
}

/// Peephole over a single MBB (seeded with CFG-wide RPO `EntryZExtWidth` and
/// `EntrySExtWidth`) that:
///  1. Eliminates in-place redundant `zxt1`/`zxt2`/`zxt4`/`addp4 r,r0` and
///     `sxt1`/`sxt2`/`sxt4`, or lowers cross-register redundant extensions to
///     A-unit `adds rD = 0, rS`.
///  2. Eliminates dead `zxt4`, `addp4 rD = rS, r0`, and `sxt4` whose local and
///     single-hop successor consumers only inspect bits [31:0].
///  3. Narrows 2-slot `.mlx` `movl rD = C` -> 1-slot `adds rD = SignExt32(C), r0`
///     when `isInt<14>(SignExt32(C))` and all local uses are 32-bit-only.
static bool optimizeMBBNarrowingPeephole(MachineBasicBlock &MBB,
                                         const IA64InstrInfo &TII,
                                         const TargetRegisterInfo *TRI,
                                         const ZExtWidthState &EntryZExt,
                                         const ZExtWidthState &EntrySExt,
                                         bool AllowRedundantElim,
                                         bool AllowDead32BitElim) {
  if (MBB.empty())
    return false;

  const MachineRegisterInfo &MRI = MBB.getParent()->getRegInfo();
  LivePhysRegs LiveOut(*TRI);
  LiveOut.addLiveOuts(MBB);

  ZExtWidthState KnownZExtWidth = EntryZExt;
  KnownZExtWidth[0] = 0; // r0 is hardwired zero.
  ZExtWidthState KnownSExtWidth = EntrySExt;
  KnownSExtWidth[0] = 8;

  struct SuccUseRecord {
    MachineBasicBlock *Succ = nullptr;
    SmallVector<MachineInstr *, 4> Uses;
  };

  // Scan forward from NextIt checking whether all uses of Dst (locally and
  // optionally across a single-hop successor boundary) before unconditional
  // redefinition/death are 32-bit-only. If Src != Dst, also requires Src to
  // stay unmodified through the last use and single-predecessor successors.
  auto collect32BitOnlyUses =
      [&](MachineBasicBlock::iterator NextIt, MCRegister Dst, MCRegister Src,
          SmallVectorImpl<MachineInstr *> &LocalUses,
          SmallVectorImpl<SuccUseRecord> *SuccUsesOut) -> bool {
    LocalUses.clear();
    if (SuccUsesOut)
      SuccUsesOut->clear();
    bool SrcModified = false;
    bool RedefinedBeforeExit = false;

    for (auto Fwd = NextIt, End = MBB.end(); Fwd != End; ++Fwd) {
      if (Fwd->isDebugInstr() || Fwd->isMetaInstruction())
        continue;
      if (Fwd->getOpcode() == IA64::PSEUDO_GETREG)
        return false;

      if (Fwd->readsRegister(Dst, TRI)) {
        if (!is32BitOnlyConsumer(*Fwd, Dst, TRI))
          return false;
        if (Src != Dst && SrcModified)
          return false;
        LocalUses.push_back(&*Fwd);
      }

      bool ModifiesDst = Fwd->modifiesRegister(Dst, TRI);
      if (ModifiesDst) {
        if (TII.isPredicated(*Fwd))
          return false;
        RedefinedBeforeExit = true;
        break;
      }

      if (Src != Dst && Fwd->modifiesRegister(Src, TRI))
        SrcModified = true;
    }

    if (!RedefinedBeforeExit && LiveOut.contains(Dst)) {
      if (!SuccUsesOut || MBB.succ_empty() || MBB.isReturnBlock())
        return false;
      if (Src != Dst && SrcModified)
        return false;
      bool FoundLiveInSucc = false;
      for (MachineBasicBlock *Succ : MBB.successors()) {
        if (!Succ->isLiveIn(Dst))
          continue;
        FoundLiveInSucc = true;
        if (Succ == &MBB || Succ->isEHPad() || Succ->isEHFuncletEntry())
          return false;
        if (Src != Dst && Succ->pred_size() != 1)
          return false;
        SuccUseRecord Rec;
        Rec.Succ = Succ;
        bool SuccSrcMod = false;
        bool SuccRedef = false;
        for (MachineInstr &SInstr : *Succ) {
          if (SInstr.isDebugInstr() || SInstr.isMetaInstruction())
            continue;
          if (SInstr.getOpcode() == IA64::PSEUDO_GETREG)
            return false;
          if (SInstr.readsRegister(Dst, TRI)) {
            if (!is32BitOnlyConsumer(SInstr, Dst, TRI))
              return false;
            if (Src != Dst && SuccSrcMod)
              return false;
            Rec.Uses.push_back(&SInstr);
          }
          if (SInstr.modifiesRegister(Dst, TRI)) {
            if (TII.isPredicated(SInstr))
              return false;
            SuccRedef = true;
            break;
          }
          if (Src != Dst && SInstr.modifiesRegister(Src, TRI))
            SuccSrcMod = true;
        }
        if (!SuccRedef) {
          LivePhysRegs SuccLiveOut(*TRI);
          SuccLiveOut.addLiveOuts(*Succ);
          if (SuccLiveOut.contains(Dst))
            return false;
        }
        SuccUsesOut->push_back(std::move(Rec));
      }
      if (!FoundLiveInSucc)
        return false;
    }
    return true;
  };

  auto rewriteAndEraseDead32BitExt =
      [&](MachineInstr &MI, MachineBasicBlock::iterator NextIt, MCRegister Dst,
          MCRegister Src, ArrayRef<MachineInstr *> LocalUses,
          ArrayRef<SuccUseRecord> SuccUses) {
        if (Dst != Src) {
          if (!LocalUses.empty() || !SuccUses.empty()) {
            MachineInstr *LastLocalUse =
                (!SuccUses.empty() || LocalUses.empty()) ? nullptr
                                                         : LocalUses.back();
            for (auto Fwd = NextIt, End = MBB.end(); Fwd != End; ++Fwd) {
              for (MachineOperand &MO : Fwd->operands()) {
                if (MO.isReg() && MO.isUse() && MO.getReg() == Src)
                  MO.setIsKill(false);
              }
              if (LastLocalUse && &*Fwd == LastLocalUse)
                break;
            }
            for (MachineInstr *UseMI : LocalUses) {
              for (MachineOperand &MO : UseMI->operands()) {
                if (MO.isReg() && MO.isUse() && !MO.isImplicit() &&
                    MO.getReg() == Dst) {
                  MO.setReg(Src);
                  MO.setIsKill(false);
                }
              }
            }
          }
          for (const SuccUseRecord &Rec : SuccUses) {
            MachineBasicBlock *Succ = Rec.Succ;
            for (MachineInstr *UseMI : Rec.Uses) {
              for (MachineOperand &MO : UseMI->operands()) {
                if (MO.isReg() && MO.isUse() && !MO.isImplicit() &&
                    MO.getReg() == Dst) {
                  MO.setReg(Src);
                  MO.setIsKill(false);
                }
              }
            }
            Succ->removeLiveIn(Dst);
            if (!Rec.Uses.empty() && !Succ->isLiveIn(Src) &&
                !MRI.isReserved(Src))
              Succ->addLiveIn(Src);
            Succ->sortUniqueLiveIns();
            recomputeLivenessFlags(*Succ);
          }
        }
        MI.eraseFromParent();
      };

  bool Changed = false;
  bool NeedRecomputeMBB = false;
  for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
    MachineInstr &MI = *It++;
    if (MI.isDebugInstr() || MI.isMetaInstruction())
      continue;

    unsigned Opc = MI.getOpcode();
    bool IsPred = TII.isPredicated(MI);

    bool IsZxt =
        (Opc == IA64::ZXT1 || Opc == IA64::ZXT2 || Opc == IA64::ZXT4);
    bool IsAddp4Zxt4 =
        (Opc == IA64::ADDP4 && MI.getNumOperands() >= 3 &&
         MI.getOperand(2).isReg() && MI.getOperand(2).getReg() == IA64::R0);
    bool IsSxt =
        (Opc == IA64::SXT1 || Opc == IA64::SXT2 || Opc == IA64::SXT4);

    // 1. Redundant / dead zxt1, zxt2, zxt4, and A-unit `addp4 rD = rS, r0`.
    if (!IsPred && (IsZxt || IsAddp4Zxt4) &&
        isPhysGR(MI.getOperand(0).getReg()) &&
        isPhysGR(MI.getOperand(1).getReg()) && !MI.getOperand(1).isUndef()) {
      MCRegister Dst = MI.getOperand(0).getReg().asMCReg();
      MCRegister Src = MI.getOperand(1).getReg().asMCReg();
      uint8_t ZxtWidth = (Opc == IA64::ZXT1) ? 8 : (Opc == IA64::ZXT2 ? 16 : 32);

      // 1a. In-place `zxtN`/`addp4 r = r, r0` already known <= N bits: dead.
      if (AllowRedundantElim && Dst == Src &&
          KnownZExtWidth[Src - IA64::R0] <= ZxtWidth) {
        MI.eraseFromParent();
        Changed = true;
        NeedRecomputeMBB = true;
        continue;
      }

      // 2. Dead 32-bit zero-extend whose consumers only inspect bits [31:0].
      if (AllowDead32BitElim && (Opc == IA64::ZXT4 || IsAddp4Zxt4) &&
          Dst != IA64::R0) {
        SmallVector<MachineInstr *, 4> LocalUses;
        SmallVector<SuccUseRecord, 2> SuccUses;
        if (collect32BitOnlyUses(It, Dst, Src, LocalUses, &SuccUses)) {
          rewriteAndEraseDead32BitExt(MI, It, Dst, Src, LocalUses, SuccUses);
          Changed = true;
          NeedRecomputeMBB = true;
          continue;
        }
      }

      // 1b. Cross-register `zxtN rD = rS` when rS is already zero-extended to
      //     <= N bits: lower to flexible A-unit `adds rD = 0, rS`.
      if (AllowRedundantElim && Dst != Src && Dst != IA64::R0 &&
          KnownZExtWidth[Src - IA64::R0] <= ZxtWidth) {
        const MachineOperand &DstOp = MI.getOperand(0);
        const MachineOperand &SrcOp = MI.getOperand(1);
        BuildMI(MBB, MI, MI.getDebugLoc(), TII.get(IA64::ADDS))
            .addReg(Dst, RegState::Define | getDeadRegState(DstOp.isDead()))
            .addImm(0)
            .addReg(Src, getKillRegState(SrcOp.isKill()) |
                             getUndefRegState(SrcOp.isUndef()))
            .addReg(IA64::P0)
            .setMIFlags(MI.getFlags());
        KnownZExtWidth[Dst - IA64::R0] = KnownZExtWidth[Src - IA64::R0];
        KnownSExtWidth[Dst - IA64::R0] = KnownSExtWidth[Src - IA64::R0];
        MI.eraseFromParent();
        Changed = true;
        continue;
      }
    }

    // 1c & 2b. Redundant / architecturally dead sxt1 / sxt2 / sxt4.
    if (!IsPred && IsSxt && isPhysGR(MI.getOperand(0).getReg()) &&
        isPhysGR(MI.getOperand(1).getReg()) && !MI.getOperand(1).isUndef()) {
      MCRegister Dst = MI.getOperand(0).getReg().asMCReg();
      MCRegister Src = MI.getOperand(1).getReg().asMCReg();
      uint8_t SxtWidth = (Opc == IA64::SXT1) ? 8 : (Opc == IA64::SXT2 ? 16 : 32);

      // In-place `sxtN r = r` already known sign-extended from <= N bits: dead.
      if (AllowRedundantElim && Dst == Src &&
          KnownSExtWidth[Src - IA64::R0] <= SxtWidth) {
        MI.eraseFromParent();
        Changed = true;
        NeedRecomputeMBB = true;
        continue;
      }

      // Dead `sxt4` whose local and 1-hop consumers only inspect bits [31:0].
      if (AllowDead32BitElim && Opc == IA64::SXT4 && Dst != IA64::R0) {
        SmallVector<MachineInstr *, 4> LocalUses;
        SmallVector<SuccUseRecord, 2> SuccUses;
        if (collect32BitOnlyUses(It, Dst, Src, LocalUses, &SuccUses)) {
          rewriteAndEraseDead32BitExt(MI, It, Dst, Src, LocalUses, SuccUses);
          Changed = true;
          NeedRecomputeMBB = true;
          continue;
        }
      }

      // Cross-register `sxtN rD = rS` already known sign-extended: lower to
      // flexible A-unit `adds rD = 0, rS`.
      if (AllowRedundantElim && Dst != Src && Dst != IA64::R0 &&
          KnownSExtWidth[Src - IA64::R0] <= SxtWidth) {
        const MachineOperand &DstOp = MI.getOperand(0);
        const MachineOperand &SrcOp = MI.getOperand(1);
        BuildMI(MBB, MI, MI.getDebugLoc(), TII.get(IA64::ADDS))
            .addReg(Dst, RegState::Define | getDeadRegState(DstOp.isDead()))
            .addImm(0)
            .addReg(Src, getKillRegState(SrcOp.isKill()) |
                             getUndefRegState(SrcOp.isUndef()))
            .addReg(IA64::P0)
            .setMIFlags(MI.getFlags());
        KnownZExtWidth[Dst - IA64::R0] = KnownZExtWidth[Src - IA64::R0];
        KnownSExtWidth[Dst - IA64::R0] = KnownSExtWidth[Src - IA64::R0];
        MI.eraseFromParent();
        Changed = true;
        continue;
      }
    }

    // 3. Narrow 2-slot `.mlx` `movl rD = C` -> 1-slot A-unit `adds rD = S32, r0`
    //    when all local consumers only read bits [31:0].
    if (AllowDead32BitElim && !IsPred && Opc == IA64::MOVL &&
        isPhysGR(MI.getOperand(0).getReg()) && MI.getOperand(1).isImm()) {
      MCRegister Dst = MI.getOperand(0).getReg().asMCReg();
      int64_t C = MI.getOperand(1).getImm();
      int64_t SExt32 = SignExtend64<32>(static_cast<uint64_t>(C));
      if (Dst != IA64::R0 && SExt32 != C && isInt<14>(SExt32)) {
        SmallVector<MachineInstr *, 4> Uses;
        if (collect32BitOnlyUses(It, Dst, Dst, Uses, nullptr) && !Uses.empty()) {
          const MachineOperand &DstOp = MI.getOperand(0);
          BuildMI(MBB, MI, MI.getDebugLoc(), TII.get(IA64::ADDS))
              .addReg(Dst, RegState::Define | getDeadRegState(DstOp.isDead()))
              .addImm(SExt32)
              .addReg(IA64::R0)
              .addReg(IA64::P0)
              .setMIFlags(MI.getFlags());
          KnownZExtWidth[Dst - IA64::R0] = (SExt32 >= 0) ? 16 : 64;
          KnownSExtWidth[Dst - IA64::R0] = isInt<8>(SExt32) ? 8 : 16;
          MI.eraseFromParent();
          Changed = true;
          continue;
        }
      }
    }

    transferZExtWidth(MI, TII, KnownZExtWidth);
    transferSExtWidth(MI, TII, KnownSExtWidth);
  }

  if (NeedRecomputeMBB)
    recomputeLivenessFlags(MBB);

  return Changed;
}

/// Function-wide forward RPO fixed-point dataflow for zero-extension and
/// sign-extension widths (`In[MBB][r] = max_{P in preds} Out[P][r]`) driving
/// cross-BB redundant `zxt*`/`addp4`/`sxt*` elimination and `movl` narrowing.
static bool optimizeMFNarrowingPeephole(MachineFunction &MF,
                                        const IA64InstrInfo &TII,
                                        const TargetRegisterInfo *TRI) {
  if (MF.empty())
    return false;

  const unsigned NumBBs = MF.getNumBlockIDs();
  ZExtWidthState TopZExt;
  TopZExt.fill(64);
  TopZExt[0] = 0;

  ZExtWidthState TopSExt;
  TopSExt.fill(64);
  TopSExt[0] = 8;

  SmallVector<ZExtWidthState, 16> InZExt(NumBBs, TopZExt);
  SmallVector<ZExtWidthState, 16> OutZExt(NumBBs, TopZExt);
  SmallVector<ZExtWidthState, 16> InSExt(NumBBs, TopSExt);
  SmallVector<ZExtWidthState, 16> OutSExt(NumBBs, TopSExt);
  SmallVector<bool, 32> Visited(NumBBs, false);

  ReversePostOrderTraversal<MachineFunction *> RPOT(&MF);
  SmallVector<MachineBasicBlock *, 32> Order(RPOT.begin(), RPOT.end());

  bool ChangedDF = true;
  for (unsigned Iter = 0; Iter < 16 && ChangedDF; ++Iter) {
    ChangedDF = false;
    for (MachineBasicBlock *MBB : Order) {
      unsigned ID = static_cast<unsigned>(MBB->getNumber());
      ZExtWidthState NewInZ, NewInS;
      if (MBB == &MF.front() || MBB->isEHPad() || MBB->isEHFuncletEntry() ||
          MBB->pred_empty()) {
        NewInZ = TopZExt;
        NewInS = TopSExt;
      } else {
        NewInZ.fill(0);
        NewInS.fill(0);
        bool HasVisitedPred = false;
        for (const MachineBasicBlock *Pred : MBB->predecessors()) {
          unsigned PID = static_cast<unsigned>(Pred->getNumber());
          if (!Visited[PID])
            continue;
          HasVisitedPred = true;
          const ZExtWidthState &POutZ = OutZExt[PID];
          const ZExtWidthState &POutS = OutSExt[PID];
          for (unsigned R = 1; R < 128; ++R) {
            NewInZ[R] = std::max(NewInZ[R], POutZ[R]);
            NewInS[R] = std::max(NewInS[R], POutS[R]);
          }
        }
        if (!HasVisitedPred) {
          NewInZ = TopZExt;
          NewInS = TopSExt;
        }
        NewInZ[0] = 0;
        NewInS[0] = 8;
      }

      if (!Visited[ID] || NewInZ != InZExt[ID] || NewInS != InSExt[ID]) {
        InZExt[ID] = NewInZ;
        InSExt[ID] = NewInS;
        ZExtWidthState CurZ = NewInZ;
        ZExtWidthState CurS = NewInS;
        for (const MachineInstr &MI : *MBB) {
          transferZExtWidth(MI, TII, CurZ);
          transferSExtWidth(MI, TII, CurS);
        }
        if (!Visited[ID] || CurZ != OutZExt[ID] || CurS != OutSExt[ID]) {
          OutZExt[ID] = CurZ;
          OutSExt[ID] = CurS;
          ChangedDF = true;
        }
        Visited[ID] = true;
      }
    }
  }

  // If the optimistic RPO fixed-point loop hit its iteration cap before
  // converging (e.g. irreducible CFG), fall back conservatively to Top.
  if (ChangedDF) {
    InZExt.assign(NumBBs, TopZExt);
    InSExt.assign(NumBBs, TopSExt);
  }

  // Strictly two-phase mutation:
  //  Phase 1: Redundant extension elimination (Rules 1a/1b/1c) using converged
  //           InZExt/InSExt. Preserves exact 64-bit register values across all
  //           blocks so OutZExt/OutSExt invariants stay valid throughout.
  //  Phase 2: Dead 32-bit-only extension elimination (Rule 2, incl. 1-hop) and
  //           `movl` narrowing (Rule 3), which may alter upper 32 bits and
  //           never consults InZExt/InSExt.
  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    unsigned ID = static_cast<unsigned>(MBB.getNumber());
    const ZExtWidthState &EntryZ = Visited[ID] ? InZExt[ID] : TopZExt;
    const ZExtWidthState &EntryS = Visited[ID] ? InSExt[ID] : TopSExt;
    Changed |= optimizeMBBNarrowingPeephole(MBB, TII, TRI, EntryZ, EntryS,
                                             /*AllowRedundantElim=*/true,
                                             /*AllowDead32BitElim=*/false);
  }
  for (MachineBasicBlock &MBB : MF) {
    Changed |= optimizeMBBNarrowingPeephole(MBB, TII, TRI, TopZExt, TopSExt,
                                             /*AllowRedundantElim=*/false,
                                             /*AllowDead32BitElim=*/true);
  }
  return Changed;
}

static bool callClobbersGPPreSched(const MachineInstr &MI,
                                   const IA64Subtarget &STI) {
  if (STI.hasConstantGP() || STI.hasAutoPIC())
    return false;
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::PSEUDO_CALL_INDIRECT)
    return true;
  if (Opc != IA64::PSEUDO_CALL_DIRECT && Opc != IA64::PSEUDO_CALL_LONG)
    return false;
  if (MI.getNumOperands() < 1 || !MI.getOperand(0).isGlobal())
    return true;
  const GlobalValue *GV = MI.getOperand(0).getGlobal();
  if (!GV)
    return true;
  if (const auto *CalleeFn = dyn_cast<Function>(GV);
      CalleeFn && CalleeFn->hasFnAttribute(Attribute::Naked))
    return true;
  bool SameImage = GV->hasLocalLinkage() ||
                   (GV->isDSOLocal() && !GV->isDeclarationForLinker() &&
                    !GV->isInterposable());
  return !SameImage;
}

/// Insert `PSEUDO_GP_RESTORE` (hasSideEffects = 0, Defs = [R1]) right after
/// GP-clobbering calls whose restored R1 is live, BEFORE PostMachineScheduler
/// runs, so PostMachineScheduler can co-schedule `mov r1 = rSaveGp` alongside
/// post-call `cmp`/`adds`/loads while still strictly obeying R1 RAW edges.
/// IA64RSEFrameFinalizer lowers `PSEUDO_GP_RESTORE` into `adds r1 = 0, rSaveGp`,
/// and IA64ExpandPseudo's backward R1 liveness sees R1 already restored so zero
/// duplicate restores are ever emitted.
static bool insertPreSchedGPRestores(MachineFunction &MF,
                                     const IA64Subtarget &STI,
                                     const IA64InstrInfo &TII,
                                     const TargetRegisterInfo *TRI) {
  if (STI.hasConstantGP() || STI.hasAutoPIC() ||
      MF.getFunction().hasFnAttribute(Attribute::Naked))
    return false;

  bool HasGPSave = false;
  bool HasClobbersGP = false;
  for (const MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      if (MI.getOpcode() == IA64::PSEUDO_GP_SAVE)
        HasGPSave = true;
      if (callClobbersGPPreSched(MI, STI))
        HasClobbersGP = true;
    }
  }
  if (!HasGPSave || !HasClobbersGP)
    return false;

  auto stepBackwardR1 = [&](const MachineInstr &MI, bool LiveR1) -> bool {
    if (MI.isDebugInstr() || MI.isMetaInstruction())
      return LiveR1;
    unsigned Opc = MI.getOpcode();
    switch (Opc) {
    case IA64::PSEUDO_CALL_INDIRECT:
    case IA64::PSEUDO_GP_RESTORE:
      return false;
    case IA64::PSEUDO_CALL_DIRECT:
    case IA64::PSEUDO_CALL_LONG:
    case IA64::PSEUDO_TAIL_CALL:
    case IA64::PSEUDO_RET:
    case IA64::PSEUDO_RET_COND:
    case IA64::CLEANUPRET:
    case IA64::CATCHRET:
    case IA64::PSEUDO_LOAD_GLOBAL_ADDR:
    case IA64::PSEUDO_LOAD_FPTR:
    case IA64::PSEUDO_GETREG:
      return true;
    case IA64::PSEUDO_CHKSTK:
    case IA64::PSEUDO_CHKSTK_REG:
      return LiveR1;
    default:
      break;
    }
    if (MI.isInlineAsm() || MI.isReturn())
      return true;
    if (MI.readsRegister(IA64::R1, TRI))
      return true;
    if (!TII.isPredicated(MI) && MI.definesRegister(IA64::R1, TRI))
      return false;
    if (MI.isCall())
      return true;
    return LiveR1;
  };

  DenseMap<const MachineBasicBlock *, bool> LiveInR1, LiveOutR1;
  for (const MachineBasicBlock &MBB : MF) {
    LiveInR1[&MBB] = false;
    LiveOutR1[&MBB] = false;
  }

  bool ChangedDF = true;
  while (ChangedDF) {
    ChangedDF = false;
    for (const MachineBasicBlock &MBB : llvm::reverse(MF)) {
      bool Out = false;
      for (const MachineBasicBlock *Succ : MBB.successors()) {
        if (LiveInR1[Succ]) {
          Out = true;
          break;
        }
      }
      bool Cur = Out;
      for (auto It = MBB.rbegin(), End = MBB.rend(); It != End; ++It)
        Cur = stepBackwardR1(*It, Cur);
      if (Out != LiveOutR1[&MBB] || Cur != LiveInR1[&MBB]) {
        LiveOutR1[&MBB] = Out;
        LiveInR1[&MBB] = Cur;
        ChangedDF = true;
      }
    }
  }

  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    bool LiveR1 = LiveOutR1[&MBB];
    SmallVector<MachineInstr *, 4> CallsToRestore;
    for (auto It = MBB.rbegin(), End = MBB.rend(); It != End; ++It) {
      if (callClobbersGPPreSched(*It, STI) && LiveR1)
        CallsToRestore.push_back(&*It);
      LiveR1 = stepBackwardR1(*It, LiveR1);
    }
    for (MachineInstr *CallMI : CallsToRestore) {
      BuildMI(MBB, std::next(CallMI->getIterator()), CallMI->getDebugLoc(),
              TII.get(IA64::PSEUDO_GP_RESTORE));
      Changed = true;
    }
  }
  return Changed;
}

static bool runIA64LoadPairOpt(MachineFunction &MF) {
  // Always clear InIfConverter once post-RA IfConverter has finished so
  // MachineBlockPlacement can analyze br.cloop and delete dead fallthroughs.
  if (auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>())
    IA64MFI->setInIfConverter(false);

  if (!MF.getRegInfo().tracksLiveness())
    return false;
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  const MachineRegisterInfo &MRI = MF.getRegInfo();

  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    Changed |= optimizeMBBLoadPairs(MBB, TII, TRI);
    Changed |= optimizeMBBPostInc(MBB, TII, TRI, MRI);
  }
  Changed |= optimizeLoopLatchPostInc(MF, TII, TRI, MRI);
  Changed |= optimizeMFNarrowingPeephole(MF, TII, TRI);
  Changed |= insertPreSchedGPRestores(MF, STI, TII, TRI);
  return Changed;
}

class IA64LoadPairOptLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64LoadPairOptLegacy() : MachineFunctionPass(ID) {
    initializeIA64LoadPairOptLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 Floating-Point Load Pair Optimization";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>())
      IA64MFI->setInIfConverter(false);
    if (skipFunction(MF.getFunction()))
      return false;
    return runIA64LoadPairOpt(MF);
  }
};

} // end anonymous namespace

char IA64LoadPairOptLegacy::ID = 0;

INITIALIZE_PASS(IA64LoadPairOptLegacy, DEBUG_TYPE,
                "IA-64 Floating-Point Load Pair Optimization", false, false)

FunctionPass *llvm::createIA64LoadPairOptPass() {
  return new IA64LoadPairOptLegacy();
}

PreservedAnalyses
IA64LoadPairOptPass::run(MachineFunction &MF,
                         MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64LoadPairOpt(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
