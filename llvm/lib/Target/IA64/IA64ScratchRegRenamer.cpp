//===-- IA64ScratchRegRenamer.cpp - Post-RA Scratch Reg Renamer -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements basic-block-local volatile scratch GR and FR live-range renaming
// on post-RA, post-pseudo-expansion IA-64 MIR right before EPIC scheduling.
//
// Why this matters on IA-64:
//   1. RAGreedy allocates the lowest free volatile scratch register (r14..r17,
//      f6..f9) repeatedly for consecutive short live ranges, leaving 20+ other
//      volatile GRs (r18..r31, r8..r11, r2..r3) and 96+ volatile FRs idle.
//   2. IA64ExpandPseudo expands globals, 64-bit multiplies, and FP div/sqrt
//      into fixed low scratch temporaries (r14, f6..f15).
//   3. Without renaming, independent load/ALU/FP chains inside a scheduling
//      region are serialized by false WAR/WAW edges on r14..r17 and f6..f9.
//
// Renaming strictly local, non-escaping volatile scratch live ranges using
// 3-tier LRU / round-robin selection shatters these anti-dependencies at zero
// RSE sof cost, zero callee-save spill cost, and zero unwind-table impact.
//
//===----------------------------------------------------------------------===//

#include "IA64ScratchRegRenamer.h"
#include "IA64InstrInfo.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64RegisterInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/LiveRegUnits.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/Support/CommandLine.h"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <utility>

#define DEBUG_TYPE "ia64-scratch-reg-renamer"

STATISTIC(NumGRRangesRenamed,
          "Number of local volatile GR scratch live ranges renamed");
STATISTIC(NumFRRangesRenamed,
          "Number of local volatile FR scratch live ranges renamed");
STATISTIC(NumMBBsScratchRenamed,
          "Number of basic blocks modified by IA64ScratchRegRenamer");

using namespace llvm;

static cl::opt<bool> EnableIA64ScratchRenamer(
    "ia64-enable-scratch-renamer", cl::init(true), cl::Hidden,
    cl::desc("Enable post-RA local volatile GR/FR scratch anti-dep renamer"));

namespace {

/// Fixed-width 128-bit bitset covering up to 128 pool registers with zero
/// heap allocation.
struct PoolMask {
  uint64_t Lo = 0;
  uint64_t Hi = 0;

  bool test(unsigned Idx) const {
    assert(Idx < 128 && "Pool index out of range");
    return (Idx < 64) ? (((Lo >> Idx) & 1ULL) != 0)
                      : (((Hi >> (Idx - 64)) & 1ULL) != 0);
  }

  void set(unsigned Idx) {
    assert(Idx < 128 && "Pool index out of range");
    if (Idx < 64)
      Lo |= (1ULL << Idx);
    else
      Hi |= (1ULL << (Idx - 64));
  }

  bool any() const { return (Lo | Hi) != 0; }

  PoolMask &operator|=(const PoolMask &Other) {
    Lo |= Other.Lo;
    Hi |= Other.Hi;
    return *this;
  }

  PoolMask &operator&=(const PoolMask &Other) {
    Lo &= Other.Lo;
    Hi &= Other.Hi;
    return *this;
  }

  static PoolMask allBits(unsigned Count) {
    assert(Count <= 128 && "Pool size exceeds 128");
    PoolMask M;
    if (Count >= 64) {
      M.Lo = ~0ULL;
      M.Hi = (Count == 128) ? ~0ULL : ((1ULL << (Count - 64)) - 1ULL);
    } else if (Count > 0) {
      M.Lo = (1ULL << Count) - 1ULL;
    }
    return M;
  }
};

struct ScratchPool {
  SmallVector<MCRegister, 32> Regs;
  DenseMap<MCRegister, unsigned> RegToIdx;
  bool IsFP = false;

  void addIfUnreserved(MCRegister Reg, const MachineRegisterInfo &MRI) {
    if (MRI.isReserved(Reg) || RegToIdx.contains(Reg) || Regs.size() >= 128)
      return;
    unsigned Idx = static_cast<unsigned>(Regs.size());
    Regs.push_back(Reg);
    RegToIdx[Reg] = Idx;
  }

  PoolMask maskFromLiveRegUnits(const LiveRegUnits &Live) const {
    PoolMask M;
    for (unsigned K = 0, E = static_cast<unsigned>(Regs.size()); K < E; ++K) {
      if (!Live.available(Regs[K]))
        M.set(K);
    }
    return M;
  }

