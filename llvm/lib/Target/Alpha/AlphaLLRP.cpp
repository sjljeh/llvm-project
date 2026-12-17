//===-- AlphaLLRP.cpp - Alpha Load/Store Replay Trap Avoidance Pass -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Avoids microarchitectural load/store replay traps:
//   - EV6 (21264) / EV7 (21364) (Compaq 21264 CWG Sections 2.11.1 & 3.7):
//       * Distinguishes wrong-size / partial-overlap store->load replay traps
//         (StoreWidth < LoadWidth overlapping the same quadword, >20-cycle
//         replay) from clean SQ forwarding (StoreWidth >= LoadWidth covering
//         the load, where UNOP padding is unnecessary).
//       * Separates same-base quadword LDQ_U pairs within the same 4-wide
//         fetch block to avoid load-miss/load-order replay traps.
//   - EV5 (21164) / EV56 / PCA56 (DEC 21164 HRM):
//       * Write-through L1 with no SQ forwarding: pads overlapping store->load
//         sequences off the same base register within 2 instructions to avoid
//         immediate Mbox Load-After-Store (LAS) write-buffer stalls.
//
// Never inserts NOPs inside Windows SEH prologues/epilogues (FrameSetup /
// FrameDestroy), ELF !gpdisp pairs, or LL/SC (LD*_L .. ST*_C) lock windows.
// Also removes redundant fallthrough unconditional branches.
//
//===----------------------------------------------------------------------===//

#define DEBUG_TYPE "alpha-llrp"
#include "Alpha.h"
#include "AlphaSubtarget.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Target/TargetMachine.h"

using namespace llvm;

STATISTIC(nopintro, "Number of nops inserted");
STATISTIC(ev6ReplayPadded,
          "Number of EV6/EV7 wrong-size or LDQ_U replay hazards padded");
STATISTIC(ev5LasPadded, "Number of EV5 load-after-store hazards padded");

