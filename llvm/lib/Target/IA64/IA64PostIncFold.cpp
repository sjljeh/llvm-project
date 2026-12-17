//===-- IA64PostIncFold.cpp - Pre-RA Dual-Stream Post-Inc Folding ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Pure-SSA pre-RA pass that folds bursts of constant-offset loads and stores
// sharing a common base virtual register or FrameIndex into dual-stream
// interleaved post-increment memory operations (`ldX r = [p], imm9`,
// `stX [p] = r, imm9`, `ldfX f = [p], imm9`, `stfX [p] = f, imm9`).
//
// IA-64 lacks `[base + disp]` addressing, so straight-line bursts of k >= 3
// accesses to `base + o_0, ..., base + o_{k-1}` otherwise materialize k - 1
// separate `adds`/`PSEUDO_FI_ADDR` instructions and hold up to k pointer
// registers live simultaneously. Partitioning each cluster across two
// alternating streams (pA, pB) preserves full 2-memory-op/cycle M0+M1
// parallelism while eliminating up to k - 2 address-arithmetic instructions
// and reducing register pressure before GreedyRA.
//
// Soundness invariants:
//   - Runs in pure SSA after MachineRegionScheduler and before PHIElimination /
//     TwoAddressInstructionPass / GreedyRA.
//   - Never reorders any memory instruction: every load and store stays at its
//     exact original position in the basic block, preserving all memory
//     aliasing, trap, and exception ordering.
//   - Only mutates unpredicated (p0), non-volatile, non-atomic, non-speculative
//     (Spec_None, !IsCheckLoad) plain loads/stores with signed 9-bit deltas.
//   - Respects the IA-64 hardware r1 != r3 constraint on integer post-inc loads
//     via `@earlyclobber $r1` on FmtM3 instructions.
//   - Flushes streams at calls, inline asm, terminators, and SP adjustments so
//     live ranges are never extended across calls and FrameIndex base offsets
//     remain strictly invariant within each segment.
//   - Applies an explicit cost model accounting for any two-address copy
//     needed when a stream head register remains live after its first update.
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineDominators.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/IR/Function.h"
#include "llvm/InitializePasses.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <cstdint>

#define DEBUG_TYPE "ia64-post-inc-fold"

using namespace llvm;

STATISTIC(NumPostIncFolded,
          "Number of loads/stores folded into immediate post-increment");
STATISTIC(NumAddrDefsErased,
          "Number of dead adds/addl/PSEUDO_FI_ADDR instructions eliminated");
STATISTIC(NumTailIVFolded,
          "Number of trailing base-pointer adds folded into stream tail");
STATISTIC(NumHeadAddsHoisted,
          "Number of sibling head adds hoisted to eliminate two-address copies");
STATISTIC(NumFPLoadPairsFormed,
          "Number of contiguous aligned FP load pairs merged into ldfp*");

