//===-- AlphaExpandPseudo.cpp - Expand Alpha post-RA pseudo instructions --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Expands Alpha post-RA pseudo instructions after register allocation,
// prologue/epilogue insertion, and post-RA scheduling:
//   - LL/SC atomic pseudos: guarantees no stack spill or reload can ever be
//     inserted between LDx_L and STx_C (which would clear lock_flag and cause
//     livelock on Alpha hardware). The retry branch is emitted as a forward
//     conditional branch to an out-of-line stub per Alpha ARM 5.5.2.
//   - Non-BWX sub-word read-modify-write store pseudos (STB_RMW, STW_RMW,
//     STW_U_RMW): guarantees no scheduler or spill can interleave another store
//     to the same 8-byte aligned quadword between ldq_u and stq_u (Alpha ARM
//     Section 4.6.4).
//
//===----------------------------------------------------------------------===//

#include "Alpha.h"
#include "AlphaInstrInfo.h"
#include "AlphaSubtarget.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/Support/BranchProbability.h"

using namespace llvm;

#define DEBUG_TYPE "alpha-expand-pseudo"

static bool isAtomicPseudo(unsigned Opc) {
  switch (Opc) {
  case Alpha::CAS32:
  case Alpha::CAS64:
  case Alpha::LAS32:
  case Alpha::LAS64:
  case Alpha::SWAP32:
  case Alpha::SWAP64:
  case Alpha::ATOMIC_SUB32:
  case Alpha::ATOMIC_SUB64:
  case Alpha::ATOMIC_AND32:
  case Alpha::ATOMIC_AND64:
  case Alpha::ATOMIC_OR32:
  case Alpha::ATOMIC_OR64:
  case Alpha::ATOMIC_XOR32:
  case Alpha::ATOMIC_XOR64:
  case Alpha::ATOMIC_NAND32:
  case Alpha::ATOMIC_NAND64:
  case Alpha::ATOMIC_MIN32:
  case Alpha::ATOMIC_MIN64:
  case Alpha::ATOMIC_MAX32:
  case Alpha::ATOMIC_MAX64:
  case Alpha::ATOMIC_UMIN32:
  case Alpha::ATOMIC_UMIN64:
  case Alpha::ATOMIC_UMAX32:
  case Alpha::ATOMIC_UMAX64:
    return true;
  default:
    return false;
  }
}

