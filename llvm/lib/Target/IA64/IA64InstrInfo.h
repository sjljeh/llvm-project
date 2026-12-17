//===-- IA64InstrInfo.h - IA-64 Instruction Information ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Declares the IA-64 (Intel Itanium) implementation of TargetInstrInfo,
// including register copies, stack spill/reload pseudos, branch analysis, and
// EPIC predication hooks.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64INSTRINFO_H
#define LLVM_LIB_TARGET_IA64_IA64INSTRINFO_H

#include "IA64RegisterInfo.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/CodeGen/TargetInstrInfo.h"

#define GET_INSTRINFO_HEADER
#include "IA64GenInstrInfo.inc"

namespace llvm {

class IA64Subtarget;

class IA64InstrInfo : public IA64GenInstrInfo {
  const IA64RegisterInfo RI;
  const IA64Subtarget &Subtarget;

public:
  explicit IA64InstrInfo(const IA64Subtarget &STI);

  const IA64RegisterInfo &getRegisterInfo() const { return RI; }

  const TargetRegisterClass *
  getInlineAsmMemoryOperandRegClass(InlineAsm::ConstraintCode C) const override {
    return &IA64::GRRegClass;
  }

  Register isLoadFromStackSlot(const MachineInstr &MI,
                               int &FrameIndex) const override;
  Register isStoreToStackSlot(const MachineInstr &MI,
                              int &FrameIndex) const override;

  void copyPhysReg(MachineBasicBlock &MBB, MachineBasicBlock::iterator MI,
                   const DebugLoc &DL, Register DestReg, Register SrcReg,
                   bool KillSrc, bool RenamableDest = false,
                   bool RenamableSrc = false) const override;

  void storeRegToStackSlot(
      MachineBasicBlock &MBB, MachineBasicBlock::iterator MBBI, Register SrcReg,
      bool isKill, int FrameIndex, const TargetRegisterClass *RC, Register VReg,
      MachineInstr::MIFlag Flags = MachineInstr::NoFlags) const override;

  void loadRegFromStackSlot(
      MachineBasicBlock &MBB, MachineBasicBlock::iterator MBBI,
      Register DestReg, int FrameIndex, const TargetRegisterClass *RC,
      Register VReg, unsigned SubReg = 0,
      MachineInstr::MIFlag Flags = MachineInstr::NoFlags) const override;

  bool analyzeBranch(MachineBasicBlock &MBB, MachineBasicBlock *&TBB,
                     MachineBasicBlock *&FBB,
                     SmallVectorImpl<MachineOperand> &Cond,
                     bool AllowModify = false) const override;

  unsigned insertBranch(MachineBasicBlock &MBB, MachineBasicBlock *TBB,
                        MachineBasicBlock *FBB, ArrayRef<MachineOperand> Cond,
                        const DebugLoc &DL,
                        int *BytesAdded = nullptr) const override;

  unsigned removeBranch(MachineBasicBlock &MBB,
                        int *BytesRemoved = nullptr) const override;

  bool
  reverseBranchCondition(SmallVectorImpl<MachineOperand> &Cond) const override;

  // EPIC predication and GP-preservation helpers.
  static bool isDualComplementCompare(const MachineInstr &MI);
  static bool instrClobbersPredReg(const MachineInstr &MI, MCRegister PReg,
                                   const TargetRegisterInfo *TRI);
  static bool
  callClobbersGP(const MachineInstr &MI, const IA64Subtarget &STI,
                 DenseMap<const Function *, bool> *CalleeCache = nullptr);
  static unsigned getCheckClrBaseOpcode(unsigned CheckClrOpc);
  static unsigned getSpecLoadCheckClrOpcode(unsigned SpecLoadOpc);
  static bool isPureIUnitALU(unsigned Opc);

