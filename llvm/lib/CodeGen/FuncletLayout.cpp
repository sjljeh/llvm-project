//===-- FuncletLayout.cpp - Contiguously lay out funclets -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements basic block placement transformations which result in
// funclets being contiguous.
//
//===----------------------------------------------------------------------===//
#include "llvm/CodeGen/FuncletLayout.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/CodeGen/Analysis.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetLowering.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/CodeGen/WinEHFuncInfo.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/InitializePasses.h"
#include "llvm/MC/MCContext.h"
#include "llvm/Target/TargetMachine.h"
#include <limits>
using namespace llvm;

#define DEBUG_TYPE "funclet-layout"

/// Finalize FH4 direct destructor actions once PEI has determined exact frame
/// layout and stack realignment. Any direct action whose object slot lacks a
/// static frame index, whose function dynamically realigns the stack, or whose
/// cleanup funclet is no longer a single block falls back to the outlined
/// cleanup funclet; otherwise the now-unused cleanup funclet is removed while
/// preserving EH reachability to outer handlers.
static bool finalizeFH4DirectCleanups(MachineFunction &MF) {
  const Function &F = MF.getFunction();
  if (!F.hasPersonalityFn() || !isMSVCXXFrameHandler4(F.getPersonalityFn()))
    return false;

  WinEHFuncInfo *EHInfo = MF.getWinEHFuncInfo();
  if (!EHInfo)
    return false;

  const bool HasRealignment =
      MF.getSubtarget().getRegisterInfo()->hasStackRealignment(MF);
  const TargetFrameLowering *TFI = MF.getSubtarget().getFrameLowering();
  const bool IsRISCV64 = MF.getTarget().getTargetTriple().isRISCV64();
  SmallVector<MachineBasicBlock *, 2> DirectCleanups;
  for (CxxUnwindMapEntry &UME : EHInfo->CxxUnwindMap) {
    if (UME.Type != CxxUnwindMapEntry::ActionType::DtorWithObj &&
        UME.Type != CxxUnwindMapEntry::ActionType::DtorWithPtrToObj)
      continue;
    MachineBasicBlock *Cleanup =
        dyn_cast_if_present<MachineBasicBlock *>(UME.Cleanup);
    bool ValidDirect =
        !HasRealignment &&
        (IsRISCV64 || !MF.getFrameInfo().hasVarSizedObjects()) &&
        MF.usesWindowsUnwindInfo() &&
        UME.Object.FrameIndex != std::numeric_limits<int>::max() && Cleanup &&
        Cleanup->isEHFuncletEntry() &&
        llvm::any_of(Cleanup->terminators(),
                     [](const MachineInstr &MI) { return MI.isEHScopeReturn(); });
    if (ValidDirect) {
      Register UnusedReg;
      int64_t ObjectOffset =
          TFI->getFrameIndexReferencePreferSP(MF, UME.Object.FrameIndex,
                                              UnusedReg,
                                              /*IgnoreSPUpdates=*/true)
              .getFixed() +
          UME.ObjectOffset;
      Register ExpectedSP = MF.getSubtarget()
                                .getTargetLowering()
                                ->getStackPointerRegisterToSaveRestore();
      ValidDirect =
          UnusedReg == ExpectedSP &&
          (IsRISCV64
               ? (ObjectOffset < 0 &&
                  ObjectOffset >= std::numeric_limits<int32_t>::min())
               : (ObjectOffset >= 0 &&
                  ObjectOffset <= std::numeric_limits<uint32_t>::max()));
    }
    if (!ValidDirect) {
      UME.Type = CxxUnwindMapEntry::ActionType::Cleanup;
      UME.Action = nullptr;
      UME.Object.FrameIndex = std::numeric_limits<int>::max();
      UME.ObjectOffset = 0;
      continue;
    }
    if (!llvm::is_contained(DirectCleanups, Cleanup))
      DirectCleanups.push_back(Cleanup);
  }

  bool Changed = false;
  for (MachineBasicBlock *Cleanup : DirectCleanups) {
    bool HasFallbackRef =
        llvm::any_of(EHInfo->CxxUnwindMap, [&](const CxxUnwindMapEntry &UME) {
          return dyn_cast_if_present<MachineBasicBlock *>(UME.Cleanup) ==
                     Cleanup &&
                 UME.Type == CxxUnwindMapEntry::ActionType::Cleanup;
        });
    if (HasFallbackRef)
      continue;

    for (CxxUnwindMapEntry &UME : EHInfo->CxxUnwindMap)
      if (dyn_cast_if_present<MachineBasicBlock *>(UME.Cleanup) == Cleanup)
        UME.Cleanup = nullptr;

    SmallVector<MachineBasicBlock *, 2> Successors(Cleanup->successors());
    SmallVector<MachineBasicBlock *, 2> Predecessors(Cleanup->predecessors());
    for (MachineBasicBlock *Pred : Predecessors) {
      bool HasProbabilities = Pred->hasSuccessorProbabilities();
      auto CleanupIt = llvm::find(Pred->successors(), Cleanup);
      BranchProbability CleanupProb = Pred->getSuccProbability(CleanupIt);
      Pred->removeSuccessor(Cleanup);
      for (MachineBasicBlock *Succ : Successors) {
        auto SuccIt = llvm::find(Cleanup->successors(), Succ);
        BranchProbability Prob =
            CleanupProb * Cleanup->getSuccProbability(SuccIt);
        auto Existing = llvm::find(Pred->successors(), Succ);
        if (Existing == Pred->succ_end()) {
          if (HasProbabilities)
            Pred->addSuccessor(Succ, Prob);
          else
            Pred->addSuccessorWithoutProb(Succ);
        } else if (HasProbabilities) {
          Prob += Pred->getSuccProbability(Existing);
          Pred->setSuccProbability(Existing, Prob);
        }
      }
      if (HasProbabilities)
        Pred->normalizeSuccProbs();
    }
    while (!Cleanup->succ_empty())
      Cleanup->removeSuccessor(Cleanup->succ_begin());
    for (const MachineInstr &MI : *Cleanup)
      if (MI.shouldUpdateAdditionalCallInfo())
        MF.eraseAdditionalCallInfo(&MI);
    MF.erase(Cleanup);
    Changed = true;
  }
  if (Changed)
    EHInfo->EHScopeMembership.clear();
  return Changed;
}

