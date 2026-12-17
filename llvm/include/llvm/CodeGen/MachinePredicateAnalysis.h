//===- MachinePredicateAnalysis.h - Predicate Partition Graph ---*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
/// \file
/// Declares MachinePredicateGraph, a target-agnostic Predicate Partition Graph
/// (PPG) supporting O(1) bitmask queries for predicate disjointness,
/// implication, and binary partition completeness across predicated and VLIW /
/// EPIC targets.
///
/// Theoretical foundation: R. Johnson and M. Schlansker, "Analysis Techniques
/// for Predicated Code," Proc. MICRO-29, 1996.
///
/// Representation:
/// Every predicate domain node carries a pair of 64-bit literal bitmasks
/// `(TrueBits, FalseBits)` representing a sound over-approximation (necessary
/// conjunction of binary partition outcomes):
///   - Bit b in TrueBits  => the predicate implies the True side of split b.
///   - Bit b in FalseBits => the predicate implies the False side of split b.
/// Independent compares under the same qualifying predicate allocate distinct
/// partition bits, so sibling splits are never falsely treated as disjoint.
/// When a block or region exceeds 64 binary partition splits, excess nodes fall
/// back conservatively to their parent's masks with `IsExact = false`, so
/// `isDisjoint()`, `implies()`, and `isPartition()` can only return false
/// negatives and never false positives.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CODEGEN_MACHINEPREDICATEANALYSIS_H
#define LLVM_CODEGEN_MACHINEPREDICATEANALYSIS_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/Register.h"
#include "llvm/Support/Compiler.h"
#include <cstdint>

namespace llvm {

class MachineBasicBlock;
class MachineInstr;
class TargetInstrInfo;
class TargetRegisterInfo;
class raw_ostream;

/// Predicate Partition Graph for a MachineBasicBlock or acyclic region.
class LLVM_ABI MachinePredicateGraph {
public:
  using PredID = uint32_t;
  static constexpr PredID TruePredID = 0;
  static constexpr PredID FalsePredID = 1;
  static constexpr PredID InvalidPredID = ~0U;
  static constexpr unsigned MaxPartitionBits = 64;

private:
  static constexpr uint8_t InvalidPartitionBit = 0xFF;

  struct PredNode {
    uint64_t TrueBits = 0;
    uint64_t FalseBits = 0;
    PredID PartitionParent = InvalidPredID;
    PredID ComplementID = InvalidPredID;
    uint8_t PartitionBit = InvalidPartitionBit;
    bool IsExact = true;
  };

  using RegPredMap = DenseMap<Register, PredID>;

  SmallVector<PredNode, 32> Nodes;
  DenseMap<const MachineInstr *, PredID> InstPred;
  unsigned NextBit = 0;

  void initBaseNodes();
  PredID addNode(const PredNode &N);
  std::pair<PredID, PredID> createPartition(PredID Parent);
  PredID createSubsetNode(PredID Base);
  PredID createUnionOverApprox(PredID A, PredID B);
  PredID createJoinOverApprox(PredID A, PredID B);
  PredID getRegPredOrUnknown(Register Reg, const RegPredMap &RegToPred) const;
  PredID resolveQualPred(Register QReg, bool IsInverted, RegPredMap &RegToPred);
  void invalidateReg(Register Reg, const TargetRegisterInfo &TRI,
                     RegPredMap &RegToPred) const;
  void invalidateAllPhysRegs(RegPredMap &RegToPred) const;
  void setRegPred(Register Reg, PredID ID, const TargetRegisterInfo &TRI,
                  RegPredMap &RegToPred) const;
  void processCompare(const MachineInstr &MI, const TargetInstrInfo &TII,
                      const TargetRegisterInfo &TRI, RegPredMap &RegToPred);
  void processInstruction(const MachineInstr &MI, const TargetInstrInfo &TII,
                          const TargetRegisterInfo &TRI, RegPredMap &RegToPred);

public:
  MachinePredicateGraph() { initBaseNodes(); }

  /// Reset the graph to its empty initial state ({TruePredID, FalsePredID}).
  void clear();

  /// Return true if no non-trivial predicate state has been recorded.
  bool empty() const { return InstPred.empty() && Nodes.size() <= 2; }

  /// Number of predicate domain nodes currently allocated.
  unsigned getNumNodes() const { return Nodes.size(); }

