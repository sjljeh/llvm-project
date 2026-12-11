//===- MachinePredicateAnalysisTest.cpp -----------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/CodeGen/MachinePredicateAnalysis.h"
#include "llvm/CodeGen/CodeGenTargetMachineImpl.h"
#include "llvm/CodeGen/MIRParser/MIRParser.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineModuleInfo.h"
#include "llvm/CodeGen/ScheduleDAGInstrs.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetInstrInfo.h"
#include "llvm/CodeGen/TargetLowering.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/TargetSelect.h"
#include "gtest/gtest.h"

using namespace llvm;

namespace {

#include "MFCommon.inc"

enum MockOpc : unsigned {
  OP_NOP = TargetOpcode::GENERIC_OP_END + 1,
  OP_PRED_OP,         // (qp, isInv)
  OP_CMP_UNC,         // def pT, def pF, use qp, imm isInv, imm constMode
  OP_CMP_NORMAL,      // def pT, def pF, use qp, imm isInv, imm constMode
  OP_CMP_AND,         // def pT, def pF, use qp
  OP_CMP_OR,          // def pT, def pF, use qp
  OP_CMP_OR_ANDCM,    // def pT, def pF, use qp
  OP_PRED_BARRIER,    // clobbers all physical predicates
};

static MCInstrDesc makeDesc(unsigned Opc, unsigned NumDefs = 0,
                            uint64_t Flags = 1ULL << MCID::Variadic) {
  MCInstrDesc D = {};
  D.Opcode = static_cast<uint16_t>(Opc);
  D.NumDefs = static_cast<uint16_t>(NumDefs);
  D.Flags = Flags;
  return D;
}

class MockPredicateTII : public TargetInstrInfo {
  BogusRegisterInfo RI;

public:
  MockPredicateTII() : TargetInstrInfo(RI) {}

  bool hasPredicatePartitionGraph() const override { return true; }

  Register extractPredicate(const MachineInstr &MI,
                            bool &IsInverted) const override {
    IsInverted = false;
    switch (MI.getOpcode()) {
    case OP_PRED_OP:
      if (MI.getNumOperands() >= 2 && MI.getOperand(0).isReg()) {
        IsInverted = MI.getOperand(1).getImm() != 0;
        return MI.getOperand(0).getReg();
      }
      return Register();
    case OP_CMP_UNC:
    case OP_CMP_NORMAL:
    case OP_CMP_AND:
    case OP_CMP_OR:
    case OP_CMP_OR_ANDCM:
      if (MI.getNumOperands() >= 3 && MI.getOperand(2).isReg()) {
        if (MI.getNumOperands() >= 4 && MI.getOperand(3).isImm())
          IsInverted = MI.getOperand(3).getImm() != 0;
        return MI.getOperand(2).getReg();
      }
      return Register();
    default:
      return Register();
    }
  }

  PredicateDefInfo
  analyzeComparePredicate(const MachineInstr &MI) const override {
    PredicateDefInfo Info;
    switch (MI.getOpcode()) {
    case OP_CMP_UNC:
      Info.Kind = PredicateDefKind::Unconditional;
      break;
    case OP_CMP_NORMAL:
      Info.Kind = PredicateDefKind::Normal;
      break;
    case OP_CMP_AND:
      Info.Kind = PredicateDefKind::ParallelAnd;
      break;
    case OP_CMP_OR:
      Info.Kind = PredicateDefKind::ParallelOr;
      break;
    case OP_CMP_OR_ANDCM:
      Info.Kind = PredicateDefKind::ParallelOrAndCm;
      break;
    default:
      return Info;
    }
    if (MI.getOperand(0).isReg())
      Info.TruePred = MI.getOperand(0).getReg();
    if (MI.getOperand(1).isReg())
      Info.FalsePred = MI.getOperand(1).getReg();
    if (MI.getOperand(2).isReg())
      Info.QualPred = MI.getOperand(2).getReg();
    if (MI.getNumOperands() >= 4 && MI.getOperand(3).isImm())
      Info.IsInverted = MI.getOperand(3).getImm() != 0;
    if (MI.getNumOperands() >= 5 && MI.getOperand(4).isImm()) {
      int64_t CMode = MI.getOperand(4).getImm();
      Info.IsConstTrue = (CMode == 1);
      Info.IsConstFalse = (CMode == -1);
    }
    return Info;
  }

  bool isPredicateBarrier(const MachineInstr &MI) const override {
    return MI.getOpcode() == OP_PRED_BARRIER ||
           TargetInstrInfo::isPredicateBarrier(MI);
  }
};

struct PPGFixture {
  LLVMContext Ctx;
  Module M;
  std::unique_ptr<MachineFunction> MF;
  MockPredicateTII TII;
  BogusRegisterInfo TRI;
  MCRegisterClass PRC;

  MCInstrDesc DescNop = makeDesc(OP_NOP);
  MCInstrDesc DescPredOp = makeDesc(OP_PRED_OP);
  MCInstrDesc DescCmpUnc = makeDesc(OP_CMP_UNC, 2);
  MCInstrDesc DescCmpNormal = makeDesc(OP_CMP_NORMAL, 2);
  MCInstrDesc DescCmpAnd = makeDesc(OP_CMP_AND, 2);
  MCInstrDesc DescCmpOr = makeDesc(OP_CMP_OR, 2);
  MCInstrDesc DescCmpOrAndCm = makeDesc(OP_CMP_OR_ANDCM, 2);
  MCInstrDesc DescCopy = makeDesc(TargetOpcode::COPY, 1);
  MCInstrDesc DescBarrier = makeDesc(OP_PRED_BARRIER, 0);