  bool isPredicated(const MachineInstr &MI) const override;
  bool isPredicable(const MachineInstr &MI) const override;
  bool hasPredicatePartitionGraph() const override { return true; }
  bool enableHyperblockIfConversion() const override { return true; }
  bool isCallPredicable(const MachineInstr &MI) const override;
  bool isPredRegCalleeSaved(const MachineFunction &MF,
                            MCRegister PReg) const override;
  ArrayRef<MCPhysReg> getScratchPredicatePool() const override;
  unsigned getBranchMispredictPenalty() const override { return 6; }
  bool canFoldToParallelOrAndCm(const MachineInstr &CmpMI,
                                MCRegister CondPred,
                                bool InvertCond = false) const override;
  bool foldToParallelOrAndCm(MachineInstr &CmpMI, MCRegister CondPred,
                             MCRegister TargetTruePred,
                             MCRegister TargetFalsePred,
                             MCRegister QualPred,
                             bool InvertCond = false) const override;
  bool canFoldToParallelCmp(const MachineInstr &CmpMI, MCRegister CondPred,
                            bool InvertCond = false,
                            IA64::ParallelCmpKind Kind =
                                IA64::ParCmpOrAndCm) const;
  bool foldToParallelCmp(MachineInstr &CmpMI, MCRegister CondPred,
                         IA64::ParallelCmpKind Kind, MCRegister TargetTruePred,
                         MCRegister TargetFalsePred, MCRegister QualPred,
                         bool InvertCond = false) const;
  static bool isParallelCmpPseudo(unsigned Opc);
  bool expandParallelCmpPseudo(MachineInstr &MI) const;
  bool canUpgradeSinglePredParCmpToOrAndCm(const MachineInstr &MI,
                                           MCRegister MainPred) const;
  bool upgradeSinglePredParCmpToOrAndCm(MachineInstr &MI, MCRegister MainPred,
                                        MCRegister CompPred) const;
  bool enableRegionScheduling() const override { return true; }
  bool isSafeMemoryAddress(const MachineInstr &LoadMI,
                           const MachineFunction &MF) const override;
  bool canSpeculateLoad(const MachineInstr &LoadMI,
                        SpecLoadKind Kind) const override;
  bool canAdvanceLoadAcrossStore(const MachineInstr &LoadMI,
                                 const MachineInstr &StoreMI,
                                 AAResults *AA) const override;
  unsigned getMaxActiveDataSpecLoads() const override { return 8; }
  bool convertToSpeculativeLoad(MachineInstr &LoadMI,
                                SpecLoadKind Kind) const override;
  SpeculativeCheckInfo
  createSpeculativeCheck(MachineBasicBlock &HomeBB,
                         MachineBasicBlock::iterator HomePos,
                         MachineInstr &SpecLoadMI, SpecLoadKind Kind,
                         ArrayRef<Register> LiveSliceRegs) const override;
  Register getSpecLoadBaseReg(const MachineInstr &LoadMI) const override;
  bool rewriteSpecLoadBaseReg(MachineInstr &LoadMI, Register OldBase,
                              Register NewBase) const override;
  SpeculativeCheckInfo
  createSpeculativeCheckWithBase(MachineBasicBlock &HomeBB,
                                 MachineBasicBlock::iterator HomePos,
                                 MachineInstr &SpecLoadMI, SpecLoadKind Kind,
                                 Register CheckBaseReg) const override;
  bool canSpeculateDependentALU(const MachineInstr &AluMI,
                                const MachineInstr &LoadMI,
                                Register LoadDstReg) const override;
  SpeculativeCheckInfo
  createSpeculativeChainCheck(MachineBasicBlock &HomeBB,
                              MachineBasicBlock::iterator HomePos,
                              MachineInstr &SpecLoadMI, MachineInstr &SpecAluMI,
                              SpecLoadKind Kind) const override;
  bool canSpeculateAddrLoadChain(const MachineInstr &AddrMI,
                                 const MachineInstr &LoadMI,
                                 Register CheckedBaseReg) const override;
  SpeculativeCheckInfo
  createSpeculativeAddrLoadCheck(MachineBasicBlock &HomeBB,
                                 MachineBasicBlock::iterator HomePos,
                                 MachineInstr &SpecAddrMI,
                                 MachineInstr &SpecLoadMI,
                                 Register CheckedBaseReg,
                                 SpecLoadKind Kind) const override;
  bool isSafeToSpeculateALU(const MachineInstr &MI) const override;
  unsigned
  getRegionSchedPressureLimit(const MachineFunction &MF) const override {
    return 44;
  }
  unsigned getEarlyTailDupSize(const MachineFunction &MF) const override;
  Register extractPredicate(const MachineInstr &MI,
                            bool &IsInverted) const override;
  PredicateDefInfo
  analyzeComparePredicate(const MachineInstr &MI) const override;
  bool isUncondPredicateDef(const MachineInstr &MI) const override;
  bool isParallelPredicateDef(const MachineInstr &MI) const override;
  bool isPredicateBarrier(const MachineInstr &MI) const override;
  bool canPredicateBranchCond(ArrayRef<MachineOperand> Cond) const override;
  bool PredicateInstruction(MachineInstr &MI,
                            ArrayRef<MachineOperand> Pred) const override;
  bool SubsumesPredicate(ArrayRef<MachineOperand> Pred1,
                         ArrayRef<MachineOperand> Pred2) const override;
  bool ClobbersPredicate(MachineInstr &MI, std::vector<MachineOperand> &Pred,
                         bool SkipDead) const override;
  unsigned getPredicationCost(const MachineInstr &MI) const override;
  bool isProfitableToIfCvt(MachineBasicBlock &MBB, unsigned NumCycles,
                           unsigned ExtraPredCycles,
                           BranchProbability Probability) const override;
  bool isProfitableToIfCvt(MachineBasicBlock &TMBB, unsigned NumTCycles,
                           unsigned ExtraTCycles, MachineBasicBlock &FMBB,
                           unsigned NumFCycles, unsigned ExtraFCycles,
                           BranchProbability Probability) const override;
  bool isProfitableToDupForIfCvt(MachineBasicBlock &MBB, unsigned NumCycles,
                                 BranchProbability Probability) const override;

