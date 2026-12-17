//===-- IA64VLIWGlobalHoist.cpp - IA-64 Cross-Branch Wavefront Hoisting & Call Co-Issue ===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "IA64VLIWCommon.h"

using namespace llvm;

namespace llvm::ia64_vliw {

//===----------------------------------------------------------------------===//
// Post-RA Cross-Branch Global Wavefront Hoisting & Fallthrough Call Co-Issue
//===----------------------------------------------------------------------===//

static bool isVolatileScratchGR(MCRegister Reg) {
  return (Reg >= IA64::R14 && Reg <= IA64::R31) ||
         (Reg >= IA64::R2 && Reg <= IA64::R3) ||
         (Reg >= IA64::R8 && Reg <= IA64::R11);
}

static bool isVolatileScratchFR(MCRegister Reg, bool AllowHighFRRename) {
  return (Reg >= IA64::F6 && Reg <= IA64::F15) ||
         (AllowHighFRRename && Reg >= IA64::F32 && Reg <= IA64::F127);
}

static bool isRenamableLocalPR(MCRegister Reg) {
  return Reg >= IA64::P1 && Reg <= IA64::P15;
}

static bool isMovToNonRetBROpc(unsigned Opc) {
  switch (Opc) {
  case IA64::MOV_TO_BR:
  case IA64::MOV_TO_BR_SPTK:
  case IA64::MOV_TO_BR_DPTK:
  case IA64::MOV_TO_BR_IMP:
  case IA64::MOV_TO_BR_SPTK_IMP:
  case IA64::MOV_TO_BR_DPTK_IMP:
    return true;
  default:
    return false;
  }
}

static bool isPureNonTrappingFPUOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::FMERGE_S:
  case IA64::FMERGE_NS:
  case IA64::FMERGE_SE:
  case IA64::FPMERGE_S:
  case IA64::FPMERGE_NS:
  case IA64::FPMERGE_SE:
  case IA64::FAND:
  case IA64::FANDCM:
  case IA64::FOR:
  case IA64::FXOR:
  case IA64::FSWAP:
  case IA64::FSWAP_NL:
  case IA64::FSWAP_NR:
  case IA64::FMIX_LR:
  case IA64::FMIX_R:
  case IA64::FMIX_L:
  case IA64::FSXT_R:
  case IA64::FSXT_L:
  case IA64::FSELECT:
  case IA64::FCVT_XF:
  case IA64::XMA_L:
  case IA64::XMA_H:
  case IA64::XMA_HU:
    return true;
  default:
    return false;
  }
}

static bool isPureSetfGetfOpc(unsigned Opc, bool HasAnyControlSpecFP) {
  switch (Opc) {
  case IA64::SETF_SIG:
  case IA64::SETF_EXP:
  case IA64::SETF_S:
  case IA64::SETF_D:
    return true;
  case IA64::GETF_SIG:
  case IA64::GETF_EXP:
  case IA64::GETF_S:
  case IA64::GETF_D:
    return !HasAnyControlSpecFP;
  default:
    return false;
  }
}


/// Extract the raw physical GR base pointer operand of a single-def,
/// non-post-increment M-unit load without stream-prefetch filtering.
static MCRegister getRawLoadBasePtrReg(const MachineInstr &MI) {
  if (!MI.mayLoad() || MI.mayStore() || MI.getNumDefs() != 1 ||
      MI.getNumOperands() < 2)
    return MCRegister();
  const MachineOperand &BaseMO = MI.getOperand(1);
  if (!BaseMO.isReg() || BaseMO.isDef() || !BaseMO.getReg().isPhysical())
    return MCRegister();
  MCRegister BaseR = BaseMO.getReg().asMCReg();
  if (!IA64::GRRegClass.contains(BaseR))
    return MCRegister();
  return BaseR;
}

/// Return true if \p MI is a guaranteed non-trapping post-RA instruction safe
/// to execute speculatively across a conditional branch (when its defs are
/// dead on all alternate exits), or non-speculatively when \p AllowNonSpecLoads
/// is true (unconditional single-successor edge with no preceding trap barrier).
/// Sets \p OutIsSafeLoad and \p OutIsInvariantLoad when \p MI is a load.
static bool isSpeculativelySafePostRAHoistOp(
    const MachineInstr &MI, const IA64InstrInfo &TII,
    const MachineRegisterInfo &MRI, const MachineFrameInfo &MFI,
    const SmallSet<MCRegister, 32> &ForbiddenDefs,
    const SmallSet<MCRegister, 16> &ProvenNonNaTGRs,
    const SmallSet<MCRegister, 16> &ProvenConstGPBase,
    const SmallSet<MCRegister, 16> &ProvenConstStackBase, bool AllowSafeLoads,
    bool AllowSpecControlLoads, bool AllowNonSpecLoads,
    bool PredTailAllowsStackLoad, bool HasAnyControlSpecGR,
    bool HasAnyControlSpecFP, bool &OutIsSafeLoad, bool &OutIsInvariantLoad) {
  OutIsSafeLoad = false;
  OutIsInvariantLoad = false;

  const uint64_t TS = MI.getDesc().TSFlags;
  const unsigned Opc = MI.getOpcode();
  if (MI.hasUnmodeledSideEffects() || MI.isBranch() || MI.isCall() ||
      MI.isReturn() || MI.isTerminator() || MI.getDesc().isTrap() ||
      MI.isInlineAsm() || MI.isPseudo() || MI.isBundle() ||
      MI.isMetaInstruction() || MI.isDebugInstr() ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || MI.mayRaiseFPException() ||
      IA64::isPlaceFirst(TS) || IA64::isPlaceLast(TS) ||
      IA64::isPlaceSlot2(TS) || (TS & IA64::TSFlagsPlaceStopBefore) != 0 ||
      (TS & IA64::TSFlagsPlaceStopAfter) != 0 || IA64::isNopOrHint(TS) ||
      IA64::getCheckKind(TS) != IA64::Check_None ||
      IA64::getALATKind(TS) != IA64::ALAT_None ||
      IA64::getParallelCmpKind(TS) != IA64::ParCmpNone)
    return false;

  // Must be unpredicated (qp == p0).
  if (extractInstQP(MI) != IA64::P0)
    return false;

  const IA64::UnitKind U = IA64::getUnitKind(TS);
  if (MI.mayStore())
    return false;

  if (MI.mayLoad()) {
    if (U != IA64::UnitM || MI.hasOrderedMemoryRef() ||
        isOrderedMemoryOp(MI, TII) || isLd8FillOpc(Opc) || IA64::isLdfp(TS) ||
        MI.getNumDefs() != 1)
      return false;

    const auto SpecKind = IA64::getSpecKind(TS);
    if (SpecKind == IA64::Spec_Control) {
      // Hardware control-speculative loads (`ld*.s`) defer all data faults and
      // NaT consumption into NaT/NaTVal on the destination register. Require
      // unordered non-volatile memory semantics and SP stability.
      if (!AllowSpecControlLoads || !PredTailAllowsStackLoad)
        return false;
      for (const MachineMemOperand *MMO : MI.memoperands()) {
        if (!MMO->isLoad() || MMO->isStore() || MMO->isVolatile() ||
            MMO->isAtomic() || !MMO->isUnordered())
          return false;
      }
      OutIsSafeLoad = true;
      OutIsInvariantLoad = false;
    } else if (SpecKind != IA64::Spec_None) {
      return false;
    } else {
      bool ProvenSafe = false;
      bool AllInvariant = true;
      if (AllowSafeLoads && !MI.memoperands_empty()) {
        MCRegister BaseR = getRawLoadBasePtrReg(MI);
        if (BaseR.isValid()) {
          ProvenSafe = true;
          for (const MachineMemOperand *MMO : MI.memoperands()) {
            if (!MMO->isLoad() || MMO->isStore() || MMO->isVolatile() ||
                MMO->isAtomic() || !MMO->getSize().hasValue()) {
              ProvenSafe = false;
              break;
            }
            const uint64_t AccessBytes = MMO->getSize().getValue();
            if (AccessBytes == 0 || AccessBytes > 8 ||
                !isPowerOf2_64(AccessBytes) ||
                MMO->getAlign().value() < AccessBytes) {
              ProvenSafe = false;
              break;
            }
            const PseudoSourceValue *PSV = MMO->getPseudoValue();
            if (!PSV) {
              ProvenSafe = false;
              break;
            }
            if (PSV->isGOT()) {
              if (!ProvenConstGPBase.contains(BaseR)) {
                ProvenSafe = false;
                break;
              }
              continue;
            }
            if (PSV->isConstantPool()) {
              if (!ProvenConstGPBase.contains(BaseR) || MMO->getOffset() < 0) {
                ProvenSafe = false;
                break;
              }
              continue;
            }
            AllInvariant = false;
            if (PredTailAllowsStackLoad && ProvenConstStackBase.contains(BaseR)) {
              if (const auto *FSV =
                      dyn_cast<FixedStackPseudoSourceValue>(PSV)) {
                int FI = FSV->getFrameIndex();
                int64_t Off = MMO->getOffset();
                int64_t ObjSize = MFI.getObjectSize(FI);
                if (!MFI.isVariableSizedObjectIndex(FI) &&
                    !MFI.isDeadObjectIndex(FI) && Off >= 0 && ObjSize > 0 &&
                    static_cast<uint64_t>(Off) + AccessBytes <=
                        static_cast<uint64_t>(ObjSize))
                  continue;
              }
            }
            ProvenSafe = false;
            break;
          }
        }
      }
      if (ProvenSafe) {
        OutIsSafeLoad = true;
        OutIsInvariantLoad = AllInvariant;
      } else if (AllowNonSpecLoads && PredTailAllowsStackLoad) {
        // Non-speculative unconditional edge: allow regular unordered loads
        // subject to full store-alias disambiguation.
        for (const MachineMemOperand *MMO : MI.memoperands()) {
          if (!MMO->isLoad() || MMO->isStore() || MMO->isVolatile() ||
              MMO->isAtomic() || !MMO->isUnordered())
            return false;
        }
        OutIsSafeLoad = true;
        OutIsInvariantLoad = false;
      } else {
        return false;
      }
    }
  } else {
    bool OpcAllowed = false;
    if (U == IA64::UnitA) {
      // Pure integer ALU and non-parallel integer compares (`cmp*.unc`).
      OpcAllowed = !IA64::isFP(TS);
    } else if (U == IA64::UnitI) {
      if (IA64InstrInfo::isPureIUnitALU(Opc))
        OpcAllowed = true;
      else if (MI.getDesc().isCompare() && !IA64::isFP(TS))
        OpcAllowed = true; // tbit*.unc / tnat*.unc
      else if (isMovToNonRetBROpc(Opc)) {
        // Intel SDM Vol. 3: `mov bX = rY` raises Register NaT Consumption if
        // GR[rY].nat == 1; guard with ProvenNonNaTGRs when ld*.s is present.
        if (!HasAnyControlSpecGR) {
          OpcAllowed = true;
        } else if (MI.getNumOperands() >= 2 && MI.getOperand(1).isReg() &&
                   MI.getOperand(1).getReg().isPhysical() &&
                   ProvenNonNaTGRs.contains(
                       MI.getOperand(1).getReg().asMCReg())) {
          OpcAllowed = true;
        }
      }
    } else if (U == IA64::UnitX) {
      OpcAllowed = (Opc == IA64::MOVL);
    } else if (U == IA64::UnitM) {
      OpcAllowed = isPureSetfGetfOpc(Opc, HasAnyControlSpecFP);
    } else if (U == IA64::UnitF) {
      OpcAllowed = isPureNonTrappingFPUOpc(Opc);
    }
    if (!OpcAllowed)
      return false;
  }

  // Validate ALL operands: physical regs only, no RegMasks, no special AR
  // accesses, and EVERY non-constant def (including `dead` defs, which still
  // physically overwrite the register!) must be legal & non-forbidden.
  bool HasLiveDef = false;
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask())
      return false;
    if (!MO.isReg())
      continue;
    if (!MO.getReg().isPhysical())
      return false;
    MCRegister Reg = MO.getReg().asMCReg();
    if (MO.isDef()) {
      if (isConstantHardwiredReg(Reg))
        continue;
      if (MRI.isReserved(Reg) || ForbiddenDefs.contains(Reg) ||
          Reg == IA64::R1 || Reg == IA64::R12 || Reg == IA64::R13 ||
          (Reg >= IA64::AR0 && Reg <= IA64::AR127))
        return false;
      if (IA64::BRRegClass.contains(Reg) && Reg != IA64::B6 &&
          Reg != IA64::B7)
        return false;
      if (!MO.isDead())
        HasLiveDef = true;
    } else if (MO.isUndef() && MO.isImplicit()) {
      continue;
    } else {
      if (Reg == IA64::AR36 || Reg == IA64::AR40 || Reg == IA64::AR64 ||
          Reg == IA64::AR65 || Reg == IA64::AR66)
        return false;
    }
  }

  return HasLiveDef;
}

