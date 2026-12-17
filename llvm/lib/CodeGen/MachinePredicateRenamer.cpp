//===- MachinePredicateRenamer.cpp - Local Scratch Predicate Renamer ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Locally renames basic-block-local scratch predicate live ranges produced by
// compare instructions (via TargetInstrInfo::analyzeComparePredicate) across
// TargetInstrInfo::getScratchPredicatePool().
//
// Running immediately after IfConversion and before post-RA scheduling /
// VLIW/EPIC bundling breaks artificial WAR/WAW chains caused by repeated reuse
// of the same scratch predicate registers (e.g., p6/p7), enabling parallel
// compare co-issue and multi-way branch packing without modifying
// LiveIntervalUnion or touching live-in, live-out, call-spanning, or
// callee-saved predicates.
//
//===----------------------------------------------------------------------===//

#include "llvm/CodeGen/MachinePredicateRenamer.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/InitializePasses.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include <algorithm>
#include <cstdint>
#include <utility>

using namespace llvm;

#define DEBUG_TYPE "machine-predicate-renamer"

STATISTIC(NumPredRangesRenamed,
          "Number of local scratch predicate live ranges renamed");
STATISTIC(NumPredMBBsModified,
          "Number of basic blocks modified by MachinePredicateRenamer");

static cl::opt<bool> EnableMachinePredicateRenamer(
    "enable-machine-predicate-renamer", cl::init(true), cl::Hidden,
    cl::desc("Enable local scratch predicate renaming to break WAR/WAW chains"));

namespace {

/// Represents a single basic-block-local predicate live range (including any
/// parallel-compare accumulation chain targeting the same predicate register).
struct PredLiveRange {
  unsigned OrigPoolIdx = 0;
  unsigned AssignedPoolIdx = 0;
  unsigned StartIdx = 0;
  unsigned EndIdx = 0;
  unsigned RegionId = 0;
  bool Renamable = true;
  bool HasUse = false;
  uint64_t ForbiddenMask = 0;
  SmallVector<std::pair<unsigned, unsigned>, 4> DefOps;
  SmallVector<std::pair<unsigned, unsigned>, 8> UseOps;
  SmallVector<unsigned, 4> MustDifferFrom;
};

struct ScratchPoolInfo {
  SmallVector<MCRegister, 16> Regs;
  DenseMap<MCRegister, unsigned> RegToIdx;

  uint64_t maskFromLivePhysRegs(const LivePhysRegs &Live,
                                const TargetRegisterInfo &TRI) const {
    uint64_t Mask = 0;
    for (unsigned K = 0, E = Regs.size(); K < E; ++K) {
      if (Live.contains(Regs[K])) {
        Mask |= (1ULL << K);
        continue;
      }
      for (MCRegAliasIterator A(Regs[K], &TRI, false); A.isValid(); ++A) {
        if (Live.contains(*A)) {
          Mask |= (1ULL << K);
          break;
        }
      }
    }
    return Mask;
  }

  uint64_t overlappingPoolMask(MCRegister Reg,
                               const TargetRegisterInfo &TRI) const {
    if (auto It = RegToIdx.find(Reg); It != RegToIdx.end())
      return 1ULL << It->second;
    uint64_t Mask = 0;
    for (unsigned K = 0, E = Regs.size(); K < E; ++K) {
      if (TRI.regsOverlap(Reg, Regs[K]))
        Mask |= (1ULL << K);
    }
    return Mask;
  }
};

class MBBPredicateRenamer {
  MachineBasicBlock &MBB;
  const TargetInstrInfo &TII;
  const TargetRegisterInfo &TRI;
  const ScratchPoolInfo &Pool;

  SmallVector<MachineInstr *, 64> Insts;
  SmallVector<uint64_t, 64> LiveBefore;
  SmallVector<uint64_t, 64> LiveAfter;
  SmallVector<uint64_t, 64> Occupied;
  SmallVector<PredLiveRange, 32> Ranges;
  uint64_t LiveOutMask = 0;