/// Insert block-level async-EH EH_LABEL ranges in final layout order so that
/// MBB splitting, MachineLICM, MachineSink, BranchFolding, BlockPlacement,
/// FuncletLayout, and faulting terminators (e.g. JMP64m) all receive monotonic,
/// well-nested IP-to-state ranges before pre-emit2 passes (such as
/// X86AvoidTrailingCall) pad calls adjacent to EH_LABELs.
static bool insertAsyncEHBlockLabels(MachineFunction &MF) {
  WinEHFuncInfo *EHInfo = MF.getWinEHFuncInfo();
  const Triple &TT = MF.getTarget().getTargetTriple();
  if (!EHInfo || TT.isX86_32())
    return false;

  const Function &F = MF.getFunction();
  EHPersonality Personality =
      classifyEHPersonality(F.hasPersonalityFn() ? F.getPersonalityFn()
                                                 : nullptr);
  // Alpha Windows C++ EH (_CxxFrameHandler) tracks states in its EHContext
  // stack record (IPMapEntries == 0) rather than an IP-to-state table.
  if (TT.isAlpha() && Personality == EHPersonality::MSVC_CXX)
    return false;
  bool IsCXX = isFuncletEHPersonality(Personality) &&
               !isAsynchronousEHPersonality(Personality);

  const TargetInstrInfo *TII = MF.getSubtarget().getInstrInfo();
  int CurBaseState = -1;
  bool InCleanupFunclet = false;
  bool Changed = false;

  auto IsNonCodePseudo = [](const MachineInstr &MI) {
    return MI.isPHI() || MI.isDebugInstr() || MI.isMetaInstruction() ||
           MI.isPosition() || MI.isImplicitDef() || MI.isKill();
  };

  for (MachineBasicBlock &MBB : MF) {
    if (&MBB == &MF.front()) {
      CurBaseState = -1;
      InCleanupFunclet = false;
    } else if (MBB.isEHFuncletEntry()) {
      CurBaseState = -1;
      InCleanupFunclet = false;
      if (const BasicBlock *BB = MBB.getBasicBlock()) {
        const Instruction *FirstNonPHI = &*BB->getFirstNonPHIIt();
        if (isa<CleanupPadInst>(FirstNonPHI)) {
          InCleanupFunclet = true;
        } else if (IsCXX) {
          if (const auto *CatchPad = dyn_cast<CatchPadInst>(FirstNonPHI)) {
            if (auto It = EHInfo->FuncletBaseStateMap.find(CatchPad);
                It != EHInfo->FuncletBaseStateMap.end())
              CurBaseState = It->second;
          }
        }
      }
    }

    if (InCleanupFunclet || !MBB.hasAsyncEHState())
      continue;

    int State = MBB.getAsyncEHState();
    if (State == CurBaseState)
      continue;

    // Skip prologue instructions and non-code pseudos, stopping at any existing
    // invoke EH_LABEL so invoke ranges nest cleanly inside the block range.
    auto BeginIt = MBB.begin();
    auto EndIt = MBB.end();
    while (BeginIt != EndIt && !BeginIt->isEHLabel() &&
           (BeginIt->getFlag(MachineInstr::FrameSetup) ||
            IsNonCodePseudo(*BeginIt)))
      ++BeginIt;
    if (BeginIt == EndIt)
      continue;

    // Exclude trailing epilogue (FrameDestroy) instructions and non-faulting
    // terminators (e.g. direct JMP/JCC), while keeping faulting non-epilogue
    // terminators (e.g. memory-indirect JMP64m) inside the range.
    auto RangeEnd = MBB.getFirstTerminator();
    if (MBB.isReturnBlock()) {
      auto It = RangeEnd;
      while (It != BeginIt) {
        auto Prev = std::prev(It);
        if (!Prev->isEHLabel() &&
            (Prev->getFlag(MachineInstr::FrameDestroy) ||
             Prev->isDebugInstr() || Prev->isMetaInstruction() ||
             Prev->isImplicitDef() || Prev->isKill())) {
          It = Prev;
        } else {
          break;
        }
      }
      RangeEnd = It;
    } else {
      for (auto TermIt = RangeEnd; TermIt != EndIt; ++TermIt) {
        if (!TermIt->getFlag(MachineInstr::FrameDestroy) &&
            !TermIt->isReturn() &&
            (TermIt->mayLoadOrStore() || TermIt->mayRaiseFPException() ||
             TermIt->hasUnmodeledSideEffects()))
          RangeEnd = std::next(TermIt);
      }
    }

    bool HasRealInst = false;
    for (auto It = BeginIt; It != RangeEnd; ++It) {
      if (!It->getFlag(MachineInstr::FrameSetup) &&
          !It->getFlag(MachineInstr::FrameDestroy) && !IsNonCodePseudo(*It)) {
        HasRealInst = true;
        break;
      }
    }
    if (!HasRealInst)
      continue;

    MCSymbol *BeginLabel = MF.getContext().createTempSymbol();
    MCSymbol *EndLabel = MF.getContext().createTempSymbol();
    EHInfo->addIPToStateRange(State, BeginLabel, EndLabel);
    BuildMI(MBB, BeginIt, DebugLoc(), TII->get(TargetOpcode::EH_LABEL))
        .addSym(BeginLabel);
    BuildMI(MBB, RangeEnd, DebugLoc(), TII->get(TargetOpcode::EH_LABEL))
        .addSym(EndLabel);
    Changed = true;
  }
  return Changed;
}

