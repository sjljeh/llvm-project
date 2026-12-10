//===-- IA64RegAllocHints.cpp - IA-64 Pre-RA Sink, Anti-Hints & Loop Opt --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Pre-RA SSA passes running in `addILPOpts()` (1:1 Legacy PM + LLVM 24 NPM
// parity) to reduce RSE stacked-local pressure (`alloc sof`) and unlock post-RA
// post-increment load chaining and floating-point load-pair (`ldfp*`) fusion:
//
//  1. IA64SinkTrivialAddrPass:
//     - Sinks single-use trivial address computations (`adds imm14, %base` and
//       `PSEUDO_FI_ADDR`) across calls when `%base` is already live across the
//       call (or is a constant/frame register `r0`/`r12`/`r7`, or shared by >=2
//       derived addresses), eliminating unnecessary RSE stacked-local pins.
//     - Clones multi-use trivial address computations for post-call uses when
//       the call-crossing live-range count in a block exceeds 8.
//
//  2. IA64RegAllocHintsPass:
//     - Loop pre-offset hoisting: for single-latch SSA loops whose pointer IV
//       is read only at a uniform constant offset `adds %p = C, %iv` and
//       updated by `adds %iv_next = S, %iv` (simm9), hoists `adds C, %iv0` to
//       the preheader so loads directly address `%iv'` (enabling `ld [rIV], S`).
//     - Soft scratch-tier anti-hints (`MRI.addRegAllocationAntiHint`) between
//       integer load destinations and their base addresses to prevent RA
//       self-clobbering (`ld* rX = [rX]`), paired with IA64RegisterInfo's
//       volatile-prefix-bounded partitioning (zero `sof` bloat).
//     - Adjacent aligned FP load-pair mate recording in IA64MachineFunctionInfo
//       so RA hints opposite FP register parity for `ldfps`/`ldfpd`/`ldfp8`.
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64Subtarget.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineDominators.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/InitializePasses.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/MathExtras.h"
#include <cstdint>
#include <cstdlib>

#define DEBUG_TYPE "ia64-regalloc-hints"

STATISTIC(NumTrivialAddrsSunk,
          "Number of trivial address instructions sunk across calls");
STATISTIC(NumTrivialAddrsCloned,
          "Number of trivial address instructions cloned for post-call uses");
STATISTIC(NumLoopPreOffsetsHoisted,
          "Number of loop IV constant pre-offsets hoisted to preheader");
STATISTIC(NumLoadAntiHintsEmitted,
          "Number of soft load base/dest anti-hint pairs emitted");
STATISTIC(NumFPPairMatesRecorded,
          "Number of adjacent aligned FP load pairs recorded for parity hints");

using namespace llvm;

