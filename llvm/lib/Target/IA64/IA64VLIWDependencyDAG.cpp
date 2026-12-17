//===-- IA64VLIWDependencyDAG.cpp - IA-64 Per-Region Dependency DAG Builder -===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "IA64VLIWCommon.h"

using namespace llvm;

namespace llvm::ia64_vliw {

/// Return true if returning inside a post-chk.s tail must be disallowed
/// because the function allocates a stack frame (so `.text$zy`/`.text.cold`
/// cloned unwind describes a live stack frame that may already be restored)
/// or the region contains a FrameDestroy SP/memory restore.
bool disallowReturnInChkTail(ArrayRef<DAGNode> Nodes,
                             const TargetRegisterInfo &TRI) {
  if (!Nodes.empty()) {
    const MachineFunction &MF = *Nodes[0].MI->getMF();
    const MachineFrameInfo &MFI = MF.getFrameInfo();
    const IA64MachineFunctionInfo &IA64MFI =
        *MF.getInfo<IA64MachineFunctionInfo>();
    if (MFI.getStackSize() > 0 || IA64MFI.getFixedFrameSize() > 0 ||
        MF.getSubtarget().getFrameLowering()->hasFP(MF))
      return true;
  }
  for (const DAGNode &Node : Nodes) {
    if (Node.IsFrameDestroy &&
        (Node.MI->mayLoadOrStore() ||
         Node.MI->definesRegister(IA64::R12, &TRI)))
      return true;
  }
  return false;
}

/// Return true if \p N can legally execute AFTER a front-loaded chk.s in the
/// same cycle (Resume-at-Bundle-0 recovery reloads DstReg in cold code with zero
/// tail-op replay and re-enters Bundle 0 directly, so br.call, br.ret,
/// FrameDestroy, additional chk.s ops, counted branches, etc. all execute in
/// hot `.text`).
bool isLegalAfterFrontLoadedChkS(const DAGNode &N) {
  const MachineInstr &MI = *N.MI;
  return !N.MustBeFirst && !N.StopBefore && !N.IsMemFence && !N.IsFrameSetup &&
         !MI.isInlineAsm();
}

/// Return true if \p N can legally execute AFTER a chk.s in the same cycle
/// (replayed in the cold recovery stub if chk.s traps on NaT).
bool isLegalPostChkSTailOp(const DAGNode &N, const IA64InstrInfo &TII,
                           bool DisallowReturnInChkTail) {
  const MachineInstr &MI = *N.MI;
  unsigned Opc = MI.getOpcode();
  if (N.IsChkS || N.HasRegMask || MI.isCall() || MI.isInlineAsm() ||
      MI.isPseudo() || MI.getFlag(MachineInstr::FrameSetup) ||
      N.IsFrameDestroy || MI.getDesc().isTrap() ||
      IA64::isCountedBranch(N.TSFlags) || IA64::isModSchedBranch(N.TSFlags))
    return false;
  if (N.MustBeFirst || N.MustBeLast || N.MustBeSlot2 || N.StopBefore ||
      N.MustCloseCycle || N.IsMemFence || isSerializationOpc(Opc) ||
      Opc == IA64::FWB || Opc == IA64::SYNC_I || Opc == IA64::MOV_FROM_IP)
    return false;
  if (N.Unit == IA64::UnitX || N.Unit == IA64::UnitNone ||
      N.Unit == IA64::UnitL)
    return false;
  if (N.TouchesAllPRs || N.TouchesUNAT)
    return false;
  if (N.ALAT != IA64::ALAT_None && N.ALAT != IA64::ALAT_Store)
    return false;
  if (MI.mayLoadOrStore()) {
    if ((MI.mayLoad() && MI.mayStore()) ||
        isAcquireReleaseOrAtomicOpc(MI, TII) || MI.hasOrderedMemoryRef())
      return false;
    for (const MachineMemOperand *MMO : MI.memoperands())
      if (!MMO->isUnordered() || MMO->isVolatile())
        return false;
  }
  if (MI.isBranch() && !MI.isReturn() && MI.getNumOperands() >= 1 &&
      !MI.getOperand(0).isMBB())
    return false;
  if (MI.isIndirectBranch() && !MI.isReturn())
    return false;
  if (MI.isReturn() && DisallowReturnInChkTail)
    return false;
  if (N.TouchesCFMRSE && !MI.isReturn())
    return false;
  if (MI.hasUnmodeledSideEffects() && !MI.isBranch() && !MI.isReturn() &&
      !IA64::isNopOrHint(N.TSFlags))
    return false;
  return true;
}


void RegionDAG::build(ArrayRef<MachineInstr *> Insts,
                      ArrayRef<PendingMeta> Metas, const IA64Subtarget &STI,
                      const IA64InstrInfo &TII, const TargetRegisterInfo &TRI,
                      const TargetSchedModel &SchedModel,
                      const MachinePredicateGraph &MPG,
                      BatchAAResults *BatchAA) {
  const unsigned N = static_cast<unsigned>(Insts.size());
  Nodes.clear();
  Nodes.resize(N);

  // 1. Initialize per-node architectural metadata.
  for (unsigned I = 0; I < N; ++I) {
    MachineInstr *MI = Insts[I];
    DAGNode &Node = Nodes[I];
    Node.Index = I;
    Node.MI = MI;
    IA64MCInstLower::lowerToTempMCInst(*MI, Node.TempMC);

    const uint64_t TS = MI->getDesc().TSFlags;
    const unsigned Opc = MI->getOpcode();
    Node.TSFlags = TS;
    Node.Unit = IA64::getUnitKind(TS);
    Node.SlotCls = IA64::getSlotClass(TS);
    Node.ALAT = IA64::getALATKind(TS);
    Node.QP = extractInstQP(*MI);
    Node.QPIdx = getPRIndexOrZero(Node.QP);

    Node.MustBeFirst = IA64::isPlaceFirst(TS);
    Node.MustBeLast = IA64::isPlaceLast(TS);
    Node.MustBeSlot2 = IA64::isPlaceSlot2(TS);
    Node.StopBefore =
        Node.MustBeFirst || (TS & IA64::TSFlagsPlaceStopBefore) != 0;
    Node.IsChkS = isChkSPseudoOpc(Opc);
    Node.IsMemFence = isMemFenceOpc(Opc);
    Node.MustCloseCycle = Node.MustBeLast ||
                          (TS & IA64::TSFlagsPlaceStopAfter) != 0 ||
                          Node.IsMemFence;
    Node.IsRealBranch = (MI->isBranch() || MI->isCall() || MI->isReturn());
    Node.IsUncondBranch =
        (Node.IsRealBranch && !IA64::isModSchedBranch(TS) &&
         !IA64::isCountedBranch(TS) && Node.QP == IA64::P0);
    Node.StopAfter = Node.MustCloseCycle || Node.IsRealBranch;
    Node.IsIntLoad =
        (Node.Unit == IA64::UnitM && MI->mayLoad() && !MI->mayStore() &&
         !Node.IsChkS &&
         ((!IA64::isFP(TS) && !isFPLoadInstr(*MI)) || IA64::isLdfp(TS)));
    Node.IsStore = (Node.Unit == IA64::UnitM && MI->mayStore());
    Node.IsA9MMALU = (Node.Unit == IA64::UnitA && IA64::isA9MMALU(TS));
    Node.IsUncondPred = IA64::isUncondPredWriter(TS);
    Node.IsFPPredWriter =
        IA64::isFP(TS) && (MI->getDesc().isCompare() || Node.IsUncondPred);
    Node.IsIntPredWriter = (!Node.IsFPPredWriter && MI->getDesc().isCompare());
    Node.IsMovToBR = isMovToBROpc(Opc);
    Node.IsCheckLoad = IA64::isCheckLoad(TS);
    Node.IsFrameSetup = MI->getFlag(MachineInstr::FrameSetup);
    Node.IsFrameDestroy = MI->getFlag(MachineInstr::FrameDestroy);
    // Prioritize early scheduling of FrameDestroy I0-only epilogue restores
    // (`mov.ret b0`, `mov.i ar.lc`, `mov pr`) so they overlap earlier body
    // cycles instead of colliding on I0 with `mov.i ar.pfs` at the return
    // bundle. Keep `mov.i ar.pfs` at natural height so its 0-cycle bypass stays
    // packed with `br.ret`. Pre-hoisted `mov.ret b0` (FrameDestroy cleared) is
    // promoted below only when the region actually has >= 2 SlotI0Only ops.
    Node.IsEarlyEpilogueRestore =
        Node.IsFrameDestroy && !MI->mayLoadOrStore() &&
        !MI->definesRegister(IA64::R12, &TRI) &&
        Node.SlotCls == IA64::SlotI0Only &&
        !(Opc == IA64::MOV_TO_AR_I && MI->definesRegister(IA64::AR64, &TRI));

    unsigned Lat = SchedModel.computeInstrLatency(MI);
    Node.SchedLatency = std::max(1U, Lat);

    Node.TouchesAllPRs =
        (Opc == IA64::MOV_TO_PR || Opc == IA64::MOV_TO_PR_ROT ||
         Opc == IA64::MOV_FROM_PR || IA64::isModSchedBranch(TS) ||
         Opc == IA64::CLRRRB || Opc == IA64::CLRRRB_PR || Opc == IA64::RFI);
    Node.TouchesUNAT = isSt8SpillOpc(Opc) || isLd8FillOpc(Opc);
    Node.TouchesFPSR = IA64::isFPArithFlagWriter(TS) ||
                       Opc == IA64::FSETC_S0 || Opc == IA64::FSETC_S1 ||
                       Opc == IA64::FSETC_S2 || Opc == IA64::FSETC_S3 ||
                       Opc == IA64::FCLRF_S0 || Opc == IA64::FCLRF_S1 ||
                       Opc == IA64::FCLRF_S2 || Opc == IA64::FCLRF_S3 ||
                       Opc == IA64::FCHKF_S0 || Opc == IA64::FCHKF_S1 ||
                       Opc == IA64::FCHKF_S2 || Opc == IA64::FCHKF_S3;
    Node.TouchesCFMRSE =
        (Opc == IA64::ALLOC || MI->isCall() || MI->isReturn() ||
         IA64::isModSchedBranch(TS) || Opc == IA64::FLUSHRS ||
         Opc == IA64::LOADRS || Opc == IA64::COVER || Opc == IA64::CLRRRB ||
         Opc == IA64::CLRRRB_PR || Opc == IA64::RFI);

    for (const MachineOperand &MO : MI->operands()) {
      if (MO.isRegMask()) {
        Node.HasRegMask = true;
        continue;
      }
      if (!MO.isReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(Reg))
        continue;
      if (Reg == IA64::AR36)
        Node.TouchesUNAT = true;
      if (Reg == IA64::AR40)
        Node.TouchesFPSR = true;
      if (MO.isDef()) {
        if (IA64::PRRegClass.contains(Reg))
          Node.WritesAnyPR = true;
        for (MCRegUnit U : TRI.regunits(Reg))
          Node.DefUnits.push_back(U);
      } else if (!MO.isUndef() || !MO.isImplicit()) {
        // Explicit undef uses are still lowered to real MCInst source operands
        // and checked architecturally by IA64MCChecker / llvm-ias.
        for (MCRegUnit U : TRI.regunits(Reg))
          Node.UseUnits.push_back(U);
      }
    }
  }

  // Promote pre-hoisted `mov.ret b0` (whose FrameDestroy flag was cleared) to
  // IsEarlyEpilogueRestore only when the region contains >= 2 SlotI0Only ops
  // (e.g., after epilogue duplication merges `mov.i ar.pfs; br.ret` into the
  // same region), avoiding unnecessary I0 stealing in single-I0 regions.
  unsigned RegionI0OnlyCount = 0;
  for (const DAGNode &Node : Nodes) {
    if (Node.SlotCls == IA64::SlotI0Only)
      ++RegionI0OnlyCount;
  }
  if (RegionI0OnlyCount >= 2) {
    for (DAGNode &Node : Nodes) {
      if (isMovRetToBROpc(Node.MI->getOpcode()))
        Node.IsEarlyEpilogueRestore = true;
    }
  }

  // 2. Register dependency tracking (RAW / WAR / WAW with PPG pruning and
  //    exact IA-64 0-cycle architectural bypasses).
  struct RegAccess {
    unsigned NodeIdx;
    unsigned OpIdx;
    MCRegister Reg;
    bool IsImplicit;
  };
  DenseMap<MCRegUnit, SmallVector<RegAccess, 4>> LastDefs;
  DenseMap<MCRegUnit, SmallVector<RegAccess, 4>> LastUses;

  auto canSuppressViaPPG = [&](unsigned U, unsigned V) -> bool {
    if (Nodes[U].IsUncondPred || Nodes[V].IsUncondPred)
      return false;
    return MPG.areInstsDisjoint(*Nodes[U].MI, *Nodes[V].MI);
  };

  auto computeRawLatency = [&](const RegAccess &DefA,
                               const RegAccess &UseA) -> unsigned {
    const DAGNode &DefN = Nodes[DefA.NodeIdx];
    const DAGNode &UseN = Nodes[UseA.NodeIdx];
    const MachineInstr &DefMI = *DefN.MI;
    const MachineInstr &UseMI = *UseN.MI;

    // 0-cycle bypass 1: Integer compare/test -> branch qualifying predicate.
    if (DefN.IsIntPredWriter && UseN.IsRealBranch && !UseA.IsImplicit &&
        UseA.Reg == UseN.QP && UseN.QP != IA64::P0)
      return 0;

    // 0-cycle bypass 2: mov bX = rY -> indirect branch / call / return.
    if (DefN.IsMovToBR && isIndirectBranchOrCall(UseMI) &&
        IA64::BRRegClass.contains(UseA.Reg))
      return 0;

    // 0-cycle bypass 3: mov.i ar.pfs = rY -> br.ret.
    if ((DefMI.getOpcode() == IA64::MOV_TO_AR_I ||
         DefMI.getOpcode() == IA64::MOV_IMM_TO_AR_I) &&
        DefA.Reg == IA64::AR64 && UseMI.isReturn() &&
        UseMI.getOpcode() != IA64::RFI && UseA.Reg == IA64::AR64)
      return 0;

    // ALAT advanced-load -> check-load only requires 1-cycle ALAT allocation
    // separation (not the full 6-cycle FP load latency).
    if (DefN.ALAT == IA64::ALAT_Alloc && UseN.IsCheckLoad && UseA.IsImplicit)
      return 1;

    // 0-cycle bypass 4: Check-load data destination -> consumer (excluding
    // post-increment base register writeback).
    if (DefN.IsCheckLoad) {
      bool IsChkData = (DefA.OpIdx == 0) ||
                       (IA64::isLdfp(DefN.TSFlags) && DefA.OpIdx == 1);
      if (IsChkData)
        return 0;
    }

    // 0-cycle bypass 5: Call/return implicit ABI argument/return/GP setup.
    // On IA-64, br.call/br.ret ends the instruction group, so writing out0..7 /
    // r8 / f8 / r1 in M/I slots of the same cycle before the B-slot is legal.
    if ((UseMI.isCall() || UseMI.isReturn()) && UseA.IsImplicit &&
        (IA64::GRRegClass.contains(UseA.Reg) ||
         IA64::FRRegClass.contains(UseA.Reg)))
      return 0;

    // 0-cycle bypass 6: st8.spill -> st8.spill partial-update on ar.unat
    // (SDM Vol. 3 Table 5-1: multiple st8.spill in same group is WAW: NONE).
    if (DefA.Reg == IA64::AR36 && isSt8SpillOpc(DefMI.getOpcode()) &&
        isSt8SpillOpc(UseMI.getOpcode()))
      return 0;

    // 0-cycle bypass 7: Control-speculation check (chk.s) -> consumer of rD.
    // Architecturally chk.s only reads rD (does not write on the hot path);
    // when front-loaded at Bundle 0, Resume-at-Bundle-0 recovery reloads rD
    // and re-enters Bundle 0 directly (unlocking br.call, br.ret, FrameDestroy,
    // multi-chk.s, etc.); non-front-loaded cycles still enforce
    // isLegalPostChkSTailOp during cycle verification.
    if (DefN.IsChkS)
      return isLegalAfterFrontLoadedChkS(UseN) ? 0U : 1U;

    // 0-cycle bypass 8: Parallel compare -> same-combiner parallel compare
    // implicit preservation use (e.g., two cmp.or.andcm targeting the same
    // predicate pair in one cycle; SDM Vol. 3 Table 5-1 WAW: NONE).
    if (UseA.IsImplicit && IA64::PRRegClass.contains(UseA.Reg) &&
        IA64::getParallelCmpKind(DefN.TSFlags) != IA64::ParCmpNone &&
        IA64::getParallelCmpKind(UseN.TSFlags) != IA64::ParCmpNone) {
      for (unsigned UOp = 0; UOp < 2 && UOp < UseMI.getNumOperands(); ++UOp) {
        const MachineOperand &UDO = UseMI.getOperand(UOp);
        if (UDO.isReg() && UDO.isDef() && UDO.getReg() == UseA.Reg &&
            areSameParallelCombiner(DefN.TSFlags, DefA.OpIdx, UseN.TSFlags,
                                    UOp))
          return 0;
      }
    }

    // General RAW: query exact TargetSchedModel operand latency.
    unsigned Lat = 0;
    if (!DefA.IsImplicit && !UseA.IsImplicit)
      Lat = SchedModel.computeOperandLatency(&DefMI, DefA.OpIdx, &UseMI,
                                             UseA.OpIdx);
    if (Lat == 0)
      Lat = DefN.SchedLatency;
    return std::max(1U, Lat);
  };

  auto computeWawLatency = [&](const RegAccess &PrevDef,
                               const RegAccess &CurDef) -> unsigned {
    const DAGNode &PrevN = Nodes[PrevDef.NodeIdx];
    const DAGNode &CurN = Nodes[CurDef.NodeIdx];
    // Implicit defs on br.call/brl.call (e.g., r1, r8, r12) model callee
    // clobbers in subsequent cycles after the call's stop bit, not same-group
    // writes by the call instruction itself (only ar.pfs and b0/bX are written
    // in the call's instruction group).
    if (CurDef.IsImplicit && CurN.MI->isCall() && CurDef.Reg != IA64::AR64 &&
        !IA64::BRRegClass.contains(CurDef.Reg))
      return 0;
    // Multiple br.call writing b0/ar.pfs in the same cycle is WAW: NONE
    // (SDM Vol. 3, Table 5-1: first taken call terminates the group).
    if (PrevN.MI->isCall() && CurN.MI->isCall() &&
        (CurDef.Reg == IA64::AR64 || IA64::BRRegClass.contains(CurDef.Reg)))
      return 0;
    if (IA64::PRRegClass.contains(CurDef.Reg) &&
        areSameParallelCombiner(PrevN.TSFlags, PrevDef.OpIdx, CurN.TSFlags,
                                CurDef.OpIdx))
      return 0;
    if (CurDef.Reg == IA64::AR36 && isSt8SpillOpc(PrevN.MI->getOpcode()) &&
        isSt8SpillOpc(CurN.MI->getOpcode()))
      return 0;
    if (CurDef.Reg == IA64::AR40 &&
        IA64::isFPArithFlagWriter(PrevN.TSFlags) &&
        IA64::isFPArithFlagWriter(CurN.TSFlags))
      return 0;
    // chk.s does not modify rD on the hot path (tied def models recovery);
    // a subsequent write to rD in the same cycle is architecturally WAR: NONE.
    if (PrevN.IsChkS && isLegalAfterFrontLoadedChkS(CurN))
      return 0;
    // Modulo-scheduled branches (br.ctop / br.wtop) rotate GRs/FRs/PRs at the
    // end of the instruction group; their implicit rotating-reg defs have zero
    // WAW latency with same-group writes (only PR63 has an architectural WAW).
    if (IA64::isModSchedBranch(CurN.TSFlags) && CurDef.IsImplicit &&
        CurDef.Reg != IA64::P63 &&
        ((CurDef.Reg >= IA64::R32 && CurDef.Reg <= IA64::R127) ||
         (CurDef.Reg >= IA64::F32 && CurDef.Reg <= IA64::F127) ||
         (CurDef.Reg >= IA64::P16 && CurDef.Reg <= IA64::P62)))
      return 0;
    return 1;
  };

  // Track special architectural state writers/readers that may not appear as
  // explicit MachineOperands (whole-PR/masked-PR moves, UNAT, FPSR, CFM/RSE).
  SmallVector<std::pair<unsigned, uint64_t>, 8> LastPRWriters;
  SmallVector<std::pair<unsigned, uint64_t>, 8> LastPRReaders;
  SmallVector<unsigned, 4> LastUNATWriters;
  SmallVector<unsigned, 4> LastUNATReaders;
  SmallVector<unsigned, 4> LastFPSRCtrlWriters;
  SmallVector<unsigned, 4> LastFPSRFlagWriters;
  SmallVector<unsigned, 4> LastFPSRReaders;
  SmallVector<unsigned, 4> LastCFMWriters;

  // Track IMPLICIT_DEF positions so we never hoist a later use of R above an
  // earlier use/def of R across an IMPLICIT_DEF $R.
  DenseMap<unsigned, SmallVector<MCRegister, 2>> ImpDefsBeforePos;
  for (const PendingMeta &PM : Metas) {
    if (PM.MI->isImplicitDef() && PM.MI->getNumOperands() >= 1 &&
        PM.MI->getOperand(0).isReg() &&
        PM.MI->getOperand(0).getReg().isPhysical()) {
      MCRegister Reg = PM.MI->getOperand(0).getReg().asMCReg();
      if (!isConstantHardwiredReg(Reg))
        ImpDefsBeforePos[PM.OrigRegionPos].push_back(Reg);
    }
  }
  DenseMap<MCRegUnit, SmallVector<unsigned, 4>> ImpDefBarriers;

  for (unsigned I = 0; I < N; ++I) {
    // Record IMPLICIT_DEF barriers positioned right before Insts[I].
    if (auto It = ImpDefsBeforePos.find(I); It != ImpDefsBeforePos.end()) {
      for (MCRegister Reg : It->second) {
        for (MCRegUnit U : TRI.regunits(Reg)) {
          auto &Bar = ImpDefBarriers[U];
          for (const RegAccess &A : LastDefs[U])
            Bar.push_back(A.NodeIdx);
          for (const RegAccess &A : LastUses[U])
            Bar.push_back(A.NodeIdx);
        }
      }
    }

    const MachineInstr &MI = *Insts[I];
    const DAGNode &CurN = Nodes[I];
    const unsigned Opc = MI.getOpcode();

    // First process uses of MI (RAW from LastDefs). Explicit undef uses are
    // lowered to real MCInst source operands, so track them architecturally.
    for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.isUse() || (MO.isUndef() && MO.isImplicit()) ||
          !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(Reg))
        continue;
      RegAccess UseA{I, OpIdx, Reg, MO.isImplicit()};
      for (MCRegUnit U : TRI.regunits(Reg)) {
        for (const RegAccess &DefA : LastDefs[U]) {
          if (DefA.NodeIdx == I)
            continue;
          if (canSuppressViaPPG(DefA.NodeIdx, I)) {
            // Keep a 0-cycle ordering edge rather than deleting the edge so
            // MachineVerifier never sees a predicated use (or IfConversion's
            // implicit preservation use) hoisted above its first def, while
            // still permitting same-cycle co-issue when IA64MCChecker proves
            // mutual exclusion.
            notePPGEdgesSuppressed();
            addEdge(DefA.NodeIdx, I, /*Latency=*/0, /*IsDataDep=*/false);
            continue;
          }
          unsigned Lat = computeRawLatency(DefA, UseA);
          addEdge(DefA.NodeIdx, I, Lat, /*IsDataDep=*/true);
        }
        for (unsigned PrevIdx : ImpDefBarriers[U])
          addEdge(PrevIdx, I, /*Latency=*/1, /*IsDataDep=*/false);
      }
    }