  PPGFixture()
      : M("PPGTest", Ctx), MF(createMachineFunction(Ctx, M)),
        PRC(createRegisterClass(LaneBitmask::getAll())) {}

  Register newPred() { return MF->getRegInfo().createVirtualRegister(&PRC); }

  void addOptReg(MachineInstr *MI, Register R, bool IsDef) {
    if (R.isValid())
      MI->addOperand(*MF, MachineOperand::CreateReg(R, IsDef));
    else
      MI->addOperand(*MF, MachineOperand::CreateImm(0));
  }

  MachineInstr *addPredOp(MachineBasicBlock &MBB, Register QP,
                          bool IsInv = false) {
    MachineInstr *MI = MF->CreateMachineInstr(DescPredOp, DebugLoc());
    MBB.push_back(MI);
    addOptReg(MI, QP, /*IsDef=*/false);
    MI->addOperand(*MF, MachineOperand::CreateImm(IsInv ? 1 : 0));
    return MI;
  }

  MachineInstr *addCmp(MachineBasicBlock &MBB, const MCInstrDesc &Desc,
                       Register PT, Register PF, Register QP = Register(),
                       bool IsInv = false, int64_t ConstMode = 0) {
    MachineInstr *MI = MF->CreateMachineInstr(Desc, DebugLoc());
    MBB.push_back(MI);
    addOptReg(MI, PT, /*IsDef=*/true);
    addOptReg(MI, PF, /*IsDef=*/true);
    addOptReg(MI, QP, /*IsDef=*/false);
    MI->addOperand(*MF, MachineOperand::CreateImm(IsInv ? 1 : 0));
    MI->addOperand(*MF, MachineOperand::CreateImm(ConstMode));
    return MI;
  }