static bool isRenamableLocalGR(MCRegister Reg) {
  return isVolatileScratchGR(Reg) || (Reg >= IA64::R32 && Reg <= IA64::R127);
}

static bool isRenamableLocalFR(MCRegister Reg, bool AllowHighFRRename) {
  return isVolatileScratchFR(Reg, AllowHighFRRename);
}

/// On-demand anti-dependency scratch GR/FR renamer for cross-branch hoisting:
/// when a single-def candidate \p *MIIt writes a block-local GR or volatile FR
/// \p DefReg that is live on an alternate exit or read by a skipped earlier op
/// in \p SuccBB, attempt to rename \p DefReg's block-local live range in
/// \p SuccBB to a free volatile scratch register at zero RSE sof cost.
static MCRegister tryRenameLocalScratchDefForHoist(
    MachineBasicBlock &SuccBB, MachineBasicBlock::iterator MIIt,
    MCRegister DefReg, bool AllowHighFRRename, const IA64InstrInfo &TII,
    const TargetRegisterInfo &TRI, const MachineRegisterInfo &MRI,
    const LivePhysRegs &OtherExitLive, const LivePhysRegs &SuccLiveIn,
    const LivePhysRegs &SuccLiveOut, const LiveRegUnits &BlockedInSucc,
    const LiveRegUnits &PredTailDefs,
    const SmallSet<MCRegister, 32> &ForbiddenDefs) {
  const bool IsGR = isRenamableLocalGR(DefReg);
  const bool IsFR = !IsGR && isRenamableLocalFR(DefReg, AllowHighFRRename);
  if ((!IsGR && !IsFR) || MRI.isReserved(DefReg) ||
      ForbiddenDefs.contains(DefReg))
    return MCRegister();
  const bool OrigIsStacked = IsGR && (DefReg >= IA64::R32 && DefReg <= IA64::R127);

  MachineInstr &DefMI = *MIIt;
  int DefOpIdx = -1;
  for (unsigned I = 0, E = DefMI.getNumOperands(); I < E; ++I) {
    const MachineOperand &MO = DefMI.getOperand(I);
    if (!MO.isReg() || !MO.getReg().isPhysical())
      continue;
    if (MO.isDef()) {
      if (MO.isImplicit() || MO.isTied() || MO.isDead() ||
          MO.getReg() != Register(DefReg) || DefOpIdx != -1)
        return MCRegister();
      DefOpIdx = static_cast<int>(I);
    } else if (MO.isImplicit() && MO.getReg() == Register(DefReg)) {
      return MCRegister();
    }
  }
  if (DefOpIdx < 0)
    return MCRegister();

  const TargetRegisterClass *DefRC = TII.getRegClass(DefMI.getDesc(), DefOpIdx);
  if (!DefRC)
    return MCRegister();

  // Trace the complete local live range of DefReg in SuccBB after MIIt.
  SmallVector<std::pair<MachineInstr *, unsigned>, 8> UseOps;
  SmallVector<std::pair<MachineInstr *, unsigned>, 4> DebugOps;
  SmallVector<const TargetRegisterClass *, 4> ReqRCs;
  ReqRCs.push_back(DefRC);

  LiveRegUnits UsedInSpan(TRI);
  auto markInstRegs = [&](const MachineInstr &J) {
    if (J.isDebugInstr() || J.isKill())
      return;
    for (const MachineOperand &MO : J.operands()) {
      if (MO.isReg() && MO.getReg().isPhysical())
        UsedInSpan.addReg(MO.getReg().asMCReg());
      else if (MO.isRegMask()) {
        if (IsGR) {
          for (unsigned R = IA64::R2; R <= IA64::R31; ++R)
            if (isVolatileScratchGR(R) && MO.clobbersPhysReg(R))
              UsedInSpan.addReg(R);
        } else {
          for (unsigned F = IA64::F6; F <= IA64::F15; ++F)
            if (MO.clobbersPhysReg(F))
              UsedInSpan.addReg(F);
          if (AllowHighFRRename) {
            for (unsigned F = IA64::F32; F <= IA64::F127; ++F)
              if (MO.clobbersPhysReg(F))
                UsedInSpan.addReg(F);
          }
        }
      }
    }
  };

  // Mark all regs touched before and at MIIt in SuccBB.
  for (auto PreIt = SuccBB.begin(); PreIt != std::next(MIIt); ++PreIt)
    markInstRegs(*PreIt);

  bool ClosedInBlock = false;
  bool SeenControlExit = false;
  for (auto It = std::next(MIIt), End = SuccBB.end(); It != End; ++It) {
    MachineInstr &J = *It;
    if (J.isDebugInstr()) {
      for (unsigned I = 0, E = J.getNumOperands(); I < E; ++I) {
        const MachineOperand &MO = J.getOperand(I);
        if (MO.isReg() && MO.isUse() && MO.getReg() == Register(DefReg))
          DebugOps.push_back({&J, I});
      }
      continue;
    }
    if (J.isKill() || J.isCFIInstruction() || J.isEHLabel() || J.isPosition() ||
        J.isTransient())
      continue;
    if (J.isImplicitDef()) {
      if (!SeenControlExit && J.definesRegister(DefReg, &TRI)) {
        ClosedInBlock = true;
        break;
      }
      continue;
    }
    if (J.isMetaInstruction())
      continue;

    if (J.isBundle() || J.isInlineAsm() ||
        (J.isPseudo() && !isChkSPseudoOpc(J.getOpcode())) ||
        J.getFlag(MachineInstr::FrameSetup) ||
        J.getFlag(MachineInstr::FrameDestroy) ||
        IA64::isModSchedBranch(J.getDesc().TSFlags))
      return MCRegister();
    // Stacked GRs are call-preserved while replacement volatile scratch GRs
    // are call-clobbered; never extend a stacked-to-scratch rename across call.
    if (OrigIsStacked && J.isCall())
      return MCRegister();

    const bool IsControlExit = J.isTerminator() || J.isBranch() || J.isReturn();
    if (IsControlExit)
      SeenControlExit = true;
    bool KillsDefReg = false;
    const uint64_t JTS = J.getDesc().TSFlags;
    const bool JIsPred = isPredicatedNonUncond(J) ||
                         IA64::getCheckKind(JTS) != IA64::Check_None;
    bool TouchesDefRegUse = false;
    for (unsigned I = 0, E = J.getNumOperands(); I < E; ++I) {
      const MachineOperand &MO = J.getOperand(I);
      if (MO.isReg() && MO.getReg().isPhysical() &&
          MO.getReg() == Register(DefReg)) {
        if (MO.isUse()) {
          if (MO.isImplicit() || MO.isTied())
            return MCRegister(); // Never rewrite ABI implicit or chk.s tied use
          const TargetRegisterClass *RC = TII.getRegClass(J.getDesc(), I);
          if (!RC)
            return MCRegister();
          ReqRCs.push_back(RC);
          UseOps.push_back({&J, I});
          TouchesDefRegUse = true;
        } else if (MO.isDef()) {
          if (SeenControlExit || MO.isTied() || JIsPred)
            return MCRegister();
          KillsDefReg = true;
        }
      } else if (MO.isRegMask()) {
        if (MO.clobbersPhysReg(DefReg)) {
          if (SeenControlExit)
            return MCRegister();
          if (!JIsPred)
            KillsDefReg = true;
        }
      }
    }

    if (TouchesDefRegUse || !KillsDefReg)
      markInstRegs(J);

    if (KillsDefReg) {
      ClosedInBlock = true;
      break;
    }
  }

  if (UseOps.empty())
    return MCRegister();
  if (!ClosedInBlock && SuccLiveOut.contains(DefReg))
    return MCRegister();

  auto tryCandidate = [&](MCRegister Cand) -> bool {
    if (Cand == DefReg || MRI.isReserved(Cand) || ForbiddenDefs.contains(Cand))
      return false;
    if (OtherExitLive.contains(Cand) || SuccLiveIn.contains(Cand) ||
        !BlockedInSucc.available(Cand) || !PredTailDefs.available(Cand) ||
        !UsedInSpan.available(Cand))
      return false;
    for (const TargetRegisterClass *RC : ReqRCs) {
      if (!RC->contains(Cand))
        return false;
    }
    DefMI.getOperand(DefOpIdx).setReg(Cand);
    for (auto [UseMI, OpIdx] : UseOps)
      UseMI->getOperand(OpIdx).setReg(Cand);
    for (auto [DbgMI, OpIdx] : DebugOps)
      DbgMI->getOperand(OpIdx).setReg(Cand);
    return true;
  };

  if (IsGR) {
    static constexpr MCPhysReg GRCandidatePool[] = {
        IA64::R18, IA64::R19, IA64::R20, IA64::R21, IA64::R22, IA64::R23,
        IA64::R24, IA64::R25, IA64::R26, IA64::R27, IA64::R28, IA64::R29,
        IA64::R30, IA64::R31, IA64::R2,  IA64::R3,  IA64::R14, IA64::R15,
        IA64::R16, IA64::R17, IA64::R8,  IA64::R9,  IA64::R10, IA64::R11,
    };
    for (MCRegister Cand : GRCandidatePool) {
      if (tryCandidate(Cand))
        return Cand;
    }
  } else {
    static constexpr MCPhysReg LowFRPool[] = {
        IA64::F10, IA64::F11, IA64::F12, IA64::F13, IA64::F14, IA64::F15,
        IA64::F6,  IA64::F7,  IA64::F8,  IA64::F9,
    };
    for (MCRegister Cand : LowFRPool) {
      if (tryCandidate(Cand))
        return Cand;
    }
    if (AllowHighFRRename) {
      for (unsigned F = IA64::F32; F <= IA64::F127; ++F) {
        if (tryCandidate(F))
          return MCRegister(F);
      }
    }
  }

  return MCRegister();
}