static cl::opt<bool> EnableIA64SinkTrivialAddr(
    "ia64-enable-sink-trivial-addr", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 pre-RA cross-call trivial address sinking/cloning"));

static cl::opt<bool> EnableIA64RegAllocHints(
    "ia64-enable-regalloc-hints", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 pre-RA anti-clobber hints, FP parity & IV pre-offset"));

namespace {

static bool isNormalCall(const MachineInstr &MI) {
  return MI.isCall() && MI.getOpcode() != IA64::PSEUDO_TAIL_CALL &&
         MI.getOpcode() != IA64::PSEUDO_CHKSTK &&
         MI.getOpcode() != IA64::PSEUDO_CHKSTK_REG;
}

static bool isUnpredicatedAdds(const MachineInstr &MI, Register &Dst,
                               Register &Base, int64_t &Imm) {
  if (MI.getOpcode() != IA64::ADDS || MI.getNumOperands() < 4)
    return false;
  if (!MI.getOperand(0).isReg() || !MI.getOperand(1).isImm() ||
      !MI.getOperand(2).isReg() || !MI.getOperand(3).isReg())
    return false;
  if (MI.getOperand(3).getReg() != IA64::P0)
    return false;
  Dst = MI.getOperand(0).getReg();
  Imm = MI.getOperand(1).getImm();
  Base = MI.getOperand(2).getReg();
  return true;
}

static bool isFixedInvariantBase(Register Base, const MachineFunction &MF,
                                 const TargetFrameLowering *TFI) {
  if (!Base.isPhysical())
    return false;
  MCRegister PReg = Base.asMCReg();
  if (PReg == IA64::R0)
    return true;
  if (PReg == IA64::R12 && !TFI->hasFP(MF) && TFI->hasReservedCallFrame(MF))
    return true;
  if (PReg == IA64::R7 && TFI->hasFP(MF))
    return true;
  return false;
}

struct TrivialAddrInfo {
  MachineInstr *MI = nullptr;
  Register Dst;
  Register Base; // Invalid for PSEUDO_FI_ADDR.
  bool IsFIAddr = false;
  bool HasFixedBase = false;
  int64_t Imm = 0;
  int FrameIndex = 0;
};

static bool classifyTrivialAddr(MachineInstr &MI, const MachineFunction &MF,
                                const TargetFrameLowering *TFI,
                                TrivialAddrInfo &Info) {
  Info = TrivialAddrInfo{};
  if (MI.getOpcode() == IA64::PSEUDO_FI_ADDR && MI.getNumOperands() >= 3 &&
      MI.getOperand(0).isReg() && MI.getOperand(0).getReg().isVirtual() &&
      MI.getOperand(1).isFI() && MI.getOperand(2).isImm()) {
    Info.MI = &MI;
    Info.Dst = MI.getOperand(0).getReg();
    Info.IsFIAddr = true;
    Info.HasFixedBase = true;
    Info.FrameIndex = MI.getOperand(1).getIndex();
    Info.Imm = MI.getOperand(2).getImm();
    return true;
  }

  Register Dst, Base;
  int64_t Imm = 0;
  if (isUnpredicatedAdds(MI, Dst, Base, Imm) && Dst.isVirtual()) {
    if (isFixedInvariantBase(Base, MF, TFI)) {
      Info.MI = &MI;
      Info.Dst = Dst;
      Info.Base = Base;
      Info.HasFixedBase = true;
      Info.Imm = Imm;
      return true;
    }
    if (Base.isVirtual() && Base != Dst) {
      Info.MI = &MI;
      Info.Dst = Dst;
      Info.Base = Base;
      Info.HasFixedBase = false;
      Info.Imm = Imm;
      return true;
    }
  }
  return false;
}

static void clearKillFlagsForVReg(Register Reg, MachineRegisterInfo &MRI) {
  if (!Reg.isVirtual())
    return;
  for (MachineOperand &MO : MRI.use_nodbg_operands(Reg))
    MO.setIsKill(false);
}

static MachineInstr *cloneTrivialAddr(const TrivialAddrInfo &Info,
                                      MachineBasicBlock &InsertMBB,
                                      MachineBasicBlock::iterator InsertPt,
                                      Register NewDst,
                                      const IA64InstrInfo &TII) {
  DebugLoc DL = Info.MI->getDebugLoc();
  if (Info.IsFIAddr) {
    return BuildMI(InsertMBB, InsertPt, DL, TII.get(IA64::PSEUDO_FI_ADDR),
                   NewDst)
        .addFrameIndex(Info.FrameIndex)
        .addImm(Info.Imm);
  }
  return BuildMI(InsertMBB, InsertPt, DL, TII.get(IA64::ADDS), NewDst)
      .addImm(Info.Imm)
      .addReg(Info.Base)
      .addReg(IA64::P0);
}

//===----------------------------------------------------------------------===//
// Pass 1: IA64SinkTrivialAddrPass (Pre-RA SSA Cross-Call Trivial Addr Sink)
//===----------------------------------------------------------------------===//

struct IA64SinkTrivialAddrImpl {
  const MachineDominatorTree *DomTree;
  const MachineLoopInfo *Loops;

  IA64SinkTrivialAddrImpl(const MachineDominatorTree *DT,
                          const MachineLoopInfo *LI)
      : DomTree(DT), Loops(LI) {}

  bool run(MachineFunction &MF) {
    if (!EnableIA64SinkTrivialAddr)
      return false;

    const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
    const IA64InstrInfo &TII = *STI.getInstrInfo();
    const TargetFrameLowering *TFI = STI.getFrameLowering();
    MachineRegisterInfo &MRI = MF.getRegInfo();

    // Fast path: only functions with normal calls incur RSE stacked-local cost.
    bool FunctionHasCall = false;
    for (const MachineBasicBlock &MBB : MF) {
      for (const MachineInstr &MI : MBB) {
        if (isNormalCall(MI)) {
          FunctionHasCall = true;
          break;
        }
      }
      if (FunctionHasCall)
        break;
    }
    if (!FunctionHasCall)
      return false;

    bool Changed = false;
    constexpr unsigned CloneCrossCallThreshold = 8;
    constexpr unsigned MaxClonesPerDef = 4;

    for (MachineBasicBlock &MBB : MF) {
      // Map each instruction in MBB to its ordinal and collect call positions.
      DenseMap<const MachineInstr *, unsigned> OrdInMBB;
      SmallVector<unsigned, 8> CallOrds;
      unsigned CurOrd = 0;
      for (const MachineInstr &MI : MBB) {
        OrdInMBB[&MI] = CurOrd;
        if (isNormalCall(MI))
          CallOrds.push_back(CurOrd);
        ++CurOrd;
      }
      if (CallOrds.empty())
        continue;

      unsigned LastCallOrd = CallOrds.back();
      unsigned CandLoopDepth = Loops ? Loops->getLoopDepth(&MBB) : 0;

      // Count how many vregs defined before LastCallOrd cross a call in MBB,
      // and collect trivial-addr candidates defined before LastCallOrd.
      unsigned CrossCallVRegs = 0;
      SmallVector<TrivialAddrInfo, 16> Candidates;
      DenseMap<Register, unsigned> BaseCrossCallCandCount;

      for (MachineInstr &MI : MBB) {
        unsigned DefOrd = OrdInMBB[&MI];
        if (DefOrd >= LastCallOrd)
          break;
        if (MI.isDebugInstr() || MI.isMetaInstruction())
          continue;

        // Find the earliest call strictly after DefOrd.
        auto CallIt = llvm::upper_bound(CallOrds, DefOrd);
        if (CallIt == CallOrds.end())
          continue;
        unsigned NextCallOrd = *CallIt;

        // Check whether any vreg def on MI crosses NextCallOrd.
        bool HasCrossCallDef = false;
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.isDef() || !MO.getReg().isVirtual())
            continue;
          Register DefReg = MO.getReg();
          for (const MachineInstr &UseMI : MRI.use_nodbg_instructions(DefReg)) {
            if (UseMI.getParent() != &MBB) {
              HasCrossCallDef = true;
              break;
            }
            auto UIt = OrdInMBB.find(&UseMI);
            if (UIt != OrdInMBB.end() && UIt->second > NextCallOrd) {
              HasCrossCallDef = true;
              break;
            }
          }
          if (HasCrossCallDef)
            break;
        }
        if (!HasCrossCallDef)
          continue;

        ++CrossCallVRegs;
        TrivialAddrInfo Info;
        if (classifyTrivialAddr(MI, MF, TFI, Info)) {
          Candidates.push_back(Info);
          if (!Info.HasFixedBase && Info.Base.isVirtual())
            ++BaseCrossCallCandCount[Info.Base];
        }
      }

      if (Candidates.empty())
        continue;

      // Helper: true if virtual Base is already live across a call (or shared
      // by >= 2 cross-call candidates so sinking them saves >= 1 stacked reg).
      auto isBaseProfitableToExtend = [&](const TrivialAddrInfo &Info,
                                          unsigned NextCallOrd,
                                          const MachineBasicBlock *UseMBB) {
        if (Info.HasFixedBase)
          return true;
        if (BaseCrossCallCandCount.lookup(Info.Base) >= 2)
          return true;
        for (const MachineInstr &OtherUse :
             MRI.use_nodbg_instructions(Info.Base)) {
          if (&OtherUse == Info.MI)
            continue;
          const MachineBasicBlock *OBB = OtherUse.getParent();
          if (OBB == &MBB) {
            auto OIt = OrdInMBB.find(&OtherUse);
            if (OIt != OrdInMBB.end() && OIt->second > NextCallOrd)
              return true;
          } else if (OBB == UseMBB ||
                     (DomTree && DomTree->dominates(UseMBB, OBB))) {
            return true;
          }
        }
        return false;
      };

      // Helper: verify Base's SSA def dominates TargetMBB.
      auto baseDominates = [&](const TrivialAddrInfo &Info,
                               const MachineBasicBlock *TargetMBB) -> bool {
        if (Info.HasFixedBase)
          return true;
        if (TargetMBB == &MBB)
          return true;
        const MachineInstr *BaseDef = MRI.getVRegDef(Info.Base);
        if (!BaseDef)
          return false;
        return DomTree && DomTree->dominates(BaseDef->getParent(), TargetMBB);
      };

      for (TrivialAddrInfo Info : Candidates) {
        if (!Info.IsFIAddr)
          Info.Base = Info.MI->getOperand(2).getReg();
        auto OIt = OrdInMBB.find(Info.MI);
        if (OIt == OrdInMBB.end())
          continue;
        unsigned DefOrd = OIt->second;
        auto CallIt = llvm::upper_bound(CallOrds, DefOrd);
        if (CallIt == CallOrds.end())
          continue;
        unsigned NextCallOrd = *CallIt;

        // Collect all non-debug uses of Info.Dst.
        SmallVector<MachineInstr *, 8> AllUses;
        SmallPtrSet<MachineInstr *, 8> SeenUses;
        for (MachineInstr &UseMI : MRI.use_nodbg_instructions(Info.Dst)) {
          if (SeenUses.insert(&UseMI).second)
            AllUses.push_back(&UseMI);
        }
        if (AllUses.empty())
          continue;

        // Case 1: Single-use trivial address crossing a call — sink directly
        // before the use (0 extra instructions, -1 stacked local).
        if (AllUses.size() == 1) {
          MachineInstr *UseMI = AllUses[0];
          if (UseMI->isPHI())
            continue;
          MachineBasicBlock *UseMBB = UseMI->getParent();
          unsigned UseLoopDepth = Loops ? Loops->getLoopDepth(UseMBB) : 0;
          if (UseLoopDepth > CandLoopDepth)
            continue;
          bool CrossesCall = false;
          if (UseMBB == &MBB) {
            auto UIt = OrdInMBB.find(UseMI);
            CrossesCall = (UIt != OrdInMBB.end() && UIt->second > NextCallOrd);
          } else {
            // Def precedes NextCallOrd in MBB, so any use in a different MBB
            // reachable from MBB crosses NextCallOrd.
            CrossesCall = true;
          }
          if (!CrossesCall)
            continue;
          if (!baseDominates(Info, UseMBB))
            continue;
          if (!isBaseProfitableToExtend(Info, NextCallOrd, UseMBB))
            continue;

          clearKillFlagsForVReg(Info.Base, MRI);
          MRI.markUsesInDebugValueAsUndef(Info.Dst);
          UseMBB->splice(UseMI->getIterator(), &MBB, Info.MI->getIterator());
          ++NumTrivialAddrsSunk;
          Changed = true;
          continue;
        }

        // Case 2: Multi-use trivial address when call-crossing pressure > 8.
        // Clone per post-call segment only if ALL post-call uses can be
        // rewritten (guaranteeing Info.Dst no longer crosses NextCallOrd).
        if (CrossCallVRegs <= CloneCrossCallThreshold)
          continue;

        SmallVector<MachineInstr *, 4> PreCallUses;
        SmallVector<MachineInstr *, 4> PostCallUses;
        bool CanRewriteAllPostCall = true;
        for (MachineInstr *UseMI : AllUses) {
          MachineBasicBlock *UseMBB = UseMI->getParent();
          if (UseMBB == &MBB) {
            auto UIt = OrdInMBB.find(UseMI);
            if (UIt != OrdInMBB.end() && UIt->second < NextCallOrd) {
              PreCallUses.push_back(UseMI);
              continue;
            }
          }
          if (UseMI->isPHI()) {
            CanRewriteAllPostCall = false;
            break;
          }
          unsigned UseLoopDepth = Loops ? Loops->getLoopDepth(UseMBB) : 0;
          if (UseLoopDepth > CandLoopDepth || !baseDominates(Info, UseMBB)) {
            CanRewriteAllPostCall = false;
            break;
          }
          PostCallUses.push_back(UseMI);
        }
        if (!CanRewriteAllPostCall || PostCallUses.empty() ||
            PostCallUses.size() > MaxClonesPerDef)
          continue;

        bool BaseOK = Info.HasFixedBase ||
                      BaseCrossCallCandCount.lookup(Info.Base) >= 2;
        if (!BaseOK) {
          for (MachineInstr *UseMI : PostCallUses) {
            if (isBaseProfitableToExtend(Info, NextCallOrd,
                                         UseMI->getParent())) {
              BaseOK = true;
              break;
            }
          }
        }
        if (!BaseOK)
          continue;

        // Group same-MBB post-call uses by call epoch (number of calls before
        // the use in MBB) so adjacent uses in the same call-free segment share
        // one cloned instruction; other-MBB uses get one clone before each use.
        struct UseGroup {
          MachineBasicBlock *TargetMBB = nullptr;
          MachineInstr *EarliestUse = nullptr;
          unsigned EarliestOrd = ~0U;
          SmallVector<MachineInstr *, 4> Uses;
        };
        SmallVector<UseGroup, 4> Groups;
        DenseMap<unsigned, unsigned> SameMBBEpochToGroup;

        for (MachineInstr *UseMI : PostCallUses) {
          MachineBasicBlock *UseMBB = UseMI->getParent();
          if (UseMBB == &MBB) {
            unsigned UOrd = OrdInMBB.lookup(UseMI);
            unsigned Epoch = static_cast<unsigned>(
                std::distance(CallOrds.begin(),
                              llvm::lower_bound(CallOrds, UOrd)));
            auto [GIt, Inserted] =
                SameMBBEpochToGroup.try_emplace(Epoch, Groups.size());
            if (Inserted)
              Groups.push_back({UseMBB, UseMI, UOrd, {UseMI}});
            else {
              UseGroup &G = Groups[GIt->second];
              G.Uses.push_back(UseMI);
              if (UOrd < G.EarliestOrd) {
                G.EarliestOrd = UOrd;
                G.EarliestUse = UseMI;
              }
            }
          } else {
            Groups.push_back({UseMBB, UseMI, 0U, {UseMI}});
          }
        }

        const TargetRegisterClass *DstRC = MRI.getRegClass(Info.Dst);
        clearKillFlagsForVReg(Info.Base, MRI);
        for (const UseGroup &G : Groups) {
          Register NewDst = MRI.createVirtualRegister(DstRC);
          cloneTrivialAddr(Info, *G.TargetMBB, G.EarliestUse->getIterator(),
                           NewDst, TII);
          for (MachineInstr *UseMI : G.Uses) {
            for (MachineOperand &MO : UseMI->operands()) {
              if (MO.isReg() && MO.isUse() && MO.getReg() == Info.Dst)
                MO.setReg(NewDst);
            }
          }
          ++NumTrivialAddrsCloned;
        }

        if (PreCallUses.empty()) {
          MRI.markUsesInDebugValueAsUndef(Info.Dst);
          Info.MI->eraseFromParent();
        }
        Changed = true;
      }
    }

    return Changed;
  }
};

//===----------------------------------------------------------------------===//
// Pass 2: IA64RegAllocHintsPass (Loop Pre-Offset, Anti-Hints & FP Pair Mates)
//===----------------------------------------------------------------------===//

struct BaseKey {
  enum KindT : uint8_t { Invalid = 0, Reg, FI } Kind = Invalid;
  Register BaseReg;
  int FrameIdx = 0;

  bool isValid() const { return Kind != Invalid; }
  bool operator==(const BaseKey &O) const {
    return Kind == O.Kind && BaseReg == O.BaseReg && FrameIdx == O.FrameIdx;
  }
};

static bool resolveAddrBaseOffset(Register AddrReg,
                                  const MachineRegisterInfo &MRI,
                                  BaseKey &Key, int64_t &Off) {
  Key = BaseKey{};
  Off = 0;
  if (!AddrReg.isVirtual())
    return false;
  const MachineInstr *DefMI = MRI.getVRegDef(AddrReg);
  if (DefMI) {
    if (DefMI->getOpcode() == IA64::PSEUDO_FI_ADDR &&
        DefMI->getNumOperands() >= 3 && DefMI->getOperand(1).isFI() &&
        DefMI->getOperand(2).isImm()) {
      Key.Kind = BaseKey::FI;
      Key.FrameIdx = DefMI->getOperand(1).getIndex();
      Off = DefMI->getOperand(2).getImm();
      return true;
    }
    Register Dst, Base;
    int64_t Imm = 0;
    if (isUnpredicatedAdds(*DefMI, Dst, Base, Imm) && Base.isValid() &&
        Base != IA64::R0) {
      Key.Kind = BaseKey::Reg;
      Key.BaseReg = Base;
      Off = Imm;
      return true;
    }
  }
  Key.Kind = BaseKey::Reg;
  Key.BaseReg = AddrReg;
  Off = 0;
  return true;
}

static bool isIntLoadForAntiHint(unsigned Opc) {
  switch (Opc) {
  case IA64::LD1:
  case IA64::LD1_NT1:
  case IA64::LD1_NTA:
  case IA64::LD1_S:
  case IA64::LD1_S_NT1:
  case IA64::LD1_S_NTA:
  case IA64::LD1_A:
  case IA64::LD1_A_NT1:
  case IA64::LD1_A_NTA:
  case IA64::LD1_SA:
  case IA64::LD1_SA_NT1:
  case IA64::LD1_SA_NTA:
  case IA64::LD2:
  case IA64::LD2_NT1:
  case IA64::LD2_NTA:
  case IA64::LD2_S:
  case IA64::LD2_S_NT1:
  case IA64::LD2_S_NTA:
  case IA64::LD2_A:
  case IA64::LD2_A_NT1:
  case IA64::LD2_A_NTA:
  case IA64::LD2_SA:
  case IA64::LD2_SA_NT1:
  case IA64::LD2_SA_NTA:
  case IA64::LD4:
  case IA64::LD4_NT1:
  case IA64::LD4_NTA:
  case IA64::LD4_S:
  case IA64::LD4_S_NT1:
  case IA64::LD4_S_NTA:
  case IA64::LD4_A:
  case IA64::LD4_A_NT1:
  case IA64::LD4_A_NTA:
  case IA64::LD4_SA:
  case IA64::LD4_SA_NT1:
  case IA64::LD4_SA_NTA:
  case IA64::LD8:
  case IA64::LD8_NT1:
  case IA64::LD8_NTA:
  case IA64::LD8_S:
  case IA64::LD8_S_NT1:
  case IA64::LD8_S_NTA:
  case IA64::LD8_A:
  case IA64::LD8_A_NT1:
  case IA64::LD8_A_NTA:
  case IA64::LD8_SA:
  case IA64::LD8_SA_NT1:
  case IA64::LD8_SA_NTA:
    return true;
  default:
    return false;
  }
}

static bool isMemOpForBaseGrouping(const MachineInstr &MI, Register &AddrReg) {
  unsigned Opc = MI.getOpcode();
  if (isIntLoadForAntiHint(Opc)) {
    if (MI.getNumOperands() >= 2 && MI.getOperand(1).isReg() &&
        MI.getOperand(1).getReg().isVirtual()) {
      AddrReg = MI.getOperand(1).getReg();
      return true;
    }
    return false;
  }
  switch (Opc) {
  case IA64::LDFS:
  case IA64::LDFS_NT1:
  case IA64::LDFS_NTA:
  case IA64::LDFD:
  case IA64::LDFD_NT1:
  case IA64::LDFD_NTA:
  case IA64::LDF8:
  case IA64::LDF8_NT1:
  case IA64::LDF8_NTA:
  case IA64::LDFE:
  case IA64::LDFE_NT1:
  case IA64::LDFE_NTA:
    if (MI.getNumOperands() >= 2 && MI.getOperand(1).isReg() &&
        MI.getOperand(1).getReg().isVirtual()) {
      AddrReg = MI.getOperand(1).getReg();
      return true;
    }
    return false;
  case IA64::ST1:
  case IA64::ST1_NTA:
  case IA64::ST2:
  case IA64::ST2_NTA:
  case IA64::ST4:
  case IA64::ST4_NTA:
  case IA64::ST8:
  case IA64::ST8_NTA:
  case IA64::STFS:
  case IA64::STFS_NTA:
  case IA64::STFD:
  case IA64::STFD_NTA:
  case IA64::STF8:
  case IA64::STF8_NTA:
  case IA64::STFE:
  case IA64::STFE_NTA:
    if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
        MI.getOperand(0).getReg().isVirtual()) {
      AddrReg = MI.getOperand(0).getReg();
      return true;
    }
    return false;
  default:
    return false;
  }
}