static cl::opt<bool> EnableIA64PostIncFold(
    "ia64-enable-post-inc-fold", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 pre-RA dual-stream post-increment folding"));

static cl::opt<bool> EnableIA64FPLoadPair(
    "ia64-enable-fp-load-pair", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 pre-RA aligned floating-point load-pair merging"));

static cl::opt<bool> IA64PostIncFoldTwoStores(
    "ia64-post-inc-fold-two-stores", cl::init(false), cl::Hidden,
    cl::desc("Allow 1-stream post-increment folding on isolated 2-store pairs"));

static cl::opt<bool> IA64PostIncFoldTailIV(
    "ia64-post-inc-fold-tail-iv", cl::init(true), cl::Hidden,
    cl::desc("Fold trailing base-pointer adds into the tail of a post-inc "
             "stream when dominance and latency are preserved"));

namespace {

enum class BaseKind : uint8_t {
  Empty = 0,
  Tombstone = 1,
  VRegLoad = 2,
  VRegStore = 3,
  FILoad = 4,
  FIStore = 5
};

struct BaseKey {
  BaseKind Kind = BaseKind::Empty;
  int64_t Val = 0;

  static BaseKey makeVReg(Register R, bool IsLoad = true) {
    assert(R.isVirtual() && "BaseKey::VReg requires a virtual register");
    return {IsLoad ? BaseKind::VRegLoad : BaseKind::VRegStore,
            static_cast<int64_t>(R.id())};
  }
  static BaseKey makeFI(int FI, bool IsLoad = true) {
    return {IsLoad ? BaseKind::FILoad : BaseKind::FIStore, FI};
  }

  BaseKey withIsLoad(bool IsLoad) const {
    if (isVReg())
      return {IsLoad ? BaseKind::VRegLoad : BaseKind::VRegStore, Val};
    if (isFI())
      return {IsLoad ? BaseKind::FILoad : BaseKind::FIStore, Val};
    return *this;
  }

  bool isVReg() const {
    return Kind == BaseKind::VRegLoad || Kind == BaseKind::VRegStore;
  }
  bool isFI() const {
    return Kind == BaseKind::FILoad || Kind == BaseKind::FIStore;
  }
  Register getVReg() const {
    assert(isVReg());
    return Register(static_cast<unsigned>(Val));
  }

  bool operator==(const BaseKey &O) const {
    return Kind == O.Kind && Val == O.Val;
  }
  bool operator!=(const BaseKey &O) const { return !(*this == O); }
};

} // end anonymous namespace

namespace llvm {
template <> struct DenseMapInfo<BaseKey> {
  static BaseKey getEmptyKey() { return {BaseKind::Empty, 0}; }
  static BaseKey getTombstoneKey() { return {BaseKind::Tombstone, 0}; }
  static unsigned getHashValue(const BaseKey &K) {
    return DenseMapInfo<uint64_t>::getHashValue(
        (static_cast<uint64_t>(K.Kind) << 56) ^ static_cast<uint64_t>(K.Val));
  }
  static bool isEqual(const BaseKey &A, const BaseKey &B) { return A == B; }
};
} // end namespace llvm

namespace {

struct MemAccess {
  MachineInstr *MI = nullptr;
  unsigned OrderIdx = 0;
  unsigned PostIncOpc = 0;
  unsigned LdfpIncRealOpc = 0;
  int64_t FixedPostIncStride = 0;
  bool IsLoad = false;
  bool IsLdfp = false;
  bool AddrEqualsVal = false;
  BaseKey Base;
  int64_t Offset = 0;
  Register AddrReg;
  MachineInstr *AddrDefMI = nullptr;
  bool AddrDefAllInGroup = false;
};

static unsigned getAddrOpIdx(const MemAccess &A) {
  return A.IsLdfp ? 2U : (A.IsLoad ? 1U : 0U);
}

static bool isLegalStepDelta(const MemAccess &TailA, int64_t Delta) {
  if (TailA.FixedPostIncStride != 0)
    return Delta == TailA.FixedPostIncStride;
  return Delta != 0 && isInt<9>(Delta);
}

static bool mapToFPLoadPairOpc(unsigned ScalarOpc, unsigned &PairOpc,
                               unsigned &PairIncOpc, int64_t &ElemSize) {
  switch (ScalarOpc) {
  case IA64::LDFS:
    PairOpc = IA64::LDFPS;
    PairIncOpc = IA64::LDFPS_INC;
    ElemSize = 4;
    return true;
  case IA64::LDFS_NT1:
    PairOpc = IA64::LDFPS_NT1;
    PairIncOpc = IA64::LDFPS_NT1_INC;
    ElemSize = 4;
    return true;
  case IA64::LDFS_NTA:
    PairOpc = IA64::LDFPS_NTA;
    PairIncOpc = IA64::LDFPS_NTA_INC;
    ElemSize = 4;
    return true;
  case IA64::LDFD:
    PairOpc = IA64::LDFPD;
    PairIncOpc = IA64::LDFPD_INC;
    ElemSize = 8;
    return true;
  case IA64::LDFD_NT1:
    PairOpc = IA64::LDFPD_NT1;
    PairIncOpc = IA64::LDFPD_NT1_INC;
    ElemSize = 8;
    return true;
  case IA64::LDFD_NTA:
    PairOpc = IA64::LDFPD_NTA;
    PairIncOpc = IA64::LDFPD_NTA_INC;
    ElemSize = 8;
    return true;
  case IA64::LDF8:
    PairOpc = IA64::LDFP8;
    PairIncOpc = IA64::LDFP8_INC;
    ElemSize = 8;
    return true;
  case IA64::LDF8_NT1:
    PairOpc = IA64::LDFP8_NT1;
    PairIncOpc = IA64::LDFP8_NT1_INC;
    ElemSize = 8;
    return true;
  case IA64::LDF8_NTA:
    PairOpc = IA64::LDFP8_NTA;
    PairIncOpc = IA64::LDFP8_NTA_INC;
    ElemSize = 8;
    return true;
  default:
    return false;
  }
}

struct TailAddCand {
  MachineInstr *MI = nullptr;
  unsigned OrderIdx = 0;
  int64_t Offset = 0;
};

struct PostIncStream {
  SmallVector<unsigned, 8> Idxs;
  int64_t CurOff = 0;
  unsigned LastOrderIdx = 0;
  MachineInstr *TailIVMI = nullptr;
  int64_t TailIVOff = 0;
};

static bool isUnpredicatedP0(const MachineInstr &MI) {
  int PIdx = MI.findFirstPredOperandIdx();
  if (PIdx == -1)
    return true;
  const MachineOperand &P = MI.getOperand(PIdx);
  return P.isReg() && P.getReg() == IA64::P0;
}

static bool mapToPostIncImmOpc(unsigned Opc, unsigned &OutOpc, bool &IsLoad) {
  switch (Opc) {
  case IA64::LD1:
    OutOpc = IA64::LD1_IMM;
    IsLoad = true;
    return true;
  case IA64::LD1_NT1:
    OutOpc = IA64::LD1_NT1_IMM;
    IsLoad = true;
    return true;
  case IA64::LD1_NTA:
    OutOpc = IA64::LD1_NTA_IMM;
    IsLoad = true;
    return true;
  case IA64::LD2:
    OutOpc = IA64::LD2_IMM;
    IsLoad = true;
    return true;
  case IA64::LD2_NT1:
    OutOpc = IA64::LD2_NT1_IMM;
    IsLoad = true;
    return true;
  case IA64::LD2_NTA:
    OutOpc = IA64::LD2_NTA_IMM;
    IsLoad = true;
    return true;
  case IA64::LD4:
    OutOpc = IA64::LD4_IMM;
    IsLoad = true;
    return true;
  case IA64::LD4_NT1:
    OutOpc = IA64::LD4_NT1_IMM;
    IsLoad = true;
    return true;
  case IA64::LD4_NTA:
    OutOpc = IA64::LD4_NTA_IMM;
    IsLoad = true;
    return true;
  case IA64::LD8:
    OutOpc = IA64::LD8_IMM;
    IsLoad = true;
    return true;
  case IA64::LD8_NT1:
    OutOpc = IA64::LD8_NT1_IMM;
    IsLoad = true;
    return true;
  case IA64::LD8_NTA:
    OutOpc = IA64::LD8_NTA_IMM;
    IsLoad = true;
    return true;
  case IA64::LDFS:
    OutOpc = IA64::LDFS_IMM;
    IsLoad = true;
    return true;
  case IA64::LDFS_NT1:
    OutOpc = IA64::LDFS_NT1_IMM;
    IsLoad = true;
    return true;
  case IA64::LDFS_NTA:
    OutOpc = IA64::LDFS_NTA_IMM;
    IsLoad = true;
    return true;
  case IA64::LDFD:
    OutOpc = IA64::LDFD_IMM;
    IsLoad = true;
    return true;
  case IA64::LDFD_NT1:
    OutOpc = IA64::LDFD_NT1_IMM;
    IsLoad = true;
    return true;
  case IA64::LDFD_NTA:
    OutOpc = IA64::LDFD_NTA_IMM;
    IsLoad = true;
    return true;
  case IA64::LDFE:
    OutOpc = IA64::LDFE_IMM;
    IsLoad = true;
    return true;
  case IA64::LDFE_NT1:
    OutOpc = IA64::LDFE_NT1_IMM;
    IsLoad = true;
    return true;
  case IA64::LDFE_NTA:
    OutOpc = IA64::LDFE_NTA_IMM;
    IsLoad = true;
    return true;
  case IA64::LDF8:
    OutOpc = IA64::LDF8_IMM;
    IsLoad = true;
    return true;
  case IA64::LDF8_NT1:
    OutOpc = IA64::LDF8_NT1_IMM;
    IsLoad = true;
    return true;
  case IA64::LDF8_NTA:
    OutOpc = IA64::LDF8_NTA_IMM;
    IsLoad = true;
    return true;

  case IA64::ST1:
    OutOpc = IA64::ST1_IMM;
    IsLoad = false;
    return true;
  case IA64::ST1_NTA:
    OutOpc = IA64::ST1_NTA_IMM;
    IsLoad = false;
    return true;
  case IA64::ST2:
    OutOpc = IA64::ST2_IMM;
    IsLoad = false;
    return true;
  case IA64::ST2_NTA:
    OutOpc = IA64::ST2_NTA_IMM;
    IsLoad = false;
    return true;
  case IA64::ST4:
    OutOpc = IA64::ST4_IMM;
    IsLoad = false;
    return true;
  case IA64::ST4_NTA:
    OutOpc = IA64::ST4_NTA_IMM;
    IsLoad = false;
    return true;
  case IA64::ST8:
    OutOpc = IA64::ST8_IMM;
    IsLoad = false;
    return true;
  case IA64::ST8_NTA:
    OutOpc = IA64::ST8_NTA_IMM;
    IsLoad = false;
    return true;
  case IA64::ST8_SPILL:
    OutOpc = IA64::ST8_SPILL_IMM;
    IsLoad = false;
    return true;
  case IA64::ST8_SPILL_NTA:
    OutOpc = IA64::ST8_SPILL_NTA_IMM;
    IsLoad = false;
    return true;
  case IA64::STFS:
    OutOpc = IA64::STFS_IMM;
    IsLoad = false;
    return true;
  case IA64::STFS_NTA:
    OutOpc = IA64::STFS_NTA_IMM;
    IsLoad = false;
    return true;
  case IA64::STFD:
    OutOpc = IA64::STFD_IMM;
    IsLoad = false;
    return true;
  case IA64::STFD_NTA:
    OutOpc = IA64::STFD_NTA_IMM;
    IsLoad = false;
    return true;
  case IA64::STFE:
    OutOpc = IA64::STFE_IMM;
    IsLoad = false;
    return true;
  case IA64::STFE_NTA:
    OutOpc = IA64::STFE_NTA_IMM;
    IsLoad = false;
    return true;
  case IA64::STF8:
    OutOpc = IA64::STF8_IMM;
    IsLoad = false;
    return true;
  case IA64::STF8_NTA:
    OutOpc = IA64::STF8_NTA_IMM;
    IsLoad = false;
    return true;
  case IA64::STF_SPILL:
    OutOpc = IA64::STF_SPILL_IMM;
    IsLoad = false;
    return true;
  case IA64::STF_SPILL_NTA:
    OutOpc = IA64::STF_SPILL_NTA_IMM;
    IsLoad = false;
    return true;
  default:
    return false;
  }
}

static bool isEligibleMemOp(const MachineInstr &MI,
                            const MachineRegisterInfo &MRI,
                            unsigned &PostIncOpc, bool &IsLoad,
                            Register &AddrReg, bool &AddrEqualsVal) {
  if (!mapToPostIncImmOpc(MI.getOpcode(), PostIncOpc, IsLoad))
    return false;

  const uint64_t TS = MI.getDesc().TSFlags;
  if (IA64::getPostIncKind(TS) != IA64::PostInc_None ||
      IA64::getSpecKind(TS) != IA64::Spec_None || IA64::isCheckLoad(TS))
    return false;

  if (MI.hasUnmodeledSideEffects() || MI.hasOrderedMemoryRef() ||
      MI.isBundled() || MI.getPreInstrSymbol() || MI.getPostInstrSymbol() ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return false;

  if (!isUnpredicatedP0(MI))
    return false;

  // Plain M1/M4/M6/M9 instructions have 3 explicit operands.
  if (MI.getDesc().getNumOperands() != 3 || MI.getNumExplicitOperands() != 3)
    return false;

  // Reject any unexpected extra implicit operands beyond the opcode's own
  // descriptor (e.g. ST8_SPILL has implicit AR36, which ST8_SPILL_IMM mirrors).
  unsigned ExpectedOps = MI.getDesc().getNumOperands() +
                         MI.getDesc().implicit_uses().size() +
                         MI.getDesc().implicit_defs().size();
  if (MI.getNumOperands() != ExpectedOps)
    return false;

  const MachineOperand &AddrMO = MI.getOperand(IsLoad ? 1 : 0);
  const MachineOperand &ValMO = MI.getOperand(IsLoad ? 0 : 1);
  if (!AddrMO.isReg() || !AddrMO.getReg().isVirtual() || AddrMO.isUndef() ||
      AddrMO.getSubReg() != 0)
    return false;
  if (!IA64::GRRegClass.hasSubClassEq(MRI.getRegClass(AddrMO.getReg())))
    return false;

  if (!ValMO.isReg() || ValMO.getSubReg() != 0)
    return false;
  if (IsLoad && !ValMO.getReg().isVirtual())
    return false;

  AddrReg = AddrMO.getReg();
  AddrEqualsVal = (!IsLoad && ValMO.getReg() == AddrReg);
  return true;
}

enum class StepKind : uint8_t {
  None = 0,
  AddVReg = 1,
  FrameIdx = 2,
  OrImmVReg = 3
};

static StepKind matchInMBBAddrDef(
    const MachineInstr *DefMI, const MachineBasicBlock &MBB,
    unsigned SegmentStartOrder,
    const DenseMap<const MachineInstr *, unsigned> &OrderMap,
    const MachineRegisterInfo &MRI, BaseKey &OutBase, int64_t &OutImm) {
  if (!DefMI || DefMI->getParent() != &MBB)
    return StepKind::None;

  unsigned Opc = DefMI->getOpcode();
  if (Opc == IA64::PSEUDO_FI_ADDR) {
    // FrameIndex addresses depend on the current SP adjustment inside this
    // segment (when hasFP == false); never unify PSEUDO_FI_ADDR across a
    // segment barrier that may modify r12.
    auto It = OrderMap.find(DefMI);
    if (It == OrderMap.end() || It->second < SegmentStartOrder)
      return StepKind::None;
    if (DefMI->getNumOperands() >= 3 && DefMI->getOperand(1).isFI() &&
        DefMI->getOperand(2).isImm()) {
      OutBase = BaseKey::makeFI(DefMI->getOperand(1).getIndex());
      OutImm = DefMI->getOperand(2).getImm();
      return StepKind::FrameIdx;
    }
    return StepKind::None;
  }

  if (Opc == IA64::ADDS || Opc == IA64::ADDL || Opc == IA64::OR_IMM) {
    if (DefMI->getNumOperands() >= 4 && DefMI->getOperand(1).isImm() &&
        DefMI->getOperand(2).isReg() && isUnpredicatedP0(*DefMI)) {
      const MachineOperand &SrcMO = DefMI->getOperand(2);
      if (SrcMO.getReg().isVirtual() && !SrcMO.isUndef() &&
          SrcMO.getSubReg() == 0 &&
          IA64::GRRegClass.hasSubClassEq(MRI.getRegClass(SrcMO.getReg()))) {
        OutBase = BaseKey::makeVReg(SrcMO.getReg());
        OutImm = DefMI->getOperand(1).getImm();
        return (Opc == IA64::OR_IMM) ? StepKind::OrImmVReg : StepKind::AddVReg;
      }
    }
  }
  return StepKind::None;
}

/// Decompose a virtual address register into `(BaseKey, Offset)` and optionally
/// the immediate in-MBB address-definition instruction (`ADDS`/`ADDL`/
/// `PSEUDO_FI_ADDR`/disjoint `OR_IMM` on aligned FI) that may be erased if all
/// its uses are folded.
static void decomposeAddress(
    Register AddrReg, const MachineBasicBlock &MBB, unsigned SegmentStartOrder,
    const DenseMap<const MachineInstr *, unsigned> &OrderMap,
    const MachineFrameInfo &MFI, const MachineRegisterInfo &MRI,
    bool HasReservedCallFrame, BaseKey &OutBase, int64_t &OutOffset,
    MachineInstr *&OutImmDef) {
  OutImmDef = nullptr;
  MachineInstr *Def0 = MRI.getUniqueVRegDef(AddrReg);
  BaseKey CurBase;
  int64_t CurOff = 0;
  StepKind K0 = matchInMBBAddrDef(Def0, MBB, SegmentStartOrder, OrderMap, MRI,
                                  CurBase, CurOff);
  if (K0 == StepKind::None) {
    // When the function has a reserved call frame (no dynamic allocas / SP
    // adjustments), a PSEUDO_FI_ADDR defined in a dominating MBB or earlier
    // segment still identifies the exact (FI, Offset) address. Keep
    // OutImmDef = nullptr so we never erase or hoist across segment/MBB bounds.
    if (HasReservedCallFrame && Def0 &&
        Def0->getOpcode() == IA64::PSEUDO_FI_ADDR &&
        Def0->getNumOperands() >= 3 && Def0->getOperand(1).isFI() &&
        Def0->getOperand(2).isImm()) {
      OutBase = BaseKey::makeFI(Def0->getOperand(1).getIndex());
      OutOffset = Def0->getOperand(2).getImm();
      return;
    }
    OutBase = BaseKey::makeVReg(AddrReg);
    OutOffset = 0;
    return;
  }

  // An `or r1 = imm8, r3` is equivalent to `adds r1 = imm8, r3` iff the
  // underlying FrameIndex alignment proves the low bits covered by `imm8` are
  // zero.
  if (K0 == StepKind::OrImmVReg) {
    if (CurOff <= 0) {
      OutBase = BaseKey::makeVReg(AddrReg);
      OutOffset = 0;
      return;
    }
    MachineInstr *BaseDef = MRI.getUniqueVRegDef(CurBase.getVReg());
    BaseKey FIBase;
    int64_t FIOff = 0;
    if (matchInMBBAddrDef(BaseDef, MBB, SegmentStartOrder, OrderMap, MRI,
                          FIBase, FIOff) == StepKind::FrameIdx) {
      int FI = static_cast<int>(FIBase.Val);
      uint64_t AlignVal = MFI.getObjectAlign(FI).value();
      uint64_t UImm = static_cast<uint64_t>(CurOff);
      uint64_t LowBits = static_cast<uint64_t>(FIOff) & (AlignVal - 1);
      int64_t TotalOff = 0;
      if (UImm < AlignVal && (LowBits & UImm) == 0 &&
          !llvm::AddOverflow(FIOff, CurOff, TotalOff)) {
        OutImmDef = Def0;
        OutBase = FIBase;
        OutOffset = TotalOff;
        return;
      }
    }
    OutBase = BaseKey::makeVReg(AddrReg);
    OutOffset = 0;
    return;
  }

  OutImmDef = Def0;
  if (K0 == StepKind::FrameIdx) {
    OutBase = CurBase;
    OutOffset = CurOff;
    return;
  }

    // Chase up to 2 additional in-MBB ADDS/ADDL/PSEUDO_FI_ADDR steps so nested
    // constant-offset trees (e.g. `((base + 4) + 2) + 1` from unaligned i64
    // expansion) unify into a single BaseKey group.
    for (unsigned Depth = 0; Depth < 2 && CurBase.isVReg(); ++Depth) {
      MachineInstr *NextDef = MRI.getUniqueVRegDef(CurBase.getVReg());
      BaseKey NextBase;
      int64_t NextOff = 0;
      StepKind NextK = matchInMBBAddrDef(NextDef, MBB, SegmentStartOrder,
                                         OrderMap, MRI, NextBase, NextOff);
      if (NextK == StepKind::None && HasReservedCallFrame && NextDef &&
          NextDef->getOpcode() == IA64::PSEUDO_FI_ADDR &&
          NextDef->getNumOperands() >= 3 && NextDef->getOperand(1).isFI() &&
          NextDef->getOperand(2).isImm()) {
        NextBase = BaseKey::makeFI(NextDef->getOperand(1).getIndex());
        NextOff = NextDef->getOperand(2).getImm();
        NextK = StepKind::FrameIdx;
      }
      if (NextK != StepKind::AddVReg && NextK != StepKind::FrameIdx)
        break;
      int64_t TotalOff = 0;
      if (llvm::AddOverflow(CurOff, NextOff, TotalOff))
        break;
      CurBase = NextBase;
      CurOff = TotalOff;
      if (NextK == StepKind::FrameIdx)
        break;
    }

  OutBase = CurBase;
  OutOffset = CurOff;
}

static bool isSegmentBarrier(const MachineInstr &MI,
                             const TargetRegisterInfo *TRI) {
  if (MI.isCall() || MI.isInlineAsm() || MI.isTerminator())
    return true;
  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::ADJCALLSTACKDOWN || Opc == IA64::ADJCALLSTACKUP)
    return true;
  if (MI.modifiesRegister(IA64::R12, TRI))
    return true;
  return false;
}

static void undefDebugUses(Register Reg, MachineRegisterInfo &MRI) {
  SmallVector<MachineInstr *, 4> DbgValMIs;
  SmallPtrSet<MachineInstr *, 4> SeenDbgVals;
  for (MachineOperand &MO : llvm::make_early_inc_range(MRI.use_operands(Reg))) {
    if (!MO.isDebug())
      continue;
    MachineInstr *UseMI = MO.getParent();
    if (UseMI->isDebugValue()) {
      if (SeenDbgVals.insert(UseMI).second)
        DbgValMIs.push_back(UseMI);
    } else {
      // Handle DBG_PHI and other non-DBG_VALUE debug instructions safely.
      MO.setReg(Register());
      MO.setSubReg(0);
    }
  }
  for (MachineInstr *DbgMI : DbgValMIs)
    DbgMI->setDebugValueUndef();
}

static void undefDebugUsesBefore(
    Register Reg, const MachineBasicBlock &MBB, unsigned LimitOrder,
    const DenseMap<const MachineInstr *, unsigned> &OrderMap,
    MachineRegisterInfo &MRI) {
  SmallVector<MachineInstr *, 4> DbgValMIs;
  SmallPtrSet<MachineInstr *, 4> SeenDbgVals;
  for (MachineOperand &MO : llvm::make_early_inc_range(MRI.use_operands(Reg))) {
    if (!MO.isDebug())
      continue;
    MachineInstr *UseMI = MO.getParent();
    if (UseMI->getParent() != &MBB)
      continue;
    auto It = OrderMap.find(UseMI);
    if (It != OrderMap.end() && It->second > LimitOrder)
      continue;
    if (UseMI->isDebugValue()) {
      if (SeenDbgVals.insert(UseMI).second)
        DbgValMIs.push_back(UseMI);
    } else {
      MO.setReg(Register());
      MO.setSubReg(0);
    }
  }
  for (MachineInstr *DbgMI : DbgValMIs)
    DbgMI->setDebugValueUndef();
}

static bool isHoistablePureBaseAdd(const MachineInstr &MI, Register HeadReg,
                                   const MachineBasicBlock &MBB) {
  if (MI.getParent() != &MBB)
    return false;
  unsigned Opc = MI.getOpcode();
  if (Opc != IA64::ADDS && Opc != IA64::ADDL)
    return false;
  if (!isUnpredicatedP0(MI) || MI.getNumOperands() < 4 ||
      !MI.getOperand(0).isReg() || !MI.getOperand(0).getReg().isVirtual() ||
      !MI.getOperand(1).isImm() || !MI.getOperand(2).isReg())
    return false;
  return MI.getOperand(2).getReg() == HeadReg;
}

static bool eraseDeadAddrDefCascade(
    SmallVectorImpl<MachineInstr *> &DeadWorklist, const MachineBasicBlock &MBB,
    unsigned SegmentStartOrder,
    DenseMap<const MachineInstr *, unsigned> &OrderMap,
    SmallPtrSetImpl<const MachineInstr *> &ErasedMIs,
    MachineRegisterInfo &MRI) {
  bool Changed = false;
  while (!DeadWorklist.empty()) {
    MachineInstr *DefMI = DeadWorklist.pop_back_val();
    if (ErasedMIs.contains(DefMI))
      continue;
    Register DstReg = DefMI->getOperand(0).getReg();
    if (!MRI.use_nodbg_empty(DstReg))
      continue;
    Register SrcReg;
    unsigned DefOpc = DefMI->getOpcode();
    if ((DefOpc == IA64::ADDS || DefOpc == IA64::ADDL ||
         DefOpc == IA64::OR_IMM) &&
        DefMI->getNumOperands() >= 3 && DefMI->getOperand(2).isReg())
      SrcReg = DefMI->getOperand(2).getReg();

    undefDebugUses(DstReg, MRI);
    if (MRI.use_empty(DstReg)) {
      OrderMap.erase(DefMI);
      ErasedMIs.insert(DefMI);
      DefMI->eraseFromParent();
      ++NumAddrDefsErased;
      Changed = true;

      if (SrcReg.isVirtual() && MRI.use_nodbg_empty(SrcReg)) {
        if (MachineInstr *SrcDef = MRI.getUniqueVRegDef(SrcReg)) {
          BaseKey DummyBase;
          int64_t DummyOff = 0;
          if (!ErasedMIs.contains(SrcDef) &&
              matchInMBBAddrDef(SrcDef, MBB, SegmentStartOrder, OrderMap, MRI,
                                DummyBase, DummyOff) != StepKind::None)
            DeadWorklist.push_back(SrcDef);
        }
      }
    }
  }
  return Changed;
}

static bool hasInterveningStoreOrBarrier(MachineBasicBlock::iterator FirstIt,
                                         MachineBasicBlock::iterator SecondIt) {
  for (auto It = std::next(FirstIt); It != SecondIt; ++It) {
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    if (It->mayStore() || It->hasOrderedMemoryRef() ||
        It->hasUnmodeledSideEffects() || It->isCall() || It->isInlineAsm() ||
        It->isTerminator())
      return true;
  }
  return false;
}

static bool
isRegDefinedBefore(Register Reg, const MachineBasicBlock &MBB,
                   unsigned BeforeOrder,
                   const DenseMap<const MachineInstr *, unsigned> &OrderMap,
                   const MachineRegisterInfo &MRI) {
  MachineInstr *DefMI = MRI.getUniqueVRegDef(Reg);
  if (!DefMI)
    return false;
  if (DefMI->getParent() != &MBB)
    return true;
  auto It = OrderMap.find(DefMI);
  return It != OrderMap.end() && It->second < BeforeOrder;
}

static bool
hasNonDbgUseAtOrBefore(Register Reg, const MachineBasicBlock &MBB,
                       unsigned LimitOrder,
                       const DenseMap<const MachineInstr *, unsigned> &OrderMap,
                       const MachineRegisterInfo &MRI) {
  for (const MachineInstr &UseMI : MRI.use_nodbg_instructions(Reg)) {
    if (UseMI.getParent() != &MBB)
      continue;
    auto It = OrderMap.find(&UseMI);
    if (It == OrderMap.end() || It->second <= LimitOrder)
      return true;
  }
  return false;
}

/// Merge contiguous, statically aligned scalar FP loads (`ldfs`/`ldfd`/`ldf8`)
/// sharing `GroupBase` into `PSEUDO_LDFP` (expanded post-RA to hardware
/// `ldfps`/`ldfpd`/`ldfp8`). Enforces Intel SDM Vol. 3 alignment (8B for
/// `ldfps`, 16B for `ldfpd`/`ldfp8`) and opposite-parity FR allocation
/// (`FR_EVEN` / `FR_ODD`).
static bool pairFPLoadsInSegment(
    MachineBasicBlock &MBB, const BaseKey &GroupBase,
    unsigned SegmentStartOrder, SmallVectorImpl<MemAccess> &Accs,
    DenseMap<const MachineInstr *, unsigned> &OrderMap,
    SmallPtrSetImpl<const MachineInstr *> &ErasedMIs, MachineFrameInfo &MFI,
    const TargetInstrInfo &TII, MachineRegisterInfo &MRI,
    bool CanAllocateEvenOdd, Align StackAlign) {
  if (!EnableIA64FPLoadPair || !CanAllocateEvenOdd || Accs.size() < 2)
    return false;
  if (GroupBase.Kind != BaseKind::VRegLoad &&
      GroupBase.Kind != BaseKind::FILoad)
    return false;

  auto isPlainPairableFPLoad = [&](const MemAccess &A, unsigned &PairOpc,
                                   unsigned &PairIncOpc,
                                   int64_t &ElemSize) -> bool {
    if (!A.MI || ErasedMIs.contains(A.MI) || A.IsLdfp)
      return false;
    if (!mapToFPLoadPairOpc(A.MI->getOpcode(), PairOpc, PairIncOpc, ElemSize))
      return false;
    if (A.MI->memoperands_empty())
      return false;
    for (const MachineMemOperand *MMO : A.MI->memoperands()) {
      if (!MMO->isLoad() || MMO->isStore() || MMO->isVolatile() ||
          MMO->isAtomic() || !MMO->isUnordered())
        return false;
    }
    const MachineOperand &DstMO = A.MI->getOperand(0);
    if (!DstMO.isReg() || !DstMO.getReg().isVirtual() || DstMO.isDead() ||
        DstMO.getSubReg() != 0)
      return false;
    return MRI.getRegClass(DstMO.getReg()) == &IA64::FRRegClass;
  };

  auto checkPairAlignment = [&](const MemAccess &Lo, uint64_t ReqAlign,
                                bool &NeedsFIUpgrade, int &UpgradeFI) -> bool {
    NeedsFIUpgrade = false;
    UpgradeFI = 0;

    // 1. Statically proven MMO alignment on the lower-offset load.
    Align MinMMOAlign = (*Lo.MI->memoperands_begin())->getAlign();
    for (const MachineMemOperand *MMO : Lo.MI->memoperands())
      MinMMOAlign = std::min(MinMMOAlign, MMO->getAlign());
    if (MinMMOAlign >= Align(ReqAlign))
      return true;

    // 2. Stack FrameIndex base with aligned offset: either already aligned or
    //    a non-fixed local slot safely upgradable within StackAlign (16B).
    if (GroupBase.isFI() && Lo.Offset >= 0 &&
        (static_cast<uint64_t>(Lo.Offset) % ReqAlign) == 0) {
      int FI = static_cast<int>(GroupBase.Val);
      if (MFI.getObjectAlign(FI) >= Align(ReqAlign))
        return true;
      if (!MFI.isFixedObjectIndex(FI) && !MFI.isVariableSizedObjectIndex(FI) &&
          !MFI.isDeadObjectIndex(FI) && !MBB.getParent()->hasEHFunclets() &&
          Align(ReqAlign) <= StackAlign) {
        NeedsFIUpgrade = true;
        UpgradeFI = FI;
        return true;
      }
    }
    return false;
  };

  SmallVector<bool, 16> Paired(Accs.size(), false);
  SmallVector<MemAccess, 8> NewPairAccs;
  SmallVector<MachineInstr *, 8> DeadAddrWorklist;
  SmallPtrSet<MachineInstr *, 8> DeadAddrSet;
  bool Changed = false;

  for (unsigned I = 0, E = Accs.size(); I < E; ++I) {
    if (Paired[I])
      continue;
    unsigned PairOpc = 0;
    unsigned PairIncOpc = 0;
    int64_t ElemSize = 0;
    if (!isPlainPairableFPLoad(Accs[I], PairOpc, PairIncOpc, ElemSize))
      continue;

    const uint64_t ReqAlign = static_cast<uint64_t>(ElemSize * 2);
    bool NeedsFIUpgrade = false;
    int UpgradeFI = 0;
    if (!checkPairAlignment(Accs[I], ReqAlign, NeedsFIUpgrade, UpgradeFI))
      continue;

    int64_t TargetHiOff = 0;
    if (llvm::AddOverflow(Accs[I].Offset, ElemSize, TargetHiOff))
      continue;

    // Choose the nearest unpaired matching high-half load in program order.
    int BestJ = -1;
    unsigned BestDist = ~0U;
    bool BestPlaceAtEarly = true;
    for (unsigned J = 0; J < E; ++J) {
      if (J == I || Paired[J])
        continue;
      if (Accs[J].Offset != TargetHiOff)
        continue;
      if (Accs[J].MI->getOpcode() != Accs[I].MI->getOpcode())
        continue;
      unsigned DummyPair = 0, DummyInc = 0;
      int64_t DummySize = 0;
      if (!isPlainPairableFPLoad(Accs[J], DummyPair, DummyInc, DummySize))
        continue;
      Register F1Reg = Accs[I].MI->getOperand(0).getReg();
      Register F2Reg = Accs[J].MI->getOperand(0).getReg();
      if (F1Reg == F2Reg)
        continue;

      const bool LoIsEarlier = Accs[I].OrderIdx < Accs[J].OrderIdx;
      const MemAccess &Early = LoIsEarlier ? Accs[I] : Accs[J];
      const MemAccess &Late = LoIsEarlier ? Accs[J] : Accs[I];
      unsigned Dist = Late.OrderIdx - Early.OrderIdx;
      if (Dist >= BestDist)
        continue;

      if (hasInterveningStoreOrBarrier(Early.MI->getIterator(),
                                       Late.MI->getIterator()))
        continue;

      bool PlaceAtEarly = false;
      if (LoIsEarlier) {
        PlaceAtEarly = true;
      } else if (isRegDefinedBefore(Accs[I].AddrReg, MBB, Early.OrderIdx,
                                    OrderMap, MRI)) {
        PlaceAtEarly = true;
      } else if (!hasNonDbgUseAtOrBefore(F2Reg, MBB, Late.OrderIdx, OrderMap,
                                         MRI)) {
        PlaceAtEarly = false;
      } else {
        continue;
      }

      BestJ = static_cast<int>(J);
      BestDist = Dist;
      BestPlaceAtEarly = PlaceAtEarly;
    }

    if (BestJ == -1)
      continue;

    MemAccess &Lo = Accs[I];
    MemAccess &Hi = Accs[static_cast<unsigned>(BestJ)];
    Register F1Reg = Lo.MI->getOperand(0).getReg();
    Register F2Reg = Hi.MI->getOperand(0).getReg();
    if (!MRI.constrainRegClass(F1Reg, &IA64::FR_EVENRegClass) ||
        !MRI.constrainRegClass(F2Reg, &IA64::FR_ODDRegClass))
      continue;

    if (NeedsFIUpgrade)
      MFI.setObjectAlignment(
          UpgradeFI, std::max(MFI.getObjectAlign(UpgradeFI), Align(ReqAlign)));

    const bool LoIsEarlier = Lo.OrderIdx < Hi.OrderIdx;
    const MemAccess &Early = LoIsEarlier ? Lo : Hi;
    const MemAccess &Late = LoIsEarlier ? Hi : Lo;
    MachineInstr *AnchorMI = BestPlaceAtEarly ? Early.MI : Late.MI;
    unsigned AnchorOrder = BestPlaceAtEarly ? Early.OrderIdx : Late.OrderIdx;

    if (!BestPlaceAtEarly)
      undefDebugUsesBefore(F2Reg, MBB, AnchorOrder, OrderMap, MRI);

    DebugLoc MergedDL = DebugLoc::getMergedLocation(Lo.MI->getDebugLoc(),
                                                    Hi.MI->getDebugLoc());
    MachineInstrBuilder MIB =
        BuildMI(MBB, AnchorMI->getIterator(), MergedDL,
                TII.get(IA64::PSEUDO_LDFP))
            .addReg(F1Reg, RegState::Define)
            .addReg(F2Reg, RegState::Define)
            .addReg(Lo.AddrReg)
            .addImm(PairOpc)
            .addReg(IA64::P0);
    MIB.cloneMergedMemRefs({Lo.MI, Hi.MI});
    MIB.setMIFlags(Lo.MI->mergeFlagsWith(*Hi.MI));

    MachineInstr *NewMI = MIB.getInstr();
    MRI.clearKillFlags(Lo.AddrReg);

    OrderMap.erase(Lo.MI);
    OrderMap.erase(Hi.MI);
    ErasedMIs.insert(Lo.MI);
    ErasedMIs.insert(Hi.MI);
    Lo.MI->eraseFromParent();
    Hi.MI->eraseFromParent();

    ErasedMIs.erase(NewMI);
    OrderMap[NewMI] = AnchorOrder;

    if (Hi.AddrDefMI && DeadAddrSet.insert(Hi.AddrDefMI).second)
      DeadAddrWorklist.push_back(Hi.AddrDefMI);

    MemAccess PairAcc;
    PairAcc.MI = NewMI;
    PairAcc.OrderIdx = AnchorOrder;
    PairAcc.PostIncOpc = IA64::PSEUDO_LDFP_INC;
    PairAcc.LdfpIncRealOpc = PairIncOpc;
    PairAcc.FixedPostIncStride = ElemSize * 2;
    PairAcc.IsLoad = true;
    PairAcc.IsLdfp = true;
    PairAcc.Base = GroupBase;
    PairAcc.Offset = Lo.Offset;
    PairAcc.AddrReg = Lo.AddrReg;
    PairAcc.AddrDefMI = Lo.AddrDefMI;
    NewPairAccs.push_back(PairAcc);

    Paired[I] = true;
    Paired[static_cast<unsigned>(BestJ)] = true;
    ++NumFPLoadPairsFormed;
    Changed = true;
  }

  if (!Changed)
    return false;

  eraseDeadAddrDefCascade(DeadAddrWorklist, MBB, SegmentStartOrder, OrderMap,
                          ErasedMIs, MRI);

  SmallVector<MemAccess, 8> Rebuilt;
  Rebuilt.reserve(Accs.size() - NewPairAccs.size());
  for (unsigned I = 0, E = Accs.size(); I < E; ++I) {
    if (!Paired[I])
      Rebuilt.push_back(Accs[I]);
  }
  for (const MemAccess &PA : NewPairAccs)
    Rebuilt.push_back(PA);
  std::sort(Rebuilt.begin(), Rebuilt.end(),
            [](const MemAccess &A, const MemAccess &B) {
              return A.OrderIdx < B.OrderIdx;
            });
  Accs = std::move(Rebuilt);
  return true;
}

/// Process a single `BaseKey` group of memory accesses inside one call-free,
/// SP-invariant segment `[SegmentStartOrder, SegmentEndOrder)` of `MBB`.
static bool processBaseGroup(
    MachineBasicBlock &MBB, const BaseKey &GroupBase,
    unsigned SegmentStartOrder, unsigned SegmentEndOrder,
    SmallVectorImpl<MemAccess> &Accs, ArrayRef<TailAddCand> TailAdds,
    DenseMap<const MachineInstr *, unsigned> &OrderMap,
    SmallPtrSetImpl<const MachineInstr *> &ErasedMIs,
    const TargetInstrInfo &TII, MachineRegisterInfo &MRI) {
  if (Accs.empty())
    return false;
  if (Accs.size() == 1 && (!IA64PostIncFoldTailIV || TailAdds.empty()))
    return false;

  // Step 1: Identify which AddrDefMIs have ALL non-debug uses inside `Accs`.
  DenseMap<Register, unsigned> GroupAddrUseCount;
  SmallPtrSet<const MachineInstr *, 16> GroupAddrDefSet;
  for (const MemAccess &A : Accs) {
    ++GroupAddrUseCount[A.AddrReg];
    if (A.AddrDefMI)
      GroupAddrDefSet.insert(A.AddrDefMI);
  }
  for (MemAccess &A : Accs) {
    if (!A.AddrDefMI)
      continue;
    unsigned TotalNonDbgUses = 0;
    for (const MachineOperand &MO : MRI.use_nodbg_operands(A.AddrReg)) {
      (void)MO;
      ++TotalNonDbgUses;
    }
    A.AddrDefAllInGroup = (TotalNonDbgUses == GroupAddrUseCount[A.AddrReg]);
  }

  // Step 2: Partition accesses in exact program order across up to 2 parallel
  // streams per offset cluster (LRU alternation preserves 2-op/cycle M0+M1
  // throughput).
  bool AllStores = llvm::all_of(Accs, [](const MemAccess &A) {
    return !A.IsLoad;
  });
  const unsigned MaxStreamsPerCluster =
      (IA64PostIncFoldTwoStores && AllStores && Accs.size() == 2) ? 1U : 2U;
  constexpr unsigned MaxTotalStreams = 16;

  SmallVector<PostIncStream, 8> Streams;
  for (unsigned I = 0, E = Accs.size(); I < E; ++I) {
    const MemAccess &A = Accs[I];

    // Priority 1: Zero-delta reuse (free — no post-inc mutation, no RAW stall).
    if (A.AddrDefAllInGroup) {
      int ZeroIdx = -1;
      for (unsigned S = 0; S < Streams.size(); ++S) {
        if (Streams[S].CurOff == A.Offset) {
          if (ZeroIdx == -1 ||
              Streams[S].LastOrderIdx < Streams[ZeroIdx].LastOrderIdx)
            ZeroIdx = static_cast<int>(S);
        }
      }
      if (ZeroIdx != -1) {
        // Guard against a zero-delta prefix store whose value operand equals
        // the stream head register becoming a tied+untied same-vreg update.
        if (!A.IsLoad && A.MI->getOperand(1).isReg() &&
            A.MI->getOperand(1).getReg() ==
                Accs[Streams[ZeroIdx].Idxs[0]].AddrReg)
          Accs[I].AddrEqualsVal = true;
        Streams[ZeroIdx].Idxs.push_back(I);
        Streams[ZeroIdx].LastOrderIdx = A.OrderIdx;
        continue;
      }
    }

    // Priority 2: Non-foldable addresses (direct Base or externally-used defs)
    // can open a stream head so later accesses can step off them, but should
    // not be chained via a non-zero delta that saves zero instructions.
    if (!A.AddrDefAllInGroup) {
      if (Streams.size() < MaxTotalStreams) {
        PostIncStream NewS;
        NewS.Idxs.push_back(I);
        NewS.CurOff = A.Offset;
        NewS.LastOrderIdx = A.OrderIdx;
        Streams.push_back(std::move(NewS));
      }
      continue;
    }

    // Priority 3: Check offset-compatible streams (signed 9-bit non-zero delta)
    // whose current tail can legally perform a post-increment writeback.
    unsigned CompatCount = 0;
    int BestS = -1;
    for (unsigned S = 0; S < Streams.size(); ++S) {
      const MemAccess &TailA = Accs[Streams[S].Idxs.back()];
      if (TailA.AddrEqualsVal)
        continue;
      int64_t Delta = 0;
      if (llvm::SubOverflow(A.Offset, Streams[S].CurOff, Delta))
        continue;
      if (isLegalStepDelta(TailA, Delta)) {
        ++CompatCount;
        if (BestS == -1 ||
            Streams[S].LastOrderIdx < Streams[BestS].LastOrderIdx)
          BestS = static_cast<int>(S);
      }
    }

    const bool BestIsFixedStride =
        (BestS != -1 &&
         Accs[Streams[BestS].Idxs.back()].FixedPostIncStride != 0);
    if (BestS != -1 &&
        (CompatCount >= MaxStreamsPerCluster || BestIsFixedStride ||
         Streams.size() >= MaxTotalStreams)) {
      Streams[BestS].Idxs.push_back(I);
      Streams[BestS].CurOff = A.Offset;
      Streams[BestS].LastOrderIdx = A.OrderIdx;
    } else if (Streams.size() < MaxTotalStreams) {
      PostIncStream NewS;
      NewS.Idxs.push_back(I);
      NewS.CurOff = A.Offset;
      NewS.LastOrderIdx = A.OrderIdx;
      Streams.push_back(std::move(NewS));
    }
  }

  // Step 3: Optionally attach trailing base-pointer `adds`/`addl` updates in
  // the same segment to stream tails when dominance and latency are preserved.
  if (IA64PostIncFoldTailIV && GroupBase.isVReg() && !TailAdds.empty()) {
    SmallPtrSet<const MachineInstr *, 4> ClaimedTailAdds;
    for (const TailAddCand &Cand : TailAdds) {
      if (ErasedMIs.contains(Cand.MI) || GroupAddrDefSet.contains(Cand.MI) ||
          ClaimedTailAdds.contains(Cand.MI))
        continue;
      if (Cand.MI->getNumOperands() != Cand.MI->getDesc().getNumOperands() ||
          Cand.MI->getOperand(0).getSubReg() != 0)
        continue;
      Register TargetReg = Cand.MI->getOperand(0).getReg();
      // Require exact GRRegClass so replacing TargetReg with WbReg (GR) never
      // widens a strict subclass such as GR0_3.
      if (!TargetReg.isVirtual() || MRI.use_nodbg_empty(TargetReg) ||
          MRI.getRegClass(TargetReg) != &IA64::GRRegClass)
        continue;
      // Only fold trailing pointer adds whose result has no non-PHI uses in
      // MBB (e.g. loop-backedge PHI IV updates or cross-block live-outs) so
      // we never delay an in-block consumer (or fold a sub-base add feeding
      // an AddrDefMI in this group).
      bool HasInMBBNonPHIUse = false;
      for (const MachineInstr &UseMI : MRI.use_nodbg_instructions(TargetReg)) {
        if (UseMI.getParent() == &MBB && !UseMI.isPHI()) {
          HasInMBBNonPHIUse = true;
          break;
        }
      }
      if (HasInMBBNonPHIUse)
        continue;

      int BestS = -1;
      bool BestZeroPenalty = false;
      for (unsigned S = 0; S < Streams.size(); ++S) {
        if (Streams[S].TailIVMI)
          continue;
        const MemAccess &TailA = Accs[Streams[S].Idxs.back()];
        if (TailA.AddrEqualsVal)
          continue;
        int64_t Delta = 0;
        if (llvm::SubOverflow(Cand.Offset, Streams[S].CurOff, Delta) ||
            !isLegalStepDelta(TailA, Delta))
          continue;

        // Prefer a stream whose head is an in-MBB single-group address def
        // (CopyPenalty == 0) over a direct base pointer that may be live-out.
        const MemAccess &HeadA = Accs[Streams[S].Idxs[0]];
        bool ZeroPen = HeadA.AddrDefAllInGroup;
        if (BestS == -1 || (ZeroPen && !BestZeroPenalty) ||
            (ZeroPen == BestZeroPenalty &&
             Streams[S].Idxs.size() > Streams[BestS].Idxs.size())) {
          BestS = static_cast<int>(S);
          BestZeroPenalty = ZeroPen;
        }
      }
      if (BestS != -1) {
        Streams[BestS].TailIVMI = Cand.MI;
        Streams[BestS].TailIVOff = Cand.Offset;
        ClaimedTailAdds.insert(Cand.MI);
      }
    }
  }

  // Step 4: Exact profitability fixed point per stream.
  auto streamHasMutation = [&](const PostIncStream &S) -> bool {
    if (S.TailIVMI)
      return true;
    if (S.Idxs.size() < 2)
      return false;
    int64_t PrevOff = Accs[S.Idxs[0]].Offset;
    for (unsigned K = 1; K < S.Idxs.size(); ++K) {
      if (Accs[S.Idxs[K]].Offset != PrevOff)
        return true;
    }
    return false;
  };

  auto findFirstMutPos = [&](const PostIncStream &S) -> unsigned {
    for (unsigned K = 0; K + 1 < S.Idxs.size(); ++K) {
      if (Accs[S.Idxs[K + 1]].Offset != Accs[S.Idxs[K]].Offset)
        return K;
    }
    assert(S.TailIVMI && "Expected a mutating step on active stream");
    return S.Idxs.size() - 1;
  };

  SmallVector<bool, 8> Active(Streams.size(), false);
  for (unsigned S = 0; S < Streams.size(); ++S)
    Active[S] = streamHasMutation(Streams[S]);

  SmallVector<SmallVector<MachineInstr *, 4>, 8> HoistPlans(Streams.size());
  bool Converged = false;
  while (!Converged) {
    Converged = true;

    // Determine which accesses are rewritten to a stream's pointer (including
    // any zero-delta prefix accesses K = 1..FirstMutPos whose duplicate
    // AddrDefMI is replaced by HeadReg).
    SmallVector<bool, 16> Rewritten(Accs.size(), false);
    for (unsigned S = 0; S < Streams.size(); ++S) {
      if (!Active[S])
        continue;
      for (unsigned K = 1; K < Streams[S].Idxs.size(); ++K)
        Rewritten[Streams[S].Idxs[K]] = true;
    }

    // An AddrDefMI is dead iff EVERY access in `Accs` using its result reg is
    // rewritten (and all non-debug uses of that reg were in `Accs`).
    DenseMap<Register, unsigned> RewrittenUseCount;
    for (unsigned I = 0; I < Accs.size(); ++I) {
      if (Rewritten[I])
        ++RewrittenUseCount[Accs[I].AddrReg];
    }
    SmallPtrSet<const MachineInstr *, 16> DeadAddrDefs;
    for (const MemAccess &A : Accs) {
      if (A.AddrDefAllInGroup &&
          RewrittenUseCount.lookup(A.AddrReg) == GroupAddrUseCount[A.AddrReg])
        DeadAddrDefs.insert(A.AddrDefMI);
    }

    SmallPtrSet<const MachineInstr *, 8> DeadTailIVs;
    for (unsigned S = 0; S < Streams.size(); ++S) {
      if (Active[S] && Streams[S].TailIVMI)
        DeadTailIVs.insert(Streams[S].TailIVMI);
    }

    for (unsigned S = 0; S < Streams.size(); ++S) {
      HoistPlans[S].clear();
      if (!Active[S])
        continue;

      const PostIncStream &St = Streams[S];
      unsigned FirstMutPos = findFirstMutPos(St);
      const MemAccess &FirstMutA = Accs[St.Idxs[FirstMutPos]];
      Register HeadReg = Accs[St.Idxs[0]].AddrReg;

      // Count instructions eliminated by this stream.
      SmallPtrSet<const MachineInstr *, 8> StreamDeadDefs;
      for (unsigned K = 1; K < St.Idxs.size(); ++K) {
        const MemAccess &A = Accs[St.Idxs[K]];
        if (A.AddrDefMI && DeadAddrDefs.contains(A.AddrDefMI))
          StreamDeadDefs.insert(A.AddrDefMI);
      }
      unsigned SavedOps = StreamDeadDefs.size() + (St.TailIVMI ? 1U : 0U);
      if (SavedOps == 0) {
        Active[S] = false;
        Converged = false;
        continue;
      }

      // Compute whether TwoAddressInstructionPass will need a COPY for HeadReg.
      SmallPtrSet<const MachineInstr *, 4> SameStreamPreMutMIs;
      for (unsigned K = 0; K <= FirstMutPos; ++K)
        SameStreamPreMutMIs.insert(Accs[St.Idxs[K]].MI);

      MachineInstr *HeadDef = MRI.getUniqueVRegDef(HeadReg);
      bool DefInMBB = HeadDef && HeadDef->getParent() == &MBB;
      unsigned CopyPenalty = 0;
      SmallVector<MachineInstr *, 4> HoistCands;

      for (MachineInstr &UseMI : MRI.use_nodbg_instructions(HeadReg)) {
        if (SameStreamPreMutMIs.contains(&UseMI))
          continue;
        if (DeadAddrDefs.contains(&UseMI) || DeadTailIVs.contains(&UseMI))
          continue;
        if (!DefInMBB) {
          // Cross-MBB def may be live around a loop even if used earlier in MBB.
          CopyPenalty = 1;
          break;
        }
        if (UseMI.getParent() != &MBB || UseMI.isPHI()) {
          CopyPenalty = 1;
          break;
        }
        auto It = OrderMap.find(&UseMI);
        if (It == OrderMap.end() || It->second >= SegmentEndOrder) {
          // Never hoist across a segment barrier (call/inlineasm/SP adjust).
          CopyPenalty = 1;
          break;
        }
        if (It->second > FirstMutA.OrderIdx) {
          if (isHoistablePureBaseAdd(UseMI, HeadReg, MBB)) {
            HoistCands.push_back(&UseMI);
          } else {
            CopyPenalty = 1;
            break;
          }
        }
      }

      if (CopyPenalty == 0)
        HoistPlans[S] = std::move(HoistCands);

      if (SavedOps <= CopyPenalty) {
        Active[S] = false;
        Converged = false;
      }
    }
  }

  // Step 5: Apply profitable streams in-place while preserving exact memory
  // instruction ordering and pure SSA invariants.
  bool Changed = false;
  SmallVector<MachineInstr *, 16> CandidateDeadDefs;
  SmallPtrSet<MachineInstr *, 16> CandidateDeadSet;

  SmallVector<MachineInstr *, 8> DeferredEraseTailMIs;

  for (unsigned S = 0; S < Streams.size(); ++S) {
    if (!Active[S])
      continue;
    const PostIncStream &St = Streams[S];
    unsigned FirstMutPos = findFirstMutPos(St);
    MachineInstr *FirstMutMI = Accs[St.Idxs[FirstMutPos]].MI;
    Register HeadReg = Accs[St.Idxs[0]].AddrReg;

    // Hoist sibling head adds before FirstMutMI to avoid a two-address copy
    // and enable 0-cycle WAR co-bundling (`adds pB = off, pA | ld [pA], d`).
    const unsigned FirstMutOrder = Accs[St.Idxs[FirstMutPos]].OrderIdx;
    for (MachineInstr *HoistMI : HoistPlans[S]) {
      if (ErasedMIs.contains(HoistMI) || HoistMI->getParent() != &MBB)
        continue;
      auto ItHoist = OrderMap.find(HoistMI);
      if (ItHoist != OrderMap.end() && ItHoist->second > FirstMutOrder &&
          ItHoist->second < SegmentEndOrder) {
        MBB.splice(FirstMutMI->getIterator(), &MBB, HoistMI->getIterator());
        ItHoist->second = FirstMutOrder;
        HoistMI->getOperand(2).setIsKill(false);
        MRI.clearKillFlags(HeadReg);
        ++NumHeadAddsHoisted;
      }
    }

    Register CurPtr = HeadReg;
    int64_t CurOff = Accs[St.Idxs[0]].Offset;

    for (unsigned K = 0; K < St.Idxs.size(); ++K) {
      MemAccess &A = Accs[St.Idxs[K]];
      if (K > 0 && A.AddrDefMI &&
          CandidateDeadSet.insert(A.AddrDefMI).second)
        CandidateDeadDefs.push_back(A.AddrDefMI);

      bool HasInc = false;
      bool IsTailIVStep = false;
      int64_t Delta = 0;
      if (K + 1 < St.Idxs.size()) {
        int64_t NextOff = Accs[St.Idxs[K + 1]].Offset;
        Delta = NextOff - CurOff;
        HasInc = (Delta != 0);
      } else if (St.TailIVMI) {
        Delta = St.TailIVOff - CurOff;
        HasInc = (Delta != 0);
        IsTailIVStep = HasInc;
      }

      if (!HasInc) {
        unsigned AddrOpIdx = getAddrOpIdx(A);
        MachineOperand &AddrMO = A.MI->getOperand(AddrOpIdx);
        if (AddrMO.getReg() != CurPtr) {
          AddrMO.setReg(CurPtr);
          AddrMO.setIsKill(false);
          MRI.clearKillFlags(CurPtr);
          Changed = true;
        }
        continue;
      }

      assert(isLegalStepDelta(A, Delta) &&
             "Post-inc delta must satisfy instruction immediate constraints");
      Register WbReg = MRI.createVirtualRegister(&IA64::GRRegClass);
      MachineInstr *OldMI = A.MI;
      MachineInstrBuilder MIB =
          BuildMI(MBB, OldMI->getIterator(), MIMetadata(*OldMI),
                  TII.get(A.PostIncOpc));
      if (A.IsLdfp) {
        const MachineOperand &F1MO = OldMI->getOperand(0);
        const MachineOperand &F2MO = OldMI->getOperand(1);
        MIB.addReg(F1MO.getReg(),
                   RegState::Define | getDeadRegState(F1MO.isDead()))
            .addReg(F2MO.getReg(),
                    RegState::Define | getDeadRegState(F2MO.isDead()))
            .addReg(WbReg, RegState::Define)
            .addReg(CurPtr)
            .addImm(A.LdfpIncRealOpc)
            .addReg(IA64::P0);
      } else if (A.IsLoad) {
        const MachineOperand &ValMO = OldMI->getOperand(0);
        MIB.addReg(ValMO.getReg(),
                   RegState::Define | getDeadRegState(ValMO.isDead()))
            .addReg(WbReg, RegState::Define)
            .addReg(CurPtr)
            .addImm(Delta)
            .addReg(IA64::P0);
      } else {
        const MachineOperand &ValMO = OldMI->getOperand(1);
        MIB.addReg(WbReg, RegState::Define)
            .addReg(CurPtr)
            .addReg(ValMO.getReg(), getUndefRegState(ValMO.isUndef()) |
                                        getKillRegState(ValMO.isKill()))
            .addImm(Delta)
            .addReg(IA64::P0);
      }
      MIB.cloneMemRefs(*OldMI);
      MIB.setMIFlags(OldMI->getFlags());

      MachineInstr *NewMI = MIB.getInstr();
      ErasedMIs.erase(NewMI);
      MRI.clearKillFlags(CurPtr);
      OrderMap.erase(OldMI);
      ErasedMIs.insert(OldMI);
      OldMI->eraseFromParent();
      A.MI = NewMI;
      OrderMap[NewMI] = A.OrderIdx;
      ++NumPostIncFolded;
      Changed = true;

      if (IsTailIVStep) {
        MachineInstr *TailMI = St.TailIVMI;
        Register OldTailReg = TailMI->getOperand(0).getReg();
        undefDebugUsesBefore(OldTailReg, MBB, A.OrderIdx, OrderMap, MRI);
        MRI.replaceRegWith(OldTailReg, WbReg);
        MRI.clearKillFlags(WbReg);
        DeferredEraseTailMIs.push_back(TailMI);
        ++NumTailIVFolded;
      }

      CurPtr = WbReg;
      CurOff += Delta;
    }
  }

  for (MachineInstr *TailMI : DeferredEraseTailMIs) {
    if (ErasedMIs.contains(TailMI))
      continue;
    OrderMap.erase(TailMI);
    ErasedMIs.insert(TailMI);
    TailMI->eraseFromParent();
  }

  // Step 6: Erase address-definition instructions that became completely dead
  // (plus any intermediate in-MBB sub-base address defs that cascade dead).
  SmallVector<MachineInstr *, 16> DeadWorklist(CandidateDeadDefs.begin(),
                                               CandidateDeadDefs.end());
  Changed |= eraseDeadAddrDefCascade(DeadWorklist, MBB, SegmentStartOrder,
                                     OrderMap, ErasedMIs, MRI);

  return Changed;
}

static bool foldPostIncInBlock(MachineBasicBlock &MBB, MachineFrameInfo &MFI,
                               const TargetInstrInfo &TII,
                               const TargetRegisterInfo *TRI,
                               MachineRegisterInfo &MRI,
                               bool CanAllocateEvenOdd, Align StackAlign,
                               bool HasReservedCallFrame) {
  if (MBB.size() < 2)
    return false;

  DenseMap<const MachineInstr *, unsigned> OrderMap;
  unsigned CurOrder = 0;
  for (const MachineInstr &MI : MBB)
    OrderMap[&MI] = CurOrder++;

  bool Changed = false;
  SmallPtrSet<const MachineInstr *, 16> ErasedMIs;
  SmallVector<BaseKey, 8> GroupOrder;
  DenseMap<BaseKey, SmallVector<MemAccess, 8>> Groups;
  DenseMap<BaseKey, SmallVector<TailAddCand, 4>> TailAddsByBase;
  unsigned SegmentStartOrder = 0;

  auto flushSegment = [&](unsigned SegmentEndOrder) {
    for (const BaseKey &BK : GroupOrder) {
      auto It = Groups.find(BK);
      if (It == Groups.end())
        continue;
      Changed |= pairFPLoadsInSegment(MBB, BK, SegmentStartOrder, It->second,
                                      OrderMap, ErasedMIs, MFI, TII, MRI,
                                      CanAllocateEvenOdd, StackAlign);
      ArrayRef<TailAddCand> TAdds;
      if (BK.isVReg()) {
        auto TIt = TailAddsByBase.find(BK.withIsLoad(true));
        if (TIt != TailAddsByBase.end())
          TAdds = TIt->second;
      }
      Changed |= processBaseGroup(MBB, BK, SegmentStartOrder, SegmentEndOrder,
                                  It->second, TAdds, OrderMap, ErasedMIs, TII,
                                  MRI);
    }
    GroupOrder.clear();
    Groups.clear();
    TailAddsByBase.clear();
  };

  // Snapshot instructions before iterating so in-place rewrites and erasures
  // inside flushSegment() never invalidate the outer block walk.
  SmallVector<MachineInstr *, 64> MIs;
  MIs.reserve(MBB.size());
  for (MachineInstr &MI : MBB)
    MIs.push_back(&MI);

  for (MachineInstr *MIPtr : MIs) {
    if (ErasedMIs.contains(MIPtr))
      continue;
    MachineInstr &MI = *MIPtr;
    if (MI.isDebugInstr() || MI.isPHI())
      continue;
    if (isSegmentBarrier(MI, TRI)) {
      unsigned BarrierOrder = OrderMap.lookup(&MI);
      flushSegment(BarrierOrder);
      SegmentStartOrder = BarrierOrder + 1;
      continue;
    }

    // Record pure `adds`/`addl` from a virtual base register as potential
    // tail-IV candidates for this segment.
    if (IA64PostIncFoldTailIV &&
        (MI.getOpcode() == IA64::ADDS || MI.getOpcode() == IA64::ADDL) &&
        MI.getNumOperands() >= 4 && MI.getOperand(0).isReg() &&
        MI.getOperand(0).getReg().isVirtual()) {
      BaseKey AddBase;
      int64_t AddOff = 0;
      if (matchInMBBAddrDef(&MI, MBB, SegmentStartOrder, OrderMap, MRI,
                            AddBase, AddOff) == StepKind::AddVReg) {
        TailAddsByBase[AddBase].push_back({&MI, OrderMap[&MI], AddOff});
      }
    }

    unsigned PostIncOpc = 0;
    bool IsLoad = false;
    Register AddrReg;
    bool AddrEqualsVal = false;
    if (!isEligibleMemOp(MI, MRI, PostIncOpc, IsLoad, AddrReg, AddrEqualsVal))
      continue;

    BaseKey BK;
    int64_t Off = 0;
    MachineInstr *ImmDef = nullptr;
    decomposeAddress(AddrReg, MBB, SegmentStartOrder, OrderMap, MFI, MRI,
                     HasReservedCallFrame, BK, Off, ImmDef);
    // Partition load streams and store streams separately so independent loads
    // are never serialized behind data-dependent stores and M0+M1 loads can
    // co-issue with M2+M3 stores in the same cycle.
    BK = BK.withIsLoad(IsLoad);

    auto &Vec = Groups[BK];
    if (Vec.empty())
      GroupOrder.push_back(BK);

    MemAccess Acc;
    Acc.MI = &MI;
    Acc.OrderIdx = OrderMap[&MI];
    Acc.PostIncOpc = PostIncOpc;
    Acc.IsLoad = IsLoad;
    Acc.AddrEqualsVal = AddrEqualsVal;
    Acc.Base = BK;
    Acc.Offset = Off;
    Acc.AddrReg = AddrReg;
    Acc.AddrDefMI = ImmDef;
    Vec.push_back(Acc);
  }

  flushSegment(CurOrder);
  return Changed;
}

static bool runIA64PostIncFold(MachineFunction &MF) {
  if (!EnableIA64PostIncFold || MF.getFunction().hasOptNone())
    return false;
  if (!MF.getProperties().hasIsSSA())
    return false;

  const IA64Subtarget &STI = MF.getSubtarget<IA64Subtarget>();
  const TargetInstrInfo &TII = *STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();
  MachineRegisterInfo &MRI = MF.getRegInfo();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  const Align StackAlign = STI.getFrameLowering()->getStackAlign();

  auto countAllocatable = [&](const TargetRegisterClass *RC) -> unsigned {
    unsigned Cnt = 0;
    for (MCPhysReg R : RC->getRegisters()) {
      if (!MRI.isReserved(R))
        ++Cnt;
    }
    return Cnt;
  };
  const bool CanAllocateEvenOdd =
      countAllocatable(&IA64::FR_EVENRegClass) >= 2 &&
      countAllocatable(&IA64::FR_ODDRegClass) >= 2;
  const bool HasReservedCallFrame =
      STI.getFrameLowering()->hasReservedCallFrame(MF);

  bool Changed = false;
  for (MachineBasicBlock &MBB : MF)
    Changed |= foldPostIncInBlock(MBB, MFI, TII, TRI, MRI, CanAllocateEvenOdd,
                                  StackAlign, HasReservedCallFrame);
  return Changed;
}

class IA64PostIncFoldLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64PostIncFoldLegacy() : MachineFunctionPass(ID) {
    initializeIA64PostIncFoldLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 SSA Dual-Stream Post-Increment Folding";
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    AU.addPreserved<MachineDominatorTreeWrapperPass>();
    AU.addPreserved<MachineLoopInfoWrapperPass>();
    AU.addPreserved<MachineBranchProbabilityInfoWrapperPass>();
    AU.addPreserved<MachineBlockFrequencyInfoWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setIsSSA();
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    return runIA64PostIncFold(MF);
  }
};

} // end anonymous namespace

char IA64PostIncFoldLegacy::ID = 0;

INITIALIZE_PASS(IA64PostIncFoldLegacy, DEBUG_TYPE,
                "IA-64 SSA Dual-Stream Post-Increment Folding", false, false)

FunctionPass *llvm::createIA64PostIncFoldPass() {
  return new IA64PostIncFoldLegacy();
}

PreservedAnalyses IA64PostIncFoldPass::run(MachineFunction &MF,
                                           MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  if (!runIA64PostIncFold(MF))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  PA.preserve<MachineDominatorTreeAnalysis>();
  PA.preserve<MachineLoopAnalysis>();
  PA.preserve<MachineBranchProbabilityAnalysis>();
  PA.preserve<MachineBlockFrequencyAnalysis>();
  return PA;
}
