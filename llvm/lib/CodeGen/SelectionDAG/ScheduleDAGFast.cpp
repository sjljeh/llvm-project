//===----- ScheduleDAGFast.cpp - Fast poor list scheduler -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This implements a fast scheduler.
//
//===----------------------------------------------------------------------===//

#include "InstrEmitter.h"
#include "SDNodeDbgValue.h"
#include "ScheduleDAGSDNodes.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/SchedulerRegistry.h"
#include "llvm/CodeGen/SelectionDAGISel.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/raw_ostream.h"
using namespace llvm;

#define DEBUG_TYPE "pre-RA-sched"

STATISTIC(NumUnfolds,    "Number of nodes unfolded");
STATISTIC(NumDups,       "Number of duplicated nodes");
STATISTIC(NumPRCopies,   "Number of physical copies");

static RegisterScheduler
  fastDAGScheduler("fast", "Fast suboptimal list scheduling",
                   createFastDAGScheduler);
static RegisterScheduler
  linearizeDAGScheduler("linearize", "Linearize DAG, no scheduling",
                        createDAGLinearizer);


namespace {
  /// FastPriorityQueue - A degenerate priority queue that considers
  /// all nodes to have the same priority.
  ///
  struct FastPriorityQueue {
    SmallVector<SUnit *, 16> Queue;

    bool empty() const { return Queue.empty(); }

    void push(SUnit *U) {
      Queue.push_back(U);
    }

    SUnit *pop() {
      if (empty()) return nullptr;
      return Queue.pop_back_val();
    }
  };

//===----------------------------------------------------------------------===//
/// ScheduleDAGFast - The actual "fast" list scheduler implementation.
///
class ScheduleDAGFast : public ScheduleDAGSDNodes {
private:
  /// AvailableQueue - The priority queue to use for the available SUnits.
  FastPriorityQueue AvailableQueue;

  /// LiveRegDefs - A set of physical registers and their definition
  /// that are "live". These nodes must be scheduled before any other nodes that
  /// modifies the registers can be scheduled.
  unsigned NumLiveRegs = 0u;
  std::vector<SUnit*> LiveRegDefs;
  std::vector<unsigned> LiveRegCycles;

public:
  ScheduleDAGFast(MachineFunction &mf)
    : ScheduleDAGSDNodes(mf) {}

  void Schedule() override;

  /// AddPred - adds a predecessor edge to SUnit SU.
  void AddPred(SUnit *SU, const SDep &D) { SU->addPred(D); }

  /// RemovePred - removes a predecessor edge from SUnit SU.
  void RemovePred(SUnit *SU, const SDep &D) { SU->removePred(D); }

private:
  void ReleasePred(SUnit *SU, SDep *PredEdge);
  void ReleasePredecessors(SUnit *SU, unsigned CurCycle);
  void ScheduleNodeBottomUp(SUnit*, unsigned);
  SUnit *CopyAndMoveSuccessors(SUnit*);
  void InsertCopiesAndMoveSuccs(SUnit*, unsigned,
                                const TargetRegisterClass*,
                                const TargetRegisterClass*,
                                SmallVectorImpl<SUnit*>&);
  bool DelayForLiveRegsBottomUp(SUnit*, SmallVectorImpl<unsigned>&);
  void ListScheduleBottomUp();

  /// forceUnitLatencies - The fast scheduler doesn't care about real latencies.
  bool forceUnitLatencies() const override { return true; }
};
}  // end anonymous namespace


/// Schedule - Schedule the DAG using list scheduling.
void ScheduleDAGFast::Schedule() {
  LLVM_DEBUG(dbgs() << "********** List Scheduling **********\n");

  NumLiveRegs = 0;
  LiveRegDefs.assign(TRI->getNumRegs(), nullptr);
  LiveRegCycles.assign(TRI->getNumRegs(), 0);

  // Build the scheduling graph.
  BuildSchedGraph();

  LLVM_DEBUG(dump());

  // Execute the actual scheduling loop.
  ListScheduleBottomUp();
}

//===----------------------------------------------------------------------===//
//  Bottom-Up Scheduling
//===----------------------------------------------------------------------===//

/// ReleasePred - Decrement the NumSuccsLeft count of a predecessor. Add it to
/// the AvailableQueue if the count reaches zero. Also update its cycle bound.
void ScheduleDAGFast::ReleasePred(SUnit *SU, SDep *PredEdge) {
  SUnit *PredSU = PredEdge->getSUnit();

#ifndef NDEBUG
  if (PredSU->NumSuccsLeft == 0) {
    dbgs() << "*** Scheduling failed! ***\n";
    dumpNode(*PredSU);
    dbgs() << " has been released too many times!\n";
    llvm_unreachable(nullptr);
  }
#endif
  --PredSU->NumSuccsLeft;

  // If all the node's successors are scheduled, this node is ready
  // to be scheduled. Ignore the special EntrySU node.
  if (PredSU->NumSuccsLeft == 0 && PredSU != &EntrySU) {
    PredSU->isAvailable = true;
    AvailableQueue.push(PredSU);
  }
}