static bool classifyFPLoadForParity(const MachineInstr &MI, unsigned &ElemSize,
                                    Align &ReqAlign) {
  switch (MI.getOpcode()) {
  case IA64::LDFS:
  case IA64::LDFS_NT1:
  case IA64::LDFS_NTA:
    ElemSize = 4;
    ReqAlign = Align(8);
    break;
  case IA64::LDFD:
  case IA64::LDFD_NT1:
  case IA64::LDFD_NTA:
  case IA64::LDF8:
  case IA64::LDF8_NT1:
  case IA64::LDF8_NTA:
    ElemSize = 8;
    ReqAlign = Align(16);
    break;
  default:
    return false;
  }
  if (MI.hasOrderedMemoryRef() || MI.hasUnmodeledSideEffects() ||
      !MI.hasOneMemOperand())
    return false;
  const MachineMemOperand *MMO = *MI.memoperands_begin();
  if (!MMO || MMO->isVolatile() || MMO->isAtomic())
    return false;
  if (MI.getNumOperands() < 3 || !MI.getOperand(0).isReg() ||
      !MI.getOperand(1).isReg() || !MI.getOperand(2).isReg())
    return false;
  return MI.getOperand(0).getReg().isVirtual() &&
         MI.getOperand(1).getReg().isVirtual() &&
         MI.getOperand(2).getReg() == IA64::P0;
}