static bool runFuncletLayout(MachineFunction &F) {
  bool Changed = finalizeFH4DirectCleanups(F);

  // Even though this gets information from getEHScopeMembership(), this pass is
  // only necessary for funclet-based EH personalities, in which these EH scopes
  // are outlined at the end.
  DenseMap<const MachineBasicBlock *, int> FuncletMembership =
      getEHScopeMembership(F);
  if (!FuncletMembership.empty()) {
    DenseMap<MachineBasicBlock *, MachineBasicBlock *> PrevLayoutSucc;
    for (auto It = F.begin(), End = F.end(); It != End; ++It) {
      auto NextIt = std::next(It);
      PrevLayoutSucc[&*It] = NextIt == End ? nullptr : &*NextIt;
    }

    F.sort([&](MachineBasicBlock &X, MachineBasicBlock &Y) {
      auto FuncletX = FuncletMembership.find(&X);
      auto FuncletY = FuncletMembership.find(&Y);
      assert(FuncletX != FuncletMembership.end());
      assert(FuncletY != FuncletMembership.end());
      return FuncletX->second < FuncletY->second;
    });

    // If reordering separated a block from a fallthrough successor (e.g. a
    // funclet or parent block falling through into a different EH scope),
    // materialize an explicit branch.
    const TargetInstrInfo *TII = F.getSubtarget().getInstrInfo();
    for (auto It = F.begin(), End = F.end(); It != End; ++It) {
      auto NextIt = std::next(It);
      MachineBasicBlock *NewSucc = NextIt == End ? nullptr : &*NextIt;
      MachineBasicBlock *OldSucc = PrevLayoutSucc[&*It];
      if (OldSucc && NewSucc != OldSucc && It->isSuccessor(OldSucc) &&
          !OldSucc->isEHFuncletEntry()) {
        if (llvm::any_of(It->terminators(),
                         [](const MachineInstr &MI) { return MI.isReturn(); }))
          continue;
        MachineBasicBlock *TBB = nullptr, *FBB = nullptr;
        SmallVector<MachineOperand, 4> Cond;
        if (TII->analyzeBranch(*It, TBB, FBB, Cond))
          continue;
        if (OldSucc->isEHPad() && !OldSucc->isEHFuncletEntry()) {
          if (!TBB && Cond.empty())
            TII->insertBranch(*It, OldSucc, nullptr, Cond,
                              It->findBranchDebugLoc());
        } else {
          It->updateTerminator(OldSucc);
        }
      }
    }

    Changed = true;
  }

  Changed |= insertAsyncEHBlockLabels(F);
  return Changed;
}

namespace {
class FuncletLayoutLegacy : public MachineFunctionPass {
public:
  static char ID; // Pass identification, replacement for typeid
  FuncletLayoutLegacy() : MachineFunctionPass(ID) {}

  bool runOnMachineFunction(MachineFunction &F) override {
    return runFuncletLayout(F);
  }
  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }
};
} // namespace

char FuncletLayoutLegacy::ID = 0;
char &llvm::FuncletLayoutID = FuncletLayoutLegacy::ID;
INITIALIZE_PASS(FuncletLayoutLegacy, DEBUG_TYPE,
                "Contiguously Lay Out Funclets", false, false)

PreservedAnalyses FuncletLayoutPass::run(MachineFunction &MF,
                                         MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runFuncletLayout(MF))
    return PreservedAnalyses::all();

  return getMachineFunctionPassPreservedAnalyses();
}
