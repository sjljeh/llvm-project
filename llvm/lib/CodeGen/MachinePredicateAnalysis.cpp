//===- MachinePredicateAnalysis.cpp - Predicate Partition Graph -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
/// \file
/// Implements MachinePredicateGraph (Predicate Partition Graph) construction
/// and printing.
//
//===----------------------------------------------------------------------===//

#include "llvm/CodeGen/MachinePredicateAnalysis.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineOperand.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;

#define DEBUG_TYPE "machine-predicate-analysis"

void MachinePredicateGraph::initBaseNodes() {
  Nodes.clear();
  NextBit = 0;

  // TruePredID (0): always-true root domain (empty conjunction, exact).
  PredNode TrueNode;
  TrueNode.ComplementID = FalsePredID;
  TrueNode.IsExact = true;
  Nodes.push_back(TrueNode);

  // FalsePredID (1): empty / always-false domain.
  PredNode FalseNode;
  FalseNode.ComplementID = TruePredID;
  FalseNode.IsExact = true;
  Nodes.push_back(FalseNode);
}

void MachinePredicateGraph::clear() {
  InstPred.clear();
  initBaseNodes();
}

MachinePredicateGraph::PredID MachinePredicateGraph::addNode(const PredNode &N) {
  PredID ID = static_cast<PredID>(Nodes.size());
  Nodes.push_back(N);
  return ID;
}

std::pair<MachinePredicateGraph::PredID, MachinePredicateGraph::PredID>
MachinePredicateGraph::createPartition(PredID Parent) {
  if (Parent == FalsePredID)
    return {FalsePredID, FalsePredID};

  const PredNode ParentNode = Nodes[Parent];
  if (NextBit < MaxPartitionBits) {
    uint8_t Bit = static_cast<uint8_t>(NextBit++);
    uint64_t Mask = 1ULL << Bit;

    PredNode TrueChild;
    TrueChild.TrueBits = ParentNode.TrueBits | Mask;
    TrueChild.FalseBits = ParentNode.FalseBits;
    TrueChild.PartitionParent = Parent;
    TrueChild.PartitionBit = Bit;
    TrueChild.IsExact = ParentNode.IsExact;

    PredNode FalseChild;
    FalseChild.TrueBits = ParentNode.TrueBits;
    FalseChild.FalseBits = ParentNode.FalseBits | Mask;
    FalseChild.PartitionParent = Parent;
    FalseChild.PartitionBit = Bit;
    FalseChild.IsExact = ParentNode.IsExact;

    PredID TrueID = addNode(TrueChild);
    PredID FalseID = addNode(FalseChild);

    if (Parent == TruePredID) {
      Nodes[TrueID].ComplementID = FalseID;
      Nodes[FalseID].ComplementID = TrueID;
    }
    return {TrueID, FalseID};
  }

  // Conservative overflow fallback (>64 binary partitions): children inherit
  // the parent's over-approximation masks with IsExact = false so they remain
  // disjoint from everything disjoint from Parent, without claiming mutual
  // disjointness or partition completeness.
  PredNode Fallback;
  Fallback.TrueBits = ParentNode.TrueBits;
  Fallback.FalseBits = ParentNode.FalseBits;
  Fallback.IsExact = false;

  PredID TrueID = addNode(Fallback);
  PredID FalseID = addNode(Fallback);
  return {TrueID, FalseID};
}

MachinePredicateGraph::PredID
MachinePredicateGraph::createSubsetNode(PredID Base) {
  if (Base == FalsePredID)
    return FalsePredID;
  const PredNode BaseNode = Nodes[Base];
  PredNode Sub;
  Sub.TrueBits = BaseNode.TrueBits;
  Sub.FalseBits = BaseNode.FalseBits;
  Sub.IsExact = false;
  return addNode(Sub);
}

MachinePredicateGraph::PredID
MachinePredicateGraph::createUnionOverApprox(PredID A, PredID B) {
  if (A == InvalidPredID || B == InvalidPredID)
    return InvalidPredID;
  if (A == B)
    return A;
  if (A == FalsePredID)
    return B;
  if (B == FalsePredID)
    return A;

  uint64_t CommonT = Nodes[A].TrueBits & Nodes[B].TrueBits;
  uint64_t CommonF = Nodes[A].FalseBits & Nodes[B].FalseBits;
  if (CommonT == 0 && CommonF == 0)
    return InvalidPredID;

  PredNode UnionNode;
  UnionNode.TrueBits = CommonT;
  UnionNode.FalseBits = CommonF;
  UnionNode.IsExact = false;
  return addNode(UnionNode);
}

