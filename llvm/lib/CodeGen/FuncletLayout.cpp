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
#include "llvm/CodeGen/Analysis.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/InitializePasses.h"
using namespace llvm;

#define DEBUG_TYPE "funclet-layout"

static bool runFuncletLayout(MachineFunction &F) {
  // Even though this gets information from getEHScopeMembership(), this pass is
  // only necessary for funclet-based EH personalities, in which these EH scopes
  // are outlined at the end.
  DenseMap<const MachineBasicBlock *, int> FuncletMembership =
      getEHScopeMembership(F);
  if (FuncletMembership.empty())
    return false;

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
    if (OldSucc && NewSucc != OldSucc && It->isSuccessor(OldSucc)) {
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

  // Conservatively assume we changed something.
  return true;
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
