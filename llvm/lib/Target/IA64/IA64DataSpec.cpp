//===-- IA64DataSpec.cpp - IA-64 Hardware ALAT Data Speculation -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements Intel Itanium (IA-64) hardware data speculation using the Advanced
// Load Address Table (ALAT) zero-recovery-block form (`ld*.a` + `ld*.c.clr`,
// Intel Itanium Architecture SDM Vol. 1 §4.4.5, Vol. 2 §4.4, Vol. 3):
//
//   - Runs post-RA after IA64ControlSpecPass and immediately before
//     PostMachineScheduler in both Legacy PM and LLVM 24 NPM.
//   - Hoists plain scalar non-volatile, non-atomic, non-post-increment loads
//     (`ld{1,2,4,8}`, `ldf{s,d,e,8}`) across 1..N intervening may-alias stores
//     within the same MBB as `ld*.a` / `ldf*.a`, replacing the original load
//     with `ld*.c.clr` / `ldf*.c.clr` (with `implicit $DstReg` use modeling the
//     ALAT live range from `ld*.a` to `ld*.c.clr`).
//   - On ALAT hit (no overlapping store), `ld*.c.clr` forwards in 0 cycles
//     (`RAW: NONE`) with zero recovery blocks and zero cold code bloat.
//   - On ALAT miss (aliased store), hardware transparently re-executes the load
//     from `[rAddr]` without branching.
//   - Optionally co-hoists a single pure `adds rAddr = imm14, rBase` address
//     calculation or renames a clobbered destination into a dead volatile
//     scratch register (`GR_SCRATCH` / `FR_SCRATCH`, delta-sof == 0).
//   - Enforces strict ALAT invariants: unmodified `rAddr`, `DstReg != AddrReg`,
//     no crossing calls/barriers/invala/alloc/inlineasm/ordered memory ops,
//     definite-alias rejection, and live ALAT entry budget <= 12.
//
//===----------------------------------------------------------------------===//

#include "IA64.h"
#include "IA64InstrInfo.h"
#include "IA64Subtarget.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Statistic.h"
#include "llvm/Analysis/AliasAnalysis.h"
#include "llvm/Analysis/MemoryLocation.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MFPropsModifier.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineFunctionAnalysisManager.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/MachinePassManager.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/IR/Function.h"
#include "llvm/InitializePasses.h"
#include "llvm/PassRegistry.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Debug.h"
#include <optional>

#define DEBUG_TYPE "ia64-data-spec"

STATISTIC(NumDataSpecLoadsHoisted,
          "Number of IA-64 scalar loads hoisted via ALAT ld*.a + ld*.c.clr");
STATISTIC(NumDataSpecFPLoadsHoisted,
          "Number of IA-64 FP loads hoisted via ALAT ldf*.a + ldf*.c.clr");
STATISTIC(NumDataSpecAddrHoisted,
          "Number of IA-64 adds address ops co-hoisted with ld*.a");
STATISTIC(NumDataSpecDstRenamed,
          "Number of IA-64 ALAT loads enabled via scratch DstReg renaming");

using namespace llvm;

static cl::opt<bool> EnableIA64DataSpec(
    "ia64-enable-data-spec", cl::init(true), cl::Hidden,
    cl::desc("Enable IA-64 hardware ALAT data speculation (ld*.a + ld*.c.clr)"));

static cl::opt<unsigned> MaxLiveALATEntries(
    "ia64-data-spec-max-live-alat", cl::init(12), cl::Hidden,
    cl::desc("Maximum concurrent live ALAT entries per MBB"));

static cl::opt<unsigned> MaxCrossedStores(
    "ia64-data-spec-max-crossed-stores", cl::init(4), cl::Hidden,
    cl::desc("Maximum intervening may-alias stores crossed by ld*.a"));

static cl::opt<unsigned> MaxDataSpecScanWindow(
    "ia64-data-spec-scan-window", cl::init(24), cl::Hidden,
    cl::desc("Maximum instructions scanned backward per data-spec candidate"));