static bool hasPointerAdvanceUse(Register AddrReg,
                                 const MachineRegisterInfo &MRI) {
  for (const MachineInstr &UseMI : MRI.use_nodbg_instructions(AddrReg)) {
    Register Dst, Base;
    int64_t Imm = 0;
    if (isUnpredicatedAdds(UseMI, Dst, Base, Imm) && Base == AddrReg &&
        Imm != 0 && isInt<9>(Imm))
      return true;
    if (UseMI.getOpcode() == IA64::ADD && UseMI.getNumOperands() >= 4 &&
        UseMI.getOperand(3).isReg() && UseMI.getOperand(3).getReg() == IA64::P0) {
      if ((UseMI.getOperand(1).isReg() &&
           UseMI.getOperand(1).getReg() == AddrReg) ||
          (UseMI.getOperand(2).isReg() &&
           UseMI.getOperand(2).getReg() == AddrReg))
        return true;
    }
  }
  return false;
}

static bool isMemAddrConsumer(Register PtrReg, const MachineRegisterInfo &MRI) {
  for (const MachineInstr &UseMI : MRI.use_nodbg_instructions(PtrReg)) {
    Register AddrReg;
    if (isMemOpForBaseGrouping(UseMI, AddrReg) && AddrReg == PtrReg)
      return true;
  }
  return false;
}