  MachineInstr *addCopy(MachineBasicBlock &MBB, Register Dst, Register Src) {
    MachineInstr *MI = MF->CreateMachineInstr(DescCopy, DebugLoc());
    MBB.push_back(MI);
    MI->addOperand(*MF, MachineOperand::CreateReg(Dst, /*isDef=*/true));
    MI->addOperand(*MF, MachineOperand::CreateReg(Src, /*isDef=*/false));
    return MI;
  }
};

TEST(MachinePredicateAnalysisTest, NestedAndSiblingUnconditionalPartitions) {
  PPGFixture F;
  MachineBasicBlock *MBB = F.MF->CreateMachineBasicBlock();
  F.MF->push_back(MBB);

  Register P6 = F.newPred(), P7 = F.newPred();
  Register P8 = F.newPred(), P9 = F.newPred();
  Register P10 = F.newPred(), P11 = F.newPred();
  Register P12 = F.newPred(), P13 = F.newPred();

  // Two independent top-level partitions of True: (P6, P7) and (P12, P13).
  MachineInstr *Cmp0 = F.addCmp(*MBB, F.DescCmpUnc, P6, P7);
  F.addCmp(*MBB, F.DescCmpUnc, P12, P13);
  // Two independent nested partitions of P6: (P8, P9) and (P10, P11).
  MachineInstr *CmpNested = F.addCmp(*MBB, F.DescCmpUnc, P8, P9, P6);
  F.addCmp(*MBB, F.DescCmpUnc, P10, P11, P6);

  MachineInstr *OpTrue = F.addPredOp(*MBB, Register());
  MachineInstr *OpP6 = F.addPredOp(*MBB, P6);
  MachineInstr *OpP7 = F.addPredOp(*MBB, P7);
  MachineInstr *OpP8 = F.addPredOp(*MBB, P8);
  MachineInstr *OpP9 = F.addPredOp(*MBB, P9);
  MachineInstr *OpP10 = F.addPredOp(*MBB, P10);
  MachineInstr *OpP12 = F.addPredOp(*MBB, P12);
  MachineInstr *OpP13 = F.addPredOp(*MBB, P13);

  MachinePredicateGraph MPG;
  MPG.build(*MBB, F.TII, F.TRI);

  auto IDTrue = MPG.getInstPredicate(*OpTrue);
  auto ID6 = MPG.getInstPredicate(*OpP6);
  auto ID7 = MPG.getInstPredicate(*OpP7);
  auto ID8 = MPG.getInstPredicate(*OpP8);
  auto ID9 = MPG.getInstPredicate(*OpP9);
  auto ID10 = MPG.getInstPredicate(*OpP10);
  auto ID12 = MPG.getInstPredicate(*OpP12);
  auto ID13 = MPG.getInstPredicate(*OpP13);

  EXPECT_EQ(IDTrue, MachinePredicateGraph::TruePredID);

  // Direct partitions are disjoint and complete.
  EXPECT_TRUE(MPG.isDisjoint(ID6, ID7));
  EXPECT_TRUE(MPG.isPartition(IDTrue, ID6, ID7));
  EXPECT_TRUE(MPG.isDisjoint(ID12, ID13));
  EXPECT_TRUE(MPG.isPartition(IDTrue, ID12, ID13));
  EXPECT_TRUE(MPG.isDisjoint(ID8, ID9));
  EXPECT_TRUE(MPG.isPartition(ID6, ID8, ID9));
  EXPECT_FALSE(MPG.isPartition(IDTrue, ID8, ID9));

  // Nested children inherit ancestor disjointness and implication.
  EXPECT_TRUE(MPG.isDisjoint(ID8, ID7));
  EXPECT_TRUE(MPG.isDisjoint(ID9, ID7));
  EXPECT_TRUE(MPG.isDisjoint(ID10, ID7));
  EXPECT_TRUE(MPG.implies(ID8, ID6));
  EXPECT_TRUE(MPG.implies(ID8, IDTrue));
  EXPECT_FALSE(MPG.implies(ID6, ID8));

  // Independent sibling partitions must NEVER be reported disjoint.
  EXPECT_FALSE(MPG.isDisjoint(ID6, ID12));
  EXPECT_FALSE(MPG.isDisjoint(ID6, ID13));
  EXPECT_FALSE(MPG.isDisjoint(ID8, ID10));
  EXPECT_FALSE(MPG.implies(ID8, ID10));

  // cmp.unc executes its writes unconditionally even when qp == 0!
  EXPECT_EQ(MPG.getInstPredicate(*Cmp0), MachinePredicateGraph::TruePredID);
  EXPECT_EQ(MPG.getInstPredicate(*CmpNested),
            MachinePredicateGraph::TruePredID);
  EXPECT_FALSE(MPG.areInstsDisjoint(*CmpNested, *OpP7));
  EXPECT_FALSE(MPG.instImplies(*CmpNested, *OpP6));
}

TEST(MachinePredicateAnalysisTest, SelfRedefiningAndInvertedPredicates) {
  PPGFixture F;
  MachineBasicBlock *MBB = F.MF->CreateMachineBasicBlock();
  F.MF->push_back(MBB);

  // Live-in predicate P0 (never defined in block) used as (P0) and (!P0).
  Register P0 = F.newPred();
  MachineInstr *OpPos = F.addPredOp(*MBB, P0, /*IsInv=*/false);
  MachineInstr *OpNeg = F.addPredOp(*MBB, P0, /*IsInv=*/true);

  // Self-redefining compare: `(P0) cmp.unc P0, P1 = ...`.
  Register P1 = F.newPred();
  F.addCmp(*MBB, F.DescCmpUnc, P0, P1, P0);
  MachineInstr *OpP0New = F.addPredOp(*MBB, P0);
  MachineInstr *OpP1 = F.addPredOp(*MBB, P1);

  MachinePredicateGraph MPG;
  MPG.build(*MBB, F.TII, F.TRI);

  auto IDPos = MPG.getInstPredicate(*OpPos);
  auto IDNeg = MPG.getInstPredicate(*OpNeg);
  auto IDP0New = MPG.getInstPredicate(*OpP0New);
  auto IDP1 = MPG.getInstPredicate(*OpP1);

  EXPECT_TRUE(MPG.isDisjoint(IDPos, IDNeg));
  EXPECT_TRUE(MPG.isPartition(MachinePredicateGraph::TruePredID, IDPos, IDNeg));

  // After self-redefinition under old P0, both new P0 and P1 imply old P0,
  // are disjoint from each other, and are disjoint from !old_P0.
  EXPECT_TRUE(MPG.isDisjoint(IDP0New, IDP1));
  EXPECT_TRUE(MPG.isPartition(IDPos, IDP0New, IDP1));
  EXPECT_TRUE(MPG.isDisjoint(IDP0New, IDNeg));
  EXPECT_TRUE(MPG.isDisjoint(IDP1, IDNeg));
  EXPECT_TRUE(MPG.implies(IDP0New, IDPos));
  EXPECT_FALSE(MPG.implies(IDPos, IDP0New));
}

TEST(MachinePredicateAnalysisTest, NormalAndParallelCompares) {
  PPGFixture F;
  MachineBasicBlock *MBB = F.MF->CreateMachineBasicBlock();
  F.MF->push_back(MBB);

  Register P6 = F.newPred(), P7 = F.newPred();
  Register P8 = F.newPred(), P9 = F.newPred();
  Register P6Copy = F.newPred(), P7Copy = F.newPred();

  // Initial partition: P6 = (a == 1), P7 = (a != 1).
  F.addCmp(*MBB, F.DescCmpUnc, P6, P7);
  F.addCopy(*MBB, P6Copy, P6);
  F.addCopy(*MBB, P7Copy, P7);

  // Parallel .or.andcm: P6 = (a == 1 || a == 2), P7 = (a != 1 && a != 2).
  F.addCmp(*MBB, F.DescCmpOrAndCm, P6, P7);
  MachineInstr *OpP6New = F.addPredOp(*MBB, P6);
  MachineInstr *OpP7New = F.addPredOp(*MBB, P7);
  MachineInstr *OpP6Old = F.addPredOp(*MBB, P6Copy);
  MachineInstr *OpP7Old = F.addPredOp(*MBB, P7Copy);

  // Parallel .and on P6 narrows P6 while preserving disjointness from P7.
  F.addCmp(*MBB, F.DescCmpAnd, P6, Register());
  MachineInstr *OpP6And = F.addPredOp(*MBB, P6);

  // Normal conditional compare under P6 onto unknown P8/P9 must stay
  // conservative (NOT falsely disjoint).
  F.addCmp(*MBB, F.DescCmpNormal, P8, P9, P6);
  MachineInstr *OpP8 = F.addPredOp(*MBB, P8);
  MachineInstr *OpP9 = F.addPredOp(*MBB, P9);

  // Parallel .or onto cleared predicate under P7 stays inside P7 (disjoint
  // from P6!).
  Register POr = F.newPred();
  F.addCmp(*MBB, F.DescCmpUnc, POr, Register(), Register(), /*IsInv=*/false,
           /*ConstMode=*/-1);
  F.addCmp(*MBB, F.DescCmpOr, POr, Register(), P7);
  MachineInstr *OpPOr = F.addPredOp(*MBB, POr);

  MachinePredicateGraph MPG;
  MPG.build(*MBB, F.TII, F.TRI);

  auto ID6New = MPG.getInstPredicate(*OpP6New);
  auto ID7New = MPG.getInstPredicate(*OpP7New);
  auto ID6Old = MPG.getInstPredicate(*OpP6Old);
  auto ID7Old = MPG.getInstPredicate(*OpP7Old);
  auto ID6And = MPG.getInstPredicate(*OpP6And);

  // .or.andcm preserves partition & disjointness between new P6 and new P7.
  EXPECT_TRUE(MPG.isDisjoint(ID6New, ID7New));
  EXPECT_TRUE(
      MPG.isPartition(MachinePredicateGraph::TruePredID, ID6New, ID7New));
  // Old P6 (a == 1) is still disjoint from new P7 (a != 1 && a != 2).
  EXPECT_TRUE(MPG.isDisjoint(ID6Old, ID7New));
  // Old P7 (a != 1) is NOT disjoint from new P6 (a == 1 || a == 2)!
  EXPECT_FALSE(MPG.isDisjoint(ID7Old, ID6New));
  // New P7 implies old P7, not vice versa.
  EXPECT_TRUE(MPG.implies(ID7New, ID7Old));
  EXPECT_FALSE(MPG.implies(ID7Old, ID7New));

  // Parallel .and preserves disjointness from P7 and implies pre-.and P6.
  EXPECT_TRUE(MPG.isDisjoint(ID6And, ID7New));
  EXPECT_TRUE(MPG.implies(ID6And, ID6New));
  EXPECT_FALSE(MPG.implies(ID6New, ID6And));

  // Normal compare onto unknown P8/P9 under non-trivial qp is conservative.
  EXPECT_FALSE(MPG.areInstsDisjoint(*OpP8, *OpP9));

  // Cleared predicate updated by (P7) cmp.or stays inside P7 -> disjoint from
  // P6!
  EXPECT_TRUE(MPG.areInstsDisjoint(*OpPOr, *OpP6New));
  EXPECT_TRUE(MPG.instImplies(*OpPOr, *OpP7New));
}

TEST(MachinePredicateAnalysisTest, OverflowBeyond64BitsIsSound) {
  PPGFixture F;
  MachineBasicBlock *MBB = F.MF->CreateMachineBasicBlock();
  F.MF->push_back(MBB);

  // Create one outer partition (OuterT, OuterF) first (bit 0).
  Register OuterT = F.newPred(), OuterF = F.newPred();
  F.addCmp(*MBB, F.DescCmpUnc, OuterT, OuterF);
  MachineInstr *OpOuterF = F.addPredOp(*MBB, OuterF);

  // Exhaust remaining 63 bits plus 6 overflow partitions under OuterT.
  SmallVector<std::pair<MachineInstr *, MachineInstr *>, 70> Pairs;
  for (unsigned I = 0; I < 69; ++I) {
    Register PT = F.newPred(), PF = F.newPred();
    F.addCmp(*MBB, F.DescCmpUnc, PT, PF, OuterT);
    Pairs.emplace_back(F.addPredOp(*MBB, PT), F.addPredOp(*MBB, PF));
  }

  MachinePredicateGraph MPG;
  MPG.build(*MBB, F.TII, F.TRI);

  EXPECT_EQ(MPG.getNumPartitionBitsUsed(),
            MachinePredicateGraph::MaxPartitionBits);

  // Splits 0..62 got real bits (bits 1..63): mutually disjoint.
  for (unsigned I = 0; I < 63; ++I) {
    EXPECT_TRUE(MPG.areInstsDisjoint(*Pairs[I].first, *Pairs[I].second));
    EXPECT_TRUE(MPG.areInstsDisjoint(*Pairs[I].first, *OpOuterF));
  }

  // Splits 63..68 overflowed 64 bits: conservatively NOT disjoint from each
  // other, yet STILL disjoint from OuterF because they inherit OuterT's mask!
  for (unsigned I = 63; I < 69; ++I) {
    EXPECT_FALSE(MPG.areInstsDisjoint(*Pairs[I].first, *Pairs[I].second));
    EXPECT_TRUE(MPG.areInstsDisjoint(*Pairs[I].first, *OpOuterF));
    EXPECT_TRUE(MPG.areInstsDisjoint(*Pairs[I].second, *OpOuterF));
  }
}

TEST(MachinePredicateAnalysisTest, MultiBlockRegionJoin) {
  PPGFixture F;
  MachineBasicBlock *Entry = F.MF->CreateMachineBasicBlock();
  MachineBasicBlock *Left = F.MF->CreateMachineBasicBlock();
  MachineBasicBlock *Right = F.MF->CreateMachineBasicBlock();
  MachineBasicBlock *Join = F.MF->CreateMachineBasicBlock();
  F.MF->push_back(Entry);
  F.MF->push_back(Left);
  F.MF->push_back(Right);
  F.MF->push_back(Join);

  Entry->addSuccessor(Left);
  Entry->addSuccessor(Right);
  Left->addSuccessor(Join);
  Right->addSuccessor(Join);

  Register P6 = F.newPred(), P7 = F.newPred(), PRedef = F.newPred();
  F.addCmp(*Entry, F.DescCmpUnc, P6, P7);
  F.addCopy(*Entry, PRedef, P6);

  // Left keeps PRedef as P6; Right redefines PRedef to P7.
  F.addCopy(*Right, PRedef, P7);

  MachineInstr *JoinP6 = F.addPredOp(*Join, P6);
  MachineInstr *JoinP7 = F.addPredOp(*Join, P7);
  MachineInstr *JoinRedef = F.addPredOp(*Join, PRedef);
  MachineInstr *JoinRedefInv = F.addPredOp(*Join, PRedef, /*IsInv=*/true);

  MachinePredicateGraph MPG;
  const MachineBasicBlock *Region[] = {Entry, Left, Right, Join};
  MPG.buildRegion(Region, F.TII, F.TRI);

  // P6 and P7 survived identically through both diamond arms.
  EXPECT_TRUE(MPG.areInstsDisjoint(*JoinP6, *JoinP7));
  // PRedef merged P6 and P7 at Join -> conservative fresh independent
  // predicate (not disjoint from P6 or P7, yet disjoint from !PRedef).
  EXPECT_FALSE(MPG.areInstsDisjoint(*JoinRedef, *JoinP6));
  EXPECT_FALSE(MPG.areInstsDisjoint(*JoinRedef, *JoinP7));
  EXPECT_FALSE(MPG.instImplies(*JoinRedef, *JoinP6));
  EXPECT_FALSE(MPG.instImplies(*JoinP6, *JoinRedef));
  EXPECT_TRUE(MPG.areInstsDisjoint(*JoinRedef, *JoinRedefInv));
}

class TestScheduleDAGInstrs : public ScheduleDAGInstrs {
public:
  explicit TestScheduleDAGInstrs(MachineFunction &MF)
      : ScheduleDAGInstrs(MF, /*MLI=*/nullptr, /*RemoveKillFlags=*/false) {}
  void schedule() override { buildSchedGraph(/*AA=*/nullptr); }
};

static bool hasDepEdge(const SUnit *PredSU, const SUnit *SuccSU,
                       SDep::Kind Kind) {
  for (const SDep &Dep : SuccSU->Preds) {
    if (Dep.getSUnit() == PredSU && Dep.getKind() == Kind)
      return true;
  }
  return false;
}

TEST(MachinePredicateAnalysisTest, IA64ScheduleDAGPruningAndSafety) {
  InitializeAllTargetInfos();
  InitializeAllTargets();
  InitializeAllTargetMCs();

  std::string Error;
  Triple TT("ia64-unknown-linux-gnu");
  const Target *T = TargetRegistry::lookupTarget(TT, Error);
  if (!T)
    GTEST_SKIP() << "IA64 target unavailable: " << Error;

  TargetOptions Opts;
  std::unique_ptr<TargetMachine> TM(
      T->createTargetMachine(TT, "", "", Opts, std::nullopt));
  ASSERT_NE(TM, nullptr);

  const char *MIR = R"(
--- |
  define void @test_ppg_sched() { ret void }
...
---
name: test_ppg_sched
tracksRegLiveness: false
body: |
  bb.0:
    liveins: $r32, $r33, $r34, $r12
    $p6, $p7 = CMP_EQ_UNC $r32, $r33, $p0
    $r10 = ADDS 1, $r0, $p6
    $r10 = ADDS 2, $r0, $p7
    $r10 = ADDS 3, $r0, $p6
    $r8 = ADDS 0, $r10, $p0
    $r11 = ADDS 4, $r34, $p6
    $r34 = ADDS 5, $r0, $p7
    $r13 = ADDS 7, $r12, $p6
    dead $r12 = ADDS 6, $r0, $p7
    $p8, $p9 = CMP_EQ_UNC $r32, $r33, $p6
    $p8, $p9 = CMP_EQ_UNC $r32, $r33, $p7
    $r14 = ADDS 8, $r32, $p6
    $p6, $p9 = CMP_EQ $r32, $r33, $p7
...
)";