static MachineBasicBlock *
expandAtomicPseudo(MachineBasicBlock &MBB, MachineBasicBlock::iterator MBBI,
                   const AlphaInstrInfo &TII) {
  MachineInstr &MI = *MBBI;
  MachineFunction &MF = *MBB.getParent();
  const BasicBlock *LLVMBB = MBB.getBasicBlock();
  DebugLoc DL = MI.getDebugLoc();
  unsigned Opc = MI.getOpcode();

  bool Is32 = false;
  bool IsCAS = false;
  bool IsMinMax = false;
  switch (Opc) {
  case Alpha::CAS32:
    Is32 = true;
    IsCAS = true;
    break;
  case Alpha::CAS64:
    IsCAS = true;
    break;
  case Alpha::LAS32:
  case Alpha::SWAP32:
  case Alpha::ATOMIC_SUB32:
  case Alpha::ATOMIC_AND32:
  case Alpha::ATOMIC_OR32:
  case Alpha::ATOMIC_XOR32:
  case Alpha::ATOMIC_NAND32:
    Is32 = true;
    break;
  case Alpha::ATOMIC_MIN32:
  case Alpha::ATOMIC_MAX32:
  case Alpha::ATOMIC_UMIN32:
  case Alpha::ATOMIC_UMAX32:
    Is32 = true;
    IsMinMax = true;
    break;
  case Alpha::ATOMIC_MIN64:
  case Alpha::ATOMIC_MAX64:
  case Alpha::ATOMIC_UMIN64:
  case Alpha::ATOMIC_UMAX64:
    IsMinMax = true;
    break;
  default:
    break;
  }

  Register Dst = MI.getOperand(0).getReg();
  Register Tmp = IsMinMax ? MI.getOperand(1).getReg() : Register();
  Register Ptr = MI.getOperand(IsMinMax ? 2 : 1).getReg();
  Register Val = MI.getOperand(IsMinMax ? 3 : 2).getReg();
  Register Swp = IsCAS ? MI.getOperand(3).getReg() : Register();

  MachineBasicBlock *OldNextMBB = MBB.getNextNode();
  MachineFunction::iterator InsertPt = std::next(MBB.getIterator());

  MachineBasicBlock *LLSCMBB = MF.CreateMachineBasicBlock(LLVMBB);
  MachineBasicBlock *SCMBB =
      IsCAS ? MF.CreateMachineBasicBlock(LLVMBB) : nullptr;
  MachineBasicBlock *SinkMBB = MF.CreateMachineBasicBlock(LLVMBB);
  MachineBasicBlock *FailMBB = MF.CreateMachineBasicBlock(LLVMBB);

  MF.insert(InsertPt, LLSCMBB);
  if (SCMBB)
    MF.insert(InsertPt, SCMBB);
  MF.insert(InsertPt, SinkMBB);
  // Place FailMBB after SinkMBB so the stx_c retry branch is strictly forward
  // (predicted not-taken per Alpha ARM 5.5.2) and the fast path falls through.
  MF.insert(InsertPt, FailMBB);

  SinkMBB->splice(SinkMBB->begin(), &MBB, std::next(MBBI), MBB.end());
  SinkMBB->transferSuccessorsAndUpdatePHIs(&MBB);

  // If SinkMBB previously fell through to OldNextMBB, emit an explicit branch
  // over FailMBB so control never falls into the retry stub.
  if (OldNextMBB && SinkMBB->isSuccessor(OldNextMBB) &&
      (SinkMBB->empty() || !SinkMBB->back().isBarrier())) {
    BuildMI(SinkMBB, DL, TII.get(Alpha::BR)).addMBB(OldNextMBB);
  }

  MBB.addSuccessor(LLSCMBB);

  // LLSCMBB: ldx_l $dst, 0($ptr)
  BuildMI(LLSCMBB, DL, TII.get(Is32 ? Alpha::LDL_L : Alpha::LDQ_L), Dst)
      .addImm(0)
      .addReg(Ptr);

  MachineBasicBlock *StoreMBB = LLSCMBB;
  Register StoreReg = Alpha::R28;

  if (IsCAS) {
    // Compare loaded value against expected value; exit if unequal.
    BuildMI(LLSCMBB, DL, TII.get(Alpha::CMPEQ), Alpha::R28)
        .addReg(Val)
        .addReg(Dst);
    BuildMI(LLSCMBB, DL, TII.get(Alpha::BEQ))
        .addReg(Alpha::R28)
        .addMBB(SinkMBB);
    LLSCMBB->addSuccessor(SCMBB,
                          BranchProbability::getBranchProbability(99, 100));
    LLSCMBB->addSuccessor(SinkMBB,
                          BranchProbability::getBranchProbability(1, 100));

    StoreMBB = SCMBB;
    BuildMI(SCMBB, DL, TII.get(Alpha::BISr), Alpha::R28)
        .addReg(Alpha::R31)
        .addReg(Swp);
  } else if (IsMinMax) {
    bool IsUnsigned = (Opc == Alpha::ATOMIC_UMIN32 ||
                       Opc == Alpha::ATOMIC_UMIN64 ||
                       Opc == Alpha::ATOMIC_UMAX32 ||
                       Opc == Alpha::ATOMIC_UMAX64);
    bool IsMin = (Opc == Alpha::ATOMIC_MIN32 || Opc == Alpha::ATOMIC_MIN64 ||
                  Opc == Alpha::ATOMIC_UMIN32 || Opc == Alpha::ATOMIC_UMIN64);
    unsigned CmpOpc = IsUnsigned ? Alpha::CMPULT : Alpha::CMPLT;
    Register CmpLHS = IsMin ? Val : Dst;
    Register CmpRHS = IsMin ? Dst : Val;

    BuildMI(LLSCMBB, DL, TII.get(Alpha::BISr), Tmp).addReg(Dst).addReg(Dst);
    BuildMI(LLSCMBB, DL, TII.get(CmpOpc), Alpha::R28)
        .addReg(CmpLHS)
        .addReg(CmpRHS);
    BuildMI(LLSCMBB, DL, TII.get(Alpha::CMOVNEr), Tmp)
        .addReg(Alpha::R28)
        .addReg(Val)
        .addReg(Tmp);
    StoreReg = Tmp;
  } else {
    switch (Opc) {
    case Alpha::LAS32:
      BuildMI(LLSCMBB, DL, TII.get(Alpha::ADDLr), Alpha::R28)
          .addReg(Dst)
          .addReg(Val);
      break;
    case Alpha::LAS64:
      BuildMI(LLSCMBB, DL, TII.get(Alpha::ADDQr), Alpha::R28)
          .addReg(Dst)
          .addReg(Val);
      break;
    case Alpha::ATOMIC_SUB32:
      BuildMI(LLSCMBB, DL, TII.get(Alpha::SUBLr), Alpha::R28)
          .addReg(Dst)
          .addReg(Val);
      break;
    case Alpha::ATOMIC_SUB64:
      BuildMI(LLSCMBB, DL, TII.get(Alpha::SUBQr), Alpha::R28)
          .addReg(Dst)
          .addReg(Val);
      break;
    case Alpha::ATOMIC_AND32:
    case Alpha::ATOMIC_AND64:
      BuildMI(LLSCMBB, DL, TII.get(Alpha::ANDr), Alpha::R28)
          .addReg(Dst)
          .addReg(Val);
      break;
    case Alpha::ATOMIC_OR32:
    case Alpha::ATOMIC_OR64:
      BuildMI(LLSCMBB, DL, TII.get(Alpha::BISr), Alpha::R28)
          .addReg(Dst)
          .addReg(Val);
      break;
    case Alpha::ATOMIC_XOR32:
    case Alpha::ATOMIC_XOR64:
      BuildMI(LLSCMBB, DL, TII.get(Alpha::XORr), Alpha::R28)
          .addReg(Dst)
          .addReg(Val);
      break;
    case Alpha::ATOMIC_NAND32:
    case Alpha::ATOMIC_NAND64:
      BuildMI(LLSCMBB, DL, TII.get(Alpha::ANDr), Alpha::R28)
          .addReg(Dst)
          .addReg(Val);
      BuildMI(LLSCMBB, DL, TII.get(Alpha::ORNOTr), Alpha::R28)
          .addReg(Alpha::R31)
          .addReg(Alpha::R28);
      break;
    case Alpha::SWAP32:
    case Alpha::SWAP64:
      BuildMI(LLSCMBB, DL, TII.get(Alpha::BISr), Alpha::R28)
          .addReg(Val)
          .addReg(Val);
      break;
    default:
      llvm_unreachable("Unhandled Alpha atomic pseudo");
    }
  }

  // Store-conditional + forward branch on failure to FailMBB.
  BuildMI(StoreMBB, DL, TII.get(Is32 ? Alpha::STL_C : Alpha::STQ_C), StoreReg)
      .addReg(StoreReg)
      .addImm(0)
      .addReg(Ptr);
  BuildMI(StoreMBB, DL, TII.get(Alpha::BEQ))
      .addReg(StoreReg)
      .addMBB(FailMBB);
  StoreMBB->addSuccessor(SinkMBB,
                         BranchProbability::getBranchProbability(999, 1000));
  StoreMBB->addSuccessor(FailMBB,
                         BranchProbability::getBranchProbability(1, 1000));

  // FailMBB: unconditional branch back to LLSCMBB.
  BuildMI(FailMBB, DL, TII.get(Alpha::BR)).addMBB(LLSCMBB);
  FailMBB->addSuccessor(LLSCMBB);

  MI.eraseFromParent();

  SmallVector<MachineBasicBlock *, 4> BlocksToUpdate;
  BlocksToUpdate.push_back(SinkMBB);
  BlocksToUpdate.push_back(FailMBB);
  if (SCMBB)
    BlocksToUpdate.push_back(SCMBB);
  BlocksToUpdate.push_back(LLSCMBB);
  fullyRecomputeLiveIns(BlocksToUpdate);

  return SinkMBB;
}