static bool hoistLoopPreOffsets(MachineFunction &MF, MachineRegisterInfo &MRI,
                                const IA64InstrInfo &TII,
                                const MachineLoopInfo &Loops) {
  bool Changed = false;
  for (MachineLoop *L : Loops.getLoopsInPreorder()) {
    if (!L->isInnermost())
      continue;
    MachineBasicBlock *Header = L->getHeader();
    MachineBasicBlock *Preheader = L->getLoopPreheader();
    if (!Preheader)
      Preheader = L->getLoopPredecessor();
    MachineBasicBlock *Latch = L->getLoopLatch();
    if (!Header || !Preheader || !Latch || Preheader->isEHPad())
      continue;

    SmallVector<MachineInstr *, 8> PHIs;
    for (MachineInstr &P : Header->phis())
      PHIs.push_back(&P);

    for (MachineInstr *PHIPtr : PHIs) {
      MachineInstr &PHI = *PHIPtr;
      if (PHI.getNumOperands() != 5)
        continue;
      Register IVReg = PHI.getOperand(0).getReg();
      if (!IVReg.isVirtual() || MRI.getRegClass(IVReg) != &IA64::GRRegClass)
        continue;

      unsigned PreIdx = 0, LatchIdx = 0;
      if (PHI.getOperand(2).getMBB() == Preheader &&
          PHI.getOperand(4).getMBB() == Latch) {
        PreIdx = 1;
        LatchIdx = 3;
      } else if (PHI.getOperand(4).getMBB() == Preheader &&
                 PHI.getOperand(2).getMBB() == Latch) {
        PreIdx = 3;
        LatchIdx = 1;
      } else {
        continue;
      }

      Register IVInit = PHI.getOperand(PreIdx).getReg();
      Register IVNext = PHI.getOperand(LatchIdx).getReg();
      if (!IVInit.isVirtual() || !IVNext.isVirtual() ||
          PHI.getOperand(PreIdx).getSubReg() != 0 ||
          PHI.getOperand(LatchIdx).getSubReg() != 0)
        continue;

      // IVNext must be defined by an unpredicated `adds %iv_next = S, %iv, p0`
      // inside L with simm9 stride S, and its ONLY non-debug use must be PHI.
      MachineInstr *StepMI = MRI.getVRegDef(IVNext);
      if (!StepMI || !L->contains(StepMI->getParent()))
        continue;
      Register StepDst, StepBase;
      int64_t Stride = 0;
      if (!isUnpredicatedAdds(*StepMI, StepDst, StepBase, Stride) ||
          StepDst != IVNext || StepBase != IVReg || Stride == 0 ||
          !isInt<9>(Stride))
        continue;

      // Strictly require that IVNext is used ONLY by this PHI (no loop-exit
      // compare or post-loop escape observing the unshifted pointer).
      if (!MRI.hasOneNonDBGUse(IVNext) || MRI.getOneNonDBGUser(IVNext) != &PHI)
        continue;

      // Inspect every non-debug use of IVReg across the entire function:
      // must stay strictly inside L, and every use other than StepMI must be
      // `adds %p = C, %iv, p0` with identical non-zero simm14 constant C.
      bool Valid = true;
      bool SawOffset = false;
      int64_t CommonOff = 0;
      SmallVector<MachineInstr *, 4> OffsetMIs;
      bool HasMemUser = false;

      for (MachineInstr &UseMI : MRI.use_nodbg_instructions(IVReg)) {
        if (!L->contains(UseMI.getParent())) {
          Valid = false;
          break;
        }
        if (&UseMI == StepMI)
          continue;
        Register OffDst, OffBase;
        int64_t OffImm = 0;
        if (!isUnpredicatedAdds(UseMI, OffDst, OffBase, OffImm) ||
            OffBase != IVReg || !OffDst.isVirtual() || OffImm == 0 ||
            !isInt<14>(OffImm)) {
          Valid = false;
          break;
        }
        if (MRI.getRegClass(OffDst) != &IA64::GRRegClass) {
          Valid = false;
          break;
        }
        if (!SawOffset) {
          CommonOff = OffImm;
          SawOffset = true;
        } else if (OffImm != CommonOff) {
          Valid = false;
          break;
        }
        if (isMemAddrConsumer(OffDst, MRI))
          HasMemUser = true;
        OffsetMIs.push_back(&UseMI);
      }

      if (!Valid || !SawOffset || !HasMemUser || OffsetMIs.empty())
        continue;

      // Hoist `%iv0' = ADDS CommonOff, %iv0, P0` into the loop preheader and
      // replace every `%p` with `%iv` directly.
      Register NewInit = MRI.createVirtualRegister(&IA64::GRRegClass);
      clearKillFlagsForVReg(IVInit, MRI);
      BuildMI(*Preheader, Preheader->getFirstTerminator(), PHI.getDebugLoc(),
              TII.get(IA64::ADDS), NewInit)
          .addImm(CommonOff)
          .addReg(IVInit)
          .addReg(IA64::P0);
      PHI.getOperand(PreIdx).setReg(NewInit);

      MRI.markUsesInDebugValueAsUndef(IVReg);
      for (MachineInstr *OffMI : OffsetMIs) {
        Register OffDst = OffMI->getOperand(0).getReg();
        MRI.replaceRegWith(OffDst, IVReg);
        OffMI->eraseFromParent();
      }
      clearKillFlagsForVReg(IVReg, MRI);

      ++NumLoopPreOffsetsHoisted;
      Changed = true;
    }
  }
  return Changed;
}