  LLVMContext Ctx;
  auto MemBuf = MemoryBuffer::getMemBuffer(MIR);
  std::unique_ptr<MIRParser> Parser =
      createMIRParser(std::move(MemBuf), Ctx);
  ASSERT_NE(Parser, nullptr);
  std::unique_ptr<Module> M = Parser->parseIRModule();
  ASSERT_NE(M, nullptr);
  M->setDataLayout(TM->createDataLayout());
  MachineModuleInfoWrapperPass MMIWP(TM.get());
  ASSERT_FALSE(Parser->parseMachineFunctions(*M, MMIWP.getMMI()));

  Function *Fn = M->getFunction("test_ppg_sched");
  ASSERT_NE(Fn, nullptr);
  MachineFunction *MF = MMIWP.getMMI().getMachineFunction(*Fn);
  ASSERT_NE(MF, nullptr);
  MachineBasicBlock &MBB = MF->front();

  SmallVector<MachineInstr *, 16> MIs;
  for (MachineInstr &MI : MBB)
    MIs.push_back(&MI);
  ASSERT_EQ(MIs.size(), 13u);

  TestScheduleDAGInstrs DAG(*MF);
  DAG.startBlock(&MBB);
  DAG.enterRegion(&MBB, MBB.begin(), MBB.end(), MIs.size());
  DAG.schedule();