void ScheduleDAGFast::ReleasePredecessors(SUnit *SU, unsigned CurCycle) {
  // Bottom up: release predecessors
  for (SDep &Pred : SU->Preds) {
    ReleasePred(SU, &Pred);
    if (Pred.isAssignedRegDep()) {
      // This is a physical register dependency and it's impossible or
      // expensive to copy the register. Make sure nothing that can
      // clobber the register is scheduled between the predecessor and
      // this node.
      if (!LiveRegDefs[Pred.getReg()]) {
        ++NumLiveRegs;
        LiveRegDefs[Pred.getReg()] = Pred.getSUnit();
        LiveRegCycles[Pred.getReg()] = CurCycle;
      }
    }
  }
}

/// ScheduleNodeBottomUp - Add the node to the schedule. Decrement the pending
/// count of its predecessors. If a predecessor pending count is zero, add it to
/// the Available queue.
void ScheduleDAGFast::ScheduleNodeBottomUp(SUnit *SU, unsigned CurCycle) {
  LLVM_DEBUG(dbgs() << "*** Scheduling [" << CurCycle << "]: ");
  LLVM_DEBUG(dumpNode(*SU));

  assert(CurCycle >= SU->getHeight() && "Node scheduled below its height!");
  SU->setHeightToAtLeast(CurCycle);
  Sequence.push_back(SU);

  ReleasePredecessors(SU, CurCycle);

  // Release all the implicit physical register defs that are live.
  for (SDep &Succ : SU->Succs) {
    if (Succ.isAssignedRegDep()) {
      if (LiveRegCycles[Succ.getReg()] == Succ.getSUnit()->getHeight()) {
        assert(NumLiveRegs > 0 && "NumLiveRegs is already zero!");
        assert(LiveRegDefs[Succ.getReg()] == SU &&
               "Physical register dependency violated?");
        --NumLiveRegs;
        LiveRegDefs[Succ.getReg()] = nullptr;
        LiveRegCycles[Succ.getReg()] = 0;
      }
    }
  }

  SU->isScheduled = true;
}

/// CopyAndMoveSuccessors - Clone the specified node and move its scheduled
/// successors to the newly created node.
SUnit *ScheduleDAGFast::CopyAndMoveSuccessors(SUnit *SU) {
  if (SU->getNode()->getGluedNode())
    return nullptr;

  SDNode *N = SU->getNode();
  if (!N)
    return nullptr;

  SUnit *NewSU;
  bool TryUnfold = false;
  for (unsigned i = 0, e = N->getNumValues(); i != e; ++i) {
    MVT VT = N->getSimpleValueType(i);
    if (VT == MVT::Glue)
      return nullptr;
    else if (VT == MVT::Other)
      TryUnfold = true;
  }
  for (const SDValue &Op : N->op_values()) {
    MVT VT = Op.getNode()->getSimpleValueType(Op.getResNo());
    if (VT == MVT::Glue)
      return nullptr;
  }

  if (TryUnfold) {
    SmallVector<SDNode*, 2> NewNodes;
    if (!TII->unfoldMemoryOperand(*DAG, N, NewNodes))
      return nullptr;

    assert(NewNodes.size() == 2 && "Expected a load folding node!");

    N = NewNodes[1];
    SDNode *LoadNode = NewNodes[0];
    unsigned NumVals = N->getNumValues();
    unsigned OldNumVals = SU->getNode()->getNumValues();

    // Give up if LoadNode already exists, see ScheduleDAGRRList::TryUnfoldSU.
    if (LoadNode->getNodeId() != -1)
      return nullptr;
    assert(N->getNodeId() == -1 && "Node using a new load can't exist yet!");

    LLVM_DEBUG(dbgs() << "Unfolding " << *SU << "\n");

    for (unsigned i = 0; i != NumVals; ++i)
      DAG->ReplaceAllUsesOfValueWith(SDValue(SU->getNode(), i), SDValue(N, i));
    DAG->ReplaceAllUsesOfValueWith(SDValue(SU->getNode(), OldNumVals - 1),
                                   SDValue(LoadNode, 1));

    SUnit *NewSU = newSUnit(N);
    N->setNodeId(NewSU->NodeNum);

    const MCInstrDesc &MCID = TII->get(N->getMachineOpcode());
    for (unsigned i = 0; i != MCID.getNumOperands(); ++i) {
      if (MCID.getOperandConstraint(i, MCOI::TIED_TO) != -1) {
        NewSU->isTwoAddress = true;
        break;
      }
    }
    if (MCID.isCommutable())
      NewSU->isCommutable = true;

    SUnit *LoadSU = newSUnit(LoadNode);
    LoadNode->setNodeId(LoadSU->NodeNum);

    SDep ChainPred;
    SmallVector<SDep, 4> ChainSuccs;
    SmallVector<SDep, 4> LoadPreds;
    SmallVector<SDep, 4> NodePreds;
    SmallVector<SDep, 4> NodeSuccs;
    for (SDep &Pred : SU->Preds) {
      if (Pred.isCtrl())
        ChainPred = Pred;
      else if (Pred.getSUnit()->getNode() &&
               Pred.getSUnit()->getNode()->isOperandOf(LoadNode))
        LoadPreds.push_back(Pred);
      else
        NodePreds.push_back(Pred);
    }
    for (SDep &Succ : SU->Succs) {
      if (Succ.isCtrl())
        ChainSuccs.push_back(Succ);
      else
        NodeSuccs.push_back(Succ);
    }

    if (ChainPred.getSUnit()) {
      RemovePred(SU, ChainPred);
      AddPred(LoadSU, ChainPred);
    }
    for (const SDep &Pred : LoadPreds) {
      RemovePred(SU, Pred);
      AddPred(LoadSU, Pred);
    }
    for (const SDep &Pred : NodePreds) {
      RemovePred(SU, Pred);
      AddPred(NewSU, Pred);
    }
    for (SDep D : NodeSuccs) {
      SUnit *SuccDep = D.getSUnit();
      D.setSUnit(SU);
      RemovePred(SuccDep, D);
      D.setSUnit(NewSU);
      AddPred(SuccDep, D);
    }
    for (SDep D : ChainSuccs) {
      SUnit *SuccDep = D.getSUnit();
      D.setSUnit(SU);
      RemovePred(SuccDep, D);
      D.setSUnit(LoadSU);
      AddPred(SuccDep, D);
    }
    SDep D(LoadSU, SDep::Barrier);
    D.setLatency(LoadSU->Latency);
    AddPred(NewSU, D);

    ++NumUnfolds;

    if (NewSU->NumSuccsLeft == 0) {
      NewSU->isAvailable = true;
      return NewSU;
    }
    SU = NewSU;
  }

  LLVM_DEBUG(dbgs() << "Duplicating " << *SU << "\n");
  NewSU = Clone(SU);

  // New SUnit has the exact same predecessors.
  for (SDep &Pred : SU->Preds)
    if (!Pred.isArtificial())
      AddPred(NewSU, Pred);

  // Only copy scheduled successors. Cut them from old node's successor
  // list and move them over.
  SmallVector<std::pair<SUnit *, SDep>, 4> DelDeps;
  for (SDep &Succ : SU->Succs) {
    if (Succ.isArtificial())
      continue;
    SUnit *SuccSU = Succ.getSUnit();
    if (SuccSU->isScheduled) {
      SDep D = Succ;
      D.setSUnit(NewSU);
      AddPred(SuccSU, D);
      D.setSUnit(SU);
      DelDeps.push_back(std::make_pair(SuccSU, D));
    }
  }
  for (const auto &[Del, Dep] : DelDeps)
    RemovePred(Del, Dep);

  ++NumDups;
  return NewSU;
}

