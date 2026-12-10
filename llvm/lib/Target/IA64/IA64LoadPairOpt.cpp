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
#include "IA64Subtarget.h"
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
#include "llvm/InitializePasses.h"
#include "llvm/PassRegistry.h"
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

static bool runIA64LoadPairOpt(MachineFunction &MF) {
  if (!MF.getRegInfo().tracksLiveness())
    return false;
  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();

  bool Changed = false;
  for (MachineBasicBlock &MBB : MF)
    Changed |= optimizeMBBLoadPairs(MBB, TII, TRI);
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