  PoolMask maskForRegClass(const TargetRegisterClass &RC) const {
    PoolMask M;
    for (unsigned K = 0, E = static_cast<unsigned>(Regs.size()); K < E; ++K) {
      if (RC.contains(Regs[K]))
        M.set(K);
    }
    return M;
  }
};

struct ScratchLiveRange {
  unsigned OrigPoolIdx = 0;
  unsigned AssignedPoolIdx = 0;
  unsigned StartIdx = 0;
  unsigned EndIdx = 0;
  unsigned RegionId = 0;
  bool Renamable = true;
  bool HasUse = false;
  PoolMask AllowedMask;
  SmallVector<std::pair<unsigned, unsigned>, 2> DefOps;
  SmallVector<std::pair<unsigned, unsigned>, 6> UseOps;
  SmallVector<std::pair<unsigned, unsigned>, 2> DebugOps;
};

static bool isChkSPseudoOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::PSEUDO_CHK_S_GR:
  case IA64::PSEUDO_CHK_S_M:
  case IA64::PSEUDO_CHK_S_I:
  case IA64::PSEUDO_CHK_S_FR:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_GR:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_M:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_I:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_GR:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_M:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_I:
    return true;
  default:
    return false;
  }
}

static MCRegister getQualPredReg(const MachineInstr &MI) {
  if (!IA64::isPredicated(MI.getDesc().TSFlags))
    return IA64::P0;
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx != -1 && MI.getOperand(PIdx).isReg() &&
      MI.getOperand(PIdx).getReg().isPhysical())
    return MI.getOperand(PIdx).getReg().asMCReg();
  return IA64::P0;
}

static bool isPredicatedRegWrite(const MachineInstr &MI) {
  // IA64ScratchRegRenamer only tracks GRs and FRs (never PRs). On IA-64, even
  // unconditional predicate writers such as `frcpa` / `frsqrta` write their FR
  // destination conditionally (leaving f1 unchanged when qp == 0).
  if (!IA64::isPredicated(MI.getDesc().TSFlags))
    return false;
  return getQualPredReg(MI) != IA64::P0;
}

static bool hasExplicitDefOf(const MachineInstr &MI, MCRegister Reg) {
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isReg() && MO.isDef() && !MO.isImplicit() &&
        MO.getReg() == Register(Reg))
      return true;
  }
  return false;
}

static bool isHardScratchBarrier(const MachineInstr &MI) {
  if (MI.isInlineAsm() || MI.isBundle() || MI.isEHLabel() || MI.isPosition())
    return true;
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::STOP || Opc == IA64::STOP_TERM)
    return true;
  if (MI.isDebugInstr() || MI.isMetaInstruction() || MI.isCFIInstruction() ||
      MI.isTransient())
    return false;
  if (MI.isPseudo() && !isChkSPseudoOpc(Opc))
    return true;
  uint64_t TS = MI.getDesc().TSFlags;
  if (IA64::isModSchedBranch(TS))
    return true;
  IA64::UnitKind Unit = IA64::getUnitKind(TS);
  return Unit == IA64::UnitNone || Unit == IA64::UnitL;
}

static bool isFrameUnwindInstr(const MachineInstr &MI) {
  return MI.getFlag(MachineInstr::FrameSetup) ||
         MI.getFlag(MachineInstr::FrameDestroy);
}

/// Return true if operand \p OpIdx of a FrameSetup/FrameDestroy instruction is
/// purely a volatile scratch GR address temporary for a CSR spill/fill
/// (`adds rTmp = off, r12` feeding `stf.spill [rTmp]` / `ldf.fill [rTmp]` /
/// `st8.spill [rTmp]` / `ld8.fill [rTmp]`). SCRA unwind descriptors only
/// reference `sp` (`r12`), stacked `Save*Reg`, and the spilled CSR operand
/// (never the scratch base pointer), so renaming the address temporary breaks
/// `r14` WAR/WAW chains and allows 2-per-cycle CSR spills/fills.
static bool isRenamableFrameAddrOp(const MachineInstr &MI, unsigned OpIdx) {
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::ADDS && OpIdx == 0 && MI.getNumOperands() >= 3 &&
      MI.getOperand(0).isReg() && MI.getOperand(2).isReg() &&
      MI.getOperand(0).getReg().isPhysical() &&
      MI.getOperand(2).getReg().isPhysical()) {
    MCRegister Dst = MI.getOperand(0).getReg().asMCReg();
    MCRegister Base = MI.getOperand(2).getReg().asMCReg();
    return Base == IA64::R12 && Dst != IA64::R12 && Dst != IA64::R26;
  }
  if ((Opc == IA64::STF_SPILL || Opc == IA64::ST8_SPILL) && OpIdx == 0)
    return true;
  if ((Opc == IA64::LDF_FILL || Opc == IA64::LD8_FILL) && OpIdx == 1)
    return true;
  return false;
}