    // Process defs of MI (WAW from LastDefs, WAR from LastUses).
    for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(Reg))
        continue;
      RegAccess DefA{I, OpIdx, Reg, MO.isImplicit()};
      for (MCRegUnit U : TRI.regunits(Reg)) {
        for (const RegAccess &PrevDef : LastDefs[U]) {
          if (PrevDef.NodeIdx == I)
            continue;
          if (canSuppressViaPPG(PrevDef.NodeIdx, I)) {
            notePPGEdgesSuppressed();
            continue;
          }
          unsigned Lat = computeWawLatency(PrevDef, DefA);
          addEdge(PrevDef.NodeIdx, I, Lat, /*IsDataDep=*/true);
        }
        for (const RegAccess &PrevUse : LastUses[U]) {
          if (PrevUse.NodeIdx == I)
            continue;
          if (canSuppressViaPPG(PrevUse.NodeIdx, I)) {
            notePPGEdgesSuppressed();
            continue;
          }
          // Sole architectural WAR: branch reading p63 before mod-sched branch.
          unsigned WarLat = 0;
          if (IA64::isModSchedBranch(CurN.TSFlags) &&
              Nodes[PrevUse.NodeIdx].IsRealBranch &&
              PrevUse.Reg == IA64::P63)
            WarLat = 1;
          addEdge(PrevUse.NodeIdx, I, WarLat, /*IsDataDep=*/true);
        }
        for (unsigned PrevIdx : ImpDefBarriers[U])
          addEdge(PrevIdx, I, /*Latency=*/1, /*IsDataDep=*/false);
      }
    }

    // Process RegMask clobbers (calls): 0-cycle order edges from any prior
    // access to a clobbered register (callee executes in a later cycle).
    if (CurN.HasRegMask) {
      for (const MachineOperand &MO : MI.operands()) {
        if (!MO.isRegMask())
          continue;
        const uint32_t *Mask = MO.getRegMask();
        auto checkClobberedMap = [&](auto &Map) {
          for (auto &Entry : Map) {
            for (const RegAccess &A : Entry.second) {
              if (A.NodeIdx != I && MachineOperand::clobbersPhysReg(Mask, A.Reg))
                addEdge(A.NodeIdx, I, /*Latency=*/0, /*IsDataDep=*/false);
            }
          }
        };
        checkClobberedMap(LastDefs);
        checkClobberedMap(LastUses);
      }
    }

    // Whole-PR / masked-PR instructions (MOV_TO_PR / MOV_FROM_PR /
    // MOV_TO_PR_ROT / CLRRRB / mod-sched branches). Using MOV_TO_PR's exact
    // 17-bit mask matches IA64MCChecker 1:1 so `mov pr = rSave, 0x1003e`
    // (p1..p5, p16..p63) can co-issue freely with volatile p6..p15 compares
    // and branches. Always check and record CurPRReadMask independently of
    // CurWholePRWriteMask so predicated whole-PR writers (e.g. `(p6) mov pr`)
    // preserve exact RAW and WAR ordering on their qualifying predicate.
    const uint64_t CurWholePRWriteMask = getWholePRWriteMask(MI);
    const bool ReadsWholePR = (Opc == IA64::MOV_FROM_PR);
    uint64_t CurPRWriteMask = 0ULL;
    uint64_t CurPRReadMask = ReadsWholePR ? ~1ULL : 0ULL;
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.getReg().isPhysical() &&
          IA64::PRRegClass.contains(MO.getReg()) && MO.getReg() != IA64::P0) {
        const uint64_t Bit = 1ULL << (MO.getReg().asMCReg() - IA64::P0);
        if (MO.isDef())
          CurPRWriteMask |= Bit;
        if (MO.readsReg())
          CurPRReadMask |= Bit;
      }
    }

    // 1. Check reads (including QP of predicated whole-PR writers and
    //    MOV_FROM_PR) against prior whole-PR / regular PR writers.
    if (CurPRReadMask != 0ULL) {
      for (const auto &[Prev, PrevMask] : LastPRWriters) {
        if ((PrevMask & CurPRReadMask) == 0ULL)
          continue;
        if (ReadsWholePR || getWholePRWriteMask(*Nodes[Prev].MI) != 0ULL)
          addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
      }
    }

    // 2. Check writes against prior writers (WAW) and readers (WAR).
    if (CurWholePRWriteMask != 0ULL) {
      const bool IsModSched = IA64::isModSchedBranch(CurN.TSFlags);
      for (const auto &[Prev, PrevMask] : LastPRWriters) {
        if ((PrevMask & CurWholePRWriteMask) == 0ULL)
          continue;
        // Modulo-scheduled branches (br.ctop / br.wtop) allow same-group
        // non-whole-PR compares (e.g. `(p17) cmp.eq.unc p0, p16 = ...` feeding
        // `(p16) br.wtop`) via the 0-cycle cmp->br bypass, except writes to
        // p63 or prior whole-PR writers which require Latency = 1.
        const bool AllowZeroLat =
            IsModSched && (PrevMask & (1ULL << 63)) == 0ULL &&
            getWholePRWriteMask(*Nodes[Prev].MI) == 0ULL;
        addEdge(Prev, I, AllowZeroLat ? 0U : 1U, /*IsDataDep=*/true);
      }
      for (const auto &[Prev, PrevMask] : LastPRReaders) {
        if ((PrevMask & CurWholePRWriteMask) != 0ULL)
          addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
      }
      if (!isPredicatedNonUncond(MI) && !IsModSched) {
        const uint64_t KeepMask = ~CurWholePRWriteMask;
        for (auto &Entry : LastPRWriters)
          Entry.second &= KeepMask;
        llvm::erase_if(LastPRWriters,
                       [](const auto &E) { return E.second == 0ULL; });
        for (auto &Entry : LastPRReaders)
          Entry.second &= KeepMask;
        llvm::erase_if(LastPRReaders,
                       [](const auto &E) { return E.second == 0ULL; });
      }
      LastPRWriters.push_back({I, CurWholePRWriteMask});
    } else if (CurPRWriteMask != 0ULL) {
      for (const auto &[Prev, PrevMask] : LastPRWriters) {
        if (getWholePRWriteMask(*Nodes[Prev].MI) != 0ULL &&
            (PrevMask & CurPRWriteMask) != 0ULL)
          addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
      }
      for (const auto &[Prev, PrevMask] : LastPRReaders) {
        (void)PrevMask;
        if (Nodes[Prev].MI->getOpcode() == IA64::MOV_FROM_PR)
          addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
      }
      LastPRWriters.push_back({I, CurPRWriteMask});
    }

    // 3. Always record PR readers (including predicated whole-PR writers' QP).
    if (CurPRReadMask != 0ULL)
      LastPRReaders.push_back({I, CurPRReadMask});

    // AR.UNAT implicit tracking (st8.spill / ld8.fill / mov ar.unat).
    // Note: st8.spill carries an implicit-use of AR36 solely to preserve the
    // other 63 UNAT bits; architecturally multiple st8.spill ops can co-issue.
    bool WritesUNAT = isSt8SpillOpc(Opc);
    bool ReadsUNAT = isLd8FillOpc(Opc);
    if (!isSt8SpillOpc(Opc)) {
      for (const MachineOperand &MO : MI.operands()) {
        if (MO.isReg() && MO.getReg() == IA64::AR36) {
          if (MO.isDef())
            WritesUNAT = true;
          else if (!MO.isUndef())
            ReadsUNAT = true;
        }
      }
    }
    if (ReadsUNAT) {
      for (unsigned Prev : LastUNATWriters)
        addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
    }
    if (WritesUNAT) {
      for (unsigned Prev : LastUNATWriters) {
        unsigned Lat = (isSt8SpillOpc(Opc) &&
                        isSt8SpillOpc(Nodes[Prev].MI->getOpcode()))
                           ? 0U
                           : 1U;
        addEdge(Prev, I, Lat, /*IsDataDep=*/true);
      }
      for (unsigned Prev : LastUNATReaders)
        addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
      if (!isSt8SpillOpc(Opc))
        LastUNATWriters.clear();
      LastUNATWriters.push_back(I);
    }
    if (ReadsUNAT)
      LastUNATReaders.push_back(I);

    // AR.FPSR implicit tracking (fsetc / fclrf / fchkf / FP arith flags).
    bool WritesFPSRCtrl =
        (Opc == IA64::FSETC_S0 || Opc == IA64::FSETC_S1 ||
         Opc == IA64::FSETC_S2 || Opc == IA64::FSETC_S3);
    bool WritesFPSRFlags =
        (Opc == IA64::FCLRF_S0 || Opc == IA64::FCLRF_S1 ||
         Opc == IA64::FCLRF_S2 || Opc == IA64::FCLRF_S3 ||
         IA64::isFPArithFlagWriter(CurN.TSFlags));
    bool ReadsFPSRCtrl = IA64::isFPArithFlagWriter(CurN.TSFlags);
    bool ReadsFPSRFlags =
        (Opc == IA64::FCHKF_S0 || Opc == IA64::FCHKF_S1 ||
         Opc == IA64::FCHKF_S2 || Opc == IA64::FCHKF_S3);
    for (const MachineOperand &MO : MI.operands()) {
      if (MO.isReg() && MO.getReg() == IA64::AR40) {
        if (MO.isDef()) {
          WritesFPSRCtrl = true;
          WritesFPSRFlags = true;
        } else if (!MO.isUndef()) {
          ReadsFPSRCtrl = true;
          ReadsFPSRFlags = true;
        }
      }
    }
    if (ReadsFPSRCtrl) {
      for (unsigned Prev : LastFPSRCtrlWriters)
        addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
    }
    if (ReadsFPSRFlags) {
      for (unsigned Prev : LastFPSRFlagWriters)
        addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
    }
    if (WritesFPSRCtrl) {
      for (unsigned Prev : LastFPSRCtrlWriters)
        addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
      for (unsigned Prev : LastFPSRReaders)
        addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
      LastFPSRCtrlWriters.clear();
      LastFPSRCtrlWriters.push_back(I);
    }
    if (WritesFPSRFlags) {
      for (unsigned Prev : LastFPSRFlagWriters) {
        bool BothFPArith = IA64::isFPArithFlagWriter(CurN.TSFlags) &&
                           IA64::isFPArithFlagWriter(Nodes[Prev].TSFlags);
        if (!BothFPArith)
          addEdge(Prev, I, /*Latency=*/1, /*IsDataDep=*/true);
      }
      for (unsigned Prev : LastFPSRReaders)
        addEdge(Prev, I, /*Latency=*/0, /*IsDataDep=*/true);
      if (!IA64::isFPArithFlagWriter(CurN.TSFlags))
        LastFPSRFlagWriters.clear();
      LastFPSRFlagWriters.push_back(I);
    }
    if (ReadsFPSRCtrl || ReadsFPSRFlags)
      LastFPSRReaders.push_back(I);

    // CFM / RSE implicit serialization (alloc / call / ret / mod-sched / cover).
    // Multiple call/ret instructions in a multi-way .mbb/.bbb group are WAW:
    // NONE on CFM/RSE since the first taken branch ends the group.
    if (CurN.TouchesCFMRSE) {
      bool CurCallOrRet = (MI.isCall() || MI.isReturn());
      for (unsigned Prev : LastCFMWriters) {
        const MachineInstr &PrevMI = *Nodes[Prev].MI;
        bool BothCallOrRet =
            CurCallOrRet && (PrevMI.isCall() || PrevMI.isReturn());
        addEdge(Prev, I, BothCallOrRet ? 0U : 1U, /*IsDataDep=*/true);
      }
      LastCFMWriters.push_back(I);
    }

    // Update LastDefs / LastUses for MI's register operands.
    // Parallel compares (.or.andcm / .and / .or) are partial conditional
    // updates even when qp == p0, so preserve prior LastDefs entries.
    const bool CurIsPred =
        isPredicatedNonUncond(MI) ||
        IA64::getParallelCmpKind(CurN.TSFlags) != IA64::ParCmpNone;
    for (unsigned OpIdx = 0, E = MI.getNumOperands(); OpIdx < E; ++OpIdx) {
      const MachineOperand &MO = MI.getOperand(OpIdx);
      if (!MO.isReg() || !MO.getReg().isPhysical())
        continue;
      MCRegister Reg = MO.getReg().asMCReg();
      if (isConstantHardwiredReg(Reg))
        continue;
      if (MO.isDef()) {
        RegAccess DefA{I, OpIdx, Reg, MO.isImplicit()};
        for (MCRegUnit U : TRI.regunits(Reg)) {
          if (!CurIsPred) {
            const bool IsChkData =
                CurN.IsCheckLoad &&
                (OpIdx == 0 || (IA64::isLdfp(CurN.TSFlags) && OpIdx == 1));
            if (IsChkData) {
              // Keep any paired ALAT_Alloc (ld*.a / ld*.sa) in LastDefs so
              // downstream consumers still observe the true load latency (e.g.
              // 6 cycles for FP loads) alongside ld*.c's 0-cycle bypass.
              llvm::erase_if(LastDefs[U], [&](const RegAccess &A) {
                return Nodes[A.NodeIdx].ALAT != IA64::ALAT_Alloc;
              });
            } else {
              LastDefs[U].clear();
            }
            LastUses[U].clear();
          }
          LastDefs[U].push_back(DefA);
        }
      } else if (!MO.isUndef() || !MO.isImplicit()) {
        RegAccess UseA{I, OpIdx, Reg, MO.isImplicit()};
        for (MCRegUnit U : TRI.regunits(Reg))
          LastUses[U].push_back(UseA);
      }
    }
  }

  // 3. Memory & ALAT dependency edges.
  SmallVector<unsigned, 16> PrevStores;
  SmallVector<unsigned, 16> PrevLoads;
  SmallVector<unsigned, 8> PrevALATNonStore;
  unsigned LastOrderedMem = N;
  bool HasOrderedMem = false;

  auto isALATCheck = [](IA64::ALATKind K) {
    return K == IA64::ALAT_CheckClear || K == IA64::ALAT_CheckNC;
  };
  auto sharesALATTargetReg = [](const MachineInstr &A,
                                const MachineInstr &B) -> bool {
    auto collectRegs = [](const MachineInstr &MI,
                          SmallVectorImpl<MCRegister> &Out) {
      if (MI.getNumOperands() >= 1 && MI.getOperand(0).isReg() &&
          MI.getOperand(0).getReg().isPhysical())
        Out.push_back(MI.getOperand(0).getReg().asMCReg());
      if (IA64::isLdfp(MI.getDesc().TSFlags) && MI.getNumOperands() >= 2 &&
          MI.getOperand(1).isReg() && MI.getOperand(1).getReg().isPhysical())
        Out.push_back(MI.getOperand(1).getReg().asMCReg());
    };
    SmallVector<MCRegister, 2> RegsA, RegsB;
    collectRegs(A, RegsA);
    collectRegs(B, RegsB);
    for (MCRegister RA : RegsA)
      if (llvm::is_contained(RegsB, RA))
        return true;
    return false;
  };

  auto isInvariantPureLoad = [](const MachineInstr &LoadMI) -> bool {
    if (!LoadMI.mayLoad() || LoadMI.mayStore() || LoadMI.memoperands_empty())
      return false;
    for (const MachineMemOperand *MMO : LoadMI.memoperands()) {
      if (!MMO->isLoad() || MMO->isStore() || !MMO->isInvariant() ||
          !MMO->isUnordered() || MMO->isVolatile())
        return false;
    }
    return true;
  };

  const bool UsesAsyncEH =
      N > 0 && usesAsynchronousEH(Insts[0]->getMF()->getFunction());
  for (unsigned I = 0; I < N; ++I) {
    const MachineInstr &MI = *Insts[I];
    const DAGNode &CurN = Nodes[I];
    const bool IsOrdered =
        isOrderedMemoryOp(MI, TII) ||
        (UsesAsyncEH && (MI.mayLoadOrStore() || MI.mayRaiseFPException() ||
                         MI.hasUnmodeledSideEffects()));
    const bool IsALATNonStore = isNonStoreALAT(CurN.ALAT);

    if (IsOrdered) {
      unsigned BarrierLat = MI.isCall() ? 0U : 1U;
      if (HasOrderedMem)
        addEdge(LastOrderedMem, I, BarrierLat, /*IsDataDep=*/false);
      for (unsigned S : PrevStores)
        addEdge(S, I, BarrierLat, /*IsDataDep=*/false);
      for (unsigned L : PrevLoads)
        addEdge(L, I, BarrierLat, /*IsDataDep=*/false);
      for (unsigned A : PrevALATNonStore)
        addEdge(A, I, BarrierLat, /*IsDataDep=*/false);
      PrevStores.clear();
      PrevLoads.clear();
      PrevALATNonStore.clear();
      LastOrderedMem = I;
      HasOrderedMem = true;
      continue;
    }

    if (IsALATNonStore) {
      if (HasOrderedMem)
        addEdge(LastOrderedMem, I, 1U, /*IsDataDep=*/false);
      const bool CurInvLoad = isInvariantPureLoad(MI);
      for (unsigned S : PrevStores) {
        if (canSuppressViaPPG(S, I))
          continue;
        if (CurN.ALAT == IA64::ALAT_Alloc) {
          if (!CurInvLoad && Insts[S]->mayAlias(BatchAA, MI, /*UseTBAA=*/true))
            addEdge(S, I, 1U, /*IsDataDep=*/false);
        } else {
          // Hardware ALAT RAW: st -> ld.c / chk.a / invala* always requires ;;.
          addEdge(S, I, 1U, /*IsDataDep=*/false);
        }
      }
      for (unsigned A : PrevALATNonStore) {
        if (canSuppressViaPPG(A, I))
          continue;
        // Independent ld.a / ld.c targeting distinct registers can co-issue in
        // the same cycle on Itanium 2+; serialize only same-register ALAT ops,
        // invala, or Itanium 1 Alloc->Check.
        if (Nodes[A].ALAT == IA64::ALAT_InvalAll ||
            CurN.ALAT == IA64::ALAT_InvalAll ||
            (STI.isItanium1() && Nodes[A].ALAT == IA64::ALAT_Alloc &&
             isALATCheck(CurN.ALAT)) ||
            sharesALATTargetReg(*Insts[A], MI))
          addEdge(A, I, 1U, /*IsDataDep=*/false);
      }
      PrevALATNonStore.push_back(I);
    }

    if (MI.mayStore()) {
      if (HasOrderedMem)
        addEdge(LastOrderedMem, I, 1U, /*IsDataDep=*/false);
      for (unsigned A : PrevALATNonStore) {
        if (A == I || canSuppressViaPPG(A, I))
          continue;
        if (Nodes[A].ALAT == IA64::ALAT_Alloc ||
            (STI.isItanium1() && isALATCheck(Nodes[A].ALAT)))
          addEdge(A, I, 1U, /*IsDataDep=*/false);
        else
          addEdge(A, I, 0U, /*IsDataDep=*/false);
      }
      for (unsigned S : PrevStores) {
        if (!canSuppressViaPPG(S, I) &&
            Insts[S]->mayAlias(BatchAA, MI, /*UseTBAA=*/true))
          // IA-64 executes stores within an instruction group in slot order
          // with zero architectural DV (SDM Vol. 3 Ch. 5).
          addEdge(S, I, /*Latency=*/0, /*IsDataDep=*/false);
      }
      for (unsigned L : PrevLoads) {
        if (!canSuppressViaPPG(L, I) && !isInvariantPureLoad(*Insts[L]) &&
            Insts[L]->mayAlias(BatchAA, MI, /*UseTBAA=*/true))
          addEdge(L, I, /*Latency=*/0, /*IsDataDep=*/false);
      }
      PrevStores.push_back(I);
    } else if (MI.mayLoad()) {
      if (HasOrderedMem)
        addEdge(LastOrderedMem, I, 1U, /*IsDataDep=*/false);
      if (!isInvariantPureLoad(MI)) {
        for (unsigned S : PrevStores) {
          if (!canSuppressViaPPG(S, I) &&
              Insts[S]->mayAlias(BatchAA, MI, /*UseTBAA=*/true)) {
            // Exact same-slot stack spill->reload gets a 1-cycle store-forward
            // separation; conservative may-alias st->ld executes legally in slot
            // order within the same cycle (SDM Vol. 3 Ch. 5).
            unsigned Lat = areSameStackObjectOverlap(*Insts[S], MI) ? 1U : 0U;
            addEdge(S, I, Lat, /*IsDataDep=*/false);
          }
        }
      }
      PrevLoads.push_back(I);
    }
  }

  // 4. Barrier, placement, and region-terminator ordering.
  for (unsigned I = 0; I < N; ++I) {
    const MachineInstr &MI = *Insts[I];
    const DAGNode &CurN = Nodes[I];

    if (isFullOrderBarrier(MI)) {
      unsigned PreLat =
          (CurN.StopBefore || CurN.IsMemFence || isSerializationOpc(MI.getOpcode()))
              ? 1U
              : 0U;
      unsigned PostLat =
          (CurN.StopAfter || CurN.IsMemFence || isSerializationOpc(MI.getOpcode()))
              ? 1U
              : 0U;
      for (unsigned J = 0; J < I; ++J)
        addEdge(J, I, PreLat, /*IsDataDep=*/false);
      for (unsigned J = I + 1; J < N; ++J)
        addEdge(I, J, PostLat, /*IsDataDep=*/false);
    }

    // SCRA prologue unwind invariants when FrameSetup ops interleave with entry
    // body instructions:
    //  1. Fixed-frame SP allocation (`adds r12 = -N, r12`) strictly precedes
    //     all FrameSetup CSR spill stores (`Latency = 1`).
    //  2. All FrameSetup ops complete strictly before any non-FrameSetup
    //     branch/call/return (SCRA §11.4.2.1: regular calls/branches must not
    //     execute inside `.prologue`), chk.s (whose cold recovery stub assumes
    //     a finished prologue), FrameDestroy epilogue op (so `.body` always
    //     opens before `.restore sp`), trap, any instruction modifying a
    //     callee-saved register, or (when the prologue spills CSRs to memory
    //     without P4:spill_mask) any non-FrameSetup load/store that could
    //     fault before CSR spills finish.
    if (CurN.IsFrameSetup) {
      auto modifiesCalleeSavedReg = [](const MachineInstr &LaterMI) -> bool {
        for (const MachineOperand &MO : LaterMI.operands()) {
          if (!MO.isReg() || !MO.isDef() || !MO.getReg().isPhysical())
            continue;
          MCRegister Reg = MO.getReg().asMCReg();
          if ((Reg >= IA64::R4 && Reg <= IA64::R7) ||
              (Reg >= IA64::F2 && Reg <= IA64::F5) ||
              (Reg >= IA64::F16 && Reg <= IA64::F31) ||
              (Reg >= IA64::B1 && Reg <= IA64::B5) ||
              (Reg >= IA64::P1 && Reg <= IA64::P5) ||
              (Reg >= IA64::P16 && Reg <= IA64::P63) || Reg == IA64::AR65 ||
              Reg == IA64::AR36)
            return true;
        }
        return false;
      };
      bool HasFrameSetupCSRSpill = false;
      for (unsigned K = 0; K < N; ++K) {
        if (Nodes[K].IsFrameSetup && Insts[K]->mayStore()) {
          HasFrameSetupCSRSpill = true;
          break;
        }
      }
      const bool DefinesR12 = MI.definesRegister(IA64::R12, &TRI);
      for (unsigned J = I + 1; J < N; ++J) {
        const DAGNode &LaterN = Nodes[J];
        if (DefinesR12 && LaterN.IsFrameSetup && Insts[J]->mayLoadOrStore())
          addEdge(I, J, /*Latency=*/1, /*IsDataDep=*/false);
        if (!LaterN.IsFrameSetup &&
            (LaterN.IsChkS || LaterN.IsFrameDestroy || LaterN.IsRealBranch ||
             Insts[J]->getDesc().isTrap() ||
             (HasFrameSetupCSRSpill &&
              (LaterN.TouchesAllPRs || modifiesCalleeSavedReg(*Insts[J]) ||
               Insts[J]->mayLoadOrStore()))))
          addEdge(I, J, /*Latency=*/1, /*IsDataDep=*/false);
      }
    }

    // Never hoist any FrameDestroy epilogue op above an earlier branch/call.
    if (CurN.IsFrameDestroy) {
      for (unsigned J = 0; J < I; ++J) {
        if (Nodes[J].IsRealBranch)
          addEdge(J, I, /*Latency=*/1, /*IsDataDep=*/false);
      }
    }

    // FrameDestroy epilogue SP restore (.restore sp) must never be hoisted
    // above any preceding stack load/store, ordered op, or CSR fill because
    // IA-64 has no red zone below r12 and SCRA unwind descriptors rely on
    // .restore sp occurring after all frame memory accesses complete.
    // For fixed-frame `adds r12 = imm, r12`, ordinary unordered loads/stores
    // (including CSR fills and final stores) can co-issue in the same cycle
    // via a 0-cycle ordering edge that forces them into strictly earlier slots
    // than `.restore sp` (WAR on r12 is WAR: NONE, synchronous faults suppress
    // later slots, and SCRA records the exact `.restore sp` slot). Ordered
    // memory ops, barriers, and variable-frame SP restores keep Latency = 1.
    if (CurN.IsFrameDestroy && MI.definesRegister(IA64::R12, &TRI)) {
      const bool FixedSpRestore = isFixedFrameSpRestore(MI);
      for (unsigned J = 0; J < I; ++J) {
        const MachineInstr &PrevMI = *Insts[J];
        if (Nodes[J].IsChkS) {
          // A front-loaded chk.s executes before `.restore sp` (on NaT it traps
          // while SP is still intact and resumes at Bundle 0); keep a 0-cycle
          // ordering edge so chk.s strictly precedes `.restore sp` in slot
          // order.
          addEdge(J, I, /*Latency=*/0, /*IsDataDep=*/false);
        } else if (isOrderedMemoryOp(PrevMI, TII) ||
                   isFullOrderBarrier(PrevMI)) {
          addEdge(J, I, /*Latency=*/1, /*IsDataDep=*/false);
        } else if (PrevMI.mayLoadOrStore()) {
          addEdge(J, I, FixedSpRestore ? 0U : 1U, /*IsDataDep=*/false);
        }
      }
    }

    // Region-ending branch/call/return/terminator must never execute in a cycle
    // earlier than any preceding instruction in the region.
    if (isRegionTerminatingOp(MI)) {
      for (unsigned J = 0; J < I; ++J)
        addEdge(J, I, /*Latency=*/0, /*IsDataDep=*/false);
    }
  }

  computeHeights();
}