/// InsertCopiesAndMoveSuccs - Insert register copies and move all
/// scheduled successors of the given SUnit to the last copy.
void ScheduleDAGFast::InsertCopiesAndMoveSuccs(SUnit *SU, unsigned Reg,
                                              const TargetRegisterClass *DestRC,
                                              const TargetRegisterClass *SrcRC,
                                              SmallVectorImpl<SUnit*> &Copies) {
  SUnit *CopyFromSU = newSUnit(static_cast<SDNode *>(nullptr));
  CopyFromSU->CopySrcRC = SrcRC;
  CopyFromSU->CopyDstRC = DestRC;

  SUnit *CopyToSU = newSUnit(static_cast<SDNode *>(nullptr));
  CopyToSU->CopySrcRC = DestRC;
  CopyToSU->CopyDstRC = SrcRC;

  // Only copy scheduled successors. Cut them from old node's successor
  // list and move them over.
  SmallVector<std::pair<SUnit *, SDep>, 4> DelDeps;
  for (SDep &Succ : SU->Succs) {
    if (Succ.isArtificial())
      continue;
    SUnit *SuccSU = Succ.getSUnit();
    if (SuccSU->isScheduled) {
      SDep D = Succ;
      D.setSUnit(CopyToSU);
      AddPred(SuccSU, D);
      DelDeps.push_back(std::make_pair(SuccSU, Succ));
    }
  }
  for (const auto &[Del, Dep] : DelDeps)
    RemovePred(Del, Dep);
  SDep FromDep(SU, SDep::Data, Reg);
  FromDep.setLatency(SU->Latency);
  AddPred(CopyFromSU, FromDep);
  SDep ToDep(CopyFromSU, SDep::Data, 0);
  ToDep.setLatency(CopyFromSU->Latency);
  AddPred(CopyToSU, ToDep);

  Copies.push_back(CopyFromSU);
  Copies.push_back(CopyToSU);

  ++NumPRCopies;
}

/// CheckForLiveRegDef - Return true and update live register vector if the
/// specified register def of the specified SUnit clobbers any "live" registers.
static bool CheckForLiveRegDef(SUnit *SU, MCRegister Reg,
                               std::vector<SUnit *> &LiveRegDefs,
                               SmallSet<unsigned, 4> &RegAdded,
                               SmallVectorImpl<unsigned> &LRegs,
                               const TargetRegisterInfo *TRI,
                               const SDNode *Node = nullptr) {
  bool Added = false;
  for (MCRegAliasIterator AI(Reg, TRI, true); AI.isValid(); ++AI) {
    // Check if Ref is live.
    if (!LiveRegDefs[*AI])
      continue;

    // Allow multiple uses of the same def.
    if (LiveRegDefs[*AI] == SU)
      continue;

    // Allow multiple uses of same def
    if (Node && LiveRegDefs[*AI]->getNode() == Node)
      continue;

    // Add Reg to the set of interfering live regs.
    if (RegAdded.insert(*AI).second) {
      LRegs.push_back(*AI);
      Added = true;
    }
  }
  return Added;
}