MachinePredicateGraph::PredID
MachinePredicateGraph::createJoinOverApprox(PredID A, PredID B) {
  if (A == B)
    return A;
  if (A == InvalidPredID || B == InvalidPredID)
    return InvalidPredID;
  // At a CFG merge, phi(X, False) = from_pred & X <= X (never exact X!).
  if (A == FalsePredID)
    return B == TruePredID ? InvalidPredID : createSubsetNode(B);
  if (B == FalsePredID)
    return A == TruePredID ? InvalidPredID : createSubsetNode(A);
  return createUnionOverApprox(A, B);
}

MachinePredicateGraph::PredID
MachinePredicateGraph::getRegPredOrUnknown(Register Reg,
                                           const RegPredMap &RegToPred) const {
  if (!Reg.isValid())
    return InvalidPredID;
  auto It = RegToPred.find(Reg);
  return It != RegToPred.end() ? It->second : InvalidPredID;
}

MachinePredicateGraph::PredID
MachinePredicateGraph::resolveQualPred(Register QReg, bool IsInverted,
                                       RegPredMap &RegToPred) {
  if (!QReg.isValid())
    return IsInverted ? FalsePredID : TruePredID;

  auto It = RegToPred.find(QReg);
  if (It == RegToPred.end()) {
    // Live-in or previously clobbered predicate register: allocate a fresh
    // top-level (Pos, Neg) partition so guarded instructions using (p) and (!p)
    // are recognized as mutually exclusive without colliding with prior defs.
    auto [PosID, NegID] = createPartition(TruePredID);
    RegToPred[QReg] = PosID;
    return IsInverted ? NegID : PosID;
  }

  PredID ID = It->second;
  if (!IsInverted)
    return ID;
  if (ID == TruePredID)
    return FalsePredID;
  if (ID == FalsePredID)
    return TruePredID;
  if (Nodes[ID].ComplementID != InvalidPredID)
    return Nodes[ID].ComplementID;
  // Complement of a nested or approximate predicate cannot be represented as a
  // single conjunction of literals; return a fresh inexact subset of True (NOT
  // TruePredID!) so it is never mistaken for unconditional execution.
  return createSubsetNode(TruePredID);
}

void MachinePredicateGraph::invalidateReg(Register Reg,
                                          const TargetRegisterInfo &TRI,
                                          RegPredMap &RegToPred) const {
  if (!Reg.isValid())
    return;
  if (Reg.isVirtual()) {
    RegToPred.erase(Reg);
    return;
  }
  SmallVector<Register, 4> ToErase;
  for (const auto &[TrackedReg, _] : RegToPred) {
    if (TrackedReg.isPhysical() && TRI.regsOverlap(TrackedReg, Reg))
      ToErase.push_back(TrackedReg);
  }
  for (Register R : ToErase)
    RegToPred.erase(R);
}

void MachinePredicateGraph::invalidateAllPhysRegs(RegPredMap &RegToPred) const {
  SmallVector<Register, 8> ToErase;
  for (const auto &[TrackedReg, _] : RegToPred) {
    if (TrackedReg.isPhysical())
      ToErase.push_back(TrackedReg);
  }
  for (Register R : ToErase)
    RegToPred.erase(R);
}

void MachinePredicateGraph::setRegPred(Register Reg, PredID ID,
                                       const TargetRegisterInfo &TRI,
                                       RegPredMap &RegToPred) const {
  if (!Reg.isValid())
    return;
  invalidateReg(Reg, TRI, RegToPred);
  RegToPred[Reg] = ID;
}