  // Software pipelining (Swing Modulo Scheduling) hooks.
  std::unique_ptr<PipelinerLoopInfo>
  analyzeLoopForPipelining(MachineBasicBlock *LoopBB) const override;
  DFAPacketizer *
  CreateTargetScheduleState(const TargetSubtargetInfo &STI) const override;
  std::optional<unsigned>
  getOperandLatency(const InstrItineraryData *ItinData,
                    const MachineInstr &DefMI, unsigned DefIdx,
                    const MachineInstr &UseMI, unsigned UseIdx) const override;

  void insertNoop(MachineBasicBlock &MBB,
                  MachineBasicBlock::iterator MI) const override;
  MCInst getNop() const override;

  bool isAsCheapAsAMove(const MachineInstr &MI) const override;
  bool isIgnorableUse(const MachineInstr &MI, unsigned OpIdx) const override;

  bool expandPostRAPseudo(MachineInstr &MI) const override;

  unsigned getInstSizeInBytes(const MachineInstr &MI) const override;
  bool isSchedulingBoundary(const MachineInstr &MI,
                            const MachineBasicBlock *MBB,
                            const MachineFunction &MF) const override;

protected:
  bool isReMaterializableImpl(const MachineInstr &MI) const override;
};

/// Analyze a single-BB counted or while loop for IA-64 hardware rotating-
/// register software pipelining (br.ctop / br.wtop) via MachinePipeliner.
std::unique_ptr<TargetInstrInfo::PipelinerLoopInfo>
createIA64PipelinerLoopInfo(MachineBasicBlock &LoopBB, const IA64InstrInfo &TII,
                            const IA64Subtarget &STI);

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64INSTRINFO_H