  void computeBackwardLiveness();
  void buildLocalRanges();
  bool assignAndRewrite();

public:
  MBBPredicateRenamer(MachineBasicBlock &MBB, const TargetInstrInfo &TII,
                      const TargetRegisterInfo &TRI,
                      const ScratchPoolInfo &Pool)
      : MBB(MBB), TII(TII), TRI(TRI), Pool(Pool) {}

  bool run();
};

void MBBPredicateRenamer::computeBackwardLiveness() {
  const unsigned N = Insts.size();
  LiveBefore.assign(N, 0);
  LiveAfter.assign(N, 0);
  Occupied.assign(N, 0);

  LivePhysRegs Live(TRI);
  Live.addLiveOuts(MBB);
  LiveOutMask = Pool.maskFromLivePhysRegs(Live, TRI);

  for (unsigned Idx = N; Idx > 0; --Idx) {
    unsigned I = Idx - 1;
    MachineInstr &MI = *Insts[I];
    LiveAfter[I] = Pool.maskFromLivePhysRegs(Live, TRI);
    if (MI.isDebugInstr()) {
      // Keep any pool predicate referenced by a debug instruction live
      // backwards to its definition (or block entry) so an earlier rename
      // cannot clobber debug metadata for a live-in predicate.
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.isUse() && MO.getReg().isPhysical() &&
            Pool.RegToIdx.contains(MO.getReg().asMCReg()))
          Live.addReg(MO.getReg().asMCReg());
      }
    } else {
      Live.stepBackward(MI);
      // Accumulating compares (parallel and/or, or predicated normal compares)
      // conditionally preserve their destination predicate(s); keep them live
      // backwards even if the target omitted an explicit implicit-use operand.
      using Kind = TargetInstrInfo::PredicateDefKind;
      TargetInstrInfo::PredicateDefInfo Info = TII.analyzeComparePredicate(MI);
      bool IsAccumulating =
          Info.Kind == Kind::ParallelAnd || Info.Kind == Kind::ParallelOr ||
          Info.Kind == Kind::ParallelOrAndCm ||
          (Info.Kind == Kind::Normal && Info.QualPred.isValid());
      if (IsAccumulating) {
        if (Info.TruePred.isValid() && Info.TruePred.isPhysical())
          Live.addReg(Info.TruePred.asMCReg());
        if (Info.FalsePred.isValid() && Info.FalsePred.isPhysical())
          Live.addReg(Info.FalsePred.asMCReg());
      }
    }
    LiveBefore[I] = Pool.maskFromLivePhysRegs(Live, TRI);

    uint64_t InstMask = LiveBefore[I] | LiveAfter[I];
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.getReg().isPhysical())
        InstMask |= Pool.overlappingPoolMask(MO.getReg().asMCReg(), TRI);
    }
    Occupied[I] = InstMask;
  }
}