/// On-demand volatile predicate register renamer for cross-branch hoisting:
/// when an unpredicated non-parallel compare/test (`cmp*.unc` / `tbit*.unc`) in
/// \p SuccBB defines one or two non-P0 predicate registers that conflict with
/// \p PredBB's branch predicate or skipped ops, rename each conflicting
/// block-local PR live range to a distinct free volatile PR (`p6..p15`), or
/// sink a dead PR def to `p0`. Commits atomically only if all defs succeed.
static bool tryRenameLocalScratchPRsForHoist(
    MachineBasicBlock &SuccBB, MachineBasicBlock::iterator MIIt,
    SmallVectorImpl<MCRegister> &AllDefRegs, const IA64InstrInfo &TII,
    const TargetRegisterInfo &TRI, const MachineRegisterInfo &MRI,
    const LivePhysRegs &OtherExitLive, const LivePhysRegs &SuccLiveIn,
    const LivePhysRegs &SuccLiveOut, const LiveRegUnits &BlockedInSucc,
    const LiveRegUnits &PredTailDefs, const LiveRegUnits &SkippedDefs,
    const SmallSet<MCRegister, 32> &ForbiddenDefs) {
  MachineInstr &DefMI = *MIIt;
  if (!EnableCrossBranchPRRename || AllDefRegs.empty() ||
      AllDefRegs.size() > 2 || extractInstQP(DefMI) != IA64::P0 ||
      IA64::getParallelCmpKind(DefMI.getDesc().TSFlags) != IA64::ParCmpNone)
    return false;

  for (MCRegister R : AllDefRegs) {
    if (!isRenamableLocalPR(R) || MRI.isReserved(R) ||
        ForbiddenDefs.contains(R) || !SkippedDefs.available(R))
      return false;
  }

  // Reject if SuccBB touches whole-PR state or opaque constructs anywhere.
  for (const MachineInstr &J : SuccBB) {
    if (J.isDebugInstr() || J.isKill())
      continue;
    unsigned Opc = J.getOpcode();
    if (Opc == IA64::MOV_FROM_PR || Opc == IA64::MOV_TO_PR ||
        Opc == IA64::MOV_TO_PR_ROT || Opc == IA64::CLRRRB ||
        Opc == IA64::CLRRRB_PR || J.isBundle() || J.isInlineAsm() ||
        J.getFlag(MachineInstr::FrameSetup) ||
        J.getFlag(MachineInstr::FrameDestroy))
      return false;
  }

  struct PRRenamePlan {
    unsigned DefOpIdx = 0;
    MCRegister OrigReg;
    MCRegister NewReg;
    bool IsDeadSink = false;
    SmallVector<std::pair<MachineInstr *, unsigned>, 8> UseOps;
    SmallVector<std::pair<MachineInstr *, unsigned>, 4> DebugOps;
  };
  SmallVector<PRRenamePlan, 2> Plans;
  SmallSet<MCRegister, 4> ChosenCands;

  for (unsigned OpIdx = 0, E = DefMI.getNumOperands(); OpIdx < E; ++OpIdx) {
    const MachineOperand &MO = DefMI.getOperand(OpIdx);
    if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
      continue;
    MCRegister DefReg = MO.getReg().asMCReg();
    if (isConstantHardwiredReg(DefReg))
      continue;
    if (MO.isImplicit() || MO.isTied() || !isRenamableLocalPR(DefReg))
      return false;
    const TargetRegisterClass *DefRC = TII.getRegClass(DefMI.getDesc(), OpIdx);
    if (!DefRC)
      return false;

    PRRenamePlan Plan;
    Plan.DefOpIdx = OpIdx;
    Plan.OrigReg = DefReg;

    if (MO.isDead()) {
      if (!DefRC->contains(IA64::P0))
        return false;
      Plan.NewReg = IA64::P0;
      Plan.IsDeadSink = true;
      Plans.push_back(std::move(Plan));
      continue;
    }

    const bool OrigIsCalleeSaved = (DefReg >= IA64::P1 && DefReg <= IA64::P5);
    SmallVector<const TargetRegisterClass *, 4> ReqRCs;
    ReqRCs.push_back(DefRC);
    LiveRegUnits UsedInSpan(TRI);
    auto markPRs = [&](const MachineInstr &J) {
      if (J.isDebugInstr() || J.isKill())
        return;
      for (const MachineOperand &JMO : J.operands()) {
        if (JMO.isReg() && JMO.getReg().isPhysical()) {
          MCRegister R = JMO.getReg().asMCReg();
          if (IA64::PRRegClass.contains(R))
            UsedInSpan.addReg(R);
        } else if (JMO.isRegMask()) {
          for (unsigned P = IA64::P6; P <= IA64::P15; ++P)
            if (JMO.clobbersPhysReg(P))
              UsedInSpan.addReg(P);
        }
      }
    };
    for (auto PreIt = SuccBB.begin(); PreIt != std::next(MIIt); ++PreIt)
      markPRs(*PreIt);

    bool ClosedInBlock = false;
    bool SeenControlExit = false;
    for (auto It = std::next(MIIt), End = SuccBB.end(); It != End; ++It) {
      MachineInstr &J = *It;
      if (J.isDebugInstr()) {
        for (unsigned I = 0, JE = J.getNumOperands(); I < JE; ++I) {
          const MachineOperand &JMO = J.getOperand(I);
          if (JMO.isReg() && JMO.isUse() && JMO.getReg() == Register(DefReg))
            Plan.DebugOps.push_back({&J, I});
        }
        continue;
      }
      if (J.isKill() || J.isCFIInstruction() || J.isEHLabel() ||
          J.isPosition() || J.isTransient())
        continue;
      if (J.isImplicitDef()) {
        if (!SeenControlExit && J.definesRegister(DefReg, &TRI)) {
          ClosedInBlock = true;
          break;
        }
        continue;
      }
      if (J.isMetaInstruction())
        continue;
      if ((J.isPseudo() && !isChkSPseudoOpc(J.getOpcode())) ||
          IA64::isModSchedBranch(J.getDesc().TSFlags))
        return false;
      if (OrigIsCalleeSaved && J.isCall())
        return false;

      const bool IsControlExit =
          J.isTerminator() || J.isBranch() || J.isReturn();
      if (IsControlExit)
        SeenControlExit = true;
      const uint64_t JTS = J.getDesc().TSFlags;
      const bool JIsPred =
          isPredicatedNonUncond(J) ||
          IA64::getCheckKind(JTS) != IA64::Check_None ||
          IA64::getParallelCmpKind(JTS) != IA64::ParCmpNone;
      bool KillsDefReg = false;
      bool TouchesDefUse = false;
      for (unsigned I = 0, JE = J.getNumOperands(); I < JE; ++I) {
        const MachineOperand &JMO = J.getOperand(I);
        if (JMO.isReg() && JMO.getReg().isPhysical() &&
            JMO.getReg() == Register(DefReg)) {
          if (JMO.isUse()) {
            if (JMO.isImplicit() || JMO.isTied())
              return false;
            const TargetRegisterClass *RC = TII.getRegClass(J.getDesc(), I);
            if (!RC)
              return false;
            ReqRCs.push_back(RC);
            Plan.UseOps.push_back({&J, I});
            TouchesDefUse = true;
          } else if (JMO.isDef()) {
            if (SeenControlExit || JMO.isTied() || JIsPred)
              return false;
            KillsDefReg = true;
          }
        } else if (JMO.isRegMask()) {
          if (JMO.clobbersPhysReg(DefReg)) {
            if (SeenControlExit)
              return false;
            if (!JIsPred)
              KillsDefReg = true;
          }
        }
      }
      if (TouchesDefUse || !KillsDefReg)
        markPRs(J);
      if (KillsDefReg) {
        ClosedInBlock = true;
        break;
      }
    }

    if (Plan.UseOps.empty())
      return false;
    if (!ClosedInBlock && SuccLiveOut.contains(DefReg))
      return false;

    static constexpr MCPhysReg PRCandidatePool[] = {
        IA64::P7,  IA64::P8,  IA64::P9,  IA64::P10, IA64::P11,
        IA64::P12, IA64::P13, IA64::P14, IA64::P15, IA64::P6,
    };
    MCRegister Chosen;
    for (MCRegister Cand : PRCandidatePool) {
      if (Cand == DefReg || ChosenCands.contains(Cand) ||
          MRI.isReserved(Cand) || ForbiddenDefs.contains(Cand))
        continue;
      if (OtherExitLive.contains(Cand) || SuccLiveIn.contains(Cand) ||
          !BlockedInSucc.available(Cand) || !PredTailDefs.available(Cand) ||
          !UsedInSpan.available(Cand))
        continue;
      bool FitsAll = true;
      for (const TargetRegisterClass *RC : ReqRCs) {
        if (!RC->contains(Cand)) {
          FitsAll = false;
          break;
        }
      }
      if (FitsAll) {
        Chosen = Cand;
        break;
      }
    }
    if (!Chosen.isValid())
      return false;
    Plan.NewReg = Chosen;
    ChosenCands.insert(Chosen);
    Plans.push_back(std::move(Plan));
  }

  if (Plans.empty())
    return false;

  // Commit all PR rewrites atomically and refresh AllDefRegs.
  AllDefRegs.clear();
  for (const PRRenamePlan &Plan : Plans) {
    MachineOperand &DefMO = DefMI.getOperand(Plan.DefOpIdx);
    DefMO.setReg(Plan.NewReg);
    if (Plan.IsDeadSink) {
      DefMO.setIsRenamable(false);
      DefMO.setIsDead(true);
    } else {
      for (auto [UseMI, OpIdx] : Plan.UseOps)
        UseMI->getOperand(OpIdx).setReg(Plan.NewReg);
      for (auto [DbgMI, OpIdx] : Plan.DebugOps)
        DbgMI->getOperand(OpIdx).setReg(Plan.NewReg);
      AllDefRegs.push_back(Plan.NewReg);
    }
  }
  return true;
}

/// Compute a deterministic post-order traversal of all MBBs in \p MF so
/// cross-branch hoisting visits successors before predecessors (enabling
/// natural multi-hop hoisting in a single bottom-up sweep).
static SmallVector<MachineBasicBlock *, 32>
computePostOrderMBBs(MachineFunction &MF) {
  SmallVector<MachineBasicBlock *, 32> Order;
  Order.reserve(MF.size());
  SmallPtrSet<MachineBasicBlock *, 32> Visited;
  if (!MF.empty()) {
    for (MachineBasicBlock *MBB : post_order(&MF.front())) {
      Order.push_back(MBB);
      Visited.insert(MBB);
    }
  }
  for (MachineBasicBlock &MBB : MF) {
    if (!Visited.contains(&MBB))
      Order.push_back(&MBB);
  }
  return Order;
}