  const MachinePredicateGraph *MPG = DAG.getPredicateGraph();
  ASSERT_NE(MPG, nullptr);

  // MIs[1]: (p6) r10 = 1, MIs[2]: (p7) r10 = 2, MIs[3]: (p6) r10 = 3,
  // MIs[4]: (p0) r8 = r10
  SUnit *SUDef1 = DAG.getSUnit(MIs[1]);
  SUnit *SUDef2 = DAG.getSUnit(MIs[2]);
  SUnit *SUDef3 = DAG.getSUnit(MIs[3]);
  SUnit *SUUseR10 = DAG.getSUnit(MIs[4]);

  // False WAW between disjoint p6 and p7 definitions is suppressed.
  EXPECT_FALSE(hasDepEdge(SUDef1, SUDef2, SDep::Output));
  EXPECT_FALSE(hasDepEdge(SUDef2, SUDef3, SDep::Output));
  // True WAW between same-predicate p6 definitions (1 -> 3) is PRESERVED!
  EXPECT_TRUE(hasDepEdge(SUDef1, SUDef3, SDep::Output));
  // True RAW edges from BOTH p7 (2 -> 4) and p6 (3 -> 4) to unpredicated
  // consumer are PRESERVED!
  EXPECT_TRUE(hasDepEdge(SUDef2, SUUseR10, SDep::Data));
  EXPECT_TRUE(hasDepEdge(SUDef3, SUUseR10, SDep::Data));

