//===-- IA64VLIWBundlerScheduler.cpp - Unified IA-64 EPIC Scheduler/Bundler ===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Unified post-RA cycle-by-cycle 6-wide (2-bundle) EPIC scheduler, stop-bit
// legality engine, and 128-bit TargetOpcode::BUNDLE packetizer for Intel
// Itanium (IA-64):
//   - Partitioning per MBB at hard barriers (inline asm, EH labels, pre-bundled
//     packets) and SCRA prologue FrameSetup boundaries while tracking
//     transparent meta/debug instructions via anchor MIs
//   - Per-region dependency DAG with exact TargetSchedModel latencies
//     (CompleteModel = 1), AliasAnalysis / MachineMemOperand disambiguation,
//     IA-64 0-cycle architectural bypasses (int cmp -> br, mov b -> br,
//     mov ar.pfs -> br.ret, ld.c -> use, call/ret ABI setup), and
//     MachinePredicateGraph (PPG) WAW/WAR suppression
//   - Cycle-by-cycle 6-wide 2-bundle dispersal & template automaton driven by
//     TableGen IA64DispersalTable and IA64TemplateTable across Itanium 1
//     (2M+2I+2F+3B), Itanium 2 / Montecito / Tukwila (4M+2I+2F+3B with dynamic
//     A->M steering), and Poulson (2M+2I+2A+2F+3B with A9 MM-ALU I-slot rules)
//   - Same-cycle A-type M<->I slot swapping and hard 6-op (<= 2-bundle) cycle
//     cap eliminating oversized stop groups and 3-bundle spills
//   - Multi-way branch packing (.mbb / .bbb) preserving exact B0 -> B1 -> B2
//     priority order
//   - Post-scheduling mid-bundle stop fusion (.m;mi and .mi;i, honoring Poulson
//     .mi;i restrictions) with multi-bundle peeling and 3-cycle lookahead
//   - Cross-block single-predecessor NOP-slot filling with live-in/kill safety
//   - Authoritative architectural legality checking via IA64MCChecker
//   - Strict program-order packing at -O0 / optnone and in FrameSetup prologues
//   - Trailing 16-byte sentinel bundle for functions/funclets ending in a call
//
// Supports both Legacy Pass Manager and New Pass Manager (NPM).
//
//===----------------------------------------------------------------------===//


#include "IA64VLIWCommon.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/IR/PassManager.h"
#include "llvm/InitializePasses.h"
#include "llvm/PassRegistry.h"

using namespace llvm;
using namespace llvm::ia64_vliw;

namespace llvm::ia64_vliw {

/// Return true if \p Reg is a remapped parent-scope outgoing call-argument
/// stacked GR (`out0..out{NumOuts-1}` mapped to `r(32 + sol + k)`). When
/// `sol + k >= 80` (`r112..r127`), MRI marks the register reserved for the
/// register allocator, yet it behaves as a normal outgoing argument slot.
static bool isRemappedOutArgGR(MCRegister Reg, const MachineBasicBlock &MBB,
                               const IA64MachineFunctionInfo *IA64MFI,
                               const SmallSet<MCRegister, 32> &GlobalSaveRegs) {
  if (!IA64MFI || !IA64MFI->getUsesAlloc())
    return false;
  const MachineBasicBlock *ScopeEntry = IA64MFI->getScopeEntryForMBB(MBB);
  if (ScopeEntry && ScopeEntry != &MBB.getParent()->front())
    return false;
  const unsigned FirstOut = IA64::R32 + IA64MFI->getSol();
  const unsigned EndOut = FirstOut + IA64MFI->getNumOuts();
  return Reg.id() >= FirstOut && Reg.id() < EndOut &&
         !GlobalSaveRegs.contains(Reg);
}

/// Return true if \p MI is a predicated pure non-trapping GR ALU/move
/// instruction eligible for dead-path de-predication, outputting its single
/// destination GR and non-P0 qualifying predicate.
static bool isSafeDepredicateALU(
    const MachineInstr &MI, const MachineBasicBlock &MBB,
    const MachineRegisterInfo &MRI, const IA64MachineFunctionInfo *IA64MFI,
    const SmallSet<MCRegister, 32> &GlobalSaveRegs, MCRegister &OutDefReg,
    MCRegister &OutQualPred) {
  const uint64_t TS = MI.getDesc().TSFlags;
  if (MI.mayLoadOrStore() || MI.hasUnmodeledSideEffects() || MI.isBranch() ||
      MI.isCall() || MI.isReturn() || MI.isTerminator() ||
      MI.getDesc().isTrap() || MI.getDesc().isCompare() || MI.isInlineAsm() ||
      MI.isPseudo() || MI.isBundle() || MI.isMetaInstruction() ||
      MI.isDebugInstr() || MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || MI.mayRaiseFPException() ||
      IA64::isFP(TS) || IA64::isPlaceFirst(TS) || IA64::isPlaceLast(TS) ||
      IA64::isPlaceSlot2(TS) || IA64::isNopOrHint(TS) ||
      IA64::isUncondPredWriter(TS) ||
      IA64::getParallelCmpKind(TS) != IA64::ParCmpNone ||
      IA64::getCheckKind(TS) != IA64::Check_None ||
      IA64::getALATKind(TS) != IA64::ALAT_None)
    return false;

  if (!IA64::isPredicated(TS) || !IA64::isPredicableTS(TS))
    return false;

  MCRegister QP = extractInstQP(MI);
  if (QP < IA64::P1 || QP > IA64::P63)
    return false;

  const unsigned Opc = MI.getOpcode();
  const IA64::UnitKind U = IA64::getUnitKind(TS);
  if (U == IA64::UnitA) {
    // All non-compare A-unit ops are pure non-trapping integer ALU.
  } else if (U == IA64::UnitI) {
    if (!IA64InstrInfo::isPureIUnitALU(Opc))
      return false;
  } else if (U == IA64::UnitX) {
    if (Opc != IA64::MOVL)
      return false;
  } else {
    return false;
  }

  MCRegister FoundDef;
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask())
      return false;
    if (!MO.isReg())
      continue;
    if (!MO.getReg().isPhysical())
      return false;
    MCRegister Reg = MO.getReg().asMCReg();
    if (MO.isDef()) {
      const bool IsReservedNonOut =
          MRI.isReserved(Reg) &&
          !isRemappedOutArgGR(Reg, MBB, IA64MFI, GlobalSaveRegs);
      if (MO.isDead() || MO.isImplicit() || isConstantHardwiredReg(Reg) ||
          IsReservedNonOut || !IA64::GRRegClass.contains(Reg) ||
          Reg == IA64::R1 || Reg == IA64::R12 || Reg == IA64::R13)
        return false;
      if (FoundDef.isValid())
        return false;
      FoundDef = Reg;
    } else if (!MO.isImplicit()) {
      // Non-QP explicit register sources must be GRs.
      int PIdx = MI.findFirstPredOperandIdx();
      if (PIdx >= 0 && &MO == &MI.getOperand(PIdx))
        continue;
      if (!IA64::GRRegClass.contains(Reg))
        return false;
    } else if (MO.getReg() != FoundDef && !MO.isUndef()) {
      // Reject unexpected implicit register reads (e.g., AR/PR/FR).
      return false;
    }
  }

  if (!FoundDef.isValid())
    return false;
  OutDefReg = FoundDef;
  OutQualPred = QP;
  return true;
}


