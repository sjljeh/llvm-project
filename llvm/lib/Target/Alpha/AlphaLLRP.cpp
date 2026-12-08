//===-- AlphaLLRP.cpp - Alpha Load Load Replay Trap elimination pass. -- --===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
// Here we check for potential replay traps introduced by the spiller
// We also align some branch targets if we can do so for free.
//
//===----------------------------------------------------------------------===//

#define DEBUG_TYPE "alpha-nops"
#include "Alpha.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/ADT/SetOperations.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Support/CommandLine.h"
using namespace llvm;

STATISTIC(nopintro, "Number of nops inserted");
STATISTIC(nopalign, "Number of nops inserted for alignment");

namespace {
  cl::opt<bool>
  AlignAll("alpha-align-all", cl::Hidden,
                   cl::desc("Align all blocks"));

  struct AlphaLLRPPass : public MachineFunctionPass {
    static char ID;
    AlphaLLRPPass() : MachineFunctionPass(ID) {}

    StringRef getPassName() const override {
      return "Alpha NOP inserter";
    }

    bool runOnMachineFunction(MachineFunction &F) override {
      // EV6 (21264) store-load replay trap avoidance only applies to EV6-family
      // pipelines.
      StringRef CPU = F.getSubtarget().getCPU();
      bool IsEV6 = CPU.empty() || CPU == "generic" || CPU == "ev6" ||
                   CPU == "ev67";
      const TargetInstrInfo *TII = F.getSubtarget().getInstrInfo();
      bool IsWindows = F.getSubtarget().getTargetTriple().isOSWindows();
      bool Changed = false;
      MachineInstr *prev[3] = {nullptr, nullptr, nullptr};
      DebugLoc dl;
      unsigned count = 0;

      auto isStackLoad = [](unsigned Opc) {
        switch (Opc) {
        case Alpha::LDQ:
        case Alpha::LDL:
        case Alpha::LDWU:
        case Alpha::LDBU:
        case Alpha::LDT:
        case Alpha::LDS:
          return true;
        default:
          return false;
        }
      };
      auto isStackStore = [](unsigned Opc) {
        switch (Opc) {
        case Alpha::STQ:
        case Alpha::STL:
        case Alpha::STW:
        case Alpha::STB:
        case Alpha::STT:
        case Alpha::STS:
          return true;
        default:
          return false;
        }
      };
      auto isStackBase = [](const MachineInstr *MI) {
        if (MI->getNumOperands() < 3 || !MI->getOperand(1).isImm() ||
            !MI->getOperand(2).isReg())
          return false;
        Register Base = MI->getOperand(2).getReg();
        return Base == Alpha::R30 || Base == Alpha::R15;
      };

      for (MachineBasicBlock &MBB : F) {
        bool InsidePrologEpilog = false;
        for (MachineBasicBlock::iterator I = MBB.begin(); I != MBB.end();) {
          MachineInstr *MI = &*I++;
          if (MI->isPosition() || MI->isImplicitDef() || MI->isKill() ||
              MI->isDebugInstr() || MI->isMetaInstruction() ||
              MI->getOpcode() == Alpha::SEH_PrologEnd)
            continue;
          if (MI->isInlineAsm() || MI->getOpcode() == Alpha::SEH_LocalRecover ||
              MI->getOpcode() == Alpha::CALL_ELF_LIT) {
            prev[0] = prev[1] = prev[2] = nullptr;
            count = 0;
            continue;
          }
          InsidePrologEpilog =
              IsWindows && (MI->getFlag(MachineInstr::FrameSetup) ||
                            MI->getFlag(MachineInstr::FrameDestroy));
          if (count % 4 == 0)
            prev[0] = prev[1] = prev[2] = nullptr; // Cleared at fetch boundary
          ++count;
          if (MI->getOpcode() == Alpha::BR && MBB.getNextNode() &&
              MI->getOperand(0).isMBB() &&
              MI->getOperand(0).getMBB() == MBB.getNextNode()) {
            MI->eraseFromParent();
            Changed = true;
            --count;
            prev[0] = prev[1] = prev[2] = nullptr;
            continue;
          }
          if (MI->isCall() || MI->isBranch()) {
            prev[0] = prev[1] = prev[2] = nullptr;
            continue;
          }
          if (IsEV6 && !InsidePrologEpilog && isStackLoad(MI->getOpcode()) &&
              isStackBase(MI)) {
            Register Base = MI->getOperand(2).getReg();
            int64_t Disp = MI->getOperand(1).getImm();
            auto matchesPrev = [&](const MachineInstr *P) {
              return P && P->getOperand(2).getReg() == Base &&
                     P->getOperand(1).getImm() == Disp;
            };
            if (matchesPrev(prev[0])) {
              prev[0] = prev[1];
              prev[1] = prev[2];
              prev[2] = nullptr;
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              Changed = true;
              nopintro += 1;
              count += 1;
            } else if (matchesPrev(prev[1])) {
              prev[0] = prev[2];
              prev[1] = prev[2] = nullptr;
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              Changed = true;
              nopintro += 2;
              count += 2;
            } else if (matchesPrev(prev[2])) {
              prev[0] = prev[1] = prev[2] = nullptr;
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              Changed = true;
              nopintro += 3;
              count += 3;
            }
            prev[0] = prev[1];
            prev[1] = prev[2];
            prev[2] = nullptr;
          } else if (IsEV6 && isStackStore(MI->getOpcode()) &&
                     isStackBase(MI)) {
            prev[0] = prev[1];
            prev[1] = prev[2];
            prev[2] = MI;
          } else {
            prev[0] = prev[1];
            prev[1] = prev[2];
            prev[2] = nullptr;
          }
        }
        if (AlignAll) {
          if (MachineBasicBlock *NextMBB = MBB.getNextNode()) {
            if (!IsWindows) {
              NextMBB->setAlignment(Align(16));
              Changed = true;
            }
          }
        }
      }
      return Changed;
    }
  };
  char AlphaLLRPPass::ID = 0;
} // end of anonymous namespace

FunctionPass *llvm::createAlphaLLRPPass() {
  return new AlphaLLRPPass();
}