class MBBScratchRenamer {
  MachineBasicBlock &MBB;
  const IA64InstrInfo &TII;
  const TargetRegisterInfo &TRI;
  const ScratchPool &Pool;

  SmallVector<MachineInstr *, 64> Insts;
  SmallVector<unsigned, 64> InstRegion;
  SmallVector<PoolMask, 64> LiveBefore;
  SmallVector<PoolMask, 64> LiveAfter;
  SmallVector<PoolMask, 64> Occupied;
  SmallVector<ScratchLiveRange, 32> Ranges;
  PoolMask LiveOutMask;
  unsigned NumRegions = 0;

  void computeBackwardLiveness();
  void buildLocalRanges();
  bool assignAndRewrite();

public:
  MBBScratchRenamer(MachineBasicBlock &MBB, const IA64InstrInfo &TII,
                    const TargetRegisterInfo &TRI, const ScratchPool &Pool)
      : MBB(MBB), TII(TII), TRI(TRI), Pool(Pool) {}

  bool run();
};

void MBBScratchRenamer::computeBackwardLiveness() {
  const unsigned N = static_cast<unsigned>(Insts.size());
  const unsigned PoolSize = static_cast<unsigned>(Pool.Regs.size());
  LiveBefore.assign(N, PoolMask{});
  LiveAfter.assign(N, PoolMask{});
  Occupied.assign(N, PoolMask{});

  LiveRegUnits Live(TRI);
  Live.addLiveOuts(MBB);
  LiveOutMask = Pool.maskFromLiveRegUnits(Live);

  for (unsigned Idx = N; Idx > 0; --Idx) {
    unsigned I = Idx - 1;
    MachineInstr &MI = *Insts[I];
    LiveAfter[I] = Pool.maskFromLiveRegUnits(Live);

    if (MI.isDebugInstr()) {
      // Never let debug instructions perturb Live, Occupied, or codegen.
      LiveBefore[I] = LiveAfter[I];
      Occupied[I] = LiveAfter[I];
      continue;
    }

    if (!MI.isMetaInstruction() && !MI.isCFIInstruction() &&
        !MI.isEHLabel() && !MI.isPosition() && !MI.isTransient()) {
      const bool IsPredOrOpaque =
          isPredicatedRegWrite(MI) || MI.isBundle() || MI.isInlineAsm();
      if (!IsPredOrOpaque) {
        for (const MachineOperand &MO : MI.operands()) {
          if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical())
            Live.removeReg(MO.getReg().asMCReg());
          else if (MO.isRegMask())
            Live.removeRegsNotPreserved(MO.getRegMask());
        }
      }
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical())
          Live.addReg(MO.getReg().asMCReg());
      }
    }

    LiveBefore[I] = Pool.maskFromLiveRegUnits(Live);

    PoolMask Occ = LiveBefore[I];
    Occ |= LiveAfter[I];
    if (!MI.isKill()) {
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.getReg().isPhysical()) {
          if (auto It = Pool.RegToIdx.find(MO.getReg().asMCReg());
              It != Pool.RegToIdx.end())
            Occ.set(It->second);
        } else if (MO.isRegMask()) {
          for (unsigned K = 0; K < PoolSize; ++K) {
            if (MO.clobbersPhysReg(Pool.Regs[K]))
              Occ.set(K);
          }
        }
      }
    }
    Occupied[I] = Occ;
  }
}

