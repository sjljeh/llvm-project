//===-- AlphaLLRP.cpp - Alpha Load/Store Replay Trap Avoidance Pass -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Avoids EV6 (21264) / EV7 (21364) Mbox store-load replay traps (21264 CWG
// 2.11.1 & 3.7) by inserting UNOP padding when a load overlaps the same
// quadword as a recent store off the same base register within the fetch/issue
// window. Never inserts NOPs inside Windows prologues/epilogues or LL/SC
// regions.
//
//===----------------------------------------------------------------------===//

#define DEBUG_TYPE "alpha-nops"
#include "Alpha.h"
#include "AlphaSubtarget.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Target/TargetMachine.h"

using namespace llvm;

STATISTIC(nopintro, "Number of nops inserted");
STATISTIC(nopalign, "Number of nops inserted for alignment");

namespace {
cl::opt<bool> AlignAll("alpha-align-all", cl::Hidden,
                       cl::desc("Align all blocks"));

struct AlphaLLRPPass : public MachineFunctionPass {
  static char ID;
  AlphaLLRPPass() : MachineFunctionPass(ID) {}

  StringRef getPassName() const override { return "Alpha NOP inserter"; }

  bool runOnMachineFunction(MachineFunction &F) override {
    const AlphaSubtarget &STI = F.getSubtarget<AlphaSubtarget>();
    bool IsEV6Replay = STI.hasEV6ReplayTrap();
    const TargetInstrInfo *TII = STI.getInstrInfo();
    const TargetRegisterInfo *TRI = STI.getRegisterInfo();
    bool IsWindows = STI.getTargetTriple().isOSWindows();
    bool Changed = false;
    MachineInstr *prev[3] = {nullptr, nullptr, nullptr};
    DebugLoc dl;
    unsigned count = 0;

    auto isMemLoad = [](unsigned Opc) {
      switch (Opc) {
      case Alpha::LDQ:
      case Alpha::LDQ_U:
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
    auto isMemStore = [](unsigned Opc) {
      switch (Opc) {
      case Alpha::STQ:
      case Alpha::STQ_U:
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
    auto hasRegImmBase = [](const MachineInstr *MI) {
      return MI->getNumOperands() >= 3 && MI->getOperand(1).isImm() &&
             MI->getOperand(2).isReg() &&
             MI->getOperand(2).getReg() != Alpha::R31;
    };

    for (MachineBasicBlock &MBB : F) {
      if (MBB.getAlignment() >= Align(16)) {
        count = 0;
        prev[0] = prev[1] = prev[2] = nullptr;
      }
      bool InLLSC = false;
      for (MachineBasicBlock::iterator I = MBB.begin(); I != MBB.end();) {
        MachineInstr *MI = &*I++;
        if (MI->isPosition() || MI->isImplicitDef() || MI->isKill() ||
            MI->isDebugInstr() || MI->isMetaInstruction() ||
            MI->getOpcode() == Alpha::SEH_PrologEnd)
          continue;

        unsigned Opc = MI->getOpcode();
        if (Opc == Alpha::LDL_L || Opc == Alpha::LDQ_L) {
          InLLSC = true;
          prev[0] = prev[1] = prev[2] = nullptr;
          ++count;
          continue;
        }
        if (Opc == Alpha::STL_C || Opc == Alpha::STQ_C) {
          InLLSC = false;
          prev[0] = prev[1] = prev[2] = nullptr;
          ++count;
          continue;
        }

        if (MI->isInlineAsm() || Opc == Alpha::SEH_LocalRecover ||
            Opc == Alpha::CALL_ELF_LIT) {
          prev[0] = prev[1] = prev[2] = nullptr;
          count = 0;
          continue;
        }

        bool InsidePrologEpilog =
            IsWindows && (MI->getFlag(MachineInstr::FrameSetup) ||
                          MI->getFlag(MachineInstr::FrameDestroy));
        if (count % 4 == 0)
          prev[0] = prev[1] = prev[2] = nullptr; // Cleared at fetch boundary
        ++count;

        if (Opc == Alpha::BR && MBB.getNextNode() &&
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

        // Invalidate any tracked store whose base register is modified.
        for (MachineInstr *&P : prev) {
          if (P && MI->modifiesRegister(P->getOperand(2).getReg(), TRI))
            P = nullptr;
        }

        if (IsEV6Replay && !InLLSC && !InsidePrologEpilog && isMemLoad(Opc) &&
            hasRegImmBase(MI)) {
          Register Base = MI->getOperand(2).getReg();
          int64_t QuadOff = MI->getOperand(1).getImm() & ~7LL;
          auto overlapsPrev = [&](const MachineInstr *P) {
            return P && P->getOperand(2).getReg() == Base &&
                   (P->getOperand(1).getImm() & ~7LL) == QuadOff;
          };
          if (overlapsPrev(prev[0])) {
            prev[0] = prev[1];
            prev[1] = prev[2];
            prev[2] = nullptr;
            BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
            Changed = true;
            nopintro += 1;
            count += 1;
          } else if (overlapsPrev(prev[1])) {
            prev[0] = prev[2];
            prev[1] = prev[2] = nullptr;
            BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
            BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
            Changed = true;
            nopintro += 2;
            count += 2;
          } else if (overlapsPrev(prev[2])) {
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
        } else if (IsEV6Replay && !InLLSC && isMemStore(Opc) &&
                   hasRegImmBase(MI)) {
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

FunctionPass *llvm::createAlphaLLRPPass() { return new AlphaLLRPPass(); }