void MBBPredicateRenamer::buildLocalRanges() {
  using Kind = TargetInstrInfo::PredicateDefKind;
  const unsigned N = Insts.size();
  const unsigned PoolSize = Pool.Regs.size();

  SmallVector<int, 16> ActiveRange(PoolSize, -1);
  unsigned CurRegionId = 0;

  auto closeAllActive = [&](bool InvalidateAll, bool InvalidateLiveThrough,
                            unsigned Idx) {
    for (unsigned K = 0; K < PoolSize; ++K) {
      int RIdx = ActiveRange[K];
      if (RIdx != -1) {
        if (InvalidateAll ||
            (InvalidateLiveThrough && (LiveAfter[Idx] & (1ULL << K))))
          Ranges[RIdx].Renamable = false;
        ActiveRange[K] = -1;
      }
    }
  };

  auto markOverlappingUnrenamable = [&](uint64_t Mask, bool Close) {
    while (Mask) {
      unsigned K = llvm::countr_zero(Mask);
      Mask &= (Mask - 1);
      if (ActiveRange[K] != -1) {
        Ranges[ActiveRange[K]].Renamable = false;
        if (Close)
          ActiveRange[K] = -1;
      }
    }
  };

  for (unsigned I = 0; I < N; ++I) {
    MachineInstr &MI = *Insts[I];

    // Debug instructions referencing a scratch predicate pin its live range
    // so debug metadata is never left stale.
    if (MI.isDebugInstr()) {
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.getReg().isPhysical()) {
          uint64_t M = Pool.overlappingPoolMask(MO.getReg().asMCReg(), TRI);
          markOverlappingUnrenamable(M, /*Close=*/false);
        }
      }
      continue;
    }

    // Hard predicate barriers (inline asm, whole-PR reads/writes, bundles,
    // rotating predicate branches, unmodeled side effects) may read or clobber
    // any currently active scratch predicate invisibly (e.g. mov r = pr).
    // Unconditionally pin all active ranges and start a new region.
    if (MI.isInlineAsm() || MI.isBundle() || TII.isPredicateBarrier(MI)) {
      closeAllActive(/*InvalidateAll=*/true, /*InvalidateLiveThrough=*/true, I);
      ++CurRegionId;
      continue;
    }

    // 1. Process all USE operands first so self-redefining compares such as
    //    `(p6) cmp.eq.unc p6, p7 = ...` attach the use to the prior live range
    //    before opening a new live range for the destination.
    for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.isUse() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      auto It = Pool.RegToIdx.find(Reg);
      if (It != Pool.RegToIdx.end()) {
        unsigned K = It->second;
        int RIdx = ActiveRange[K];
        if (RIdx != -1) {
          PredLiveRange &R = Ranges[RIdx];
          // Calls may only read a scratch predicate as their explicit
          // qualifying predicate (never as an ABI implicit argument).
          if (MI.isCall() && MO.isImplicit()) {
            R.Renamable = false;
          } else {
            R.UseOps.push_back({I, OpIdx});
            R.EndIdx = I;
            R.HasUse = true;
          }
        }
      } else {
        uint64_t AliasMask = Pool.overlappingPoolMask(Reg, TRI);
        if (AliasMask)
          markOverlappingUnrenamable(AliasMask, /*Close=*/false);
      }
    }

    // 2. Analyze predicate-defining compare instructions.
    TargetInstrInfo::PredicateDefInfo CmpInfo = TII.analyzeComparePredicate(MI);
    const bool IsCompareDef = (CmpInfo.Kind != Kind::None);

    // Determine whether this compare fully overwrites its destination
    // predicate(s) (starting a new live range) or conditionally/parallelly
    // updates them (continuing an existing live range).
    const bool IsFullOverwrite =
        IsCompareDef &&
        (CmpInfo.Kind == Kind::Unconditional ||
         (CmpInfo.Kind == Kind::Normal && !CmpInfo.QualPred.isValid()));
    const bool IsAccumulatingCmp =
        IsCompareDef &&
        (CmpInfo.Kind == Kind::ParallelAnd ||
         CmpInfo.Kind == Kind::ParallelOr ||
         CmpInfo.Kind == Kind::ParallelOrAndCm ||
         (CmpInfo.Kind == Kind::Normal && CmpInfo.QualPred.isValid()));

    if (IsCompareDef && !MI.isCall() && !MI.isTerminator()) {
      // Collect all physical def operands targeting the scratch pool.
      SmallVector<std::pair<unsigned, unsigned>, 2> CmpPoolDefs; // (PoolIdx, OpIdx)
      uint64_t AllDefPoolMask = 0;
      bool HasUnexpectedDef = false;

      for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
        const MachineOperand &MO = MI.getOperand(OpIdx);
        if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
          continue;
        MCRegister Reg = MO.getReg().asMCReg();
        auto It = Pool.RegToIdx.find(Reg);
        if (It == Pool.RegToIdx.end()) {
          uint64_t AliasMask = Pool.overlappingPoolMask(Reg, TRI);
          if (AliasMask) {
            markOverlappingUnrenamable(AliasMask, /*Close=*/true);
            HasUnexpectedDef = true;
          }
          continue;
        }
        if (MO.isImplicit() ||
            (Register(Reg) != CmpInfo.TruePred &&
             Register(Reg) != CmpInfo.FalsePred)) {
          HasUnexpectedDef = true;
          if (ActiveRange[It->second] != -1) {
            Ranges[ActiveRange[It->second]].Renamable = false;
            ActiveRange[It->second] = -1;
          }
          continue;
        }
        CmpPoolDefs.push_back({It->second, OpIdx});
        AllDefPoolMask |= (1ULL << It->second);
      }

      SmallVector<int, 2> TouchedRanges;
      for (auto [K, OpIdx] : CmpPoolDefs) {
        if (IsFullOverwrite) {
          if (ActiveRange[K] != -1 && (LiveBefore[I] & (1ULL << K)) &&
              !MI.readsRegister(Pool.Regs[K], &TRI))
            Ranges[ActiveRange[K]].Renamable = false;
          PredLiveRange NewR;
          NewR.OrigPoolIdx = K;
          NewR.AssignedPoolIdx = K;
          NewR.StartIdx = I;
          NewR.EndIdx = I;
          NewR.RegionId = CurRegionId;
          NewR.Renamable = !HasUnexpectedDef;
          NewR.DefOps.push_back({I, OpIdx});
          // Forbid colliding with any sibling destination on this compare
          // (including dead sibling outputs not present in LiveAfter).
          NewR.ForbiddenMask |= (AllDefPoolMask & ~(1ULL << K));
          int NewIdx = static_cast<int>(Ranges.size());
          Ranges.push_back(std::move(NewR));
          ActiveRange[K] = NewIdx;
          TouchedRanges.push_back(NewIdx);
        } else if (IsAccumulatingCmp) {
          int RIdx = ActiveRange[K];
          if (RIdx != -1) {
            PredLiveRange &R = Ranges[RIdx];
            R.DefOps.push_back({I, OpIdx});
            R.EndIdx = I;
            R.ForbiddenMask |= (AllDefPoolMask & ~(1ULL << K));
            if (HasUnexpectedDef)
              R.Renamable = false;
            TouchedRanges.push_back(RIdx);
          } else {
            // Upward-exposed accumulating compare chain (initialized in a
            // predecessor block): leave untouched.
            TouchedRanges.push_back(-1);
          }
        }
      }

      // Enforce distinct physical registers for paired compare destinations
      // (e.g. IA-64 architectural requirement p1 != p2).
      if (TouchedRanges.size() == 2 && TouchedRanges[0] != -1 &&
          TouchedRanges[1] != -1 && TouchedRanges[0] != TouchedRanges[1]) {
        unsigned R0 = static_cast<unsigned>(TouchedRanges[0]);
        unsigned R1 = static_cast<unsigned>(TouchedRanges[1]);
        if (!llvm::is_contained(Ranges[R0].MustDifferFrom, R1))
          Ranges[R0].MustDifferFrom.push_back(R1);
        if (!llvm::is_contained(Ranges[R1].MustDifferFrom, R0))
          Ranges[R1].MustDifferFrom.push_back(R0);
      }
      continue;
    }

    // 3. Non-compare defs and call regmasks close active scratch ranges.
    bool SawCallOrClobber = MI.isCall();
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.isDef() && MO.getReg().isPhysical()) {
        uint64_t M = Pool.overlappingPoolMask(MO.getReg().asMCReg(), TRI);
        while (M) {
          unsigned K = llvm::countr_zero(M);
          M &= (M - 1);
          // A non-compare instruction defining a scratch predicate (e.g.
          // frcpa or predicated partial redef) terminates any prior range.
          // If the prior range was still live into or across MI (or read by
          // MI, e.g. implicit preserved value), mark it unrenamable.
          if (ActiveRange[K] != -1 &&
              ((LiveBefore[I] & (1ULL << K)) || (LiveAfter[I] & (1ULL << K)) ||
               TII.isPredicated(MI) || MI.readsRegister(Pool.Regs[K], &TRI)))
            Ranges[ActiveRange[K]].Renamable = false;
          ActiveRange[K] = -1;
        }
      } else if (MO.isRegMask()) {
        for (unsigned K = 0; K < PoolSize; ++K) {
          if (MO.clobbersPhysReg(Pool.Regs[K])) {
            SawCallOrClobber = true;
            if (ActiveRange[K] != -1) {
              // If the range is somehow still live AFTER this regmask
              // clobber, mark it unrenamable.
              if (LiveAfter[I] & (1ULL << K))
                Ranges[ActiveRange[K]].Renamable = false;
              ActiveRange[K] = -1;
            }
          }
        }
      }
    }

    if (SawCallOrClobber) {
      // Any range still live across a call (not killed by the call) must not
      // be renamed, and the call starts a fresh scheduling region.
      closeAllActive(/*InvalidateAll=*/false, /*InvalidateLiveThrough=*/true,
                     I);
      ++CurRegionId;
    }
  }

  // 4. Reject any active range that escapes as live-out of MBB, or any range
  //    without uses.
  for (unsigned K = 0; K < PoolSize; ++K) {
    int RIdx = ActiveRange[K];
    if (RIdx != -1 && (LiveOutMask & (1ULL << K)))
      Ranges[RIdx].Renamable = false;
  }

  for (PredLiveRange &R : Ranges) {
    if (!R.HasUse || R.DefOps.empty())
      R.Renamable = false;
  }
}