/// Depredicate a predicated non-trapping ALU/move instruction `(p) op rd = ...`
/// whose destination \p rd is proven dead along every `!p` execution path.
///
/// Removing the qualifying predicate breaks the 1-cycle RAW edge from the
/// compare defining `p`, allowing the ALU/move (such as outgoing call argument
/// setup or branch-arm constant materialization) to co-issue with earlier
/// loads or with `cmp + (p) br`, eliminating standalone 1-op `cmp.unc` stop
/// groups.
static bool depredicateDeadPathALU(
    MachineBasicBlock &MBB, const IA64InstrInfo &TII,
    const TargetRegisterInfo &TRI, const MachineRegisterInfo &MRI,
    const IA64MachineFunctionInfo *IA64MFI,
    const SmallSet<MCRegister, 32> &GlobalSaveRegs,
    const DenseMap<const MachineBasicBlock *, GRNaTMask> *EntryGRNaT,
    bool HasAnyControlSpecGR, bool HasAnyControlSpecFP) {
  if (MBB.size() < 2)
    return false;

  const MachineFunction &MF = *MBB.getParent();
  SmallSet<MCRegister, 16> CSRSet;
  if (const MCPhysReg *CSRs = TRI.getCalleeSavedRegs(&MF)) {
    for (const MCPhysReg *R = CSRs; *R; ++R)
      CSRSet.insert(*R);
  }

  const MachineBasicBlock *NextMBB = nullptr;
  if (auto NextIt = std::next(MBB.getIterator()); NextIt != MF.end())
    NextMBB = &*NextIt;

  auto isRegLiveInMBB = [&](const MachineBasicBlock &B, MCRegister Reg) -> bool {
    for (const auto &LI : B.liveins()) {
      if (TRI.regsOverlap(LI.PhysReg, Reg))
        return true;
    }
    return false;
  };

  auto extractDirectBranchTarget =
      [&](const MachineInstr &MI) -> const MachineBasicBlock * {
    unsigned Opc = MI.getOpcode();
    if ((Opc == IA64::BR_UNCOND_SPTK_FEW || Opc == IA64::BR_UNCOND_SPTK_MANY ||
         IA64::isDirectBrCond(MI.getDesc().TSFlags) ||
         isBrlCondNonClrOpc(Opc)) &&
        MI.getNumOperands() >= 1 && MI.getOperand(0).isMBB())
      return MI.getOperand(0).getMBB();
    return nullptr;
  };

  // Discover an exact complement predicate CompP for P (where P | CompP == 1
  // and P & CompP == 0) from an earlier unpredicated dual-complement compare
  // (or `.or.andcm` chain) in MBB whose sources are not unchecked speculative
  // loads.
  auto findExactComplementPred =
      [&](MachineBasicBlock::iterator CurIt, MCRegister P) -> MCRegister {
    MCRegister ChainComp;
    SmallPtrSet<const MachineInstr *, 4> ChainParCmps;
    SmallVector<const MachineInstr *, 4> CmpChain;
    auto DefIt = CurIt;
    while (DefIt != MBB.begin()) {
      --DefIt;
      if (isTransparentMeta(*DefIt))
        continue;
      if (DefIt->isCall() || DefIt->isInlineAsm() ||
          TII.isPredicateBarrier(*DefIt))
        return MCRegister();
      if (!DefIt->modifiesRegister(P, &TRI))
        continue;

      if (IA64::getParallelCmpKind(DefIt->getDesc().TSFlags) ==
              IA64::ParCmpOrAndCm &&
          extractInstQP(*DefIt) == IA64::P0 && DefIt->getNumOperands() >= 2 &&
          DefIt->getOperand(0).isReg() && DefIt->getOperand(1).isReg() &&
          DefIt->getOperand(0).getReg().isPhysical() &&
          DefIt->getOperand(1).getReg().isPhysical()) {
        MCRegister Op0 = DefIt->getOperand(0).getReg().asMCReg();
        MCRegister Op1 = DefIt->getOperand(1).getReg().asMCReg();
        MCRegister Comp = (Op0 == P) ? Op1 : ((Op1 == P) ? Op0 : MCRegister());
        if (Comp >= IA64::P1 && Comp <= IA64::P63 && Comp != P &&
            (!ChainComp || ChainComp == Comp)) {
          ChainComp = Comp;
          ChainParCmps.insert(&*DefIt);
          CmpChain.push_back(&*DefIt);
          continue;
        }
        return MCRegister();
      }

      if (IA64InstrInfo::isDualComplementCompare(*DefIt) &&
          extractInstQP(*DefIt) == IA64::P0 && DefIt->getNumOperands() >= 2 &&
          DefIt->getOperand(0).isReg() && DefIt->getOperand(1).isReg() &&
          DefIt->getOperand(0).getReg().isPhysical() &&
          DefIt->getOperand(1).getReg().isPhysical()) {
        MCRegister Op0 = DefIt->getOperand(0).getReg().asMCReg();
        MCRegister Op1 = DefIt->getOperand(1).getReg().asMCReg();
        MCRegister Comp = (Op0 == P) ? Op1 : ((Op1 == P) ? Op0 : MCRegister());
        if (Comp < IA64::P1 || Comp > IA64::P63 || Comp == P ||
            (ChainComp && ChainComp != Comp))
          return MCRegister();
        // Verify Comp is unmodified between DefIt and CurIt (ignoring chain).
        for (auto Fwd = std::next(DefIt); Fwd != CurIt; ++Fwd) {
          if (isTransparentMeta(*Fwd) || ChainParCmps.contains(&*Fwd))
            continue;
          if (Fwd->isCall() || Fwd->isInlineAsm() ||
              TII.isPredicateBarrier(*Fwd) || Fwd->modifiesRegister(Comp, &TRI))
            return MCRegister();
        }
        CmpChain.push_back(&*DefIt);

        // Guard against speculative NaT / NaTVal inputs to any compare in
        // CmpChain: on IA-64, comparing a NaT GR or NaTVal FR clears BOTH P
        // and Comp to 0 (violating P | Comp == 1).
        for (const MachineInstr *CMI : CmpChain) {
          if (IA64::isFP(CMI->getDesc().TSFlags)) {
            if (HasAnyControlSpecFP || HasAnyControlSpecGR)
              return MCRegister();
            continue;
          }
          if (!HasAnyControlSpecGR)
            continue;
          for (unsigned I = 2, E = CMI->getNumOperands(); I < E; ++I) {
            const MachineOperand &MO = CMI->getOperand(I);
            if (!MO.isReg() || MO.isDef() || MO.isImplicit() ||
                !MO.getReg().isPhysical() ||
                !IA64::GRRegClass.contains(MO.getReg()) ||
                MO.getReg() == IA64::R0)
              continue;
            if (!isGRProvenNonNaTAt(MBB, CMI->getIterator(),
                                    MO.getReg().asMCReg(), TRI, EntryGRNaT))
              return MCRegister();
          }
        }
        return Comp;
      }
      return MCRegister();
    }
    return MCRegister();
  };

  bool AnyChanged = false;
  for (unsigned Round = 0; Round < 6; ++Round) {
    // Track GRs guaranteed to be architecturally initialized along all paths
    // entering each instruction (live-ins + architectural fixed regs +
    // unpredicated defs), ensuring de-predicated ops never depend on a
    // P-predicated producer or read uninitialized registers.
    LivePhysRegs AlwaysDef(TRI);
    AlwaysDef.addLiveIns(MBB);
    AlwaysDef.addReg(IA64::R1);
    AlwaysDef.addReg(IA64::R12);
    AlwaysDef.addReg(IA64::R13);

    bool Changed = false;
    for (auto It = MBB.begin(), End = MBB.end(); It != End; ++It) {
      MachineInstr &MI = *It;
      if (isTransparentMeta(MI))
        continue;

      MCRegister DstReg, P;
      if (!isSafeDepredicateALU(MI, MBB, MRI, IA64MFI, GlobalSaveRegs, DstReg,
                                P)) {
        if (MI.isInlineAsm()) {
          AlwaysDef.clear();
          AlwaysDef.addReg(IA64::R1);
          AlwaysDef.addReg(IA64::R12);
          AlwaysDef.addReg(IA64::R13);
        } else if (extractInstQP(MI) == IA64::P0) {
          if (MI.isCall()) {
            for (const MachineOperand &MO : MI.operands()) {
              if (!MO.isRegMask())
                continue;
              for (unsigned R = IA64::R2; R <= IA64::R127; ++R) {
                if (R == IA64::R12 || R == IA64::R13)
                  continue;
                if (MO.clobbersPhysReg(R))
                  AlwaysDef.removeReg(R);
              }
            }
          }
          for (const MachineOperand &MO : MI.defs()) {
            if (!MO.isReg() || !MO.getReg().isPhysical() ||
                !IA64::GRRegClass.contains(MO.getReg()))
              continue;
            MCRegister Reg = MO.getReg().asMCReg();
            if (Reg == IA64::R0 || Reg == IA64::R1 || Reg == IA64::R12 ||
                Reg == IA64::R13)
              continue;
            if (MO.isDead())
              AlwaysDef.removeReg(Reg);
            else
              AlwaysDef.addReg(Reg);
          }
        }
        continue;
      }

      // All explicit GR sources must already be initialized on all paths.
      // Hardwired constant registers (r0) are never stored in LivePhysRegs
      // (TRI->isConstantPhysReg returns true) and are always defined.
      bool AllSourcesAlwaysDef = true;
      int PIdx = MI.findFirstPredOperandIdx();
      for (unsigned I = 0, E = MI.getNumOperands(); I < E; ++I) {
        if (static_cast<int>(I) == PIdx)
          continue;
        const MachineOperand &MO = MI.getOperand(I);
        if (!MO.isReg() || MO.isDef() || MO.isImplicit())
          continue;
        MCRegister SrcR = MO.getReg().asMCReg();
        if (!isConstantHardwiredReg(SrcR) && !AlwaysDef.contains(SrcR)) {
          AllSourcesAlwaysDef = false;
          break;
        }
      }
      if (!AllSourcesAlwaysDef)
        continue;

      MCRegister CompP = findExactComplementPred(It, P);

      // Avoid introducing a WAW stall with an earlier mutually-exclusive write
      // to DstReg in the same scheduling region (e.g., `(CompP) r19 = 1`).
      bool EarlierMutexWrite = false;
      if (CompP.isValid()) {
        for (auto Back = It; Back != MBB.begin();) {
          --Back;
          if (isTransparentMeta(*Back))
            continue;
          if (Back->getOpcode() == IA64::STOP ||
              Back->getOpcode() == IA64::STOP_TERM ||
              isHardRegionBarrier(*Back) || Back->isCall() ||
              Back->isTerminator())
            break;
          if (Back->modifiesRegister(DstReg, &TRI) &&
              extractInstQP(*Back) == CompP) {
            EarlierMutexWrite = true;
            break;
          }
        }
      }
      if (EarlierMutexWrite)
        continue;

      // Track whether DstReg may hold a live definition along the `!P` path
      // (live-in to MBB or defined by any non-current-P instruction prior to
      // It). Walk backward so any earlier def predicated on an older value of
      // P (prior to a redefinition of P) is conservatively treated as `!P`.
      bool DefOnNotP = AlwaysDef.contains(DstReg);
      if (!DefOnNotP && CompP.isValid()) {
        bool PStillSame = true;
        for (auto Back = It; Back != MBB.begin();) {
          --Back;
          if (isTransparentMeta(*Back))
            continue;
          if (Back->isInlineAsm() || Back->isBundle()) {
            DefOnNotP = true;
            break;
          }
          if (Back->isCall() || TII.isPredicateBarrier(*Back))
            PStillSame = false;
          if (Back->modifiesRegister(DstReg, &TRI)) {
            const bool StrictlyCurrentP =
                PStillSame && extractInstQP(*Back) == P &&
                !TII.isUncondPredicateDef(*Back);
            if (!StrictlyCurrentP) {
              DefOnNotP = true;
              break;
            }
          }
          if (Back->modifiesRegister(P, &TRI))
            PStillSame = false;
        }
      }

      // Forward dataflow proof: verify DstReg is dead along every `!P` path.
      bool PValid = true;
      bool CompValid = CompP.isValid();
      bool DeadOnNotP = true;
      bool TerminatedOnNotP = false;
      SmallPtrSet<const MachineBasicBlock *, 4> POnlyBranchTargets;
      SmallPtrSet<const MachineBasicBlock *, 4> OtherBranchTargets;

      for (auto Fwd = std::next(It); Fwd != End; ++Fwd) {
        const MachineInstr &J = *Fwd;
        if (isTransparentMeta(J))
          continue;
        if (J.isInlineAsm() || J.isBundle() || J.isEHLabel() ||
            J.isEHScopeReturn() || J.getDesc().isTrap() ||
            IA64::isModSchedBranch(J.getDesc().TSFlags) ||
            IA64::isCountedBranch(J.getDesc().TSFlags) ||
            (J.isIndirectBranch() && !J.isReturn())) {
          DeadOnNotP = false;
          break;
        }

        const MCRegister JQ = extractInstQP(J);
        const bool JIsUnc = TII.isUncondPredicateDef(J);

        // Case 1: Instruction predicated by P (never executes when !P).
        if (PValid && JQ == P && !JIsUnc) {
          if (const MachineBasicBlock *Tgt = extractDirectBranchTarget(J))
            POnlyBranchTargets.insert(Tgt);
          continue;
        }

        // Case 2: Instruction predicated by CompP == !P (always runs on !P).
        if (CompValid && JQ == CompP && !JIsUnc) {
          if (J.readsRegister(DstReg, &TRI)) {
            bool IsCallPreservationTieOnly = false;
            if (!DefOnNotP && J.isCall() && !MBB.hasEHPadSuccessor() &&
                J.modifiesRegister(DstReg, &TRI)) {
              IsCallPreservationTieOnly = true;
              for (const MachineOperand &MO : J.operands()) {
                if (MO.isReg() && MO.readsReg() && MO.getReg().isPhysical() &&
                    TRI.regsOverlap(MO.getReg().asMCReg(), DstReg) &&
                    !MO.isImplicit()) {
                  IsCallPreservationTieOnly = false;
                  break;
                }
              }
            }
            if (!IsCallPreservationTieOnly) {
              DeadOnNotP = false;
              break;
            }
            TerminatedOnNotP = true;
            break;
          }
          if (J.isReturn()) {
            if (CSRSet.contains(DstReg))
              DeadOnNotP = false;
            TerminatedOnNotP = true;
            break;
          }
          if (J.isBranch()) {
            const MachineBasicBlock *Tgt = extractDirectBranchTarget(J);
            if (!Tgt || isRegLiveInMBB(*Tgt, DstReg))
              DeadOnNotP = false;
            TerminatedOnNotP = true;
            break;
          }
          if (J.isCall()) {
            if (!MBB.hasEHPadSuccessor() && J.modifiesRegister(DstReg, &TRI)) {
              TerminatedOnNotP = true;
              break;
            }
          }
          // Avoid introducing a 1-cycle WAW stall against a later mutually-
          // exclusive `(CompP)` non-call write to DstReg (which otherwise
          // co-issues 0-cycle via PPG).
          if (J.modifiesRegister(DstReg, &TRI)) {
            DeadOnNotP = false;
            break;
          }
          if (TII.isPredicateBarrier(J) || J.modifiesRegister(P, &TRI))
            PValid = false;
          if (TII.isPredicateBarrier(J) || J.modifiesRegister(CompP, &TRI))
            CompValid = false;
          continue;
        }

        // Case 3: Unpredicated or other-predicated instruction (may run on !P).
        if (J.readsRegister(DstReg, &TRI)) {
          DeadOnNotP = false;
          break;
        }

        if (J.isReturn()) {
          if (CSRSet.contains(DstReg)) {
            DeadOnNotP = false;
            break;
          }
          if (JQ == IA64::P0) {
            TerminatedOnNotP = true;
            break;
          }
          continue;
        }

        if (J.isBranch()) {
          const MachineBasicBlock *Tgt = extractDirectBranchTarget(J);
          if (!Tgt) {
            DeadOnNotP = false;
            break;
          }
          if (isRegLiveInMBB(*Tgt, DstReg)) {
            DeadOnNotP = false;
            break;
          }
          OtherBranchTargets.insert(Tgt);
          if (JQ == IA64::P0 && J.isUnconditionalBranch()) {
            TerminatedOnNotP = true;
            break;
          }
          continue;
        }

        if (J.isCall()) {
          if (JQ == IA64::P0 && !MBB.hasEHPadSuccessor() &&
              J.modifiesRegister(DstReg, &TRI)) {
            TerminatedOnNotP = true;
            break;
          }
          if (J.modifiesRegister(DstReg, &TRI))
            DefOnNotP = true;
          if (TII.isPredicateBarrier(J) || J.modifiesRegister(P, &TRI))
            PValid = false;
          if (CompValid &&
              (TII.isPredicateBarrier(J) || J.modifiesRegister(CompP, &TRI)))
            CompValid = false;
          continue;
        }

        // Unpredicated full overwrite of DstReg (excluding chk.s tied def).
        if (JQ == IA64::P0 &&
            IA64::getCheckKind(J.getDesc().TSFlags) == IA64::Check_None &&
            J.modifiesRegister(DstReg, &TRI)) {
          TerminatedOnNotP = true;
          break;
        }
        if (J.modifiesRegister(DstReg, &TRI))
          DefOnNotP = true;

        if (TII.isPredicateBarrier(J) || J.modifiesRegister(P, &TRI))
          PValid = false;
        if (CompValid &&
            (TII.isPredicateBarrier(J) || J.modifiesRegister(CompP, &TRI)))
          CompValid = false;
      }

      if (!DeadOnNotP)
        continue;

      if (!TerminatedOnNotP) {
        // Check every successor reachable on `!P` (everything except targets
        // reached strictly by `(P) br.cond` that are not also fallthrough or
        // reached by another branch).
        for (const MachineBasicBlock *Succ : MBB.successors()) {
          bool StrictlyPOnly = POnlyBranchTargets.contains(Succ) &&
                               !OtherBranchTargets.contains(Succ) &&
                               Succ != NextMBB && !Succ->isEHPad();
          if (StrictlyPOnly)
            continue;
          if (isRegLiveInMBB(*Succ, DstReg)) {
            DeadOnNotP = false;
            break;
          }
        }
        if (!DeadOnNotP)
          continue;
      }

      // Safe to de-predicate! Set qualifying predicate to P0 and remove any
      // predicate-preservation implicit use of DstReg.
      MachineOperand &QPOp = MI.getOperand(PIdx);
      QPOp.setReg(IA64::P0);
      QPOp.setIsKill(false);
      QPOp.setIsUndef(false);
      for (unsigned I = MI.getNumOperands(); I > 0; --I) {
        const MachineOperand &MO = MI.getOperand(I - 1);
        if (MO.isReg() && MO.isImplicit() && !MO.isDef() &&
            MO.getReg() == DstReg)
          MI.removeOperand(I - 1);
      }
      AlwaysDef.addReg(DstReg);
      Changed = true;
      AnyChanged = true;
    }

    if (!Changed)
      break;
  }

  return AnyChanged;
}

