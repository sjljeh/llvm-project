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
#include <algorithm>
#include <cstdlib>

#define GET_INSTRINFO_CTOR_DTOR
#include "AlphaGenInstrInfo.inc"
using namespace llvm;

AlphaInstrInfo::AlphaInstrInfo(const AlphaSubtarget &STI)
  : AlphaGenInstrInfo(STI, RI, Alpha::ADJUSTSTACKUP, Alpha::ADJUSTSTACKDOWN),
    STI(STI), RI(*this) {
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
  case Alpha::JSR:
    // On ELF, JSR is followed by a 2-instruction ldah/lda !gpdisp GP reload.
    return MI.getParent()
                   ->getParent()
                   ->getSubtarget<AlphaSubtarget>()
                   .getTargetTriple()
                   .isOSBinFormatELF()
               ? 12
               : 4;
  case Alpha::CATCHRET:
  case Alpha::CLEANUPRET:
  case Alpha::TCRETURNdi:
  case Alpha::TCRETURNri:
    return 4;
  case Alpha::SELECT_I_F4:
  case Alpha::SELECT_I_F8:
    return 12;
  case Alpha::CAS32:
  case Alpha::CAS64:
    return 28;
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
    return 20;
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
    return 24;
  case Alpha::PROBED_ALLOCA_NT:
  case Alpha::NT_PROBE_STACK:
    return 32;
  default:
    return MI.getDesc().getSize();
  }
}

bool AlphaInstrInfo::isReMaterializableImpl(const MachineInstr &MI) const {
  // GOT literal loads (ldq $ra, sym($gp) !literal) read immutable GOT entries.
  if (MI.getOpcode() == Alpha::LDQl)
    return true;
  return TargetInstrInfo::isReMaterializableImpl(MI);
}