bool IA64VLIWBundlerScheduler::hoistAcrossBranchesGlobal(
    BatchAAResults *BatchAA, bool HasAnyControlSpecGR,
    bool HasAnyControlSpecFP, bool AllowHighFRRename) {
  if (OptNone || !EnablePostRACrossBranchHoist || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  SmallSet<MCRegister, 32> CSRSet = collectCSRSet(MF, TRI);
  SmallSet<MCRegister, 32> GlobalSaveRegs = collectGlobalSaveRegs(IA64MFI);

  // Detect whether a layout fallthrough SuccBB starts with a br.call that
  // coIssueFallthroughCalls() will later pack into PredBB's branch cycle
  // (either Pattern 1 `(p) br.cond | br.call` or Pattern 2 `(p) br.call | br.cond`),
  // so we reserve 1 slot in PredBB's branch cycle budget and know hoisting
  // arg-setup ops out of SuccBB won't strand a 1-op br.call.
  auto succStartsWithCoIssueCall = [&](const MachineBasicBlock &PredBB,
                                       const MachineBasicBlock &SuccBB,
                                       ArrayRef<MachineInstr *> Terms,
                                       bool HasUncondBr) -> bool {
    if (!EnablePostRABranchCallCoIssue || Terms.empty() ||
        !PredBB.isLayoutSuccessor(&SuccBB) || PredBB.hasEHPadSuccessor() ||
        SuccBB.hasEHPadSuccessor() || SuccBB.getAlignment() > Align(16))
      return false;
    bool Pattern1 = (!HasUncondBr && Terms.size() < Limits.MaxB);
    bool Pattern2 =
        (HasUncondBr && Terms.size() == 2 &&
         Terms[0]->isBranch() && extractInstQP(*Terms[0]) != IA64::P0 &&
         Terms[0]->getNumOperands() >= 1 && Terms[0]->getOperand(0).isMBB() &&
         Terms[0]->getOperand(0).getMBB() == &SuccBB &&
         Terms[1]->isBranch() && extractInstQP(*Terms[1]) == IA64::P0 &&
         Terms[1]->getNumOperands() >= 1 && Terms[1]->getOperand(0).isMBB() &&
         Terms[1]->getOperand(0).getMBB() != &SuccBB);
    if (!Pattern1 && !Pattern2)
      return false;
    if (Pattern1) {
      for (const MachineInstr *TMI : Terms) {
        if (TMI->isBranch() && TMI->getNumOperands() >= 1 &&
            TMI->getOperand(0).isMBB() &&
            TMI->getOperand(0).getMBB() == &SuccBB)
          return false;
      }
    }
    for (const MachineInstr &MI : SuccBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM)
        return false;
      if (MI.isCall() && !MI.isReturn() && !MI.isTerminator() &&
          !MI.isPseudo() &&
          IA64::getUnitKind(MI.getDesc().TSFlags) == IA64::UnitB &&
          extractInstQP(MI) == IA64::P0 &&
          (!Pattern2 || (IA64::isPredicableTS(MI.getDesc().TSFlags) &&
                         MI.findFirstPredOperandIdx() >= 0)))
        return true;
      // Look past up to a few pure arg-setup ops to see if a br.call follows.
      if (MI.mayLoadOrStore() || MI.isBranch() || MI.isReturn() ||
          MI.isTerminator() || MI.isPseudo())
        return false;
    }
    return false;
  };

  // Detect whether a single-predecessor layout fallthrough SuccBB consists of
  // <= 2 pure leading ops followed strictly by 1..2 packable UnitB branches
  // (direct br.cond or br.cloop) that foldEmptyBranchTrampolines /
  // foldEarlyExitBranchAndCountedLoops will fold into PredBB once the leading
  // ops are hoisted. Returns the number of trailing branches to reserve (0 if
  // ineligible).
  auto countFoldableFallthroughBranches =
      [&](const MachineBasicBlock &PredBB, const MachineBasicBlock &SuccBB,
          ArrayRef<MachineInstr *> Terms, bool HasUncondBr,
          bool HasReturn) -> unsigned {
    if (!EnableFoldEmptyTrampolines || Terms.empty() || HasUncondBr ||
        HasReturn || Terms.size() >= Limits.MaxB ||
        !PredBB.isLayoutSuccessor(&SuccBB) ||
        PredBB.hasEHPadSuccessor() || SuccBB.hasEHPadSuccessor() ||
        SuccBB.pred_size() != 1 || SuccBB.hasAddressTaken() ||
        SuccBB.isInlineAsmBrIndirectTarget() ||
        SuccBB.getAlignment() > Align(16) ||
        (MLI && MLI->isLoopHeader(&SuccBB)))
      return 0;
    for (const MachineInstr *TMI : Terms) {
      if (TMI->isBranch() && TMI->getNumOperands() >= 1 &&
          TMI->getOperand(0).isMBB() &&
          TMI->getOperand(0).getMBB() == &SuccBB)
        return 0;
    }
    unsigned LeadOps = 0;
    bool SawBranch = false;
    bool SawCloop = false;
    bool SawUncond = false;
    SmallVector<MachineInstr *, 2> SuccBrs;
    for (const MachineInstr &MI : SuccBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || MI.isCFIInstruction() || MI.isPosition() ||
          MI.isEHLabel() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
          MI.getFlag(MachineInstr::FrameSetup) ||
          MI.getFlag(MachineInstr::FrameDestroy) || SawUncond)
        return 0;
      if (isPackableCountedLoopBranch(MI)) {
        if (SawBranch)
          return 0;
        SawBranch = true;
        SawCloop = true;
        SuccBrs.push_back(const_cast<MachineInstr *>(&MI));
      } else if (isPackableDirectUnitBBranch(MI)) {
        bool IsUncond = (extractInstQP(MI) == IA64::P0);
        if (SawCloop && (!IsUncond || SuccBrs.size() != 1))
          return 0;
        SawBranch = true;
        if (IsUncond)
          SawUncond = true;
        SuccBrs.push_back(const_cast<MachineInstr *>(&MI));
      } else {
        if (SawBranch || MI.isBranch() || MI.isCall() || MI.isReturn() ||
            MI.isTerminator() || MI.isPseudo() || MI.mayStore() ||
            ++LeadOps > 2)
          return 0;
      }
      if (Terms.size() + SuccBrs.size() > Limits.MaxB)
        return 0;
    }
    if (SuccBrs.empty() || LeadOps == 0)
      return 0;
    if (!verifyBranchOnlyBlockSuccessors(SuccBB, SuccBrs, SawUncond, MF))
      return 0;
    return static_cast<unsigned>(SuccBrs.size());
  };

  DenseMap<const MachineInstr *, unsigned> HoistHops;
  SmallPtrSet<MachineBasicBlock *, 32> ModifiedMBBs;
  const BranchProbability MinSpecProb(CrossBranchMinProbPct, 100);
  bool AnyChanged = false;

  SmallVector<MachineBasicBlock *, 32> PostOrder = computePostOrderMBBs(MF);

  for (MachineBasicBlock *PredBB : PostOrder) {
    if (PredBB->empty() || PredBB->succ_empty() || PredBB->hasEHPadSuccessor())
      continue;

    SmallVector<MachineInstr *, 4> PreviewTerms;
    MachineBasicBlock::iterator PreviewInsert;
    bool PreviewUncond = false;
    bool PreviewRet = false;
    if (!collectTrailingTerminators(*PredBB, PreviewTerms, PreviewInsert,
                                    PreviewUncond, PreviewRet))
      continue;
    if (PreviewTerms.empty() && PredBB->succ_size() != 1)
      continue;

    // Build list of eligible single-predecessor successors sorted by edge
    // probability descending (hotter arm gets priority on PredBB's open slots).
    const MachineLoop *PredLoop = MLI ? MLI->getLoopFor(PredBB) : nullptr;
    SmallVector<std::pair<MachineBasicBlock *, BranchProbability>, 2>
        CandSuccs;
    for (MachineBasicBlock *SuccBB : PredBB->successors()) {
      if (!SuccBB || SuccBB == PredBB || SuccBB->pred_size() != 1 ||
          SuccBB->empty() || SuccBB->isEHPad() || SuccBB->isEHFuncletEntry() ||
          SuccBB->isEHScopeEntry() || SuccBB->hasAddressTaken() ||
          SuccBB->isInlineAsmBrIndirectTarget() || SuccBB->isBeginSection() ||
          SuccBB->getSectionID() != PredBB->getSectionID() ||
          !sameWinEHScope(*SuccBB, *PredBB, IA64MFI))
        continue;
      if (MLI && MLI->getLoopFor(SuccBB) != PredLoop)
        continue;
      BranchProbability Prob =
          MBPI ? MBPI->getEdgeProbability(PredBB, SuccBB)
               : BranchProbability(1, std::max<unsigned>(1, PredBB->succ_size()));
      const bool IsUncondEdge =
          (PredBB->succ_size() == 1 && !PreviewRet && PreviewTerms.size() <= 1);
      if (!IsUncondEdge && !PreviewRet && Prob < MinSpecProb)
        continue;
      CandSuccs.push_back({SuccBB, Prob});
    }
    if (CandSuccs.empty())
      continue;
    std::stable_sort(CandSuccs.begin(), CandSuccs.end(),
                     [](const auto &A, const auto &B) {
                       return A.second > B.second;
                     });

    // Reserve slots if PredBB's layout fallthrough starts with an eligible
    // br.call or foldable trailing branch trampoline so we don't crowd out
    // `(p) br.cond | br.call` / `(p) br.cond | br.cond` in a 6-op cycle.
    unsigned ReservedCallSlots = 0;
    for (auto [SuccBB, Prob] : CandSuccs) {
      (void)Prob;
      if (succStartsWithCoIssueCall(*PredBB, *SuccBB, PreviewTerms,
                                    PreviewUncond)) {
        ReservedCallSlots = std::max(ReservedCallSlots, 1U);
      }
      unsigned FoldBrs = countFoldableFallthroughBranches(
          *PredBB, *SuccBB, PreviewTerms, PreviewUncond, PreviewRet);
      if (FoldBrs > 0)
        ReservedCallSlots = std::max(ReservedCallSlots, FoldBrs);
    }

    PredTailSummary Pred(TRI);
    if (!analyzePredTailSummary(*PredBB, TII, TRI, SchedModel, IA64MFI,
                                GlobalSaveRegs, ReservedCallSlots, Pred) ||
        Pred.OpenSlots == 0)
      continue;

    const bool IsSingleUncondEdge =
        (PredBB->succ_size() == 1 && !Pred.HasReturn && Pred.Terms.size() <= 1);

    for (auto [SuccBB, Prob] : CandSuccs) {
      (void)Prob;
      if (Pred.OpenSlots == 0)
        break;

      populateOtherExitLive(*PredBB, *SuccBB, Pred.Terms, CSRSet,
                            Pred.OtherExitLive);

      LivePhysRegs SuccLiveIn(TRI);
      SuccLiveIn.addLiveIns(*SuccBB);
      LivePhysRegs SuccLiveOut(TRI);
      SuccLiveOut.addLiveOuts(*SuccBB);

      // Pre-scan SuccBB's leading scheduling region to prevent hollowing out a
      // compact 1-bundle branch/call block (e.g. `mov r48; mov r49; br.call`)
      // into a stranded 1-op 2-NOP bundle when the trailing branch/call cannot
      // co-issue into PredBB.
      const bool SuccEndsWithCoIssueCall =
          succStartsWithCoIssueCall(*PredBB, *SuccBB, Pred.Terms,
                                    Pred.HasUncondBr);
      const bool SuccEndsWithFoldableBr =
          countFoldableFallthroughBranches(*PredBB, *SuccBB, Pred.Terms,
                                           Pred.HasUncondBr,
                                           Pred.HasReturn) > 0;
      SmallVector<const MachineInstr *, 16> SuccLeadInsts;
      const MachineInstr *SuccFirstBrOrCall = nullptr;
      for (const MachineInstr &SMI : *SuccBB) {
        if (SMI.isDebugInstr() || SMI.isKill() || SMI.isImplicitDef() ||
            SMI.isMetaInstruction() || SMI.isTransient())
          continue;
        if (SMI.isCFIInstruction() || SMI.isPosition() || SMI.isEHLabel() ||
            isHardRegionBarrier(SMI) || SMI.getOpcode() == IA64::STOP ||
            SMI.getOpcode() == IA64::STOP_TERM ||
            SMI.getFlag(MachineInstr::FrameSetup) ||
            SMI.getFlag(MachineInstr::FrameDestroy))
          break;
        if (SMI.isBranch() || SMI.isCall() || SMI.isReturn() ||
            SMI.isTerminator()) {
          SuccFirstBrOrCall = &SMI;
          break;
        }
        SuccLeadInsts.push_back(&SMI);
        if (SuccLeadInsts.size() >= 16)
          break;
      }
      unsigned RemainingSuccLeadOps =
          static_cast<unsigned>(SuccLeadInsts.size());

      auto feedsRealConsumerInSucc = [&](const MachineInstr &CandMI) -> bool {
        SmallVector<MCRegister, 2> CandDefs;
        for (const MachineOperand &MO : CandMI.operands()) {
          if (MO.isReg() && MO.isDef() && !MO.isDead() &&
              MO.getReg().isPhysical()) {
            MCRegister R = MO.getReg().asMCReg();
            if (!isConstantHardwiredReg(R))
              CandDefs.push_back(R);
          }
        }
        if (CandDefs.empty())
          return false;
        if (isMovToNonRetBROpc(CandMI.getOpcode()))
          return true;
        bool SeenCand = false;
        for (const MachineInstr *SMI : SuccLeadInsts) {
          if (SMI == &CandMI) {
            SeenCand = true;
            continue;
          }
          if (!SeenCand)
            continue;
          for (MCRegister DReg : CandDefs) {
            if (SMI->readsRegister(DReg, &TRI))
              return true;
          }
        }
        return false;
      };

      LiveRegUnits SkippedDefs(TRI);
      LiveRegUnits SkippedUses(TRI);
      LiveRegUnits BlockedInSucc(TRI);
      SmallVector<const MachineInstr *, 8> SkippedStores;
      bool SkippedOrderedMem = false;
      bool SkippedTrapBarrier = false;
      unsigned ScannedOps = 0;
      unsigned HoistedOnEdge = 0;
      constexpr unsigned MaxScanWindow = 16;

      auto recordSkipped = [&](const MachineInstr &MI) {
        if (MI.mayStore())
          SkippedStores.push_back(&MI);
        if (MI.hasOrderedMemoryRef() || isOrderedMemoryOp(MI, TII))
          SkippedOrderedMem = true;
        if (MI.mayLoadOrStore() || MI.mayRaiseFPException() ||
            MI.getDesc().isTrap() || isChkSPseudoOpc(MI.getOpcode()) ||
            IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None)
          SkippedTrapBarrier = true;
        unsigned Opc = MI.getOpcode();
        if (Opc == IA64::MOV_FROM_PR) {
          for (unsigned P = IA64::P1; P <= IA64::P63; ++P) {
            SkippedUses.addReg(P);
            BlockedInSucc.addReg(P);
          }
        } else if (Opc == IA64::MOV_TO_PR || Opc == IA64::MOV_TO_PR_ROT ||
                   Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR) {
          unsigned StartP = (Opc == IA64::MOV_TO_PR) ? IA64::P1 : IA64::P16;
          for (unsigned P = StartP; P <= IA64::P63; ++P) {
            SkippedDefs.addReg(P);
            SkippedUses.addReg(P);
            BlockedInSucc.addReg(P);
          }
        }
        for (const MachineOperand &MO : MI.operands()) {
          if (MO.isReg() && MO.getReg().isPhysical()) {
            MCRegister R = MO.getReg().asMCReg();
            if (isConstantHardwiredReg(R))
              continue;
            BlockedInSucc.addReg(R);
            if (MO.isDef())
              SkippedDefs.addReg(R);
            if (MO.readsReg())
              SkippedUses.addReg(R);
          } else if (MO.isRegMask()) {
            for (unsigned R = IA64::R2; R <= IA64::R127; ++R)
              if (MO.clobbersPhysReg(R)) {
                SkippedDefs.addReg(R);
                BlockedInSucc.addReg(R);
              }
            for (unsigned F = IA64::F2; F <= IA64::F127; ++F)
              if (MO.clobbersPhysReg(F)) {
                SkippedDefs.addReg(F);
                BlockedInSucc.addReg(F);
              }
            for (unsigned P = IA64::P1; P <= IA64::P63; ++P)
              if (MO.clobbersPhysReg(P)) {
                SkippedDefs.addReg(P);
                BlockedInSucc.addReg(P);
              }
            for (unsigned B = IA64::B0; B <= IA64::B7; ++B)
              if (MO.clobbersPhysReg(B)) {
                SkippedDefs.addReg(B);
                BlockedInSucc.addReg(B);
              }
          }
        }
      };

      for (auto It = SuccBB->begin(), End = SuccBB->end();
           It != End && ScannedOps < MaxScanWindow &&
           HoistedOnEdge < CrossBranchMaxHoistPerEdge && Pred.OpenSlots > 0;) {
        auto CurIt = It++;
        MachineInstr &MI = *CurIt;

        if (MI.isDebugInstr() || MI.isKill())
          continue;
        if (MI.isImplicitDef()) {
          if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
              MI.getOperand(0).getReg().isPhysical()) {
            MCRegister R = MI.getOperand(0).getReg().asMCReg();
            SkippedDefs.addReg(R);
            BlockedInSucc.addReg(R);
          }
          continue;
        }
        if (MI.isCFIInstruction() || MI.isPosition() || MI.isEHLabel() ||
            isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
            MI.getOpcode() == IA64::STOP_TERM || MI.isBranch() || MI.isCall() ||
            MI.isReturn() || MI.isTerminator() ||
            MI.getFlag(MachineInstr::FrameSetup) ||
            MI.getFlag(MachineInstr::FrameDestroy))
          break;
        if (MI.isMetaInstruction() || MI.isTransient())
          continue;

        ++ScannedOps;

        const unsigned CurHops = HoistHops.lookup(&MI);
        const unsigned SlotCost = getPostRAHoistSlotCost(MI);
        if (CurHops >= CrossBranchMaxHops || SlotCost > Pred.OpenSlots) {
          recordSkipped(MI);
          continue;
        }

        bool IsSafeLoad = false;
        bool IsInvariantLoad = false;
        if (!isSpeculativelySafePostRAHoistOp(
                MI, TII, MRI, MFI, Pred.ForbiddenDefs, Pred.ProvenNonNaTGRs,
                Pred.ProvenConstGPBase, Pred.ProvenConstStackBase,
                EnableCrossBranchSafeLoads, EnableCrossBranchHoistLdS,
                /*AllowNonSpecLoads=*/IsSingleUncondEdge && !SkippedTrapBarrier,
                /*PredTailAllowsStackLoad=*/!Pred.TailHasFrameSetup &&
                    !Pred.TailModifiesR12,
                HasAnyControlSpecGR, HasAnyControlSpecFP, IsSafeLoad,
                IsInvariantLoad)) {
          recordSkipped(MI);
          continue;
        }

        // Memory disambiguation for non-invariant loads.
        if (IsSafeLoad && !IsInvariantLoad) {
          bool AliasConflict = SkippedOrderedMem || Pred.TailHasOrderedMem;
          if (!AliasConflict) {
            for (const MachineInstr *St : SkippedStores) {
              if (MI.mayAlias(BatchAA, *St, /*UseTBAA=*/true)) {
                AliasConflict = true;
                break;
              }
            }
          }
          if (!AliasConflict) {
            for (const MachineInstr *St : Pred.TailStores) {
              if (MI.mayAlias(BatchAA, *St, /*UseTBAA=*/true)) {
                AliasConflict = true;
                break;
              }
            }
          }
          if (AliasConflict) {
            recordSkipped(MI);
            continue;
          }
        }

        // Check RAW from skipped instructions in SuccBB.
        bool UsesBlocked = false;
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
            continue;
          MCRegister R = MO.getReg().asMCReg();
          if (!isConstantHardwiredReg(R) && !SkippedDefs.available(R)) {
            UsesBlocked = true;
            break;
          }
        }
        if (UsesBlocked) {
          recordSkipped(MI);
          continue;
        }

        if (SuccFirstBrOrCall && !SuccEndsWithCoIssueCall &&
            !SuccEndsWithFoldableBr && RemainingSuccLeadOps <= 2 &&
            !feedsRealConsumerInSucc(MI)) {
          recordSkipped(MI);
          continue;
        }

        unsigned ReadEstCyc = 0;
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
            continue;
          MCRegister R = MO.getReg().asMCReg();
          if (isConstantHardwiredReg(R))
            continue;
          for (MCRegUnit U : TRI.regunits(R))
            ReadEstCyc = std::max(ReadEstCyc, Pred.RegAvailCycle.lookup(U));
        }
        if (ReadEstCyc > Pred.EffectiveCritCycle ||
            !Pred.hasSuffixSlotRoom(ReadEstCyc, SlotCost)) {
          recordSkipped(MI);
          continue;
        }

        SmallVector<MCRegister, 2> AllDefRegs;
        bool DefConflict = false;
        bool HasDeadDef = false;
        unsigned EstCyc = ReadEstCyc;
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
            continue;
          MCRegister R = MO.getReg().asMCReg();
          if (isConstantHardwiredReg(R))
            continue;
          AllDefRegs.push_back(R);
          if (MO.isDead())
            HasDeadDef = true;
          if (Pred.OtherExitLive.contains(R) || !SkippedDefs.available(R) ||
              !SkippedUses.available(R))
            DefConflict = true;
          for (MCRegUnit U : TRI.regunits(R)) {
            if (auto DIt = Pred.RegLastDefCycle.find(U);
                DIt != Pred.RegLastDefCycle.end())
              EstCyc = std::max(EstCyc, DIt->second + 1U);
          }
        }

        // On-demand block-local GR / FR / PR anti-dependency renaming to unlock
        // cross-branch hoisting at zero RSE sof cost.
        bool DidScratchRename = false;
        if (DefConflict || EstCyc > Pred.EffectiveCritCycle ||
            !Pred.hasSuffixSlotRoom(EstCyc, SlotCost)) {
          if (AllDefRegs.size() == 1 && !HasDeadDef &&
              (isRenamableLocalGR(AllDefRegs[0]) ||
               (EnableCrossBranchPRRename &&
                isRenamableLocalFR(AllDefRegs[0], AllowHighFRRename))) &&
              SkippedDefs.available(AllDefRegs[0])) {
            MCRegister Renamed = tryRenameLocalScratchDefForHoist(
                *SuccBB, CurIt, AllDefRegs[0], AllowHighFRRename, TII, TRI, MRI,
                Pred.OtherExitLive, SuccLiveIn, SuccLiveOut, BlockedInSucc,
                Pred.PredTailDefs, Pred.ForbiddenDefs);
            if (Renamed.isValid()) {
              AllDefRegs[0] = Renamed;
              DefConflict = false;
              EstCyc = ReadEstCyc;
              DidScratchRename = true;
            }
          } else if (!AllDefRegs.empty() && AllDefRegs.size() <= 2 &&
                     isRenamableLocalPR(AllDefRegs[0])) {
            if (tryRenameLocalScratchPRsForHoist(
                    *SuccBB, CurIt, AllDefRegs, TII, TRI, MRI,
                    Pred.OtherExitLive, SuccLiveIn, SuccLiveOut, BlockedInSucc,
                    Pred.PredTailDefs, SkippedDefs, Pred.ForbiddenDefs)) {
              DefConflict = false;
              EstCyc = ReadEstCyc;
              DidScratchRename = true;
            }
          }
        }
        if (DefConflict || EstCyc > Pred.EffectiveCritCycle ||
            !Pred.hasSuffixSlotRoom(EstCyc, SlotCost)) {
          recordSkipped(MI);
          continue;
        }

        // Commit hoist: splice MI from SuccBB into PredBB before InsertBefore.
        PredBB->splice(Pred.InsertBefore, SuccBB, CurIt);
        HoistHops[&MI] = CurHops + 1U;
        if (RemainingSuccLeadOps > 0)
          --RemainingSuccLeadOps;

        updateSuccLiveInsAfterHoist(*SuccBB, MI, TRI, MRI);
        SuccLiveIn.clear();
        SuccLiveIn.addLiveIns(*SuccBB);

        recordPredTailOpTiming(Pred, MI, EstCyc, /*IsBranchTerm=*/false, TRI,
                               SchedModel);
        updatePredProvenBaseRegs(Pred, MI);
        for (MCRegister DReg : AllDefRegs)
          BlockedInSucc.addReg(DReg);
        Pred.OpenSlots -= SlotCost;
        ++HoistedOnEdge;
        noteCrossBranchHoists();
        if (DidScratchRename)
          noteCrossBranchScratchRenames();
        ModifiedMBBs.insert(PredBB);
        ModifiedMBBs.insert(SuccBB);
        AnyChanged = true;
      }
    }
  }

  for (MachineBasicBlock *MBB : ModifiedMBBs)
    fixupKillsPredicatedSafe(*MBB, MRI, TRI);

  return AnyChanged;
}