/// Promote the non-parallel anchor compare of a `.or.andcm` reduction chain
/// into a dependency-free `cmp.eq.unc pF, pT = r0, r0` initializer plus a
/// parallel `.or.andcm` compare whenever the anchor compare depends on an
/// earlier local load/ALU in the same scheduling region.
///
/// Without pre-initialization, `cmp.unc` and `cmp.or.andcm` suffer a 1-cycle
/// architectural WAW stall on `(pT, pF)`, stranding the anchor compare in a
/// separate stop group. Pre-initializing `(pT, pF)` with zero-dependency
/// `cmp.eq.unc pF, pT = r0, r0` hides initialization alongside earlier loads
/// or ALU work so all `.or.andcm` terms and the trailing branch co-issue in a
/// single cycle.
static bool promoteParallelCompareInits(MachineBasicBlock &MBB,
                                        const IA64InstrInfo &TII,
                                        const TargetRegisterInfo &TRI,
                                        const MachineRegisterInfo &MRI,
                                        bool HasAnyControlSpecGR) {
  if (MBB.size() < 3)
    return false;

  LivePhysRegs LiveOut(TRI);
  LiveOut.addLiveOuts(MBB);

  auto isPredDeadAfter = [&](MachineBasicBlock::iterator AfterIt,
                             MCRegister PReg) -> bool {
    if (!PReg.isValid() || PReg == IA64::P0)
      return true;
    for (auto It = AfterIt, End = MBB.end(); It != End; ++It) {
      if (It->isDebugInstr() || It->isMetaInstruction())
        continue;
      if (It->isBundle() || It->readsRegister(PReg, &TRI) ||
          TII.isPredicateBarrier(*It))
        return false;
      if (It->isCall()) {
        // Only an unpredicated call unconditionally clobbers PReg via RegMask.
        if (!TII.isPredicated(*It) && It->modifiesRegister(PReg, &TRI))
          return true;
        continue;
      }
      if (!TII.isPredicated(*It) && !TII.isParallelPredicateDef(*It) &&
          It->modifiesRegister(PReg, &TRI))
        return true;
    }
    return !LiveOut.contains(PReg);
  };

  auto isRegionBreak = [&](const MachineInstr &MI) -> bool {
    return MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
           isHardRegionBarrier(MI) || MI.isCall() || MI.isTerminator() ||
           MI.getFlag(MachineInstr::FrameSetup) ||
           MI.getFlag(MachineInstr::FrameDestroy) ||
           TII.isPredicateBarrier(MI);
  };

  bool Changed = false;
  for (auto It = MBB.begin(), End = MBB.end(); It != End; ++It) {
    MachineInstr &ParMI = *It;
    if (isTransparentMeta(ParMI) || isRegionBreak(ParMI))
      continue;
    IA64::ParallelCmpKind ChainKind =
        IA64::getParallelCmpKind(ParMI.getDesc().TSFlags);
    if (ChainKind != IA64::ParCmpOrAndCm && ChainKind != IA64::ParCmpOr &&
        ChainKind != IA64::ParCmpAnd)
      continue;
    if (ParMI.getNumOperands() < 2 || !ParMI.getOperand(0).isReg() ||
        !ParMI.getOperand(1).isReg() ||
        !ParMI.getOperand(0).getReg().isPhysical() ||
        !ParMI.getOperand(1).getReg().isPhysical())
      continue;

    MCRegister PT = ParMI.getOperand(0).getReg().asMCReg();
    MCRegister PF = ParMI.getOperand(1).getReg().asMCReg();
    if (PT == PF || (PT == IA64::P0 && PF == IA64::P0))
      continue;
    // Single-target `.or` / `.and` chains write `(PT, p0)`.
    if ((ChainKind == IA64::ParCmpOr || ChainKind == IA64::ParCmpAnd) &&
        (PT == IA64::P0 || PF != IA64::P0))
      continue;
    MCRegister ParQP = extractInstQP(ParMI);
    if (ChainKind == IA64::ParCmpOrAndCm && ParQP != IA64::P0)
      continue;
    if (ParQP != IA64::P0 && (ParQP == PT || ParQP == PF))
      continue;

    // Scan backward within the same scheduling region to locate the anchor
    // non-parallel compare initializing (PT, PF).
    MachineInstr *AnchorMI = nullptr;
    bool ValidChain = true;
    for (auto Back = It; Back != MBB.begin();) {
      --Back;
      if (isTransparentMeta(*Back))
        continue;
      if (isRegionBreak(*Back)) {
        ValidChain = false;
        break;
      }
      bool ModPT = (PT != IA64::P0) && Back->modifiesRegister(PT, &TRI);
      bool ModPF = (PF != IA64::P0) && Back->modifiesRegister(PF, &TRI);
      bool ReadPT = (PT != IA64::P0) && Back->readsRegister(PT, &TRI);
      bool ReadPF = (PF != IA64::P0) && Back->readsRegister(PF, &TRI);
      if (!ModPT && !ModPF && !ReadPT && !ReadPF)
        continue;

      // Another matching parallel compare in the same chain: keep walking back
      // to the anchor.
      MCRegister BackQP = extractInstQP(*Back);
      if (IA64::getParallelCmpKind(Back->getDesc().TSFlags) == ChainKind &&
          (ChainKind != IA64::ParCmpOrAndCm || BackQP == IA64::P0) &&
          (BackQP == IA64::P0 || (BackQP != PT && BackQP != PF)) &&
          Back->getNumOperands() >= 2 && Back->getOperand(0).isReg() &&
          Back->getOperand(1).isReg() && Back->getOperand(0).getReg() == PT &&
          Back->getOperand(1).getReg() == PF)
        continue;

      // Must be an unpredicated non-parallel compare defining PT/PF.
      if (!Back->isCompare() || Back->isPseudo() ||
          extractInstQP(*Back) != IA64::P0 ||
          TII.isParallelPredicateDef(*Back) || Back->getNumOperands() < 4 ||
          !Back->getOperand(0).isReg() || !Back->getOperand(1).isReg() ||
          !Back->getOperand(0).getReg().isPhysical() ||
          !Back->getOperand(1).getReg().isPhysical()) {
        ValidChain = false;
        break;
      }
      AnchorMI = &*Back;
      break;
    }
    if (!ValidChain || !AnchorMI)
      continue;

    // Verify AnchorMI defines (PT, PF) with matching polarity and no live
    // extra predicate sibling that would be dropped.
    MCRegister A0 = AnchorMI->getOperand(0).getReg().asMCReg();
    MCRegister A1 = AnchorMI->getOperand(1).getReg().asMCReg();
    MCRegister FoldPred;
    bool InvertCond = false;
    MCRegister DroppedSibling;

    if (ChainKind == IA64::ParCmpOr || ChainKind == IA64::ParCmpAnd) {
      if (A0 == PT) {
        FoldPred = PT;
        DroppedSibling = (A1 != IA64::P0) ? A1 : MCRegister();
      } else if (A1 == PT) {
        FoldPred = PT;
        DroppedSibling = (A0 != IA64::P0) ? A0 : MCRegister();
      } else {
        continue;
      }
      InvertCond = false;
    } else if (PT != IA64::P0 && PF != IA64::P0) {
      if ((A0 == PT && A1 == PF) || (A0 == PF && A1 == PT)) {
        FoldPred = PT;
        InvertCond = false;
      } else {
        continue;
      }
    } else if (PT != IA64::P0) {
      if (A0 == PT) {
        FoldPred = PT;
        DroppedSibling = (A1 != IA64::P0) ? A1 : MCRegister();
      } else if (A1 == PT) {
        FoldPred = PT;
        DroppedSibling = (A0 != IA64::P0) ? A0 : MCRegister();
      } else {
        continue;
      }
      InvertCond = false;
    } else {
      // AND-only mode (PT == P0, PF != P0).
      if (A0 == PF) {
        FoldPred = PF;
        DroppedSibling = (A1 != IA64::P0) ? A1 : MCRegister();
      } else if (A1 == PF) {
        FoldPred = PF;
        DroppedSibling = (A0 != IA64::P0) ? A0 : MCRegister();
      } else {
        continue;
      }
      InvertCond = true;
    }

    if (DroppedSibling.isValid() &&
        !isPredDeadAfter(std::next(AnchorMI->getIterator()), DroppedSibling))
      continue;

    if (!TII.canFoldToParallelCmp(*AnchorMI, FoldPred, InvertCond))
      continue;

    // Collect explicit non-constant GR sources of AnchorMI.
    SmallVector<MCRegister, 2> AnchorSrcGRs;
    for (unsigned I = 2, E = AnchorMI->getNumOperands(); I < E; ++I) {
      const MachineOperand &MO = AnchorMI->getOperand(I);
      if (MO.isReg() && !MO.isDef() && !MO.isImplicit() &&
          MO.getReg().isPhysical() && IA64::GRRegClass.contains(MO.getReg()) &&
          MO.getReg() != IA64::R0)
        AnchorSrcGRs.push_back(MO.getReg().asMCReg());
    }
    if (AnchorSrcGRs.empty())
      continue;

    // On IA-64, normal `cmp.unc` clears both predicates on NaT while parallel
    // compares leave targets unchanged (preserving pre-init values). When MF
    // contains control-speculative GR loads, require every source of AnchorMI
    // to be locally proven non-NaT.
    if (HasAnyControlSpecGR) {
      bool AllNonNaT = true;
      for (MCRegister SrcR : AnchorSrcGRs) {
        if (!isGRProvenNonNaTAt(
                MBB, MachineBasicBlock::const_iterator(AnchorMI->getIterator()),
                SrcR, TRI, /*EntryGRNaT=*/nullptr)) {
          AllNonNaT = false;
          break;
        }
      }
      if (!AllNonNaT)
        continue;
    }

    // Walk backward from AnchorMI to find the earliest clean insertion point
    // for zero-dependency `cmp.eq.unc` init and confirm AnchorMI has a real >=1
    // cycle local producer in that span so the init hides in an earlier cycle.
    auto InsertPt = AnchorMI->getIterator();
    bool HasLocalProducer = false;
    for (auto Back = AnchorMI->getIterator(); Back != MBB.begin();) {
      --Back;
      if (isTransparentMeta(*Back))
        continue;
      if (isRegionBreak(*Back))
        break;
      if ((PT != IA64::P0 && (Back->readsRegister(PT, &TRI) ||
                              Back->modifiesRegister(PT, &TRI))) ||
          (PF != IA64::P0 && (Back->readsRegister(PF, &TRI) ||
                              Back->modifiesRegister(PF, &TRI))))
        break;
      InsertPt = Back;
      const uint64_t BackTS = Back->getDesc().TSFlags;
      auto BackSK = IA64::getSpecKind(BackTS);
      if (IA64::getCheckKind(BackTS) == IA64::Check_None &&
          BackSK != IA64::Spec_Control && BackSK != IA64::Spec_ControlData) {
        for (MCRegister SrcR : AnchorSrcGRs) {
          if (Back->modifiesRegister(SrcR, &TRI)) {
            HasLocalProducer = true;
            break;
          }
        }
      }
    }
    if (!HasLocalProducer)
      continue;

    // Rewrite AnchorMI into the matching parallel compare kind and insert the
    // zero-dependency `cmp.eq.unc` pre-initializer:
    //   - ParCmpOrAndCm: `cmp.eq.unc PF, PT = r0, r0` (PF=1, PT=0)
    //   - ParCmpOr:      `cmp.eq.unc p0, PT = r0, r0` (PT=0)
    //   - ParCmpAnd:     `cmp.eq.unc PT, p0 = r0, r0` (PT=1)
    MCRegister TargetTrue = (PT != IA64::P0) ? PT : MCRegister();
    MCRegister TargetFalse = (PF != IA64::P0) ? PF : MCRegister();
    if (!TII.foldToParallelCmp(*AnchorMI, FoldPred, ChainKind, TargetTrue,
                               TargetFalse, MCRegister(), InvertCond))
      continue;

    MCRegister InitOneDest =
        (ChainKind == IA64::ParCmpAnd) ? PT : PF;
    MCRegister InitZeroDest =
        (ChainKind == IA64::ParCmpAnd) ? IA64::P0 : PT;
    BuildMI(MBB, InsertPt, AnchorMI->getDebugLoc(), TII.get(IA64::CMP_EQ_UNC))
        .addReg(InitOneDest,
                RegState::Define | getDeadRegState(InitOneDest == IA64::P0))
        .addReg(InitZeroDest,
                RegState::Define | getDeadRegState(InitZeroDest == IA64::P0))
        .addReg(IA64::R0)
        .addReg(IA64::R0)
        .addReg(IA64::P0);
    Changed = true;
  }

  return Changed;
}