void MachinePredicateGraph::processCompare(const MachineInstr &MI,
                                           const TargetInstrInfo &TII,
                                           const TargetRegisterInfo &TRI,
                                           RegPredMap &RegToPred) {
  using Kind = TargetInstrInfo::PredicateDefKind;
  TargetInstrInfo::PredicateDefInfo Info = TII.analyzeComparePredicate(MI);
  assert(Info.Kind != Kind::None && "Expected predicate-defining compare");

  // Resolve the qualifying predicate BEFORE updating destination registers so
  // self-redefining compares like `(p6) cmp.eq.unc p6, p7 = ...` use the old
  // value of p6 as their parent domain.
  PredID QP = resolveQualPred(Info.QualPred, Info.IsInverted, RegToPred);

  Register TrueReg = Info.TruePred;
  Register FalseReg = Info.FalsePred;

  // Nothing written (e.g. both destinations discarded to hardwired p0).
  if (!TrueReg.isValid() && !FalseReg.isValid())
    return;

  // Guard against aliased destinations (TruePred == FalsePred).
  if (TrueReg.isValid() && FalseReg.isValid() && TrueReg == FalseReg) {
    invalidateReg(TrueReg, TRI, RegToPred);
    return;
  }

  auto assignOrInvalidate = [&](Register Dest, PredID ID) {
    if (!Dest.isValid())
      return;
    if (ID == InvalidPredID)
      invalidateReg(Dest, TRI, RegToPred);
    else
      setRegPred(Dest, ID, TRI, RegToPred);
  };

  auto applyPartitionResult = [&](PredID Parent) {
    if (Parent == FalsePredID) {
      setRegPred(TrueReg, FalsePredID, TRI, RegToPred);
      setRegPred(FalseReg, FalsePredID, TRI, RegToPred);
      return;
    }
    if (Info.IsConstTrue) {
      setRegPred(TrueReg, Parent, TRI, RegToPred);
      setRegPred(FalseReg, FalsePredID, TRI, RegToPred);
      return;
    }
    if (Info.IsConstFalse) {
      setRegPred(TrueReg, FalsePredID, TRI, RegToPred);
      setRegPred(FalseReg, Parent, TRI, RegToPred);
      return;
    }
    auto [ChildT, ChildF] = createPartition(Parent);
    setRegPred(TrueReg, ChildT, TRI, RegToPred);
    setRegPred(FalseReg, ChildF, TRI, RegToPred);
  };

  switch (Info.Kind) {
  case Kind::None:
    return;

  case Kind::Unconditional:
    applyPartitionResult(QP);
    return;

  case Kind::Normal: {
    if (QP == FalsePredID)
      return;
    if (QP == TruePredID) {
      applyPartitionResult(TruePredID);
      return;
    }
    // If every valid destination is currently known always-false, a normal
    // conditional compare behaves identically to an unconditional partition.
    PredID OldT = getRegPredOrUnknown(TrueReg, RegToPred);
    PredID OldF = getRegPredOrUnknown(FalseReg, RegToPred);
    bool TrueIsFalse = !TrueReg.isValid() || OldT == FalsePredID;
    bool FalseIsFalse = !FalseReg.isValid() || OldF == FalsePredID;
    if (TrueIsFalse && FalseIsFalse) {
      applyPartitionResult(QP);
      return;
    }
    // Otherwise merge conservatively with each destination's prior domain:
    // p_new = (qp & c) | (!qp & p_old).
    // Note: when p_old == qp (self-redefining normal compare), p_new = qp & c,
    // which is a strict subset of qp (never exact qp unless c is const true).
    auto computeNormalDest = [&](PredID Old, bool ConstTrue,
                                 bool ConstFalse) -> PredID {
      if (Old == FalsePredID || Old == QP)
        return ConstTrue ? QP : (ConstFalse ? FalsePredID : createSubsetNode(QP));
      if (Old == InvalidPredID)
        return InvalidPredID;
      if (ConstFalse)
        return createSubsetNode(Old);
      return createUnionOverApprox(QP, Old);
    };
    if (TrueReg.isValid())
      assignOrInvalidate(TrueReg,
                         computeNormalDest(OldT, Info.IsConstTrue,
                                           Info.IsConstFalse));
    if (FalseReg.isValid())
      assignOrInvalidate(FalseReg,
                         computeNormalDest(OldF, Info.IsConstFalse,
                                           Info.IsConstTrue));
    return;
  }

  case Kind::ParallelAnd: {
    // p_new = p_old & (!qp | c) => p_old.
    if (QP == FalsePredID || Info.IsConstTrue)
      return;
    auto updateAnd = [&](Register Dest) {
      if (!Dest.isValid())
        return;
      PredID Old = getRegPredOrUnknown(Dest, RegToPred);
      if (Old == FalsePredID)
        return;
      if (Info.IsConstFalse && QP == TruePredID) {
        setRegPred(Dest, FalsePredID, TRI, RegToPred);
        return;
      }
      if (Old == InvalidPredID) {
        invalidateReg(Dest, TRI, RegToPred);
        return;
      }
      setRegPred(Dest, createSubsetNode(Old), TRI, RegToPred);
    };
    updateAnd(TrueReg);
    updateAnd(FalseReg);
    return;
  }

  case Kind::ParallelOr: {
    // p_new = p_old | (qp & c).
    if (QP == FalsePredID || Info.IsConstFalse)
      return;
    auto updateOr = [&](Register Dest) {
      if (!Dest.isValid())
        return;
      PredID Old = getRegPredOrUnknown(Dest, RegToPred);
      PredID NewID;
      if (Old == FalsePredID)
        NewID = Info.IsConstTrue ? QP : createSubsetNode(QP);
      else
        NewID = createUnionOverApprox(Old, QP);
      assignOrInvalidate(Dest, NewID);
    };
    updateOr(TrueReg);
    updateOr(FalseReg);
    return;
  }

  case Kind::ParallelOrAndCm: {
    // TrueReg_new  = TrueReg_old  | (qp & c)
    // FalseReg_new = FalseReg_old & !(qp & c)
    if (QP == FalsePredID || Info.IsConstFalse)
      return;

    PredID OldT = getRegPredOrUnknown(TrueReg, RegToPred);
    PredID OldF = getRegPredOrUnknown(FalseReg, RegToPred);

    if (TrueReg.isValid() && FalseReg.isValid() && OldT != InvalidPredID &&
        OldF != InvalidPredID && OldF != FalsePredID &&
        isDisjoint(OldT, OldF)) {
      // Disjointness is preserved across `.or.andcm`: whenever TrueReg is set
      // to 1, FalseReg is simultaneously cleared to 0.
      if (isPartition(QP, OldT, OldF) && NextBit < MaxPartitionBits) {
        uint8_t Bit = static_cast<uint8_t>(NextBit++);
        uint64_t Mask = 1ULL << Bit;

        const PredNode QNode = Nodes[QP];
        const PredNode OldFNode = Nodes[OldF];

        PredNode NewTNode;
        NewTNode.TrueBits = QNode.TrueBits | Mask;
        NewTNode.FalseBits = QNode.FalseBits;
        NewTNode.PartitionParent = QP;
        NewTNode.PartitionBit = Bit;
        NewTNode.IsExact = QNode.IsExact;

        PredNode NewFNode;
        NewFNode.TrueBits = OldFNode.TrueBits;
        NewFNode.FalseBits = OldFNode.FalseBits | Mask;
        NewFNode.PartitionParent = QP;
        NewFNode.PartitionBit = Bit;
        NewFNode.IsExact = QNode.IsExact && OldFNode.IsExact;

        PredID NewT = addNode(NewTNode);
        PredID NewF = addNode(NewFNode);
        if (QP == TruePredID) {
          Nodes[NewT].ComplementID = NewF;
          Nodes[NewF].ComplementID = NewT;
        }
        setRegPred(TrueReg, NewT, TRI, RegToPred);
        setRegPred(FalseReg, NewF, TRI, RegToPred);
        return;
      }

      if (NextBit < MaxPartitionBits) {
        uint8_t Bit = static_cast<uint8_t>(NextBit++);
        uint64_t Mask = 1ULL << Bit;

        PredID UnionBase =
            (OldT == FalsePredID) ? QP : createUnionOverApprox(OldT, QP);
        const PredNode BaseT =
            UnionBase != InvalidPredID ? Nodes[UnionBase] : PredNode();
        const PredNode BaseF = Nodes[OldF];

        PredNode NewTNode;
        NewTNode.TrueBits = BaseT.TrueBits | Mask;
        NewTNode.FalseBits = BaseT.FalseBits;
        NewTNode.IsExact = false;

        PredNode NewFNode;
        NewFNode.TrueBits = BaseF.TrueBits;
        NewFNode.FalseBits = BaseF.FalseBits | Mask;
        NewFNode.IsExact = false;

        PredID NewT = addNode(NewTNode);
        PredID NewF = addNode(NewFNode);
        setRegPred(TrueReg, NewT, TRI, RegToPred);
        setRegPred(FalseReg, NewF, TRI, RegToPred);
        return;
      }
    }

    // General / overflow fallback: TrueReg behaves as ParallelOr, FalseReg as
    // ParallelAnd.
    if (TrueReg.isValid()) {
      PredID NewT = (OldT == FalsePredID)
                        ? (Info.IsConstTrue ? QP : createSubsetNode(QP))
                        : createUnionOverApprox(OldT, QP);
      assignOrInvalidate(TrueReg, NewT);
    }
    if (FalseReg.isValid() && OldF != FalsePredID) {
      if (Info.IsConstTrue && QP == TruePredID)
        setRegPred(FalseReg, FalsePredID, TRI, RegToPred);
      else if (OldF == InvalidPredID)
        invalidateReg(FalseReg, TRI, RegToPred);
      else
        setRegPred(FalseReg, createSubsetNode(OldF), TRI, RegToPred);
    }
    return;
  }
  }
}

