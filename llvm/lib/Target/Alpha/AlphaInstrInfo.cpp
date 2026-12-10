//===- AlphaInstrInfo.cpp - Alpha Instruction Information -------*- C++ -*-===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
// This file contains the Alpha implementation of the TargetInstrInfo class.
//
//===----------------------------------------------------------------------===//

#include "Alpha.h"
#include "AlphaInstrInfo.h"
#include "AlphaMachineFunctionInfo.h"
#include "AlphaSubtarget.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/ErrorHandling.h"

#define GET_INSTRINFO_CTOR_DTOR
#include "AlphaGenInstrInfo.inc"
using namespace llvm;

AlphaInstrInfo::AlphaInstrInfo(const AlphaSubtarget &STI)
  : AlphaGenInstrInfo(STI, RI, Alpha::ADJUSTSTACKUP, Alpha::ADJUSTSTACKDOWN),
    RI(*this) {
}


Register
AlphaInstrInfo::isLoadFromStackSlot(const MachineInstr &MI,
                                    int &FrameIndex) const {
  switch (MI.getOpcode()) {
  case Alpha::LDQ:
  case Alpha::LDS:
  case Alpha::LDT:
    if (MI.getOperand(1).isFI() && MI.getOperand(2).isReg() &&
        MI.getOperand(2).getReg() == Alpha::R31) {
      FrameIndex = MI.getOperand(1).getIndex();
      return MI.getOperand(0).getReg();
    }
    break;
  }
  return 0;
}

Register
AlphaInstrInfo::isStoreToStackSlot(const MachineInstr &MI,
                                   int &FrameIndex) const {
  switch (MI.getOpcode()) {
  case Alpha::STQ:
  case Alpha::STS:
  case Alpha::STT:
    if (MI.getOperand(1).isFI() && MI.getOperand(2).isReg() &&
        MI.getOperand(2).getReg() == Alpha::R31) {
      FrameIndex = MI.getOperand(1).getIndex();
      return MI.getOperand(0).getReg();
    }
    break;
  }
  return 0;
}

unsigned AlphaInstrInfo::getInstSizeInBytes(const MachineInstr &MI) const {
  if (MI.isMetaInstruction() || MI.isDebugInstr())
    return 0;
  switch (MI.getOpcode()) {
  case TargetOpcode::INLINEASM:
  case TargetOpcode::INLINEASM_BR: {
    const MachineFunction *MF = MI.getParent()->getParent();
    const MCAsmInfo &MAI = MF->getTarget().getMCAsmInfo();
    return getInlineAsmLength(MI.getOperand(0).getSymbolName(), MAI);
  }
  case Alpha::SEH_PrologEnd:
    return 0;
  case Alpha::SEH_LocalRecover:
    return 8;
  case Alpha::CALL_ELF_LIT:
    return 16;
  case Alpha::CATCHRET:
  case Alpha::CLEANUPRET:
  case Alpha::TCRETURNdi:
    return 4;
  default:
    return MI.getDesc().getSize();
  }
}

bool AlphaInstrInfo::isAsCheapAsAMove(const MachineInstr &MI) const {
  switch (MI.getOpcode()) {
  case Alpha::LDA:
  case Alpha::ADDQi:
  case Alpha::SUBQi:
  case Alpha::ADDLi:
  case Alpha::SUBLi:
  case Alpha::BISi:
  case Alpha::ANDi:
  case Alpha::XORi:
  case Alpha::ZAPNOTi:
  case Alpha::SEXTB:
  case Alpha::SEXTW:
    return true;
  default:
    return MI.isAsCheapAsAMove();
  }
}