bool AlphaInstrInfo::isAsCheapAsAMove(const MachineInstr &MI) const {
  switch (MI.getOpcode()) {
  case Alpha::LDA:
  case Alpha::LDAH:
  case Alpha::ADDQi:
  case Alpha::SUBQi:
  case Alpha::ADDLi:
  case Alpha::SUBLi:
  case Alpha::S4ADDQi:
  case Alpha::S8ADDQi:
  case Alpha::S4SUBQi:
  case Alpha::S8SUBQi:
  case Alpha::S4ADDLi:
  case Alpha::S8ADDLi:
  case Alpha::S4SUBLi:
  case Alpha::S8SUBLi:
  case Alpha::BISi:
  case Alpha::ANDi:
  case Alpha::BICi:
  case Alpha::ORNOTi:
  case Alpha::XORi:
  case Alpha::EQVi:
  case Alpha::SLi:
  case Alpha::SRLi:
  case Alpha::SRAi:
  case Alpha::ZAPi:
  case Alpha::ZAPNOTi:
  case Alpha::EXTBLi:
  case Alpha::EXTWLi:
  case Alpha::EXTLLi:
  case Alpha::INSBLi:
  case Alpha::INSWLi:
  case Alpha::INSLLi:
  case Alpha::SEXTB:
  case Alpha::SEXTW:
  case Alpha::CMPEQi:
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
      if (AllowModify && MBB.isLayoutSuccessor(TBB)) {
        LastInst->eraseFromParent();
        TBB = nullptr;
      }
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

static unsigned getRevCMovOpcode(unsigned Opc) {
  switch (Opc) {
  case Alpha::CMOVEQr:  return Alpha::CMOVNEr;
  case Alpha::CMOVNEr:  return Alpha::CMOVEQr;
  case Alpha::CMOVLTr:  return Alpha::CMOVGEr;
  case Alpha::CMOVGEr:  return Alpha::CMOVLTr;
  case Alpha::CMOVLEr:  return Alpha::CMOVGTr;
  case Alpha::CMOVGTr:  return Alpha::CMOVLEr;
  case Alpha::CMOVLBCr: return Alpha::CMOVLBSr;
  case Alpha::CMOVLBSr: return Alpha::CMOVLBCr;
  case Alpha::FCMOVEQS: return Alpha::FCMOVNES;
  case Alpha::FCMOVNES: return Alpha::FCMOVEQS;
  case Alpha::FCMOVLTS: return Alpha::FCMOVGES;
  case Alpha::FCMOVGES: return Alpha::FCMOVLTS;
  case Alpha::FCMOVLES: return Alpha::FCMOVGTS;
  case Alpha::FCMOVGTS: return Alpha::FCMOVLES;
  case Alpha::FCMOVEQT: return Alpha::FCMOVNET;
  case Alpha::FCMOVNET: return Alpha::FCMOVEQT;
  case Alpha::FCMOVLTT: return Alpha::FCMOVGET;
  case Alpha::FCMOVGET: return Alpha::FCMOVLTT;
  case Alpha::FCMOVLET: return Alpha::FCMOVGTT;
  case Alpha::FCMOVGTT: return Alpha::FCMOVLET;
  default:
    return 0;
  }
}

static bool isAlphaIntCMovR(unsigned Opc) {
  switch (Opc) {
  case Alpha::CMOVEQr:
  case Alpha::CMOVNEr:
  case Alpha::CMOVLTr:
  case Alpha::CMOVGEr:
  case Alpha::CMOVLEr:
  case Alpha::CMOVGTr:
  case Alpha::CMOVLBCr:
  case Alpha::CMOVLBSr:
    return true;
  default:
    return false;
  }
}

static bool isAlphaFPCMov(unsigned Opc) {
  switch (Opc) {
  case Alpha::FCMOVEQS:
  case Alpha::FCMOVNES:
  case Alpha::FCMOVLTS:
  case Alpha::FCMOVGES:
  case Alpha::FCMOVLES:
  case Alpha::FCMOVGTS:
  case Alpha::FCMOVEQT:
  case Alpha::FCMOVNET:
  case Alpha::FCMOVLTT:
  case Alpha::FCMOVGET:
  case Alpha::FCMOVLET:
  case Alpha::FCMOVGTT:
    return true;
  default:
    return false;
  }
}

bool AlphaInstrInfo::findCommutedOpIndices(const MachineInstr &MI,
                                           unsigned &SrcOpIdx1,
                                           unsigned &SrcOpIdx2) const {
  unsigned Opc = MI.getOpcode();
  if (isAlphaIntCMovR(Opc))
    return fixCommutedOpIndices(SrcOpIdx1, SrcOpIdx2, 2, 3);
  if (isAlphaFPCMov(Opc))
    return fixCommutedOpIndices(SrcOpIdx1, SrcOpIdx2, 1, 2);
  return TargetInstrInfo::findCommutedOpIndices(MI, SrcOpIdx1, SrcOpIdx2);
}

MachineInstr *AlphaInstrInfo::commuteInstructionImpl(MachineInstr &MI,
                                                     bool NewMI,
                                                     unsigned OpIdx1,
                                                     unsigned OpIdx2) const {
  if (unsigned RevOpc = getRevCMovOpcode(MI.getOpcode())) {
    MachineInstr *CommutedMI =
        TargetInstrInfo::commuteInstructionImpl(MI, NewMI, OpIdx1, OpIdx2);
    if (CommutedMI)
      CommutedMI->setDesc(get(RevOpc));
    return CommutedMI;
  }
  return TargetInstrInfo::commuteInstructionImpl(MI, NewMI, OpIdx1, OpIdx2);
}

static unsigned getCMovOpcodeForBranch(unsigned BrOpc, bool IsF4) {
  switch (BrOpc) {
  case Alpha::BEQ:  return Alpha::CMOVEQr;
  case Alpha::BNE:  return Alpha::CMOVNEr;
  case Alpha::BLT:  return Alpha::CMOVLTr;
  case Alpha::BLE:  return Alpha::CMOVLEr;
  case Alpha::BGT:  return Alpha::CMOVGTr;
  case Alpha::BGE:  return Alpha::CMOVGEr;
  case Alpha::BLBC: return Alpha::CMOVLBCr;
  case Alpha::BLBS: return Alpha::CMOVLBSr;
  case Alpha::FBEQ: return IsF4 ? Alpha::FCMOVEQS : Alpha::FCMOVEQT;
  case Alpha::FBNE: return IsF4 ? Alpha::FCMOVNES : Alpha::FCMOVNET;
  case Alpha::FBLT: return IsF4 ? Alpha::FCMOVLTS : Alpha::FCMOVLTT;
  case Alpha::FBLE: return IsF4 ? Alpha::FCMOVLES : Alpha::FCMOVLET;
  case Alpha::FBGT: return IsF4 ? Alpha::FCMOVGTS : Alpha::FCMOVGTT;
  case Alpha::FBGE: return IsF4 ? Alpha::FCMOVGES : Alpha::FCMOVGET;
  default:
    return 0;
  }
}

bool AlphaInstrInfo::canInsertSelect(const MachineBasicBlock &MBB,
                                     ArrayRef<MachineOperand> Cond,
                                     Register DstReg, Register TrueReg,
                                     Register FalseReg,
                                     SelectExpansion &Exp) const {
  if (Cond.size() != 2 || !Cond[0].isImm() || !Cond[1].isReg())
    return false;
  if (!DstReg.isVirtual() || !TrueReg.isVirtual() || !FalseReg.isVirtual())
    return false;

  unsigned BrOpc = static_cast<unsigned>(Cond[0].getImm());
  Register CondReg = Cond[1].getReg();
  const MachineRegisterInfo &MRI = MBB.getParent()->getRegInfo();

  if (isAlphaIntCondCode(BrOpc)) {
    const TargetRegisterClass *RC = RI.getCommonSubClass(
        MRI.getRegClass(TrueReg), MRI.getRegClass(FalseReg));
    if (!RC || !Alpha::GPRCRegClass.hasSubClassEq(RC) ||
        !Alpha::GPRCRegClass.hasSubClassEq(MRI.getRegClass(DstReg)))
      return false;
    if (CondReg.isVirtual() &&
        !Alpha::GPRCRegClass.hasSubClassEq(MRI.getRegClass(CondReg)))
      return false;
    // Alpha cmov* latency is 2 cycles on EV4/EV5/EV6+ (cracked into 2 uops on
    // EV6/EV7/EV8 per Compaq 21264 CWG Section 2.5.2).
    Exp.CondCycles = 2;
    Exp.TrueCycles = 2;
    Exp.FalseCycles = 2;
    Exp.NumInsts = STI.getSchedModel().isOutOfOrder() ? 2 : 1;
    return true;
  }

  if (isAlphaFloatCondCode(BrOpc)) {
    // F4RC and F8RC share the same physical register set, so compare exact RC
    // pointers to avoid mixing S_floating and T_floating values.
    const TargetRegisterClass *DstRC = MRI.getRegClass(DstReg);
    const TargetRegisterClass *TrueRC = MRI.getRegClass(TrueReg);
    const TargetRegisterClass *FalseRC = MRI.getRegClass(FalseReg);
    if (DstRC != TrueRC || DstRC != FalseRC)
      return false;
    if (DstRC != &Alpha::F4RCRegClass && DstRC != &Alpha::F8RCRegClass)
      return false;
    if (CondReg.isVirtual() && MRI.getRegClass(CondReg) != &Alpha::F8RCRegClass)
      return false;
    // EV6/EV7/EV8 crack fcmov* into 2 uops with 8-cycle latency (4c on EV5,
    // 6c on EV4).
    int Lat = STI.getSchedModel().isOutOfOrder()
                  ? 8
                  : (STI.hasEV5LASTrap() ? 4 : 6);
    Exp.CondCycles = Lat;
    Exp.TrueCycles = Lat;
    Exp.FalseCycles = Lat;
    Exp.NumInsts = STI.getSchedModel().isOutOfOrder() ? 2 : 1;
    return true;
  }

  return false;
}

void AlphaInstrInfo::insertSelect(MachineBasicBlock &MBB,
                                  MachineBasicBlock::iterator I,
                                  const DebugLoc &DL, Register DstReg,
                                  ArrayRef<MachineOperand> Cond,
                                  Register TrueReg, Register FalseReg) const {
  assert(Cond.size() == 2 && "Invalid Alpha Cond array");
  unsigned BrOpc = static_cast<unsigned>(Cond[0].getImm());
  Register CondReg = Cond[1].getReg();
  const MachineRegisterInfo &MRI = MBB.getParent()->getRegInfo();
  bool IsF4 = MRI.getRegClass(DstReg) == &Alpha::F4RCRegClass;
  unsigned CMovOpc = getCMovOpcodeForBranch(BrOpc, IsF4);
  assert(CMovOpc && "Unsupported branch condition for Alpha select");

  if (isAlphaIntCondCode(BrOpc)) {
    // OForm4 operand order: ($RDEST, $RCOND, $RTRUE, $RFALSE), $RFALSE=$RDEST.
    BuildMI(MBB, I, DL, get(CMovOpc), DstReg)
        .addReg(CondReg)
        .addReg(TrueReg)
        .addReg(FalseReg);
  } else {
    // FPForm4 operand order: ($RDEST, $RFALSE, $RTRUE, $RCOND), $RFALSE=$RDEST.
    BuildMI(MBB, I, DL, get(CMovOpc), DstReg)
        .addReg(FalseReg)
        .addReg(TrueReg)
        .addReg(CondReg);
  }
}

bool AlphaInstrInfo::isAssociativeAndCommutative(const MachineInstr &Inst,
                                                 bool Invert) const {
  if (Invert)
    return false;
  switch (Inst.getOpcode()) {
  case Alpha::ADDQr:
  case Alpha::ADDLr:
  case Alpha::MULQr:
  case Alpha::MULLr:
  case Alpha::ANDr:
  case Alpha::BISr:
  case Alpha::XORr:
    return true;
  case Alpha::ADDS:
  case Alpha::ADDT:
  case Alpha::MULS:
  case Alpha::MULT:
    return Inst.getFlag(MachineInstr::FmReassoc) &&
           Inst.getFlag(MachineInstr::FmNsz);
  default:
    return false;
  }
}

bool AlphaInstrInfo::getMachineCombinerPatterns(
    MachineInstr &Root, SmallVectorImpl<unsigned> &Patterns,
    bool DoRegPressureReduce) const {
  return TargetInstrInfo::getMachineCombinerPatterns(Root, Patterns,
                                                     DoRegPressureReduce);
}

static unsigned getAlphaMemAccessSize(unsigned Opc) {
  switch (Opc) {
  case Alpha::LDBU:
  case Alpha::STB:
    return 1;
  case Alpha::LDWU:
  case Alpha::STW:
    return 2;
  case Alpha::LDL:
  case Alpha::STL:
  case Alpha::LDS:
  case Alpha::STS:
    return 4;
  case Alpha::LDQ:
  case Alpha::STQ:
  case Alpha::LDT:
  case Alpha::STT:
    return 8;
  default:
    return 0;
  }
}

bool AlphaInstrInfo::getMemOperandsWithOffsetWidth(
    const MachineInstr &MI, SmallVectorImpl<const MachineOperand *> &BaseOps,
    int64_t &Offset, bool &OffsetIsScalable, LocationSize &Width) const {
  unsigned Size = getAlphaMemAccessSize(MI.getOpcode());
  if (!Size || MI.getNumOperands() < 3)
    return false;
  const MachineOperand &DispOp = MI.getOperand(1);
  const MachineOperand &BaseOp = MI.getOperand(2);
  if (!DispOp.isImm() || !BaseOp.isReg())
    return false;
  BaseOps.push_back(&BaseOp);
  Offset = DispOp.getImm();
  OffsetIsScalable = false;
  Width = LocationSize::precise(Size);
  return true;
}

bool AlphaInstrInfo::shouldClusterMemOps(
    ArrayRef<const MachineOperand *> BaseOps1, int64_t Offset1,
    bool OffsetIsScalable1, ArrayRef<const MachineOperand *> BaseOps2,
    int64_t Offset2, bool OffsetIsScalable2, unsigned ClusterSize,
    unsigned NumBytes) const {
  if (BaseOps1.size() != 1 || BaseOps2.size() != 1)
    return false;
  if (!BaseOps1.front()->isIdenticalTo(*BaseOps2.front()))
    return false;

  // Compaq 21264/21364 CWG Section 3.8: cluster loads with loads and stores
  // with stores within the same cache block, capping ClusterSize at 4 to
  // avoid excess register pressure and Dcache fill-burst stalls.
  unsigned LineSize = STI.getCacheLineSize();
  return ClusterSize <= 4 &&
         static_cast<uint64_t>(std::abs(Offset1 - Offset2)) < LineSize;
}

bool AlphaInstrInfo::areMemAccessesTriviallyDisjoint(
    const MachineInstr &MIa, const MachineInstr &MIb) const {
  assert(MIa.mayLoadOrStore() && "MIa must be a load or store.");
  assert(MIb.mayLoadOrStore() && "MIb must be a load or store.");

  if (MIa.hasUnmodeledSideEffects() || MIb.hasUnmodeledSideEffects() ||
      MIa.hasOrderedMemoryRef() || MIb.hasOrderedMemoryRef())
    return false;

  SmallVector<const MachineOperand *, 2> BaseOpsA, BaseOpsB;
  int64_t OffsetA = 0, OffsetB = 0;
  bool ScalableA = false, ScalableB = false;
  LocationSize WidthA = LocationSize::precise(0);
  LocationSize WidthB = LocationSize::precise(0);

  if (getMemOperandsWithOffsetWidth(MIa, BaseOpsA, OffsetA, ScalableA,
                                    WidthA) &&
      getMemOperandsWithOffsetWidth(MIb, BaseOpsB, OffsetB, ScalableB,
                                    WidthB) &&
      BaseOpsA.size() == 1 && BaseOpsB.size() == 1 &&
      BaseOpsA[0]->isIdenticalTo(*BaseOpsB[0])) {
    int64_t LowOff = std::min(OffsetA, OffsetB);
    int64_t HighOff = std::max(OffsetA, OffsetB);
    LocationSize LowWidth = (LowOff == OffsetA) ? WidthA : WidthB;
    if (LowWidth.hasValue() &&
        LowOff + static_cast<int64_t>(LowWidth.getValue()) <= HighOff)
      return true;
  }

  return false;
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