namespace {

struct DataSpecOpcPair {
  unsigned AdvOpc;
  unsigned ChkClrOpc;
  bool IsFP;
};

/// Map plain non-post-inc scalar integer and FP loads to their matching
/// advanced (`ld*.a` / `ldf*.a`) and clearing check (`ld*.c.clr` / `ldf*.c.clr`)
/// opcodes while preserving cache hints (none / .nt1 / .nta).
std::optional<DataSpecOpcPair> getDataSpecOpcodes(unsigned Opc) {
  switch (Opc) {
#define IA64_DATA_SPEC_CASE(BASE, ISFP)                                        \
  case IA64::BASE:                                                             \
    return DataSpecOpcPair{IA64::BASE##_A, IA64::BASE##_C_CLR, ISFP};          \
  case IA64::BASE##_NT1:                                                       \
    return DataSpecOpcPair{IA64::BASE##_A_NT1, IA64::BASE##_C_CLR_NT1, ISFP};  \
  case IA64::BASE##_NTA:                                                       \
    return DataSpecOpcPair{IA64::BASE##_A_NTA, IA64::BASE##_C_CLR_NTA, ISFP};

  IA64_DATA_SPEC_CASE(LD1, false)
  IA64_DATA_SPEC_CASE(LD2, false)
  IA64_DATA_SPEC_CASE(LD4, false)
  IA64_DATA_SPEC_CASE(LD8, false)
  IA64_DATA_SPEC_CASE(LDFS, true)
  IA64_DATA_SPEC_CASE(LDFD, true)
  IA64_DATA_SPEC_CASE(LDF8, true)
  IA64_DATA_SPEC_CASE(LDFE, true)
#undef IA64_DATA_SPEC_CASE
  default:
    return std::nullopt;
  }
}

/// Return true for debug/position/CFI meta instructions that have no liveness
/// effect; keep `KILL` and `IMPLICIT_DEF` visible so `MachineVerifier`
/// liveness invariants are strictly respected.
bool isIgnorableMeta(const MachineInstr &MI) {
  return MI.isDebugInstr() ||
         (MI.isMetaInstruction() && !MI.isKill() && !MI.isImplicitDef());
}

bool isPseudoChkS(unsigned Opc) {
  switch (Opc) {
  case IA64::PSEUDO_CHK_S_INT:
  case IA64::PSEUDO_CHK_S_FP:
  case IA64::PSEUDO_CHK_S_CHAIN2_INT:
  case IA64::PSEUDO_CHK_S_CHAIN2_FP:
  case IA64::PSEUDO_CHK_S_GROUP_INT:
  case IA64::PSEUDO_CHK_S_GROUP_FP:
    return true;
  default:
    return false;
  }
}

bool hasVolatileOrAtomicMMO(const MachineInstr &MI) {
  for (const MachineMemOperand *MMO : MI.memoperands()) {
    if (MMO->isVolatile() || MMO->isAtomic())
      return true;
  }
  return false;
}

/// Instructions that an advanced load (`ld*.a`) must never cross.
bool isDataSpecBarrier(const MachineInstr &MI) {
  if (MI.isCall() || MI.isBranch() || MI.isReturn() || MI.isTerminator() ||
      MI.isInlineAsm() || MI.isPosition() || MI.isEHLabel() ||
      MI.getDesc().isTrap() || MI.hasUnmodeledSideEffects() ||
      MI.hasOrderedMemoryRef() || MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || hasVolatileOrAtomicMMO(MI))
    return true;

  unsigned Opc = MI.getOpcode();
  if (Opc == IA64::ALLOC || Opc == IA64::INVALA || Opc == IA64::INVALA_E_R ||
      Opc == IA64::INVALA_E_F || Opc == IA64::FLUSHRS || Opc == IA64::LOADRS ||
      Opc == IA64::STOP || Opc == IA64::MF || Opc == IA64::MF_A ||
      isPseudoChkS(Opc))
    return true;

  for (const MachineOperand &MO : MI.operands()) {
    if (MO.isRegMask())
      return true;
  }
  return false;
}

bool isUnpredicatedADDS(const MachineInstr &MI, MCRegister &Dst,
                        MCRegister &Base, int64_t &Imm) {
  if (MI.getOpcode() != IA64::ADDS || MI.getNumOperands() < 4)
    return false;
  if (MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy))
    return false;
  const MachineOperand &Op0 = MI.getOperand(0);
  const MachineOperand &Op1 = MI.getOperand(1);
  const MachineOperand &Op2 = MI.getOperand(2);
  const MachineOperand &Op3 = MI.getOperand(3);
  if (!Op0.isReg() || !Op0.isDef() || !Op0.getReg().isPhysical() ||
      !Op1.isImm() || !Op2.isReg() || !Op2.isUse() || Op2.isUndef() ||
      !Op2.getReg().isPhysical() || !Op3.isReg() || Op3.getReg() != IA64::P0)
    return false;
  MCRegister D = Op0.getReg().asMCReg();
  MCRegister B = Op2.getReg().asMCReg();
  if (D == IA64::R0 || B == IA64::R0 || D == B)
    return false;
  Dst = D;
  Base = B;
  Imm = Op1.getImm();
  return true;
}

struct ResolvedAddr {
  MCRegister AddrReg = IA64::NoRegister;
  MCRegister BaseReg = IA64::NoRegister;
  int64_t Offset = 0;
  unsigned Width = 0;
  MachineBasicBlock::const_iterator BaseDefIt;
  bool HasBaseOff = false;
};

/// Extract the physical base register and access width of \p MI, and optionally
/// resolve a reaching unpredicated `adds AddrReg = Imm14, BaseReg` within a
/// short backward window.
ResolvedAddr resolveMemAddr(const MachineInstr &MI,
                            MachineBasicBlock::const_iterator Begin,
                            const IA64InstrInfo *TII,
                            const TargetRegisterInfo *TRI) {
  ResolvedAddr Res;
  SmallVector<const MachineOperand *, 2> BaseOps;
  int64_t Off = 0;
  bool IsScal = false;
  LocationSize Width = LocationSize::beforeOrAfterPointer();
  if (!TII->getMemOperandsWithOffsetWidth(MI, BaseOps, Off, IsScal, Width) ||
      IsScal || BaseOps.size() != 1 || !BaseOps[0]->isReg() ||
      !BaseOps[0]->getReg().isPhysical() || !Width.hasValue())
    return Res;

  Res.AddrReg = BaseOps[0]->getReg().asMCReg();
  Res.BaseReg = Res.AddrReg;
  Res.Offset = Off;
  Res.Width = static_cast<unsigned>(Width.getValue());
  Res.BaseDefIt = MI.getIterator();
  Res.HasBaseOff = true;

  // Walk backward a few instructions to look through `adds AddrReg = imm, Base`.
  auto It = MI.getIterator();
  unsigned Steps = 0;
  while (It != Begin && Steps < 10) {
    --It;
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    ++Steps;
    if (It->modifiesRegister(Res.AddrReg, TRI)) {
      MCRegister D, B;
      int64_t Imm = 0;
      if (isUnpredicatedADDS(*It, D, B, Imm) && D == Res.AddrReg) {
        // Ensure B is not modified between *It and MI.
        bool BaseClobbered = false;
        for (auto CheckIt = std::next(It); CheckIt != MI.getIterator();
             ++CheckIt) {
          if (!CheckIt->isDebugInstr() && !CheckIt->isMetaInstruction() &&
              CheckIt->modifiesRegister(B, TRI)) {
            BaseClobbered = true;
            break;
          }
        }
        if (!BaseClobbered) {
          Res.BaseReg = B;
          Res.Offset += Imm;
          Res.BaseDefIt = It;
        }
      }
      break;
    }
  }
  return Res;
}

enum class MemAliasKind { Disjoint, MayAlias, DefiniteAlias };

bool byteRangesOverlap(int64_t OffA, int64_t SizeA, int64_t OffB,
                       int64_t SizeB) {
  if (SizeA <= 0 || SizeB <= 0)
    return true;
  if (OffA <= OffB)
    return (static_cast<uint64_t>(OffB) - static_cast<uint64_t>(OffA)) <
           static_cast<uint64_t>(SizeA);
  return (static_cast<uint64_t>(OffA) - static_cast<uint64_t>(OffB)) <
         static_cast<uint64_t>(SizeB);
}

/// Classify whether \p StoreMI and \p LoadMI are proven disjoint, definitely
/// aliasing (would guarantee an ALAT miss + replay), or genuinely may-alias.
MemAliasKind classifyStoreLoadAlias(const MachineInstr &StoreMI,
                                    const MachineInstr &LoadMI,
                                    const ResolvedAddr &LoadAddr,
                                    MachineBasicBlock::const_iterator Begin,
                                    BatchAAResults *BatchAA,
                                    const IA64InstrInfo *TII,
                                    const TargetRegisterInfo *TRI) {
  // 1. Disjointness check matching PostMachineScheduler (avoid wasting ALAT on
  // loads the scheduler already hoists for free).
  if (TII->areMemAccessesTriviallyDisjoint(StoreMI, LoadMI))
    return MemAliasKind::Disjoint;
  if (!StoreMI.mayAlias(BatchAA, LoadMI, /*UseTBAA=*/true))
    return MemAliasKind::Disjoint;

  // 2. MachineMemOperand definite-alias check (same FixedStack slot or IR
  // Value with overlapping offset, or AA MustAlias / PartialAlias).
  if (StoreMI.hasOneMemOperand() && LoadMI.hasOneMemOperand()) {
    const MachineMemOperand *MMOS = *StoreMI.memoperands_begin();
    const MachineMemOperand *MMOL = *LoadMI.memoperands_begin();
    const auto *PSVS =
        dyn_cast_or_null<FixedStackPseudoSourceValue>(MMOS->getPseudoValue());
    const auto *PSVL =
        dyn_cast_or_null<FixedStackPseudoSourceValue>(MMOL->getPseudoValue());
    if (PSVS && PSVL && PSVS->getFrameIndex() == PSVL->getFrameIndex()) {
      if (!MMOS->getSize().hasValue() || !MMOL->getSize().hasValue() ||
          byteRangesOverlap(MMOS->getOffset(),
                            static_cast<int64_t>(MMOS->getSize().getValue()),
                            MMOL->getOffset(),
                            static_cast<int64_t>(MMOL->getSize().getValue())))
        return MemAliasKind::DefiniteAlias;
      return MemAliasKind::Disjoint;
    }

    const Value *ValS = MMOS->getValue();
    const Value *ValL = MMOL->getValue();
    if (ValS && ValL) {
      if (ValS == ValL) {
        if (!MMOS->getSize().hasValue() || !MMOL->getSize().hasValue() ||
            byteRangesOverlap(
                MMOS->getOffset(),
                static_cast<int64_t>(MMOS->getSize().getValue()),
                MMOL->getOffset(),
                static_cast<int64_t>(MMOL->getSize().getValue())))
          return MemAliasKind::DefiniteAlias;
        return MemAliasKind::Disjoint;
      }
      if (BatchAA && MMOS->getOffset() == 0 && MMOL->getOffset() == 0 &&
          MMOS->getSize().hasValue() && MMOL->getSize().hasValue()) {
        MemoryLocation LocS(ValS, MMOS->getSize(), MMOS->getAAInfo());
        MemoryLocation LocL(ValL, MMOL->getSize(), MMOL->getAAInfo());
        AliasResult AR = BatchAA->alias(LocS, LocL);
        if (AR == AliasResult::NoAlias)
          return MemAliasKind::Disjoint;
        if (AR == AliasResult::MustAlias || AR == AliasResult::PartialAlias)
          return MemAliasKind::DefiniteAlias;
      }
    }
  }

  // 3. Physical register & `adds Base + Imm` address comparison.
  ResolvedAddr StoreAddr = resolveMemAddr(StoreMI, Begin, TII, TRI);
  if (StoreAddr.HasBaseOff && LoadAddr.HasBaseOff) {
    // Identical unmodified address register => guaranteed alias.
    if (StoreAddr.AddrReg == LoadAddr.AddrReg) {
      bool AddrMod = false;
      for (auto It = std::next(StoreMI.getIterator());
           It != LoadMI.getIterator(); ++It) {
        if (!It->isDebugInstr() && !It->isMetaInstruction() &&
            It->modifiesRegister(LoadAddr.AddrReg, TRI)) {
          AddrMod = true;
          break;
        }
      }
      if (!AddrMod)
        return MemAliasKind::DefiniteAlias;
    }

    // Same underlying base register via `adds` (unmodified across the span).
    if (StoreAddr.BaseReg == LoadAddr.BaseReg &&
        !StoreMI.modifiesRegister(StoreAddr.BaseReg, TRI)) {
      const auto EndIt = LoadMI.getParent()->end();
      auto isBaseModBeforeLoad = [&](MachineBasicBlock::const_iterator Start) {
        if (Start == LoadMI.getIterator())
          return false;
        for (auto It = std::next(Start);
             It != EndIt && It != LoadMI.getIterator(); ++It) {
          if (!isIgnorableMeta(*It) &&
              It->modifiesRegister(StoreAddr.BaseReg, TRI))
            return true;
        }
        return false;
      };
      if (!isBaseModBeforeLoad(StoreAddr.BaseDefIt) &&
          !isBaseModBeforeLoad(LoadAddr.BaseDefIt)) {
        if (byteRangesOverlap(StoreAddr.Offset, StoreAddr.Width,
                              LoadAddr.Offset, LoadAddr.Width))
          return MemAliasKind::DefiniteAlias;
        return MemAliasKind::Disjoint;
      }
    }
  }

  return MemAliasKind::MayAlias;
}

enum class ConsumerKind { None, CoIssuable, ImmediateWAW };

/// Classify the first in-MBB consumer of \p DstReg defined by \p LoadMI before
/// any unconditional redefinition, call, or control-flow boundary.
ConsumerKind classifyInMBBConsumer(const MachineInstr &LoadMI,
                                   MCRegister DstReg,
                                   const MachineBasicBlock &MBB,
                                   const TargetRegisterInfo *TRI) {
  unsigned Steps = 0;
  for (MachineBasicBlock::const_iterator It = std::next(LoadMI.getIterator()),
                                         End = MBB.end();
       It != End && Steps < 32; ++It) {
    if (It->isDebugInstr() || It->isMetaInstruction())
      continue;
    ++Steps;
    if (It->readsRegister(DstReg, TRI)) {
      // If the immediate consumer overwrites DstReg in place (e.g.
      // `adds r21 = 0x1e8, r21`), `ld*.c.clr r21` and the consumer have an
      // architectural WAW DV requiring `;;` unless DstReg is renamed.
      return It->modifiesRegister(DstReg, TRI) ? ConsumerKind::ImmediateWAW
                                               : ConsumerKind::CoIssuable;
    }
    if (It->modifiesRegister(DstReg, TRI))
      return ConsumerKind::None;
    if (It->isCall() || It->isBranch() || It->isReturn() || It->isTerminator())
      return ConsumerKind::None;
  }
  return ConsumerKind::None;
}

struct RenamePlan {
  MCRegister NewDst = IA64::NoRegister;
  MachineBasicBlock::iterator LastUseIt;
  MachineBasicBlock::iterator EndDbgIt;
  SmallVector<std::pair<MachineInstr *, unsigned>, 8> UseOps;
};

/// Attempt to rename \p DstReg (defined by \p LoadMI) to a dead volatile
/// scratch register (`GR_SCRATCH` or `FR_SCRATCH`, delta-sof == 0) across
/// `[HoistPos, LastUse]` when \p DstReg itself is touched in `[HoistPos, L)`.
std::optional<RenamePlan>
tryBuildScratchRenamePlan(MachineBasicBlock &MBB, MachineInstr &LoadMI,
                          MachineBasicBlock::iterator HoistPos,
                          MCRegister DstReg, MCRegister AddrReg,
                          MCRegister AddrBaseReg, bool IsFP,
                          const LivePhysRegs &LiveAfterL,
                          const LivePhysRegs &LiveOuts,
                          const SmallDenseMap<const MachineInstr *, MCRegister,
                                              16> &ActiveALAT,
                          const MachineRegisterInfo &MRI,
                          const IA64InstrInfo *TII,
                          const TargetRegisterInfo *TRI) {
  // Scan forward from LoadMI to collect all uses of DstReg until unconditional
  // redefinition or end of MBB. Abort immediately on any mid-block branch,
  // early exit, call, inline asm, or speculation check so a side-exit live-in
  // for DstReg is never silently dropped.
  SmallVector<std::pair<MachineInstr *, unsigned>, 8> UseOps;
  MachineBasicBlock::iterator LastUseIt = LoadMI.getIterator();
  MachineBasicBlock::iterator EndScanIt = MBB.end();
  bool Redefined = false;

  for (MachineBasicBlock::iterator It = std::next(LoadMI.getIterator()),
                                   End = MBB.end();
       It != End; ++It) {
    MachineInstr &U = *It;
    if (isIgnorableMeta(U))
      continue;

    if (U.isBranch() || U.isReturn() || U.isTerminator() || U.isCall() ||
        U.isInlineAsm() || isPseudoChkS(U.getOpcode())) {
      // If DstReg is not live-out of MBB and this exit/terminator does not
      // reference DstReg, we can safely stop at MBB exit (e.g. final
      // `PSEUDO_RET` reading only `r8`); however, mid-block conditional exits
      // or calls may still carry live-ins or clobber scratch regs.
      if (U.isCall() || U.isInlineAsm() || isPseudoChkS(U.getOpcode()) ||
          U.readsRegister(DstReg, TRI) || U.modifiesRegister(DstReg, TRI))
        return std::nullopt;
      if (LiveOuts.contains(DstReg))
        return std::nullopt;
      // Only allow reaching a single block-ending return/branch without an
      // intervening mid-block side exit.
      bool HasLaterNonMeta = false;
      for (auto NextIt = std::next(It); NextIt != End; ++NextIt) {
        if (!isIgnorableMeta(*NextIt)) {
          HasLaterNonMeta = true;
          break;
        }
      }
      if (HasLaterNonMeta)
        return std::nullopt;
      EndScanIt = It;
      break;
    }

    bool ReadsDst = U.readsRegister(DstReg, TRI);
    bool DefsDst = U.modifiesRegister(DstReg, TRI);

    if (ReadsDst || DefsDst) {
      // Reject KILL/IMPLICIT_DEF, pseudos, predicated instructions,
      // side-effecting ops, or ALAT check loads whose register bindings must
      // not be rewritten.
      if (U.isKill() || U.isImplicitDef() || U.isPseudo() ||
          U.hasUnmodeledSideEffects() || TII->isPredicated(U) ||
          IA64::isCheckLoad(U.getDesc().TSFlags))
        return std::nullopt;
    }

    if (ReadsDst) {
      for (unsigned OpIdx = 0, E = U.getNumOperands(); OpIdx < E; ++OpIdx) {
        const MachineOperand &MO = U.getOperand(OpIdx);
        if (!MO.isReg() || !MO.isUse() || !MO.getReg().isPhysical())
          continue;
        if (!TRI->regsOverlap(MO.getReg(), DstReg))
          continue;
        if (MO.isImplicit() || U.isRegTiedToDefOperand(OpIdx) ||
            OpIdx >= U.getDesc().getNumOperands())
          return std::nullopt;
        UseOps.emplace_back(&U, OpIdx);
      }
      LastUseIt = It;
    }

    if (DefsDst) {
      // Unpredicated redefinition ends LoadMI's DstReg live range here.
      Redefined = true;
      EndScanIt = It;
      break;
    }
  }

  if (UseOps.empty())
    return std::nullopt;
  if (!Redefined && LiveOuts.contains(DstReg))
    return std::nullopt;

  // Reject if a call, inline asm, branch, or control-spec check falls inside
  // [HoistPos, LastUse].
  auto EndRangeIt = std::next(LastUseIt);
  for (auto It = HoistPos; It != EndRangeIt; ++It) {
    if (It->isCall() || It->isInlineAsm() || It->isBranch() || It->isReturn() ||
        It->isTerminator() || isPseudoChkS(It->getOpcode()))
      return std::nullopt;
  }

  // Pick a volatile scratch register provably dead across [HoistPos, LastUse].
  const TargetRegisterClass &ScratchRC =
      IsFP ? IA64::FR_SCRATCHRegClass : IA64::GR_SCRATCHRegClass;
  for (MCPhysReg Cand : ScratchRC) {
    MCRegister CandReg(Cand);
    if (CandReg == DstReg || CandReg == AddrReg || CandReg == AddrBaseReg ||
        MRI.isReserved(CandReg))
      continue;
    // LiveAfterL is exact immediately after LoadMI (including all downstream
    // mid-block branch live-outs); if CandReg is neither live at LoadMI nor
    // read/written anywhere in [HoistPos, LastUse], it is dead across the
    // entire [HoistPos, LastUse] interval.
    if (LiveAfterL.contains(CandReg))
      continue;

    bool ConflictsALAT = false;
    for (const auto &Entry : ActiveALAT) {
      if (TRI->regsOverlap(Entry.second, CandReg)) {
        ConflictsALAT = true;
        break;
      }
    }
    if (ConflictsALAT)
      continue;

    bool TouchedInSpan = false;
    for (auto It = HoistPos; It != EndRangeIt; ++It) {
      if (isIgnorableMeta(*It))
        continue;
      if (It->readsRegister(CandReg, TRI) ||
          It->modifiesRegister(CandReg, TRI)) {
        TouchedInSpan = true;
        break;
      }
      for (const MachineOperand &MO : It->operands()) {
        if (MO.isRegMask() && MO.clobbersPhysReg(CandReg)) {
          TouchedInSpan = true;
          break;
        }
      }
      if (TouchedInSpan)
        break;
    }
    if (TouchedInSpan)
      continue;

    bool AllUsesAccept = true;
    for (auto [U, OpIdx] : UseOps) {
      const TargetRegisterClass *OpRC = TII->getRegClass(U->getDesc(), OpIdx);
      if (!OpRC || !OpRC->contains(CandReg)) {
        AllUsesAccept = false;
        break;
      }
    }
    if (!AllUsesAccept)
      continue;

    RenamePlan Plan;
    Plan.NewDst = CandReg;
    Plan.LastUseIt = LastUseIt;
    Plan.EndDbgIt = EndScanIt;
    Plan.UseOps = std::move(UseOps);
    return Plan;
  }

  return std::nullopt;
}

bool processBasicBlock(MachineBasicBlock &MBB, MachineFunction &MF,
                       BatchAAResults *BatchAA, const IA64InstrInfo *TII,
                       const TargetRegisterInfo *TRI) {
  if (MBB.size() < 4)
    return false;

  const MachineRegisterInfo &MRI = MF.getRegInfo();
  LivePhysRegs LiveOuts(*TRI);
  LiveOuts.addLiveOuts(MBB);

  LivePhysRegs LiveAfter(*TRI);
  LiveAfter.addLiveOuts(MBB);

  // Maps newly-inserted `ld*.a` instructions to their physical DstReg while
  // our backward walk is inside `(AdvMI, ChkMI)`.
  SmallDenseMap<const MachineInstr *, MCRegister, 16> ActiveALAT;
  bool Changed = false;

  for (auto It = MBB.end(); It != MBB.begin();) {
    --It;
    MachineInstr &MI = *It;

    if (isIgnorableMeta(MI))
      continue;

    // Conservative liveness update at mid-block branches / early returns:
    // stepping backward over a mid-block side exit must re-include successor
    // live-ins so a register live on the side-exit edge is never clobbered.
    auto stepBackwardSafe = [&](const MachineInstr &Inst) {
      if (Inst.isBranch() || Inst.isReturn() || Inst.isTerminator())
        LiveAfter.addLiveOuts(MBB);
      LiveAfter.stepBackward(Inst);
    };

    // Retire an ALAT entry we previously inserted once the backward walk passes
    // its advanced load.
    if (auto AIt = ActiveALAT.find(&MI); AIt != ActiveALAT.end()) {
      ActiveALAT.erase(AIt);
      stepBackwardSafe(MI);
      continue;
    }

    auto OpcPairOpt = getDataSpecOpcodes(MI.getOpcode());
    if (!OpcPairOpt || MI.getNumOperands() < 3 || MI.hasOrderedMemoryRef() ||
        MI.hasUnmodeledSideEffects() ||
        MI.getFlag(MachineInstr::FrameSetup) ||
        MI.getFlag(MachineInstr::FrameDestroy) || hasVolatileOrAtomicMMO(MI)) {
      stepBackwardSafe(MI);
      continue;
    }

    const DataSpecOpcPair OpcPair = *OpcPairOpt;
    const MachineOperand &DstMO = MI.getOperand(0);
    const MachineOperand &AddrMO = MI.getOperand(1);
    const MachineOperand &QPMO = MI.getOperand(2);

    // Restrict to unpredicated scalar loads with valid non-reserved physical
    // DstReg, defined physical AddrReg, and live destination.
    if (!DstMO.isReg() || !DstMO.isDef() || DstMO.isDead() ||
        !DstMO.getReg().isPhysical() || !AddrMO.isReg() || !AddrMO.isUse() ||
        AddrMO.isUndef() || !AddrMO.getReg().isPhysical() || !QPMO.isReg() ||
        QPMO.getReg() != IA64::P0) {
      stepBackwardSafe(MI);
      continue;
    }

    MCRegister DstReg = DstMO.getReg().asMCReg();
    MCRegister AddrReg = AddrMO.getReg().asMCReg();
    if (DstReg == IA64::R0 || DstReg == IA64::F0 || DstReg == IA64::F1 ||
        AddrReg == IA64::R0 || MRI.isReserved(DstReg) ||
        !LiveAfter.contains(DstReg)) {
      stepBackwardSafe(MI);
      continue;
    }

    // `ld*.a rD = [rD]` would clobber rAddr before `ld*.c.clr`; handle
    // self-overwriting loads (`ld rX = [rX]`) by requiring scratch DstReg
    // renaming so FinalDst != AddrReg.
    const bool MustRenameDst = (DstReg == AddrReg);

    // Enforce hardware ALAT live entry budget.
    if (ActiveALAT.size() >= MaxLiveALATEntries) {
      stepBackwardSafe(MI);
      continue;
    }

    // Require an in-MBB consumer before the next call/branch for integer loads
    // so we genuinely collapse `st -> ld -> use` into `[ld.a | st] ;;
    // [ld.c.clr | use]` (FP loads also hide 6-9 cycle L2D latency when
    // live-out).
    ConsumerKind CK = classifyInMBBConsumer(MI, DstReg, MBB, TRI);
    if (!OpcPair.IsFP && CK == ConsumerKind::None) {
      stepBackwardSafe(MI);
      continue;
    }

    ResolvedAddr LoadAddr = resolveMemAddr(MI, MBB.begin(), TII, TRI);

    // Scan backward to find intervening genuine may-alias store(s) and an
    // optional single `adds AddrReg = imm14, BaseReg` to co-hoist.
    MachineInstr *AddrDefMI = nullptr;
    MCRegister AddrBaseReg = IA64::NoRegister;
    MachineBasicBlock::iterator BestNoRenamePos = MBB.end();
    MachineBasicBlock::iterator BestRenamePos = MBB.end();
    bool DstTouchedSoFar = MustRenameDst;
    unsigned CrossedStores = 0;
    unsigned Scanned = 0;

    // Also reject if DstReg already holds an active ALAT entry at MI.
    bool DstInActiveALAT = false;
    for (const auto &Entry : ActiveALAT) {
      if (TRI->regsOverlap(Entry.second, DstReg)) {
        DstInActiveALAT = true;
        break;
      }
    }
    if (DstInActiveALAT)
      DstTouchedSoFar = true;

    for (auto ScanIt = It;
         ScanIt != MBB.begin() && Scanned < MaxDataSpecScanWindow;) {
      --ScanIt;
      MachineInstr &P = *ScanIt;
      if (isIgnorableMeta(P))
        continue;
      ++Scanned;

      if (isDataSpecBarrier(P))
        break;

      // Respect KILL / IMPLICIT_DEF liveness boundaries in the hoisted span.
      if (P.isKill() || P.isImplicitDef()) {
        if (P.readsRegister(AddrReg, TRI) || P.modifiesRegister(AddrReg, TRI) ||
            (AddrDefMI && P.modifiesRegister(AddrBaseReg, TRI)))
          break;
        if (P.readsRegister(DstReg, TRI) || P.modifiesRegister(DstReg, TRI))
          DstTouchedSoFar = true;
        continue;
      }

      // Check address register modification (allow at most one pure `adds`
      // before crossing any store so struct field loads `p->a = x; y = q->b`
      // can co-hoist `adds`).
      if (P.modifiesRegister(AddrReg, TRI)) {
        if (!AddrDefMI && CrossedStores == 0) {
          MCRegister D, B;
          int64_t Imm = 0;
          if (isUnpredicatedADDS(P, D, B, Imm) && D == AddrReg &&
              !MRI.isReserved(D) && B != DstReg) {
            AddrDefMI = &P;
            AddrBaseReg = B;
            if (P.readsRegister(DstReg, TRI) || P.modifiesRegister(DstReg, TRI))
              DstTouchedSoFar = true;
            continue;
          }
        }
        break;
      }

      // If co-hoisting `adds AddrReg = imm, AddrBaseReg`, neither AddrReg
      // (dead across [HoistPos, AddrDef)) nor AddrBaseReg (modified) may
      // conflict above AddrDefMI.
      if (AddrDefMI) {
        if (P.readsRegister(AddrReg, TRI) || P.modifiesRegister(AddrReg, TRI) ||
            P.modifiesRegister(AddrBaseReg, TRI))
          break;
      }

      if (P.readsRegister(DstReg, TRI) || P.modifiesRegister(DstReg, TRI))
        DstTouchedSoFar = true;

      if (P.mayStore()) {
        MemAliasKind AK = classifyStoreLoadAlias(P, MI, LoadAddr, MBB.begin(),
                                                 BatchAA, TII, TRI);
        if (AK == MemAliasKind::DefiniteAlias)
          break;
        if (AK == MemAliasKind::MayAlias) {
          if (CrossedStores >= MaxCrossedStores)
            break;
          ++CrossedStores;
          if (!DstTouchedSoFar)
            BestNoRenamePos = ScanIt;
          else
            BestRenamePos = ScanIt;
        }
      }
    }

    if (BestNoRenamePos == MBB.end() && BestRenamePos == MBB.end()) {
      stepBackwardSafe(MI);
      continue;
    }

    // Prefer hoisting across the earliest crossed store. When the first
    // consumer overwrites DstReg in place (ImmediateWAW), break the WAW DV via
    // scratch renaming so `ld*.c.clr NewDst` co-issues in 0 cycles with its
    // consumer; retry at BestNoRenamePos if renaming across BestRenamePos fails
    // due to a shorter scratch-free window.
    MachineBasicBlock::iterator BestHoistPos = BestNoRenamePos;
    MCRegister FinalDst = DstReg;
    std::optional<RenamePlan> Plan;
    if (BestRenamePos != MBB.end()) {
      Plan = tryBuildScratchRenamePlan(MBB, MI, BestRenamePos, DstReg, AddrReg,
                                       AddrBaseReg, OpcPair.IsFP, LiveAfter,
                                       LiveOuts, ActiveALAT, MRI, TII, TRI);
      if (Plan) {
        BestHoistPos = BestRenamePos;
        FinalDst = Plan->NewDst;
      }
    }
    if (!Plan && CK == ConsumerKind::ImmediateWAW &&
        BestNoRenamePos != MBB.end()) {
      Plan = tryBuildScratchRenamePlan(MBB, MI, BestNoRenamePos, DstReg,
                                       AddrReg, AddrBaseReg, OpcPair.IsFP,
                                       LiveAfter, LiveOuts, ActiveALAT, MRI,
                                       TII, TRI);
      if (Plan) {
        BestHoistPos = BestNoRenamePos;
        FinalDst = Plan->NewDst;
      }
    }
    if (!Plan && CK == ConsumerKind::ImmediateWAW && !OpcPair.IsFP) {
      stepBackwardSafe(MI);
      continue;
    }
    if (BestHoistPos == MBB.end()) {
      stepBackwardSafe(MI);
      continue;
    }

    // Final safety check: when co-hoisting AddrDefMI, make sure AddrBaseReg
    // != FinalDst.
    if (AddrDefMI && AddrBaseReg == FinalDst) {
      stepBackwardSafe(MI);
      continue;
    }

    // Perform the transformation:
    // 1. Optionally splice `adds AddrReg = imm, BaseReg` to BestHoistPos.
    if (AddrDefMI) {
      MBB.splice(BestHoistPos, &MBB, AddrDefMI->getIterator());
      // Clear any kill flag on BaseReg since it may still be read in the span.
      AddrDefMI->getOperand(2).setIsKill(false);
      ++NumDataSpecAddrHoisted;
    }

    // 2. Insert `ld*.a FinalDst = [AddrReg]` immediately before BestHoistPos.
    MachineInstr *AdvMI =
        BuildMI(MBB, BestHoistPos, MI.getDebugLoc(), TII->get(OpcPair.AdvOpc),
                FinalDst)
            .addReg(AddrReg)
            .addReg(IA64::P0)
            .cloneMemRefs(MI);

    // 3. Replace MI with `ld*.c.clr FinalDst = [AddrReg], implicit $FinalDst`.
    RegState AddrState = MustRenameDst ? RegState{} : getRegState(AddrMO);
    MachineInstr *ChkMI =
        BuildMI(MBB, It, MI.getDebugLoc(), TII->get(OpcPair.ChkClrOpc),
                FinalDst)
            .addReg(AddrReg, AddrState)
            .addReg(IA64::P0)
            .addReg(FinalDst, RegState::Implicit)
            .cloneMemRefs(MI);

    // 4. Apply scratch register rename to consumers (and intervening DBG_VALUE
    //    records) if needed.
    if (Plan) {
      for (auto [U, OpIdx] : Plan->UseOps) {
        MachineOperand &MO = U->getOperand(OpIdx);
        MO.setReg(FinalDst);
        MO.setIsKill(false);
      }
      for (auto DbgIt = std::next(It); DbgIt != Plan->EndDbgIt; ++DbgIt) {
        if (!DbgIt->isDebugValue())
          continue;
        for (MachineOperand &MO : DbgIt->debug_operands()) {
          if (MO.isReg() && MO.getReg() == DstReg)
            MO.setReg(FinalDst);
        }
      }
      LiveAfter.removeReg(DstReg);
      LiveAfter.addReg(FinalDst);
      ++NumDataSpecDstRenamed;
    }

    // Erase the original load and point It at ChkMI so stepping backward
    // updates LiveAfter over ChkMI cleanly.
    It = MBB.erase(It);
    --It;
    assert(&*It == ChkMI && "Expected iterator to point to inserted ld*.c.clr");

    ActiveALAT[AdvMI] = FinalDst;
    LiveAfter.stepBackward(*ChkMI);

    ++NumDataSpecLoadsHoisted;
    if (OpcPair.IsFP)
      ++NumDataSpecFPLoadsHoisted;
    Changed = true;
  }

  return Changed;
}

bool runIA64DataSpec(MachineFunction &MF, AAResults *AA) {
  if (!EnableIA64DataSpec)
    return false;
  if (MF.getFunction().hasOptNone() || MF.getFunction().hasOptSize() ||
      MF.getFunction().hasMinSize() ||
      MF.getFunction().hasFnAttribute(Attribute::Naked))
    return false;

  const auto &STI = MF.getSubtarget<IA64Subtarget>();
  const IA64InstrInfo *TII = STI.getInstrInfo();
  const TargetRegisterInfo *TRI = STI.getRegisterInfo();

  std::optional<BatchAAResults> BatchAA;
  if (AA)
    BatchAA.emplace(*AA);
  BatchAAResults *BAAPtr = BatchAA ? &*BatchAA : nullptr;

  bool Changed = false;
  for (MachineBasicBlock &MBB : MF)
    Changed |= processBasicBlock(MBB, MF, BAAPtr, TII, TRI);

  return Changed;
}

class IA64DataSpecLegacy : public MachineFunctionPass {
public:
  static char ID;

  IA64DataSpecLegacy() : MachineFunctionPass(ID) {
    initializeIA64DataSpecLegacyPass(*PassRegistry::getPassRegistry());
  }

  StringRef getPassName() const override {
    return "IA-64 hardware ALAT data speculation pass";
  }

  MachineFunctionProperties getRequiredProperties() const override {
    return MachineFunctionProperties().setNoVRegs();
  }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    AU.addRequired<AAResultsWrapperPass>();
    AU.addPreserved<AAResultsWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (skipFunction(MF.getFunction()))
      return false;
    auto *AA = &getAnalysis<AAResultsWrapperPass>().getAAResults();
    return runIA64DataSpec(MF, AA);
  }
};

} // end anonymous namespace

char IA64DataSpecLegacy::ID = 0;

INITIALIZE_PASS_BEGIN(IA64DataSpecLegacy, "ia64-data-spec",
                      "IA-64 hardware ALAT data speculation pass", false, false)
INITIALIZE_PASS_DEPENDENCY(AAResultsWrapperPass)
INITIALIZE_PASS_END(IA64DataSpecLegacy, "ia64-data-spec",
                    "IA-64 hardware ALAT data speculation pass", false, false)

FunctionPass *llvm::createIA64DataSpecPass() {
  return new IA64DataSpecLegacy();
}

PreservedAnalyses IA64DataSpecPass::run(MachineFunction &MF,
                                        MachineFunctionAnalysisManager &MFAM) {
  MFPropsModifier _(*this, MF);
  auto &FAM = MFAM.getResult<FunctionAnalysisManagerMachineFunctionProxy>(MF)
                  .getManager();
  auto *AA = &FAM.getResult<AAManager>(MF.getFunction());
  if (!runIA64DataSpec(MF, AA))
    return PreservedAnalyses::all();
  auto PA = getMachineFunctionPassPreservedAnalyses();
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