/// DelayForLiveRegsBottomUp - Returns true if it is necessary to delay
/// scheduling of the given node to satisfy live physical register dependencies.
/// If the specific node is the last one that's available to schedule, do
/// whatever is necessary (i.e. backtracking or cloning) to make it possible.
bool ScheduleDAGFast::DelayForLiveRegsBottomUp(SUnit *SU,
                                              SmallVectorImpl<unsigned> &LRegs){
  if (NumLiveRegs == 0)
    return false;

  SmallSet<unsigned, 4> RegAdded;
  // If this node would clobber any "live" register, then it's not ready.
  for (SDep &Pred : SU->Preds) {
    if (Pred.isAssignedRegDep()) {
      CheckForLiveRegDef(Pred.getSUnit(), Pred.getReg(), LiveRegDefs,
                         RegAdded, LRegs, TRI);
    }
  }

  for (SDNode *Node = SU->getNode(); Node; Node = Node->getGluedNode()) {
    if (Node->getOpcode() == ISD::INLINEASM ||
        Node->getOpcode() == ISD::INLINEASM_BR) {
      // Inline asm can clobber physical defs.
      unsigned NumOps = Node->getNumOperands();
      if (Node->getOperand(NumOps-1).getValueType() == MVT::Glue)
        --NumOps;  // Ignore the glue operand.

      for (unsigned i = InlineAsm::Op_FirstOperand; i != NumOps;) {
        unsigned Flags = Node->getConstantOperandVal(i);
        const InlineAsm::Flag F(Flags);
        unsigned NumVals = F.getNumOperandRegisters();

        ++i; // Skip the ID value.
        if (F.isRegDefKind() || F.isRegDefEarlyClobberKind() ||
            F.isClobberKind()) {
          // Check for def of register or earlyclobber register.
          for (; NumVals; --NumVals, ++i) {
            Register Reg = cast<RegisterSDNode>(Node->getOperand(i))->getReg();
            if (Reg.isPhysical())
              CheckForLiveRegDef(SU, Reg, LiveRegDefs, RegAdded, LRegs, TRI);
          }
        } else
          i += NumVals;
      }
      continue;
    }

    if (Node->getOpcode() == ISD::CopyToReg) {
      Register Reg = cast<RegisterSDNode>(Node->getOperand(1))->getReg();
      if (Reg.isPhysical()) {
        SDNode *SrcNode = Node->getOperand(2).getNode();
        CheckForLiveRegDef(SU, Reg, LiveRegDefs, RegAdded, LRegs, TRI, SrcNode);
      }
    }

    if (!Node->isMachineOpcode())
      continue;
    const MCInstrDesc &MCID = TII->get(Node->getMachineOpcode());
    for (MCPhysReg Reg : MCID.implicit_defs())
      CheckForLiveRegDef(SU, Reg, LiveRegDefs, RegAdded, LRegs, TRI);
  }
  return !LRegs.empty();
}


/// ListScheduleBottomUp - The main loop of list scheduling for bottom-up
/// schedulers.
void ScheduleDAGFast::ListScheduleBottomUp() {
  unsigned CurCycle = 0;

  // Release any predecessors of the special Exit node.
  ReleasePredecessors(&ExitSU, CurCycle);

  // Add root to Available queue.
  if (!SUnits.empty()) {
    SUnit *RootSU = &SUnits[DAG->getRoot().getNode()->getNodeId()];
    assert(RootSU->Succs.empty() && "Graph root shouldn't have successors!");
    RootSU->isAvailable = true;
    AvailableQueue.push(RootSU);
  }

  // While Available queue is not empty, grab the node with the highest
  // priority. If it is not ready put it back.  Schedule the node.
  SmallVector<SUnit*, 4> NotReady;
  DenseMap<SUnit*, SmallVector<unsigned, 4> > LRegsMap;
  Sequence.reserve(SUnits.size());
  while (!AvailableQueue.empty()) {
    bool Delayed = false;
    LRegsMap.clear();
    SUnit *CurSU = AvailableQueue.pop();
    while (CurSU) {
      SmallVector<unsigned, 4> LRegs;
      if (!DelayForLiveRegsBottomUp(CurSU, LRegs))
        break;
      Delayed = true;
      LRegsMap.insert(std::make_pair(CurSU, LRegs));

      CurSU->isPending = true;  // This SU is not in AvailableQueue right now.
      NotReady.push_back(CurSU);
      CurSU = AvailableQueue.pop();
    }

    // All candidates are delayed due to live physical reg dependencies.
    // Try code duplication or inserting cross class copies
    // to resolve it.
    if (Delayed && !CurSU) {
      if (!CurSU) {
        // Try duplicating the nodes that produces these
        // "expensive to copy" values to break the dependency. In case even
        // that doesn't work, insert cross class copies.
        SUnit *TrySU = NotReady[0];
        SmallVectorImpl<unsigned> &LRegs = LRegsMap[TrySU];
        assert(LRegs.size() == 1 && "Can't handle this yet!");
        unsigned Reg = LRegs[0];
        SUnit *LRDef = LiveRegDefs[Reg];
        const TargetRegisterClass *RC = TRI->getMinimalPhysRegClass(Reg);
        const TargetRegisterClass *DestRC = TRI->getCrossCopyRegClass(RC);

        // If cross copy register class is the same as RC, then it must be
        // possible copy the value directly. Do not try duplicate the def.
        // If cross copy register class is not the same as RC, then it's
        // possible to copy the value but it require cross register class copies
        // and it is expensive.
        // If cross copy register class is null, then it's not possible to copy
        // the value at all.
        SUnit *NewDef = nullptr;
        if (DestRC != RC) {
          NewDef = CopyAndMoveSuccessors(LRDef);
          if (!DestRC && !NewDef)
            report_fatal_error("Can't handle live physical "
                               "register dependency!");
        }
        if (!NewDef) {
          // Issue copies, these can be expensive cross register class copies.
          SmallVector<SUnit*, 2> Copies;
          InsertCopiesAndMoveSuccs(LRDef, Reg, DestRC, RC, Copies);
          LLVM_DEBUG(dbgs() << "Adding an edge from " << *TrySU << " to "
                            << *Copies.front() << "\n");
          AddPred(TrySU, SDep(Copies.front(), SDep::Artificial));
          NewDef = Copies.back();
        }

        LLVM_DEBUG(dbgs() << "Adding an edge from " << *NewDef << " to "
                          << *TrySU << "\n");
        LiveRegDefs[Reg] = NewDef;
        AddPred(NewDef, SDep(TrySU, SDep::Artificial));
        TrySU->isAvailable = false;
        CurSU = NewDef;
      }

      if (!CurSU) {
        llvm_unreachable("Unable to resolve live physical register dependencies!");
      }
    }

    // Add the nodes that aren't ready back onto the available list.
    for (SUnit *SU : NotReady) {
      SU->isPending = false;
      // May no longer be available due to backtracking.
      if (SU->isAvailable)
        AvailableQueue.push(SU);
    }
    NotReady.clear();

    if (CurSU)
      ScheduleNodeBottomUp(CurSU, CurCycle);
    ++CurCycle;
  }

  // Reverse the order since it is bottom up.
  std::reverse(Sequence.begin(), Sequence.end());

#ifndef NDEBUG
  VerifyScheduledSequence(/*isBottomUp=*/true);
#endif
}


