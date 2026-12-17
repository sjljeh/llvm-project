//===-- AlphaBranchSelector.cpp - Convert Pseudo branchs ----------*- C++ -*-=//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
// Replace Pseudo COND_BRANCH_* with their appropriate real branch
// Simplified version of the PPC Branch Selector
//
//===----------------------------------------------------------------------===//

#include "Alpha.h"
#include "AlphaInstrInfo.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachinePassManager.h"
using namespace llvm;

#define DEBUG_TYPE "alpha-branch-selector"

static bool runAlphaBranchSelector(MachineFunction &MF) {
  bool Changed = false;
  const TargetInstrInfo *TII = MF.getSubtarget().getInstrInfo();

  for (MachineBasicBlock &MBB : MF) {
    for (MachineInstr &MI : MBB) {
      if (MI.getOpcode() == Alpha::COND_BRANCH_I ||
          MI.getOpcode() == Alpha::COND_BRANCH_F) {
        // condbranch operands:
        // 0. bc opcode
        // 1. reg
        // 2. target MBB
        MI.setDesc(TII->get(MI.getOperand(0).getImm()));
        MI.removeOperand(0);
        Changed = true;
      }
    }
  }

  return Changed;
}

namespace {
class AlphaBranchSelectorLegacy : public MachineFunctionPass {
public:
  static char ID;
  AlphaBranchSelectorLegacy() : MachineFunctionPass(ID) {
    initializeAlphaBranchSelectorLegacyPass(*PassRegistry::getPassRegistry());
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runAlphaBranchSelector(MF);
  }

  StringRef getPassName() const override { return "Alpha Branch Selection"; }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
  }
};
} // end anonymous namespace

char AlphaBranchSelectorLegacy::ID = 0;

INITIALIZE_PASS(AlphaBranchSelectorLegacy, DEBUG_TYPE, "Alpha Branch Selection",
                false, false)

/// createAlphaBranchSelectionPass - returns an instance of the Branch Selection
/// Pass
///
FunctionPass *llvm::createAlphaBranchSelectionPass() {
  return new AlphaBranchSelectorLegacy();
}

PreservedAnalyses
AlphaBranchSelectorPass::run(MachineFunction &MF,
                             MachineFunctionAnalysisManager &MFAM) {
  if (!runAlphaBranchSelector(MF))
    return PreservedAnalyses::all();
  return getMachineFunctionPassPreservedAnalyses().preserveSet<CFGAnalyses>();
}