std::optional<DestSourcePair>
AlphaInstrInfo::isCopyInstrImpl(const MachineInstr &MI) const {
  switch (MI.getOpcode()) {
  case Alpha::BISr: {
    const MachineOperand &Dst = MI.getOperand(0);
    const MachineOperand &Op1 = MI.getOperand(1);
    const MachineOperand &Op2 = MI.getOperand(2);
    if (Op1.isReg() && Op2.isReg()) {
      if (Op1.getReg() == Op2.getReg() || Op2.getReg() == Alpha::R31)
        return DestSourcePair{Dst, Op1};
      if (Op1.getReg() == Alpha::R31)
        return DestSourcePair{Dst, Op2};
    }
    break;
  }
  case Alpha::CPYSS:
  case Alpha::CPYST: {
    const MachineOperand &Dst = MI.getOperand(0);
    const MachineOperand &Op1 = MI.getOperand(1);
    const MachineOperand &Op2 = MI.getOperand(2);
    if (Op1.isReg() && Op2.isReg() && Op1.getReg() == Op2.getReg())
      return DestSourcePair{Dst, Op1};
    break;
  }
  default:
    break;
  }
  return std::nullopt;
}

static bool isAlphaIntCondCode(unsigned Opcode) {
  switch (Opcode) {
  case Alpha::BEQ: 
  case Alpha::BNE: 
  case Alpha::BGE: 
  case Alpha::BGT: 
  case Alpha::BLE: 
  case Alpha::BLT: 
  case Alpha::BLBC: 
  case Alpha::BLBS:
    return true;
  default:
    return false;
  }
}

static bool isAlphaFloatCondCode(unsigned Opcode) {
  switch (Opcode) {
  case Alpha::FBEQ:
  case Alpha::FBNE:
  case Alpha::FBGE:
  case Alpha::FBGT:
  case Alpha::FBLE:
  case Alpha::FBLT:
    return true;
  default:
    return false;
  }
}

static bool isAlphaCondCode(unsigned Opcode) {
  return isAlphaIntCondCode(Opcode) || isAlphaFloatCondCode(Opcode);
}

static bool getCondBranchInfo(const MachineInstr &MI, MachineBasicBlock *&TBB,
                              SmallVectorImpl<MachineOperand> &Cond) {
  switch (MI.getOpcode()) {
  case Alpha::COND_BRANCH_I:
  case Alpha::COND_BRANCH_F:
    TBB = MI.getOperand(2).getMBB();
    Cond.push_back(MI.getOperand(0));
    Cond.push_back(MI.getOperand(1));
    return true;
  default:
    if (!isAlphaCondCode(MI.getOpcode()))
      return false;
    TBB = MI.getOperand(1).getMBB();
    Cond.push_back(MachineOperand::CreateImm(MI.getOpcode()));
    Cond.push_back(MI.getOperand(0));
    return true;
  }
}

unsigned AlphaInstrInfo::insertBranch(MachineBasicBlock &MBB,
                                      MachineBasicBlock *TBB,
                                      MachineBasicBlock *FBB,
                                      ArrayRef<MachineOperand> Cond,
                                      const DebugLoc &DL,
                                      int *BytesAdded) const {
  assert(TBB && "InsertBranch must not be told to insert a fallthrough");
  assert((Cond.size() == 2 || Cond.size() == 0) && 
         "Alpha branch conditions have two components!");

  auto BuildCondBranch = [&](ArrayRef<MachineOperand> BranchCond,
                             MachineBasicBlock *Target) {
    BuildMI(&MBB, DL, get(BranchCond[0].getImm()))
        .addReg(BranchCond[1].getReg())
        .addMBB(Target);
  };

  // One-way branch.
  if (!FBB) {
    if (Cond.empty()) // Unconditional branch
      BuildMI(&MBB, DL, get(Alpha::BR)).addMBB(TBB);
    else // Conditional branch
      BuildCondBranch(Cond, TBB);
    if (BytesAdded)
      *BytesAdded = 4;
    return 1;
  }

  assert(!Cond.empty() && "Two-way branch with empty condition!");

  // Two-way Conditional Branch.
  BuildCondBranch(Cond, TBB);
  BuildMI(&MBB, DL, get(Alpha::BR)).addMBB(FBB);
  if (BytesAdded)
    *BytesAdded = 8;
  return 2;
}