bool IA64VLIWBundlerScheduler::hoistJoinBlocksAllPreds(
    BatchAAResults *BatchAA, bool HasAnyControlSpecGR,
    bool HasAnyControlSpecFP, bool AllowHighFRRename) {
  if (OptNone || !EnablePostRAJoinBlockHoist || !MRI.tracksLiveness() ||
      MF.size() < 3)
    return false;

  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  SmallSet<MCRegister, 32> CSRSet = collectCSRSet(MF, TRI);
  SmallSet<MCRegister, 32> GlobalSaveRegs = collectGlobalSaveRegs(IA64MFI);

  SmallPtrSet<MachineBasicBlock *, 32> ModifiedMBBs;
  bool AnyChanged = false;

  SmallVector<MachineBasicBlock *, 32> PostOrder = computePostOrderMBBs(MF);

  for (MachineBasicBlock *JoinBB : PostOrder) {
    if (!JoinBB || JoinBB == &MF.front() || JoinBB->empty() ||
        JoinBB->pred_size() < 2 || JoinBB->pred_size() > JoinBlockHoistMaxPreds ||
        JoinBB->isEHPad() || JoinBB->isEHFuncletEntry() ||
        JoinBB->isEHScopeEntry() || JoinBB->hasAddressTaken() ||
        JoinBB->isInlineAsmBrIndirectTarget() || JoinBB->isBeginSection())
      continue;

    const MachineLoop *JoinLoop = MLI ? MLI->getLoopFor(JoinBB) : nullptr;
    SmallPtrSet<MachineBasicBlock *, 4> SeenPreds;
    SmallVector<std::unique_ptr<PredTailSummary>, 4> Preds;
    LivePhysRegs UnionOtherExitLive(TRI);
    LiveRegUnits UnionPredTailDefs(TRI);
    SmallSet<MCRegister, 32> UnionForbiddenDefs = GlobalSaveRegs;
    bool AllPredsEligible = true;
    bool AllPredsUncondToJoin = true;

    for (MachineBasicBlock *PredBB : JoinBB->predecessors()) {
      if (!PredBB || PredBB == JoinBB || !SeenPreds.insert(PredBB).second ||
          PredBB->isEHPad() || PredBB->isEHFuncletEntry() ||
          PredBB->isEHScopeEntry() ||
          PredBB->getSectionID() != JoinBB->getSectionID() ||
          !sameWinEHScope(*PredBB, *JoinBB, IA64MFI)) {
        AllPredsEligible = false;
        break;
      }
      if (MLI && MLI->getLoopFor(PredBB) != JoinLoop) {
        AllPredsEligible = false;
        break;
      }
      Preds.push_back(std::make_unique<PredTailSummary>(TRI));
      PredTailSummary &P = *Preds.back();
      if (!analyzePredTailSummary(*PredBB, TII, TRI, SchedModel, IA64MFI,
                                  GlobalSaveRegs, /*ReservedCallSlots=*/0, P) ||
          P.OpenSlots == 0) {
        AllPredsEligible = false;
        break;
      }
      populateOtherExitLive(*PredBB, *JoinBB, P.Terms, CSRSet, P.OtherExitLive);
      for (MCPhysReg R : P.OtherExitLive)
        UnionOtherExitLive.addReg(R);
      for (const MachineInstr *TMI : P.TailInsts) {
        unsigned TOpc = TMI->getOpcode();
        if (TOpc == IA64::MOV_TO_PR || TOpc == IA64::MOV_TO_PR_ROT ||
            TOpc == IA64::CLRRRB || TOpc == IA64::CLRRRB_PR) {
          unsigned StartP = (TOpc == IA64::MOV_TO_PR) ? IA64::P1 : IA64::P16;
          for (unsigned PR = StartP; PR <= IA64::P63; ++PR)
            UnionPredTailDefs.addReg(PR);
        }
        for (const MachineOperand &MO : TMI->all_defs()) {
          if (MO.isReg() && MO.getReg().isPhysical()) {
            MCRegister R = MO.getReg().asMCReg();
            if (!isConstantHardwiredReg(R))
              UnionPredTailDefs.addReg(R);
          }
        }
      }
      for (MCRegister FR : P.ForbiddenDefs)
        UnionForbiddenDefs.insert(FR);
      if (!(PredBB->succ_size() == 1 && !P.HasReturn && P.Terms.size() <= 1))
        AllPredsUncondToJoin = false;
    }
    if (!AllPredsEligible || Preds.size() < 2)
      continue;

    LivePhysRegs JoinLiveIn(TRI);
    JoinLiveIn.addLiveIns(*JoinBB);
    LivePhysRegs JoinLiveOut(TRI);
    JoinLiveOut.addLiveOuts(*JoinBB);

    // Pre-scan JoinBB's leading scheduling region to avoid hollowing out a
    // compact 1-bundle branch/call block without reducing critical depth.
    SmallVector<const MachineInstr *, 16> JoinLeadInsts;
    const MachineInstr *JoinFirstBrOrCall = nullptr;
    for (const MachineInstr &JMI : *JoinBB) {
      if (JMI.isDebugInstr() || JMI.isKill() || JMI.isImplicitDef() ||
          JMI.isMetaInstruction() || JMI.isTransient())
        continue;
      if (JMI.isCFIInstruction() || JMI.isPosition() || JMI.isEHLabel() ||
          isHardRegionBarrier(JMI) || JMI.getOpcode() == IA64::STOP ||
          JMI.getOpcode() == IA64::STOP_TERM ||
          JMI.getFlag(MachineInstr::FrameSetup) ||
          JMI.getFlag(MachineInstr::FrameDestroy))
        break;
      if (JMI.isBranch() || JMI.isCall() || JMI.isReturn() ||
          JMI.isTerminator()) {
        JoinFirstBrOrCall = &JMI;
        break;
      }
      JoinLeadInsts.push_back(&JMI);
      if (JoinLeadInsts.size() >= 16)
        break;
    }
    unsigned RemainingJoinLeadOps = static_cast<unsigned>(JoinLeadInsts.size());

    auto feedsRealConsumerInJoin = [&](const MachineInstr &CandMI) -> bool {
      SmallVector<MCRegister, 2> CandDefs;
      for (const MachineOperand &MO : CandMI.operands()) {
        if (MO.isReg() && MO.isDef() && !MO.isDead() &&
            MO.getReg().isPhysical()) {
          MCRegister R = MO.getReg().asMCReg();
          if (!isConstantHardwiredReg(R))
            CandDefs.push_back(R);
        }
      }
      if (CandDefs.empty())
        return false;
      if (isMovToNonRetBROpc(CandMI.getOpcode()))
        return true;
      bool SeenCand = false;
      for (const MachineInstr *JMI : JoinLeadInsts) {
        if (JMI == &CandMI) {
          SeenCand = true;
          continue;
        }
        if (!SeenCand)
          continue;
        for (MCRegister DReg : CandDefs) {
          if (JMI->readsRegister(DReg, &TRI))
            return true;
        }
      }
      return false;
    };

    LiveRegUnits SkippedDefs(TRI);
    LiveRegUnits SkippedUses(TRI);
    LiveRegUnits BlockedInJoin(TRI);
    SmallVector<const MachineInstr *, 8> SkippedStores;
    bool SkippedOrderedMem = false;
    bool SkippedTrapBarrier = false;
    unsigned ScannedOps = 0;
    unsigned HoistedFromJoin = 0;
    constexpr unsigned MaxScanWindow = 16;

    auto recordSkipped = [&](const MachineInstr &MI) {
      if (MI.mayStore())
        SkippedStores.push_back(&MI);
      if (MI.hasOrderedMemoryRef() || isOrderedMemoryOp(MI, TII))
        SkippedOrderedMem = true;
      if (MI.mayLoadOrStore() || MI.mayRaiseFPException() ||
          MI.getDesc().isTrap() || isChkSPseudoOpc(MI.getOpcode()) ||
          IA64::getCheckKind(MI.getDesc().TSFlags) != IA64::Check_None)
        SkippedTrapBarrier = true;
      unsigned Opc = MI.getOpcode();
      if (Opc == IA64::MOV_FROM_PR) {
        for (unsigned P = IA64::P1; P <= IA64::P63; ++P) {
          SkippedUses.addReg(P);
          BlockedInJoin.addReg(P);
        }
      } else if (Opc == IA64::MOV_TO_PR || Opc == IA64::MOV_TO_PR_ROT ||
                 Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR) {
        unsigned StartP = (Opc == IA64::MOV_TO_PR) ? IA64::P1 : IA64::P16;
        for (unsigned P = StartP; P <= IA64::P63; ++P) {
          SkippedDefs.addReg(P);
          SkippedUses.addReg(P);
          BlockedInJoin.addReg(P);
        }
      }
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.getReg().isPhysical()) {
          MCRegister R = MO.getReg().asMCReg();
          if (isConstantHardwiredReg(R))
            continue;
          BlockedInJoin.addReg(R);
          if (MO.isDef())
            SkippedDefs.addReg(R);
          if (MO.readsReg())
            SkippedUses.addReg(R);
        } else if (MO.isRegMask()) {
          for (unsigned R = IA64::R2; R <= IA64::R127; ++R)
            if (MO.clobbersPhysReg(R)) {
              SkippedDefs.addReg(R);
              BlockedInJoin.addReg(R);
            }
          for (unsigned F = IA64::F2; F <= IA64::F127; ++F)
            if (MO.clobbersPhysReg(F)) {
              SkippedDefs.addReg(F);
              BlockedInJoin.addReg(F);
            }
          for (unsigned P = IA64::P1; P <= IA64::P63; ++P)
            if (MO.clobbersPhysReg(P)) {
              SkippedDefs.addReg(P);
              BlockedInJoin.addReg(P);
            }
          for (unsigned B = IA64::B0; B <= IA64::B7; ++B)
            if (MO.clobbersPhysReg(B)) {
              SkippedDefs.addReg(B);
              BlockedInJoin.addReg(B);
            }
        }
      }
    };

    for (auto It = JoinBB->begin(), End = JoinBB->end();
         It != End && ScannedOps < MaxScanWindow &&
         HoistedFromJoin < JoinBlockHoistMaxOps;) {
      auto CurIt = It++;
      MachineInstr &MI = *CurIt;

      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isImplicitDef()) {
        if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
            MI.getOperand(0).getReg().isPhysical()) {
          MCRegister R = MI.getOperand(0).getReg().asMCReg();
          SkippedDefs.addReg(R);
          BlockedInJoin.addReg(R);
        }
        continue;
      }
      if (MI.isCFIInstruction() || MI.isPosition() || MI.isEHLabel() ||
          isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
          MI.getOpcode() == IA64::STOP_TERM || MI.isBranch() || MI.isCall() ||
          MI.isReturn() || MI.isTerminator() ||
          MI.getFlag(MachineInstr::FrameSetup) ||
          MI.getFlag(MachineInstr::FrameDestroy))
        break;
      if (MI.isMetaInstruction() || MI.isTransient())
        continue;

      ++ScannedOps;

      const unsigned SlotCost = getPostRAHoistSlotCost(MI);
      // Verify every predecessor has open slots in its existing cycles.
      bool AnyPredFull = false;
      bool AllHaveSlots = true;
      unsigned PredsWithNopRoom = 0;
      for (const std::unique_ptr<PredTailSummary> &PPtr : Preds) {
        const PredTailSummary &P = *PPtr;
        if (P.OpenSlots == 0) {
          AnyPredFull = true;
          break;
        }
        if (P.OpenSlots < SlotCost)
          AllHaveSlots = false;
        if ((P.PredSlotCost % 3U) != 0U)
          ++PredsWithNopRoom;
      }
      if (AnyPredFull)
        break;
      if (!AllHaveSlots) {
        recordSkipped(MI);
        continue;
      }

      // For 3-pred joins, require at least 2 predecessors to absorb MI into
      // existing NOP slots (keeping .text tight while eliminating cycles).
      if (Preds.size() >= 3 && PredsWithNopRoom < 2) {
        recordSkipped(MI);
        continue;
      }

      if (JoinFirstBrOrCall && RemainingJoinLeadOps <= 2 &&
          !feedsRealConsumerInJoin(MI)) {
        recordSkipped(MI);
        continue;
      }

      // Check RAW against skipped ops in JoinBB and verify every non-undef
      // source register is live-in to JoinBB.
      bool UsesBlocked = false;
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(R))
          continue;
        if (!SkippedDefs.available(R) ||
            (!MO.isUndef() && !MRI.isReserved(R) && !JoinLiveIn.contains(R))) {
          UsesBlocked = true;
          break;
        }
      }
      if (UsesBlocked) {
        recordSkipped(MI);
        continue;
      }

      // Validate MI safety, load aliasing, and source readiness independently
      // against EVERY predecessor Pi before checking def conflicts.
      SmallVector<unsigned, 3> PerPredReadEst(Preds.size(), 0);
      SmallVector<unsigned, 3> PerPredEstCyc(Preds.size(), 0);
      SmallVector<MCRegister, 2> AllDefRegs;
      bool HasDeadDef = false;
      bool AnyDefBlockedInJoin = false;
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
          continue;
        MCRegister R = MO.getReg().asMCReg();
        if (isConstantHardwiredReg(R))
          continue;
        AllDefRegs.push_back(R);
        if (MO.isDead())
          HasDeadDef = true;
        if (!SkippedDefs.available(R) || !SkippedUses.available(R))
          AnyDefBlockedInJoin = true;
      }

      bool AllPredsSafe = true;
      bool AnyPredDefConflict = AnyDefBlockedInJoin;
      for (unsigned PI = 0, PE = static_cast<unsigned>(Preds.size()); PI < PE;
           ++PI) {
        const PredTailSummary &P = *Preds[PI];
        bool IsSafeLoad = false;
        bool IsInvariantLoad = false;
        if (!isSpeculativelySafePostRAHoistOp(
                MI, TII, MRI, MFI, P.ForbiddenDefs, P.ProvenNonNaTGRs,
                P.ProvenConstGPBase, P.ProvenConstStackBase,
                EnableCrossBranchSafeLoads, EnableCrossBranchHoistLdS,
                /*AllowNonSpecLoads=*/AllPredsUncondToJoin &&
                    !SkippedTrapBarrier,
                /*PredTailAllowsStackLoad=*/!P.TailHasFrameSetup &&
                    !P.TailModifiesR12,
                HasAnyControlSpecGR, HasAnyControlSpecFP, IsSafeLoad,
                IsInvariantLoad)) {
          AllPredsSafe = false;
          break;
        }

        if (IsSafeLoad && !IsInvariantLoad) {
          if (SkippedOrderedMem || P.TailHasOrderedMem) {
            AllPredsSafe = false;
            break;
          }
          for (const MachineInstr *St : SkippedStores) {
            if (MI.mayAlias(BatchAA, *St, /*UseTBAA=*/true)) {
              AllPredsSafe = false;
              break;
            }
          }
          if (!AllPredsSafe)
            break;
          for (const MachineInstr *St : P.TailStores) {
            if (MI.mayAlias(BatchAA, *St, /*UseTBAA=*/true)) {
              AllPredsSafe = false;
              break;
            }
          }
          if (!AllPredsSafe)
            break;
        }

        unsigned ReadEst = 0;
        for (const MachineOperand &MO : MI.operands()) {
          if (!MO.isReg() || !MO.readsReg() || !MO.getReg().isPhysical())
            continue;
          MCRegister R = MO.getReg().asMCReg();
          if (isConstantHardwiredReg(R))
            continue;
          for (MCRegUnit U : TRI.regunits(R))
            ReadEst = std::max(ReadEst, P.RegAvailCycle.lookup(U));
        }
        if (ReadEst > P.EffectiveCritCycle ||
            !P.hasSuffixSlotRoom(ReadEst, SlotCost)) {
          AllPredsSafe = false;
          break;
        }
        PerPredReadEst[PI] = ReadEst;

        unsigned EstCyc = ReadEst;
        for (MCRegister R : AllDefRegs) {
          if (P.OtherExitLive.contains(R))
            AnyPredDefConflict = true;
          for (MCRegUnit U : TRI.regunits(R)) {
            if (auto DIt = P.RegLastDefCycle.find(U);
                DIt != P.RegLastDefCycle.end())
              EstCyc = std::max(EstCyc, DIt->second + 1U);
          }
        }
        if (EstCyc > P.EffectiveCritCycle ||
            !P.hasSuffixSlotRoom(EstCyc, SlotCost))
          AnyPredDefConflict = true;
        PerPredEstCyc[PI] = EstCyc;
      }

      if (!AllPredsSafe) {
        recordSkipped(MI);
        continue;
      }

      // If blocked solely by a renamable block-local GR / FR / PR def conflict
      // across predecessors, try renaming in JoinBB to a free volatile scratch
      // register disjoint from ALL predecessors' OtherExitLive & TailDefs.
      bool DidScratchRename = false;
      if (AnyPredDefConflict) {
        if (AllDefRegs.size() == 1 && !HasDeadDef &&
            (isRenamableLocalGR(AllDefRegs[0]) ||
             (EnableCrossBranchPRRename &&
              isRenamableLocalFR(AllDefRegs[0], AllowHighFRRename))) &&
            SkippedDefs.available(AllDefRegs[0])) {
          MCRegister Renamed = tryRenameLocalScratchDefForHoist(
              *JoinBB, CurIt, AllDefRegs[0], AllowHighFRRename, TII, TRI, MRI,
              UnionOtherExitLive, JoinLiveIn, JoinLiveOut, BlockedInJoin,
              UnionPredTailDefs, UnionForbiddenDefs);
          if (Renamed.isValid()) {
            AllDefRegs[0] = Renamed;
            AnyPredDefConflict = false;
            PerPredEstCyc = PerPredReadEst;
            DidScratchRename = true;
          }
        } else if (!AllDefRegs.empty() && AllDefRegs.size() <= 2 &&
                   isRenamableLocalPR(AllDefRegs[0])) {
          if (tryRenameLocalScratchPRsForHoist(
                  *JoinBB, CurIt, AllDefRegs, TII, TRI, MRI,
                  UnionOtherExitLive, JoinLiveIn, JoinLiveOut, BlockedInJoin,
                  UnionPredTailDefs, SkippedDefs, UnionForbiddenDefs)) {
            AnyPredDefConflict = false;
            PerPredEstCyc = PerPredReadEst;
            DidScratchRename = true;
          }
        }
      }

      if (AnyPredDefConflict) {
        recordSkipped(MI);
        continue;
      }

      // Commit compensation-clone hoist: clone MI into every predecessor Pi
      // right before Pi.InsertBefore and remove MI from JoinBB.
      for (unsigned PI = 0, PE = static_cast<unsigned>(Preds.size()); PI < PE;
           ++PI) {
        PredTailSummary &P = *Preds[PI];
        MachineInstr *Clone = MF.CloneMachineInstr(&MI);
        for (MachineOperand &MO : Clone->operands()) {
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
        }
        P.BB->insert(P.InsertBefore, Clone);
        recordPredTailOpTiming(P, *Clone, PerPredEstCyc[PI],
                               /*IsBranchTerm=*/false, TRI, SchedModel);
        updatePredProvenBaseRegs(P, *Clone);
        P.OpenSlots -= SlotCost;
        ModifiedMBBs.insert(P.BB);
      }

      JoinBB->remove(&MI);
      updateSuccLiveInsAfterHoist(*JoinBB, MI, TRI, MRI);
      llvm::erase(JoinLeadInsts, &MI);
      MF.deleteMachineInstr(&MI);
      JoinLiveIn.clear();
      JoinLiveIn.addLiveIns(*JoinBB);
      for (MCRegister DReg : AllDefRegs) {
        BlockedInJoin.addReg(DReg);
        UnionPredTailDefs.addReg(DReg);
      }
      if (RemainingJoinLeadOps > 0)
        --RemainingJoinLeadOps;

      ++HoistedFromJoin;
      noteJoinBlockCompHoists();
      if (DidScratchRename)
        noteCrossBranchScratchRenames();
      ModifiedMBBs.insert(JoinBB);
      AnyChanged = true;
    }
  }

  for (MachineBasicBlock *MBB : ModifiedMBBs)
    fixupKillsPredicatedSafe(*MBB, MRI, TRI);

  return AnyChanged;
}