void MBBScratchRenamer::buildLocalRanges() {
  const unsigned N = static_cast<unsigned>(Insts.size());
  const unsigned PoolSize = static_cast<unsigned>(Pool.Regs.size());

  InstRegion.assign(N, 0);
  SmallVector<int, 32> ActiveRange(PoolSize, -1);
  unsigned CurRegionId = 0;
  bool PrevWasFrameSetup = false;

  auto closeAllActive = [&](bool InvalidateAll, bool InvalidateLiveThrough,
                            unsigned Idx) {
    for (unsigned K = 0; K < PoolSize; ++K) {
      int RIdx = ActiveRange[K];
      if (RIdx != -1) {
        if (InvalidateAll || (InvalidateLiveThrough && LiveAfter[Idx].test(K)))
          Ranges[RIdx].Renamable = false;
        ActiveRange[K] = -1;
      }
    }
  };

  auto restrictAllowedByOp = [&](ScratchLiveRange &R, const MachineInstr &MI,
                                 unsigned OpIdx) {
    const TargetRegisterClass *RC = TII.getRegClass(MI.getDesc(), OpIdx);
    if (!RC) {
      R.Renamable = false;
      return;
    }
    R.AllowedMask &= Pool.maskForRegClass(*RC);
    if (!R.AllowedMask.any())
      R.Renamable = false;
  };

  for (unsigned I = 0; I < N; ++I) {
    MachineInstr &MI = *Insts[I];

    // Match IA64VLIWBundlerScheduler's FrameSetup region split.
    if (!MI.isDebugInstr() && !MI.isMetaInstruction() &&
        !MI.isCFIInstruction() && !MI.isEHLabel() && !MI.isPosition() &&
        !MI.isTransient()) {
      bool CurIsFrameSetup = MI.getFlag(MachineInstr::FrameSetup);
      if (I > 0 && PrevWasFrameSetup != CurIsFrameSetup)
        ++CurRegionId;
      PrevWasFrameSetup = CurIsFrameSetup;
    }

    InstRegion[I] = CurRegionId;

    if (isHardScratchBarrier(MI)) {
      closeAllActive(/*InvalidateAll=*/true, /*InvalidateLiveThrough=*/true, I);
      ++CurRegionId;
      continue;
    }

    if (MI.isDebugInstr()) {
      // Attach debug uses to the active range without extending EndIdx so
      // debug metadata never alters codegen or register selection (-g
      // invariance).
      for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
        const MachineOperand &MO = MI.getOperand(OpIdx);
        if (!MO.isReg() || !MO.isUse() || !MO.getReg().isPhysical())
          continue;
        if (auto It = Pool.RegToIdx.find(MO.getReg().asMCReg());
            It != Pool.RegToIdx.end()) {
          int RIdx = ActiveRange[It->second];
          if (RIdx != -1)
            Ranges[RIdx].DebugOps.push_back({I, OpIdx});
        }
      }
      continue;
    }

    if (MI.isKill()) {
      // Stale TargetOpcode::KILL metas are erased when fixupKillsPredicatedSafe
      // recomputes exact kill flags after any rename in MBB.
      continue;
    }

    if (MI.isImplicitDef()) {
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
          continue;
        if (auto It = Pool.RegToIdx.find(MO.getReg().asMCReg());
            It != Pool.RegToIdx.end()) {
          unsigned K = It->second;
          if (ActiveRange[K] != -1 && LiveBefore[I].test(K))
            Ranges[ActiveRange[K]].Renamable = false;
          ActiveRange[K] = -1;
        }
      }
      continue;
    }

    if (MI.isMetaInstruction() || MI.isCFIInstruction() || MI.isTransient()) {
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.getReg().isPhysical())
          continue;
        if (auto It = Pool.RegToIdx.find(MO.getReg().asMCReg());
            It != Pool.RegToIdx.end()) {
          if (ActiveRange[It->second] != -1)
            Ranges[ActiveRange[It->second]].Renamable = false;
        }
      }
      continue;
    }

    const uint64_t TS = MI.getDesc().TSFlags;
    const IA64::ALATKind AK = IA64::getALATKind(TS);
    const IA64::CheckKind CK = IA64::getCheckKind(TS);
    const bool IsALATRegIndexed =
        (AK == IA64::ALAT_Alloc || AK == IA64::ALAT_CheckClear ||
         AK == IA64::ALAT_CheckNC || AK == IA64::ALAT_InvalEntry);
    const bool IsCheckOp =
        (CK != IA64::Check_None) || isChkSPseudoOpc(MI.getOpcode());
    const bool IsLdfpOp = IA64::isLdfp(TS);
    const bool IsPredOp = isPredicatedRegWrite(MI);
    const bool IsFrameOp = isFrameUnwindInstr(MI);
    const bool IsCallOrRet = MI.isCall() || MI.isReturn();

    PoolMask TiedUndefDefMask;

    // 1. Process USE operands first so self-redefining instructions such as
    //    `add r14 = r14, r15` attach the read to the prior live range before
    //    opening a fresh live range for the destination.
    for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.isUse() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      auto It = Pool.RegToIdx.find(Reg);
      if (It == Pool.RegToIdx.end())
        continue;
      unsigned K = It->second;
      int RIdx = ActiveRange[K];

      if (MO.isUndef()) {
        if (MI.isRegTiedToDefOperand(OpIdx)) {
          TiedUndefDefMask.set(K);
          if (RIdx != -1)
            Ranges[RIdx].Renamable = false;
        }
        continue;
      }

      if (RIdx == -1)
        continue;

      ScratchLiveRange &R = Ranges[RIdx];
      const bool UseFramePinned =
          IsFrameOp && (Pool.IsFP || !isRenamableFrameAddrOp(MI, OpIdx));
      if (UseFramePinned || IsCheckOp ||
          (IsALATRegIndexed && AK != IA64::ALAT_Alloc)) {
        R.Renamable = false;
        continue;
      }

      if (MO.isImplicit()) {
        // Allow only IfConverter's preservation implicit-use paired with a
        // predicated explicit def of the same register; pin all fixed ABI/arch
        // implicit uses (e.g. br.ret r8, __chkstk r26, ld.c implicit rD).
        if (IsPredOp && !IsCallOrRet && hasExplicitDefOf(MI, Reg)) {
          R.UseOps.push_back({I, OpIdx});
          R.EndIdx = I;
        } else {
          R.Renamable = false;
        }
        continue;
      }

      restrictAllowedByOp(R, MI, OpIdx);
      R.UseOps.push_back({I, OpIdx});
      R.EndIdx = I;
      R.HasUse = true;
    }

    // 2. Process DEF operands second.
    for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      auto It = Pool.RegToIdx.find(Reg);
      if (It == Pool.RegToIdx.end())
        continue;
      unsigned K = It->second;

      unsigned TiedUseIdx = 0;
      const bool IsTiedToUse = MI.isRegTiedToUseOperand(OpIdx, &TiedUseIdx);
      const bool DefFramePinned =
          IsFrameOp && (Pool.IsFP || !isRenamableFrameAddrOp(MI, OpIdx));
      const bool DefPinned = MO.isImplicit() || DefFramePinned || IsCallOrRet ||
                             IsALATRegIndexed || IsCheckOp || IsLdfpOp ||
                             TiedUndefDefMask.test(K) || MI.isTerminator();

      if (IsTiedToUse) {
        int RIdx = ActiveRange[K];
        if (RIdx != -1) {
          ScratchLiveRange &R = Ranges[RIdx];
          if (DefPinned || MI.getOperand(TiedUseIdx).getReg() != MO.getReg()) {
            R.Renamable = false;
            ActiveRange[K] = -1;
          } else {
            restrictAllowedByOp(R, MI, OpIdx);
            R.DefOps.push_back({I, OpIdx});
            R.EndIdx = I;
          }
        }
        continue;
      }

      if (IsPredOp) {
        int RIdx = ActiveRange[K];
        if (RIdx != -1) {
          if (!LiveBefore[I].test(K) && !MI.readsRegister(Reg, &TRI)) {
            // Prior range died before this predicated write; keep it short and
            // independent rather than merging it with an unrelated write.
            ActiveRange[K] = -1;
          } else if (DefPinned) {
            Ranges[RIdx].Renamable = false;
            ActiveRange[K] = -1;
          } else {
            ScratchLiveRange &R = Ranges[RIdx];
            restrictAllowedByOp(R, MI, OpIdx);
            R.DefOps.push_back({I, OpIdx});
            // Keep any paired `implicit undef $Reg` synchronized with the
            // merged predicated explicit def.
            for (unsigned ImpIdx = 0, ImpEnd = MI.getNumOperands();
                 ImpIdx < ImpEnd; ++ImpIdx) {
              const MachineOperand &ImpMO = MI.getOperand(ImpIdx);
              if (ImpMO.isReg() && ImpMO.isUse() && ImpMO.isImplicit() &&
                  ImpMO.isUndef() && ImpMO.getReg() == MO.getReg())
                R.UseOps.push_back({I, ImpIdx});
            }
            R.EndIdx = I;
          }
        }
        continue;
      }

      // Unconditional untied def terminates any prior range on K.
      ActiveRange[K] = -1;
      if (DefPinned || MO.isDead())
        continue;

      ScratchLiveRange NewR;
      NewR.OrigPoolIdx = K;
      NewR.AssignedPoolIdx = K;
      NewR.StartIdx = I;
      NewR.EndIdx = I;
      NewR.RegionId = CurRegionId;
      NewR.Renamable = true;
      NewR.AllowedMask = PoolMask::allBits(PoolSize);
      restrictAllowedByOp(NewR, MI, OpIdx);
      NewR.DefOps.push_back({I, OpIdx});

      int NewIdx = static_cast<int>(Ranges.size());
      Ranges.push_back(std::move(NewR));
      ActiveRange[K] = NewIdx;
    }

    // 3. Process RegMask clobbers and call boundaries.
    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isRegMask())
        continue;
      for (unsigned K = 0; K < PoolSize; ++K) {
        if (MO.clobbersPhysReg(Pool.Regs[K]) && ActiveRange[K] != -1) {
          if (LiveAfter[I].test(K))
            Ranges[ActiveRange[K]].Renamable = false;
          ActiveRange[K] = -1;
        }
      }
    }

    if (MI.isCall()) {
      closeAllActive(/*InvalidateAll=*/false, /*InvalidateLiveThrough=*/true,
                     I);
      ++CurRegionId;
    }
  }

  NumRegions = CurRegionId + 1;

  // 4. Reject active ranges that escape as MBB live-outs or have no real uses.
  for (unsigned K = 0; K < PoolSize; ++K) {
    int RIdx = ActiveRange[K];
    if (RIdx != -1 && LiveOutMask.test(K))
      Ranges[RIdx].Renamable = false;
  }

  for (ScratchLiveRange &R : Ranges) {
    if (!R.HasUse || R.DefOps.empty() || !R.AllowedMask.any())
      R.Renamable = false;
  }
}

