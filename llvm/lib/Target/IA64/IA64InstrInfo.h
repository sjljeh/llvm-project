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
#include "llvm/CodeGen/TargetInstrInfo.h"

#define GET_INSTRINFO_HEADER
#include "IA64GenInstrInfo.inc"

namespace llvm {

class IA64Subtarget;
class MachineBranchProbabilityInfo;

class IA64InstrInfo : public IA64GenInstrInfo {
  const IA64RegisterInfo RI;
  [[maybe_unused]] const IA64Subtarget &Subtarget;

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

  bool isIgnorableUse(const MachineInstr &MI, unsigned OpIdx) const override;

protected:
  bool isReMaterializableImpl(const MachineInstr &MI) const override;

public:

  void copyPhysReg(MachineBasicBlock &MBB, MachineBasicBlock::iterator MI,
                   const DebugLoc &DL, Register DestReg, Register SrcReg,
                   bool KillSrc, bool RenamableDest = false,
                   bool RenamableSrc = false) const override;

  bool expandPostRAPseudo(MachineInstr &MI) const override;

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

  /// Select microarchitecture- and probability-aware direct branch opcodes
  /// (`.sptk`/`.spnt`/`.dptk`/`.dpnt` and `.few`/`.many`).
  unsigned
  selectUncondBranchOpcode(const MachineBasicBlock *TargetMBB) const;
  unsigned selectCondBranchOpcode(
      const MachineBasicBlock &SrcMBB, const MachineBasicBlock *TargetMBB,
      const MachineBranchProbabilityInfo *MBPI = nullptr) const;
  unsigned selectCloopBranchOpcode(const MachineBasicBlock *TargetMBB) const;
  unsigned selectCtopBranchOpcode(const MachineBasicBlock *TargetMBB) const;

  // Long branch relaxation (`br` -> `brl`) hooks for BranchRelaxationPass.
  MachineBasicBlock *getBranchDestBlock(const MachineInstr &MI) const override;
  bool isBranchOffsetInRange(unsigned BranchOpc,
                             int64_t BrOffset) const override;
  void insertIndirectBranch(MachineBasicBlock &MBB,
                            MachineBasicBlock &NewDestBB,
                            MachineBasicBlock &RestoreBB, const DebugLoc &DL,
                            int64_t BrOffset = 0,
                            RegScavenger *RS = nullptr) const override;

  // EPIC predication & control speculation hooks.
  static bool isDualComplementCompare(const MachineInstr &MI);
  static bool isPairedOrAndcmCompare(const MachineInstr &MI,
                                     const TargetRegisterInfo *TRI);
  static unsigned getUncCompareOpcode(unsigned Opc);
  static bool instrClobbersPredReg(const MachineInstr &MI, MCRegister PReg,
                                   const TargetRegisterInfo *TRI);
  /// Convert a non-speculative scalar load opcode (`ld{1,2,4,8}` /
  /// `ldf{s,d,e,8}`, preserving `.nt1`/`.nta` hints) to its `.s` speculative
  /// counterpart, or return 0 if not convertible.
  static unsigned getSpeculativeLoadOpcode(unsigned Opc);
  /// Convert a `.s` speculative scalar load opcode back to its non-speculative
  /// counterpart (preserving `.nt1`/`.nta` hints), or return 0 if not a `.s`
  /// scalar load.
  static unsigned getNonSpeculativeLoadOpcode(unsigned Opc);

  bool isPredicated(const MachineInstr &MI) const override;
  bool isPredicable(const MachineInstr &MI) const override;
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
  unsigned getTailDuplicateSize(CodeGenOptLevel OptLevel) const override;