  // MIs[5]: (p6) r11 = r34 + 4, MIs[6]: (p7) r34 = 5 -> false WAR suppressed.
  SUnit *SUUseR34 = DAG.getSUnit(MIs[5]);
  SUnit *SUDefR34 = DAG.getSUnit(MIs[6]);
  EXPECT_FALSE(hasDepEdge(SUUseR34, SUDefR34, SDep::Anti));

  // MIs[7]: (p6) r13 = r12 + 7, MIs[8]: (p7) dead r12 = 6 -> WAR to dead def
  // MUST be preserved for MachineVerifier liveness safety!
  SUnit *SUUseR12 = DAG.getSUnit(MIs[7]);
  SUnit *SUDeadDefR12 = DAG.getSUnit(MIs[8]);
  EXPECT_TRUE(hasDepEdge(SUUseR12, SUDeadDefR12, SDep::Anti));

  // MIs[9]: (p6) cmp.unc p8, p9, MIs[10]: (p7) cmp.unc p8, p9
  // Unconditional predicate writers ALWAYS write 0 when qp == 0 -> WAW MUST
  // be preserved!
  SUnit *SUCmp1 = DAG.getSUnit(MIs[9]);
  SUnit *SUCmp2 = DAG.getSUnit(MIs[10]);
  EXPECT_TRUE(hasDepEdge(SUCmp1, SUCmp2, SDep::Output));

  // MIs[11]: (p6) r14 = r32 + 8, MIs[12]: (p7) cmp.eq p6, p9 -> WAR on
  // qualifying predicate $p6 MUST be preserved!
  SUnit *SUUseP6 = DAG.getSUnit(MIs[11]);
  SUnit *SUDefP6 = DAG.getSUnit(MIs[12]);
  EXPECT_TRUE(hasDepEdge(SUUseP6, SUDefP6, SDep::Anti));

  DAG.exitRegion();
  DAG.finishBlock();
}