bool IA64VLIWBundlerScheduler::run() {
  bool Changed = false;
  std::optional<BatchAAResults> BatchAA;
  if (AA)
    BatchAA.emplace(*AA);
  BatchAAResults *BAAPtr = BatchAA ? &*BatchAA : nullptr;

  DenseMap<MachineBasicBlock *, MBBScheduleState> MBBStates;

  // Normalize post-call GP restores across invoke EH_LABELs:
  // IA64ExpandPseudo expands invoke calls in-place to `br.call; mov r1 = rSave`
  // immediately before the invoke's closing `EH_LABEL`. Since `br.call` ends
  // its 128-bit bundle (`b0 = BundleIP + 16`) and `mov r1 = rSave` is a pure
  // non-trapping register copy executed only on normal return, hoisting the
  // closing `EH_LABEL` right after `br.call` (before `mov r1 = rSave`) keeps
  // `[L_begin, L_end)` exact around `br.call` while letting `mov r1 = rSave`
  // pack into the following instructions instead of a 1-op 2-NOP bundle.
  if (!OptNone) {
    for (MachineBasicBlock &MBB : MF) {
      for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
        MachineInstr &CallMI = *It++;
        if (!CallMI.isCall() || CallMI.isReturn())
          continue;
        auto GPIt = It;
        while (GPIt != End && isTransparentMeta(*GPIt))
          ++GPIt;
        if (GPIt == End || !isPostCallGPRestore(*GPIt))
          continue;
        auto AfterGP = std::next(GPIt);
        while (AfterGP != End && isTransparentMeta(*AfterGP))
          ++AfterGP;
        if (AfterGP == End || !AfterGP->isEHLabel())
          continue;
        // Move contiguous EH_LABEL(s) immediately before the GP restore.
        auto EHIt = AfterGP;
        while (EHIt != End && EHIt->isEHLabel()) {
          auto NextEH = std::next(EHIt);
          MBB.splice(GPIt, &MBB, EHIt);
          Changed = true;
          EHIt = NextEH;
        }
        It = EHIt;
      }
    }
  }

  // Scan MF once for any control-speculative loads, inline asm, or body
  // whole-PR moves (e.g. llvm.ia64.getreg/setreg(768)) so complement-predicate,
  // parallel-compare pre-init, and epilogue restore safety checks are exact.
  bool HasAnyControlSpecGR = false;
  bool HasAnyControlSpecFP = false;
  bool HasAnyInlineAsm = false;
  bool HasBodyWholePROp = false;
  if (!OptNone) {
    for (const MachineBasicBlock &MBB : MF) {
      for (const MachineInstr &MI : MBB) {
        if (MI.isInlineAsm()) {
          HasAnyInlineAsm = true;
          HasAnyControlSpecGR = true;
          HasAnyControlSpecFP = true;
          HasBodyWholePROp = true;
          break;
        }
        if (!MI.getFlag(MachineInstr::FrameSetup) &&
            !MI.getFlag(MachineInstr::FrameDestroy)) {
          unsigned Opc = MI.getOpcode();
          if (Opc == IA64::MOV_FROM_PR || Opc == IA64::MOV_TO_PR ||
              Opc == IA64::MOV_TO_PR_ROT || Opc == IA64::CLRRRB ||
              Opc == IA64::CLRRRB_PR || Opc == IA64::RFI)
            HasBodyWholePROp = true;
        }
        const uint64_t TS = MI.getDesc().TSFlags;
        auto SK = IA64::getSpecKind(TS);
        if (SK == IA64::Spec_Control || SK == IA64::Spec_ControlData) {
          if (IA64::isFP(TS) || isFPLoadInstr(MI))
            HasAnyControlSpecFP = true;
          else
            HasAnyControlSpecGR = true;
        }
      }
      if (HasAnyInlineAsm && HasBodyWholePROp && HasAnyControlSpecGR &&
          HasAnyControlSpecFP)
        break;
    }
  }

  // Phase 0: Pre-scheduling post-RA global optimizations (all preserving exact
  // physical-register liveness and kill flags):
  //   0a. Dead-path de-predication across all MBBs (unlocks unpredicated ops
  //       for cross-branch hoisting).
  //   0b. Empty fallthrough unconditional-branch trampoline folding, zero-frame
  //       leaf return folding (`(p) br.cond LeafRetBB` -> `(p) br.ret b0`),
  //       epilogue I0-only restore pre-hoisting (`mov.ret b0`, `mov pr`,
  //       `mov.i ar.pfs`), and tiny shared return epilogue tail-duplication.
  //   0c. Bottom-up post-RA cross-branch wavefront hoisting (expanding 1-bundle
  //       branch cycles into 4..6-op 2-bundle branch cycles with zero added
  //       branch latency, including on-demand scratch GR/FR/PR anti-dep
  //       renaming and safe ld.s / unconditional-edge load hoisting).
  //   0d. Multi-predecessor join-block all-predecessor compensation hoisting.
  //   0e. Per-MBB local scratch GR/FR anti-dep renaming and parallel compare
  //       pre-initialization (runs on standard MIR before call co-issue).
  //   0f. Fallthrough br.call co-issue with conditional `(p) br.cond` /
  //       `(p) br.ret` into a single `.mbb` / `.bbb` branch cycle.
  DenseMap<MachineBasicBlock *, CoIssuedCallRecord> CoIssuedCalls;
  const bool AllowHighFRRename = !OptNone && canRenameIA64HighFRs(MF, STI);
  if (!OptNone) {
    const IA64MachineFunctionInfo *IA64MFI =
        MF.getInfo<IA64MachineFunctionInfo>();
    const SmallSet<MCRegister, 32> GlobalSaveRegs =
        collectGlobalSaveRegs(IA64MFI);
    DenseMap<const MachineBasicBlock *, GRNaTMask> EntryGRNaTStorage;
    const DenseMap<const MachineBasicBlock *, GRNaTMask> *EntryGRNaT = nullptr;
    if (HasAnyControlSpecGR && !HasAnyInlineAsm) {
      EntryGRNaTStorage = computeGRNaTEntryMasks(MF);
      EntryGRNaT = &EntryGRNaTStorage;
    }
    for (MachineBasicBlock &MBB : MF) {
      if (depredicateDeadPathALU(MBB, TII, TRI, MRI, IA64MFI, GlobalSaveRegs,
                                 EntryGRNaT, HasAnyControlSpecGR,
                                 HasAnyControlSpecFP)) {
        fixupKillsPredicatedSafe(MBB, MRI, TRI);
        Changed = true;
      }
    }

    if (foldEmptyBranchTrampolines())
      Changed = true;

    if (foldLeafReturns())
      Changed = true;

    if (preHoistEpilogueRestores(HasAnyInlineAsm, HasBodyWholePROp))
      Changed = true;

    if (tailDuplicateTinyJumpTargets())
      Changed = true;

    if (tailDuplicateTinyEpilogues()) {
      Changed = true;
      // Newly tail-duplicated single-predecessor epilogues (e.g. from a shared
      // epilogue whose other predecessors blocked Pass 1) can now pre-hoist
      // their `mov.ret b0` / `mov pr` directly into their predecessor.
      if (preHoistEpilogueRestores(HasAnyInlineAsm, HasBodyWholePROp))
        Changed = true;
    }

    if (hoistAcrossBranchesGlobal(BAAPtr, HasAnyControlSpecGR,
                                  HasAnyControlSpecFP, AllowHighFRRename))
      Changed = true;

    if (hoistJoinBlocksAllPreds(BAAPtr, HasAnyControlSpecGR,
                                HasAnyControlSpecFP, AllowHighFRRename))
      Changed = true;

    // Fold fallthrough branch trampolines and leaf returns newly emptied by
    // cross-branch and join-block hoisting into multi-way .mbb/.bbb cycles.
    if (foldEmptyBranchTrampolines())
      Changed = true;
    if (foldLeafReturns())
      Changed = true;

    for (MachineBasicBlock &MBB : MF) {
      bool LocalChanged =
          renameIA64LocalScratchRegs(MBB, TII, TRI, MRI, AllowHighFRRename);
      LocalChanged |=
          promoteParallelCompareInits(MBB, TII, TRI, MRI, HasAnyControlSpecGR);
      if (LocalChanged) {
        fixupKillsPredicatedSafe(MBB, MRI, TRI);
        Changed = true;
      }
    }

    if (coIssueFallthroughCalls(CoIssuedCalls))
      Changed = true;

    // Recompute exact flow-sensitive GR NaT masks after CFG/hoist mutations so
    // early-exit branch inversion proves non-NaT compare inputs precisely.
    if (HasAnyControlSpecGR && !HasAnyInlineAsm) {
      EntryGRNaTStorage = computeGRNaTEntryMasks(MF);
      EntryGRNaT = &EntryGRNaTStorage;
    }

    // Fold fallthrough early-exit `br.cloop` latches and invert jump-over-exit
    // branches targeting single-pred `br.cloop`/branch blocks into `.mbb`/`.bbb`.
    if (foldEarlyExitBranchAndCountedLoops(CoIssuedCalls, EntryGRNaT,
                                           HasAnyControlSpecGR,
                                           HasAnyControlSpecFP))
      Changed = true;
  }

  // Phase 1: Per-MBB cycle scheduling, multi-way branch packing, and
  // intra-region mid-bundle stop fusion (leaving bundles unfinalized so
  // cross-block predecessor NOP-slot filling can hoist cleanly).
  auto scheduleSingleMBB = [&](MachineBasicBlock &MBB) {
    MachinePredicateGraph MPG;
    if (!OptNone)
      MPG.build(MBB, TII, TRI);

    IA64MCChecker Checker;
    Checker.setItanium1(STI.isItanium1());

    SmallVector<MachineInstr *, 32> RegionInsts;
    SmallVector<PendingMeta, 8> RegionMetas;
    MBBScheduleState &State = MBBStates[&MBB];

    bool PrevWasFrameSetup = false;
    bool RegionHasFrameSetup = false;
    bool RegionHasFrameSetupCall = false;
    PrologueCarryOver CarryOver;

    auto flushRegion = [&](MachineBasicBlock::instr_iterator RunEnd,
                           bool FollowedByBody = false) {
      if (RegionInsts.empty()) {
        RegionMetas.clear();
        RegionHasFrameSetup = false;
        RegionHasFrameSetupCall = false;
        if (!FollowedByBody && CarryOver.Active) {
          CarryOver.Active = false;
          Checker.resetGroup();
        }
        return;
      }
      // At -O1+, interleave non-chkstk FrameSetup prologue ops with entry body
      // ops in a single scheduling region (SCRA unwind records exact per-slot
      // `when` offsets). Keep -O0/optnone and Windows `__chkstk` prologue
      // prefixes strictly isolated in program order.
      bool PreserveOrder = OptNone || RegionHasFrameSetupCall;
      bool IsIsolatedFrameSetup = RegionHasFrameSetup && PreserveOrder;
      bool Reordered = scheduleRegion(
          MBB, RegionInsts, RegionMetas, RunEnd, PreserveOrder,
          IsIsolatedFrameSetup, FollowedByBody, CarryOver, MPG, Checker, BAAPtr,
          State);
      RegionHasFrameSetup = false;
      RegionHasFrameSetupCall = false;
      State.AnyReordered |= Reordered;
      State.HasTrailingBarrier = false;
      Changed = true;
    };

    for (auto It = MBB.begin(), End = MBB.end(); It != End;) {
      MachineInstr &MI = *It++;

      if (MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM) {
        flushRegion(MI.getIterator());
        MI.eraseFromParent();
        Checker.resetGroup();
        Changed = true;
        continue;
      }

      if (isTransparentMeta(MI)) {
        if (!RegionInsts.empty())
          RegionMetas.push_back(
              {&MI, RegionInsts.back(), nullptr,
               static_cast<unsigned>(RegionInsts.size())});
        else if (State.Bundles.empty() && !MI.isDebugInstr())
          State.HasLeadingBarrier = true;
        continue;
      }

      if (isHardRegionBarrier(MI)) {
        flushRegion(MI.getIterator());
        if (State.Bundles.empty()) {
          if (MI.isEHLabel() && !MBB.isEHPad())
            State.HasLeadingEHLabel = true;
          else
            State.HasLeadingBarrier = true;
        }
        State.HasTrailingBarrier = true;
        // Reset both group and predicate-relation state across inline asm,
        // labels, and pre-bundled packets to match IA64AsmParser / llvm-ias.
        Checker.resetAll();
        continue;
      }

      const uint64_t TS = MI.getDesc().TSFlags;
      IA64::UnitKind Unit = IA64::getUnitKind(TS);
      if (Unit == IA64::UnitNone || Unit == IA64::UnitL) {
        // Non-slot pseudo (e.g., CLEANUPRET / CATCHRET): flush and reset all.
        flushRegion(MI.getIterator());
        if (State.Bundles.empty())
          State.HasLeadingBarrier = true;
        State.HasTrailingBarrier = true;
        Checker.resetAll();
        continue;
      }

      // At -O0/optnone, keep FrameSetup prologues isolated from body ops. At
      // -O1+, allow entry FrameSetup ops to interleave with the immediately
      // following body ops (flushing only if FrameSetup ever reappears after
      // body ops; Windows `__chkstk` calls flush automatically below).
      const bool CurIsFrameSetup = MI.getFlag(MachineInstr::FrameSetup);
      if (!RegionInsts.empty() && PrevWasFrameSetup != CurIsFrameSetup &&
          (OptNone || (!PrevWasFrameSetup && CurIsFrameSetup)))
        flushRegion(MI.getIterator(),
                    /*FollowedByBody=*/PrevWasFrameSetup && !CurIsFrameSetup);
      PrevWasFrameSetup = CurIsFrameSetup;

      // Enforce compile-time region size cap cleanly.
      if (RegionInsts.size() >= MaxRegionInsts)
        flushRegion(MI.getIterator());

      for (auto ItM = RegionMetas.rbegin(), EndM = RegionMetas.rend();
           ItM != EndM && ItM->NextMI == nullptr; ++ItM)
        ItM->NextMI = &MI;

      RegionInsts.push_back(&MI);
      if (CurIsFrameSetup) {
        RegionHasFrameSetup = true;
        if (MI.isCall())
          RegionHasFrameSetupCall = true;
      }

      // Keep consecutive terminators in the same scheduling region so up to 3
      // branches pack into .mbb/.bbb! Flush after a non-terminator call unless
      // the next real instruction is either a mutually-exclusive predicated
      // call (up to MaxB) or a trailing branch paired with a predicated call.
      if (MI.isCall() && !MI.isTerminator()) {
        bool NextIsPackableWithCall = false;
        if (!OptNone) {
          for (auto Look = It; Look != End; ++Look) {
            if (isTransparentMeta(*Look))
              continue;
            if (Look->isCall() && !Look->isTerminator()) {
              unsigned CallRunLen = 0;
              bool DisjointFromAll = true;
              for (auto RIt = RegionInsts.rbegin(), REnd = RegionInsts.rend();
                   RIt != REnd; ++RIt) {
                if (!(*RIt)->isCall() || (*RIt)->isTerminator())
                  break;
                ++CallRunLen;
                if (!MPG.areInstsDisjoint(**RIt, *Look)) {
                  DisjointFromAll = false;
                  break;
                }
              }
              if (DisjointFromAll && CallRunLen < Limits.MaxB)
                NextIsPackableWithCall = true;
            } else if (Pattern2CoIssueCalls.contains(&MI) &&
                       extractInstQP(MI) != IA64::P0 && Look->isBranch() &&
                       Look->isTerminator() &&
                       IA64::getUnitKind(Look->getDesc().TSFlags) ==
                           IA64::UnitB) {
              NextIsPackableWithCall = true;
            }
            break;
          }
        }
        if (!NextIsPackableWithCall)
          flushRegion(It.getInstrIterator());
      } else if (OptNone && isRegionTerminatingOp(MI)) {
        flushRegion(It.getInstrIterator());
      }
    }

    flushRegion(MBB.instr_end());
  };

  for (MachineBasicBlock &MBB : MF) {
    scheduleSingleMBB(MBB);

    // Transactional commit / rollback guard for co-issued fallthrough br.call:
    //   - Pattern 1 (`(p) br.cond | br.call`): CallMI must pack into the SAME
    //     final terminator bundle (`State.Bundles.back().HasTerminator`).
    //   - Pattern 2 (`(p) br.call | br.cond OtherBB`): CallMI and PairedTermBr
    //     must pack into the SAME final bundle (so CallMI returns directly to
    //     FallBB instead of landing on PairedTermBr!).
    if (auto CIt = CoIssuedCalls.find(&MBB); CIt != CoIssuedCalls.end()) {
      CoIssuedCallRecord &Rec = CIt->second;
      MBBScheduleState &State = MBBStates[&MBB];
      bool PackedTogether = false;
      if (!State.Bundles.empty() && State.Bundles.back().HasTerminator) {
        const PlannedBundle &LastPB = State.Bundles.back();
        bool HasCall = false;
        bool HasPaired = (Rec.PairedTermBr == nullptr);
        for (unsigned S = 0; S < LastPB.NumSlots; ++S) {
          if (LastPB.IsNopSlot[S])
            continue;
          if (LastPB.Slots[S] == Rec.CallMI)
            HasCall = true;
          if (Rec.PairedTermBr && LastPB.Slots[S] == Rec.PairedTermBr)
            HasPaired = true;
        }
        PackedTogether = HasCall && HasPaired;
      }

      if (PackedTogether) {
        noteCondBranchCallCoIssues();
        if (Rec.ReplacedCondBr) {
          MF.deleteMachineInstr(Rec.ReplacedCondBr);
          Rec.ReplacedCondBr = nullptr;
        }
      } else {
        auto restoreFallLiveIns = [&]() {
          auto FallInsertPt = Rec.FallBB->begin();
          while (FallInsertPt != Rec.FallBB->end() &&
                 FallInsertPt->isDebugInstr())
            ++FallInsertPt;
          Rec.FallBB->splice(FallInsertPt, &MBB, Rec.CallMI->getIterator());

          SmallVector<MCRegister, 16> CurFallLIs;
          for (const auto &LI : Rec.FallBB->liveins())
            CurFallLIs.push_back(LI.PhysReg);
          for (MCRegister R : CurFallLIs)
            Rec.FallBB->removeLiveIn(R);
          for (const auto &LI : Rec.OrigFallLiveIns)
            Rec.FallBB->addLiveIn(LI);
        };

        if (!Rec.ReplacedCondBr && !State.Bundles.empty()) {
          // Pattern 1 fast O(1) rollback: pop trailing CallMI-only bundle.
          PlannedBundle &LastPB = State.Bundles.back();
          bool SoleCallInLastBundle = false;
          unsigned OtherRealOps = 0;
          for (unsigned S = 0; S < LastPB.NumSlots; ++S) {
            if (LastPB.IsNopSlot[S])
              continue;
            if (LastPB.Slots[S] == Rec.CallMI)
              SoleCallInLastBundle = true;
            else
              ++OtherRealOps;
          }
          assert(SoleCallInLastBundle && OtherRealOps == 0 &&
                 "Co-issued br.call spilling past terminator must be sole op");
          if (SoleCallInLastBundle && OtherRealOps == 0) {
            const unsigned PoppedIdx =
                static_cast<unsigned>(State.Bundles.size() - 1);
            for (unsigned S = 0; S < LastPB.NumSlots; ++S)
              if (LastPB.IsNopSlot[S])
                LastPB.Slots[S]->eraseFromParent();
            State.MIToBundleIdx.erase(Rec.CallMI);
            State.Bundles.pop_back();

            if (!State.EmitRecords.empty() &&
                State.EmitRecords.back().BundleEndIdx == PoppedIdx + 1) {
              RegionEmitRecord &ER = State.EmitRecords.back();
              ER.BundleEndIdx = PoppedIdx;
              llvm::erase(ER.OrigInsts, Rec.CallMI);
              if (ER.BundleStartIdx >= ER.BundleEndIdx) {
                if (!ER.Metas.empty()) {
                  if (State.EmitRecords.size() >= 2) {
                    RegionEmitRecord &PrevER =
                        State.EmitRecords[State.EmitRecords.size() - 2];
                    MachineInstr *PrevAnchor = PrevER.OrigInsts.empty()
                                                   ? nullptr
                                                   : PrevER.OrigInsts.back();
                    unsigned PrevOrigPos =
                        static_cast<unsigned>(PrevER.OrigInsts.size());
                    for (PendingMeta &PM : ER.Metas) {
                      PM.AnchorMI = PrevAnchor;
                      PM.OrigRegionPos = PrevOrigPos;
                      PrevER.Metas.push_back(PM);
                    }
                  } else {
                    for (const PendingMeta &PM : ER.Metas)
                      if (PM.MI->isKill())
                        PM.MI->eraseFromParent();
                  }
                }
                State.EmitRecords.pop_back();
              }
            }

            restoreFallLiveIns();
            State.AnyReordered = true;
            fixupKillsPredicatedSafe(MBB, MRI, TRI);
            fixupKillsPredicatedSafe(*Rec.FallBB, MRI, TRI);
          }
        } else {
          // Pattern 2 full rollback: erase planned NOPs, reset any unit-routed
          // chk.s pseudos back to their dual-unit GR forms, restore original
          // `(p) br.cond FallBB`, return unpredicated CallMI to FallBB, and
          // re-schedule MBB cleanly.
          for (PlannedBundle &PB : State.Bundles) {
            for (unsigned S = 0; S < PB.NumSlots; ++S)
              if (PB.IsNopSlot[S])
                PB.Slots[S]->eraseFromParent();
          }
          for (auto [ChkMI, OrigOpc] : Rec.OrigPredChkSOpcs)
            ChkMI->setDesc(TII.get(OrigOpc));
          State = MBBScheduleState{};

          Pattern2CoIssueCalls.erase(Rec.CallMI);
          int PIdx = Rec.CallMI->findFirstPredOperandIdx();
          if (PIdx >= 0) {
            Rec.CallMI->getOperand(PIdx).setReg(IA64::P0);
            Rec.CallMI->getOperand(PIdx).setIsKill(false);
            Rec.CallMI->getOperand(PIdx).setIsUndef(false);
          }
          if (Rec.ReplacedCondBr && Rec.PairedTermBr) {
            MBB.insert(Rec.PairedTermBr->getIterator(), Rec.ReplacedCondBr);
            Rec.ReplacedCondBr = nullptr;
          }
          restoreFallLiveIns();
          fixupKillsPredicatedSafe(MBB, MRI, TRI);
          fixupKillsPredicatedSafe(*Rec.FallBB, MRI, TRI);
          scheduleSingleMBB(MBB);
        }
      }
    }
  }

  // Phase 2: Cross-block single-predecessor NOP-slot filling.
  if (fillPredecessorNopSlots(MBBStates, BAAPtr))
    Changed = true;

  // Phase 2.5a: Zero-cost post-bundling free-slot lfetch.nt1 / lfetch.excl.nt1
  // software prefetching inside innermost strided loops.
  if (postBundlePrefetchLoops(MBBStates))
    Changed = true;

  // Phase 2.5b: Branch-hint calibration (.few/.many, .sptk/.dptk/.dpnt) using
  // MachineBranchProbabilityInfo, MachineLoopInfo, and final bundle counts.
  if (calibrateBranchHints(MBBStates))
    Changed = true;

  // Phase 3: Per-MBB kill fixup, TargetOpcode::BUNDLE finalization, and
  // transparent meta re-attachment.
  for (MachineBasicBlock &MBB : MF) {
    auto It = MBBStates.find(&MBB);
    if (It != MBBStates.end())
      finalizeMBB(MBB, It->second);
  }

  // Phase 4: Trailing 16-byte sentinel bundle for call-ending regions.
  emitTrailingCallSentinels(Changed);
  return Changed;
}


} // namespace llvm::ia64_vliw