void AlphaInstrInfo::copyPhysReg(MachineBasicBlock &MBB,
                                 MachineBasicBlock::iterator MI,
                                 const DebugLoc &DL,
                                 Register DestReg, Register SrcReg,
                                 bool KillSrc, bool RenamableDest,
                                 bool RenamableSrc) const {
  if (Alpha::GPRCRegClass.contains(DestReg, SrcReg)) {
    BuildMI(MBB, MI, DL, get(Alpha::BISr), DestReg)
      .addReg(SrcReg)
      .addReg(SrcReg, getKillRegState(KillSrc));
  } else if (Alpha::F4RCRegClass.contains(DestReg, SrcReg)) {
    BuildMI(MBB, MI, DL, get(Alpha::CPYSS), DestReg)
      .addReg(SrcReg)
      .addReg(SrcReg, getKillRegState(KillSrc));
  } else if (Alpha::F8RCRegClass.contains(DestReg, SrcReg)) {
    BuildMI(MBB, MI, DL, get(Alpha::CPYST), DestReg)
      .addReg(SrcReg)
      .addReg(SrcReg, getKillRegState(KillSrc));
  } else {
    llvm_unreachable("Attempt to copy register that is not GPR or FPR");
  }
}

void
AlphaInstrInfo::storeRegToStackSlot(MachineBasicBlock &MBB,
                                     MachineBasicBlock::iterator MI,
                                     Register SrcReg, bool isKill, int FrameIdx,
                                     const TargetRegisterClass *RC,
                                     Register VReg,
                                     MachineInstr::MIFlag Flags) const {
  DebugLoc DL;
  if (MI != MBB.end()) DL = MI->getDebugLoc();

  // F4RC and F8RC share the exact same physical register set, so
  // F4RCRegClass.hasSubClassEq(&F8RCRegClass) is true. Match exact FP classes
  // so 64-bit F8RC spills always use STT (8 bytes) rather than STS (4 bytes).
  if (RC == &Alpha::F4RCRegClass)
    BuildMI(MBB, MI, DL, get(Alpha::STS))
      .addReg(SrcReg, getKillRegState(isKill))
      .addFrameIndex(FrameIdx).addReg(Alpha::R31)
      .setMIFlag(Flags);
  else if (RC == &Alpha::F8RCRegClass)
    BuildMI(MBB, MI, DL, get(Alpha::STT))
      .addReg(SrcReg, getKillRegState(isKill))
      .addFrameIndex(FrameIdx).addReg(Alpha::R31)
      .setMIFlag(Flags);
  else if (RC == &Alpha::V64RCRegClass || Alpha::GPRCRegClass.hasSubClassEq(RC))
    BuildMI(MBB, MI, DL, get(Alpha::STQ))
      .addReg(SrcReg, getKillRegState(isKill))
      .addFrameIndex(FrameIdx).addReg(Alpha::R31)
      .setMIFlag(Flags);
  else
    llvm_unreachable("Unhandled register class");
}

void
AlphaInstrInfo::loadRegFromStackSlot(MachineBasicBlock &MBB,
                                     MachineBasicBlock::iterator MI,
                                     Register DestReg, int FrameIdx,
                                     const TargetRegisterClass *RC,
                                     Register VReg,
                                     unsigned SubReg,
                                     MachineInstr::MIFlag Flags) const {
  DebugLoc DL;
  if (MI != MBB.end()) DL = MI->getDebugLoc();

  // Match exact FP classes (see storeRegToStackSlot): F4RC and F8RC share the
  // same physical register set, so hasSubClassEq cannot distinguish them.
  if (RC == &Alpha::F4RCRegClass)
    BuildMI(MBB, MI, DL, get(Alpha::LDS), DestReg)
      .addFrameIndex(FrameIdx).addReg(Alpha::R31)
      .setMIFlag(Flags);
  else if (RC == &Alpha::F8RCRegClass)
    BuildMI(MBB, MI, DL, get(Alpha::LDT), DestReg)
      .addFrameIndex(FrameIdx).addReg(Alpha::R31)
      .setMIFlag(Flags);
  else if (RC == &Alpha::V64RCRegClass || Alpha::GPRCRegClass.hasSubClassEq(RC))
    BuildMI(MBB, MI, DL, get(Alpha::LDQ), DestReg)
      .addFrameIndex(FrameIdx).addReg(Alpha::R31)
      .setMIFlag(Flags);
  else
    llvm_unreachable("Unhandled register class");
}