struct IA64RegAllocHintsImpl {
  const MachineLoopInfo *Loops;

  explicit IA64RegAllocHintsImpl(const MachineLoopInfo *LI) : Loops(LI) {}

  bool run(MachineFunction &MF) {
    if (!EnableIA64RegAllocHints)
      return false;

    const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
    const IA64InstrInfo &TII = *STI.getInstrInfo();
    MachineRegisterInfo &MRI = MF.getRegInfo();
    IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

    bool Changed = false;

    // 1. SSA loop pre-offset hoisting (unlocks `ld [rIV'], stride`).
    if (Loops)
      Changed |= hoistLoopPreOffsets(MF, MRI, TII, *Loops);

    // 2. Soft scratch-tier anti-hints for integer loads + FP load-pair mates.
    for (MachineBasicBlock &MBB : MF) {
      struct MemRec {
        const MachineInstr *MI;
        BaseKey Key;
        int64_t Off;
      };
      struct IntLoadRec {
        const MachineInstr *MI;
        Register Dst;
        Register Addr;
        BaseKey Key;
        int64_t Off;
      };
      struct FPLoadRec {
        const MachineInstr *MI;
        unsigned Opc;
        unsigned ElemSize;
        Align ReqAlign;
        Align ActualAlign;
        Register Dst;
        BaseKey Key;
        int64_t Off;
        bool Paired;
      };

      SmallVector<MemRec, 16> MemAccesses;
      SmallVector<IntLoadRec, 12> IntLoads;
      SmallVector<FPLoadRec, 8> FPLoads;

      for (const MachineInstr &MI : MBB) {
        if (MI.isDebugInstr() || MI.isMetaInstruction())
          continue;

        Register AddrReg;
        if (isMemOpForBaseGrouping(MI, AddrReg)) {
          BaseKey Key;
          int64_t Off = 0;
          if (resolveAddrBaseOffset(AddrReg, MRI, Key, Off)) {
            MemAccesses.push_back({&MI, Key, Off});
            if (isIntLoadForAntiHint(MI.getOpcode()) &&
                MI.getOperand(0).isReg() &&
                MI.getOperand(0).getReg().isVirtual()) {
              Register Dst = MI.getOperand(0).getReg();
              if (Dst != AddrReg)
                IntLoads.push_back({&MI, Dst, AddrReg, Key, Off});
            }
          }
        }

        unsigned ElemSize = 0;
        Align ReqAlign(8);
        if (IA64MFI && classifyFPLoadForParity(MI, ElemSize, ReqAlign)) {
          Register Dst = MI.getOperand(0).getReg();
          Register FPAddr = MI.getOperand(1).getReg();
          BaseKey Key;
          int64_t Off = 0;
          if (resolveAddrBaseOffset(FPAddr, MRI, Key, Off)) {
            const MachineMemOperand *MMO = *MI.memoperands_begin();
            FPLoads.push_back({&MI, MI.getOpcode(), ElemSize, ReqAlign,
                               MMO->getAlign(), Dst, Key, Off, false});
          }
        }
      }

      // Emit soft anti-hints between DstVReg and AddrVReg for integer loads
      // sharing a base within simm9 (|delta| <= 255) or feeding a pointer
      // advance. Also anti-hint each load's destination against earlier base
      // address registers in the same base group so Dual-Lane walking pointers
      // survive across adjacent loads without clobbering.
      for (size_t I = 0; I < IntLoads.size(); ++I) {
        const IntLoadRec &L = IntLoads[I];
        bool WantAntiHint = false;
        for (const MemRec &M : MemAccesses) {
          if (M.MI == L.MI)
            continue;
          if (M.Key == L.Key && std::llabs(M.Off - L.Off) <= 255) {
            WantAntiHint = true;
            break;
          }
        }
        if (!WantAntiHint)
          WantAntiHint = hasPointerAdvanceUse(L.Addr, MRI);

        if (WantAntiHint) {
          MRI.addRegAllocationAntiHint(L.Dst, L.Addr);
          MRI.addRegAllocationAntiHint(L.Addr, L.Dst);
          ++NumLoadAntiHintsEmitted;
          for (size_t J = 0; J < I; ++J) {
            const IntLoadRec &Prev = IntLoads[J];
            if (Prev.Key == L.Key && std::llabs(Prev.Off - L.Off) <= 255 &&
                L.Dst != Prev.Addr) {
              MRI.addRegAllocationAntiHint(L.Dst, Prev.Addr);
            }
          }
        }
      }

      // Record adjacent aligned FP load pairs in IA64MachineFunctionInfo so
      // IA64RegisterInfo::getRegAllocationHints biases opposite FP parity.
      if (IA64MFI && FPLoads.size() >= 2) {
        for (size_t I = 0; I < FPLoads.size(); ++I) {
          if (FPLoads[I].Paired || FPLoads[I].ActualAlign < FPLoads[I].ReqAlign)
            continue;
          for (size_t J = I + 1; J < FPLoads.size(); ++J) {
            if (FPLoads[J].Paired || FPLoads[J].Opc != FPLoads[I].Opc)
              continue;
            if (!(FPLoads[J].Key == FPLoads[I].Key))
              continue;
            if (FPLoads[J].Off !=
                FPLoads[I].Off + static_cast<int64_t>(FPLoads[I].ElemSize))
              continue;
            if (FPLoads[I].Dst == FPLoads[J].Dst)
              continue;
            IA64MFI->setFPPairMate(FPLoads[I].Dst, FPLoads[J].Dst);
            IA64MFI->setFPPairMate(FPLoads[J].Dst, FPLoads[I].Dst);
            FPLoads[I].Paired = true;
            FPLoads[J].Paired = true;
            ++NumFPPairMatesRecorded;
            break;
          }
        }
      }
    }

    return Changed;
  }
};