static bool isStoreRMWPseudo(unsigned Opc) {
  switch (Opc) {
  case Alpha::STB_RMW:
  case Alpha::STW_RMW:
  case Alpha::STW_U_RMW:
    return true;
  default:
    return false;
  }
}

static void expandStoreRMWPseudo(MachineBasicBlock &MBB,
                                 MachineBasicBlock::iterator MBBI,
                                 const AlphaInstrInfo &TII) {
  MachineInstr &MI = *MBBI;
  DebugLoc DL = MI.getDebugLoc();
  unsigned Opc = MI.getOpcode();

  if (Opc == Alpha::STB_RMW || Opc == Alpha::STW_RMW) {
    bool IsByte = (Opc == Alpha::STB_RMW);
    Register Tmp = MI.getOperand(0).getReg();
    const MachineOperand &ValOp = MI.getOperand(1);
    const MachineOperand &PtrOp = MI.getOperand(2);
    Register Val = ValOp.getReg();
    Register Ptr = PtrOp.getReg();
    RegState ValUndef = getUndefRegState(ValOp.isUndef());
    RegState PtrUndef = getUndefRegState(PtrOp.isUndef());

    // Emit ldq_u -> ins* -> msk* -> bis -> stq_u (Alpha ARM 4.6.4 / 21064 HRM
    // Fig. 2-8): placing ins* before msk* hides 1 cycle of ldq_u load latency,
    // and storing $31 (zero) omits ins* and bis cleanly.
    BuildMI(MBB, MBBI, DL, TII.get(Alpha::LDQ_U), Tmp)
        .addImm(0)
        .addReg(Ptr, PtrUndef);
    if (Val != Alpha::R31)
      BuildMI(MBB, MBBI, DL, TII.get(IsByte ? Alpha::INSBL : Alpha::INSWL),
              Alpha::R28)
          .addReg(Val, ValUndef)
          .addReg(Ptr, PtrUndef);
    BuildMI(MBB, MBBI, DL, TII.get(IsByte ? Alpha::MSKBL : Alpha::MSKWL), Tmp)
        .addReg(Tmp)
        .addReg(Ptr, PtrUndef);
    if (Val != Alpha::R31)
      BuildMI(MBB, MBBI, DL, TII.get(Alpha::BISr), Tmp)
          .addReg(Tmp)
          .addReg(Alpha::R28);
    BuildMI(MBB, MBBI, DL, TII.get(Alpha::STQ_U))
        .addReg(Tmp)
        .addImm(0)
        .addReg(Ptr, PtrUndef);
    MI.eraseFromParent();
    return;
  }

  // Unaligned 16-bit store (Alpha ARM Section 4.6.4): load both high (1($ptr))
  // and low (0($ptr)) quadwords before either store to avoid EV5 LAS stalls,
  // and store the high quadword before the low quadword so the low store wins
  // whenever Ptr and Ptr+1 lie in the same 8-byte aligned quadword.
  Register TmpHi = MI.getOperand(0).getReg();
  Register TmpLo = MI.getOperand(1).getReg();
  const MachineOperand &ValOp = MI.getOperand(2);
  const MachineOperand &PtrOp = MI.getOperand(3);
  Register Val = ValOp.getReg();
  Register Ptr = PtrOp.getReg();
  RegState ValUndef = getUndefRegState(ValOp.isUndef());
  RegState PtrUndef = getUndefRegState(PtrOp.isUndef());

  BuildMI(MBB, MBBI, DL, TII.get(Alpha::LDQ_U), TmpHi)
      .addImm(1)
      .addReg(Ptr, PtrUndef);
  BuildMI(MBB, MBBI, DL, TII.get(Alpha::LDQ_U), TmpLo)
      .addImm(0)
      .addReg(Ptr, PtrUndef);
  if (Val != Alpha::R31)
    BuildMI(MBB, MBBI, DL, TII.get(Alpha::INSWH), Alpha::R28)
        .addReg(Val, ValUndef)
        .addReg(Ptr, PtrUndef);
  BuildMI(MBB, MBBI, DL, TII.get(Alpha::MSKWH), TmpHi)
      .addReg(TmpHi)
      .addReg(Ptr, PtrUndef);
  if (Val != Alpha::R31)
    BuildMI(MBB, MBBI, DL, TII.get(Alpha::BISr), TmpHi)
        .addReg(TmpHi)
        .addReg(Alpha::R28);
  BuildMI(MBB, MBBI, DL, TII.get(Alpha::STQ_U))
      .addReg(TmpHi)
      .addImm(1)
      .addReg(Ptr, PtrUndef);
  if (Val != Alpha::R31)
    BuildMI(MBB, MBBI, DL, TII.get(Alpha::INSWL), Alpha::R28)
        .addReg(Val, ValUndef)
        .addReg(Ptr, PtrUndef);
  BuildMI(MBB, MBBI, DL, TII.get(Alpha::MSKWL), TmpLo)
      .addReg(TmpLo)
      .addReg(Ptr, PtrUndef);
  if (Val != Alpha::R31)
    BuildMI(MBB, MBBI, DL, TII.get(Alpha::BISr), TmpLo)
        .addReg(TmpLo)
        .addReg(Alpha::R28);
  BuildMI(MBB, MBBI, DL, TII.get(Alpha::STQ_U))
      .addReg(TmpLo)
      .addImm(0)
      .addReg(Ptr, PtrUndef);
  MI.eraseFromParent();
}