bool MBBPredicateRenamer::assignAndRewrite() {
  const unsigned PoolSize = Pool.Regs.size();
  bool Changed = false;

  uint64_t SeenInRegionMask = 0;
  unsigned LastRegionId = ~0U;
  unsigned RoundRobinCursor = 0;

  for (unsigned RIdx = 0, E = Ranges.size(); RIdx < E; ++RIdx) {
    PredLiveRange &R = Ranges[RIdx];
    if (R.RegionId != LastRegionId) {
      SeenInRegionMask = 0;
      LastRegionId = R.RegionId;
    }

    if (!R.Renamable) {
      SeenInRegionMask |= (1ULL << R.OrigPoolIdx);
      continue;
    }

    // Keep the first occurrence of a scratch predicate in a region on its
    // original register to avoid unnecessary churn; rename whenever a
    // subsequent live range reuses a predicate already seen in this region.
    if ((SeenInRegionMask & (1ULL << R.OrigPoolIdx)) == 0) {
      SeenInRegionMask |= (1ULL << R.OrigPoolIdx);
      RoundRobinCursor = (R.OrigPoolIdx + 1) % PoolSize;
      continue;
    }

    // Compute aggregate interference across [R.StartIdx .. R.EndIdx].
    uint64_t Blocked = R.ForbiddenMask;
    for (unsigned I = R.StartIdx; I <= R.EndIdx; ++I)
      Blocked |= Occupied[I];
    for (unsigned OtherIdx : R.MustDifferFrom)
      Blocked |= (1ULL << Ranges[OtherIdx].AssignedPoolIdx);

    // Search round-robin for a completely non-interfering scratch predicate,
    // preferring one not yet used in this scheduling region.
    int BestFresh = -1;
    int BestReuse = -1;
    for (unsigned Step = 0; Step < PoolSize; ++Step) {
      unsigned Cand = (RoundRobinCursor + Step) % PoolSize;
      if (Cand == R.OrigPoolIdx)
        continue;
      if (Blocked & (1ULL << Cand))
        continue;
      if ((SeenInRegionMask & (1ULL << Cand)) == 0) {
        BestFresh = static_cast<int>(Cand);
        break;
      }
      if (BestReuse == -1)
        BestReuse = static_cast<int>(Cand);
    }

    int Chosen = (BestFresh != -1) ? BestFresh : BestReuse;
    if (Chosen == -1) {
      SeenInRegionMask |= (1ULL << R.OrigPoolIdx);
      continue;
    }

    unsigned NewPoolIdx = static_cast<unsigned>(Chosen);
    MCRegister NewReg = Pool.Regs[NewPoolIdx];
    R.AssignedPoolIdx = NewPoolIdx;
    RoundRobinCursor = (NewPoolIdx + 1) % PoolSize;
    SeenInRegionMask |= (1ULL << NewPoolIdx);

    // Reserve NewPoolIdx across [StartIdx .. EndIdx] so no later range
    // overlaps it (and conservatively keep OrigPoolIdx marked in Occupied to
    // avoid introducing a new WAR at endpoints).
    for (unsigned I = R.StartIdx; I <= R.EndIdx; ++I)
      Occupied[I] |= (1ULL << NewPoolIdx);

    for (auto [InstIdx, OpIdx] : R.DefOps)
      Insts[InstIdx]->getOperand(OpIdx).setReg(NewReg);
    for (auto [InstIdx, OpIdx] : R.UseOps)
      Insts[InstIdx]->getOperand(OpIdx).setReg(NewReg);

    ++NumPredRangesRenamed;
    Changed = true;
  }

  if (Changed) {
    recomputeLivenessFlags(MBB);
    ++NumPredMBBsModified;
  }
  return Changed;
}