namespace {
//===----------------------------------------------------------------------===//
// ScheduleDAGLinearize - No scheduling scheduler, it simply linearize the
// DAG in topological order.
// IMPORTANT: this may not work for targets with phyreg dependency.
//
class ScheduleDAGLinearize : public ScheduleDAGSDNodes {
public:
  ScheduleDAGLinearize(MachineFunction &mf) : ScheduleDAGSDNodes(mf) {}

  void Schedule() override;

  MachineBasicBlock *
    EmitSchedule(MachineBasicBlock::iterator &InsertPos) override;

private:
  std::vector<SDNode*> Sequence;
  DenseMap<SDNode*, SDNode*> GluedMap;  // Cache glue to its user
};
} // end anonymous namespace

/// Find the lowered CALLSEQ_START matching a lowered CALLSEQ_END by walking
/// chain operands (including through TokenFactors) while tracking nested
/// CALLSEQ_START / CALLSEQ_END pairs. Returns nullptr if unpaired.
static SDNode *findCallSeqStart(SDNode *DestroyNode, unsigned FrameSetupOpc,
                                unsigned FrameDestroyOpc) {
  using KeyT = std::pair<SDNode *, unsigned>;
  using ValT = std::pair<SDNode *, unsigned>;
  DenseMap<KeyT, ValT> Memo;

  auto Search = [&](auto &Self, SDNode *N, unsigned NestLevel) -> ValT {
    unsigned CurMax = NestLevel;
    while (true) {
      if (N->getOpcode() == ISD::TokenFactor) {
        KeyT Key{N, NestLevel};
        if (auto It = Memo.find(Key); It != Memo.end())
          return {It->second.first, std::max(CurMax, It->second.second)};

        SDNode *Best = nullptr;
        unsigned BestMax = NestLevel;
        // Guard against cycles (should never happen in a DAG).
        Memo[Key] = {nullptr, 0};
        for (const SDValue &Op : N->op_values()) {
          auto [Cand, CandMax] = Self(Self, Op.getNode(), NestLevel);
          if (Cand && (!Best || CandMax > BestMax)) {
            Best = Cand;
            BestMax = CandMax;
          }
        }
        Memo[Key] = {Best, BestMax};
        return {Best, std::max(CurMax, BestMax)};
      }

      if (N->isMachineOpcode()) {
        unsigned MOpc = N->getMachineOpcode();
        if (MOpc == FrameDestroyOpc) {
          ++NestLevel;
          CurMax = std::max(CurMax, NestLevel);
        } else if (MOpc == FrameSetupOpc) {
          if (NestLevel == 0)
            return {nullptr, 0};
          --NestLevel;
          if (NestLevel == 0)
            return {N, CurMax};
        }
      }

      SDNode *Next = nullptr;
      for (const SDValue &Op : N->op_values()) {
        if (Op.getValueType() == MVT::Other) {
          Next = Op.getNode();
          break;
        }
      }
      if (!Next || Next->getOpcode() == ISD::EntryToken)
        return {nullptr, 0};
      N = Next;
    }
  };

  return Search(Search, DestroyNode, /*NestLevel=*/0).first;
}

/// findGluedUser - Find the representative use of a glue value by walking
/// the use chain.
static SDNode *findGluedUser(SDNode *N) {
  while (SDNode *Glued = N->getGluedUser())
    N = Glued;
  return N;
}