TEST(MachinePredicateAnalysisTest, HostileReviewSoundnessRegressions) {
  // Finding #2: Normal compare onto unknown live-in must NOT assign TruePredID,
  // and inverted nested predicate must NOT resolve to TruePredID or FalsePredID.
  {
    PPGFixture F;
    MachineBasicBlock *MBB = F.MF->CreateMachineBasicBlock();
    F.MF->push_back(MBB);

    Register P6 = F.newPred(), P7 = F.newPred();
    Register P8 = F.newPred(), P9 = F.newPred();
    Register P10 = F.newPred(), P11 = F.newPred();
    Register P12 = F.newPred(), P13 = F.newPred();

    F.addCmp(*MBB, F.DescCmpUnc, P6, P7);
    // Normal compare under P6 onto unknown live-ins P8, P9:
    F.addCmp(*MBB, F.DescCmpNormal, P8, P9, P6);
    // Downstream Normal compare guarded by P8 MUST NOT become unconditional!
    F.addCmp(*MBB, F.DescCmpNormal, P10, P11, P8);

    MachineInstr *OpP8 = F.addPredOp(*MBB, P8);
    MachineInstr *OpP8Inv = F.addPredOp(*MBB, P8, /*IsInv=*/true);
    MachineInstr *OpP10 = F.addPredOp(*MBB, P10);
    MachineInstr *OpP11 = F.addPredOp(*MBB, P11);

    // Nested P12 under P6: (!P12) must NOT resolve to TruePredID or FalsePredID!
    F.addCmp(*MBB, F.DescCmpUnc, P12, P13, P6);
    MachineInstr *OpP12Inv = F.addPredOp(*MBB, P12, /*IsInv=*/true);
    MachineInstr *OpTrue = F.addPredOp(*MBB, Register());

    MachinePredicateGraph MPG;
    MPG.build(*MBB, F.TII, F.TRI);

    EXPECT_NE(MPG.getInstPredicate(*OpP8), MachinePredicateGraph::TruePredID);
    EXPECT_NE(MPG.getInstPredicate(*OpP8Inv),
              MachinePredicateGraph::FalsePredID);
    EXPECT_TRUE(MPG.areInstsDisjoint(*OpP8, *OpP8Inv));
    EXPECT_FALSE(MPG.areInstsDisjoint(*OpP10, *OpP11));

    auto ID12Inv = MPG.getInstPredicate(*OpP12Inv);
    EXPECT_NE(ID12Inv, MachinePredicateGraph::TruePredID);
    EXPECT_NE(ID12Inv, MachinePredicateGraph::FalsePredID);
    EXPECT_FALSE(MPG.instImplies(*OpTrue, *OpP12Inv));
    EXPECT_FALSE(MPG.areInstsDisjoint(*OpP12Inv, *OpTrue));
  }

  // Finding #3: Self-redefining Normal compare `(P6) cmp.eq P6, p0 = ...`
  // narrows P6 to a strict subset (must NOT keep exact P6!).
  {
    PPGFixture F;
    MachineBasicBlock *MBB = F.MF->CreateMachineBasicBlock();
    F.MF->push_back(MBB);

    Register P6 = F.newPred(), P7 = F.newPred(), P8 = F.newPred();
    F.addCmp(*MBB, F.DescCmpUnc, P6, P7);
    F.addCopy(*MBB, P8, P6); // P8 == exact old P6
    F.addCmp(*MBB, F.DescCmpNormal, P6, Register(), P6);

    MachineInstr *OpP8 = F.addPredOp(*MBB, P8);
    MachineInstr *OpP6New = F.addPredOp(*MBB, P6);
    MachineInstr *OpP6NewInv = F.addPredOp(*MBB, P6, /*IsInv=*/true);
    MachineInstr *OpP7 = F.addPredOp(*MBB, P7);

    MachinePredicateGraph MPG;
    MPG.build(*MBB, F.TII, F.TRI);

    EXPECT_TRUE(MPG.instImplies(*OpP6New, *OpP8));
    EXPECT_FALSE(MPG.instImplies(*OpP8, *OpP6New));
    EXPECT_TRUE(MPG.areInstsDisjoint(*OpP6New, *OpP7));
    EXPECT_FALSE(MPG.areInstsDisjoint(*OpP8, *OpP6NewInv));
  }

  // Finding #4: buildRegion joining exact P with FalsePredID must produce an
  // inexact subset of P (never exact P, never partition, never complement!).
  {
    PPGFixture F;
    MachineBasicBlock *Entry = F.MF->CreateMachineBasicBlock();
    MachineBasicBlock *Left = F.MF->CreateMachineBasicBlock();
    MachineBasicBlock *Right = F.MF->CreateMachineBasicBlock();
    MachineBasicBlock *Join = F.MF->CreateMachineBasicBlock();
    F.MF->push_back(Entry);
    F.MF->push_back(Left);
    F.MF->push_back(Right);
    F.MF->push_back(Join);
    Entry->addSuccessor(Left);
    Entry->addSuccessor(Right);
    Left->addSuccessor(Join);
    Right->addSuccessor(Join);

    Register P6 = F.newPred(), P7 = F.newPred(), P8 = F.newPred();
    F.addCmp(*Entry, F.DescCmpUnc, P6, P7);
    F.addCopy(*Entry, P8, P6);
    // Right clears P6 to FalsePredID while P8 remains exact P6.
    F.addCmp(*Right, F.DescCmpUnc, P6, Register(), Register(), /*IsInv=*/false,
             /*ConstMode=*/-1);

    MachineInstr *JoinP6 = F.addPredOp(*Join, P6);
    MachineInstr *JoinP6Inv = F.addPredOp(*Join, P6, /*IsInv=*/true);
    MachineInstr *JoinP7 = F.addPredOp(*Join, P7);
    MachineInstr *JoinP8 = F.addPredOp(*Join, P8);

    MachinePredicateGraph MPG;
    const MachineBasicBlock *Region[] = {Entry, Left, Right, Join};
    MPG.buildRegion(Region, F.TII, F.TRI);

    auto ID6 = MPG.getInstPredicate(*JoinP6);
    auto ID7 = MPG.getInstPredicate(*JoinP7);
    auto ID8 = MPG.getInstPredicate(*JoinP8);
    EXPECT_TRUE(MPG.isDisjoint(ID6, ID7));
    EXPECT_TRUE(MPG.implies(ID6, ID8));
    EXPECT_FALSE(MPG.implies(ID8, ID6));
    EXPECT_FALSE(
        MPG.isPartition(MachinePredicateGraph::TruePredID, ID6, ID7));
    EXPECT_FALSE(MPG.areInstsDisjoint(*JoinP8, *JoinP6Inv));
  }

  // Finding #8: COPY undef must NOT propagate source predicate domain.
  {
    PPGFixture F;
    MachineBasicBlock *MBB = F.MF->CreateMachineBasicBlock();
    F.MF->push_back(MBB);

    Register P6 = F.newPred(), P7 = F.newPred(), PUndefCopy = F.newPred();
    F.addCmp(*MBB, F.DescCmpUnc, P6, P7);
    MachineInstr *CopyUndef = F.MF->CreateMachineInstr(F.DescCopy, DebugLoc());
    MBB->push_back(CopyUndef);
    CopyUndef->addOperand(
        *F.MF, MachineOperand::CreateReg(PUndefCopy, /*isDef=*/true));
    CopyUndef->addOperand(
        *F.MF, MachineOperand::CreateReg(P6, /*isDef=*/false, /*isImp=*/false,
                                         /*isKill=*/false, /*isDead=*/false,
                                         /*isUndef=*/true));
    MachineInstr *OpUndef = F.addPredOp(*MBB, PUndefCopy);
    MachineInstr *OpP7 = F.addPredOp(*MBB, P7);

    MachinePredicateGraph MPG;
    MPG.build(*MBB, F.TII, F.TRI);
    EXPECT_FALSE(MPG.areInstsDisjoint(*OpUndef, *OpP7));
  }
}