bool MBBPredicateRenamer::run() {
  for (MachineInstr &MI : MBB)
    Insts.push_back(&MI);
  if (Insts.size() < 2)
    return false;

  computeBackwardLiveness();
  buildLocalRanges();
  if (Ranges.size() < 2)
    return false;

  return assignAndRewrite();
}

static bool runMachinePredicateRenamer(MachineFunction &MF) {
  if (!EnableMachinePredicateRenamer)
    return false;

  const MachineRegisterInfo &MRI = MF.getRegInfo();
  if (!MF.getProperties().hasNoVRegs() || !MRI.tracksLiveness())
    return false;

  const TargetSubtargetInfo &STI = MF.getSubtarget();
  const TargetInstrInfo *TII = STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  if (!TII || !TRI)
    return false;

  ArrayRef<MCPhysReg> RawPool = TII->getScratchPredicatePool();
  if (RawPool.size() < 2)
    return false;

  ScratchPoolInfo Pool;
  for (MCPhysReg R : RawPool) {
    MCRegister Reg(R);
    if (MRI.isReserved(Reg))
      continue;
    if (Pool.RegToIdx.contains(Reg))
      continue;
    if (Pool.Regs.size() >= 64)
      break;
    unsigned Idx = Pool.Regs.size();
    Pool.Regs.push_back(Reg);
    Pool.RegToIdx[Reg] = Idx;
  }

  if (Pool.Regs.size() < 2)
    return false;

  bool Changed = false;
  for (MachineBasicBlock &MBB : MF) {
    if (MBB.size() < 2)
      continue;
    MBBPredicateRenamer Renamer(MBB, *TII, *TRI, Pool);
    Changed |= Renamer.run();
  }
  return Changed;
}

class MachinePredicateRenamerLegacy : public MachineFunctionPass {
public:
  static char ID;

  MachinePredicateRenamerLegacy() : MachineFunctionPass(ID) {
    initializeMachinePredicateRenamerLegacyPass(
        *PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "Machine Predicate Renamer";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    return runMachinePredicateRenamer(MF);
  }
};

} // end anonymous namespace

char MachinePredicateRenamerLegacy::ID = 0;

char &llvm::MachinePredicateRenamerID = MachinePredicateRenamerLegacy::ID;

INITIALIZE_PASS(MachinePredicateRenamerLegacy, DEBUG_TYPE,
                "Machine Predicate Renamer", false, false)

PreservedAnalyses
MachinePredicateRenamerPass::run(MachineFunction &MF,
                                 MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runMachinePredicateRenamer(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