  // Generic hyperblock / superblock hooks.
  HyperblockConfig
  getHyperblockConfig(const MachineFunction &MF) const override;
  SuperblockHoistConfig
  getSuperblockHoistConfig(const MachineFunction &MF) const override;
  unsigned estimateBlockResourceCycles(
      const MachineBasicBlock &MBB,
      ArrayRef<const MachineInstr *> ExtraInsts = {}) const override;
  bool hasAvailablePredicateReg(const MachineBasicBlock &MBB,
                                const LivePhysRegs &LiveAtEnd,
                                unsigned NeededPreds) const override;
  bool extractInstrPredicate(const MachineInstr &MI,
                             SmallVectorImpl<MachineOperand> &Pred) const override;
  bool arePredicatesMutuallyExclusive(
      ArrayRef<MachineOperand> Pred1, ArrayRef<MachineOperand> Pred2,
      const MachineBasicBlock &MBB,
      MachineBasicBlock::const_iterator BeforeIt) const override;
  bool canPromotePredicatedInstr(
      const MachineInstr &MI, ArrayRef<MachineOperand> CurPred,
      ArrayRef<MachineOperand> NewPred) const override;
  bool promotePredicatedInstr(MachineInstr &MI,
                              ArrayRef<MachineOperand> NewPred) const override;
  bool canCombineExitCondition(
      const MachineBasicBlock &HeadMBB, const MachineBasicBlock &ArmMBB,
      ArrayRef<MachineOperand> ArmCond, ArrayRef<MachineOperand> ExitCond,
      const LivePhysRegs &LiveAtHeadEnd) const override;
  bool materializeCombinedExitCondition(
      MachineBasicBlock &HeadMBB, ArrayRef<MachineOperand> ArmCond,
      ArrayRef<MachineOperand> ExitCond,
      SmallVectorImpl<MachineOperand> &CombinedExitCond,
      const DebugLoc &DL) const override;
  bool isSafeToHoistAcrossBranch(const MachineInstr &MI,
                                 const MachineBasicBlock &SrcMBB,
                                 const MachineBasicBlock &DstMBB,
                                 bool WillPredicate,
                                 ArrayRef<MachineOperand> Cond) const override;
  const TargetRegisterClass *
  getSuperblockHoistScratchRC(const MachineFunction &MF, const MachineInstr &MI,
                              MCRegister OrigReg) const override;
  bool isSafeReservedDefForSuperblockHoist(
      MCRegister Reg, const MachineInstr &MI, const MachineBasicBlock &SrcMBB,
      const MachineBasicBlock &DstMBB,
      const MachineBasicBlock &SideExitMBB) const override;

  // Memory addressing, disjointness & clustering hooks.
  bool isPostIncrement(const MachineInstr &MI) const override;
  bool getMemOperandsWithOffsetWidth(
      const MachineInstr &MI, SmallVectorImpl<const MachineOperand *> &BaseOps,
      int64_t &Offset, bool &OffsetIsScalable,
      LocationSize &Width) const override;
  bool areMemAccessesTriviallyDisjoint(const MachineInstr &MIa,
                                       const MachineInstr &MIb) const override;
  bool shouldClusterMemOps(ArrayRef<const MachineOperand *> BaseOps1,
                           int64_t Offset1, bool OffsetIsScalable1,
                           ArrayRef<const MachineOperand *> BaseOps2,
                           int64_t Offset2, bool OffsetIsScalable2,
                           unsigned ClusterSize,
                           unsigned NumBytes) const override;

  // Software pipelining (Swing Modulo Scheduling) hook.
  std::unique_ptr<PipelinerLoopInfo>
  analyzeLoopForPipelining(MachineBasicBlock *LoopBB) const override;

  // Commutation & SSA MachineCombiner ILP hooks.
  bool findCommutedOpIndices(const MachineInstr &MI, unsigned &SrcOpIdx1,
                             unsigned &SrcOpIdx2) const override;
  MachineInstr *commuteInstructionImpl(MachineInstr &MI, bool NewMI,
                                       unsigned OpIdx1,
                                       unsigned OpIdx2) const override;

  bool useMachineCombiner() const override { return true; }
  int getExtendResourceLenLimit() const override { return 1; }
  bool isAssociativeAndCommutative(const MachineInstr &Inst,
                                   bool Invert = false) const override;
  std::optional<unsigned> getInverseOpcode(unsigned Opcode) const override;
  CombinerObjective getCombinerObjective(unsigned Pattern) const override;
  bool getMachineCombinerPatterns(MachineInstr &Root,
                                  SmallVectorImpl<unsigned> &Patterns,
                                  bool DoRegPressureReduce) const override;
  void genAlternativeCodeSequence(
      MachineInstr &Root, unsigned Pattern,
      SmallVectorImpl<MachineInstr *> &InsInstrs,
      SmallVectorImpl<MachineInstr *> &DelInstrs,
      DenseMap<Register, unsigned> &InstIdxForVirtReg) const override;
  void finalizeInsInstrs(
      MachineInstr &Root, unsigned &Pattern,
      SmallVectorImpl<MachineInstr *> &InsInstrs) const override;

  void insertNoop(MachineBasicBlock &MBB,
                  MachineBasicBlock::iterator MI) const override;
  MCInst getNop() const override;

  unsigned getInstSizeInBytes(const MachineInstr &MI) const override;
  bool isSchedulingBoundary(const MachineInstr &MI,
                            const MachineBasicBlock *MBB,
                            const MachineFunction &MF) const override;

  /// Return true if executing \p MI can clobber the caller's global pointer
  /// (r1). Only direct calls to non-interposable, non-naked same-module
  /// Function definitions (without +constant-gp/+auto-pic mismatch) preserve
  /// gp across the call.
  static bool callClobbersGP(const MachineInstr &MI, const IA64Subtarget &STI);
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64INSTRINFO_H