bool IA64VLIWBundlerScheduler::coIssueFallthroughCalls(
    DenseMap<MachineBasicBlock *, CoIssuedCallRecord> &CoIssuedCalls) {
  if (OptNone || !EnablePostRABranchCallCoIssue || !MRI.tracksLiveness() ||
      MF.size() < 2)
    return false;

  bool Changed = false;
  SmallPtrSet<MachineBasicBlock *, 32> ModifiedMBBs;

  for (MachineBasicBlock &PredBB : MF) {
    if (PredBB.empty() || PredBB.succ_empty() || PredBB.hasEHPadSuccessor())
      continue;

    SmallVector<MachineInstr *, 4> Terms;
    MachineBasicBlock::iterator InsertBefore;
    bool HasUncondBr = false;
    bool HasReturn = false;
    if (!collectTrailingTerminators(PredBB, Terms, InsertBefore, HasUncondBr,
                                    HasReturn))
      continue;

    // Pattern 1: 1..(MaxB - 1) conditional terminators + layout fallthrough
    //   `(p) br.cond Target` / `(p) br.ret` + `FallBB: br.call` ->
    //   `{ .mbb ...; (p) br.cond Target; br.call ;; }`
    // Pattern 2: `(p) br.cond FallBB; br.cond OtherBB` + `FallBB: br.call` ->
    //   `{ .mbb ...; (p) br.call; br.cond OtherBB ;; }`
    if (Terms.empty())
      continue;

    // Locate layout fallthrough successor FallBB.
    auto NextIt = std::next(PredBB.getIterator());
    if (NextIt == MF.end())
      continue;
    MachineBasicBlock &FallBB = *NextIt;
    if (!PredBB.isSuccessor(&FallBB) || FallBB.pred_size() != 1 ||
        FallBB.empty() || FallBB.isEHPad() || FallBB.isEHFuncletEntry() ||
        FallBB.isEHScopeEntry() || FallBB.hasAddressTaken() ||
        FallBB.isInlineAsmBrIndirectTarget() || FallBB.isBeginSection() ||
        FallBB.hasEHPadSuccessor() ||
        FallBB.getSectionID() != PredBB.getSectionID() ||
        FallBB.getAlignment() > Align(16))
      continue;

    bool IsPattern1 = (!HasUncondBr && Terms.size() < Limits.MaxB);
    bool IsPattern2 = false;
    if (IsPattern1) {
      // Ensure no conditional branch in Terms targets FallBB itself (taking it
      // would skip FallBB's br.call).
      for (const MachineInstr *TMI : Terms) {
        if (TMI->isBranch() && TMI->getNumOperands() >= 1 &&
            TMI->getOperand(0).isMBB() &&
            TMI->getOperand(0).getMBB() == &FallBB) {
          IsPattern1 = false;
          break;
        }
      }
    } else if (HasUncondBr && Terms.size() == 2 && Terms[0]->isBranch() &&
               extractInstQP(*Terms[0]) != IA64::P0 &&
               Terms[0]->getNumOperands() >= 1 &&
               Terms[0]->getOperand(0).isMBB() &&
               Terms[0]->getOperand(0).getMBB() == &FallBB &&
               Terms[1]->isBranch() && extractInstQP(*Terms[1]) == IA64::P0 &&
               Terms[1]->getNumOperands() >= 1 &&
               Terms[1]->getOperand(0).isMBB() &&
               Terms[1]->getOperand(0).getMBB() != &FallBB) {
      IsPattern2 = true;
    }
    if (!IsPattern1 && !IsPattern2)
      continue;

    // Ensure PredBB's final region contains no FrameSetup call or FrameDestroy,
    // and (for Pattern 2 full-rollback idempotency) no metas, STOP pseudos,
    // bundles, or inline asm in PredBB.
    bool PredTailUnsafe = false;
    for (auto Back = InsertBefore; Back != PredBB.begin();) {
      --Back;
      const MachineInstr &MI = *Back;
      if (isTransparentMeta(MI))
        continue;
      if (MI.getFlag(MachineInstr::FrameSetup) && MI.isCall()) {
        PredTailUnsafe = true;
        break;
      }
      if (isHardRegionBarrier(MI) || MI.getOpcode() == IA64::STOP ||
          MI.getOpcode() == IA64::STOP_TERM ||
          (MI.isCall() && !MI.isTerminator()))
        break;
      if (MI.getFlag(MachineInstr::FrameDestroy)) {
        PredTailUnsafe = true;
        break;
      }
    }
    if (!PredTailUnsafe && IsPattern2) {
      for (const MachineInstr &MI : PredBB) {
        if (isTransparentMeta(MI) ||
            MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM ||
            MI.isBundle() || MI.isInlineAsm()) {
          PredTailUnsafe = true;
          break;
        }
      }
    }
    if (PredTailUnsafe)
      continue;

    // Inspect FallBB's first non-debug, non-kill instruction: must be an
    // unpredicated UnitB br.call with no preceding meta/EH/barrier ops.
    MachineInstr *CallMI = nullptr;
    for (MachineInstr &MI : FallBB) {
      if (MI.isDebugInstr() || MI.isKill())
        continue;
      if (MI.isMetaInstruction() || isHardRegionBarrier(MI) ||
          MI.getOpcode() == IA64::STOP || MI.getOpcode() == IA64::STOP_TERM)
        break;
      const uint64_t TS = MI.getDesc().TSFlags;
      if (MI.isCall() && !MI.isReturn() && !MI.isTerminator() &&
          !MI.isPseudo() && IA64::getUnitKind(TS) == IA64::UnitB &&
          extractInstQP(MI) == IA64::P0 &&
          !MI.getFlag(MachineInstr::FrameSetup) &&
          !MI.getFlag(MachineInstr::FrameDestroy) && !IA64::isPlaceFirst(TS) &&
          (TS & IA64::TSFlagsPlaceStopBefore) == 0 &&
          (!IsPattern2 || (IA64::isPredicableTS(TS) &&
                           MI.findFirstPredOperandIdx() >= 0)))
        CallMI = &MI;
      break;
    }
    if (!CallMI)
      continue;

    // Verify MachineVerifier live-out invariant on all alternate successors:
    // non-allocatable, non-reserved live-ins of AltSucc must not be clobbered
    // by CallMI's RegMask or defs.
    bool AltSuccClobbered = false;
    for (const MachineBasicBlock *AltSucc : PredBB.successors()) {
      if (AltSucc == &FallBB)
        continue;
      for (const auto &LI : AltSucc->liveins()) {
        MCRegister R = LI.PhysReg;
        if (MRI.isReserved(R))
          continue;
        bool HasAliases = MCRegAliasIterator(R, &TRI, false).isValid();
        bool IsAlloc = MRI.isAllocatable(R);
        if (!HasAliases && !IsAlloc && CallMI->modifiesRegister(R, &TRI)) {
          AltSuccClobbered = true;
          break;
        }
      }
      if (AltSuccClobbered)
        break;
    }
    if (AltSuccClobbered)
      continue;

    // Record original FallBB live-ins so Phase 1 can roll back cleanly if
    // CallMI fails to pack into the same final bundle as PredBB's terminator.
    CoIssuedCallRecord Rec;
    Rec.FallBB = &FallBB;
    Rec.CallMI = CallMI;
    for (const auto &LI : FallBB.liveins())
      Rec.OrigFallLiveIns.push_back(LI);

    if (IsPattern1) {
      // Splice CallMI to the end of PredBB immediately after its conditional
      // terminator(s) so scheduleRegion packs `(p) br.cond | br.call` (or
      // `(p) br.ret | br.call`) into a single .mbb / .bbb cycle!
      PredBB.splice(PredBB.end(), &FallBB, CallMI->getIterator());
    } else {
      // Pattern 2: replace `(p) br.cond FallBB` with `(p) br.call` directly
      // before `br.cond OtherBB` so both pack into `{ .mbb ...; (p) br.call;
      // br.cond OtherBB ;; }`.
      MCRegister QP = extractInstQP(*Terms[0]);
      int PIdx = CallMI->findFirstPredOperandIdx();
      CallMI->getOperand(PIdx).setReg(QP);
      CallMI->getOperand(PIdx).setIsKill(false);
      CallMI->getOperand(PIdx).setIsUndef(false);
      Rec.ReplacedCondBr = Terms[0];
      Rec.PairedTermBr = Terms[1];
      for (MachineInstr &PMI : PredBB) {
        unsigned Opc = PMI.getOpcode();
        if (Opc == IA64::PSEUDO_CHK_S_GR ||
            Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_GR ||
            Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_GR)
          Rec.OrigPredChkSOpcs.push_back({&PMI, Opc});
      }
      Pattern2CoIssueCalls.insert(CallMI);
      PredBB.splice(Terms[1]->getIterator(), &FallBB, CallMI->getIterator());
      PredBB.remove(Terms[0]);
    }
    CoIssuedCalls[&PredBB] = std::move(Rec);
    updateSuccLiveInsAfterHoist(FallBB, *CallMI, TRI, MRI);
    ModifiedMBBs.insert(&PredBB);
    ModifiedMBBs.insert(&FallBB);
    Changed = true;
  }

  for (MachineBasicBlock *MBB : ModifiedMBBs)
    fixupKillsPredicatedSafe(*MBB, MRI, TRI);

  return Changed;
}


} // namespace llvm::ia64_vliw