static unsigned AlphaRevCondCode(unsigned Opcode) {
  switch (Opcode) {
  case Alpha::BEQ: return Alpha::BNE;
  case Alpha::BNE: return Alpha::BEQ;
  case Alpha::BGE: return Alpha::BLT;
  case Alpha::BGT: return Alpha::BLE;
  case Alpha::BLE: return Alpha::BGT;
  case Alpha::BLT: return Alpha::BGE;
  case Alpha::BLBC: return Alpha::BLBS;
  case Alpha::BLBS: return Alpha::BLBC;
  case Alpha::FBEQ: return Alpha::FBNE;
  case Alpha::FBNE: return Alpha::FBEQ;
  case Alpha::FBGE: return Alpha::FBLT;
  case Alpha::FBGT: return Alpha::FBLE;
  case Alpha::FBLE: return Alpha::FBGT;
  case Alpha::FBLT: return Alpha::FBGE;
  default:
    llvm_unreachable("Unknown opcode");
  }
  return 0; // Not reached
}

// Branch analysis.
bool AlphaInstrInfo::analyzeBranch(MachineBasicBlock &MBB, MachineBasicBlock *&TBB,
                                   MachineBasicBlock *&FBB,
                                   SmallVectorImpl<MachineOperand> &Cond,
                                   bool AllowModify) const {
  auto PrevNonDebug = [&](MachineBasicBlock::iterator &I) -> bool {
    while (I != MBB.begin()) {
      --I;
      if (!I->isDebugInstr())
        return true;
    }
    return false;
  };

  // If the block has no terminators, it just falls into the block after it.
  MachineBasicBlock::iterator I = MBB.end();
  if (!PrevNonDebug(I))
    return false;
  if (!isUnpredicatedTerminator(*I))
    return false;

  // Get the last instruction in the block.
  MachineInstr *LastInst = &*I;

  // If there is only one terminator instruction, process it.
  if (!PrevNonDebug(I) || !isUnpredicatedTerminator(*I)) {
    if (LastInst->getOpcode() == Alpha::BR) {
      TBB = LastInst->getOperand(0).getMBB();
      return false;
    } else if (getCondBranchInfo(*LastInst, TBB, Cond)) {
      // Block ends with fall-through condbranch.
      return false;
    }
    // Otherwise, don't know what this is.
    return true;
  }

  // Get the instruction before it if it's a terminator.
  MachineInstr *SecondLastInst = &*I;

  // If there are three terminators, we don't know what sort of block this is.
  if (PrevNonDebug(I) && isUnpredicatedTerminator(*I))
    return true;

  // If the block ends with Alpha::BR and Alpha::COND_BRANCH_*, handle it.
  if (LastInst->getOpcode() == Alpha::BR &&
      getCondBranchInfo(*SecondLastInst, TBB, Cond)) {
    FBB = LastInst->getOperand(0).getMBB();
    return false;
  }

  // If the block ends with two Alpha::BRs, handle it.  The second one is not
  // executed, so remove it.
  if (SecondLastInst->getOpcode() == Alpha::BR &&
      LastInst->getOpcode() == Alpha::BR) {
    TBB = SecondLastInst->getOperand(0).getMBB();
    if (AllowModify)
      LastInst->eraseFromParent();
    return false;
  }

  // Otherwise, can't handle this.
  return true;
}