//===----------------------------------------------------------------------===//
// Legacy Pass Wrappers
//===----------------------------------------------------------------------===//

class IA64SinkTrivialAddrLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64SinkTrivialAddrLegacy() : MachineFunctionPass(ID) {
    initializeIA64SinkTrivialAddrLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 Cross-Call Trivial Address Sinking";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setIsSSA();
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    AU.addRequired<MachineDominatorTreeWrapperPass>();
    AU.addPreserved<MachineDominatorTreeWrapperPass>();
    AU.addRequired<MachineLoopInfoWrapperPass>();
    AU.addPreserved<MachineLoopInfoWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    const auto *DomTree =
        &getAnalysis<MachineDominatorTreeWrapperPass>().getDomTree();
    const auto *Loops = &getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    IA64SinkTrivialAddrImpl Impl(DomTree, Loops);
    return Impl.run(MF);
  }
};

class IA64RegAllocHintsLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64RegAllocHintsLegacy() : MachineFunctionPass(ID) {
    initializeIA64RegAllocHintsLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 Pre-RA Anti-Clobber & Parity Hints";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setIsSSA();
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    AU.addRequired<MachineLoopInfoWrapperPass>();
    AU.addPreserved<MachineLoopInfoWrapperPass>();
    AU.addPreserved<MachineDominatorTreeWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    const auto *Loops = &getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    IA64RegAllocHintsImpl Impl(Loops);
    return Impl.run(MF);
  }
};

} // end anonymous namespace