static bool runAlphaExpandPseudo(MachineFunction &MF) {
  const AlphaInstrInfo &TII =
      *static_cast<const AlphaInstrInfo *>(MF.getSubtarget().getInstrInfo());
  bool Modified = false;

  for (auto MBBI = MF.begin(); MBBI != MF.end();) {
    MachineBasicBlock &MBB = *MBBI++;
    for (auto I = MBB.begin(), E = MBB.end(); I != E;) {
      auto Next = std::next(I);
      if (isAtomicPseudo(I->getOpcode())) {
        MachineBasicBlock *Sink = expandAtomicPseudo(MBB, I, TII);
        Modified = true;
        // Continue scanning from SinkMBB (in case another atomic follows).
        MBBI = Sink->getIterator();
        break;
      }
      if (isStoreRMWPseudo(I->getOpcode())) {
        expandStoreRMWPseudo(MBB, I, TII);
        Modified = true;
      }
      I = Next;
    }
  }
  return Modified;
}

namespace {

class AlphaExpandPseudoLegacy : public MachineFunctionPass {
public:
  static char ID;
  AlphaExpandPseudoLegacy() : MachineFunctionPass(ID) {
    initializeAlphaExpandPseudoLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "Alpha post-RA pseudo instruction expansion pass";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    return runAlphaExpandPseudo(MF);
  }
};

} // end anonymous namespace

char AlphaExpandPseudoLegacy::ID = 0;

INITIALIZE_PASS(AlphaExpandPseudoLegacy, DEBUG_TYPE,
                "Alpha post-RA pseudo instruction expansion pass", false, false)

FunctionPass *llvm::createAlphaExpandPseudoPass() {
  return new AlphaExpandPseudoLegacy();
}

PreservedAnalyses
AlphaExpandPseudoPass::run(MachineFunction &MF,
                           MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  // Expanding LL/SC atomic pseudos splits basic blocks and does not preserve
  // CFG analyses.
  return runAlphaExpandPseudo(MF) ? getMachineFunctionPassPreservedAnalyses()
                                  : PreservedAnalyses::all();
}