void ScheduleDAGLinearize::Schedule() {
  LLVM_DEBUG(dbgs() << "********** DAG Linearization **********\n");

  Sequence.clear();
  GluedMap.clear();

  const unsigned FrameSetupOpc = TII->getCallFrameSetupOpcode();
  const unsigned FrameDestroyOpc = TII->getCallFrameDestroyOpcode();
  SmallVector<SDNode *, 8> FrameDestroys;

  SmallVector<SDNode*, 8> Glues;
  unsigned DAGSize = 0;
  for (SDNode &Node : DAG->allnodes()) {
    SDNode *N = &Node;

    // Use node id to record degree.
    unsigned Degree = N->use_size();
    N->setNodeId(Degree);
    unsigned NumVals = N->getNumValues();
    if (NumVals && N->getValueType(NumVals-1) == MVT::Glue &&
        N->hasAnyUseOfValue(NumVals-1)) {
      SDNode *User = findGluedUser(N);
      if (User) {
        Glues.push_back(N);
        GluedMap.insert(std::make_pair(N, User));
      }
    }

    if (FrameSetupOpc != ~0u && FrameDestroyOpc != ~0u && N->isMachineOpcode() &&
        N->getMachineOpcode() == FrameDestroyOpc)
      FrameDestroys.push_back(N);

    if (N->isMachineOpcode() ||
        (N->getOpcode() != ISD::EntryToken && !isPassiveNode(N)))
      ++DAGSize;
  }

  for (SDNode *Glue : Glues) {
    SDNode *GUser = GluedMap[Glue];
    unsigned Degree = Glue->getNodeId();
    unsigned UDegree = GUser->getNodeId();

    // Glue user must be scheduled together with the glue operand. So other
    // users of the glue operand must be treated as its users.
    SDNode *ImmGUser = Glue->getGluedUser();
    for (const SDNode *U : Glue->users())
      if (U == ImmGUser)
        --Degree;
    GUser->setNodeId(UDegree + Degree);
    Glue->setNodeId(1);
  }

  Sequence.reserve(DAGSize);

  auto getRep = [&](SDNode *N) -> SDNode * {
    auto It = GluedMap.find(N);
    return It != GluedMap.end() ? It->second : N;
  };
  auto isSkippedNode = [](SDNode *N) {
    return !N->isMachineOpcode() &&
           (N->getOpcode() == ISD::EntryToken || isPassiveNode(N));
  };

  struct CallScope {
    SDNode *RepS;
    SDNode *RepD;
    SmallSetVector<SDNode *, 16> Interval;
  };
  SmallVector<CallScope, 8> Scopes;
  SmallPtrSet<SDNode *, 16> HasCallDestroy;
  DenseMap<SDNode *, unsigned> DestroyToScope;
  DenseMap<SDNode *, SmallVector<unsigned, 2>> SetupToScopes;
  DenseMap<SDNode *, SmallVector<SDNode *, 4>> ExtraPreds;

  // When 2+ call-frame destroys exist in the block, analyze paired
  // [CallFrameSetup .. CallFrameDestroy] scopes so unrelated calls are never
  // nested inside an open call frame.
  if (FrameDestroys.size() >= 2) {
    DenseMap<SDNode *, SmallVector<SDNode *, 4>> UnitPreds;
    DenseMap<SDNode *, SmallVector<SDNode *, 4>> UnitUsers;
    DenseMap<SDNode *, unsigned> Height;

    // Iterative post-order DFS over units reachable from Root to build the
    // unit adjacency lists and DAG heights (ignoring unreachable dead nodes).
    SDNode *RootUnit = getRep(DAG->getRoot().getNode());
    SmallPtrSet<SDNode *, 32> VisitedUnits;
    SmallVector<std::pair<SDNode *, bool>, 64> Stack;
    if (!isSkippedNode(RootUnit))
      Stack.emplace_back(RootUnit, false);
    while (!Stack.empty()) {
      auto [Unit, Expanded] = Stack.pop_back_val();
      if (Expanded) {
        unsigned H = 0;
        for (SDNode *Pred : UnitPreds[Unit])
          H = std::max(H, Height[Pred] + 1);
        Height[Unit] = H;
        continue;
      }
      // Mark visited on pop (not push) so every predecessor is guaranteed to
      // finish and populate Height[Pred] before (Unit, true) is popped.
      if (!VisitedUnits.insert(Unit).second)
        continue;
      Stack.emplace_back(Unit, true);

      auto &PredList = UnitPreds[Unit];
      SmallPtrSet<SDNode *, 8> SeenPreds;
      for (SDNode *Cur = Unit; Cur;) {
        if (isSkippedNode(Cur))
          break;
        unsigned NumOps = Cur->getNumOperands();
        SDNode *GluedOpN = nullptr;
        if (NumOps && Cur->getOperand(NumOps - 1).getValueType() == MVT::Glue)
          GluedOpN = Cur->getOperand(NumOps - 1).getNode();
        for (unsigned I = 0; I < NumOps; ++I) {
          const SDValue &Op = Cur->getOperand(I);
          if (I + 1 == NumOps && Op.getValueType() == MVT::Glue)
            continue;
          SDNode *OpN = Op.getNode();
          if (OpN == GluedOpN || isSkippedNode(OpN))
            continue;
          SDNode *PredUnit = getRep(OpN);
          if (PredUnit == Unit || isSkippedNode(PredUnit))
            continue;
          if (SeenPreds.insert(PredUnit).second) {
            PredList.push_back(PredUnit);
            UnitUsers[PredUnit].push_back(Unit);
            if (!VisitedUnits.count(PredUnit))
              Stack.emplace_back(PredUnit, false);
          }
        }
        Cur = GluedOpN;
      }
    }

    for (SDNode *D : FrameDestroys) {
      SDNode *RepD = getRep(D);
      if (!Height.count(RepD))
        continue;
      HasCallDestroy.insert(RepD);
      SDNode *S = findCallSeqStart(D, FrameSetupOpc, FrameDestroyOpc);
      if (!S)
        continue;
      SDNode *RepS = getRep(S);
      if (!Height.count(RepS) || RepS == RepD)
        continue;

      unsigned ScopeIdx = Scopes.size();
      Scopes.push_back({RepS, RepD, {}});
      DestroyToScope[D] = ScopeIdx;
      SetupToScopes[S].push_back(ScopeIdx);

      // Compute exact interval I(C) = { X | RepD ->* X and X ->* RepS } using
      // Height pruning so each call only explores nodes within [H(RepS)..H(RepD)].
      unsigned MaxH = Height[RepD];
      SmallPtrSet<SDNode *, 16> Fwd;
      SmallVector<SDNode *, 16> Work;
      Fwd.insert(RepS);
      Work.push_back(RepS);
      while (!Work.empty()) {
        SDNode *Cur = Work.pop_back_val();
        auto It = UnitUsers.find(Cur);
        if (It == UnitUsers.end())
          continue;
        for (SDNode *U : It->second) {
          if (Height[U] <= MaxH && Fwd.insert(U).second)
            Work.push_back(U);
        }
      }

      auto &Interval = Scopes.back().Interval;
      if (Fwd.count(RepD)) {
        Interval.insert(RepD);
        Work.push_back(RepD);
        while (!Work.empty()) {
          SDNode *Cur = Work.pop_back_val();
          auto It = UnitPreds.find(Cur);
          if (It == UnitPreds.end())
            continue;
          for (SDNode *P : It->second) {
            if (Fwd.count(P) && Interval.insert(P))
              Work.push_back(P);
          }
        }
      }
    }

    // For every external user U not in I(C) of an interior node X in
    // I(C) \ {RepD} (e.g., an unchained libcall consuming CopyFromReg(SP) from
    // an unglued DYNAMIC_STACKALLOC), add an artificial edge U -> RepD so RepD
    // is never scheduled bottom-up before U (which would force U inside [S..D]).
    DenseSet<std::pair<SDNode *, SDNode *>> AddedExtraEdges;
    auto canReach = [&](SDNode *From, SDNode *Target) -> bool {
      SmallPtrSet<SDNode *, 32> Seen;
      SmallVector<SDNode *, 32> Work;
      Seen.insert(From);
      Work.push_back(From);
      while (!Work.empty()) {
        SDNode *Cur = Work.pop_back_val();
        if (Cur == Target)
          return true;
        if (auto It = UnitPreds.find(Cur); It != UnitPreds.end()) {
          for (SDNode *P : It->second)
            if (Seen.insert(P).second)
              Work.push_back(P);
        }
        if (auto It = ExtraPreds.find(Cur); It != ExtraPreds.end()) {
          for (SDNode *P : It->second)
            if (Seen.insert(P).second)
              Work.push_back(P);
        }
      }
      return false;
    };

    for (const CallScope &Scope : Scopes) {
      for (SDNode *X : Scope.Interval) {
        if (X == Scope.RepD)
          continue;
        auto It = UnitUsers.find(X);
        if (It == UnitUsers.end())
          continue;
        for (SDNode *U : It->second) {
          if (Scope.Interval.count(U) || isSkippedNode(U))
            continue;
          if (llvm::is_contained(UnitPreds[U], Scope.RepD))
            continue;
          if (AddedExtraEdges.count({U, Scope.RepD}))
            continue;
          // Without prior extra edges, U not in I(C) already guarantees RepD
          // cannot reach U. Once extra edges exist, guard against cycles.
          if (!AddedExtraEdges.empty() && canReach(Scope.RepD, U))
            continue;
          AddedExtraEdges.insert({U, Scope.RepD});
          ExtraPreds[U].push_back(Scope.RepD);
          Scope.RepD->setNodeId(Scope.RepD->getNodeId() + 1);
        }
      }
    }
  }

  SmallVector<unsigned, 4> ActiveScopes;
  auto shouldDefer = [&](SDNode *Unit) -> bool {
    if (ActiveScopes.empty() || !HasCallDestroy.count(Unit))
      return false;
    // Allow legitimately chain-nested inner calls inside the innermost active
    // scope to make progress, while deferring disjoint/unrelated calls.
    return !Scopes[ActiveScopes.back()].Interval.count(Unit);
  };

  SmallVector<SDNode *, 32> Ready;
  SmallVector<SDNode *, 8> DeferredCalls;
  Ready.push_back(DAG->getRoot().getNode());

  while (!Ready.empty() || !DeferredCalls.empty()) {
    if (!DeferredCalls.empty()) {
      SmallVector<SDNode *, 8> StillDeferred;
      for (SDNode *N : DeferredCalls) {
        if (!shouldDefer(N))
          Ready.push_back(N);
        else
          StillDeferred.push_back(N);
      }
      DeferredCalls = std::move(StillDeferred);
    }

    SDNode *RootN = nullptr;
    while (!Ready.empty()) {
      SDNode *Cand = Ready.pop_back_val();
      if (shouldDefer(Cand)) {
        DeferredCalls.push_back(Cand);
        continue;
      }
      RootN = Cand;
      break;
    }
    if (!RootN) {
      // Defensive fallback so malformed/mutually-dependent DAGs never stall.
      RootN = DeferredCalls.pop_back_val();
    }

    // Schedule RootN and its entire contiguous glue chain atomically so glued
    // instructions are never split, tracking open paired call-frame scopes.
    SmallVector<std::pair<SDNode *, SDNode *>, 8> GlueChain;
    for (SDNode *Cur = RootN; Cur;) {
      if (Cur->getNodeId() != 0)
        llvm_unreachable(nullptr);
      if (isSkippedNode(Cur))
        break;

      LLVM_DEBUG(dbgs() << "\n*** Scheduling: ");
      LLVM_DEBUG(Cur->dump(DAG));
      Sequence.push_back(Cur);

      if (auto It = DestroyToScope.find(Cur); It != DestroyToScope.end())
        ActiveScopes.push_back(It->second);
      if (auto It = SetupToScopes.find(Cur); It != SetupToScopes.end()) {
        for (unsigned ScopeIdx : It->second) {
          for (size_t I = ActiveScopes.size(); I > 0; --I) {
            if (ActiveScopes[I - 1] == ScopeIdx) {
              ActiveScopes.erase(ActiveScopes.begin() + (I - 1));
              break;
            }
          }
        }
      }

      unsigned NumOps = Cur->getNumOperands();
      SDNode *GluedOpN = nullptr;
      if (NumOps && Cur->getOperand(NumOps - 1).getValueType() == MVT::Glue) {
        GluedOpN = Cur->getOperand(NumOps - 1).getNode();
        assert(GluedOpN->getNodeId() != 0 && "Glue operand not ready?");
        GluedOpN->setNodeId(0);
      }
      GlueChain.emplace_back(Cur, GluedOpN);
      Cur = GluedOpN;
    }

    // Release non-glue operands in the same order as recursive DFS (innermost
    // glued node first, operands from NumOps-1 down to 0), then push onto the
    // LIFO Ready stack in reverse so the first ready operand pops first.
    SmallVector<SDNode *, 16> NewlyReady;
    for (const auto &[N, GluedOpN] : llvm::reverse(GlueChain)) {
      unsigned NumOps = N->getNumOperands();
      for (unsigned NumLeft = NumOps; NumLeft > 0; --NumLeft) {
        const SDValue &Op = N->getOperand(NumLeft - 1);
        if (NumLeft == NumOps && Op.getValueType() == MVT::Glue)
          continue;
        SDNode *OpN = Op.getNode();
        if (OpN == GluedOpN)
          continue;

        auto DI = GluedMap.find(OpN);
        if (DI != GluedMap.end() && DI->second != N)
          OpN = DI->second;

        unsigned Degree = OpN->getNodeId();
        assert(Degree > 0 && "Predecessor over-released!");
        OpN->setNodeId(--Degree);
        if (Degree == 0)
          NewlyReady.push_back(OpN);
      }
    }

    if (auto It = ExtraPreds.find(RootN); It != ExtraPreds.end()) {
      for (SDNode *ArtPred : It->second) {
        unsigned Degree = ArtPred->getNodeId();
        assert(Degree > 0 && "Artificial predecessor over-released!");
        ArtPred->setNodeId(--Degree);
        if (Degree == 0)
          NewlyReady.push_back(ArtPred);
      }
    }

    for (SDNode *OpN : llvm::reverse(NewlyReady)) {
      if (shouldDefer(OpN))
        DeferredCalls.push_back(OpN);
      else
        Ready.push_back(OpN);
    }
  }
}