char IA64SinkTrivialAddrLegacy::ID = 0;
char IA64RegAllocHintsLegacy::ID = 0;

INITIALIZE_PASS_BEGIN(IA64SinkTrivialAddrLegacy, "ia64-sink-trivial-addr",
                      "IA-64 Cross-Call Trivial Address Sinking", false, false)
INITIALIZE_PASS_DEPENDENCY(MachineDominatorTreeWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineLoopInfoWrapperPass)
INITIALIZE_PASS_END(IA64SinkTrivialAddrLegacy, "ia64-sink-trivial-addr",
                    "IA-64 Cross-Call Trivial Address Sinking", false, false)

INITIALIZE_PASS_BEGIN(IA64RegAllocHintsLegacy, "ia64-regalloc-hints",
                      "IA-64 Pre-RA Anti-Clobber & Parity Hints", false, false)
INITIALIZE_PASS_DEPENDENCY(MachineLoopInfoWrapperPass)
INITIALIZE_PASS_END(IA64RegAllocHintsLegacy, "ia64-regalloc-hints",
                    "IA-64 Pre-RA Anti-Clobber & Parity Hints", false, false)

FunctionPass *llvm::createIA64SinkTrivialAddrPass() {
  return new IA64SinkTrivialAddrLegacy();
}

FunctionPass *llvm::createIA64RegAllocHintsPass() {
  return new IA64RegAllocHintsLegacy();
}

PreservedAnalyses
IA64SinkTrivialAddrPass::run(MachineFunction &MF,
                             MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  const auto *DomTree = &MFAM.getResult<MachineDominatorTreeAnalysis>(MF);
  const auto *Loops = &MFAM.getResult<MachineLoopAnalysis>(MF);
  IA64SinkTrivialAddrImpl Impl(DomTree, Loops);
  if (!Impl.run(MF))
    return PreservedAnalyses::all();
  PreservedAnalyses PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  PA.preserve<MachineDominatorTreeAnalysis>();
  PA.preserve<MachineLoopAnalysis>();
  return PA;
}

PreservedAnalyses
IA64RegAllocHintsPass::run(MachineFunction &MF,
                           MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  const auto *Loops = &MFAM.getResult<MachineLoopAnalysis>(MF);
  IA64RegAllocHintsImpl Impl(Loops);
  if (!Impl.run(MF))
    return PreservedAnalyses::all();
  PreservedAnalyses PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  PA.preserve<MachineDominatorTreeAnalysis>();
  PA.preserve<MachineLoopAnalysis>();
  return PA;
}