void MachinePredicateGraph::processInstruction(const MachineInstr &MI,
                                               const TargetInstrInfo &TII,
                                               const TargetRegisterInfo &TRI,
                                               RegPredMap &RegToPred) {
  if (MI.isDebugInstr())
    return;

  // Record the instruction's effective execution predicate. Instructions with
  // unconditional predicate writes (such as cmp.unc) write 0 even when their
  // qualifying predicate is false, so their execution predicate remains
  // TruePredID (never treated as disjoint from other instructions).
  bool IsInverted = false;
  Register QReg = TII.extractPredicate(MI, IsInverted);
  PredID QPred = resolveQualPred(QReg, IsInverted, RegToPred);
  if (QPred != TruePredID && !TII.isUncondPredicateDef(MI))
    InstPred[&MI] = QPred;

  // Handle predicate-defining compare/test instructions.
  TargetInstrInfo::PredicateDefInfo CmpInfo = TII.analyzeComparePredicate(MI);
  if (CmpInfo.Kind != TargetInstrInfo::PredicateDefKind::None) {
    processCompare(MI, TII, TRI, RegToPred);
    // Invalidate any extra non-compare destination defs on MI (e.g., frcpa f1).
    for (const MachineOperand &MO : MI.defs()) {
      if (!MO.isReg())
        continue;
      Register R = MO.getReg();
      if (R != CmpInfo.TruePred && R != CmpInfo.FalsePred)
        invalidateReg(R, TRI, RegToPred);
    }
    return;
  }

  // Propagate predicate domains across unpredicated full register copies.
  if (MI.isCopy() && QPred == TruePredID && MI.getNumOperands() >= 2 &&
      MI.getOperand(0).isReg() && MI.getOperand(1).isReg() &&
      !MI.getOperand(0).getSubReg() && !MI.getOperand(1).getSubReg()) {
    Register Dst = MI.getOperand(0).getReg();
    Register Src = MI.getOperand(1).getReg();
    if (!MI.getOperand(1).isUndef()) {
      if (auto It = RegToPred.find(Src); It != RegToPred.end()) {
        PredID SrcID = It->second;
        setRegPred(Dst, SrcID, TRI, RegToPred);
      } else {
        invalidateReg(Dst, TRI, RegToPred);
      }
    } else {
      invalidateReg(Dst, TRI, RegToPred);
    }
    // Also invalidate any extra implicit-def operands attached to the COPY.
    for (unsigned I = 2, E = MI.getNumOperands(); I < E; ++I) {
      const MachineOperand &MO = MI.getOperand(I);
      if (MO.isReg() && MO.isDef())
        invalidateReg(MO.getReg(), TRI, RegToPred);
    }
    return;
  }

  // Whole-predicate barriers / inline asm / unmodeled side effects conservatively
  // invalidate all tracked physical predicate registers.
  if (TII.isPredicateBarrier(MI))
    invalidateAllPhysRegs(RegToPred);

  // Process explicit/implicit defs and call regmasks.
  bool SawRegMask = false;
  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isReg() && MO.isDef()) {
      invalidateReg(MO.getReg(), TRI, RegToPred);
    } else if (MO.isRegMask()) {
      SawRegMask = true;
      SmallVector<Register, 8> Clobbered;
      for (const auto &[TrackedReg, _] : RegToPred) {
        if (TrackedReg.isPhysical() && MO.clobbersPhysReg(TrackedReg))
          Clobbered.push_back(TrackedReg);
      }
      for (Register R : Clobbered)
        RegToPred.erase(R);
    }
  }

  // Calls without a regmask conservatively clobber all physical predicates.
  if (MI.isCall() && !SawRegMask)
    invalidateAllPhysRegs(RegToPred);
}