bool MBBScratchRenamer::assignAndRewrite() {
  const unsigned N = static_cast<unsigned>(Insts.size());
  const unsigned PoolSize = static_cast<unsigned>(Pool.Regs.size());

  // Precompute per-region aggregate register usage and unrenamable registers
  // (e.g. live-out / return-value / ALAT-pinned ranges) so earlier renamable
  // chains also clear the path for later unrenamable defs on the same reg.
  SmallVector<PoolMask, 8> UsedAnywhere(NumRegions);
  SmallVector<PoolMask, 8> UnrenamableInRegion(NumRegions);
  for (unsigned I = 0; I < N; ++I) {
    unsigned RId = InstRegion[I];
    const MachineInstr &MI = *Insts[I];
    if (MI.isDebugInstr())
      continue;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.getReg().isPhysical()) {
        if (auto It = Pool.RegToIdx.find(MO.getReg().asMCReg());
            It != Pool.RegToIdx.end())
          UsedAnywhere[RId].set(It->second);
      }
    }
  }
  for (const ScratchLiveRange &R : Ranges) {
    if (!R.Renamable)
      UnrenamableInRegion[R.RegionId].set(R.OrigPoolIdx);
  }

  bool Changed = false;
  unsigned CurRegionId = ~0U;
  unsigned CurInst = 0;
  unsigned RoundRobinCursor = 0;
  SmallVector<int, 32> LastTouched(PoolSize, -1);

  auto recordInstTouches = [&](unsigned Idx) {
    const MachineInstr &MI = *Insts[Idx];
    if (MI.isDebugInstr())
      return;
    for (const MachineOperand &MO : MI.operands()) {
      if (!MO.isReg() || !MO.getReg().isPhysical())
        continue;
      if (auto It = Pool.RegToIdx.find(MO.getReg().asMCReg());
          It != Pool.RegToIdx.end())
        LastTouched[It->second] =
            std::max(LastTouched[It->second], static_cast<int>(Idx));
    }
  };

  for (ScratchLiveRange &R : Ranges) {
    if (R.RegionId != CurRegionId) {
      CurRegionId = R.RegionId;
      std::fill(LastTouched.begin(), LastTouched.end(), -1);
      RoundRobinCursor = 0;
      while (CurInst < N && InstRegion[CurInst] < CurRegionId)
        ++CurInst;
    }

    while (CurInst < R.StartIdx && InstRegion[CurInst] == CurRegionId) {
      recordInstTouches(CurInst);
      ++CurInst;
    }

    int OrigLastTouch = LastTouched[R.OrigPoolIdx];
    // Include same-instruction reads of OrigReg (e.g. `add r14 = r14, r15`) as
    // a WAR conflict at StartIdx so the output can break away from the input.
    const MachineInstr &DefMI = *Insts[R.StartIdx];
    for (const MachineOperand &MO : DefMI.operands()) {
      if (MO.isReg() && MO.isUse() && !MO.isUndef() &&
          MO.getReg() == Register(Pool.Regs[R.OrigPoolIdx])) {
        OrigLastTouch = std::max(OrigLastTouch, static_cast<int>(R.StartIdx));
        break;
      }
    }

    if (!R.Renamable) {
      LastTouched[R.OrigPoolIdx] =
          std::max(LastTouched[R.OrigPoolIdx], static_cast<int>(R.EndIdx));
      continue;
    }

    const bool NeedsRename =
        (OrigLastTouch >= 0) ||
        UnrenamableInRegion[CurRegionId].test(R.OrigPoolIdx);
    if (!NeedsRename) {
      LastTouched[R.OrigPoolIdx] =
          std::max(LastTouched[R.OrigPoolIdx], static_cast<int>(R.EndIdx));
      continue;
    }

    PoolMask Blocked;
    for (unsigned I = R.StartIdx; I <= R.EndIdx; ++I)
      Blocked |= Occupied[I];

    // 3-tier LRU / round-robin selection:
    //   Tier 1: Never touched earlier AND unused anywhere in this region
    //           (zero backward or forward WAR/WAW edges).
    //   Tier 2: Never touched earlier in this region (zero backward WAR/WAW).
    //   Tier 3: Least-recently-touched register strictly older than OrigReg.
    int Tier1Cand = -1;
    int Tier2Cand = -1;
    int Tier3Cand = -1;
    int Tier3BestTouch = (OrigLastTouch >= 0) ? OrigLastTouch
                                              : static_cast<int>(N);

    for (unsigned Step = 0; Step < PoolSize; ++Step) {
      unsigned Cand = (RoundRobinCursor + Step) % PoolSize;
      if (Cand == R.OrigPoolIdx)
        continue;
      if (Blocked.test(Cand) || !R.AllowedMask.test(Cand))
        continue;
      if (LastTouched[Cand] < 0) {
        if (!UsedAnywhere[CurRegionId].test(Cand)) {
          Tier1Cand = static_cast<int>(Cand);
          break;
        }
        if (Tier2Cand == -1)
          Tier2Cand = static_cast<int>(Cand);
      } else if (LastTouched[Cand] < Tier3BestTouch) {
        Tier3BestTouch = LastTouched[Cand];
        Tier3Cand = static_cast<int>(Cand);
      }
    }

    int Chosen = (Tier1Cand != -1)
                     ? Tier1Cand
                     : ((Tier2Cand != -1) ? Tier2Cand : Tier3Cand);
    if (Chosen == -1) {
      LastTouched[R.OrigPoolIdx] =
          std::max(LastTouched[R.OrigPoolIdx], static_cast<int>(R.EndIdx));
      continue;
    }

    unsigned NewPoolIdx = static_cast<unsigned>(Chosen);
    MCRegister NewReg = Pool.Regs[NewPoolIdx];
    R.AssignedPoolIdx = NewPoolIdx;
    RoundRobinCursor = (NewPoolIdx + 1) % PoolSize;
    LastTouched[NewPoolIdx] =
        std::max(LastTouched[NewPoolIdx], static_cast<int>(R.EndIdx));
    UsedAnywhere[CurRegionId].set(NewPoolIdx);

    // Reserve NewPoolIdx across [StartIdx .. EndIdx] (keeping OrigPoolIdx
    // conservatively occupied to avoid introducing endpoint hazards).
    for (unsigned I = R.StartIdx; I <= R.EndIdx; ++I)
      Occupied[I].set(NewPoolIdx);

    for (auto [InstIdx, OpIdx] : R.DefOps)
      Insts[InstIdx]->getOperand(OpIdx).setReg(NewReg);
    for (auto [InstIdx, OpIdx] : R.UseOps)
      Insts[InstIdx]->getOperand(OpIdx).setReg(NewReg);

    // Update attached debug uses without perturbing real codegen: rewrite to
    // NewReg if NewReg remains unmodified up to DbgIdx, otherwise undef.
    for (auto [DbgIdx, OpIdx] : R.DebugOps) {
      bool Clobbered = false;
      for (unsigned J = R.EndIdx + 1; J <= DbgIdx; ++J) {
        if (Occupied[J].test(NewPoolIdx)) {
          Clobbered = true;
          break;
        }
      }
      if (!Clobbered)
        Insts[DbgIdx]->getOperand(OpIdx).setReg(NewReg);
      else
        Insts[DbgIdx]->setDebugValueUndef();
    }

    // Invalidate any unrelated DBG_VALUE at/after R.StartIdx that referenced
    // NewReg while NewReg was dead in real code (before a real def of NewReg).
    for (unsigned J = R.StartIdx + 1; J < N; ++J) {
      MachineInstr &LaterMI = *Insts[J];
      if (LaterMI.isDebugInstr()) {
        if (LaterMI.isDebugValue()) {
          bool RefsNew = false;
          for (const MachineOperand &MO : LaterMI.operands()) {
            if (MO.isReg() && MO.isUse() && MO.getReg() == Register(NewReg)) {
              RefsNew = true;
              break;
            }
          }
          if (RefsNew) {
            bool AttachedToR = false;
            for (auto [DbgIdx, OpIdx] : R.DebugOps) {
              (void)OpIdx;
              if (DbgIdx == J) {
                AttachedToR = true;
                break;
              }
            }
            if (!AttachedToR)
              LaterMI.setDebugValueUndef();
          }
        }
        continue;
      }
      if (LaterMI.definesRegister(NewReg, &TRI))
        break;
    }

    if (Pool.IsFP)
      ++NumFRRangesRenamed;
    else
      ++NumGRRangesRenamed;
    Changed = true;
  }

  return Changed;
}