void RegionDAG::computeHeights() {
  for (int I = static_cast<int>(Nodes.size()) - 1; I >= 0; --I) {
    DAGNode &Node = Nodes[I];
    unsigned H = Node.SchedLatency;
    bool FeedsBr = Node.IsRealBranch;
    bool IsIndBrTgtMov = false;
    unsigned BTH = 0;
    const bool IsNonRetMovToBR =
        Node.IsMovToBR && !isMovRetToBROpc(Node.MI->getOpcode());
    for (const DAGNode::Edge &E : Node.Succs) {
      const DAGNode &SuccN = Nodes[E.Succ];
      unsigned CandH = SuccN.Height + E.Latency;
      if (CandH > H)
        H = CandH;
      if (E.IsDataDep && SuccN.FeedsBranch)
        FeedsBr = true;
      if (E.IsDataDep && E.Latency == 0 && IsNonRetMovToBR &&
          isIndirectBranchOrCall(*SuccN.MI)) {
        IsIndBrTgtMov = true;
        // Model Itanium 2 / Montecito / Poulson 6-cycle B-unit target-resteer
        // lead time as a scheduling priority boost without distorting true
        // architectural Node.Height (used for RemainingCrit / stall bounds).
        BTH = std::max(BTH, SuccN.Height + 6U);
      }
      if (E.IsDataDep && !Node.IsRealBranch && !Node.IsFrameSetup &&
          SuccN.BTargetHeight > 0) {
        BTH = std::max(BTH, SuccN.BTargetHeight + E.Latency);
      }
    }
    Node.Height = H;
    Node.FeedsBranch = FeedsBr;
    Node.IsIndirectBrTargetMov = IsIndBrTgtMov;
    Node.BTargetHeight = BTH;
  }
}


} // namespace llvm::ia64_vliw