unsigned AlphaInstrInfo::removeBranch(MachineBasicBlock &MBB,
                                      int *BytesRemoved) const {
  auto PrevNonDebug = [&](MachineBasicBlock::iterator &I) -> bool {
    while (I != MBB.begin()) {
      --I;
      if (!I->isDebugInstr())
        return true;
    }
    return false;
  };

  MachineBasicBlock::iterator I = MBB.end();
  if (!PrevNonDebug(I)) {
    if (BytesRemoved)
      *BytesRemoved = 0;
    return 0;
  }
  if (I->getOpcode() != Alpha::BR &&
      I->getOpcode() != Alpha::COND_BRANCH_I &&
      I->getOpcode() != Alpha::COND_BRANCH_F &&
      !isAlphaCondCode(I->getOpcode())) {
    if (BytesRemoved)
      *BytesRemoved = 0;
    return 0;
  }

  // Remove the branch.
  I->eraseFromParent();

  I = MBB.end();
  if (!PrevNonDebug(I) ||
      (I->getOpcode() != Alpha::COND_BRANCH_I &&
       I->getOpcode() != Alpha::COND_BRANCH_F &&
       !isAlphaCondCode(I->getOpcode()))) {
    if (BytesRemoved)
      *BytesRemoved = 4;
    return 1;
  }

  // Remove the branch.
  I->eraseFromParent();
  if (BytesRemoved)
    *BytesRemoved = 8;
  return 2;
}

void AlphaInstrInfo::insertNoop(MachineBasicBlock &MBB, 
                                MachineBasicBlock::iterator MI) const {
  DebugLoc DL;
  BuildMI(MBB, MI, DL, get(Alpha::UNOP));
}

bool AlphaInstrInfo::
reverseBranchCondition(SmallVectorImpl<MachineOperand> &Cond) const {
  assert(Cond.size() == 2 && "Invalid Alpha branch opcode!");
  Cond[0].setImm(AlphaRevCondCode(Cond[0].getImm()));
  return false;
}

bool AlphaInstrInfo::isSchedulingBoundary(const MachineInstr &MI,
                                          const MachineBasicBlock *MBB,
                                          const MachineFunction &MF) const {
  if (MI.getOpcode() == Alpha::SEH_PrologEnd ||
      MI.getOpcode() == Alpha::LDAHg || MI.getOpcode() == Alpha::LDAg ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return true;
  return TargetInstrInfo::isSchedulingBoundary(MI, MBB, MF);
}

/// getGlobalBaseReg - Return a virtual register initialized with the
/// the global base register value. Output instructions required to
/// initialize the register in the function entry block, if necessary.
///
unsigned AlphaInstrInfo::getGlobalBaseReg(MachineFunction *MF) const {
  // Windows NT has no global pointer: COFF REFHI/REFLO pairs hold absolute
  // addresses, which MSVC forms as `ldah rx, sym($31)`.
  if (MF->getSubtarget().getTargetTriple().isOSBinFormatCOFF())
    return Alpha::R31;

  // On ELF, $29 ($gp) is reserved, initialized in the prologue, and reloaded
  // immediately after every call so it always holds the function's $gp.
  return Alpha::R29;
}

/// getGlobalRetAddr - Return a virtual register initialized with the
/// the global base register value. Output instructions required to
/// initialize the register in the function entry block, if necessary.
///
unsigned AlphaInstrInfo::getGlobalRetAddr(MachineFunction *MF) const {
  AlphaMachineFunctionInfo *AlphaFI = MF->getInfo<AlphaMachineFunctionInfo>();
  unsigned GlobalRetAddr = AlphaFI->getGlobalRetAddr();
  if (GlobalRetAddr != 0)
    return GlobalRetAddr;

  // Insert the set of GlobalRetAddr into the first MBB of the function
  MachineBasicBlock &FirstMBB = MF->front();
  MachineBasicBlock::iterator MBBI = FirstMBB.begin();
  MachineRegisterInfo &RegInfo = MF->getRegInfo();
  const TargetInstrInfo *TII = MF->getSubtarget().getInstrInfo();

  GlobalRetAddr = RegInfo.createVirtualRegister(&Alpha::GPRCRegClass);
  BuildMI(FirstMBB, MBBI, DebugLoc(), TII->get(TargetOpcode::COPY),
          GlobalRetAddr)
      .addReg(Alpha::R26)
      .setMIFlag(MachineInstr::FrameSetup);
  RegInfo.addLiveIn(Alpha::R26);

  AlphaFI->setGlobalRetAddr(GlobalRetAddr);
  return GlobalRetAddr;
}