bool MBBScratchRenamer::run() {
  for (MachineInstr &MI : MBB)
    Insts.push_back(&MI);
  if (Insts.size() < 2)
    return false;

  computeBackwardLiveness();
  buildLocalRanges();
  if (Ranges.empty())
    return false;

  return assignAndRewrite();
}

static ScratchPool buildGRScratchPool(const MachineRegisterInfo &MRI) {
  ScratchPool Pool;
  Pool.IsFP = false;
  // Prefer pure volatile static scratches r18..r31 first to pull chains off
  // RAGreedy's low r14..r17 hot spot, followed by r14..r17, ABI return
  // scratches r8..r11, and GR0_3 scratches r2..r3.
  for (unsigned Reg = IA64::R18; Reg <= IA64::R31; ++Reg)
    Pool.addIfUnreserved(Reg, MRI);
  for (unsigned Reg = IA64::R14; Reg <= IA64::R17; ++Reg)
    Pool.addIfUnreserved(Reg, MRI);
  for (unsigned Reg = IA64::R8; Reg <= IA64::R11; ++Reg)
    Pool.addIfUnreserved(Reg, MRI);
  Pool.addIfUnreserved(IA64::R2, MRI);
  Pool.addIfUnreserved(IA64::R3, MRI);
  return Pool;
}