  /// Number of binary partition bits allocated (at most MaxPartitionBits).
  unsigned getNumPartitionBitsUsed() const { return NextBit; }

  /// Build the Predicate Partition Graph for a single MachineBasicBlock in
  /// O(|MBB|) forward instruction order.
  void build(const MachineBasicBlock &MBB, const TargetInstrInfo &TII,
             const TargetRegisterInfo &TRI);

  /// Build the Predicate Partition Graph for an acyclic region of basic blocks
  /// ordered topologically. Predecessor predicate states are joined
  /// conservatively at merge points and reset on external/backedge entries.
  void buildRegion(ArrayRef<const MachineBasicBlock *> RegionBBs,
                   const TargetInstrInfo &TII, const TargetRegisterInfo &TRI);

  /// Return the execution predicate ID of \p MI (TruePredID if unpredicated or
  /// not tracked). Instructions with unconditional predicate writes (e.g.
  /// cmp.unc) map to TruePredID because they modify destinations even when
  /// their qualifying predicate is false.
  PredID getInstPredicate(const MachineInstr &MI) const {
    return InstPred.lookup(&MI);
  }

  /// O(1): Return true iff P1 and P2 can never both be true simultaneously.
  bool isDisjoint(PredID P1, PredID P2) const {
    if (P1 >= Nodes.size() || P2 >= Nodes.size())
      return false;
    if (P1 == FalsePredID || P2 == FalsePredID)
      return true;
    const PredNode &N1 = Nodes[P1];
    const PredNode &N2 = Nodes[P2];
    return ((N1.TrueBits & N2.FalseBits) | (N1.FalseBits & N2.TrueBits)) != 0;
  }

  /// O(1): Return true iff whenever P1 holds, P2 is guaranteed to hold
  /// (P1 => P2).
  bool implies(PredID P1, PredID P2) const {
    if (P1 >= Nodes.size() || P2 >= Nodes.size())
      return false;
    if (P1 == P2 || P2 == TruePredID || P1 == FalsePredID)
      return true;
    if (P2 == FalsePredID)
      return false;
    const PredNode &N1 = Nodes[P1];
    const PredNode &N2 = Nodes[P2];
    if (!N2.IsExact)
      return false;
    return (N1.TrueBits & N2.TrueBits) == N2.TrueBits &&
           (N1.FalseBits & N2.FalseBits) == N2.FalseBits;
  }

  /// O(1): Return true iff {P1, P2} is an exact disjoint partition of P.
  /// Note: on architectures with deferred speculative exception tokens (e.g.,
  /// IA-64 NaT / NaTVal), comparing a NaT input sets both outputs to 0;
  /// isDisjoint() remains unconditionally sound, whereas partition completeness
  /// assumes non-NaT compare inputs.
  bool isPartition(PredID P, PredID P1, PredID P2) const {
    if (P >= Nodes.size() || P1 >= Nodes.size() || P2 >= Nodes.size())
      return false;
    if (P == FalsePredID)
      return P1 == FalsePredID && P2 == FalsePredID;
    if ((P1 == P && P2 == FalsePredID) || (P2 == P && P1 == FalsePredID))
      return true;
    if (P1 == P2 || !isDisjoint(P1, P2))
      return false;
    const PredNode &N1 = Nodes[P1];
    const PredNode &N2 = Nodes[P2];
    return N1.PartitionParent == P && N2.PartitionParent == P &&
           N1.PartitionBit != InvalidPartitionBit &&
           N1.PartitionBit == N2.PartitionBit;
  }

  /// O(1): Return true iff \p A and \p B execute under provably disjoint
  /// predicates.
  bool areInstsDisjoint(const MachineInstr &A, const MachineInstr &B) const {
    return isDisjoint(getInstPredicate(A), getInstPredicate(B));
  }

  /// O(1): Return true iff execution of \p A implies execution of \p B.
  bool instImplies(const MachineInstr &A, const MachineInstr &B) const {
    return implies(getInstPredicate(A), getInstPredicate(B));
  }

  void print(raw_ostream &OS) const;
  LLVM_DUMP_METHOD void dump() const;
};

} // end namespace llvm

#endif // LLVM_CODEGEN_MACHINEPREDICATEANALYSIS_H