TEST(MachinePredicateAnalysisTest, IA64ScheduleDAGDeadDefAndVRegSafety) {
  InitializeAllTargetInfos();
  InitializeAllTargets();
  InitializeAllTargetMCs();

  std::string Error;
  Triple TT("ia64-unknown-linux-gnu");
  const Target *T = TargetRegistry::lookupTarget(TT, Error);
  if (!T)
    GTEST_SKIP() << "IA64 target unavailable: " << Error;

  TargetOptions Opts;
  std::unique_ptr<TargetMachine> TM(
      T->createTargetMachine(TT, "", "", Opts, std::nullopt));
  ASSERT_NE(TM, nullptr);

  // Finding #5: live predicated def (p7) must NOT erase later dead def (p7)
  // from Defs, so earlier disjoint use (p6) retains its Anti edge to dead def.
  // Finding #6: deadDefHasNoUse must not assert on legally dead predicated vreg
  // def covered by a later same-predicate def.
  const char *MIR = R"(
--- |
  define void @test_dead_def_safety() { ret void }
...
---
name: test_dead_def_safety
tracksRegLiveness: false
body: |
  bb.0:
    liveins: $r32, $r33, $r34
    $p6, $p7 = CMP_EQ_UNC $r32, $r33, $p0
    $r11 = ADDS 4, $r34, $p6
    $r34 = ADDS 5, $r0, $p7
    $r8 = ADDS 0, $r34, $p7
    dead $r34 = ADDS 6, $r0, $p7
    dead %0:gr = ADDS 1, $r0, $p6
    %0:gr = ADDS 2, $r0, $p6
    %0:gr = ADDS 3, $r0, $p7
    %1:gr = ADDS 0, %0, $p0
...
)";

  LLVMContext Ctx;
  auto MemBuf = MemoryBuffer::getMemBuffer(MIR);
  std::unique_ptr<MIRParser> Parser =
      createMIRParser(std::move(MemBuf), Ctx);
  ASSERT_NE(Parser, nullptr);
  std::unique_ptr<Module> M = Parser->parseIRModule();
  ASSERT_NE(M, nullptr);
  M->setDataLayout(TM->createDataLayout());
  MachineModuleInfoWrapperPass MMIWP(TM.get());
  ASSERT_FALSE(Parser->parseMachineFunctions(*M, MMIWP.getMMI()));

  Function *Fn = M->getFunction("test_dead_def_safety");
  ASSERT_NE(Fn, nullptr);
  MachineFunction *MF = MMIWP.getMMI().getMachineFunction(*Fn);
  ASSERT_NE(MF, nullptr);
  MachineBasicBlock &MBB = MF->front();

  SmallVector<MachineInstr *, 16> MIs;
  for (MachineInstr &MI : MBB)
    MIs.push_back(&MI);
  ASSERT_EQ(MIs.size(), 9u);

  TestScheduleDAGInstrs DAG(*MF);
  DAG.startBlock(&MBB);
  DAG.enterRegion(&MBB, MBB.begin(), MBB.end(), MIs.size());
  DAG.schedule();

  // MIs[1]: (p6) uses $r34, MIs[2]: (p7) live def $r34, MIs[4]: (p7) dead $r34
  SUnit *SUUseR34 = DAG.getSUnit(MIs[1]);
  SUnit *SULiveDefR34 = DAG.getSUnit(MIs[2]);
  SUnit *SUDeadDefR34 = DAG.getSUnit(MIs[4]);
  EXPECT_FALSE(hasDepEdge(SUUseR34, SULiveDefR34, SDep::Anti));
  EXPECT_TRUE(hasDepEdge(SUUseR34, SUDeadDefR34, SDep::Anti));

  // MIs[5]: (p6) dead %0, MIs[6]: (p6) %0, MIs[7]: (p7) %0, MIs[8]: (p0) use %0
  SUnit *SUVDefDead = DAG.getSUnit(MIs[5]);
  SUnit *SUVDefP6 = DAG.getSUnit(MIs[6]);
  SUnit *SUVDefP7 = DAG.getSUnit(MIs[7]);
  SUnit *SUVUse = DAG.getSUnit(MIs[8]);
  EXPECT_TRUE(hasDepEdge(SUVDefDead, SUVDefP6, SDep::Output));
  EXPECT_FALSE(hasDepEdge(SUVDefP6, SUVDefP7, SDep::Output));
  EXPECT_TRUE(hasDepEdge(SUVDefP6, SUVUse, SDep::Data));
  EXPECT_TRUE(hasDepEdge(SUVDefP7, SUVUse, SDep::Data));

  DAG.exitRegion();
  DAG.finishBlock();
}

} // end anonymous namespace