static ScratchPool buildFRScratchPool(const MachineRegisterInfo &MRI,
                                      bool AllowHighFRs) {
  ScratchPool Pool;
  Pool.IsFP = true;
  // Prefer low volatile FRs f6..f15 first in pool order so small integer
  // multiply regions stay in f6..f15 without touching high FRs (f32..f127)
  // and triggering lazy PSR.dfh context-switch traps; spill smoothly into
  // f32..f127 once all 10 low volatile FRs have been used in the region.
  for (unsigned Reg = IA64::F6; Reg <= IA64::F15; ++Reg)
    Pool.addIfUnreserved(Reg, MRI);
  if (AllowHighFRs) {
    for (unsigned Reg = IA64::F32; Reg <= IA64::F127; ++Reg)
      Pool.addIfUnreserved(Reg, MRI);
  }
  return Pool;
}

} // end anonymous namespace

bool llvm::canRenameIA64HighFRs(const MachineFunction &MF,
                                const IA64Subtarget &STI) {
  if (STI.reserveF32F127())
    return false;
  if (const auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
      IA64MFI && IA64MFI->getHasRotatingSWP())
    return false;
  for (const MachineBasicBlock &MBB : MF) {
    for (const MachineInstr &MI : MBB) {
      if (IA64::isModSchedBranch(MI.getDesc().TSFlags))
        return false;
    }
  }
  return true;
}

bool llvm::renameIA64LocalScratchRegs(MachineBasicBlock &MBB,
                                      const IA64InstrInfo &TII,
                                      const TargetRegisterInfo &TRI,
                                      const MachineRegisterInfo &MRI,
                                      bool AllowHighFRs) {
  if (!EnableIA64ScratchRenamer || !MRI.tracksLiveness() || MBB.size() < 2)
    return false;

  bool Changed = false;

  ScratchPool GRPool = buildGRScratchPool(MRI);
  if (GRPool.Regs.size() >= 2) {
    MBBScratchRenamer GRRenamer(MBB, TII, TRI, GRPool);
    Changed |= GRRenamer.run();
  }

  ScratchPool FRPool = buildFRScratchPool(MRI, AllowHighFRs);
  if (FRPool.Regs.size() >= 2) {
    MBBScratchRenamer FRRenamer(MBB, TII, TRI, FRPool);
    Changed |= FRRenamer.run();
  }

  if (Changed)
    ++NumMBBsScratchRenamed;
  return Changed;
}