//===----------------------------------------------------------------------===//
// Legacy Pass Manager & New Pass Manager Entry Points
//===----------------------------------------------------------------------===//

namespace {

class IA64VLIWBundlerSchedulerLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64VLIWBundlerSchedulerLegacy() : MachineFunctionPass(ID) {
    initializeIA64VLIWBundlerSchedulerLegacyPass(
        *PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 unified VLIW bundler and scheduler pass";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<AAResultsWrapperPass>();
    AU.addPreserved<AAResultsWrapperPass>();
    AU.addRequired<MachineBranchProbabilityInfoWrapperPass>();
    AU.addRequired<MachineLoopInfoWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    AliasAnalysis *AA = &getAnalysis<AAResultsWrapperPass>().getAAResults();
    const MachineBranchProbabilityInfo *MBPI =
        &getAnalysis<MachineBranchProbabilityInfoWrapperPass>().getMBPI();
    MachineLoopInfo *MLI =
        &getAnalysis<MachineLoopInfoWrapperPass>().getLI();
    IA64VLIWBundlerScheduler Sched(MF, AA, MBPI, MLI);
    return Sched.run();
  }
};

} // end anonymous namespace

char IA64VLIWBundlerSchedulerLegacy::ID = 0;

INITIALIZE_PASS_BEGIN(IA64VLIWBundlerSchedulerLegacy,
                      "ia64-vliw-bundler-scheduler",
                      "IA-64 unified VLIW bundler and scheduler pass", false,
                      false)