void MachinePredicateGraph::build(const MachineBasicBlock &MBB,
                                  const TargetInstrInfo &TII,
                                  const TargetRegisterInfo &TRI) {
  clear();
  RegPredMap RegToPred;
  for (const MachineInstr &MI : MBB)
    processInstruction(MI, TII, TRI, RegToPred);
}

void MachinePredicateGraph::buildRegion(
    ArrayRef<const MachineBasicBlock *> RegionBBs, const TargetInstrInfo &TII,
    const TargetRegisterInfo &TRI) {
  clear();
  if (RegionBBs.empty())
    return;

  SmallPtrSet<const MachineBasicBlock *, 32> InRegion(RegionBBs.begin(),
                                                      RegionBBs.end());
  DenseMap<const MachineBasicBlock *, RegPredMap> OutStates;

  for (const MachineBasicBlock *MBB : RegionBBs) {
    RegPredMap CurState;

    // Collect in-region predecessors; any external entry or unvisited backedge
    // forces a conservative empty initial state.
    SmallVector<const RegPredMap *, 4> PredStates;
    bool AllPredsReady = !MBB->pred_empty();
    for (const MachineBasicBlock *Pred : MBB->predecessors()) {
      auto It = OutStates.find(Pred);
      if (!InRegion.count(Pred) || It == OutStates.end()) {
        AllPredsReady = false;
        break;
      }
      PredStates.push_back(&It->second);
    }

    if (AllPredsReady && PredStates.size() == 1) {
      CurState = *PredStates[0];
    } else if (AllPredsReady && PredStates.size() > 1) {
      const RegPredMap &First = *PredStates[0];
      for (const auto &[Reg, FirstID] : First) {
        PredID MergedID = FirstID;
        bool PresentInAll = true;
        for (unsigned I = 1; I < PredStates.size(); ++I) {
          auto It = PredStates[I]->find(Reg);
          if (It == PredStates[I]->end()) {
            PresentInAll = false;
            break;
          }
          if (It->second != MergedID)
            MergedID = createJoinOverApprox(MergedID, It->second);
        }
        if (PresentInAll && MergedID != InvalidPredID)
          CurState[Reg] = MergedID;
      }
    }

    for (const MachineInstr &MI : *MBB)
      processInstruction(MI, TII, TRI, CurState);

    OutStates[MBB] = std::move(CurState);
  }
}

void MachinePredicateGraph::print(raw_ostream &OS) const {
  OS << "MachinePredicateGraph (" << Nodes.size() << " nodes, " << NextBit
     << "/" << MaxPartitionBits << " partition bits):\n";
  for (unsigned I = 0; I < Nodes.size(); ++I) {
    const PredNode &N = Nodes[I];
    OS << "  P" << I << ": T=" << format_hex(N.TrueBits, 18)
       << " F=" << format_hex(N.FalseBits, 18)
       << (N.IsExact ? " [exact]" : " [approx]");
    if (N.PartitionParent != InvalidPredID)
      OS << " part(P" << N.PartitionParent << ", bit=" << (unsigned)N.PartitionBit
         << ")";
    if (N.ComplementID != InvalidPredID)
      OS << " comp=P" << N.ComplementID;
    OS << "\n";
  }
}

#if !defined(NDEBUG) || defined(LLVM_ENABLE_DUMP)
LLVM_DUMP_METHOD void MachinePredicateGraph::dump() const { print(dbgs()); }
#endif