MachineBasicBlock*
ScheduleDAGLinearize::EmitSchedule(MachineBasicBlock::iterator &InsertPos) {
  InstrEmitter Emitter(DAG->getTarget(), BB, InsertPos);
  InstrEmitter::VRBaseMapType VRBaseMap;

  LLVM_DEBUG({ dbgs() << "\n*** Final schedule ***\n"; });

  unsigned NumNodes = Sequence.size();
  MachineBasicBlock *BB = Emitter.getBlock();
  for (unsigned i = 0; i != NumNodes; ++i) {
    SDNode *N = Sequence[NumNodes-i-1];
    LLVM_DEBUG(N->dump(DAG));
    Emitter.EmitNode(N, false, false, VRBaseMap);

    // Emit any debug values associated with the node.
    if (N->getHasDebugValue()) {
      MachineBasicBlock::iterator InsertPos = Emitter.getInsertPos();
      for (auto *DV : DAG->GetDbgValues(N)) {
        if (!DV->isEmitted())
          if (auto *DbgMI = Emitter.EmitDbgValue(DV, VRBaseMap))
            BB->insert(InsertPos, DbgMI);
      }
    }
  }

  LLVM_DEBUG(dbgs() << '\n');

  InsertPos = Emitter.getInsertPos();
  return Emitter.getBlock();
}

//===----------------------------------------------------------------------===//
//                         Public Constructor Functions
//===----------------------------------------------------------------------===//

llvm::ScheduleDAGSDNodes *llvm::createFastDAGScheduler(SelectionDAGISel *IS,
                                                       CodeGenOptLevel) {
  return new ScheduleDAGFast(*IS->MF);
}

llvm::ScheduleDAGSDNodes *llvm::createDAGLinearizer(SelectionDAGISel *IS,
                                                    CodeGenOptLevel) {
  return new ScheduleDAGLinearize(*IS->MF);
}