INITIALIZE_PASS_DEPENDENCY(AAResultsWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineBranchProbabilityInfoWrapperPass)
INITIALIZE_PASS_DEPENDENCY(MachineLoopInfoWrapperPass)
INITIALIZE_PASS_END(IA64VLIWBundlerSchedulerLegacy,
                    "ia64-vliw-bundler-scheduler",
                    "IA-64 unified VLIW bundler and scheduler pass", false, false)

FunctionPass *llvm::createIA64VLIWBundlerSchedulerPass() {
  return new IA64VLIWBundlerSchedulerLegacy();
}

PreservedAnalyses IA64VLIWBundlerSchedulerPass::run(
    MachineFunction &MF, MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  auto &FAM = MFAM.getResult<FunctionAnalysisManagerMachineFunctionProxy>(MF)
                  .getManager();
  AliasAnalysis *AA = &FAM.getResult<AAManager>(MF.getFunction());
  const bool OptNone = MF.getFunction().hasOptNone() ||
                       MF.getTarget().getOptLevel() == CodeGenOptLevel::None;
  const MachineBranchProbabilityInfo *MBPI =
      OptNone ? nullptr : &MFAM.getResult<MachineBranchProbabilityAnalysis>(MF);
  MachineLoopInfo *MLI =
      OptNone ? nullptr : &MFAM.getResult<MachineLoopAnalysis>(MF);

  IA64VLIWBundlerScheduler Sched(MF, AA, MBPI, MLI);
  if (!Sched.run())
    return PreservedAnalyses::all();

  auto PA = getMachineFunctionPassPreservedAnalyses();
  if (!Sched.didModifyCFG()) {
    PA.preserveSet<CFGAnalyses>();
    if (!OptNone) {
      PA.preserve<MachineBranchProbabilityAnalysis>();
      PA.preserve<MachineLoopAnalysis>();
    }
  }
  return PA;
}