namespace {
cl::opt<bool> AlignAll("alpha-align-all", cl::Hidden,
                       cl::desc("Align all blocks"));

struct ByteRange {
  int64_t Start;
  int64_t End;
};

static unsigned getLoadWidth(unsigned Opc) {
  switch (Opc) {
  case Alpha::LDBU:
    return 1;
  case Alpha::LDWU:
    return 2;
  case Alpha::LDL:
  case Alpha::LDS:
    return 4;
  case Alpha::LDQ:
  case Alpha::LDQ_U:
  case Alpha::LDT:
    return 8;
  default:
    return 0;
  }
}

static unsigned getStoreWidth(unsigned Opc) {
  switch (Opc) {
  case Alpha::STB:
    return 1;
  case Alpha::STW:
    return 2;
  case Alpha::STL:
  case Alpha::STS:
    return 4;
  case Alpha::STQ:
  case Alpha::STQ_U:
  case Alpha::STT:
    return 8;
  default:
    return 0;
  }
}

static ByteRange getAccessRange(unsigned Opc, int64_t Off, unsigned Width) {
  int64_t Start =
      (Opc == Alpha::LDQ_U || Opc == Alpha::STQ_U) ? (Off & ~7LL) : Off;
  return {Start, Start + static_cast<int64_t>(Width)};
}

static bool sameQuadword(int64_t A, int64_t B) {
  return (A & ~7LL) == (B & ~7LL);
}

static bool bytesOverlap(ByteRange A, ByteRange B) {
  return A.Start < B.End && B.Start < A.End;
}

static bool storeCoversLoad(ByteRange St, ByteRange Ld) {
  return St.Start <= Ld.Start && Ld.End <= St.End;
}

static bool runAlphaLLRP(MachineFunction &F) {
    const AlphaSubtarget &STI = F.getSubtarget<AlphaSubtarget>();
    bool IsEV6Replay = STI.hasEV6ReplayTrap();
    bool IsEV5LAS = STI.hasEV5LASTrap();
    const TargetInstrInfo *TII = STI.getInstrInfo();
    const TargetRegisterInfo *TRI = STI.getRegisterInfo();
    bool IsWindows = STI.getTargetTriple().isOSWindows();
    bool Changed = false;
    MachineInstr *prev[3] = {nullptr, nullptr, nullptr};
    DebugLoc dl;
    unsigned count = 0;

    auto clearWindow = [&]() { prev[0] = prev[1] = prev[2] = nullptr; };

    auto hasRegImmBase = [](const MachineInstr *MI) {
      return MI->getNumOperands() >= 3 && MI->getOperand(1).isImm() &&
             MI->getOperand(2).isReg() &&
             MI->getOperand(2).getReg() != Alpha::R31;
    };

    auto hasEV6Hazard = [&](const MachineInstr *P, const MachineInstr *LoadMI,
                            unsigned LdW) -> bool {
      if (!P)
        return false;
      if (P->getOperand(2).getReg() != LoadMI->getOperand(2).getReg())
        return false;

      unsigned POpc = P->getOpcode();
      unsigned LdOpc = LoadMI->getOpcode();

      if (unsigned StW = getStoreWidth(POpc)) {
        ByteRange StR = getAccessRange(POpc, P->getOperand(1).getImm(), StW);
        ByteRange LdR =
            getAccessRange(LdOpc, LoadMI->getOperand(1).getImm(), LdW);
        if (!sameQuadword(StR.Start, LdR.Start) || !bytesOverlap(StR, LdR))
          return false;
        // Clean EV6/EV7 SQ forwarding: store width >= load width covering all
        // loaded bytes does not trigger a wrong-size replay trap.
        if (StW >= LdW && storeCoversLoad(StR, LdR))
          return false;
        return true;
      }

      // EV6/EV7 LDQ_U same-base quadword pair awareness (load-miss/load-order
      // replay trap on paired unaligned quadword loads in the same fetch group).
      if (POpc == Alpha::LDQ_U && LdOpc == Alpha::LDQ_U) {
        return sameQuadword(P->getOperand(1).getImm(),
                            LoadMI->getOperand(1).getImm());
      }

      return false;
    };

    auto hasEV5LASHazard = [&](const MachineInstr *P,
                               const MachineInstr *LoadMI,
                               unsigned LdW) -> bool {
      if (!P)
        return false;
      unsigned StW = getStoreWidth(P->getOpcode());
      if (!StW)
        return false;
      if (P->getOperand(2).getReg() != LoadMI->getOperand(2).getReg())
        return false;
      ByteRange StR =
          getAccessRange(P->getOpcode(), P->getOperand(1).getImm(), StW);
      ByteRange LdR = getAccessRange(LoadMI->getOpcode(),
                                     LoadMI->getOperand(1).getImm(), LdW);
      return sameQuadword(StR.Start, LdR.Start) && bytesOverlap(StR, LdR);
    };

    for (MachineBasicBlock &MBB : F) {
      // Only carry the sliding hazard window across MBB boundaries when this
      // block is a direct single-predecessor layout fallthrough and not
      // 16-byte aligned.
      bool IsDirectFallthrough =
          MBB.pred_size() == 1 && *MBB.pred_begin() == MBB.getPrevNode();
      if (MBB.getAlignment() >= Align(16) || !IsDirectFallthrough) {
        count = 0;
        clearWindow();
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
          clearWindow();
          ++count;
          continue;
        }
        if (Opc == Alpha::STL_C || Opc == Alpha::STQ_C) {
          InLLSC = false;
          clearWindow();
          ++count;
          continue;
        }

        if (MI->isInlineAsm() || Opc == Alpha::SEH_LocalRecover ||
            Opc == Alpha::CALL_ELF_LIT) {
          clearWindow();
          count = 0;
          continue;
        }

        bool InsidePrologEpilog =
            IsWindows && (MI->getFlag(MachineInstr::FrameSetup) ||
                          MI->getFlag(MachineInstr::FrameDestroy));
        // On EV6/EV7, paired LDQ_U load-miss/load-order hazards are scoped to
        // a 4-instruction fetch block, whereas wrong-size store->load hazards
        // persist across fetch boundaries while the store is in the SQ.
        if (IsEV6Replay && count % 4 == 0) {
          for (MachineInstr *&P : prev) {
            if (P && P->getOpcode() == Alpha::LDQ_U)
              P = nullptr;
          }
        }
        ++count;

        if (Opc == Alpha::BR && MBB.getNextNode() &&
            MI->getOperand(0).isMBB() &&
            MI->getOperand(0).getMBB() == MBB.getNextNode()) {
          MI->eraseFromParent();
          Changed = true;
          --count;
          clearWindow();
          continue;
        }
        if (MI->isCall() || MI->isBranch() || Opc == Alpha::MB ||
            Opc == Alpha::WMB || Opc == Alpha::TRAPB || Opc == Alpha::EXCB) {
          clearWindow();
          continue;
        }

        unsigned LdW = getLoadWidth(Opc);
        unsigned StW = getStoreWidth(Opc);

        if (IsEV6Replay) {
          if (!InLLSC && !InsidePrologEpilog && LdW > 0 && hasRegImmBase(MI)) {
            // Check closest predecessor first (prev[2] -> 3 UNOPs, prev[1] ->
            // 2 UNOPs, prev[0] -> 1 UNOP) so an older hazard never masks a
            // closer one.
            if (hasEV6Hazard(prev[2], MI, LdW)) {
              clearWindow();
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              Changed = true;
              nopintro += 3;
              ev6ReplayPadded += 1;
              count += 3;
            } else if (hasEV6Hazard(prev[1], MI, LdW)) {
              prev[0] = prev[2];
              prev[1] = prev[2] = nullptr;
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              Changed = true;
              nopintro += 2;
              ev6ReplayPadded += 1;
              count += 2;
            } else if (hasEV6Hazard(prev[0], MI, LdW)) {
              prev[0] = prev[1];
              prev[1] = prev[2];
              prev[2] = nullptr;
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              Changed = true;
              nopintro += 1;
              ev6ReplayPadded += 1;
              count += 1;
            }
          }
          // Invalidate tracked memory ops whose base register is modified by
          // MI AFTER checking hazards (so self-reloading loads like
          // `stb $17, 0($16); ldq $16, 0($16)` are still detected).
          for (MachineInstr *&P : prev) {
            if (P && MI->modifiesRegister(P->getOperand(2).getReg(), TRI))
              P = nullptr;
          }
          prev[0] = prev[1];
          prev[1] = prev[2];
          if (!InLLSC && (StW > 0 || Opc == Alpha::LDQ_U) && hasRegImmBase(MI))
            prev[2] = MI;
          else
            prev[2] = nullptr;
        } else if (IsEV5LAS) {
          if (!InLLSC && !InsidePrologEpilog && LdW > 0 && hasRegImmBase(MI)) {
            if (hasEV5LASHazard(prev[2], MI, LdW)) {
              // Adjacent store -> overlapping load: pad 2 UNOPs to clear E0.
              clearWindow();
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              Changed = true;
              nopintro += 2;
              ev5LasPadded += 1;
              count += 2;
            } else if (hasEV5LASHazard(prev[1], MI, LdW)) {
              // 1 instruction between store and load: pad 1 UNOP.
              prev[0] = prev[2];
              prev[1] = prev[2] = nullptr;
              BuildMI(MBB, MI, dl, TII->get(Alpha::UNOP));
              Changed = true;
              nopintro += 1;
              ev5LasPadded += 1;
              count += 1;
            }
          }
          for (MachineInstr *&P : prev) {
            if (P && MI->modifiesRegister(P->getOperand(2).getReg(), TRI))
              P = nullptr;
          }
          prev[0] = prev[1];
          prev[1] = prev[2];
          if (!InLLSC && StW > 0 && hasRegImmBase(MI))
            prev[2] = MI;
          else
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

class AlphaLLRPLegacy : public MachineFunctionPass {
public:
  static char ID;
  AlphaLLRPLegacy() : MachineFunctionPass(ID) {
    initializeAlphaLLRPLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override { return "Alpha NOP inserter"; }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runAlphaLLRP(MF);
  }
};
} // end of anonymous namespace

char AlphaLLRPLegacy::ID = 0;

INITIALIZE_PASS(AlphaLLRPLegacy, DEBUG_TYPE, "Alpha NOP inserter", false, false)

FunctionPass *llvm::createAlphaLLRPPass() { return new AlphaLLRPLegacy(); }

PreservedAnalyses AlphaLLRPPass::run(MachineFunction &MF,
                                     MachineFunctionAnalysisManager &MFAM) {
  if (!runAlphaLLRP(MF))
    return PreservedAnalyses::all();
  return getMachineFunctionPassPreservedAnalyses().preserveSet<CFGAnalyses>();
}
