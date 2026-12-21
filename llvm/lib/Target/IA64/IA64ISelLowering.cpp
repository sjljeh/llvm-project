//===-- IA64ISelLowering.cpp - IA-64 DAG Lowering Implementation ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements the IA-64 (Intel Itanium) SelectionDAG lowering, Intel SCRA
// calling convention (Windows PE/COFF LLP64 and Linux ELF64 LP64), varargs
// homing, byval aggregate splitting, dynamic stack allocation, TLS access,
// integer multiply strength reduction via shladd, and comparison lowering.
//
//===----------------------------------------------------------------------===//

#include "IA64ISelLowering.h"
#include "IA64.h"
#include "IA64MachineFunctionInfo.h"
#include "IA64RegisterInfo.h"
#include "IA64Subtarget.h"
#include "IA64TargetMachine.h"
#include "IA64TargetObjectFile.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/CodeGen/CallingConvLower.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineJumpTableInfo.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/TargetLoweringObjectFileImpl.h"
#include "llvm/IR/CallingConv.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/EHPersonalities.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalValue.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/IntrinsicsIA64.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/Type.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <cstdint>
#include <limits>

#define DEBUG_TYPE "ia64-lower"

using namespace llvm;

static cl::opt<bool> IA64AvoidStraightLinePostIncLoad(
    "ia64-avoid-straight-line-postinc-load", cl::init(true), cl::Hidden,
    cl::desc("Avoid folding post-increment loads when the incremented pointer "
             "only feeds loads in the same basic block"));

static cl::opt<bool> IA64AvoidStraightLinePostIncStore(
    "ia64-avoid-straight-line-postinc-store", cl::init(true), cl::Hidden,
    cl::desc("Avoid folding single-stream post-increment stores on straight-line "
             "multi-store bursts so IA64PostIncFold can emit dual-stream "
             "post-increment"));

static cl::opt<unsigned> IA64MinJumpTableEntries(
    "ia64-min-jump-table-entries", cl::init(6), cl::Hidden,
    cl::desc("Minimum number of switch cases before IA-64 emits an indirect "
             "jump table (use this flag to override down to 4 on IA-64)"));

//===----------------------------------------------------------------------===//
// Intel SCRA Calling Convention Helpers (invoked by IA64GenCallingConv.inc)
//===----------------------------------------------------------------------===//

namespace {

static constexpr MCPhysReg IA64IntArgRegs[8] = {
    IA64::R32, IA64::R33, IA64::R34, IA64::R35,
    IA64::R36, IA64::R37, IA64::R38, IA64::R39};

static constexpr MCPhysReg IA64FPArgRegs[8] = {
    IA64::F8,  IA64::F9,  IA64::F10, IA64::F11,
    IA64::F12, IA64::F13, IA64::F14, IA64::F15};

struct IA64ByValInfo {
  unsigned ValNo = 0;
  unsigned FirstRegSlot = 0;
  unsigned NumRegSlots = 0;
  unsigned StackOffset = 0;
  unsigned Size = 0;
  Align Alignment = Align(8);
};

struct IA64F80GRPairInfo {
  unsigned ValNo = 0;
  unsigned FirstRegSlot = 0;
  MCRegister ShadowFReg;
};

/// Extended CCState tracking per-argument fixed/variadic status, HFA float
/// slot packing (consecutive f32 elements of the same OrigArgIndex share an
/// 8-byte parameter slot), byval register/stack straddling metadata, GR-pair
/// f80 metadata, and variadic/unprototyped shadow FP argument registers.
class IA64CCState : public CCState {
  bool CurrentArgFixed = true;
  unsigned CurrentOrigArgIndex = ~0U;
  unsigned CurrentPartOffset = 0;
  unsigned LastF32OrigArgIndex = ~0U;
  unsigned LastF32Slot = ~0U;
  SmallVector<IA64ByValInfo, 4> ByValInfos;
  SmallVector<IA64F80GRPairInfo, 4> F80GRPairInfos;
  SmallVector<std::pair<unsigned, MCRegister>, 8> VarArgFPShadows;
  SmallVector<unsigned, 8> UpperHalfF32ValNos;

public:
  IA64CCState(CallingConv::ID CC, bool IsVarArg, MachineFunction &MF,
              SmallVectorImpl<CCValAssign> &Locs, LLVMContext &Context)
      : CCState(CC, IsVarArg, MF, Locs, Context) {}

  void setArgContext(bool IsFixed, unsigned OrigArgIdx, unsigned PartOff) {
    CurrentArgFixed = IsFixed;
    CurrentOrigArgIndex = OrigArgIdx;
    CurrentPartOffset = PartOff;
  }

  bool isCurrentArgFixed() const { return CurrentArgFixed; }
  unsigned getCurrentOrigArgIndex() const { return CurrentOrigArgIndex; }
  unsigned getCurrentPartOffset() const { return CurrentPartOffset; }

  bool sharesHalfSlotWithPrevF32() const {
    return CurrentOrigArgIndex != ~0U &&
           CurrentOrigArgIndex == LastF32OrigArgIndex;
  }

  void recordF32Slot(unsigned Slot) {
    LastF32OrigArgIndex = CurrentOrigArgIndex;
    LastF32Slot = Slot;
  }

  void resetF32Slot() {
    LastF32OrigArgIndex = ~0U;
    LastF32Slot = ~0U;
  }

  unsigned getLastF32Slot() const { return LastF32Slot; }

  void addByValInfo(const IA64ByValInfo &Info) { ByValInfos.push_back(Info); }

  const IA64ByValInfo *findByValInfo(unsigned ValNo) const {
    for (const IA64ByValInfo &Info : ByValInfos)
      if (Info.ValNo == ValNo)
        return &Info;
    return nullptr;
  }

  void addF80GRPairInfo(const IA64F80GRPairInfo &Info) {
    F80GRPairInfos.push_back(Info);
  }

  const IA64F80GRPairInfo *findF80GRPairInfo(unsigned ValNo) const {
    for (const IA64F80GRPairInfo &Info : F80GRPairInfos)
      if (Info.ValNo == ValNo)
        return &Info;
    return nullptr;
  }

  void addVarArgFPShadow(unsigned ValNo, MCRegister FReg) {
    VarArgFPShadows.push_back({ValNo, FReg});
  }

  MCRegister findVarArgFPShadow(unsigned ValNo) const {
    for (const auto &[V, FReg] : VarArgFPShadows)
      if (V == ValNo)
        return FReg;
    return MCRegister();
  }

  void addUpperHalfF32(unsigned ValNo) { UpperHalfF32ValNos.push_back(ValNo); }

  bool isUpperHalfF32(unsigned ValNo) const {
    for (unsigned V : UpperHalfF32ValNos)
      if (V == ValNo)
        return true;
    return false;
  }
};

} // end anonymous namespace

bool llvm::CC_IA64_ByVal(unsigned ValNo, MVT ValVT, MVT LocVT,
                         CCValAssign::LocInfo LocInfo, ISD::ArgFlagsTy ArgFlags,
                         CCState &State) {
  auto &IA64State = static_cast<IA64CCState &>(State);
  IA64State.resetF32Slot();

  unsigned Size = ArgFlags.getByValSize();
  Align ByValAlign = std::max(Align(8), ArgFlags.getNonZeroByValAlign());

  // 16-byte aligned aggregates must begin on an even parameter slot or a
  // 16-byte aligned stack slot (Intel SCRA §8.5.4).
  unsigned NextSlot = State.getFirstUnallocated(IA64IntArgRegs);
  if (ByValAlign >= Align(16)) {
    if (NextSlot < 8) {
      if (NextSlot & 1U) {
        State.AllocateReg(IA64IntArgRegs[NextSlot]);
        ++NextSlot;
      }
    } else {
      State.AllocateStack(0, Align(16));
    }
  }

  unsigned TotalSlots = (Size + 7U) / 8U;
  unsigned RegSlots = (NextSlot < 8) ? std::min(TotalSlots, 8U - NextSlot) : 0;
  for (unsigned I = 0; I < RegSlots; ++I)
    State.AllocateReg(IA64IntArgRegs[NextSlot + I]);

  unsigned StackSlots = TotalSlots - RegSlots;
  unsigned StackBytes = StackSlots * 8U;
  // When straddling from slot 7 into memory, the memory tail begins directly
  // at stack offset 0 ([entry_sp + 16]) with 8-byte alignment.
  Align StackAlign = (RegSlots > 0) ? Align(8) : ByValAlign;
  unsigned StackOff = State.AllocateStack(StackBytes, StackAlign);

  IA64State.addByValInfo(
      {ValNo, NextSlot, RegSlots, StackOff, Size, ByValAlign});
  State.addLoc(CCValAssign::getMem(ValNo, ValVT, StackOff, LocVT, LocInfo));
  return true;
}

bool llvm::CC_IA64_AlignEvenSlot(unsigned ValNo, MVT ValVT, MVT LocVT,
                                 CCValAssign::LocInfo LocInfo,
                                 ISD::ArgFlagsTy ArgFlags, CCState &State) {
  auto &IA64State = static_cast<IA64CCState &>(State);
  IA64State.resetF32Slot();

  // Only align on the first part (PartOffset == 0) of a 16-byte aligned arg.
  if (IA64State.getCurrentPartOffset() != 0 ||
      ArgFlags.getNonZeroOrigAlign() < Align(16))
    return false;

  unsigned NextSlot = State.getFirstUnallocated(IA64IntArgRegs);
  if (NextSlot < 8) {
    if (NextSlot & 1U)
      State.AllocateReg(IA64IntArgRegs[NextSlot]);
  } else {
    State.AllocateStack(0, Align(16));
  }
  return false;
}

bool llvm::CC_IA64_AssignFP(unsigned ValNo, MVT ValVT, MVT LocVT,
                            CCValAssign::LocInfo LocInfo,
                            ISD::ArgFlagsTy ArgFlags, CCState &State) {
  auto &IA64State = static_cast<IA64CCState &>(State);
  bool IsFixed = IA64State.isCurrentArgFixed();
  unsigned NextSlot = State.getFirstUnallocated(IA64IntArgRegs);

  // Extended precision f80 (ELF long double) is 16-byte aligned and consumes
  // two consecutive even-aligned parameter slots.
  if (ValVT == MVT::f80) {
    IA64State.resetF32Slot();
    if (NextSlot < 8 && (NextSlot & 1U)) {
      State.AllocateReg(IA64IntArgRegs[NextSlot]);
      ++NextSlot;
    }
    if (NextSlot + 2 <= 8) {
      if (IsFixed) {
        if (MCRegister FReg = State.AllocateReg(IA64FPArgRegs)) {
          State.AllocateReg(IA64IntArgRegs[NextSlot]);
          State.AllocateReg(IA64IntArgRegs[NextSlot + 1]);
          State.addLoc(
              CCValAssign::getReg(ValNo, ValVT, FReg, LocVT, LocInfo));
          return true;
        }
      }
      // Per Intel SCRA §8.5.3 / §8.5.7, variadic or FP-exhausted f80 within
      // slots 0..6 is passed as a 16-byte IEEE extended image in the even-
      // aligned GR pair (R{32+2k}:R{32+2k+1} / OUT{2k}:OUT{2k+1}). For
      // !IsFixed calls, also pass in the next available F8..F15 for
      // unprototyped K&R callees.
      MCRegister LoReg = State.AllocateReg(IA64IntArgRegs[NextSlot]);
      MCRegister HiReg = State.AllocateReg(IA64IntArgRegs[NextSlot + 1]);
      assert(LoReg && HiReg && "Expected even-aligned IA-64 GR pair for f80");
      (void)HiReg;
      MCRegister ShadowFReg =
          IsFixed ? MCRegister() : State.AllocateReg(IA64FPArgRegs);
      IA64State.addF80GRPairInfo({ValNo, NextSlot, ShadowFReg});
      State.addLoc(CCValAssign::getCustomReg(ValNo, ValVT, LoReg, MVT::i64,
                                             CCValAssign::Full));
      return true;
    }
    if (NextSlot < 8)
      State.AllocateReg(IA64IntArgRegs[NextSlot]);
    return false;
  }

  // Consecutive f32 elements of the same HFA aggregate pack two floats per
  // 8-byte parameter slot (Intel SCRA §8.5.3), both in registers and on stack.
  if (ValVT == MVT::f32 && IsFixed && IA64State.sharesHalfSlotWithPrevF32()) {
    unsigned SharedSlot = IA64State.getLastF32Slot();
    IA64State.resetF32Slot();
    if (SharedSlot < 8) {
      if (MCRegister FReg = State.AllocateReg(IA64FPArgRegs)) {
        State.addLoc(CCValAssign::getReg(ValNo, ValVT, FReg, LocVT, LocInfo));
        return true;
      }
      // F8..F15 exhausted while still sharing 8-byte parameter slot
      // SharedSlot (< 8): pack this second f32 into the upper 32 bits
      // (bits 63:32) of IA64IntArgRegs[SharedSlot] (Intel SCRA §8.5.3).
      IA64State.addUpperHalfF32(ValNo);
      State.addLoc(CCValAssign::getCustomReg(
          ValNo, ValVT, IA64IntArgRegs[SharedSlot], MVT::i64,
          CCValAssign::BCvt));
      return true;
    } else {
      // Second float in an 8-byte stack slot for a stack-overflowing float HFA.
      unsigned Off = State.AllocateStack(4, Align(4));
      State.addLoc(CCValAssign::getMem(ValNo, ValVT, Off, LocVT, LocInfo));
      return true;
    }
  }

  IA64State.resetF32Slot();

  // Only parameters within the 8-slot parameter window (slots 0..7) use
  // registers; once slot 8 is reached, ALL subsequent FP args go on stack
  // even if F8..F15 still have unallocated registers!
  if (NextSlot < 8) {
    if (!IsFixed) {
      // Per Intel SCRA §8.5.7, variadic/unprototyped FP arguments in slots
      // 0..7 are passed in the integer slot R32..R39 (OUT0..OUT7) AND in the
      // next available FP register F8..F15 so both prototyped variadic callees
      // and unprototyped K&R callees receive the argument correctly.
      MCRegister IntReg = State.AllocateReg(IA64IntArgRegs[NextSlot]);
      assert(IntReg && "Expected unallocated IA-64 integer arg slot");
      if (MCRegister ShadowFReg = State.AllocateReg(IA64FPArgRegs))
        IA64State.addVarArgFPShadow(ValNo, ShadowFReg);
      State.addLoc(CCValAssign::getReg(ValNo, ValVT, IntReg, MVT::i64,
                                       CCValAssign::BCvt));
      return true;
    }

    if (MCRegister FReg = State.AllocateReg(IA64FPArgRegs)) {
      State.AllocateReg(IA64IntArgRegs[NextSlot]);
      if (ValVT == MVT::f32)
        IA64State.recordF32Slot(NextSlot);
      State.addLoc(CCValAssign::getReg(ValNo, ValVT, FReg, LocVT, LocInfo));
      return true;
    }

    // All 8 FP registers (F8..F15) exhausted while still within slots 0..7
    // (Intel SCRA §8.5.3): pass in the corresponding integer parameter slot.
    // Record the slot for f32 so a subsequent HFA float packs into bits 63:32.
    MCRegister IntReg = State.AllocateReg(IA64IntArgRegs[NextSlot]);
    assert(IntReg && "Expected unallocated IA-64 integer arg slot");
    if (ValVT == MVT::f32)
      IA64State.recordF32Slot(NextSlot);
    State.addLoc(CCValAssign::getReg(ValNo, ValVT, IntReg, MVT::i64,
                                     CCValAssign::BCvt));
    return true;
  }

  // Stack-overflowing float arguments begin on an 8-byte boundary; recording
  // slot 8 allows a second consecutive f32 from the same HFA OrigArgIndex to
  // pack into the upper 4 bytes via sharesHalfSlotWithPrevF32() above.
  if (ValVT == MVT::f32 && IsFixed) {
    unsigned Off = State.AllocateStack(4, Align(8));
    IA64State.recordF32Slot(8);
    State.addLoc(CCValAssign::getMem(ValNo, ValVT, Off, LocVT, LocInfo));
    return true;
  }

  return false;
}

#define GET_CALLING_CONV_IMPL
#include "IA64GenCallingConv.inc"

//===----------------------------------------------------------------------===//
// Helper Utilities
//===----------------------------------------------------------------------===//

static Register addLiveInReg(MachineFunction &MF, MCRegister PReg,
                             const TargetRegisterClass *RC) {
  assert(RC->contains(PReg) && "Physical register not in register class");
  Register VReg = MF.getRegInfo().createVirtualRegister(RC);
  MF.getRegInfo().addLiveIn(PReg, VReg);
  return VReg;
}

static bool isSmallCOFFGlobal(const GlobalValue *GV, const TargetMachine &TM) {
  if (TM.getCodeModel() == CodeModel::Large)
    return false;
  const auto *GVar = dyn_cast<GlobalVariable>(GV);
  if (!GVar || GVar->isThreadLocal() || GVar->hasDLLImportStorageClass() ||
      GVar->hasExternalWeakLinkage())
    return false;
  if (GVar->hasSection()) {
    if (GVar->hasComdat())
      return false;
    StringRef Sec = GVar->getSection();
    return Sec == ".sdata" || Sec == ".srdata" || Sec == ".srodata" ||
           Sec == ".sbss";
  }
  AttributeSet Attrs = GVar->getAttributes();
  if (Attrs.hasAttribute("bss-section") || Attrs.hasAttribute("data-section") ||
      Attrs.hasAttribute("relro-section") ||
      Attrs.hasAttribute("rodata-section"))
    return false;
  if (!GVar->hasInitializer())
    return false;
  if (GVar->isConstant() && GVar->getInitializer()->needsRelocation())
    return false;
  const auto *TLOF = static_cast<const IA64WinCOFFTargetObjectFile *>(
      TM.getObjFileLowering());
  if (!TLOF)
    return false;
  if (GVar->hasComdat())
    return TLOF->isSmallReadOnlyComdat(GVar);
  if (!GVar->isStrongDefinitionForLinker())
    return false;
  return TLOF->isGlobalInSmallSection(GVar, TM);
}

static MCRegister mapInRegToOutReg(MCRegister Reg) {
  if (Reg >= IA64::R32 && Reg <= IA64::R39)
    return IA64::OUT0 + (Reg - IA64::R32);
  return Reg;
}

/// Return true if every underlying object of \p V is provably immutable in
/// LLVM IR (a Function or constant GlobalVariable), so loading its 16-byte
/// `{ EntryVA, CalleeGP }` procedure descriptor is unconditionally invariant.
static bool isProvablyImmutableDescriptor(const Value *V) {
  if (!V)
    return false;
  SmallVector<const Value *, 4> Objs;
  getUnderlyingObjects(V, Objs);
  if (Objs.empty())
    return false;
  for (const Value *Obj : Objs) {
    if (isa<Function>(Obj))
      continue;
    if (const auto *GV = dyn_cast<GlobalVariable>(Obj); GV && GV->isConstant())
      continue;
    return false;
  }
  return true;
}

/// Return true if \p V (or any of its underlying objects) may refer to a
/// locally constructed or mutated function descriptor (alloca, call-allocated
/// trampoline, inttoptr, non-constant global, or any pointer with a write or
/// data-escape use in IR). Used as a defense-in-depth guard even when
/// `+invariant-function-descriptors` is enabled.
static bool mayBeLocallyConstructedDescriptor(const Value *V) {
  if (!V)
    return true;
  SmallVector<const Value *, 4> Objs;
  getUnderlyingObjects(V, Objs);
  if (Objs.empty())
    return true;

  auto hasWriteOrDataEscapeUse = [](const Value *Root) -> bool {
    SmallVector<const Value *, 8> Worklist{Root};
    SmallPtrSet<const Value *, 16> Visited{Root};
    while (!Worklist.empty() && Visited.size() <= 32) {
      const Value *Cur = Worklist.pop_back_val();
      // A nullable select/PHI can expose ConstantData as an underlying object.
      // Such constants have no use-list; conservatively reject invariance.
      if (!Cur->hasUseList())
        return true;
      for (const Use &U : Cur->uses()) {
        const User *Usr = U.getUser();
        if (isa<StoreInst>(Usr) || isa<AtomicRMWInst>(Usr) ||
            isa<AtomicCmpXchgInst>(Usr) || isa<MemIntrinsic>(Usr) ||
            isa<PtrToIntOperator>(Usr))
          return true;
        if (const auto *CB = dyn_cast<CallBase>(Usr)) {
          if (!CB->isCallee(&U))
            return true;
          continue;
        }
        if (isa<GEPOperator>(Usr) || isa<BitCastOperator>(Usr) ||
            isa<AddrSpaceCastOperator>(Usr) || isa<PHINode>(Usr) ||
            isa<SelectInst>(Usr)) {
          if (Visited.insert(Usr).second)
            Worklist.push_back(Usr);
        }
      }
    }
    return Visited.size() > 32;
  };

  if (hasWriteOrDataEscapeUse(V))
    return true;

  for (const Value *Obj : Objs) {
    if (isa<Function>(Obj))
      continue;
    if (const auto *GV = dyn_cast<GlobalVariable>(Obj)) {
      if (GV->isConstant())
        continue;
      return true;
    }
    if (isa<AllocaInst>(Obj) || isa<CallBase>(Obj) ||
        Operator::getOpcode(Obj) == Instruction::IntToPtr ||
        isa<GEPOperator>(Obj) || isa<BitCastOperator>(Obj) ||
        isa<AddrSpaceCastOperator>(Obj) || isa<ConstantExpr>(Obj))
      return true;
    if (Obj != V && hasWriteOrDataEscapeUse(Obj))
      return true;
  }
  return false;
}

//===----------------------------------------------------------------------===//
// IA64TargetLowering Constructor & Target Queries
//===----------------------------------------------------------------------===//

IA64TargetLowering::IA64TargetLowering(const TargetMachine &TM,
                                       const IA64Subtarget &STI)
    : TargetLowering(TM, STI), Subtarget(STI) {
  // Architectural register classes.
  addRegisterClass(MVT::i64, &IA64::GRRegClass);
  addRegisterClass(MVT::v8i8, &IA64::GRRegClass);
  addRegisterClass(MVT::v4i16, &IA64::GRRegClass);
  addRegisterClass(MVT::v2i32, &IA64::GRRegClass);
  addRegisterClass(MVT::f32, &IA64::FRRegClass);
  addRegisterClass(MVT::f64, &IA64::FRRegClass);
  if (STI.isTargetELF())
    addRegisterClass(MVT::f80, &IA64::FRRegClass);
  // Use PR_NO0 for i1 so virtual predicate values can never be allocated to p0.
  addRegisterClass(MVT::i1, &IA64::PR_NO0RegClass);

  computeRegisterProperties(STI.getRegisterInfo());

  setBooleanContents(ZeroOrOneBooleanContent);
  setBooleanVectorContents(ZeroOrOneBooleanContent);
  setMinFunctionAlignment(Align(16));
  setPrefFunctionAlignment(Align(16));
  setMinStackArgumentAlignment(Align(8));
  setStackPointerRegisterToSaveRestore(IA64::R12);
  setSchedulingPreference(Sched::ILP);

  // Support atomic operations up to 64 bits (cmpxchg1/2/4/8, xchg1/2/4/8, mf).
  setMaxAtomicSizeInBitsSupported(64);
  setMinCmpXchgSizeInBits(8);

  // Integer operations on MVT::i64.
  setOperationAction(ISD::MUL, MVT::i64, Custom);
  setOperationAction(ISD::MULHS, MVT::i64, Legal);
  setOperationAction(ISD::MULHU, MVT::i64, Legal);
  setOperationAction(ISD::SMUL_LOHI, MVT::i64, Expand);
  setOperationAction(ISD::UMUL_LOHI, MVT::i64, Expand);

  setOperationAction(ISD::SDIV, MVT::i64, Custom);
  setOperationAction(ISD::UDIV, MVT::i64, Custom);
  setOperationAction(ISD::SREM, MVT::i64, Custom);
  setOperationAction(ISD::UREM, MVT::i64, Custom);
  setOperationAction(ISD::TRAPPING_SDIV, MVT::i64, Legal);
  setOperationAction(ISD::TRAPPING_UDIV, MVT::i64, Legal);
  setOperationAction(ISD::TRAPPING_SREM, MVT::i64, Legal);
  setOperationAction(ISD::TRAPPING_UREM, MVT::i64, Legal);
  setOperationAction(ISD::SDIVREM, MVT::i64, Custom);
  setOperationAction(ISD::UDIVREM, MVT::i64, Custom);
  setTargetDAGCombine({ISD::MUL, ISD::SDIV, ISD::UDIV, ISD::SREM, ISD::UREM,
                       ISD::SDIVREM, ISD::UDIVREM, ISD::INTRINSIC_VOID,
                       ISD::BRCOND, ISD::BR_CC, ISD::ZERO_EXTEND,
                       ISD::SIGN_EXTEND, ISD::VECREDUCE_ADD});

  setOperationAction(ISD::CTPOP, MVT::i64, Legal);
  setOperationAction(ISD::BSWAP, MVT::i64, Legal);
  setOperationAction(ISD::CTLZ, MVT::i64, Custom);
  setOperationAction(ISD::CTTZ, MVT::i64, Legal);
  setOperationAction(ISD::CTLZ_ZERO_POISON, MVT::i64, Legal);
  setOperationAction(ISD::CTTZ_ZERO_POISON, MVT::i64, Legal);
  setOperationAction(ISD::BITREVERSE, MVT::i64, Expand);
  setOperationAction(ISD::ROTL, MVT::i64, Custom);
  setOperationAction(ISD::ROTR, MVT::i64, Custom);
  setOperationAction(ISD::FSHL, MVT::i64, Custom);
  setOperationAction(ISD::FSHR, MVT::i64, Custom);
  setOperationAction(ISD::SHL_PARTS, MVT::i64, Expand);
  setOperationAction(ISD::SRL_PARTS, MVT::i64, Expand);
  setOperationAction(ISD::SRA_PARTS, MVT::i64, Expand);

  setOperationAction(ISD::ADDC, MVT::i64, Expand);
  setOperationAction(ISD::ADDE, MVT::i64, Expand);
  setOperationAction(ISD::SUBC, MVT::i64, Expand);
  setOperationAction(ISD::SUBE, MVT::i64, Expand);
  setOperationAction(ISD::UADDO, MVT::i64, Expand);
  setOperationAction(ISD::USUBO, MVT::i64, Expand);
  setOperationAction(ISD::SADDO, MVT::i64, Expand);
  setOperationAction(ISD::SSUBO, MVT::i64, Expand);
  setOperationAction(ISD::UADDO_CARRY, MVT::i64, Expand);
  setOperationAction(ISD::USUBO_CARRY, MVT::i64, Expand);
  setOperationAction(ISD::SMULO, MVT::i64, Expand);
  setOperationAction(ISD::UMULO, MVT::i64, Expand);
  setOperationAction(ISD::ABS, MVT::i64, Expand);
  setOperationAction(ISD::SMIN, MVT::i64, Expand);
  setOperationAction(ISD::SMAX, MVT::i64, Expand);
  setOperationAction(ISD::UMIN, MVT::i64, Expand);
  setOperationAction(ISD::UMAX, MVT::i64, Expand);

  setOperationAction(ISD::SIGN_EXTEND_INREG, MVT::i1, Expand);
  setOperationAction(ISD::SIGN_EXTEND_INREG, MVT::i8, Legal);
  setOperationAction(ISD::SIGN_EXTEND_INREG, MVT::i16, Legal);
  setOperationAction(ISD::SIGN_EXTEND_INREG, MVT::i32, Legal);

  // Custom-lower bitcast between f32 and promoted i32 via getf.s / setf.s so
  // single-precision bitcasts never spill through stack memory.
  setOperationAction(ISD::BITCAST, MVT::i32, Custom);

  // Predicate MVT::i1 operations: keep AND/OR/XOR legal for native parallel
  // compare reduction trees and predicate negation, and promote other
  // arithmetic/shift ops to i64.
  for (unsigned Opc : {ISD::ADD, ISD::SUB, ISD::MUL, ISD::SDIV, ISD::UDIV,
                       ISD::SREM, ISD::UREM,
                       ISD::SHL, ISD::SRL, ISD::SRA, ISD::ROTL, ISD::ROTR,
                       ISD::SELECT, ISD::CTPOP, ISD::CTLZ, ISD::CTTZ,
                       ISD::CTLZ_ZERO_POISON, ISD::CTTZ_ZERO_POISON,
                       ISD::ABS, ISD::SMIN, ISD::SMAX, ISD::UMIN, ISD::UMAX}) {
    setOperationAction(Opc, MVT::i1, Promote);
    AddPromotedToType(Opc, MVT::i1, MVT::i64);
  }
  for (unsigned Opc : {ISD::MULHS, ISD::MULHU, ISD::SMUL_LOHI, ISD::UMUL_LOHI,
                       ISD::SDIVREM, ISD::UDIVREM, ISD::FSHL, ISD::FSHR,
                       ISD::ADDC, ISD::ADDE, ISD::SUBC, ISD::SUBE,
                       ISD::UADDO, ISD::USUBO, ISD::SADDO, ISD::SSUBO,
                       ISD::UADDO_CARRY, ISD::USUBO_CARRY, ISD::SMULO,
                       ISD::UMULO, ISD::BITCAST, ISD::BSWAP, ISD::BITREVERSE})
    setOperationAction(Opc, MVT::i1, Expand);
  setOperationAction(ISD::LOAD, MVT::i1, Custom);
  setOperationAction(ISD::STORE, MVT::i1, Custom);
  setOperationAction(ISD::ATOMIC_LOAD, MVT::i1, Custom);
  setOperationAction(ISD::ATOMIC_STORE, MVT::i1, Custom);
  setOperationAction(ISD::SINT_TO_FP, MVT::i1, Promote);
  AddPromotedToType(ISD::SINT_TO_FP, MVT::i1, MVT::i64);
  setOperationAction(ISD::UINT_TO_FP, MVT::i1, Promote);
  AddPromotedToType(ISD::UINT_TO_FP, MVT::i1, MVT::i64);
  setOperationAction(ISD::FP_TO_SINT, MVT::i1, Promote);
  AddPromotedToType(ISD::FP_TO_SINT, MVT::i1, MVT::i64);
  setOperationAction(ISD::FP_TO_UINT, MVT::i1, Promote);
  AddPromotedToType(ISD::FP_TO_UINT, MVT::i1, MVT::i64);

  // Load/store extensions & truncations.
  // Expand zextload/sextload i1 so upper bits of the loaded byte are masked
  // or sign-extended from bit 0 cleanly.
  setLoadExtAction(ISD::SEXTLOAD, MVT::i64, MVT::i1, Expand);
  setLoadExtAction(ISD::ZEXTLOAD, MVT::i64, MVT::i1, Expand);
  setLoadExtAction(ISD::EXTLOAD, MVT::i64, MVT::i1, Legal);
  // Misaligned sextload i16/i32 expands to zero-extended sub-loads with root
  // sign-extension (sxt2/sxt4) so byte/halfword assembly uses mix1.r/mix2.r.
  setLoadExtAction(ISD::SEXTLOAD, MVT::i64, MVT::i16, Custom);
  setLoadExtAction(ISD::SEXTLOAD, MVT::i64, MVT::i32, Custom);
  setTruncStoreAction(MVT::i64, MVT::i1, Custom);
  // IA-64 stfs/stfd pack register-format FP values without IEEE rounding;
  // expand FP truncating stores so LegalizeDAG inserts ISD::FP_ROUND
  // (fma.s.s0 / fma.d.s0) before stfs/stfd.
  setTruncStoreAction(MVT::f64, MVT::f32, Expand);
  setTruncStoreAction(MVT::f80, MVT::f32, Expand);
  setTruncStoreAction(MVT::f80, MVT::f64, Expand);

  // Post-increment loads (imm9 / reg) and stores (imm9), keyed by MemVT.
  for (MVT VT : {MVT::i8, MVT::i16, MVT::i32, MVT::i64, MVT::v8i8, MVT::v4i16,
                 MVT::v2i32, MVT::f32, MVT::f64}) {
    setIndexedLoadAction(ISD::POST_INC, VT, Legal);
    setIndexedStoreAction(ISD::POST_INC, VT, Legal);
  }
  if (STI.isTargetELF()) {
    setIndexedLoadAction(ISD::POST_INC, MVT::f80, Legal);
    setIndexedStoreAction(ISD::POST_INC, MVT::f80, Legal);
  }

  // 64-bit packed integer SIMD operations on GR (v8i8, v4i16, v2i32).
  for (MVT VVT : {MVT::v8i8, MVT::v4i16, MVT::v2i32}) {
    // Expand unsupported vector operations safely by default.
    for (unsigned Opc :
         {ISD::SDIV, ISD::UDIV, ISD::SREM, ISD::UREM, ISD::SDIVREM,
          ISD::UDIVREM, ISD::MULHS, ISD::MULHU, ISD::SMUL_LOHI, ISD::UMUL_LOHI,
          ISD::SMULO, ISD::UMULO, ISD::SADDO, ISD::UADDO, ISD::SSUBO,
          ISD::USUBO, ISD::ROTL, ISD::ROTR, ISD::FSHL, ISD::FSHR, ISD::BSWAP,
          ISD::BITREVERSE, ISD::CTPOP, ISD::CTLZ, ISD::CTTZ,
          ISD::CTLZ_ZERO_POISON, ISD::CTTZ_ZERO_POISON, ISD::ABS, ISD::SMIN,
          ISD::SMAX, ISD::UMIN, ISD::UMAX, ISD::SADDSAT, ISD::UADDSAT,
          ISD::SSUBSAT, ISD::USUBSAT, ISD::AVGFLOORU, ISD::AVGFLOORS,
          ISD::AVGCEILU, ISD::AVGCEILS, ISD::SHL, ISD::SRL, ISD::SRA,
          ISD::SETCC, ISD::VSELECT, ISD::SELECT_CC, ISD::SIGN_EXTEND_INREG,
          ISD::SIGN_EXTEND, ISD::ZERO_EXTEND, ISD::ANY_EXTEND, ISD::TRUNCATE,
          ISD::SINT_TO_FP, ISD::UINT_TO_FP, ISD::FP_TO_SINT, ISD::FP_TO_UINT,
          ISD::SCALAR_TO_VECTOR, ISD::CONCAT_VECTORS, ISD::EXTRACT_SUBVECTOR,
          ISD::VECREDUCE_ADD, ISD::VECREDUCE_MUL, ISD::VECREDUCE_AND,
          ISD::VECREDUCE_OR, ISD::VECREDUCE_XOR, ISD::VECREDUCE_SMAX,
          ISD::VECREDUCE_SMIN, ISD::VECREDUCE_UMAX, ISD::VECREDUCE_UMIN,
          ISD::ATOMIC_LOAD, ISD::ATOMIC_STORE})
      setOperationAction(Opc, VVT, Expand);

    // Expand all extending vector loads and truncating vector stores.
    for (unsigned ExtType : {ISD::EXTLOAD, ISD::ZEXTLOAD, ISD::SEXTLOAD})
      for (MVT MemVT : MVT::integer_fixedlen_vector_valuetypes())
        setLoadExtAction(ExtType, VVT, MemVT, Expand);
    for (MVT MemVT : MVT::integer_fixedlen_vector_valuetypes())
      setTruncStoreAction(VVT, MemVT, Expand);

    // Hardware-backed 64-bit packed integer SIMD operations.
    setOperationAction(ISD::ADD, VVT, Legal);
    setOperationAction(ISD::SUB, VVT, Legal);
    setOperationAction(ISD::AND, VVT, Legal);
    setOperationAction(ISD::OR, VVT, Legal);
    setOperationAction(ISD::XOR, VVT, Legal);
    setOperationAction(ISD::BITCAST, VVT, Legal);
    setOperationAction(ISD::LOAD, VVT, Legal);
    setOperationAction(ISD::STORE, VVT, Legal);
    setOperationAction(ISD::SELECT, VVT, Legal);

    setOperationAction(ISD::BUILD_VECTOR, VVT, Custom);
    setOperationAction(ISD::SPLAT_VECTOR, VVT, Custom);
    setOperationAction(ISD::EXTRACT_VECTOR_ELT, VVT, Custom);
    setOperationAction(ISD::INSERT_VECTOR_ELT, VVT, Custom);
    setOperationAction(ISD::VECTOR_SHUFFLE, VVT, Custom);
  }
  setOperationAction(ISD::MUL, MVT::v8i8, Expand);
  setOperationAction(ISD::MUL, MVT::v4i16, Legal);
  setOperationAction(ISD::MUL, MVT::v2i32, Custom);
  setOperationAction({ISD::UMIN, ISD::UMAX, ISD::SADDSAT, ISD::UADDSAT,
                      ISD::SSUBSAT, ISD::USUBSAT},
                     MVT::v8i8, Legal);
  setOperationAction({ISD::SMIN, ISD::SMAX, ISD::SADDSAT, ISD::UADDSAT,
                      ISD::SSUBSAT, ISD::USUBSAT},
                     MVT::v4i16, Legal);
  setOperationAction({ISD::SHL, ISD::SRL, ISD::SRA}, MVT::v4i16, Custom);
  setOperationAction({ISD::SHL, ISD::SRL, ISD::SRA}, MVT::v2i32, Custom);
  setOperationAction({ISD::ZERO_EXTEND_VECTOR_INREG,
                      ISD::SIGN_EXTEND_VECTOR_INREG,
                      ISD::ANY_EXTEND_VECTOR_INREG},
                     MVT::v4i16, Custom);
  setOperationAction({ISD::ZERO_EXTEND_VECTOR_INREG,
                      ISD::SIGN_EXTEND_VECTOR_INREG,
                      ISD::ANY_EXTEND_VECTOR_INREG},
                     MVT::v2i32, Custom);
  setOperationAction(ISD::VECREDUCE_ADD, MVT::v2i32, Custom);

  // Floating-point operations.
  SmallVector<MVT, 3> FPVTs = {MVT::f32, MVT::f64};
  if (STI.isTargetELF())
    FPVTs.push_back(MVT::f80);

  for (MVT FVT : FPVTs) {
    setOperationAction(ISD::FMA, FVT, Legal);
    setOperationAction({ISD::STRICT_FADD, ISD::STRICT_FSUB, ISD::STRICT_FMUL,
                        ISD::STRICT_FMA},
                       FVT, Legal);
    setOperationAction({ISD::STRICT_FSETCC, ISD::STRICT_FSETCCS}, FVT, Custom);
    setOperationAction(ISD::FNEG, FVT, Legal);
    setOperationAction(ISD::FABS, FVT, Legal);
    setOperationAction(ISD::FCOPYSIGN, FVT, Legal);
    setOperationAction(ISD::SELECT, FVT, Legal);
    setOperationAction(ISD::SELECT_CC, FVT, Custom);
    setOperationAction(ISD::SETCC, FVT, Custom);
    setOperationAction(ISD::BR_CC, FVT, Custom);

    setOperationAction(ISD::FREM, FVT, Expand);
    setOperationAction(ISD::FSIN, FVT, Expand);
    setOperationAction(ISD::FCOS, FVT, Expand);
    setOperationAction(ISD::FSINCOS, FVT, Expand);
    setOperationAction(ISD::FTAN, FVT, Expand);
    setOperationAction(ISD::FPOW, FVT, Expand);
    setOperationAction(ISD::FPOWI, FVT, Expand);
    setOperationAction(ISD::FLOG, FVT, Expand);
    setOperationAction(ISD::FLOG2, FVT, Expand);
    setOperationAction(ISD::FLOG10, FVT, Expand);
    setOperationAction(ISD::FEXP, FVT, Expand);
    setOperationAction(ISD::FEXP2, FVT, Expand);
    setOperationAction(ISD::FEXP10, FVT, Expand);
    setOperationAction(ISD::FCBRT, FVT, Expand);
    setOperationAction(ISD::FMINNUM, FVT, Expand);
    setOperationAction(ISD::FMAXNUM, FVT, Expand);
    setOperationAction(ISD::FMINIMUM, FVT, Expand);
    setOperationAction(ISD::FMAXIMUM, FVT, Expand);
    setOperationAction(ISD::FTRUNC, FVT, Expand);
    setOperationAction(ISD::FCEIL, FVT, Expand);
    setOperationAction(ISD::FFLOOR, FVT, Expand);
    setOperationAction(ISD::FRINT, FVT, Expand);
    setOperationAction(ISD::FNEARBYINT, FVT, Expand);
    setOperationAction(ISD::FROUND, FVT, Expand);
    setOperationAction(ISD::FROUNDEVEN, FVT, Expand);
    setOperationAction(ISD::LRINT, FVT, Expand);
    setOperationAction(ISD::LLRINT, FVT, Expand);
    setOperationAction(ISD::LROUND, FVT, Expand);
    setOperationAction(ISD::LLROUND, FVT, Expand);
  }

  // Inline frcpa/frsqrta Newton-Raphson for f32 and f64; libcalls for f80.
  setOperationAction(ISD::FDIV, MVT::f32, Legal);
  setOperationAction(ISD::FDIV, MVT::f64, Legal);
  setOperationAction(ISD::FSQRT, MVT::f32, Legal);
  setOperationAction(ISD::FSQRT, MVT::f64, Legal);
  setOperationAction(ISD::STRICT_FDIV, MVT::f32, Legal);
  setOperationAction(ISD::STRICT_FDIV, MVT::f64, Legal);
  setOperationAction(ISD::STRICT_FSQRT, MVT::f32, Legal);
  setOperationAction(ISD::STRICT_FSQRT, MVT::f64, Legal);
  setOperationAction(ISD::STRICT_FP_ROUND, MVT::f32, Legal);
  setOperationAction(ISD::STRICT_FP_EXTEND, MVT::f64, Legal);
  if (STI.isTargetELF()) {
    setOperationAction(ISD::FDIV, MVT::f80, Expand);
    setOperationAction(ISD::FSQRT, MVT::f80, Expand);
    setOperationAction(ISD::STRICT_FP_ROUND, MVT::f64, Legal);
    setOperationAction(ISD::STRICT_FP_EXTEND, MVT::f80, Legal);
  }
  setOperationAction({ISD::STRICT_SINT_TO_FP, ISD::STRICT_UINT_TO_FP,
                      ISD::STRICT_FP_TO_SINT, ISD::STRICT_FP_TO_UINT},
                     MVT::i64, Legal);

  // Comparisons, branches, and selects.
  setOperationAction(ISD::SETCC, MVT::i64, Custom);
  setOperationAction(ISD::SETCC, MVT::i1, Custom);
  setOperationAction(ISD::BR_CC, MVT::i64, Custom);
  setOperationAction(ISD::BR_CC, MVT::i1, Custom);
  setOperationAction(ISD::BRCOND, MVT::Other, Custom);
  setOperationAction(ISD::SELECT, MVT::i64, Legal);
  setOperationAction(ISD::SELECT_CC, MVT::i64, Custom);
  setOperationAction(ISD::SELECT_CC, MVT::i1, Custom);
  setOperationAction(ISD::BR_JT, MVT::Other, Expand);

  // Symbol & address materialization.
  setOperationAction(ISD::GlobalAddress, MVT::i64, Custom);
  setOperationAction(ISD::ExternalSymbol, MVT::i64, Custom);
  setOperationAction(ISD::ConstantPool, MVT::i64, Custom);
  setOperationAction(ISD::JumpTable, MVT::i64, Custom);
  setOperationAction(ISD::BlockAddress, MVT::i64, Custom);
  setOperationAction(ISD::GlobalTLSAddress, MVT::i64, Custom);

  // Varargs, dynamic stack allocation, frame/return address, traps.
  setOperationAction(ISD::VASTART, MVT::Other, Custom);
  setOperationAction(ISD::VAARG, MVT::Other, Custom);
  setOperationAction(ISD::VACOPY, MVT::Other, Expand);
  setOperationAction(ISD::VAEND, MVT::Other, Expand);
  setOperationAction(ISD::DYNAMIC_STACKALLOC, MVT::i64, Custom);
  setOperationAction(ISD::STACKSAVE, MVT::Other, Expand);
  setOperationAction(ISD::STACKRESTORE, MVT::Other, Expand);
  setOperationAction(ISD::FRAMEADDR, MVT::i64, Custom);
  setOperationAction(ISD::SPONENTRY, MVT::i64, Custom);
  setOperationAction(ISD::RETURNADDR, MVT::i64, Custom);
  setOperationAction(ISD::TRAP, MVT::Other, Legal);
  setOperationAction(ISD::DEBUGTRAP, MVT::Other, Legal);

  // Atomic operations: mf, ld/st, xchg, cmpxchg are selected directly; all
  // non-xchg atomicrmw ops expand to cmpxchg loops in AtomicExpandPass.
  setOperationAction(ISD::ATOMIC_FENCE, MVT::Other, Legal);
  setOperationAction(ISD::ATOMIC_LOAD, MVT::i64, Legal);
  setOperationAction(ISD::ATOMIC_STORE, MVT::i64, Legal);
  for (unsigned ExtType : {ISD::EXTLOAD, ISD::ZEXTLOAD, ISD::SEXTLOAD})
    setAtomicLoadExtAction(ExtType, MVT::i64,
                           {MVT::i1, MVT::i8, MVT::i16, MVT::i32}, Legal);
  setOperationAction(ISD::ATOMIC_SWAP, MVT::i64, Legal);
  setOperationAction(ISD::ATOMIC_CMP_SWAP, MVT::i64, Legal);
  setOperationAction(ISD::ATOMIC_CMP_SWAP_WITH_SUCCESS, MVT::i64, Expand);
  setOperationAction(ISD::INTRINSIC_WO_CHAIN, MVT::Other, Custom);
  setOperationAction(ISD::INTRINSIC_W_CHAIN, MVT::i32, Custom);
  setOperationAction(ISD::INTRINSIC_VOID, MVT::Other, Custom);
  for (MVT VT : {MVT::i8, MVT::i16, MVT::i32, MVT::i64}) {
    setOperationAction(ISD::ATOMIC_LOAD_ADD, VT, Expand);
    setOperationAction(ISD::ATOMIC_LOAD_SUB, VT, Expand);
    setOperationAction(ISD::ATOMIC_LOAD_AND, VT, Expand);
    setOperationAction(ISD::ATOMIC_LOAD_OR, VT, Expand);
    setOperationAction(ISD::ATOMIC_LOAD_XOR, VT, Expand);
    setOperationAction(ISD::ATOMIC_LOAD_NAND, VT, Expand);
    setOperationAction(ISD::ATOMIC_LOAD_MIN, VT, Expand);
    setOperationAction(ISD::ATOMIC_LOAD_MAX, VT, Expand);
    setOperationAction(ISD::ATOMIC_LOAD_UMIN, VT, Expand);
    setOperationAction(ISD::ATOMIC_LOAD_UMAX, VT, Expand);
  }
}

const char *IA64TargetLowering::getTargetNodeName(unsigned Opcode) const {
  switch (static_cast<IA64ISD::NodeType>(Opcode)) {
  case IA64ISD::FIRST_NUMBER:
    break;
  case IA64ISD::RET_FLAG:
    return "IA64ISD::RET_FLAG";
  case IA64ISD::CALL:
    return "IA64ISD::CALL";
  case IA64ISD::CALL_IND:
    return "IA64ISD::CALL_IND";
  case IA64ISD::TAIL_CALL:
    return "IA64ISD::TAIL_CALL";
  case IA64ISD::TAIL_CALL_IND:
    return "IA64ISD::TAIL_CALL_IND";
  case IA64ISD::CHKSTK:
    return "IA64ISD::CHKSTK";
  case IA64ISD::LOAD_GLOBAL_ADDR:
    return "IA64ISD::LOAD_GLOBAL_ADDR";
  case IA64ISD::LOAD_FPTR:
    return "IA64ISD::LOAD_FPTR";
  case IA64ISD::GET_GP:
    return "IA64ISD::GET_GP";
  case IA64ISD::SDIV32:
    return "IA64ISD::SDIV32";
  case IA64ISD::UDIV32:
    return "IA64ISD::UDIV32";
  case IA64ISD::SREM32:
    return "IA64ISD::SREM32";
  case IA64ISD::UREM32:
    return "IA64ISD::UREM32";
  case IA64ISD::SDIVREM32:
    return "IA64ISD::SDIVREM32";
  case IA64ISD::UDIVREM32:
    return "IA64ISD::UDIVREM32";
  case IA64ISD::SDIV64:
    return "IA64ISD::SDIV64";
  case IA64ISD::UDIV64:
    return "IA64ISD::UDIV64";
  case IA64ISD::SREM64:
    return "IA64ISD::SREM64";
  case IA64ISD::UREM64:
    return "IA64ISD::UREM64";
  case IA64ISD::SDIVREM64:
    return "IA64ISD::SDIVREM64";
  case IA64ISD::UDIVREM64:
    return "IA64ISD::UDIVREM64";
  case IA64ISD::FDIV_S:
    return "IA64ISD::FDIV_S";
  case IA64ISD::FDIV_D:
    return "IA64ISD::FDIV_D";
  case IA64ISD::FSQRT_S:
    return "IA64ISD::FSQRT_S";
  case IA64ISD::FSQRT_D:
    return "IA64ISD::FSQRT_D";
  case IA64ISD::CMP:
    return "IA64ISD::CMP";
  case IA64ISD::FCMP:
    return "IA64ISD::FCMP";
  case IA64ISD::STRICT_FCMP:
    return "IA64ISD::STRICT_FCMP";
  case IA64ISD::BR_COND:
    return "IA64ISD::BR_COND";
  case IA64ISD::SET_LOOP_COUNT:
    return "IA64ISD::SET_LOOP_COUNT";
  case IA64ISD::BR_CLOOP:
    return "IA64ISD::BR_CLOOP";
  case IA64ISD::BR_IND:
    return "IA64ISD::BR_IND";
  case IA64ISD::SELECT_GR:
    return "IA64ISD::SELECT_GR";
  case IA64ISD::SELECT_FR:
    return "IA64ISD::SELECT_FR";
  case IA64ISD::SETF_SIG:
    return "IA64ISD::SETF_SIG";
  case IA64ISD::GETF_SIG:
    return "IA64ISD::GETF_SIG";
  case IA64ISD::SETF_S:
    return "IA64ISD::SETF_S";
  case IA64ISD::SETF_D:
    return "IA64ISD::SETF_D";
  case IA64ISD::GETF_S:
    return "IA64ISD::GETF_S";
  case IA64ISD::GETF_D:
    return "IA64ISD::GETF_D";
  case IA64ISD::FCVT_XF:
    return "IA64ISD::FCVT_XF";
  case IA64ISD::FCVT_FX_TRUNC:
    return "IA64ISD::FCVT_FX_TRUNC";
  case IA64ISD::FCVT_FXU_TRUNC:
    return "IA64ISD::FCVT_FXU_TRUNC";
  case IA64ISD::FNORM_S:
    return "IA64ISD::FNORM_S";
  case IA64ISD::FNORM_D:
    return "IA64ISD::FNORM_D";
  case IA64ISD::FETCHADD4_ACQ:
    return "IA64ISD::FETCHADD4_ACQ";
  case IA64ISD::FETCHADD4_REL:
    return "IA64ISD::FETCHADD4_REL";
  case IA64ISD::ST8_SPILL:
    return "IA64ISD::ST8_SPILL";
  case IA64ISD::SHRP:
    return "IA64ISD::SHRP";
  case IA64ISD::SHL:
    return "IA64ISD::SHL";
  case IA64ISD::WINEH_PARENT_BSP:
    return "IA64ISD::WINEH_PARENT_BSP";
  case IA64ISD::LOAD_BB_IMGREL:
    return "IA64ISD::LOAD_BB_IMGREL";
  case IA64ISD::PCMP1_EQ:
    return "IA64ISD::PCMP1_EQ";
  case IA64ISD::PCMP1_GT:
    return "IA64ISD::PCMP1_GT";
  case IA64ISD::PCMP2_EQ:
    return "IA64ISD::PCMP2_EQ";
  case IA64ISD::PCMP2_GT:
    return "IA64ISD::PCMP2_GT";
  case IA64ISD::PCMP4_EQ:
    return "IA64ISD::PCMP4_EQ";
  case IA64ISD::PCMP4_GT:
    return "IA64ISD::PCMP4_GT";
  case IA64ISD::UNPACK1_L:
    return "IA64ISD::UNPACK1_L";
  case IA64ISD::UNPACK1_H:
    return "IA64ISD::UNPACK1_H";
  case IA64ISD::UNPACK2_L:
    return "IA64ISD::UNPACK2_L";
  case IA64ISD::UNPACK2_H:
    return "IA64ISD::UNPACK2_H";
  case IA64ISD::UNPACK4_L:
    return "IA64ISD::UNPACK4_L";
  case IA64ISD::UNPACK4_H:
    return "IA64ISD::UNPACK4_H";
  case IA64ISD::MIX1_R:
    return "IA64ISD::MIX1_R";
  case IA64ISD::MIX1_L:
    return "IA64ISD::MIX1_L";
  case IA64ISD::MIX2_R:
    return "IA64ISD::MIX2_R";
  case IA64ISD::MIX2_L:
    return "IA64ISD::MIX2_L";
  case IA64ISD::MIX4_R:
    return "IA64ISD::MIX4_R";
  case IA64ISD::MIX4_L:
    return "IA64ISD::MIX4_L";
  case IA64ISD::MUX1:
    return "IA64ISD::MUX1";
  case IA64ISD::MUX2:
    return "IA64ISD::MUX2";
  case IA64ISD::PMPY2_R:
    return "IA64ISD::PMPY2_R";
  case IA64ISD::PMPY2_L:
    return "IA64ISD::PMPY2_L";
  case IA64ISD::PMPYSHR2:
    return "IA64ISD::PMPYSHR2";
  case IA64ISD::PMPYSHR2_U:
    return "IA64ISD::PMPYSHR2_U";
  case IA64ISD::PSHL2_IMM:
    return "IA64ISD::PSHL2_IMM";
  case IA64ISD::PSHR2_IMM:
    return "IA64ISD::PSHR2_IMM";
  case IA64ISD::PSHR2_U_IMM:
    return "IA64ISD::PSHR2_U_IMM";
  case IA64ISD::PSHL4_IMM:
    return "IA64ISD::PSHL4_IMM";
  case IA64ISD::PSHR4_IMM:
    return "IA64ISD::PSHR4_IMM";
  case IA64ISD::PSHR4_U_IMM:
    return "IA64ISD::PSHR4_U_IMM";
  }
  return nullptr;
}

EVT IA64TargetLowering::getSetCCResultType(const DataLayout &DL,
                                           LLVMContext &Context, EVT VT) const {
  if (!VT.isVector())
    return MVT::i1;
  return VT.changeVectorElementTypeToInteger();
}

bool IA64TargetLowering::isLegalAddImmediate(int64_t Imm) const {
  return isInt<14>(Imm);
}

bool IA64TargetLowering::isLegalICmpImmediate(int64_t Imm) const {
  return isInt<8>(Imm);
}

bool IA64TargetLowering::isLegalAddressingMode(const DataLayout &DL,
                                               const AddrMode &AM, Type *Ty,
                                               unsigned AddrSpace,
                                               Instruction *I) const {
  // IA-64 loads and stores only support register-indirect addressing [r3]
  // with no immediate displacement or scaled index.
  if (AM.BaseGV || AM.BaseOffs != 0)
    return false;
  if (AM.Scale != 0 && !(AM.Scale == 1 && !AM.HasBaseReg))
    return false;
  return true;
}

bool IA64TargetLowering::getPostIndexedAddressParts(
    SDNode *N, SDNode *Op, SDValue &Base, SDValue &Offset,
    ISD::MemIndexedMode &AM, SelectionDAG &DAG) const {
  bool IsLoad = false;
  SDValue Ptr;
  EVT ValVT, MemVT;
  if (auto *LD = dyn_cast<LoadSDNode>(N)) {
    if (LD->isVolatile() || LD->isAtomic())
      return false;
    ValVT = LD->getValueType(0);
    MemVT = LD->getMemoryVT();
    Ptr = LD->getBasePtr();
    IsLoad = true;
  } else if (auto *ST = dyn_cast<StoreSDNode>(N)) {
    if (ST->isVolatile() || ST->isAtomic() ||
        (ST->getValue().getValueType().isFloatingPoint() && ST->isTruncatingStore()))
      return false;
    ValVT = ST->getValue().getValueType();
    MemVT = ST->getMemoryVT();
    Ptr = ST->getBasePtr();
  } else {
    return false;
  }

  if (!isTypeLegal(ValVT) || isa<FrameIndexSDNode>(Ptr))
    return false;
  bool IsPackedIntVec =
      (ValVT == MVT::v8i8 || ValVT == MVT::v4i16 || ValVT == MVT::v2i32);
  bool LegalMem =
      (ValVT == MVT::i64)
          ? (MemVT == MVT::i8 || MemVT == MVT::i16 || MemVT == MVT::i32 ||
             MemVT == MVT::i64)
          : (IsPackedIntVec ? (MemVT == ValVT)
                            : (MemVT == MVT::f32 || MemVT == MVT::f64 ||
                               (Subtarget.isTargetELF() && MemVT == MVT::f80)));
  if (!LegalMem)
    return false;

  auto isLoadAddressOnlyChain = [](const SDNode *Node, auto &Self,
                                   unsigned Depth) -> bool {
    if (Depth > 3)
      return false;
    bool HasAnyUser = false;
    for (const SDNode *U : Node->users()) {
      HasAnyUser = true;
      if (const auto *UseLD = dyn_cast<LoadSDNode>(U)) {
        if (UseLD->getBasePtr().getNode() == Node)
          continue;
        return false;
      }
      if (U->getOpcode() == ISD::ADD &&
          (isa<ConstantSDNode>(U->getOperand(0)) ||
           isa<ConstantSDNode>(U->getOperand(1)))) {
        if (Self(U, Self, Depth + 1))
          continue;
      }
      if (U->getOpcode() == ISD::SUB && U->getOperand(0).getNode() == Node &&
          isa<ConstantSDNode>(U->getOperand(1))) {
        if (Self(U, Self, Depth + 1))
          continue;
      }
      return false;
    }
    return HasAnyUser;
  };

  auto isStoreAddressOnlyChain = [](const SDNode *Node, auto &Self,
                                    unsigned Depth) -> bool {
    if (Depth > 3)
      return false;
    bool HasAnyUser = false;
    for (const SDNode *U : Node->users()) {
      HasAnyUser = true;
      if (const auto *UseST = dyn_cast<StoreSDNode>(U)) {
        if (UseST->getBasePtr().getNode() == Node)
          continue;
        return false;
      }
      if (U->getOpcode() == ISD::ADD &&
          (isa<ConstantSDNode>(U->getOperand(0)) ||
           isa<ConstantSDNode>(U->getOperand(1)))) {
        if (Self(U, Self, Depth + 1))
          continue;
      }
      if (U->getOpcode() == ISD::SUB && U->getOperand(0).getNode() == Node &&
          isa<ConstantSDNode>(U->getOperand(1))) {
        if (Self(U, Self, Depth + 1))
          continue;
      }
      return false;
    }
    return HasAnyUser;
  };

  auto isStraightLineBurstOnlyPtr = [&]() -> bool {
    if (IsLoad) {
      if (!IA64AvoidStraightLinePostIncLoad)
        return false;
      return isLoadAddressOnlyChain(Op, isLoadAddressOnlyChain, 0);
    }
    if (!IA64AvoidStraightLinePostIncStore)
      return false;
    if (!isStoreAddressOnlyChain(Op, isStoreAddressOnlyChain, 0))
      return false;
    // Defer to IA64PostIncFold when the base pointer has >= 2 sibling
    // constant-offset address computations (3+ store burst), preventing
    // greedy 1-stream serialization of the head store.
    unsigned SiblingConstAddrs = 0;
    for (const SDNode *U : Ptr->users()) {
      if ((U->getOpcode() == ISD::ADD &&
           (isa<ConstantSDNode>(U->getOperand(0)) ||
            isa<ConstantSDNode>(U->getOperand(1)))) ||
          (U->getOpcode() == ISD::SUB && U->getOperand(0) == Ptr &&
           isa<ConstantSDNode>(U->getOperand(1)))) {
        if (++SiblingConstAddrs >= 2)
          return true;
      }
    }
    return false;
  };

  if (Op->getOpcode() == ISD::ADD) {
    SDValue Stride;
    if (Op->getOperand(0) == Ptr)
      Stride = Op->getOperand(1);
    else if (Op->getOperand(1) == Ptr)
      Stride = Op->getOperand(0);
    else
      return false;

    if (isStraightLineBurstOnlyPtr())
      return false;

    if (auto *CN = dyn_cast<ConstantSDNode>(Stride)) {
      int64_t Imm = CN->getSExtValue();
      if (!isInt<9>(Imm) || Imm == 0)
        return false;
    } else if (!IsLoad || Stride.getValueType() != MVT::i64) {
      // Stores only support signed 9-bit immediate post-increment (FmtM5/M10).
      return false;
    }
    Base = Ptr;
    Offset = Stride;
    AM = ISD::POST_INC;
    return true;
  }

  if (Op->getOpcode() == ISD::SUB && Op->getOperand(0) == Ptr) {
    auto *CN = dyn_cast<ConstantSDNode>(Op->getOperand(1));
    if (!CN || CN->getSExtValue() == std::numeric_limits<int64_t>::min())
      return false;
    int64_t NegImm = -CN->getSExtValue();
    if (!isInt<9>(NegImm) || NegImm == 0)
      return false;
    if (isStraightLineBurstOnlyPtr())
      return false;
    Base = Ptr;
    Offset =
        DAG.getConstant(static_cast<uint64_t>(NegImm), SDLoc(Op), MVT::i64);
    AM = ISD::POST_INC;
    return true;
  }
  return false;
}

bool IA64TargetLowering::isOffsetFoldingLegal(
    const GlobalAddressSDNode *GA) const {
  return false;
}

bool IA64TargetLowering::isFMAFasterThanFMulAndFAdd(const MachineFunction &MF,
                                                    EVT VT) const {
  return VT.isFloatingPoint();
}

bool IA64TargetLowering::isTruncateFree(Type *FromTy, Type *ToTy) const {
  if (!FromTy->isIntegerTy() || !ToTy->isIntegerTy())
    return false;
  unsigned FromBits = FromTy->getPrimitiveSizeInBits();
  unsigned ToBits = ToTy->getPrimitiveSizeInBits();
  return FromBits > ToBits && ToBits >= 8 && FromBits <= 64;
}

bool IA64TargetLowering::isTruncateFree(EVT FromVT, EVT ToVT) const {
  if (!FromVT.isSimple() || !ToVT.isSimple() || !FromVT.isInteger() ||
      !ToVT.isInteger() || FromVT.isVector() || ToVT.isVector())
    return false;
  unsigned FromBits = FromVT.getSizeInBits();
  unsigned ToBits = ToVT.getSizeInBits();
  return FromBits > ToBits && ToBits >= 8 && FromBits <= 64;
}

bool IA64TargetLowering::isZExtFree(SDValue Val, EVT VT2) const {
  if (Val.getOpcode() != ISD::LOAD)
    return false;
  const auto *LD = cast<LoadSDNode>(Val);
  ISD::LoadExtType Ext = LD->getExtensionType();
  if (Ext != ISD::ZEXTLOAD && Ext != ISD::EXTLOAD)
    return false;
  EVT MemVT = LD->getMemoryVT();
  return MemVT == MVT::i8 || MemVT == MVT::i16 || MemVT == MVT::i32;
}

bool IA64TargetLowering::hasAndNot(SDValue X) const {
  return X.getValueType() == MVT::i64;
}

bool IA64TargetLowering::decomposeMulByConstant(LLVMContext &Context, EVT VT,
                                                SDValue C) const {
  if (!VT.isScalarInteger() || VT.getSizeInBits() > 64)
    return false;

  auto *CN = dyn_cast<ConstantSDNode>(C);
  if (!CN || CN->isOpaque())
    return false;

  const APInt &Imm = CN->getAPIntValue();
  unsigned BitWidth = Imm.getBitWidth();
  if (Imm.isZero() || Imm.isOne() || Imm.isAllOnes() || Imm.isMinSignedValue())
    return false;

  APInt MulC = Imm.abs();
  if (MulC.isPowerOf2())
    return false;

  unsigned TZeros = MulC.countr_zero();
  // Only let DAGCombiner decompose odd constants C = +/-(2^k +/- 1) early:
  // when TZeros > 0, defer to lowerMulConstant which emits shl(odd*x, TZeros)
  // so 1..4-bit outer shifts fold into UnitA shladd (including base + x*stride)
  // instead of splitting into I0-only dep.z pairs.
  if (TZeros != 0)
    return false;

  if ((MulC - 1).isPowerOf2())
    return (MulC - 1).logBase2() < BitWidth;
  if ((MulC + 1).isPowerOf2())
    return (MulC + 1).logBase2() < BitWidth;

  return false;
}

TargetLowering::FPImmAction
IA64TargetLowering::getFPImmAction(const APFloat &Imm, EVT VT,
                                   bool ForCodeSize) const {
  if (!isTypeLegal(VT) || VT.isVector())
    return FPImmAction::ConstantPool;
  // Architectural constant registers f0 (+0.0) and f1 (+1.0), plus their
  // 1-instruction negations via fmerge.ns, need no constant-pool load.
  if (Imm.isPosZero() || Imm.isNegZero() || Imm.isExactlyValue(1.0) ||
      Imm.isExactlyValue(-1.0))
    return FPImmAction::Legal;
  return FPImmAction::ConstantPool;
}

TargetLowering::AtomicExpansionKind
IA64TargetLowering::shouldExpandAtomicRMWInIR(const AtomicRMWInst *RMW) const {
  if (RMW->getOperation() == AtomicRMWInst::Xchg) {
    unsigned Bits = RMW->getType()->getPrimitiveSizeInBits();
    if (Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64)
      return AtomicExpansionKind::None;
  }
  return AtomicExpansionKind::CmpXChg;
}

Register IA64TargetLowering::getExceptionPointerRegister(
    ExceptionHandling EH, const Constant *PersonalityFn) const {
  if (Subtarget.isTargetWindows() ||
      (PersonalityFn &&
       isFuncletEHPersonality(classifyEHPersonality(PersonalityFn))))
    return IA64::R8;
  return IA64::R15;
}

Register IA64TargetLowering::getExceptionSelectorRegister(
    ExceptionHandling EH, const Constant *PersonalityFn) const {
  if (Subtarget.isTargetWindows() ||
      (PersonalityFn &&
       isFuncletEHPersonality(classifyEHPersonality(PersonalityFn))))
    return Register();
  return IA64::R16;
}

bool IA64TargetLowering::CanLowerReturn(
    CallingConv::ID CallConv, MachineFunction &MF, bool IsVarArg,
    const SmallVectorImpl<ISD::OutputArg> &Outs, LLVMContext &Context,
    const Type *RetTy) const {
  SmallVector<CCValAssign, 16> RVLocs;
  CCState CCInfo(CallConv, IsVarArg, MF, RVLocs, Context);
  return CCInfo.CheckReturn(Outs, RetCC_IA64);
}

bool IA64TargetLowering::hasInlineStackProbe(const MachineFunction &MF) const {
  if (MF.getFunction().hasFnAttribute("probe-stack"))
    return true;
  return Subtarget.isTargetWindows() &&
         !MF.getFunction().hasFnAttribute("no-stack-arg-probe");
}

unsigned
IA64TargetLowering::getStackProbeSize(const MachineFunction &MF) const {
  const Function &F = MF.getFunction();
  if (F.hasFnAttribute("stack-probe-size")) {
    unsigned Size = 0;
    if (!F.getFnAttribute("stack-probe-size")
             .getValueAsString()
             .getAsInteger(0, Size) &&
        Size > 0)
      return Size;
  }
  return Subtarget.isTargetWindows() ? 8192U : 4096U;
}

//===----------------------------------------------------------------------===//
// Inline Assembly Constraints
//===----------------------------------------------------------------------===//

TargetLowering::ConstraintType
IA64TargetLowering::getConstraintType(StringRef Constraint) const {
  if (Constraint.size() == 1) {
    switch (Constraint[0]) {
    case 'r':
    case 'a':
    case 'f':
    case 'x':
    case 'b':
    case 'c':
    case 'd':
    case 'e':
      return C_RegisterClass;
    case 'I':
    case 'J':
    case 'K':
    case 'L':
    case 'M':
    case 'N':
    case 'O':
    case 'P':
    case 'R':
      return C_Immediate;
    case 'G':
    case 'H':
      // Floating-point immediate constants (+0.0 / +1.0) must use C_Other so
      // SelectionDAGBuilder does not require an integer ConstantSDNode.
      return C_Other;
    case 'Q':
    case 'S':
      return C_Memory;
    default:
      break;
    }
  }
  return TargetLowering::getConstraintType(Constraint);
}

InlineAsm::ConstraintCode
IA64TargetLowering::getInlineAsmMemConstraint(StringRef ConstraintCode) const {
  if (ConstraintCode.size() == 1) {
    switch (ConstraintCode[0]) {
    case 'Q':
      return InlineAsm::ConstraintCode::Q;
    case 'S':
      return InlineAsm::ConstraintCode::S;
    default:
      break;
    }
  }
  return TargetLowering::getInlineAsmMemConstraint(ConstraintCode);
}

static bool matchesIA64IntConstraint(char C, int64_t Val) {
  switch (C) {
  case 'I':
    return isInt<14>(Val);
  case 'J':
    return isInt<22>(Val);
  case 'K':
    return isInt<8>(Val);
  case 'L':
    return Val >= -127 && Val <= 128;
  case 'M':
    return Val >= 0 && Val <= 63;
  case 'N':
    return isInt<9>(Val);
  case 'O':
    return Val == 0;
  case 'P':
    return Val == 0 || Val == -1;
  case 'R':
    return Val >= 1 && Val <= 4;
  default:
    return false;
  }
}

TargetLowering::ConstraintWeight
IA64TargetLowering::getSingleConstraintMatchWeight(
    AsmOperandInfo &Info, const char *Constraint) const {
  Value *CallOperandVal = Info.CallOperandVal;
  if (!CallOperandVal)
    return CW_Default;

  if (Constraint[0] != '\0' && Constraint[1] == '\0') {
    Type *OpTy = CallOperandVal->getType();
    switch (Constraint[0]) {
    case 'r':
      if (OpTy->isIntegerTy() || OpTy->isPointerTy())
        return CW_Register;
      return CW_Default;
    case 'a':
      // Prefer general 'r' over restricted r0..r3 ('a') when both are offered.
      if (OpTy->isIntegerTy() || OpTy->isPointerTy())
        return CW_SpecificReg;
      return CW_Invalid;
    case 'f':
    case 'x':
      if (OpTy->isFloatingPointTy())
        return CW_Register;
      return CW_Default;
    case 'b':
      if (OpTy->isIntegerTy() || OpTy->isPointerTy())
        return CW_SpecificReg;
      return CW_Invalid;
    case 'c':
      if (OpTy->isIntegerTy(1))
        return CW_Register;
      if (OpTy->isIntegerTy())
        return CW_Default;
      return CW_Invalid;
    case 'd':
    case 'e':
      // Application registers are non-allocatable; prefer any other constraint
      // (specific ARs must be bound via named constraints such as "{ar.lc}").
      return CW_Invalid;
    case 'Q':
    case 'S':
      return CW_Memory;
    case 'I':
    case 'J':
    case 'K':
    case 'L':
    case 'M':
    case 'N':
    case 'O':
    case 'P':
    case 'R':
      if (const auto *CI = dyn_cast<ConstantInt>(CallOperandVal)) {
        if (CI->getValue().getSignificantBits() <= 64 &&
            matchesIA64IntConstraint(Constraint[0], CI->getSExtValue()))
          return CW_Constant;
      }
      return CW_Invalid;
    case 'G':
      if (const auto *CFP = dyn_cast<ConstantFP>(CallOperandVal)) {
        if (CFP->getValueAPF().isPosZero())
          return CW_Constant;
      }
      return CW_Invalid;
    case 'H':
      if (const auto *CFP = dyn_cast<ConstantFP>(CallOperandVal)) {
        if (CFP->getValueAPF().isExactlyValue(1.0))
          return CW_Constant;
      }
      return CW_Invalid;
    default:
      break;
    }
  }
  return TargetLowering::getSingleConstraintMatchWeight(Info, Constraint);
}

void IA64TargetLowering::LowerAsmOperandForConstraint(
    SDValue Op, StringRef Constraint, std::vector<SDValue> &Ops,
    SelectionDAG &DAG) const {
  if (Constraint.size() == 1) {
    SDLoc DL(Op);
    switch (Constraint[0]) {
    case 'I':
    case 'J':
    case 'K':
    case 'L':
    case 'N':
    case 'O':
    case 'P':
      if (const auto *C = dyn_cast<ConstantSDNode>(Op)) {
        if (C->getAPIntValue().getSignificantBits() <= 64) {
          int64_t Val = C->getSExtValue();
          if (matchesIA64IntConstraint(Constraint[0], Val))
            Ops.push_back(DAG.getSignedTargetConstant(Val, DL, MVT::i64));
        }
      }
      return;
    case 'M':
    case 'R':
      if (const auto *C = dyn_cast<ConstantSDNode>(Op)) {
        if (C->getAPIntValue().getSignificantBits() <= 64) {
          int64_t Val = C->getSExtValue();
          if (matchesIA64IntConstraint(Constraint[0], Val))
            Ops.push_back(DAG.getTargetConstant(static_cast<uint64_t>(Val), DL,
                                                MVT::i64));
        }
      }
      return;
    case 'G':
      if (const auto *FC = dyn_cast<ConstantFPSDNode>(Op)) {
        if (FC->getValueAPF().isPosZero())
          Ops.push_back(DAG.getTargetConstantFP(*FC->getConstantFPValue(), DL,
                                                Op.getValueType()));
      }
      return;
    case 'H':
      if (const auto *FC = dyn_cast<ConstantFPSDNode>(Op)) {
        if (FC->getValueAPF().isExactlyValue(1.0))
          Ops.push_back(DAG.getTargetConstantFP(*FC->getConstantFPValue(), DL,
                                                Op.getValueType()));
      }
      return;
    default:
      break;
    }
  }
  TargetLowering::LowerAsmOperandForConstraint(Op, Constraint, Ops, DAG);
}

std::pair<unsigned, const TargetRegisterClass *>
IA64TargetLowering::getRegForInlineAsmConstraint(const TargetRegisterInfo *TRI,
                                                 StringRef Constraint,
                                                 MVT VT) const {
  if (Constraint.size() == 1) {
    switch (Constraint[0]) {
    case 'r':
      return {0U, &IA64::GRRegClass};
    case 'a':
      return {0U, &IA64::GR0_3RegClass};
    case 'f':
    case 'x':
      return {0U, &IA64::FRRegClass};
    case 'b':
      return {0U, &IA64::BRRegClass};
    case 'c':
      return {0U, &IA64::PR_NO0RegClass};
    case 'd':
    case 'e':
      // AR_M and AR_I are non-allocatable architectural register files; never
      // return a non-allocatable class with Reg == 0 (which would assert in
      // createVirtualRegister). Specific ARs are matched by named constraints
      // such as "{ar.lc}" or "{ar.ccv}" in the base class.
      return {0U, nullptr};
    default:
      break;
    }
  }
  return TargetLowering::getRegForInlineAsmConstraint(TRI, Constraint, VT);
}

//===----------------------------------------------------------------------===//
// Calling Convention Lowering (Formal Arguments, Calls, Returns)
//===----------------------------------------------------------------------===//

static bool functionHasMustTailCall(const Function &F) {
  for (const BasicBlock &BB : F)
    for (const Instruction &I : BB)
      if (const auto *CB = dyn_cast<CallBase>(&I))
        if (CB->isMustTailCall())
          return true;
  return false;
}

SDValue IA64TargetLowering::LowerFormalArguments(
    SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
    const SmallVectorImpl<ISD::InputArg> &Ins, const SDLoc &DL,
    SelectionDAG &DAG, SmallVectorImpl<SDValue> &InVals) const {
  MachineFunction &MF = DAG.getMachineFunction();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  const bool HasMustTail = functionHasMustTailCall(MF.getFunction());

  SmallVector<CCValAssign, 16> ArgLocs;
  IA64CCState CCInfo(CallConv, IsVarArg, MF, ArgLocs, *DAG.getContext());

  for (unsigned I = 0, E = Ins.size(); I != E; ++I) {
    CCInfo.setArgContext(/*IsFixed=*/true, Ins[I].OrigArgIndex,
                         Ins[I].PartOffset);
    if (CC_IA64(I, Ins[I].VT, Ins[I].VT, CCValAssign::Full, Ins[I].Flags,
                Ins[I].OrigTy, CCInfo))
      report_fatal_error("Unhandled IA-64 formal argument");
  }

  // Record incoming parameter register count (R32..R39).
  unsigned NumInSlots = CCInfo.getFirstUnallocated(IA64IntArgRegs);
  if (IsVarArg) {
    NumInSlots = 8;
    // Guarantee an entry `alloc` with sof >= 8 even for leaf varargs functions
    // so homing R32..R39 never triggers an Illegal Operation fault when the
    // caller passed fewer than 8 arguments. Skip forcing `alloc` for variadic
    // musttail thunks without va_start so pure vcall thunks stay frameless.
    if (!MFI.hasMustTailInVarArgFunc() || MFI.hasVAStart())
      IA64MFI->setForceAlloc(true);
  }
  IA64MFI->setNumIns(std::max(IA64MFI->getNumIns(), NumInSlots));

  SmallVector<SDValue, 8> OutChains;

  for (unsigned I = 0, E = ArgLocs.size(); I != E; ++I) {
    const CCValAssign &VA = ArgLocs[I];
    const ISD::InputArg &Arg = Ins[I];

    if (Arg.Flags.isByVal()) {
      const IA64ByValInfo *Info = CCInfo.findByValInfo(VA.getValNo());
      assert(Info && "Missing IA-64 byval metadata");

      if (Info->NumRegSlots == 0) {
        // Entire aggregate arrived on the caller stack at [entry_sp + 16 + off].
        int FI = MFI.CreateFixedObject(
            std::max(Info->Size, 1U),
            16 + static_cast<int64_t>(Info->StackOffset), /*IsImmutable=*/false);
        InVals.push_back(DAG.getFrameIndex(FI, MVT::i64));
        continue;
      }

      // Copy register-passed prefix (and any straddling stack tail) into a
      // contiguous local stack object.
      unsigned AllocSize =
          std::max(static_cast<unsigned>(alignTo(Info->Size, 8)), 8U);
      int LocalFI = MFI.CreateStackObject(AllocSize, Info->Alignment, false);
      SDValue BasePtr = DAG.getFrameIndex(LocalFI, MVT::i64);

      for (unsigned Slot = 0; Slot < Info->NumRegSlots; ++Slot) {
        MCRegister PReg = IA64IntArgRegs[Info->FirstRegSlot + Slot];
        Register VReg = addLiveInReg(MF, PReg, &IA64::GRRegClass);
        SDValue Val = DAG.getCopyFromReg(Chain, DL, VReg, MVT::i64);
        SDValue Ptr =
            (Slot == 0)
                ? BasePtr
                : DAG.getNode(ISD::ADD, DL, MVT::i64, BasePtr,
                              DAG.getConstant(Slot * 8ULL, DL, MVT::i64));
        OutChains.push_back(DAG.getStore(
            Chain, DL, Val, Ptr,
            MachinePointerInfo::getFixedStack(MF, LocalFI, Slot * 8)));
      }

      unsigned RegBytes = Info->NumRegSlots * 8U;
      if (Info->Size > RegBytes) {
        unsigned TailBytes = Info->Size - RegBytes;
        int TailFI = MFI.CreateFixedObject(
            TailBytes, 16 + static_cast<int64_t>(Info->StackOffset),
            /*IsImmutable=*/true);
        SDValue SrcPtr = DAG.getFrameIndex(TailFI, MVT::i64);
        SDValue DstPtr = DAG.getNode(ISD::ADD, DL, MVT::i64, BasePtr,
                                     DAG.getConstant(RegBytes, DL, MVT::i64));
        OutChains.push_back(DAG.getMemcpy(
            Chain, DL, DstPtr, SrcPtr,
            DAG.getConstant(TailBytes, DL, MVT::i64), Align(8), Align(8),
            /*isVol=*/false, /*AlwaysInline=*/false,
            /*CI=*/nullptr, std::nullopt,
            MachinePointerInfo::getFixedStack(MF, LocalFI, RegBytes),
            MachinePointerInfo::getFixedStack(MF, TailFI)));
      }

      InVals.push_back(BasePtr);
      continue;
    }

    if (const IA64F80GRPairInfo *F80Info =
            CCInfo.findF80GRPairInfo(VA.getValNo())) {
      // Reconstruct GR-pair passed f80 from R{32+2k}:R{32+2k+1} via a 16-byte
      // aligned stack slot and ldfe (Intel SCRA §8.5.3).
      int TmpFI = MFI.CreateStackObject(16, Align(16), false);
      SDValue TmpPtr = DAG.getFrameIndex(TmpFI, MVT::i64);
      SDValue TmpPtrHi = DAG.getNode(ISD::ADD, DL, MVT::i64, TmpPtr,
                                     DAG.getConstant(8, DL, MVT::i64));
      Register LoVReg = MF.addLiveIn(IA64IntArgRegs[F80Info->FirstRegSlot],
                                     &IA64::GRRegClass);
      Register HiVReg = MF.addLiveIn(IA64IntArgRegs[F80Info->FirstRegSlot + 1],
                                     &IA64::GRRegClass);
      SDValue LoVal = DAG.getCopyFromReg(Chain, DL, LoVReg, MVT::i64);
      SDValue HiVal = DAG.getCopyFromReg(Chain, DL, HiVReg, MVT::i64);
      SDValue StLo = DAG.getStore(
          Chain, DL, LoVal, TmpPtr,
          MachinePointerInfo::getFixedStack(MF, TmpFI, 0));
      SDValue StHi = DAG.getStore(
          Chain, DL, HiVal, TmpPtrHi,
          MachinePointerInfo::getFixedStack(MF, TmpFI, 8));
      SDValue StChain =
          DAG.getNode(ISD::TokenFactor, DL, MVT::Other, StLo, StHi);
      SDValue F80Val = DAG.getLoad(
          MVT::f80, DL, StChain, TmpPtr,
          MachinePointerInfo::getFixedStack(MF, TmpFI, 0));
      OutChains.push_back(F80Val.getValue(1));
      InVals.push_back(F80Val);
      continue;
    }

    if (VA.isRegLoc()) {
      EVT RegVT = VA.getLocVT();
      const TargetRegisterClass *RC = getRegClassFor(RegVT.getSimpleVT());
      Register VReg = MF.addLiveIn(VA.getLocReg(), RC);
      SDValue ArgVal = DAG.getCopyFromReg(Chain, DL, VReg, RegVT);

      if (Arg.Flags.isSRet()) {
        IA64MFI->setSRetReturnReg(VReg);
        if (Arg.Flags.isInReg())
          IA64MFI->setSRetInReg(true);
      }

      if (VA.getLocInfo() == CCValAssign::SExt)
        ArgVal = DAG.getNode(ISD::AssertSext, DL, RegVT, ArgVal,
                             DAG.getValueType(VA.getValVT()));
      else if (VA.getLocInfo() == CCValAssign::ZExt)
        ArgVal = DAG.getNode(ISD::AssertZext, DL, RegVT, ArgVal,
                             DAG.getValueType(VA.getValVT()));

      if (VA.getLocInfo() == CCValAssign::BCvt) {
        if (VA.getValVT() == MVT::f32 && RegVT == MVT::i64) {
          if (CCInfo.isUpperHalfF32(VA.getValNo()))
            ArgVal = DAG.getNode(ISD::SRL, DL, MVT::i64, ArgVal,
                                 DAG.getConstant(32, DL, MVT::i64));
          ArgVal = DAG.getNode(IA64ISD::SETF_S, DL, MVT::f32, ArgVal);
        } else {
          ArgVal = DAG.getNode(ISD::BITCAST, DL, VA.getValVT(), ArgVal);
        }
      } else if (EVT(VA.getValVT()) != RegVT) {
        ArgVal = DAG.getNode(ISD::TRUNCATE, DL, VA.getValVT(), ArgVal);
      }

      InVals.push_back(ArgVal);
    } else {
      assert(VA.isMemLoc() && "Expected register or memory location");
      // Stack overflow arguments start at [entry_sp + 16] above the mandatory
      // 16-byte caller scratch area. When the function contains a musttail
      // call, outgoing tail stack arguments may overwrite these incoming slots,
      // so mark them mutable and chain loads before any tail stores.
      unsigned ObjSize = VA.getLocVT().getStoreSize();
      int FI = MFI.CreateFixedObject(
          ObjSize, 16 + static_cast<int64_t>(VA.getLocMemOffset()),
          /*IsImmutable=*/!HasMustTail);
      SDValue FIN = DAG.getFrameIndex(FI, MVT::i64);
      SDValue LoadVal;
      SDValue LoadChain;
      if (VA.getValVT() == MVT::i1) {
        SDValue ByteVal = DAG.getExtLoad(
            ISD::ZEXTLOAD, DL, MVT::i64, Chain, FIN,
            MachinePointerInfo::getFixedStack(MF, FI), MVT::i8);
        LoadChain = ByteVal.getValue(1);
        LoadVal = DAG.getNode(ISD::TRUNCATE, DL, MVT::i1, ByteVal);
      } else if (VA.getLocVT() != VA.getValVT()) {
        LoadVal = DAG.getLoad(VA.getLocVT(), DL, Chain, FIN,
                              MachinePointerInfo::getFixedStack(MF, FI));
        LoadChain = LoadVal.getValue(1);
        if (VA.getLocInfo() == CCValAssign::BCvt)
          LoadVal = DAG.getNode(ISD::BITCAST, DL, VA.getValVT(), LoadVal);
        else
          LoadVal = DAG.getNode(ISD::TRUNCATE, DL, VA.getValVT(), LoadVal);
      } else {
        LoadVal = DAG.getLoad(VA.getValVT(), DL, Chain, FIN,
                              MachinePointerInfo::getFixedStack(MF, FI));
        LoadChain = LoadVal.getValue(1);
      }
      if (HasMustTail)
        OutChains.push_back(LoadChain);
      InVals.push_back(LoadVal);
    }
  }

  // Varargs homing: store unallocated parameter registers R{32+First}..R39
  // immediately below [entry_sp + 16] (spanning [-48 + 8*First .. +16)),
  // reusing the caller's 16-byte scratch area [0..+16) so va_list is a flat
  // contiguous pointer into both homed registers and stack overflow arguments.
  // Skip homing for variadic musttail thunks (e.g. C++ vcall thunks) that
  // never call va_start so they stay frameless and leave r32..r39/sp untouched.
  if (IsVarArg && (!MFI.hasMustTailInVarArgFunc() || MFI.hasVAStart())) {
    unsigned FirstVarArgSlot = CCInfo.getFirstUnallocated(IA64IntArgRegs);
    if (FirstVarArgSlot < 8) {
      unsigned NumHomeRegs = 8U - FirstVarArgSlot;
      int64_t HomeStartOffset = -48 + static_cast<int64_t>(FirstVarArgSlot) * 8;
      int VarArgsFI = MFI.CreateFixedObject(
          NumHomeRegs * 8U, HomeStartOffset, /*IsImmutable=*/false);
      IA64MFI->setVarArgsFrameIndex(VarArgsFI);
      // Homing unused argument registers with NaT-safe st8.spill updates
      // ar.unat, which is callee-saved on IA-64.
      IA64MFI->setNeedsUnatSave(true);
      IA64MFI->setHasVarArgsSpill(true);

      SDValue BasePtr = DAG.getFrameIndex(VarArgsFI, MVT::i64);
      for (unsigned Slot = FirstVarArgSlot; Slot < 8; ++Slot) {
        Register VReg =
            addLiveInReg(MF, IA64IntArgRegs[Slot], &IA64::GRRegClass);
        SDValue Val = DAG.getCopyFromReg(Chain, DL, VReg, MVT::i64);
        unsigned ByteOff = (Slot - FirstVarArgSlot) * 8U;
        SDValue StorePtr =
            (ByteOff == 0)
                ? BasePtr
                : DAG.getNode(ISD::ADD, DL, MVT::i64, BasePtr,
                              DAG.getConstant(ByteOff, DL, MVT::i64));
        MachineMemOperand *MMO = MF.getMachineMemOperand(
            MachinePointerInfo::getFixedStack(MF, VarArgsFI, ByteOff),
            MachineMemOperand::MOStore, 8, Align(8));
        OutChains.push_back(DAG.getMemIntrinsicNode(
            IA64ISD::ST8_SPILL, DL, DAG.getVTList(MVT::Other),
            {Chain, StorePtr, Val}, MVT::i64, MMO));
      }
    } else {
      int VarArgsFI = MFI.CreateFixedObject(
          8, 16 + static_cast<int64_t>(alignTo(CCInfo.getStackSize(), 8)),
          /*IsImmutable=*/false);
      IA64MFI->setVarArgsFrameIndex(VarArgsFI);
    }
  }

  // Variadic musttail thunks (such as C++ virtual member function pointer
  // vcall thunks) must forward all unallocated parameter registers (r32..r39,
  // f8..f15, and hidden sret r8) untouched to the musttail callee.
  if (IsVarArg && MFI.hasMustTailInVarArgFunc()) {
    SmallVectorImpl<ForwardedRegister> &Forwards =
        IA64MFI->getForwardedMustTailRegParms();
    Forwards.clear();
    for (MCPhysReg PReg : IA64IntArgRegs) {
      if (!CCInfo.isAllocated(PReg)) {
        Register VReg = addLiveInReg(MF, PReg, &IA64::GRRegClass);
        Forwards.emplace_back(VReg, PReg, MVT::i64);
      }
    }
    MVT FPVT = Subtarget.isTargetELF() ? MVT::f80 : MVT::f64;
    for (MCPhysReg PReg : IA64FPArgRegs) {
      if (!CCInfo.isAllocated(PReg)) {
        Register VReg = addLiveInReg(MF, PReg, &IA64::FRRegClass);
        Forwards.emplace_back(VReg, PReg, FPVT);
      }
    }
    if (!CCInfo.isAllocated(IA64::R8)) {
      Register VReg = addLiveInReg(MF, IA64::R8, &IA64::GRRegClass);
      Forwards.emplace_back(VReg, IA64::R8, MVT::i64);
    }
  }

  if (!OutChains.empty()) {
    OutChains.push_back(Chain);
    Chain = DAG.getNode(ISD::TokenFactor, DL, MVT::Other, OutChains);
  }

  return Chain;
}

SDValue IA64TargetLowering::LowerCall(TargetLowering::CallLoweringInfo &CLI,
                                      SmallVectorImpl<SDValue> &InVals) const {
  SelectionDAG &DAG = CLI.DAG;
  SDLoc &DL = CLI.DL;
  SmallVectorImpl<ISD::OutputArg> &Outs = CLI.Outs;
  SmallVectorImpl<SDValue> &OutVals = CLI.OutVals;
  SmallVectorImpl<ISD::InputArg> &Ins = CLI.Ins;
  SDValue Chain = CLI.Chain;
  SDValue Callee = CLI.Callee;
  CallingConv::ID CallConv = CLI.CallConv;
  bool IsVarArg = CLI.IsVarArg;

  const bool IsMustTail = CLI.CB && CLI.CB->isMustTailCall();
  // Lower musttail calls as genuine IA-64 tail calls (preserving caller RSE
  // frame, SP, b0, ar.pfs, and forwarded arguments); keep non-musttail sibling
  // calls as regular calls to preserve RSE/GP boundaries.
  if (IsMustTail) {
    if (!CLI.IsTailCall)
      report_fatal_error("IA-64 musttail call was not marked eligible for tail "
                         "call lowering");
  } else {
    CLI.IsTailCall = false;
  }
  const bool IsTailCall = CLI.IsTailCall;

  MachineFunction &MF = DAG.getMachineFunction();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  const DataLayout &DLay = DAG.getDataLayout();

  SmallVector<CCValAssign, 16> ArgLocs;
  IA64CCState CCInfo(CallConv, IsVarArg, MF, ArgLocs, *DAG.getContext());

  for (unsigned I = 0, E = Outs.size(); I != E; ++I) {
    CCInfo.setArgContext(!Outs[I].Flags.isVarArg(), Outs[I].OrigArgIndex,
                         Outs[I].PartOffset);
    if (CC_IA64(I, Outs[I].VT, Outs[I].VT, CCValAssign::Full, Outs[I].Flags,
                Outs[I].OrigTy, CCInfo))
      report_fatal_error("Unhandled IA-64 call argument");
  }

  unsigned NumBytes = 0;
  if (!IsTailCall) {
    // Record outgoing call presence and max OUT0..OUT7 slots for RSE alloc.
    unsigned NumOutSlots = CCInfo.getFirstUnallocated(IA64IntArgRegs);
    IA64MFI->setHasCalls(true);
    IA64MFI->setNumOuts(std::max(IA64MFI->getNumOuts(), NumOutSlots));

    // Every IA-64 call requires at least the 16-byte caller scratch area
    // [sp+0..sp+15] plus any overflow stack arguments starting at [sp+16].
    NumBytes = static_cast<unsigned>(alignTo(16 + CCInfo.getStackSize(), 16));
    Chain = DAG.getCALLSEQ_START(Chain, NumBytes, 0, DL);
  }

  SmallVector<std::pair<MCRegister, SDValue>, 16> RegsToPass;
  SmallVector<SDValue, 8> MemOpChains;
  SDValue StackPtr;

  auto getSP = [&]() -> SDValue {
    if (!StackPtr)
      StackPtr = DAG.getCopyFromReg(Chain, DL, IA64::R12, MVT::i64);
    return StackPtr;
  };

  for (unsigned I = 0, E = ArgLocs.size(); I != E; ++I) {
    const CCValAssign &VA = ArgLocs[I];
    const ISD::OutputArg &Out = Outs[I];
    SDValue Arg = OutVals[I];

    if (Out.Flags.isByVal()) {
      const IA64ByValInfo *Info = CCInfo.findByValInfo(VA.getValNo());
      assert(Info && "Missing IA-64 byval metadata in LowerCall");

      // Load register-passed prefix words into OUT{FirstRegSlot + slot}.
      Align SrcBaseAlign = Out.Flags.getNonZeroByValAlign();
      for (unsigned Slot = 0; Slot < Info->NumRegSlots; ++Slot) {
        unsigned ByteOff = Slot * 8U;
        unsigned RemBytes =
            (Info->Size > ByteOff) ? std::min(8U, Info->Size - ByteOff) : 0;
        if (RemBytes == 0)
          break;
        SDValue SrcPtr =
            (ByteOff == 0)
                ? Arg
                : DAG.getNode(ISD::ADD, DL, MVT::i64, Arg,
                              DAG.getConstant(ByteOff, DL, MVT::i64));
        Align WordAlign = commonAlignment(SrcBaseAlign, ByteOff);
        SDValue WordVal;
        if (RemBytes == 8) {
          WordVal = DAG.getLoad(MVT::i64, DL, Chain, SrcPtr,
                                MachinePointerInfo(), WordAlign);
        } else {
          // Assemble partial trailing bytes safely without reading past end.
          WordVal = DAG.getConstant(0, DL, MVT::i64);
          unsigned Cur = 0;
          while (Cur < RemBytes) {
            unsigned Chunk = (RemBytes - Cur >= 4)
                                 ? 4
                                 : ((RemBytes - Cur >= 2) ? 2 : 1);
            MVT ChunkVT =
                (Chunk == 4) ? MVT::i32 : ((Chunk == 2) ? MVT::i16 : MVT::i8);
            SDValue ChunkPtr =
                (Cur == 0)
                    ? SrcPtr
                    : DAG.getNode(ISD::ADD, DL, MVT::i64, SrcPtr,
                                  DAG.getConstant(Cur, DL, MVT::i64));
            SDValue Part = DAG.getExtLoad(
                ISD::ZEXTLOAD, DL, MVT::i64, Chain, ChunkPtr,
                MachinePointerInfo(), ChunkVT,
                commonAlignment(SrcBaseAlign, ByteOff + Cur));
            if (Cur > 0)
              Part = DAG.getNode(ISD::SHL, DL, MVT::i64, Part,
                                 DAG.getConstant(Cur * 8ULL, DL, MVT::i64));
            WordVal = DAG.getNode(ISD::OR, DL, MVT::i64, WordVal, Part);
            Cur += Chunk;
          }
        }
        MCRegister ArgReg = (IsTailCall ? IA64::R32 : IA64::OUT0) +
                            Info->FirstRegSlot + Slot;
        RegsToPass.push_back({ArgReg, WordVal});
      }

      unsigned RegBytes = Info->NumRegSlots * 8U;
      if (Info->Size > RegBytes) {
        unsigned TailBytes = Info->Size - RegBytes;
        SDValue SrcPtr = DAG.getNode(ISD::ADD, DL, MVT::i64, Arg,
                                     DAG.getConstant(RegBytes, DL, MVT::i64));
        SDValue DstPtr;
        MachinePointerInfo DstMPI;
        if (IsTailCall) {
          int TailFI = MFI.CreateFixedObject(
              TailBytes, 16 + static_cast<int64_t>(Info->StackOffset),
              /*IsImmutable=*/false);
          DstPtr = DAG.getFrameIndex(TailFI, MVT::i64);
          DstMPI = MachinePointerInfo::getFixedStack(MF, TailFI);
        } else {
          DstPtr = DAG.getNode(
              ISD::ADD, DL, MVT::i64, getSP(),
              DAG.getConstant(16 + Info->StackOffset, DL, MVT::i64));
          DstMPI = MachinePointerInfo::getStack(MF, 16 + Info->StackOffset);
        }
        Align DstAlign = (Info->NumRegSlots > 0) ? Align(8) : Info->Alignment;
        Align SrcTailAlign = commonAlignment(SrcBaseAlign, RegBytes);
        // Always inline outgoing byval stack-tail copies inside CALLSEQ_START
        // .. CALLSEQ_END so SelectionDAG never nests a memcpy libcall.
        MemOpChains.push_back(DAG.getMemcpy(
            Chain, DL, DstPtr, SrcPtr,
            DAG.getConstant(TailBytes, DL, MVT::i64), DstAlign, SrcTailAlign,
            /*isVol=*/false, /*AlwaysInline=*/true,
            /*CI=*/nullptr, std::nullopt, DstMPI, MachinePointerInfo()));
      }
      continue;
    }

    if (const IA64F80GRPairInfo *F80Info =
            CCInfo.findF80GRPairInfo(VA.getValNo())) {
      // Pass f80 in even-aligned OUT{2k}:OUT{2k+1} (or R{32+2k}:R{32+2k+1}
      // for tail calls) via stfe + two ld8 loads (SCRA §8.5.3).
      int TmpFI = MF.getFrameInfo().CreateStackObject(16, Align(16), false);
      SDValue TmpPtr = DAG.getFrameIndex(TmpFI, MVT::i64);
      SDValue TmpPtrHi = DAG.getNode(ISD::ADD, DL, MVT::i64, TmpPtr,
                                     DAG.getConstant(8, DL, MVT::i64));
      SDValue StChain = DAG.getStore(
          Chain, DL, Arg, TmpPtr,
          MachinePointerInfo::getFixedStack(MF, TmpFI, 0));
      SDValue Lo = DAG.getLoad(
          MVT::i64, DL, StChain, TmpPtr,
          MachinePointerInfo::getFixedStack(MF, TmpFI, 0));
      SDValue Hi = DAG.getLoad(
          MVT::i64, DL, StChain, TmpPtrHi,
          MachinePointerInfo::getFixedStack(MF, TmpFI, 8));
      MemOpChains.push_back(Lo.getValue(1));
      MemOpChains.push_back(Hi.getValue(1));
      MCRegister PairBase = IsTailCall ? IA64::R32 : IA64::OUT0;
      RegsToPass.push_back({PairBase + F80Info->FirstRegSlot, Lo});
      RegsToPass.push_back({PairBase + F80Info->FirstRegSlot + 1, Hi});
      if (F80Info->ShadowFReg)
        RegsToPass.push_back({F80Info->ShadowFReg, Arg});
      continue;
    }

    SDValue OrigArg = Arg;

    // Apply calling-convention promotions / bitcasts.
    switch (VA.getLocInfo()) {
    case CCValAssign::Full:
      break;
    case CCValAssign::SExt:
      Arg = DAG.getNode(ISD::SIGN_EXTEND, DL, VA.getLocVT(), Arg);
      break;
    case CCValAssign::ZExt:
      Arg = DAG.getNode(ISD::ZERO_EXTEND, DL, VA.getLocVT(), Arg);
      break;
    case CCValAssign::AExt:
      Arg = DAG.getNode(ISD::ANY_EXTEND, DL, VA.getLocVT(), Arg);
      break;
    case CCValAssign::BCvt:
      if (Arg.getValueType() == MVT::f32 && VA.getLocVT() == MVT::i64) {
        // Transfer 32-bit IEEE single bits directly to GR via getf.s.
        Arg = DAG.getNode(IA64ISD::GETF_S, DL, MVT::i64, Arg);
      } else {
        Arg = DAG.getNode(ISD::BITCAST, DL, VA.getLocVT(), Arg);
      }
      break;
    default:
      llvm_unreachable("Unsupported IA-64 call argument LocInfo");
    }

    if (VA.isRegLoc()) {
      MCRegister TargetReg = IsTailCall ? MCRegister(VA.getLocReg())
                                        : mapInRegToOutReg(VA.getLocReg());
      if (CCInfo.isUpperHalfF32(VA.getValNo())) {
        Arg = DAG.getNode(ISD::SHL, DL, MVT::i64, Arg,
                          DAG.getConstant(32, DL, MVT::i64));
        bool Merged = false;
        for (auto &[Reg, Val] : RegsToPass) {
          if (Reg == TargetReg) {
            Val = DAG.getNode(ISD::OR, DL, MVT::i64, Val, Arg);
            Merged = true;
            break;
          }
        }
        if (!Merged)
          RegsToPass.push_back({TargetReg, Arg});
      } else {
        RegsToPass.push_back({TargetReg, Arg});
      }
      if (MCRegister ShadowFReg = CCInfo.findVarArgFPShadow(VA.getValNo()))
        RegsToPass.push_back({ShadowFReg, OrigArg});
    } else {
      assert(VA.isMemLoc() && "Expected register or memory location");
      int64_t StackOff = 16 + static_cast<int64_t>(VA.getLocMemOffset());
      if (IsTailCall) {
        int ArgFI = MFI.CreateFixedObject(VA.getLocVT().getStoreSize(),
                                          StackOff, /*IsImmutable=*/false);
        SDValue Ptr = DAG.getFrameIndex(ArgFI, MVT::i64);
        MemOpChains.push_back(DAG.getStore(
            Chain, DL, Arg, Ptr, MachinePointerInfo::getFixedStack(MF, ArgFI)));
      } else {
        SDValue Ptr = DAG.getNode(ISD::ADD, DL, MVT::i64, getSP(),
                                  DAG.getConstant(StackOff, DL, MVT::i64));
        MemOpChains.push_back(DAG.getStore(
            Chain, DL, Arg, Ptr, MachinePointerInfo::getStack(MF, StackOff)));
      }
    }
  }

  if (IsMustTail && IsVarArg) {
    for (const ForwardedRegister &FR :
         IA64MFI->getForwardedMustTailRegParms()) {
      bool AlreadyAssigned = llvm::any_of(
          RegsToPass, [&](const auto &P) { return P.first == FR.PReg; });
      if (!AlreadyAssigned) {
        SDValue Val = DAG.getCopyFromReg(Chain, DL, FR.VReg, FR.VT);
        RegsToPass.push_back({FR.PReg, Val});
      }
    }
  }

  if (!MemOpChains.empty())
    Chain = DAG.getNode(ISD::TokenFactor, DL, MVT::Other, MemOpChains);

  // Copy argument values into physical OUT0..OUT7 (or R32..R39 for tail calls),
  // F8..F15, and R8 (sret).
  SDValue InGlue;
  for (const auto &[Reg, Val] : RegsToPass) {
    Chain = DAG.getCopyToReg(Chain, DL, Reg, Val, InGlue);
    InGlue = Chain.getValue(1);
  }

  // Classify direct vs. indirect call target.
  bool IsDirect = false;
  bool IsDLLImport = false;
  if (auto *G = dyn_cast<GlobalAddressSDNode>(Callee)) {
    if (G->getOffset() == 0) {
      const GlobalValue *GV = G->getGlobal();
      if (Subtarget.isTargetCOFF() && GV->hasDLLImportStorageClass()) {
        // Windows __declspec(dllimport) calls load the Plabel VA from __imp_fn
        // and execute an indirect call through the Plabel.
        SDValue ImpSym = DAG.getTargetGlobalAddress(GV, DL, MVT::i64, 0,
                                                    IA64II::MO_DLLIMPORT);
        Callee = DAG.getNode(IA64ISD::LOAD_FPTR, DL, MVT::i64, ImpSym);
        IsDirect = false;
        IsDLLImport = true;
      } else {
        Callee = DAG.getTargetGlobalAddress(GV, DL, MVT::i64, 0,
                                            IA64II::MO_CALL_TARGET);
        IsDirect = true;
      }
    }
  } else if (auto *S = dyn_cast<ExternalSymbolSDNode>(Callee)) {
    Callee = DAG.getTargetExternalSymbol(S->getSymbol(), MVT::i64,
                                         IA64II::MO_CALL_TARGET);
    IsDirect = true;
  }

  SmallVector<SDValue, 16> Ops;
  Ops.push_back(Chain);
  Ops.push_back(Callee);

  if (!IsTailCall) {
    // Attach call-preserved register mask so RAGreedy preserves stacked locals
    // R32..R112 across calls without spilling.
    const TargetRegisterInfo *TRI = Subtarget.getRegisterInfo();
    const uint32_t *Mask = TRI->getCallPreservedMask(MF, CallConv);
    assert(Mask && "Missing IA-64 call-preserved register mask");
    Ops.push_back(DAG.getRegisterMask(Mask));
  }

  for (const auto &[Reg, Val] : RegsToPass)
    Ops.push_back(DAG.getRegister(Reg, Val.getValueType()));

  if (InGlue)
    Ops.push_back(InGlue);

  if (IsTailCall) {
    MFI.setHasTailCall();
    if (IsDirect)
      return DAG.getNode(IA64ISD::TAIL_CALL, DL, MVT::Other, Ops);

    uint64_t DescBytes =
        (Subtarget.hasConstantGP() || Subtarget.hasAutoPIC()) ? 8 : 16;
    const Value *CalledVal = CLI.CB ? CLI.CB->getCalledOperand() : nullptr;
    MachinePointerInfo DescMPI(CalledVal);
    MachineMemOperand::Flags DescFlags = MachineMemOperand::MOLoad;
    if (IsDLLImport || isProvablyImmutableDescriptor(CalledVal)) {
      DescFlags |= MachineMemOperand::MOInvariant;
    } else if (Subtarget.hasInvariantFunctionDescriptors() &&
               !mayBeLocallyConstructedDescriptor(CalledVal)) {
      DescFlags |= MachineMemOperand::MOInvariant;
    }
    MachineMemOperand *DescMMO =
        MF.getMachineMemOperand(DescMPI, DescFlags, DescBytes, Align(8));
    return DAG.getMemIntrinsicNode(IA64ISD::TAIL_CALL_IND, DL,
                                   DAG.getVTList(MVT::Other), Ops, MVT::i64,
                                   DescMMO);
  }

  SDVTList NodeTys = DAG.getVTList(MVT::Other, MVT::Glue);
  if (IsDirect) {
    Chain = DAG.getNode(IA64ISD::CALL, DL, NodeTys, Ops);
  } else {
    // Attach a descriptor-load MachineMemOperand referencing the called value
    // so post-RA scheduling can hoist `ld8 EntryReg = [Fptr]` + `mov b6` above
    // unrelated stores in the same block while preserving exact aliasing
    // against dynamically constructed function descriptors.
    uint64_t DescBytes =
        (Subtarget.hasConstantGP() || Subtarget.hasAutoPIC()) ? 8 : 16;
    const Value *CalledVal = CLI.CB ? CLI.CB->getCalledOperand() : nullptr;
    MachinePointerInfo DescMPI(CalledVal);
    MachineMemOperand::Flags DescFlags = MachineMemOperand::MOLoad;
    if (IsDLLImport || isProvablyImmutableDescriptor(CalledVal)) {
      DescFlags |= MachineMemOperand::MOInvariant;
    } else if (Subtarget.hasInvariantFunctionDescriptors() &&
               !mayBeLocallyConstructedDescriptor(CalledVal)) {
      DescFlags |= MachineMemOperand::MOInvariant;
    }
    MachineMemOperand *DescMMO =
        MF.getMachineMemOperand(DescMPI, DescFlags, DescBytes, Align(8));
    Chain = DAG.getMemIntrinsicNode(IA64ISD::CALL_IND, DL, NodeTys, Ops,
                                    MVT::i64, DescMMO);
  }
  InGlue = Chain.getValue(1);

  Chain = DAG.getCALLSEQ_END(Chain, NumBytes, 0, InGlue, DL);
  InGlue = Chain.getValue(1);

  // Collect call return values from R8..R11 and F8..F15.
  SmallVector<CCValAssign, 16> RVLocs;
  CCState RVInfo(CallConv, IsVarArg, MF, RVLocs, *DAG.getContext());
  RVInfo.AnalyzeCallResult(Ins, RetCC_IA64);

  for (const CCValAssign &VA : RVLocs) {
    assert(VA.isRegLoc() && "IA-64 return values must be in registers");
    SDValue Val =
        DAG.getCopyFromReg(Chain, DL, VA.getLocReg(), VA.getLocVT(), InGlue);
    Chain = Val.getValue(1);
    InGlue = Val.getValue(2);

    if (VA.getValVT() != VA.getLocVT()) {
      if (VA.getLocInfo() == CCValAssign::BCvt)
        Val = DAG.getNode(ISD::BITCAST, DL, VA.getValVT(), Val);
      else
        Val = DAG.getNode(ISD::TRUNCATE, DL, VA.getValVT(), Val);
    }
    InVals.push_back(Val);
  }

  (void)DLay;
  return Chain;
}

SDValue IA64TargetLowering::LowerReturn(
    SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
    const SmallVectorImpl<ISD::OutputArg> &Outs,
    const SmallVectorImpl<SDValue> &OutVals, const SDLoc &DL,
    SelectionDAG &DAG) const {
  MachineFunction &MF = DAG.getMachineFunction();

  SmallVector<CCValAssign, 16> RVLocs;
  CCState CCInfo(CallConv, IsVarArg, MF, RVLocs, *DAG.getContext());
  CCInfo.AnalyzeReturn(Outs, RetCC_IA64);

  SDValue Glue;
  SmallVector<SDValue, 8> RetOps(1, Chain);

  for (unsigned I = 0, E = RVLocs.size(); I != E; ++I) {
    const CCValAssign &VA = RVLocs[I];
    assert(VA.isRegLoc() && "IA-64 return values must be in registers");
    SDValue Val = OutVals[I];

    switch (VA.getLocInfo()) {
    case CCValAssign::Full:
      break;
    case CCValAssign::SExt:
      Val = DAG.getNode(ISD::SIGN_EXTEND, DL, VA.getLocVT(), Val);
      break;
    case CCValAssign::ZExt:
      Val = DAG.getNode(ISD::ZERO_EXTEND, DL, VA.getLocVT(), Val);
      break;
    case CCValAssign::AExt:
      Val = DAG.getNode(ISD::ANY_EXTEND, DL, VA.getLocVT(), Val);
      break;
    case CCValAssign::BCvt:
      Val = DAG.getNode(ISD::BITCAST, DL, VA.getLocVT(), Val);
      break;
    default:
      llvm_unreachable("Unsupported IA-64 return LocInfo");
    }

    Chain = DAG.getCopyToReg(Chain, DL, VA.getLocReg(), Val, Glue);
    Glue = Chain.getValue(1);
    RetOps.push_back(DAG.getRegister(VA.getLocReg(), VA.getLocVT()));
  }

  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();
  if (IA64MFI->getSRetInReg() && IA64MFI->getSRetReturnReg() &&
      RVLocs.empty()) {
    SDValue Val =
        DAG.getCopyFromReg(Chain, DL, IA64MFI->getSRetReturnReg(), MVT::i64);
    Chain = DAG.getCopyToReg(Chain, DL, IA64::R8, Val, Glue);
    Glue = Chain.getValue(1);
    RetOps.push_back(DAG.getRegister(IA64::R8, MVT::i64));
  }

  RetOps[0] = Chain;
  if (Glue)
    RetOps.push_back(Glue);

  return DAG.getNode(IA64ISD::RET_FLAG, DL, MVT::Other, RetOps);
}

//===----------------------------------------------------------------------===//
// Custom Operation Lowering
//===----------------------------------------------------------------------===//

/// Synthesize `X * M` (M >= 1) in at most \p MaxOps 1-cycle IA-64 A-unit ops
/// (`shladd`, `add`, `sub`, `shl`) to avoid the ~15-cycle `setf.sig + xma.l +
/// getf.sig` round-trip.
static SDValue synthesizeMulByPosConst(SDValue X, uint64_t M, unsigned MaxOps,
                                       const SDLoc &DL, SelectionDAG &DAG) {
  auto shl = [&](SDValue V, unsigned Sh) {
    return DAG.getNode(ISD::SHL, DL, MVT::i64, V,
                       DAG.getConstant(Sh, DL, MVT::i64));
  };
  auto shladd = [&](SDValue V, unsigned Sh, SDValue Add) {
    return DAG.getNode(ISD::ADD, DL, MVT::i64, shl(V, Sh), Add);
  };

  if (M == 1)
    return X;
  if (MaxOps == 0)
    return SDValue();

  unsigned TZ = llvm::countr_zero(M);
  if (TZ > 0) {
    if (M == (1ULL << TZ))
      return shl(X, TZ);
    if (MaxOps < 2)
      return SDValue();
    if (SDValue Sub =
            synthesizeMulByPosConst(X, M >> TZ, MaxOps - 1, DL, DAG))
      return shl(Sub, TZ);
    return SDValue();
  }

  // 1-op shladd: M in {3, 5, 9, 17}.
  if (M == 3 || M == 5 || M == 9 || M == 17)
    return shladd(X, llvm::countr_zero(M - 1), X);

  if (MaxOps < 2)
    return SDValue();

  // 2-op: 2^k + 1 or 2^k - 1.
  if (isPowerOf2_64(M - 1))
    return DAG.getNode(ISD::ADD, DL, MVT::i64,
                       shl(X, llvm::countr_zero(M - 1)), X);
  if (M != ~0ULL && isPowerOf2_64(M + 1))
    return DAG.getNode(ISD::SUB, DL, MVT::i64,
                       shl(X, llvm::countr_zero(M + 1)), X);

  // Factored shladd: M = F * Q, trying larger factors first so 45=9*5, 81=9*9,
  // 153=17*9 take 2 ops instead of 3.
  for (uint64_t F : {17ULL, 9ULL, 5ULL, 3ULL}) {
    if (M % F == 0) {
      if (SDValue Q =
              synthesizeMulByPosConst(X, M / F, MaxOps - 1, DL, DAG))
        return shladd(Q, llvm::countr_zero(F - 1), Q);
    }
  }

  // 3-op / 2-cycle parallel decomposition: M = 2^k +/- F for F in {3,5,9,17}
  // (e.g. 29=32-3, 59=64-5, 61=64-3, 67=64+3, 118=2*(64-5), 236=4*(64-5)).
  // Check before the recursive additive shladd loop so 2^k - 3 and 2^k + F
  // emit 2-cycle parallel (shl x, k) +/- shladd(x, s, x) rather than a 3-cycle
  // serial chain; iterative deepening guarantees <=2-op constants are already
  // solved at lower budgets.
  if (MaxOps >= 3) {
    for (uint64_t F : {3ULL, 5ULL, 9ULL, 17ULL}) {
      unsigned S = llvm::countr_zero(F - 1);
      if (M > F && isPowerOf2_64(M - F)) {
        unsigned K = llvm::countr_zero(M - F);
        return DAG.getNode(ISD::ADD, DL, MVT::i64, shl(X, K), shladd(X, S, X));
      }
      if (M <= ~0ULL - F && isPowerOf2_64(M + F)) {
        unsigned K = llvm::countr_zero(M + F);
        return DAG.getNode(ISD::SUB, DL, MVT::i64, shl(X, K), shladd(X, S, X));
      }
    }
  }

  // Additive shladd: M = (A << s) + 1 for s in 1..4 (e.g. 11, 13, 19, 37, 41).
  for (unsigned S = 1; S <= 4; ++S) {
    if (((M - 1) & ((1ULL << S) - 1)) == 0) {
      if (SDValue A =
              synthesizeMulByPosConst(X, (M - 1) >> S, MaxOps - 1, DL, DAG))
        return shladd(A, S, X);
    }
  }

  // Subtractive: M = (A << s) - 1 for s in 1..4 (e.g. 23, 39, 79).
  if (MaxOps >= 3 && M != ~0ULL) {
    for (unsigned S = 1; S <= 4; ++S) {
      if (((M + 1) & ((1ULL << S) - 1)) == 0) {
        if (SDValue A =
                synthesizeMulByPosConst(X, (M + 1) >> S, MaxOps - 2, DL, DAG))
          return DAG.getNode(ISD::SUB, DL, MVT::i64, shl(A, S), X);
      }
    }
  }

  return SDValue();
}

//===----------------------------------------------------------------------===//
// 64-Bit Packed Integer SIMD Lowering (v8i8, v4i16, v2i32 on GR)
//===----------------------------------------------------------------------===//

static bool isPackedIntVectorVT(EVT VT) {
  return VT == MVT::v8i8 || VT == MVT::v4i16 || VT == MVT::v2i32;
}

static SDValue makeZeroPackedVec(MVT VT, const SDLoc &DL, SelectionDAG &DAG) {
  return DAG.getBitcast(VT, DAG.getConstant(0, DL, MVT::i64));
}

static SDValue emitSplatPackedVec(MVT VT, SDValue Scalar, const SDLoc &DL,
                                  SelectionDAG &DAG) {
  if (auto *CN = dyn_cast<ConstantSDNode>(Scalar)) {
    unsigned NumElts = VT.getVectorNumElements();
    unsigned EltBits = 64U / NumElts;
    uint64_t EltMask = (EltBits == 64) ? ~0ULL : ((1ULL << EltBits) - 1ULL);
    uint64_t Lane = CN->getZExtValue() & EltMask;
    uint64_t Packed = 0;
    for (unsigned I = 0; I < NumElts; ++I)
      Packed |= Lane << (I * EltBits);
    return DAG.getBitcast(VT, DAG.getConstant(Packed, DL, MVT::i64));
  }
  if (Scalar.getValueType() != MVT::i64)
    Scalar = DAG.getNode(ISD::ANY_EXTEND, DL, MVT::i64, Scalar);
  SDValue InVec = DAG.getBitcast(VT, Scalar);
  if (VT == MVT::v8i8)
    return DAG.getNode(IA64ISD::MUX1, DL, MVT::v8i8, InVec,
                       DAG.getTargetConstant(0x0, DL, MVT::i64)); // @brcst
  if (VT == MVT::v4i16)
    return DAG.getNode(IA64ISD::MUX2, DL, MVT::v4i16, InVec,
                       DAG.getTargetConstant(0x0, DL, MVT::i64));
  return DAG.getNode(IA64ISD::MIX4_R, DL, MVT::v2i32, InVec, InVec);
}

SDValue IA64TargetLowering::lowerBUILD_VECTOR(SDValue Op,
                                              SelectionDAG &DAG) const {
  SDLoc DL(Op);
  MVT VT = Op.getSimpleValueType();
  unsigned NumElts = VT.getVectorNumElements();
  unsigned EltBits = 64U / NumElts;
  uint64_t EltMask = (EltBits == 64) ? ~0ULL : ((1ULL << EltBits) - 1ULL);

  bool AllConstOrUndef = true;
  uint64_t PackedConst = 0;
  SDValue SplatVal;
  bool IsSplat = true;

  for (unsigned I = 0; I < NumElts; ++I) {
    SDValue E = Op.getOperand(I);
    if (E.isUndef())
      continue;
    if (auto *CN = dyn_cast<ConstantSDNode>(E)) {
      PackedConst |= (CN->getZExtValue() & EltMask) << (I * EltBits);
    } else {
      AllConstOrUndef = false;
    }
    if (!SplatVal)
      SplatVal = E;
    else if (SplatVal != E)
      IsSplat = false;
  }

  if (AllConstOrUndef)
    return DAG.getBitcast(VT, DAG.getConstant(PackedConst, DL, MVT::i64));

  if (IsSplat && SplatVal)
    return emitSplatPackedVec(VT, SplatVal, DL, DAG);

  auto getEltAsVec = [&](unsigned Idx, MVT TargetVT) -> SDValue {
    SDValue E = Op.getOperand(Idx);
    if (E.isUndef())
      return makeZeroPackedVec(TargetVT, DL, DAG);
    if (E.getValueType() != MVT::i64)
      E = DAG.getNode(ISD::ANY_EXTEND, DL, MVT::i64, E);
    return DAG.getBitcast(TargetVT, E);
  };

  if (VT == MVT::v2i32) {
    SDValue E0 = getEltAsVec(0, MVT::v2i32);
    SDValue E1 = getEltAsVec(1, MVT::v2i32);
    return DAG.getNode(IA64ISD::MIX4_R, DL, MVT::v2i32, E1, E0);
  }
  if (VT == MVT::v4i16) {
    SDValue P01 = DAG.getNode(IA64ISD::MIX2_R, DL, MVT::v4i16,
                              getEltAsVec(1, MVT::v4i16),
                              getEltAsVec(0, MVT::v4i16));
    SDValue P23 = DAG.getNode(IA64ISD::MIX2_R, DL, MVT::v4i16,
                              getEltAsVec(3, MVT::v4i16),
                              getEltAsVec(2, MVT::v4i16));
    SDValue Packed = DAG.getNode(IA64ISD::MIX4_R, DL, MVT::v2i32,
                                 DAG.getBitcast(MVT::v2i32, P23),
                                 DAG.getBitcast(MVT::v2i32, P01));
    return DAG.getBitcast(MVT::v4i16, Packed);
  }
  // MVT::v8i8: 3-level binary mix tree (mix1.r -> mix2.r -> mix4.r).
  SDValue P01 = DAG.getNode(IA64ISD::MIX1_R, DL, MVT::v8i8,
                            getEltAsVec(1, MVT::v8i8),
                            getEltAsVec(0, MVT::v8i8));
  SDValue P23 = DAG.getNode(IA64ISD::MIX1_R, DL, MVT::v8i8,
                            getEltAsVec(3, MVT::v8i8),
                            getEltAsVec(2, MVT::v8i8));
  SDValue P45 = DAG.getNode(IA64ISD::MIX1_R, DL, MVT::v8i8,
                            getEltAsVec(5, MVT::v8i8),
                            getEltAsVec(4, MVT::v8i8));
  SDValue P67 = DAG.getNode(IA64ISD::MIX1_R, DL, MVT::v8i8,
                            getEltAsVec(7, MVT::v8i8),
                            getEltAsVec(6, MVT::v8i8));
  SDValue Q03 = DAG.getNode(IA64ISD::MIX2_R, DL, MVT::v4i16,
                            DAG.getBitcast(MVT::v4i16, P23),
                            DAG.getBitcast(MVT::v4i16, P01));
  SDValue Q47 = DAG.getNode(IA64ISD::MIX2_R, DL, MVT::v4i16,
                            DAG.getBitcast(MVT::v4i16, P67),
                            DAG.getBitcast(MVT::v4i16, P45));
  SDValue Packed = DAG.getNode(IA64ISD::MIX4_R, DL, MVT::v2i32,
                               DAG.getBitcast(MVT::v2i32, Q47),
                               DAG.getBitcast(MVT::v2i32, Q03));
  return DAG.getBitcast(MVT::v8i8, Packed);
}

SDValue IA64TargetLowering::lowerSPLAT_VECTOR(SDValue Op,
                                              SelectionDAG &DAG) const {
  return emitSplatPackedVec(Op.getSimpleValueType(), Op.getOperand(0),
                            SDLoc(Op), DAG);
}

SDValue IA64TargetLowering::lowerEXTRACT_VECTOR_ELT(SDValue Op,
                                                    SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue Vec = Op.getOperand(0);
  SDValue Idx = Op.getOperand(1);
  MVT VecVT = Vec.getSimpleValueType();
  MVT ResVT = Op.getSimpleValueType();
  unsigned NumElts = VecVT.getVectorNumElements();
  unsigned EltBits = 64U / NumElts;

  SDValue Bits = DAG.getBitcast(MVT::i64, Vec);
  SDValue Shifted;
  if (auto *CN = dyn_cast<ConstantSDNode>(Idx)) {
    unsigned Lane = static_cast<unsigned>(CN->getZExtValue()) & (NumElts - 1U);
    unsigned Shift = Lane * EltBits;
    Shifted = (Shift == 0)
                  ? Bits
                  : DAG.getNode(ISD::SRL, DL, MVT::i64, Bits,
                                DAG.getConstant(Shift, DL, MVT::i64));
  } else {
    unsigned ShiftLog2 = llvm::Log2_32(EltBits);
    SDValue ShiftAmt = DAG.getNode(ISD::SHL, DL, MVT::i64, Idx,
                                   DAG.getConstant(ShiftLog2, DL, MVT::i64));
    Shifted = DAG.getNode(ISD::SRL, DL, MVT::i64, Bits, ShiftAmt);
  }
  if (ResVT != MVT::i64)
    return DAG.getNode(ISD::TRUNCATE, DL, ResVT, Shifted);
  return Shifted;
}

SDValue IA64TargetLowering::lowerINSERT_VECTOR_ELT(SDValue Op,
                                                   SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue Vec = Op.getOperand(0);
  SDValue Val = Op.getOperand(1);
  SDValue Idx = Op.getOperand(2);
  MVT VT = Op.getSimpleValueType();
  unsigned NumElts = VT.getVectorNumElements();
  unsigned EltBits = 64U / NumElts;
  uint64_t EltMask = (1ULL << EltBits) - 1ULL;

  if (Val.getValueType() != MVT::i64)
    Val = DAG.getNode(ISD::ANY_EXTEND, DL, MVT::i64, Val);
  SDValue Bits = DAG.getBitcast(MVT::i64, Vec);
  SDValue MaskedVal = DAG.getNode(ISD::AND, DL, MVT::i64, Val,
                                  DAG.getConstant(EltMask, DL, MVT::i64));

  SDValue Res;
  if (auto *CN = dyn_cast<ConstantSDNode>(Idx)) {
    unsigned Lane = static_cast<unsigned>(CN->getZExtValue()) & (NumElts - 1U);
    unsigned Shift = Lane * EltBits;
    SDValue Cleared =
        DAG.getNode(ISD::AND, DL, MVT::i64, Bits,
                    DAG.getConstant(~(EltMask << Shift), DL, MVT::i64));
    SDValue Shifted =
        (Shift == 0)
            ? MaskedVal
            : DAG.getNode(ISD::SHL, DL, MVT::i64, MaskedVal,
                          DAG.getConstant(Shift, DL, MVT::i64));
    Res = DAG.getNode(ISD::OR, DL, MVT::i64, Cleared, Shifted);
  } else {
    unsigned ShiftLog2 = llvm::Log2_32(EltBits);
    SDValue Shift = DAG.getNode(ISD::SHL, DL, MVT::i64, Idx,
                                DAG.getConstant(ShiftLog2, DL, MVT::i64));
    SDValue LaneMask =
        DAG.getNode(ISD::SHL, DL, MVT::i64,
                    DAG.getConstant(EltMask, DL, MVT::i64), Shift);
    SDValue InvMask = DAG.getNode(ISD::XOR, DL, MVT::i64, LaneMask,
                                  DAG.getConstant(~0ULL, DL, MVT::i64));
    SDValue Cleared = DAG.getNode(ISD::AND, DL, MVT::i64, Bits, InvMask);
    SDValue Shifted = DAG.getNode(ISD::SHL, DL, MVT::i64, MaskedVal, Shift);
    Res = DAG.getNode(ISD::OR, DL, MVT::i64, Cleared, Shifted);
  }
  return DAG.getBitcast(VT, Res);
}

SDValue IA64TargetLowering::lowerVECTOR_SHUFFLE(SDValue Op,
                                                SelectionDAG &DAG) const {
  auto *SVN = cast<ShuffleVectorSDNode>(Op);
  SDLoc DL(Op);
  MVT VT = Op.getSimpleValueType();
  SDValue N0 = Op.getOperand(0);
  SDValue N1 = Op.getOperand(1);
  ArrayRef<int> Mask = SVN->getMask();
  int NumElts = static_cast<int>(VT.getVectorNumElements());

  auto matchMask = [&](ArrayRef<int> Pattern, bool SwapOps) -> bool {
    for (int I = 0; I < NumElts; ++I) {
      if (Mask[I] < 0)
        continue;
      int Expected = Pattern[I];
      if (SwapOps)
        Expected = (Expected < NumElts) ? (Expected + NumElts)
                                        : (Expected - NumElts);
      if (Mask[I] != Expected)
        return false;
    }
    return true;
  };

  // Single-source check.
  bool OnlyN0 = true;
  bool OnlyN1 = true;
  for (int M : Mask) {
    if (M < 0)
      continue;
    if (M >= NumElts)
      OnlyN0 = false;
    else
      OnlyN1 = false;
  }

  if (VT == MVT::v4i16) {
    // Any unary v4i16 permutation is a single hardware `mux2`.
    if (OnlyN0 || OnlyN1) {
      SDValue Src = OnlyN0 ? N0 : N1;
      unsigned Mht8 = 0;
      for (int I = 0; I < 4; ++I) {
        int Lane = (Mask[I] < 0) ? 0 : (Mask[I] & 3);
        Mht8 |= static_cast<unsigned>(Lane) << (2 * I);
      }
      return DAG.getNode(IA64ISD::MUX2, DL, MVT::v4i16, Src,
                         DAG.getTargetConstant(Mht8, DL, MVT::i64));
    }
    // Binary v4i16 unpack2 / mix2 patterns (note r2=hi/odd, r3=lo/even).
    static const int Unpack2L[4] = {0, 4, 1, 5};
    static const int Unpack2H[4] = {2, 6, 3, 7};
    static const int Mix2R[4] = {0, 4, 2, 6};
    static const int Mix2L[4] = {1, 5, 3, 7};
    if (matchMask(Unpack2L, false))
      return DAG.getNode(IA64ISD::UNPACK2_L, DL, MVT::v4i16, N1, N0);
    if (matchMask(Unpack2L, true))
      return DAG.getNode(IA64ISD::UNPACK2_L, DL, MVT::v4i16, N0, N1);
    if (matchMask(Unpack2H, false))
      return DAG.getNode(IA64ISD::UNPACK2_H, DL, MVT::v4i16, N1, N0);
    if (matchMask(Unpack2H, true))
      return DAG.getNode(IA64ISD::UNPACK2_H, DL, MVT::v4i16, N0, N1);
    if (matchMask(Mix2R, false))
      return DAG.getNode(IA64ISD::MIX2_R, DL, MVT::v4i16, N1, N0);
    if (matchMask(Mix2R, true))
      return DAG.getNode(IA64ISD::MIX2_R, DL, MVT::v4i16, N0, N1);
    if (matchMask(Mix2L, false))
      return DAG.getNode(IA64ISD::MIX2_L, DL, MVT::v4i16, N1, N0);
    if (matchMask(Mix2L, true))
      return DAG.getNode(IA64ISD::MIX2_L, DL, MVT::v4i16, N0, N1);
  } else if (VT == MVT::v2i32) {
    int M0 = Mask[0] < 0 ? 0 : Mask[0];
    int M1 = Mask[1] < 0 ? 0 : Mask[1];
    SDValue S0 = (M0 < 2) ? N0 : N1;
    SDValue S1 = (M1 < 2) ? N0 : N1;
    int L0 = M0 & 1;
    int L1 = M1 & 1;
    if (L0 == 0 && L1 == 0)
      return DAG.getNode(IA64ISD::MIX4_R, DL, MVT::v2i32, S1, S0);
    if (L0 == 1 && L1 == 1)
      return DAG.getNode(IA64ISD::MIX4_L, DL, MVT::v2i32, S1, S0);
  } else if (VT == MVT::v8i8) {
    if (OnlyN0 || OnlyN1) {
      SDValue Src = OnlyN0 ? N0 : N1;
      auto matchUnary = [&](ArrayRef<int> Pat) {
        for (int I = 0; I < 8; ++I)
          if (Mask[I] >= 0 && (Mask[I] & 7) != Pat[I])
            return false;
        return true;
      };
      static const int Brcst[8] = {0, 0, 0, 0, 0, 0, 0, 0};
      static const int Rev[8] = {7, 6, 5, 4, 3, 2, 1, 0};
      if (matchUnary(Brcst))
        return DAG.getNode(IA64ISD::MUX1, DL, MVT::v8i8, Src,
                           DAG.getTargetConstant(0x0, DL, MVT::i64));
      if (matchUnary(Rev))
        return DAG.getNode(IA64ISD::MUX1, DL, MVT::v8i8, Src,
                           DAG.getTargetConstant(0xB, DL, MVT::i64));
    }
    static const int Unpack1L[8] = {0, 8, 1, 9, 2, 10, 3, 11};
    static const int Unpack1H[8] = {4, 12, 5, 13, 6, 14, 7, 15};
    static const int Mix1R[8] = {0, 8, 2, 10, 4, 12, 6, 14};
    static const int Mix1L[8] = {1, 9, 3, 11, 5, 13, 7, 15};
    if (matchMask(Unpack1L, false))
      return DAG.getNode(IA64ISD::UNPACK1_L, DL, MVT::v8i8, N1, N0);
    if (matchMask(Unpack1L, true))
      return DAG.getNode(IA64ISD::UNPACK1_L, DL, MVT::v8i8, N0, N1);
    if (matchMask(Unpack1H, false))
      return DAG.getNode(IA64ISD::UNPACK1_H, DL, MVT::v8i8, N1, N0);
    if (matchMask(Unpack1H, true))
      return DAG.getNode(IA64ISD::UNPACK1_H, DL, MVT::v8i8, N0, N1);
    if (matchMask(Mix1R, false))
      return DAG.getNode(IA64ISD::MIX1_R, DL, MVT::v8i8, N1, N0);
    if (matchMask(Mix1R, true))
      return DAG.getNode(IA64ISD::MIX1_R, DL, MVT::v8i8, N0, N1);
    if (matchMask(Mix1L, false))
      return DAG.getNode(IA64ISD::MIX1_L, DL, MVT::v8i8, N1, N0);
    if (matchMask(Mix1L, true))
      return DAG.getNode(IA64ISD::MIX1_L, DL, MVT::v8i8, N0, N1);
  }

  // Generic fallback: extract lanes and rebuild with hardware mix tree.
  SmallVector<SDValue, 8> Elts;
  Elts.reserve(NumElts);
  for (int I = 0; I < NumElts; ++I) {
    int M = Mask[I];
    if (M < 0) {
      Elts.push_back(DAG.getUNDEF(MVT::i64));
      continue;
    }
    SDValue Src = (M < NumElts) ? N0 : N1;
    int Lane = (M < NumElts) ? M : (M - NumElts);
    Elts.push_back(DAG.getNode(ISD::EXTRACT_VECTOR_ELT, DL, MVT::i64, Src,
                               DAG.getConstant(Lane, DL, MVT::i64)));
  }
  return DAG.getBuildVector(VT, DL, Elts);
}

SDValue IA64TargetLowering::lowerVectorExtendInReg(SDValue Op,
                                                   SelectionDAG &DAG) const {
  SDLoc DL(Op);
  MVT DstVT = Op.getSimpleValueType();
  SDValue Src = Op.getOperand(0);
  MVT SrcVT = Src.getSimpleValueType();
  bool IsSExt = (Op.getOpcode() == ISD::SIGN_EXTEND_VECTOR_INREG);

  if (SrcVT == MVT::v8i8 && DstVT == MVT::v4i16) {
    SDValue Zero = makeZeroPackedVec(MVT::v8i8, DL, DAG);
    SDValue Hi = IsSExt ? DAG.getNode(IA64ISD::PCMP1_GT, DL, MVT::v8i8, Zero, Src)
                        : Zero;
    SDValue Unp = DAG.getNode(IA64ISD::UNPACK1_L, DL, MVT::v8i8, Hi, Src);
    return DAG.getBitcast(MVT::v4i16, Unp);
  }
  if (SrcVT == MVT::v4i16 && DstVT == MVT::v2i32) {
    SDValue Zero = makeZeroPackedVec(MVT::v4i16, DL, DAG);
    SDValue Hi = IsSExt ? DAG.getNode(IA64ISD::PCMP2_GT, DL, MVT::v4i16, Zero, Src)
                        : Zero;
    SDValue Unp = DAG.getNode(IA64ISD::UNPACK2_L, DL, MVT::v4i16, Hi, Src);
    return DAG.getBitcast(MVT::v2i32, Unp);
  }
  if (SrcVT == MVT::v8i8 && DstVT == MVT::v2i32) {
    SDValue Zero8 = makeZeroPackedVec(MVT::v8i8, DL, DAG);
    SDValue Hi8 =
        IsSExt ? DAG.getNode(IA64ISD::PCMP1_GT, DL, MVT::v8i8, Zero8, Src)
               : Zero8;
    SDValue Mid = DAG.getBitcast(
        MVT::v4i16, DAG.getNode(IA64ISD::UNPACK1_L, DL, MVT::v8i8, Hi8, Src));
    SDValue Zero16 = makeZeroPackedVec(MVT::v4i16, DL, DAG);
    SDValue Hi16 =
        IsSExt ? DAG.getNode(IA64ISD::PCMP2_GT, DL, MVT::v4i16, Zero16, Mid)
               : Zero16;
    SDValue Unp = DAG.getNode(IA64ISD::UNPACK2_L, DL, MVT::v4i16, Hi16, Mid);
    return DAG.getBitcast(MVT::v2i32, Unp);
  }
  return SDValue();
}

SDValue IA64TargetLowering::lowerVectorMUL(SDValue Op,
                                           SelectionDAG &DAG) const {
  SDLoc DL(Op);
  MVT VT = Op.getSimpleValueType();
  if (VT != MVT::v2i32)
    return SDValue();

  SDValue LHS = Op.getOperand(0);
  SDValue RHS = Op.getOperand(1);

  // In a v2i32 GR, lane 0 sits in bits [31:0] (low16 = halfword 0) and lane 1
  // sits in bits [63:32] (low16 = halfword 2). Whenever every 32-bit lane of
  // both operands fits in signed int16_t (>= 17 sign bits), a single hardware
  // `pmpy2.r` computes both 32-bit products directly with zero shuffles.
  auto isSigned16SafeV2I32 = [&](SDValue V) -> bool {
    if (DAG.ComputeNumSignBits(V) >= 17)
      return true;
    if (V.getOpcode() == IA64ISD::PSHR4_IMM) {
      if (auto *CN = dyn_cast<ConstantSDNode>(V.getOperand(1)))
        if (CN->getZExtValue() >= 16)
          return true;
    }
    if (V.getOpcode() == IA64ISD::PSHR4_U_IMM) {
      if (auto *CN = dyn_cast<ConstantSDNode>(V.getOperand(1)))
        if (CN->getZExtValue() >= 17)
          return true;
    }
    if (V.getOpcode() == ISD::AND) {
      for (unsigned OpI = 0; OpI < 2; ++OpI) {
        SDValue Mask = V.getOperand(OpI);
        if (Mask.getOpcode() == ISD::BITCAST) {
          if (auto *CN = dyn_cast<ConstantSDNode>(Mask.getOperand(0))) {
            uint64_t M = CN->getZExtValue();
            if (((M & 0xFFFF8000ULL) == 0) &&
                (((M >> 32) & 0xFFFF8000ULL) == 0))
              return true;
          }
        }
      }
    }
    return false;
  };
  if (isSigned16SafeV2I32(LHS) && isSigned16SafeV2I32(RHS)) {
    return DAG.getNode(IA64ISD::PMPY2_R, DL, MVT::v2i32,
                       DAG.getBitcast(MVT::v4i16, LHS),
                       DAG.getBitcast(MVT::v4i16, RHS));
  }

  // General 32x32 -> 32 v2i32 multiply: scalarize two i64 multiplies + mix4.r.
  SDValue LBits = DAG.getBitcast(MVT::i64, LHS);
  SDValue RBits = DAG.getBitcast(MVT::i64, RHS);
  SDValue LHi =
      DAG.getNode(ISD::SRL, DL, MVT::i64, LBits, DAG.getConstant(32, DL, MVT::i64));
  SDValue RHi =
      DAG.getNode(ISD::SRL, DL, MVT::i64, RBits, DAG.getConstant(32, DL, MVT::i64));
  SDValue P0 = DAG.getNode(ISD::MUL, DL, MVT::i64, LBits, RBits);
  SDValue P1 = DAG.getNode(ISD::MUL, DL, MVT::i64, LHi, RHi);
  return DAG.getNode(IA64ISD::MIX4_R, DL, MVT::v2i32,
                     DAG.getBitcast(MVT::v2i32, P1),
                     DAG.getBitcast(MVT::v2i32, P0));
}

SDValue IA64TargetLowering::lowerVectorShift(SDValue Op,
                                             SelectionDAG &DAG) const {
  SDLoc DL(Op);
  MVT VT = Op.getSimpleValueType();
  if (VT != MVT::v4i16 && VT != MVT::v2i32)
    return SDValue();

  SDValue Val = Op.getOperand(0);
  SDValue Amt = Op.getOperand(1);
  unsigned EltBits = VT.getScalarSizeInBits();
  unsigned NumElts = VT.getVectorNumElements();
  uint64_t EltMask = (1ULL << EltBits) - 1ULL;

  // Match splat constant shift amount (SPLAT_VECTOR, BUILD_VECTOR, or
  // BITCAST(i64 const)).
  std::optional<uint64_t> SplatAmt;
  if (Amt.getOpcode() == ISD::SPLAT_VECTOR) {
    if (auto *CN = dyn_cast<ConstantSDNode>(Amt.getOperand(0)))
      SplatAmt = CN->getZExtValue() & EltMask;
  } else if (auto *BV = dyn_cast<BuildVectorSDNode>(Amt)) {
    APInt SplatVal, SplatUndef;
    unsigned SplatBitSize = 0;
    bool HasAnyUndefs = false;
    if (BV->isConstantSplat(SplatVal, SplatUndef, SplatBitSize, HasAnyUndefs,
                            EltBits))
      SplatAmt = SplatVal.getZExtValue() & EltMask;
  } else if (Amt.getOpcode() == ISD::BITCAST) {
    if (auto *CN = dyn_cast<ConstantSDNode>(Amt.getOperand(0))) {
      uint64_t Raw = CN->getZExtValue();
      uint64_t Lane0 = Raw & EltMask;
      bool AllEq = true;
      for (unsigned I = 1; I < NumElts; ++I) {
        if (((Raw >> (I * EltBits)) & EltMask) != Lane0) {
          AllEq = false;
          break;
        }
      }
      if (AllEq)
        SplatAmt = Lane0;
    }
  }
  if (!SplatAmt || *SplatAmt >= EltBits)
    return SDValue();
  if (*SplatAmt == 0)
    return Val;

  unsigned TargetOpc = 0;
  switch (Op.getOpcode()) {
  case ISD::SHL:
    TargetOpc = (VT == MVT::v4i16) ? IA64ISD::PSHL2_IMM : IA64ISD::PSHL4_IMM;
    break;
  case ISD::SRL:
    TargetOpc =
        (VT == MVT::v4i16) ? IA64ISD::PSHR2_U_IMM : IA64ISD::PSHR4_U_IMM;
    break;
  case ISD::SRA:
    TargetOpc = (VT == MVT::v4i16) ? IA64ISD::PSHR2_IMM : IA64ISD::PSHR4_IMM;
    break;
  default:
    return SDValue();
  }
  return DAG.getNode(TargetOpc, DL, VT, Val,
                     DAG.getTargetConstant(*SplatAmt, DL, MVT::i64));
}

SDValue IA64TargetLowering::lowerVECREDUCE_ADD(SDValue Op,
                                               SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue Src = Op.getOperand(0);
  EVT ResVT = Op.getValueType();
  if (Src.getValueType() != MVT::v2i32)
    return SDValue();
  SDValue Bits = DAG.getBitcast(MVT::i64, Src);
  SDValue Hi =
      DAG.getNode(ISD::SRL, DL, MVT::i64, Bits, DAG.getConstant(32, DL, MVT::i64));
  SDValue Sum = DAG.getNode(ISD::ADD, DL, MVT::i64, Bits, Hi);
  if (ResVT != MVT::i64)
    return DAG.getNode(ISD::TRUNCATE, DL, ResVT, Sum);
  return Sum;
}

static SDValue lowerMulConstant(SDValue Op, SelectionDAG &DAG) {
  auto *CN = dyn_cast<ConstantSDNode>(Op.getOperand(1));
  if (!CN || CN->isOpaque())
    return SDValue();

  SDLoc DL(Op);
  SDValue X = Op.getOperand(0);
  int64_t C = CN->getSExtValue();

  if (C == 0)
    return DAG.getConstant(0, DL, MVT::i64);
  if (C == 1)
    return X;
  if (C == -1)
    return DAG.getNode(ISD::SUB, DL, MVT::i64,
                       DAG.getConstant(0, DL, MVT::i64), X);
  if (C == std::numeric_limits<int64_t>::min())
    return DAG.getNode(ISD::SHL, DL, MVT::i64, X,
                       DAG.getConstant(63, DL, MVT::i64));

  bool Neg = (C < 0);
  uint64_t AbsC = Neg ? (0ULL - static_cast<uint64_t>(C))
                      : static_cast<uint64_t>(C);
  bool OptSize = DAG.getMachineFunction().getFunction().hasOptSize();
  // Even a 4-op UnitA sequence is smaller and ~4x faster than a 5-op / 15-cyc
  // mov+setf.sig+setf.sig+xma.l+getf.sig sequence; cap at 3 ops under OptSize.
  unsigned MaxOps = OptSize ? 3U : 4U;
  unsigned PosBudget = Neg ? (MaxOps - 1U) : MaxOps;

  // Iterative deepening guarantees the minimum-op UnitA synthesis.
  SDValue Res;
  for (unsigned Budget = 1; Budget <= PosBudget; ++Budget) {
    if ((Res = synthesizeMulByPosConst(X, AbsC, Budget, DL, DAG)))
      break;
  }
  if (!Res)
    return SDValue();
  if (Neg)
    Res = DAG.getNode(ISD::SUB, DL, MVT::i64, DAG.getConstant(0, DL, MVT::i64),
                      Res);
  return Res;
}

SDValue IA64TargetLowering::lowerGlobalAddress(SDValue Op,
                                               SelectionDAG &DAG) const {
  auto *N = cast<GlobalAddressSDNode>(Op);
  const GlobalValue *GV = N->getGlobal();
  SDLoc DL(Op);
  int64_t Offset = N->getOffset();

  SDValue Addr;
  if (isa<Function>(GV)) {
    unsigned Flags = IA64II::MO_NO_FLAG;
    if (Subtarget.isTargetCOFF())
      Flags = GV->hasDLLImportStorageClass() ? IA64II::MO_DLLIMPORT
                                             : IA64II::MO_FPTR;
    else
      Flags = IA64II::MO_LTOFF_FPTR;
    SDValue Target = DAG.getTargetGlobalAddress(GV, DL, MVT::i64, 0, Flags);
    Addr = DAG.getNode(IA64ISD::LOAD_FPTR, DL, MVT::i64, Target);
  } else {
    unsigned Flags = IA64II::MO_NO_FLAG;
    if (Subtarget.isTargetCOFF()) {
      if (GV->hasDLLImportStorageClass())
        Flags = IA64II::MO_DLLIMPORT;
      else if (isSmallCOFFGlobal(GV, getTargetMachine()))
        Flags = IA64II::MO_GPREL;
      else
        Flags = IA64II::MO_LTOFF;
    } else {
      Flags = IA64II::MO_LTOFFX;
    }
    SDValue Target = DAG.getTargetGlobalAddress(GV, DL, MVT::i64, 0, Flags);
    Addr = DAG.getNode(IA64ISD::LOAD_GLOBAL_ADDR, DL, MVT::i64, Target);
  }

  if (Offset != 0)
    Addr = DAG.getNode(ISD::ADD, DL, MVT::i64, Addr,
                       DAG.getConstant(Offset, DL, MVT::i64));
  return Addr;
}

SDValue IA64TargetLowering::lowerExternalSymbol(SDValue Op,
                                                SelectionDAG &DAG) const {
  auto *N = cast<ExternalSymbolSDNode>(Op);
  SDLoc DL(Op);
  unsigned Flags =
      Subtarget.isTargetCOFF() ? IA64II::MO_LTOFF : IA64II::MO_LTOFFX;
  SDValue Target = DAG.getTargetExternalSymbol(N->getSymbol(), MVT::i64, Flags);
  return DAG.getNode(IA64ISD::LOAD_GLOBAL_ADDR, DL, MVT::i64, Target);
}

SDValue IA64TargetLowering::lowerConstantPool(SDValue Op,
                                              SelectionDAG &DAG) const {
  auto *N = cast<ConstantPoolSDNode>(Op);
  SDLoc DL(Op);
  unsigned Flags =
      Subtarget.isTargetCOFF() ? IA64II::MO_LTOFF : IA64II::MO_LTOFFX;
  if (!N->isMachineConstantPoolEntry() &&
      getTargetMachine().getCodeModel() != CodeModel::Large) {
    if (const Constant *C = N->getConstVal();
        C && C->getType()->isSized() && !C->needsRelocation()) {
      uint64_t Size = DAG.getDataLayout().getTypeAllocSize(C->getType());
      const auto *Obj = getTargetMachine().getObjFileLowering();
      bool Small = Subtarget.isTargetCOFF()
                       ? static_cast<const IA64WinCOFFTargetObjectFile *>(Obj)
                             ->isInSmallSection(Size)
                       : static_cast<const IA64ELFTargetObjectFile *>(Obj)
                             ->isInSmallSection(Size);
      if (Small)
        Flags = IA64II::MO_GPREL;
    }
  }
  SDValue Target;
  if (N->isMachineConstantPoolEntry())
    Target = DAG.getTargetConstantPool(N->getMachineCPVal(), MVT::i64,
                                       N->getAlign(), N->getOffset(), Flags);
  else
    Target = DAG.getTargetConstantPool(N->getConstVal(), MVT::i64,
                                       N->getAlign(), N->getOffset(), Flags);
  return DAG.getNode(IA64ISD::LOAD_GLOBAL_ADDR, DL, MVT::i64, Target);
}

unsigned IA64TargetLowering::getMinimumJumpTableEntries() const {
  // On IA-64, switches with < 6 cases lower to compact 2-3 cycle compare-and-
  // branch cascades that pack into multi-way .mbb/.bbb bundles with zero memory
  // loads, zero .rdata/.rodata table storage, and zero indirect-branch
  // target-resteer flushes. Honor explicit -ia64-min-jump-table-entries
  // overrides (including 4) and non-default generic -min-jump-table-entries.
  if (IA64MinJumpTableEntries.getNumOccurrences() > 0)
    return IA64MinJumpTableEntries;
  unsigned BaseMin = TargetLoweringBase::getMinimumJumpTableEntries();
  if (BaseMin != 4)
    return BaseMin;
  return IA64MinJumpTableEntries;
}

unsigned IA64TargetLowering::getJumpTableEncoding() const {
  // Emit compact 4-byte signed GP-relative (`@gprel(...)`) jump table entries
  // in `.rdata` (WinCOFF) / `.rodata` (ELF Small/Medium) rather than inline in
  // `.text`, keeping `.text` strictly 16-byte bundle-aligned. Under ELF64
  // CodeModel::Large, fall back to full 64-bit entries to avoid GPREL32
  // overflow beyond +-2 GiB.
  if (!Subtarget.isTargetCOFF() &&
      getTargetMachine().getCodeModel() == CodeModel::Large)
    return TargetLowering::getJumpTableEncoding();
  return MachineJumpTableInfo::EK_Custom32;
}

bool IA64TargetLowering::isJumpTableRelative() const {
  return getJumpTableEncoding() == MachineJumpTableInfo::EK_Custom32;
}

SDValue IA64TargetLowering::getPICJumpTableRelocBase(SDValue Table,
                                                     SelectionDAG &DAG) const {
  return DAG.getNode(IA64ISD::GET_GP, SDLoc(Table), MVT::i64);
}

const MCExpr *IA64TargetLowering::LowerCustomJumpTableEntry(
    const MachineJumpTableInfo *MJTI, const MachineBasicBlock *MBB,
    unsigned uid, MCContext &Ctx) const {
  assert(MJTI->getEntryKind() == MachineJumpTableInfo::EK_Custom32 &&
         "Expected EK_Custom32 jump table encoding on IA-64");
  const MCExpr *Sym = MCSymbolRefExpr::create(MBB->getSymbol(), Ctx);
  return MCSpecifierExpr::create(Sym, IA64::S_GPREL, Ctx);
}

SDValue IA64TargetLowering::lowerJumpTable(SDValue Op,
                                           SelectionDAG &DAG) const {
  auto *N = cast<JumpTableSDNode>(Op);
  SDLoc DL(Op);
  unsigned Flags =
      Subtarget.isTargetCOFF() ? IA64II::MO_LTOFF : IA64II::MO_LTOFFX;
  SDValue Target = DAG.getTargetJumpTable(N->getIndex(), MVT::i64, Flags);
  return DAG.getNode(IA64ISD::LOAD_GLOBAL_ADDR, DL, MVT::i64, Target);
}

SDValue IA64TargetLowering::lowerBlockAddress(SDValue Op,
                                              SelectionDAG &DAG) const {
  auto *N = cast<BlockAddressSDNode>(Op);
  SDLoc DL(Op);
  unsigned Flags =
      Subtarget.isTargetCOFF() ? IA64II::MO_LTOFF : IA64II::MO_LTOFFX;
  SDValue Target = DAG.getTargetBlockAddress(N->getBlockAddress(), MVT::i64,
                                             N->getOffset(), Flags);
  return DAG.getNode(IA64ISD::LOAD_GLOBAL_ADDR, DL, MVT::i64, Target);
}

SDValue IA64TargetLowering::lowerGlobalTLSAddress(SDValue Op,
                                                  SelectionDAG &DAG) const {
  auto *N = cast<GlobalAddressSDNode>(Op);
  const GlobalValue *GV = N->getGlobal();
  SDLoc DL(Op);

  if (Subtarget.isTargetCOFF()) {
    // Windows IA-64 implicit TLS (r13 = TEB, TEB->ThreadLocalStoragePointer at
    // offset 0x58):
    //   base = *(uint64_t **)(*(uint64_t *)(r13 + 0x58) + 8 * _tls_index)
    //   addr = base + @secrel(tls_var)
    SDValue TP =
        DAG.getCopyFromReg(DAG.getEntryNode(), DL, IA64::R13, MVT::i64);
    SDValue TLSPtrField = DAG.getNode(ISD::ADD, DL, MVT::i64, TP,
                                      DAG.getConstant(0x58, DL, MVT::i64));
    SDValue TLSArray = DAG.getLoad(MVT::i64, DL, DAG.getEntryNode(),
                                   TLSPtrField, MachinePointerInfo());

    SDValue IdxSym = DAG.getTargetExternalSymbol("_tls_index", MVT::i64,
                                                 IA64II::MO_LTOFF);
    SDValue IdxAddr =
        DAG.getNode(IA64ISD::LOAD_GLOBAL_ADDR, DL, MVT::i64, IdxSym);
    SDValue TLSIdx =
        DAG.getExtLoad(ISD::ZEXTLOAD, DL, MVT::i64, DAG.getEntryNode(),
                       IdxAddr, MachinePointerInfo(), MVT::i32);

    SDValue ScaledIdx = DAG.getNode(ISD::SHL, DL, MVT::i64, TLSIdx,
                                    DAG.getConstant(3, DL, MVT::i64));
    SDValue SlotPtr = DAG.getNode(ISD::ADD, DL, MVT::i64, TLSArray, ScaledIdx);
    SDValue ModBase = DAG.getLoad(MVT::i64, DL, DAG.getEntryNode(), SlotPtr,
                                  MachinePointerInfo());

    SDValue SecRelSym =
        DAG.getTargetGlobalAddress(GV, DL, MVT::i64, 0, IA64II::MO_SECREL);
    SDValue SecRelOff =
        DAG.getNode(IA64ISD::LOAD_GLOBAL_ADDR, DL, MVT::i64, SecRelSym);
    SDValue Addr = DAG.getNode(ISD::ADD, DL, MVT::i64, ModBase, SecRelOff);
    if (N->getOffset() != 0)
      Addr = DAG.getNode(ISD::ADD, DL, MVT::i64, Addr,
                         DAG.getConstant(N->getOffset(), DL, MVT::i64));
    return Addr;
  }

  // ELF64 IA-64 Variant I TLS (Thread Pointer in r13):
  //   LocalExec:      addl r = @tprel(sym), r0 ;; add r = r, r13
  //   InitialExec:    addl r = @ltoff(@tprel(sym)), gp ;; ld8 r = [r] ;;
  //                   add r = r, r13
  //   GeneralDynamic / LocalDynamic:
  //                   out0 = *(gp + @ltoff(@dtpmod(sym)))
  //                   out1 = *(gp + @ltoff(@dtprel(sym)))
  //                   r8   = __tls_get_addr(out0, out1)
  TLSModel::Model Model = getTargetMachine().getTLSModel(GV);
  SDValue Addr;
  switch (Model) {
  case TLSModel::LocalExec:
  case TLSModel::InitialExec: {
    SDValue TP =
        DAG.getCopyFromReg(DAG.getEntryNode(), DL, IA64::R13, MVT::i64);
    unsigned Flags = (Model == TLSModel::LocalExec) ? IA64II::MO_TPREL
                                                    : IA64II::MO_LTOFF_TPREL;
    SDValue Sym = DAG.getTargetGlobalAddress(GV, DL, MVT::i64, 0, Flags);
    SDValue Off = DAG.getNode(IA64ISD::LOAD_GLOBAL_ADDR, DL, MVT::i64, Sym);
    Addr = DAG.getNode(ISD::ADD, DL, MVT::i64, TP, Off);
    break;
  }
  case TLSModel::GeneralDynamic:
  case TLSModel::LocalDynamic: {
    SDValue ModSym = DAG.getTargetGlobalAddress(GV, DL, MVT::i64, 0,
                                                IA64II::MO_LTOFF_DTPMOD);
    SDValue ModId =
        DAG.getNode(IA64ISD::LOAD_GLOBAL_ADDR, DL, MVT::i64, ModSym);

    SDValue OffSym = DAG.getTargetGlobalAddress(GV, DL, MVT::i64, 0,
                                                IA64II::MO_LTOFF_DTPREL);
    SDValue DtpOff =
        DAG.getNode(IA64ISD::LOAD_GLOBAL_ADDR, DL, MVT::i64, OffSym);

    Type *Int64Ty = Type::getInt64Ty(*DAG.getContext());
    ArgListTy Args;
    Args.emplace_back(ModId, Int64Ty);
    Args.emplace_back(DtpOff, Int64Ty);

    TargetLowering::CallLoweringInfo CLI(DAG);
    CLI.setDebugLoc(DL)
        .setChain(DAG.getEntryNode())
        .setLibCallee(CallingConv::C, Int64Ty,
                      DAG.getExternalSymbol("__tls_get_addr", MVT::i64),
                      std::move(Args));
    Addr = LowerCallTo(CLI).first;
    break;
  }
  }

  if (N->getOffset() != 0)
    Addr = DAG.getNode(ISD::ADD, DL, MVT::i64, Addr,
                       DAG.getConstant(N->getOffset(), DL, MVT::i64));
  return Addr;
}

static SDValue buildComparePred(SelectionDAG &DAG, const SDLoc &DL,
                                SDValue LHS, SDValue RHS, ISD::CondCode CC) {
  if (CC == ISD::SETTRUE || CC == ISD::SETTRUE2)
    return DAG.getConstant(1, DL, MVT::i1);
  if (CC == ISD::SETFALSE || CC == ISD::SETFALSE2)
    return DAG.getConstant(0, DL, MVT::i1);

  EVT OpVT = LHS.getValueType();
  if (OpVT.isFloatingPoint()) {
    // Compound IEEE 754 comparisons decompose into two hardware fcmp ops.
    if (CC == ISD::SETONE) {
      SDValue Lt = DAG.getNode(
          IA64ISD::FCMP, DL, MVT::i1, LHS, RHS,
          DAG.getTargetConstant(static_cast<uint64_t>(ISD::SETOLT), DL,
                                MVT::i64));
      SDValue Gt = DAG.getNode(
          IA64ISD::FCMP, DL, MVT::i1, LHS, RHS,
          DAG.getTargetConstant(static_cast<uint64_t>(ISD::SETOGT), DL,
                                MVT::i64));
      return DAG.getNode(ISD::OR, DL, MVT::i1, Lt, Gt);
    }
    if (CC == ISD::SETUEQ) {
      SDValue Un = DAG.getNode(
          IA64ISD::FCMP, DL, MVT::i1, LHS, RHS,
          DAG.getTargetConstant(static_cast<uint64_t>(ISD::SETUO), DL,
                                MVT::i64));
      SDValue Eq = DAG.getNode(
          IA64ISD::FCMP, DL, MVT::i1, LHS, RHS,
          DAG.getTargetConstant(static_cast<uint64_t>(ISD::SETOEQ), DL,
                                MVT::i64));
      return DAG.getNode(ISD::OR, DL, MVT::i1, Un, Eq);
    }
    return DAG.getNode(
        IA64ISD::FCMP, DL, MVT::i1, LHS, RHS,
        DAG.getTargetConstant(static_cast<uint64_t>(CC), DL, MVT::i64));
  }

  // Promote i1 comparison operands to i64 so IA64ISD::CMP always operates on GR.
  if (OpVT == MVT::i1) {
    unsigned ExtOpc = ISD::isSignedIntSetCC(CC) ? ISD::SIGN_EXTEND
                                                : ISD::ZERO_EXTEND;
    LHS = DAG.getNode(ExtOpc, DL, MVT::i64, LHS);
    RHS = DAG.getNode(ExtOpc, DL, MVT::i64, RHS);
  }

  return DAG.getNode(
      IA64ISD::CMP, DL, MVT::i1, LHS, RHS,
      DAG.getTargetConstant(static_cast<uint64_t>(CC), DL, MVT::i64));
}

SDValue IA64TargetLowering::lowerSETCC(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue LHS = Op.getOperand(0);
  SDValue RHS = Op.getOperand(1);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(2))->get();
  return buildComparePred(DAG, DL, LHS, RHS, CC);
}

SDValue IA64TargetLowering::lowerStrictFSETCC(SDValue Op,
                                              SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue Chain = Op.getOperand(0);
  SDValue LHS = Op.getOperand(1);
  SDValue RHS = Op.getOperand(2);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(3))->get();
  EVT ResVT = Op.getValueType();

  auto MakeStrictFCmp = [&](ISD::CondCode SubCC) -> SDValue {
    SDValue Cmp = DAG.getNode(
        IA64ISD::STRICT_FCMP, DL, {MVT::i1, MVT::Other},
        {Chain, LHS, RHS,
         DAG.getTargetConstant(static_cast<uint64_t>(SubCC), DL, MVT::i64)});
    Chain = Cmp.getValue(1);
    return Cmp.getValue(0);
  };

  SDValue Pred;
  if (CC == ISD::SETTRUE || CC == ISD::SETTRUE2) {
    Pred = DAG.getConstant(1, DL, MVT::i1);
  } else if (CC == ISD::SETFALSE || CC == ISD::SETFALSE2) {
    Pred = DAG.getConstant(0, DL, MVT::i1);
  } else if (CC == ISD::SETONE) {
    SDValue Lt = MakeStrictFCmp(ISD::SETOLT);
    SDValue Gt = MakeStrictFCmp(ISD::SETOGT);
    Pred = DAG.getNode(ISD::OR, DL, MVT::i1, Lt, Gt);
  } else if (CC == ISD::SETUEQ) {
    SDValue Un = MakeStrictFCmp(ISD::SETUO);
    SDValue Eq = MakeStrictFCmp(ISD::SETOEQ);
    Pred = DAG.getNode(ISD::OR, DL, MVT::i1, Un, Eq);
  } else {
    Pred = MakeStrictFCmp(CC);
  }

  if (ResVT != MVT::i1)
    Pred = DAG.getNode(ISD::ZERO_EXTEND, DL, ResVT, Pred);
  return DAG.getMergeValues({Pred, Chain}, DL);
}

SDValue IA64TargetLowering::lowerBR_CC(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue Chain = Op.getOperand(0);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(1))->get();
  SDValue LHS = Op.getOperand(2);
  SDValue RHS = Op.getOperand(3);
  SDValue Dest = Op.getOperand(4);

  SDValue Pred = buildComparePred(DAG, DL, LHS, RHS, CC);
  return DAG.getNode(IA64ISD::BR_COND, DL, MVT::Other, Chain, Pred, Dest);
}

SDValue IA64TargetLowering::lowerSELECT_CC(SDValue Op,
                                           SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue LHS = Op.getOperand(0);
  SDValue RHS = Op.getOperand(1);
  SDValue TrueV = Op.getOperand(2);
  SDValue FalseV = Op.getOperand(3);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(4))->get();

  SDValue Pred = buildComparePred(DAG, DL, LHS, RHS, CC);
  return DAG.getNode(ISD::SELECT, DL, Op.getValueType(), Pred, TrueV, FalseV);
}

SDValue IA64TargetLowering::lowerVASTART(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  MachineFunction &MF = DAG.getMachineFunction();
  const IA64MachineFunctionInfo *IA64MFI =
      MF.getInfo<IA64MachineFunctionInfo>();

  SDValue Chain = Op.getOperand(0);
  SDValue Ptr = Op.getOperand(1);
  const Value *SV = cast<SrcValueSDNode>(Op.getOperand(2))->getValue();

  SDValue VarArgsAddr =
      DAG.getFrameIndex(IA64MFI->getVarArgsFrameIndex(), MVT::i64);
  return DAG.getStore(Chain, DL, VarArgsAddr, Ptr, MachinePointerInfo(SV));
}

SDValue IA64TargetLowering::lowerVAARG(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue Chain = Op.getOperand(0);
  SDValue VAListPtr = Op.getOperand(1);
  const Value *SV = cast<SrcValueSDNode>(Op.getOperand(2))->getValue();
  unsigned ArgAlign = Op.getConstantOperandVal(3);
  EVT VT = Op.getValueType();

  SDValue Addr =
      DAG.getLoad(MVT::i64, DL, Chain, VAListPtr, MachinePointerInfo(SV));
  Chain = Addr.getValue(1);

  if (ArgAlign > 8) {
    uint64_t Mask = static_cast<uint64_t>(ArgAlign) - 1;
    Addr = DAG.getNode(ISD::ADD, DL, MVT::i64, Addr,
                       DAG.getConstant(Mask, DL, MVT::i64));
    Addr = DAG.getNode(ISD::AND, DL, MVT::i64, Addr,
                       DAG.getConstant(~Mask, DL, MVT::i64));
  }

  uint64_t Stride = alignTo(VT.getStoreSize(), 8);
  SDValue NextAddr = DAG.getNode(ISD::ADD, DL, MVT::i64, Addr,
                                 DAG.getConstant(Stride, DL, MVT::i64));
  Chain = DAG.getStore(Chain, DL, NextAddr, VAListPtr, MachinePointerInfo(SV));

  return DAG.getLoad(VT, DL, Chain, Addr, MachinePointerInfo());
}

SDValue IA64TargetLowering::lowerDYNAMIC_STACKALLOC(SDValue Op,
                                                    SelectionDAG &DAG) const {
  SDLoc DL(Op);
  MachineFunction &MF = DAG.getMachineFunction();
  SDValue Chain = Op.getOperand(0);
  SDValue Size = Op.getOperand(1);
  Align Alignment =
      std::max(Align(16), Align(Op.getConstantOperandVal(2)
                                    ? Op.getConstantOperandVal(2)
                                    : 16));

  // Round requested allocation size up to 16 bytes.
  Size = DAG.getNode(ISD::ADD, DL, MVT::i64, Size,
                     DAG.getConstant(15, DL, MVT::i64));
  Size = DAG.getNode(ISD::AND, DL, MVT::i64, Size,
                     DAG.getConstant(~15ULL, DL, MVT::i64));

  // Reserve an additional 16 bytes below the allocated block to preserve the
  // mandatory IA-64 caller scratch area [sp+0..sp+15].
  SDValue ProbeBytes =
      DAG.getNode(ISD::ADD, DL, MVT::i64, Size,
                  DAG.getConstant(Alignment.value(), DL, MVT::i64));

  if (hasInlineStackProbe(MF) && Subtarget.isTargetWindows()) {
    // brl.call b7 = .__chkstk overwrites ar.pfs, so ensure the function
    // saves and restores ar.pfs across the probe call.
    MF.getInfo<IA64MachineFunctionInfo>()->setHasCalls(true);
    Chain = DAG.getNode(IA64ISD::CHKSTK, DL, MVT::Other, Chain, ProbeBytes);
  }

  SDValue OldSP = DAG.getCopyFromReg(Chain, DL, IA64::R12, MVT::i64);
  Chain = OldSP.getValue(1);

  SDValue AllocPtr = DAG.getNode(ISD::SUB, DL, MVT::i64, OldSP, Size);
  if (Alignment > Align(16)) {
    uint64_t AlignMask = ~(Alignment.value() - 1);
    AllocPtr = DAG.getNode(ISD::AND, DL, MVT::i64, AllocPtr,
                           DAG.getConstant(AlignMask, DL, MVT::i64));
  }

  SDValue NewSP = DAG.getNode(ISD::SUB, DL, MVT::i64, AllocPtr,
                              DAG.getConstant(16, DL, MVT::i64));
  Chain = DAG.getCopyToReg(Chain, DL, IA64::R12, NewSP);

  return DAG.getMergeValues({AllocPtr, Chain}, DL);
}

TargetLowering::LegalizeAction
IA64TargetLowering::getCustomLoadAction(EVT ValVT, EVT MemVT, Align Alignment,
                                        unsigned AddrSpace,
                                        unsigned ExtType) const {
  if (ExtType == ISD::SEXTLOAD && ValVT == MVT::i64 &&
      (MemVT == MVT::i16 || MemVT == MVT::i32)) {
    if (Alignment >= MemVT.getStoreSize())
      return Legal;
    return Custom;
  }
  return Custom;
}

SDValue IA64TargetLowering::LowerOperation(SDValue Op,
                                           SelectionDAG &DAG) const {
  SDLoc DL(Op);
  switch (Op.getOpcode()) {
  case ISD::MUL: {
    if (Op.getValueType() == MVT::v2i32)
      return lowerVectorMUL(Op, DAG);
    if (SDValue Res = lowerMulConstant(Op, DAG))
      return Res;
    return Op;
  }
  case ISD::BUILD_VECTOR:
    return lowerBUILD_VECTOR(Op, DAG);
  case ISD::SPLAT_VECTOR:
    return lowerSPLAT_VECTOR(Op, DAG);
  case ISD::EXTRACT_VECTOR_ELT:
    return lowerEXTRACT_VECTOR_ELT(Op, DAG);
  case ISD::INSERT_VECTOR_ELT:
    return lowerINSERT_VECTOR_ELT(Op, DAG);
  case ISD::VECTOR_SHUFFLE:
    return lowerVECTOR_SHUFFLE(Op, DAG);
  case ISD::ZERO_EXTEND_VECTOR_INREG:
  case ISD::SIGN_EXTEND_VECTOR_INREG:
  case ISD::ANY_EXTEND_VECTOR_INREG:
    return lowerVectorExtendInReg(Op, DAG);
  case ISD::SHL:
  case ISD::SRL:
  case ISD::SRA:
    if (Op.getValueType().isVector())
      return lowerVectorShift(Op, DAG);
    return SDValue();
  case ISD::VECREDUCE_ADD:
    return lowerVECREDUCE_ADD(Op, DAG);
  case ISD::SDIV:
  case ISD::UDIV:
  case ISD::SREM:
  case ISD::UREM:
  case ISD::SDIVREM:
  case ISD::UDIVREM: {
    SDValue LHS = Op.getOperand(0);
    SDValue RHS = Op.getOperand(1);
    unsigned Opc = Op.getOpcode();
    bool IsSigned =
        (Opc == ISD::SDIV || Opc == ISD::SREM || Opc == ISD::SDIVREM);
    APInt High32 = APInt::getHighBitsSet(64, 32);
    bool Is32 = false;
    if (IsSigned) {
      // Exact 32-bit integer division handles all signed/unsigned 32-bit
      // operands in [-(2^31), 2^32 - 1] (including INT32_MIN / -1 = +2^31).
      bool LHS32 = DAG.ComputeNumSignBits(LHS) >= 33 ||
                   DAG.MaskedValueIsZero(LHS, High32);
      bool RHS32 = DAG.ComputeNumSignBits(RHS) >= 33 ||
                   DAG.MaskedValueIsZero(RHS, High32);
      Is32 = LHS32 && RHS32;
    } else {
      Is32 = DAG.MaskedValueIsZero(LHS, High32) &&
             DAG.MaskedValueIsZero(RHS, High32);
    }

    if (Opc == ISD::SDIVREM || Opc == ISD::UDIVREM) {
      bool NeedQ = Op.getNode()->hasAnyUseOfValue(0);
      bool NeedR = Op.getNode()->hasAnyUseOfValue(1);
      if (NeedQ && !NeedR) {
        unsigned DivOpc = IsSigned
                              ? (Is32 ? IA64ISD::SDIV32 : IA64ISD::SDIV64)
                              : (Is32 ? IA64ISD::UDIV32 : IA64ISD::UDIV64);
        SDValue Q = DAG.getNode(DivOpc, DL, MVT::i64, LHS, RHS);
        return DAG.getMergeValues({Q, DAG.getUNDEF(MVT::i64)}, DL);
      }
      if (!NeedQ && NeedR) {
        unsigned RemOpc = IsSigned
                              ? (Is32 ? IA64ISD::SREM32 : IA64ISD::SREM64)
                              : (Is32 ? IA64ISD::UREM32 : IA64ISD::UREM64);
        SDValue R = DAG.getNode(RemOpc, DL, MVT::i64, LHS, RHS);
        return DAG.getMergeValues({DAG.getUNDEF(MVT::i64), R}, DL);
      }
      unsigned DROpc = IsSigned
                           ? (Is32 ? IA64ISD::SDIVREM32 : IA64ISD::SDIVREM64)
                           : (Is32 ? IA64ISD::UDIVREM32 : IA64ISD::UDIVREM64);
      return DAG.getNode(DROpc, DL, DAG.getVTList(MVT::i64, MVT::i64), LHS,
                         RHS);
    }

    unsigned TargetOpc = 0;
    switch (Opc) {
    case ISD::SDIV:
      TargetOpc = Is32 ? IA64ISD::SDIV32 : IA64ISD::SDIV64;
      break;
    case ISD::UDIV:
      TargetOpc = Is32 ? IA64ISD::UDIV32 : IA64ISD::UDIV64;
      break;
    case ISD::SREM:
      TargetOpc = Is32 ? IA64ISD::SREM32 : IA64ISD::SREM64;
      break;
    case ISD::UREM:
      TargetOpc = Is32 ? IA64ISD::UREM32 : IA64ISD::UREM64;
      break;
    default:
      llvm_unreachable("Unexpected integer div/rem opcode");
    }
    return DAG.getNode(TargetOpc, DL, MVT::i64, LHS, RHS);
  }
  case ISD::ROTL:
  case ISD::ROTR: {
    auto *CN = dyn_cast<ConstantSDNode>(Op.getOperand(1));
    if (!CN)
      return SDValue();
    uint64_t Shift = CN->getZExtValue() & 63ULL;
    SDValue Val = Op.getOperand(0);
    if (Shift == 0)
      return Val;
    uint64_t Count = (Op.getOpcode() == ISD::ROTL) ? (64ULL - Shift) : Shift;
    return DAG.getNode(IA64ISD::SHRP, DL, MVT::i64, Val, Val,
                       DAG.getTargetConstant(Count, DL, MVT::i64));
  }
  case ISD::FSHL:
  case ISD::FSHR: {
    auto *CN = dyn_cast<ConstantSDNode>(Op.getOperand(2));
    if (!CN)
      return SDValue();
    uint64_t Shift = CN->getZExtValue() & 63ULL;
    SDValue Hi = Op.getOperand(0);
    SDValue Lo = Op.getOperand(1);
    if (Shift == 0)
      return (Op.getOpcode() == ISD::FSHL) ? Hi : Lo;
    uint64_t Count = (Op.getOpcode() == ISD::FSHL) ? (64ULL - Shift) : Shift;
    return DAG.getNode(IA64ISD::SHRP, DL, MVT::i64, Hi, Lo,
                       DAG.getTargetConstant(Count, DL, MVT::i64));
  }
  case ISD::CTLZ: {
    SDValue X = Op.getOperand(0);
    SDValue NonZeroClz = DAG.getNode(ISD::CTLZ_ZERO_POISON, DL, MVT::i64, X);
    if (DAG.isKnownNeverZero(X))
      return NonZeroClz;
    SDValue IsZero = buildComparePred(
        DAG, DL, X, DAG.getConstant(0, DL, MVT::i64), ISD::SETEQ);
    return DAG.getNode(ISD::SELECT, DL, MVT::i64, IsZero,
                       DAG.getConstant(64, DL, MVT::i64), NonZeroClz);
  }
  case ISD::GlobalAddress:
    return lowerGlobalAddress(Op, DAG);
  case ISD::ExternalSymbol:
    return lowerExternalSymbol(Op, DAG);
  case ISD::ConstantPool:
    return lowerConstantPool(Op, DAG);
  case ISD::JumpTable:
    return lowerJumpTable(Op, DAG);
  case ISD::BlockAddress:
    return lowerBlockAddress(Op, DAG);
  case ISD::GlobalTLSAddress:
    return lowerGlobalTLSAddress(Op, DAG);
  case ISD::SETCC:
    return lowerSETCC(Op, DAG);
  case ISD::STRICT_FSETCC:
  case ISD::STRICT_FSETCCS:
    return lowerStrictFSETCC(Op, DAG);
  case ISD::BR_CC:
    return lowerBR_CC(Op, DAG);
  case ISD::BRCOND: {
    SDValue Chain = Op.getOperand(0);
    SDValue Cond = Op.getOperand(1);
    SDValue Dest = Op.getOperand(2);
    if (Cond.getValueType() != MVT::i1)
      Cond = DAG.getNode(ISD::TRUNCATE, DL, MVT::i1, Cond);
    return DAG.getNode(IA64ISD::BR_COND, DL, MVT::Other, Chain, Cond, Dest);
  }
  case ISD::SELECT_CC:
    return lowerSELECT_CC(Op, DAG);
  case ISD::VASTART:
    return lowerVASTART(Op, DAG);
  case ISD::VAARG:
    return lowerVAARG(Op, DAG);
  case ISD::DYNAMIC_STACKALLOC:
    return lowerDYNAMIC_STACKALLOC(Op, DAG);
  case ISD::LOAD: {
    auto *LD = cast<LoadSDNode>(Op);
    if (LD->getValueType(0) == MVT::i1) {
      SDValue ByteLD =
          DAG.getExtLoad(ISD::ZEXTLOAD, DL, MVT::i64, LD->getChain(),
                         LD->getBasePtr(), MVT::i8, LD->getMemOperand());
      SDValue Res = DAG.getNode(ISD::TRUNCATE, DL, MVT::i1, ByteLD);
      return DAG.getMergeValues({Res, ByteLD.getValue(1)}, DL);
    }
    EVT MemVT = LD->getMemoryVT();
    if (LD->getValueType(0) == MVT::i64 &&
        LD->getExtensionType() == ISD::SEXTLOAD &&
        (MemVT == MVT::i16 || MemVT == MVT::i32) &&
        LD->getAlign() < MemVT.getStoreSize()) {
      assert(!LD->isIndexed() &&
             "Unaligned indexed sextload is not supported on IA-64");
      // Expand misaligned sextload i16/i32 using unsigned half-width sub-loads
      // plus a root SIGN_EXTEND_INREG so the byte/halfword combination builds
      // a pure zero-extended mix1.r/mix2.r tree and places sxt2/sxt4 at the
      // root (where downstream 32-bit demanded-bit passes can also fold it).
      unsigned HalfBits = MemVT.getSizeInBits() / 2;
      EVT HalfVT = EVT::getIntegerVT(*DAG.getContext(), HalfBits);
      unsigned Inc = HalfBits / 8;
      Align Alignment = LD->getBaseAlign();
      SDValue Ptr = LD->getBasePtr();
      SDValue HiPtr = DAG.getObjectPtrOffset(DL, Ptr, TypeSize::getFixed(Inc));
      SDValue Lo, Hi;
      if (DAG.getDataLayout().isLittleEndian()) {
        Lo = DAG.getExtLoad(ISD::ZEXTLOAD, DL, MVT::i64, LD->getChain(), Ptr,
                            LD->getPointerInfo(), HalfVT, Alignment,
                            LD->getMemOperand()->getFlags(),
                            LD->getMMOMetadataForSubAccess());
        Hi = DAG.getExtLoad(ISD::ZEXTLOAD, DL, MVT::i64, LD->getChain(), HiPtr,
                            LD->getPointerInfo().getWithOffset(Inc), HalfVT,
                            Alignment, LD->getMemOperand()->getFlags(),
                            LD->getMMOMetadataForSubAccess());
      } else {
        Hi = DAG.getExtLoad(ISD::ZEXTLOAD, DL, MVT::i64, LD->getChain(), Ptr,
                            LD->getPointerInfo(), HalfVT, Alignment,
                            LD->getMemOperand()->getFlags(),
                            LD->getMMOMetadataForSubAccess());
        Lo = DAG.getExtLoad(ISD::ZEXTLOAD, DL, MVT::i64, LD->getChain(), HiPtr,
                            LD->getPointerInfo().getWithOffset(Inc), HalfVT,
                            Alignment, LD->getMemOperand()->getFlags(),
                            LD->getMMOMetadataForSubAccess());
      }
      SDValue Shl =
          DAG.getNode(ISD::SHL, DL, MVT::i64, Hi,
                      DAG.getShiftAmountConstant(HalfBits, MVT::i64, DL));
      SDValue Combined = DAG.getNode(ISD::OR, DL, MVT::i64, Shl, Lo);
      SDValue SExt = DAG.getNode(ISD::SIGN_EXTEND_INREG, DL, MVT::i64, Combined,
                                 DAG.getValueType(MemVT));
      SDValue TF = DAG.getNode(ISD::TokenFactor, DL, MVT::Other, Lo.getValue(1),
                               Hi.getValue(1));
      return DAG.getMergeValues({SExt, TF}, DL);
    }
    return SDValue();
  }
  case ISD::STORE: {
    auto *ST = cast<StoreSDNode>(Op);
    if (ST->getValue().getValueType() == MVT::i1) {
      SDValue Val = DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i64, ST->getValue());
      return DAG.getTruncStore(ST->getChain(), DL, Val, ST->getBasePtr(),
                               MVT::i8, ST->getMemOperand());
    }
    if (ST->isTruncatingStore() && ST->getMemoryVT() == MVT::i1) {
      SDValue Val = DAG.getNode(ISD::AND, DL, MVT::i64, ST->getValue(),
                                DAG.getConstant(1, DL, MVT::i64));
      return DAG.getTruncStore(ST->getChain(), DL, Val, ST->getBasePtr(),
                               MVT::i8, ST->getMemOperand());
    }
    return SDValue();
  }
  case ISD::ATOMIC_LOAD: {
    auto *AN = cast<AtomicSDNode>(Op);
    if (AN->getValueType(0) == MVT::i1) {
      SDValue ByteLD =
          DAG.getAtomicLoad(ISD::ZEXTLOAD, DL, MVT::i8, MVT::i64,
                            AN->getChain(), AN->getBasePtr(),
                            AN->getMemOperand());
      SDValue Res = DAG.getNode(ISD::TRUNCATE, DL, MVT::i1, ByteLD);
      return DAG.getMergeValues({Res, ByteLD.getValue(1)}, DL);
    }
    return SDValue();
  }
  case ISD::ATOMIC_STORE: {
    auto *AN = cast<AtomicSDNode>(Op);
    if (AN->getVal().getValueType() == MVT::i1) {
      SDValue Val = DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i64, AN->getVal());
      return DAG.getAtomic(ISD::ATOMIC_STORE, DL, MVT::i8, AN->getChain(), Val,
                           AN->getBasePtr(), AN->getMemOperand());
    }
    return SDValue();
  }
  case ISD::INTRINSIC_VOID: {
    unsigned IntNo = Op.getConstantOperandVal(1);
    if (IntNo == Intrinsic::set_loop_iterations) {
      SDValue Chain = Op.getOperand(0);
      SDValue Count = Op.getOperand(2);
      EVT CountVT = Count.getValueType();
      if (CountVT != MVT::i64) {
        if (!CountVT.isScalarInteger() || CountVT.getSizeInBits() >= 64)
          return SDValue();
        Count = DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i64, Count);
      }
      SDValue LCInit = DAG.getNode(ISD::ADD, DL, MVT::i64, Count,
                                   DAG.getConstant(-1, DL, MVT::i64));
      return DAG.getNode(IA64ISD::SET_LOOP_COUNT, DL, MVT::Other, Chain,
                         LCInit);
    }
    return SDValue();
  }
  case ISD::INTRINSIC_WO_CHAIN: {
    unsigned IntNo = Op.getConstantOperandVal(0);
    switch (IntNo) {
    case Intrinsic::localaddress: {
      MachineFunction &MF = DAG.getMachineFunction();
      MF.getFrameInfo().setFrameAddressIsTaken(true);
      if (Subtarget.isTargetWindows()) {
        // Windows IA-64 WinEH establishes frames at psp (incoming sp, offset 0
        // relative to entry sp). Addressing a fixed object at offset 0 via r7
        // produces parent's psp in both the parent function and every outlined
        // funclet, matching LOCAL_ESCAPE and WinException::getFrameIndexOffset.
        auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
        int FI = IA64MFI->getWinEHLocalAddressFI();
        if (FI == std::numeric_limits<int>::max()) {
          FI = MF.getFrameInfo().CreateFixedObject(8, 0, /*IsImmutable=*/true);
          IA64MFI->setWinEHLocalAddressFI(FI);
        }
        return DAG.getFrameIndex(FI, MVT::i64);
      }
      return DAG.getCopyFromReg(DAG.getEntryNode(), DL, IA64::R7, MVT::i64);
    }
    case Intrinsic::eh_recoverfp: {
      SDValue FnOp = Op.getOperand(1);
      SDValue IncomingFPOp = Op.getOperand(2);
      auto *GSD = dyn_cast<GlobalAddressSDNode>(FnOp);
      if (!dyn_cast_or_null<Function>(GSD ? GSD->getGlobal() : nullptr))
        report_fatal_error(
            "llvm.eh.recoverfp must take a function as the first argument");
      // Windows IA-64 passes EstablisherFrame.MemoryStackFp (parent's psp)
      // directly, which is the same frame anchor returned by llvm.localaddress.
      return IncomingFPOp;
    }
    default:
      return SDValue();
    }
  }
  case ISD::SPONENTRY: {
    MachineFunction &MF = DAG.getMachineFunction();
    MF.getFrameInfo().setFrameAddressIsTaken(true);
    auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
    int FI = IA64MFI->getWinEHLocalAddressFI();
    if (FI == std::numeric_limits<int>::max()) {
      FI = MF.getFrameInfo().CreateFixedObject(8, 0, /*IsImmutable=*/true);
      IA64MFI->setWinEHLocalAddressFI(FI);
    }
    return DAG.getFrameIndex(FI, MVT::i64);
  }
  case ISD::FRAMEADDR: {
    unsigned Depth = Op.getConstantOperandVal(0);
    if (Depth != 0)
      return DAG.getConstant(0, DL, MVT::i64);
    MachineFunction &MF = DAG.getMachineFunction();
    MF.getFrameInfo().setFrameAddressIsTaken(true);
    return DAG.getCopyFromReg(DAG.getEntryNode(), DL, IA64::R7, MVT::i64);
  }
  case ISD::BITCAST: {
    SDValue Src = Op.getOperand(0);
    if (Op.getValueType() == MVT::f32 && Src.getValueType() == MVT::i32) {
      // setf.s reads bits 31:0 of its 64-bit GR operand and ignores bits 63:32.
      SDValue Ext = DAG.getNode(ISD::ANY_EXTEND, DL, MVT::i64, Src);
      return DAG.getNode(IA64ISD::SETF_S, DL, MVT::f32, Ext);
    }
    return SDValue();
  }
  case ISD::RETURNADDR: {
    unsigned Depth = Op.getConstantOperandVal(0);
    if (Depth != 0)
      return DAG.getConstant(0, DL, MVT::i64);
    MachineFunction &MF = DAG.getMachineFunction();
    MF.getFrameInfo().setReturnAddressIsTaken(true);
    // Copy live-in b0 directly into a GR virtual register so RA never allocates
    // a BR virtual register across calls (avoiding BR -> BR copies).
    Register B0VReg = MF.addLiveIn(IA64::B0, &IA64::GRRegClass);
    return DAG.getCopyFromReg(DAG.getEntryNode(), DL, B0VReg, MVT::i64);
  }
  default:
    return SDValue();
  }
}

std::pair<const char *, TargetLowering::ArgListTy>
IA64TargetLowering::getWinSEHLocalUnwindCallArgs(
    SelectionDAG &DAG, const SDLoc &DL, BasicBlock *HandlerBB,
    MachineBasicBlock *HandlerMBB) const {
  if (!Subtarget.isTargetCOFF())
    return TargetLowering::getWinSEHLocalUnwindCallArgs(DAG, DL, HandlerBB,
                                                        HandlerMBB);

  MachineFunction &MF = DAG.getMachineFunction();
  LLVMContext &Ctx = *DAG.getContext();
  Type *PtrTy = PointerType::getUnqual(Ctx);
  Type *Int64Ty = Type::getInt64Ty(Ctx);

  // Windows IA-64 SEH local unwind calls:
  //   void __jump_unwind(void *MemoryStackFp, void *BackingStoreFp,
  //                      uint32_t TargetIpRVA)
  // Arg 0: Parent EstablisherFrame.MemoryStackFp (parent entry_sp / psp).
  // Addressing WinEHLocalAddressFI (fixed object at offset 0) via r7 yields
  // r7 + StackSize == parent's entry_sp in both the parent and every funclet.
  MF.getFrameInfo().setFrameAddressIsTaken(true);
  auto *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  int FI = IA64MFI->getWinEHLocalAddressFI();
  if (FI == std::numeric_limits<int>::max()) {
    FI = MF.getFrameInfo().CreateFixedObject(8, 0, /*IsImmutable=*/true);
    IA64MFI->setWinEHLocalAddressFI(FI);
  }
  SDValue MemoryStackFp = DAG.getFrameIndex(FI, MVT::i64);

  // Arg 1: Parent EstablisherFrame.BackingStoreFp (parent entry ar.bsp).
  // Expanded per-scope in IA64RSEFrameFinalizer: reloads saved r33 from
  // [funclet_entry_sp - 16] inside funclets, or reads ar.bsp in the parent.
  SDValue BackingStoreFp =
      DAG.getNode(IA64ISD::WINEH_PARENT_BSP, DL, MVT::i64);

  // Arg 2: 32-bit unsigned image-relative RVA (@imagerel(HandlerBB)).
  // __jump_unwind adds ImageBase + TargetIpRVA before calling RtlUnwindEx.
  HandlerMBB->setMachineBlockAddressTaken();
  HandlerMBB->setAddressTakenIRBlock(HandlerBB);
  SDValue TargetBA =
      DAG.getTargetBlockAddress(BlockAddress::get(HandlerBB), MVT::i64);
  SDValue TargetIpRVA =
      DAG.getNode(IA64ISD::LOAD_BB_IMGREL, DL, MVT::i64, TargetBA);

  ArgListTy Args;
  Args.emplace_back(MemoryStackFp, PtrTy);
  Args.emplace_back(BackingStoreFp, PtrTy);
  Args.emplace_back(TargetIpRVA, Int64Ty);
  return {"__jump_unwind", std::move(Args)};
}

/// Try to peel a single-bit comparison `LHS CC RHS` against constant 0 or 1,
/// updating `IsInverted` if the comparison negates the boolean value.
static bool peelBoolCompareConst(ISD::CondCode CC, SDValue LHS, SDValue RHS,
                                 SDValue &Inner, bool &IsInverted) {
  if (isa<ConstantSDNode>(LHS) && !isa<ConstantSDNode>(RHS)) {
    std::swap(LHS, RHS);
    CC = ISD::getSetCCSwappedOperands(CC);
  }
  auto *CN = dyn_cast<ConstantSDNode>(RHS);
  if (!CN)
    return false;
  uint64_t CVal = CN->getZExtValue();
  if (CVal > 1)
    return false;

  if (CC == ISD::SETEQ || CC == ISD::SETNE) {
    if ((CC == ISD::SETEQ && CVal == 0) || (CC == ISD::SETNE && CVal == 1))
      IsInverted = !IsInverted;
    Inner = LHS;
    return true;
  }
  if (LHS.getValueType() == MVT::i1) {
    if ((CC == ISD::SETUGT && CVal == 0) || (CC == ISD::SETUGE && CVal == 1)) {
      Inner = LHS;
      return true;
    }
    if ((CC == ISD::SETULT && CVal == 1) || (CC == ISD::SETULE && CVal == 0)) {
      IsInverted = !IsInverted;
      Inner = LHS;
      return true;
    }
  }
  return false;
}

static SDValue peelLoopDecrementCond(SDValue Cond, bool &IsInverted) {
  while (true) {
    if (Cond.getOpcode() == ISD::XOR) {
      SDValue Op0 = Cond.getOperand(0);
      SDValue Op1 = Cond.getOperand(1);
      if (isOneConstant(Op1)) {
        Cond = Op0;
        IsInverted = !IsInverted;
        continue;
      }
      if (isOneConstant(Op0)) {
        Cond = Op1;
        IsInverted = !IsInverted;
        continue;
      }
    }
    if (Cond.getOpcode() == ISD::SETCC) {
      ISD::CondCode CC = cast<CondCodeSDNode>(Cond.getOperand(2))->get();
      SDValue Inner;
      if (peelBoolCompareConst(CC, Cond.getOperand(0), Cond.getOperand(1),
                               Inner, IsInverted)) {
        Cond = Inner;
        continue;
      }
    }
    break;
  }
  return Cond;
}

static SDValue combineLoopDecrementBranch(SDNode *N,
                                          TargetLowering::DAGCombinerInfo &DCI) {
  SelectionDAG &DAG = DCI.DAG;
  SDLoc DL(N);
  SDValue Cond;
  SDValue Dest;
  bool IsInverted = false;

  if (N->getOpcode() == ISD::BRCOND) {
    Cond = N->getOperand(1);
    Dest = N->getOperand(2);
  } else {
    assert(N->getOpcode() == ISD::BR_CC && "Expected BRCOND or BR_CC");
    ISD::CondCode CC = cast<CondCodeSDNode>(N->getOperand(1))->get();
    Dest = N->getOperand(4);
    if (!peelBoolCompareConst(CC, N->getOperand(2), N->getOperand(3), Cond,
                              IsInverted))
      return SDValue();
  }
  Cond = peelLoopDecrementCond(Cond, IsInverted);

  if (Cond.getOpcode() != ISD::INTRINSIC_W_CHAIN || Cond.getResNo() != 0 ||
      Cond.getConstantOperandVal(1) != Intrinsic::loop_decrement)
    return SDValue();

  auto *StepCN = dyn_cast<ConstantSDNode>(Cond.getOperand(2));
  if (!StepCN || !StepCN->isOne() || !Cond.getValue(0).hasOneUse())
    return SDValue();

  SDNode *TrailingBr = nullptr;
  SDValue LoopTarget = Dest;
  SDValue ExitTarget;
  if (IsInverted) {
    if (!N->hasOneUse() || N->user_begin()->getOpcode() != ISD::BR)
      return SDValue();
    TrailingBr = *N->user_begin();
    LoopTarget = TrailingBr->getOperand(1);
    ExitTarget = Dest;
  }

  SDValue DecChain = Cond.getOperand(0);
  DAG.ReplaceAllUsesOfValueWith(Cond.getValue(1), DecChain);
  SDValue CurBrChain = N->getOperand(0);
  SDValue NewChain =
      (CurBrChain == DecChain)
          ? DecChain
          : DAG.getNode(ISD::TokenFactor, DL, MVT::Other, DecChain, CurBrChain);

  if (TrailingBr && LoopTarget != ExitTarget) {
    SDValue NewBr = DAG.getNode(ISD::BR, SDLoc(TrailingBr), MVT::Other,
                                SDValue(N, 0), ExitTarget);
    DAG.ReplaceAllUsesOfValueWith(SDValue(TrailingBr, 0), NewBr);
  }

  return DAG.getNode(IA64ISD::BR_CLOOP, DL, MVT::Other, NewChain, LoopTarget);
}

SDValue IA64TargetLowering::PerformDAGCombine(SDNode *N,
                                              DAGCombinerInfo &DCI) const {
  unsigned Opc = N->getOpcode();
  // 64-bit packed integer SIMD pre-legalize DAG combines:
  //   1. zext/sext v8i8 -> v8i16 (and 4-element slices of v8i8 -> v4i16) into
  //      hardware unpack1.l / unpack1.h (+ shared pcmp1.gt for sext).
  //   2. Widening narrow-16 vector multiply (v2i32 even/odd slices or v4i32)
  //      into hardware pmpy2.r / pmpy2.l.
  //   3. Multi-register v4i32/v8i32 vecreduce_add into padd4 tree.
  if (DCI.isBeforeLegalize()) {
    SelectionDAG &DAG = DCI.DAG;
    SDLoc DL(N);
    auto emitUnpack1FromV8I8 = [&](SDValue SrcV8, bool IsHighHalf,
                                   bool IsSExt) -> SDValue {
      SDValue Zero = makeZeroPackedVec(MVT::v8i8, DL, DAG);
      SDValue Hi =
          IsSExt ? DAG.getNode(IA64ISD::PCMP1_GT, DL, MVT::v8i8, Zero, SrcV8)
                 : Zero;
      unsigned UnpOpc =
          IsHighHalf ? IA64ISD::UNPACK1_H : IA64ISD::UNPACK1_L;
      return DAG.getBitcast(MVT::v4i16,
                            DAG.getNode(UnpOpc, DL, MVT::v8i8, Hi, SrcV8));
    };

    if (Opc == ISD::ZERO_EXTEND || Opc == ISD::SIGN_EXTEND) {
      bool IsSExt = (Opc == ISD::SIGN_EXTEND);
      EVT DstVT = N->getValueType(0);
      SDValue Src = N->getOperand(0);
      EVT SrcVT = Src.getValueType();
      if (DstVT == MVT::v8i16 && SrcVT == MVT::v8i8) {
        SDValue Lo = emitUnpack1FromV8I8(Src, /*IsHighHalf=*/false, IsSExt);
        SDValue Hi = emitUnpack1FromV8I8(Src, /*IsHighHalf=*/true, IsSExt);
        return DAG.getNode(ISD::CONCAT_VECTORS, DL, MVT::v8i16, Lo, Hi);
      }
      if (DstVT == MVT::v4i16 && SrcVT == MVT::v4i8 &&
          Src.getOpcode() == ISD::EXTRACT_SUBVECTOR &&
          Src.getOperand(0).getValueType() == MVT::v8i8) {
        uint64_t Idx = Src.getConstantOperandVal(1);
        if (Idx == 0 || Idx == 4)
          return emitUnpack1FromV8I8(Src.getOperand(0), Idx == 4, IsSExt);
      }
    }

    if (Opc == ISD::MUL) {
      EVT VT = N->getValueType(0);
      SDValue LHS = N->getOperand(0);
      SDValue RHS = N->getOperand(1);

      // Recognize a v2i32 operand extended from even (<0,2>) or odd (<1,3>)
      // signed-16-safe lanes of a v4i16 vector -> single pmpy2.r / pmpy2.l.
      auto matchPmpy2Slice = [&](SDValue V, SDValue &BaseV4I16,
                                 bool &IsOdd) -> bool {
        if (V.getOpcode() != ISD::SIGN_EXTEND &&
            V.getOpcode() != ISD::ZERO_EXTEND)
          return false;
        bool IsZExt = (V.getOpcode() == ISD::ZERO_EXTEND);
        SDValue Narrow = V.getOperand(0);
        EVT NarrowVT = Narrow.getValueType();
        // Accept sext v2i16->v2i32, or zext v2i16->v2i32 when bit 15 is 0
        // (e.g., produced by unpack1.{l,h}(r0, v8i8)).
        if (NarrowVT != MVT::v2i16)
          return false;
        // Match shuffle/extract of lanes <0,2> (even) or <1,3> (odd) from v4i16.
        // In SelectionDAG, shufflevector <4 x i16> <0, 2> becomes
        // extract_subvector(vector_shuffle(v4i16, undef, <0, 2, u, u>), 0) or
        // build_vector(extract(v4i16, 0), extract(v4i16, 2)).
        SDValue Src4;
        int L0 = -1, L1 = -1;
        if (Narrow.getOpcode() == ISD::EXTRACT_SUBVECTOR &&
            Narrow.getOperand(0).getValueType() == MVT::v4i16) {
          uint64_t BaseIdx = Narrow.getConstantOperandVal(1);
          SDValue Sub = Narrow.getOperand(0);
          if (auto *SVN = dyn_cast<ShuffleVectorSDNode>(Sub)) {
            Src4 = SVN->getOperand(0);
            L0 = SVN->getMaskElt(BaseIdx);
            L1 = SVN->getMaskElt(BaseIdx + 1);
          }
        } else if (Narrow.getOpcode() == ISD::BUILD_VECTOR) {
          SDValue E0 = Narrow.getOperand(0);
          SDValue E1 = Narrow.getOperand(1);
          if (E0.getOpcode() == ISD::EXTRACT_VECTOR_ELT &&
              E1.getOpcode() == ISD::EXTRACT_VECTOR_ELT &&
              E0.getOperand(0) == E1.getOperand(0) &&
              E0.getOperand(0).getValueType() == MVT::v4i16 &&
              isa<ConstantSDNode>(E0.getOperand(1)) &&
              isa<ConstantSDNode>(E1.getOperand(1))) {
            Src4 = E0.getOperand(0);
            L0 = static_cast<int>(E0.getConstantOperandVal(1));
            L1 = static_cast<int>(E1.getConstantOperandVal(1));
          }
        }
        if (!Src4)
          return false;
        if (L0 == 0 && L1 == 2)
          IsOdd = false;
        else if (L0 == 1 && L1 == 3)
          IsOdd = true;
        else
          return false;

        if (IsZExt) {
          // Verify every 16-bit lane of Src4 fits in signed int16_t ([0..32767]).
          bool SafeZExt = false;
          if (Src4.getOpcode() == ISD::ZERO_EXTEND &&
              Src4.getOperand(0).getValueType() == MVT::v4i8)
            SafeZExt = true;
          else if (Src4.getOpcode() == ISD::BITCAST &&
                   (Src4.getOperand(0).getOpcode() == IA64ISD::UNPACK1_L ||
                    Src4.getOperand(0).getOpcode() == IA64ISD::UNPACK1_H)) {
            SDValue HiArg = Src4.getOperand(0).getOperand(0);
            if (HiArg.getOpcode() == ISD::BITCAST &&
                isNullConstant(HiArg.getOperand(0)))
              SafeZExt = true;
          } else if (DAG.MaskedValueIsZero(
                         Src4, APInt(16, 0x8000))) {
            SafeZExt = true;
          }
          if (!SafeZExt)
            return false;
        }
        BaseV4I16 = Src4;
        return true;
      };

      if (VT == MVT::v2i32) {
        SDValue A4, B4;
        bool OddA = false, OddB = false;
        if (matchPmpy2Slice(LHS, A4, OddA) && matchPmpy2Slice(RHS, B4, OddB) &&
            OddA == OddB) {
          return DAG.getNode(OddA ? IA64ISD::PMPY2_L : IA64ISD::PMPY2_R, DL,
                             MVT::v2i32, A4, B4);
        }
      }

      // General ordered v4i32 widening multiply from signed-16-safe v4i16/v4i8:
      // pmpy2.r + pmpy2.l + mix4.r + mix4.l.
      auto getSafeSignedV4I16 = [&](SDValue V) -> SDValue {
        if (V.getOpcode() == ISD::SIGN_EXTEND &&
            V.getOperand(0).getValueType() == MVT::v4i16)
          return V.getOperand(0);
        if ((V.getOpcode() == ISD::SIGN_EXTEND ||
             V.getOpcode() == ISD::ZERO_EXTEND) &&
            V.getOperand(0).getValueType() == MVT::v4i8) {
          return DAG.getNode(V.getOpcode(), DL, MVT::v4i16, V.getOperand(0));
        }
        if (V.getOpcode() == ISD::ZERO_EXTEND &&
            V.getOperand(0).getValueType() == MVT::v4i16 &&
            DAG.MaskedValueIsZero(V.getOperand(0), APInt(16, 0x8000)))
          return V.getOperand(0);
        return SDValue();
      };
      if (VT == MVT::v4i32) {
        SDValue A4 = getSafeSignedV4I16(LHS);
        SDValue B4 = getSafeSignedV4I16(RHS);
        if (A4 && B4) {
          SDValue Pr = DAG.getNode(IA64ISD::PMPY2_R, DL, MVT::v2i32, A4, B4);
          SDValue Pl = DAG.getNode(IA64ISD::PMPY2_L, DL, MVT::v2i32, A4, B4);
          SDValue Lo = DAG.getNode(IA64ISD::MIX4_R, DL, MVT::v2i32, Pl, Pr);
          SDValue Hi = DAG.getNode(IA64ISD::MIX4_L, DL, MVT::v2i32, Pl, Pr);
          return DAG.getNode(ISD::CONCAT_VECTORS, DL, MVT::v4i32, Lo, Hi);
        }
      }
    }

    if (Opc == ISD::VECREDUCE_ADD) {
      SDValue Src = N->getOperand(0);
      EVT SrcVT = Src.getValueType();
      EVT ResVT = N->getValueType(0);
      if (SrcVT == MVT::v2i32 && (ResVT == MVT::i32 || ResVT == MVT::i64)) {
        SDValue Bits = DAG.getBitcast(MVT::i64, Src);
        SDValue Hi = DAG.getNode(ISD::SRL, DL, MVT::i64, Bits,
                                 DAG.getConstant(32, DL, MVT::i64));
        SDValue Sum = DAG.getNode(ISD::ADD, DL, MVT::i64, Bits, Hi);
        return (ResVT == MVT::i64) ? Sum
                                   : DAG.getNode(ISD::TRUNCATE, DL, ResVT, Sum);
      }
      if (SrcVT == MVT::v4i32 || SrcVT == MVT::v8i32) {
        unsigned HalfN = SrcVT.getVectorNumElements() / 2;
        EVT HalfVT = EVT::getVectorVT(*DAG.getContext(), MVT::i32, HalfN);
        SDValue Lo = DAG.getNode(ISD::EXTRACT_SUBVECTOR, DL, HalfVT, Src,
                                 DAG.getVectorIdxConstant(0, DL));
        SDValue Hi = DAG.getNode(ISD::EXTRACT_SUBVECTOR, DL, HalfVT, Src,
                                 DAG.getVectorIdxConstant(HalfN, DL));
        SDValue Sum = DAG.getNode(ISD::ADD, DL, HalfVT, Lo, Hi);
        return DAG.getNode(ISD::VECREDUCE_ADD, DL, ResVT, Sum);
      }
    }
  }

  if (Opc == IA64ISD::SHL) {
    if (auto *CN = dyn_cast<ConstantSDNode>(N->getOperand(1))) {
      uint64_t Shift = CN->getZExtValue();
      SDLoc DL(N);
      if (Shift >= 64)
        return DCI.DAG.getConstant(0, DL, MVT::i64);
      if (Shift == 0)
        return N->getOperand(0);
      return DCI.DAG.getNode(ISD::SHL, DL, MVT::i64, N->getOperand(0),
                             N->getOperand(1));
    }
    return SDValue();
  }
  if (Opc == ISD::INTRINSIC_VOID &&
      N->getConstantOperandVal(1) == Intrinsic::set_loop_iterations) {
    SelectionDAG &DAG = DCI.DAG;
    SDLoc DL(N);
    SDValue Chain = N->getOperand(0);
    SDValue Count = N->getOperand(2);
    EVT CountVT = Count.getValueType();
    if (CountVT != MVT::i64) {
      if (CountVT.isScalarInteger() && CountVT.getSizeInBits() < 64)
        Count = DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i64, Count);
      else
        return SDValue();
    }
    // IA-64 ar.lc holds BackedgeTakenCount = TripCount - 1. Computing
    // Count + (-1) before legalization lets DAGCombiner fold (BTC + 1) - 1 ->
    // BTC and constant trip counts directly into simm8 for mov.i ar.lc = imm8.
    SDValue LCInit = DAG.getNode(ISD::ADD, DL, MVT::i64, Count,
                                 DAG.getConstant(-1, DL, MVT::i64));
    return DAG.getNode(IA64ISD::SET_LOOP_COUNT, DL, MVT::Other, Chain, LCInit);
  }
  if (Opc == ISD::BRCOND || Opc == ISD::BR_CC) {
    if (SDValue Res = combineLoopDecrementBranch(N, DCI))
      return Res;
  }
  // Catch any post-legalize constant i64 multiplies exposed by DAG combines
  // (e.g. after constant-divisor division lowering or select folding).
  if (Opc == ISD::MUL && N->getValueType(0) == MVT::i64 &&
      !DCI.isBeforeLegalizeOps() && isa<ConstantSDNode>(N->getOperand(1))) {
    if (SDValue Res = lowerMulConstant(SDValue(N, 0), DCI.DAG))
      return Res;
  }
  // If a previously fused SDIVREM/UDIVREM later discovers a constant divisor
  // before LegalizeOps, unpack it back to SDIV/UDIV + SUB(LHS, MUL(Q, C)) so
  // DAGCombiner's constant-divisor magic-multiply/shift strength reduction
  // still fires instead of falling into inline FP Newton-Raphson.
  if ((Opc == ISD::SDIVREM || Opc == ISD::UDIVREM) &&
      N->getValueType(0) == MVT::i64 && DCI.isBeforeLegalizeOps() &&
      isa<ConstantSDNode>(N->getOperand(1))) {
    SelectionDAG &DAG = DCI.DAG;
    SDLoc DL(N);
    SDValue LHS = N->getOperand(0);
    SDValue RHS = N->getOperand(1);
    unsigned DivOpc = (Opc == ISD::SDIVREM) ? ISD::SDIV : ISD::UDIV;
    SDValue Q = DAG.getNode(DivOpc, DL, MVT::i64, LHS, RHS);
    SDValue Mul = DAG.getNode(ISD::MUL, DL, MVT::i64, Q, RHS);
    SDValue R = DAG.getNode(ISD::SUB, DL, MVT::i64, LHS, Mul);
    DCI.AddToWorklist(Q.getNode());
    DCI.AddToWorklist(Mul.getNode());
    DCI.AddToWorklist(R.getNode());
    return DCI.CombineTo(N, Q, R);
  }
  if ((Opc == ISD::SDIV || Opc == ISD::UDIV || Opc == ISD::SREM ||
       Opc == ISD::UREM) &&
      N->getValueType(0) == MVT::i64 && !N->use_empty() &&
      DCI.isBeforeLegalizeOps() && !isa<ConstantSDNode>(N->getOperand(1))) {
    SelectionDAG &DAG = DCI.DAG;
    SDValue LHS = N->getOperand(0);
    SDValue RHS = N->getOperand(1);
    bool IsSigned = (Opc == ISD::SDIV || Opc == ISD::SREM);
    bool IsDiv = (Opc == ISD::SDIV || Opc == ISD::UDIV);
    unsigned OtherOpc = IsDiv ? (IsSigned ? ISD::SREM : ISD::UREM)
                              : (IsSigned ? ISD::SDIV : ISD::UDIV);
    unsigned DivRemOpc = IsSigned ? ISD::SDIVREM : ISD::UDIVREM;
    if (SDNode *Other =
            DAG.getNodeIfExists(OtherOpc, N->getVTList(), {LHS, RHS})) {
      if (!Other->use_empty()) {
        SDLoc DL(N);
        SDValue DivRem = DAG.getNode(
            DivRemOpc, DL, DAG.getVTList(MVT::i64, MVT::i64), LHS, RHS);
        if (IsDiv) {
          DCI.CombineTo(Other, DivRem.getValue(1));
          return DivRem.getValue(0);
        }
        DCI.CombineTo(Other, DivRem.getValue(0));
        return DivRem.getValue(1);
      }
    }
  }
  return SDValue();
}

void IA64TargetLowering::ReplaceNodeResults(SDNode *N,
                                            SmallVectorImpl<SDValue> &Results,
                                            SelectionDAG &DAG) const {
  if (N->getOpcode() == ISD::BITCAST) {
    if (N->getValueType(0) == MVT::i32 &&
        N->getOperand(0).getValueType() == MVT::f32) {
      SDLoc DL(N);
      // getf.s architecturally zero-extends the 32-bit IEEE single bits into
      // bits 31:0 of the 64-bit GR without spilling through stack memory.
      SDValue Bits =
          DAG.getNode(IA64ISD::GETF_S, DL, MVT::i64, N->getOperand(0));
      SDValue AssertZext = DAG.getNode(ISD::AssertZext, DL, MVT::i64, Bits,
                                       DAG.getValueType(MVT::i32));
      Results.push_back(DAG.getNode(ISD::TRUNCATE, DL, MVT::i32, AssertZext));
      return;
    }
    return;
  }
  if (N->getOpcode() == ISD::INTRINSIC_W_CHAIN) {
    unsigned IntNo = N->getConstantOperandVal(1);
    if (IntNo == Intrinsic::ia64_fetchadd4_acq ||
        IntNo == Intrinsic::ia64_fetchadd4_rel) {
      SDLoc DL(N);
      unsigned Opc = (IntNo == Intrinsic::ia64_fetchadd4_acq)
                         ? IA64ISD::FETCHADD4_ACQ
                         : IA64ISD::FETCHADD4_REL;
      int64_t Inc = cast<ConstantSDNode>(N->getOperand(3))->getSExtValue();
      SDValue IncNode =
          DAG.getTargetConstant(static_cast<uint64_t>(Inc), DL, MVT::i64);
      SDValue Res;
      if (auto *MN = dyn_cast<MemSDNode>(N)) {
        SDValue Ops[] = {N->getOperand(0), N->getOperand(2), IncNode};
        Res = DAG.getMemIntrinsicNode(
            Opc, DL, DAG.getVTList(MVT::i64, MVT::Other), Ops, MVT::i32,
            MN->getMemOperand());
      } else {
        Res = DAG.getNode(Opc, DL, DAG.getVTList(MVT::i64, MVT::Other),
                          N->getOperand(0), N->getOperand(2), IncNode);
      }
      // fetchadd4 architecturally zero-extends its 32-bit result to 64 bits.
      SDValue AssertZext = DAG.getNode(ISD::AssertZext, DL, MVT::i64, Res,
                                       DAG.getValueType(MVT::i32));
      Results.push_back(DAG.getNode(ISD::TRUNCATE, DL, MVT::i32, AssertZext));
      Results.push_back(Res.getValue(1));
      return;
    }
  }
}

static SDValue stripMultipleOf8Offset(SDValue Ptr, SelectionDAG &DAG) {
  APInt Low3 = APInt::getLowBitsSet(64, 3);
  for (unsigned Depth = 0; Depth < 8; ++Depth) {
    unsigned Opc = Ptr.getOpcode();
    if (Opc == ISD::ADD || Opc == ISD::OR) {
      SDValue A = Ptr.getOperand(0);
      SDValue B = Ptr.getOperand(1);
      if (DAG.MaskedValueIsZero(B, Low3)) {
        Ptr = A;
        continue;
      }
      if (DAG.MaskedValueIsZero(A, Low3)) {
        Ptr = B;
        continue;
      }
    } else if (Opc == ISD::SUB) {
      SDValue A = Ptr.getOperand(0);
      SDValue B = Ptr.getOperand(1);
      if (DAG.MaskedValueIsZero(B, Low3)) {
        Ptr = A;
        continue;
      }
    }
    break;
  }
  return Ptr;
}

std::pair<SDValue, SDValue>
IA64TargetLowering::expandUnalignedLoad(LoadSDNode *LD,
                                        SelectionDAG &DAG) const {
  EVT ValVT = LD->getValueType(0);
  EVT MemVT = LD->getMemoryVT();
  const DataLayout &DLData = DAG.getDataLayout();
  const Function &F = DAG.getMachineFunction().getFunction();

  // Unaligned 64-bit packed integer SIMD loads (v8i8/v4i16/v2i32) delegate to
  // the exact same unaligned i64 load expansion + zero-cost GR bitcast.
  if (isPackedIntVectorVT(ValVT) && MemVT == ValVT && !LD->isIndexed() &&
      LD->getExtensionType() == ISD::NON_EXTLOAD &&
      LD->getAlign() < Align(8)) {
    SDLoc DL(LD);
    SDValue I64LD = DAG.getLoad(MVT::i64, DL, LD->getChain(), LD->getBasePtr(),
                                LD->getPointerInfo(), LD->getAlign(),
                                LD->getMemOperand()->getFlags(),
                                LD->getAAInfo());
    auto [Val, Chain] =
        expandUnalignedLoad(cast<LoadSDNode>(I64LD.getNode()), DAG);
    return {DAG.getBitcast(ValVT, Val), Chain};
  }

  // Branchless, alignment-fault-free, page-fault-safe aligned-pair ld8 for
  // little-endian, non-volatile, non-atomic, unindexed unaligned i64 loads
  // with alignment == 1 (align 2 stays 4x ld2 + mix = 8 ops / 5 cyc; align 4
  // stays 2x ld4 + mix4.r = 4 ops / 3 cyc).
  // Disabled under memory/thread/tag sanitizers since aligned reads access
  // bytes outside [Ptr, Ptr+8) within the containing 8-byte aligned words.
  bool HasSanitizer = F.hasFnAttribute(Attribute::SanitizeAddress) ||
                      F.hasFnAttribute(Attribute::SanitizeThread) ||
                      F.hasFnAttribute(Attribute::SanitizeMemory) ||
                      F.hasFnAttribute(Attribute::SanitizeHWAddress) ||
                      F.hasFnAttribute(Attribute::SanitizeMemTag) ||
                      F.hasFnAttribute(Attribute::SanitizeConcurrency);
  if (DLData.isLittleEndian() && !HasSanitizer && !LD->isVolatile() &&
      !LD->isAtomic() && !LD->isIndexed() && LD->getAddressSpace() == 0 &&
      LD->getExtensionType() == ISD::NON_EXTLOAD && ValVT == MVT::i64 &&
      MemVT == MVT::i64 && LD->getBasePtr().getValueType() == MVT::i64 &&
      LD->getAlign() == Align(1)) {
    SDLoc DL(LD);
    SDValue Chain = LD->getChain();
    SDValue Ptr = LD->getBasePtr();

    // Aligned 8-byte word containing byte 0 (same OS page as Ptr) and aligned
    // 8-byte word containing byte 7 (same OS page as Ptr+7; identical to LoPtr
    // when Ptr is already 8-byte aligned).
    SDValue AlignMask =
        DAG.getConstant(static_cast<uint64_t>(-8LL), DL, MVT::i64);
    SDValue LoPtr = DAG.getNode(ISD::AND, DL, MVT::i64, Ptr, AlignMask);
    SDValue LastBytePtr = DAG.getNode(ISD::ADD, DL, MVT::i64, Ptr,
                                      DAG.getConstant(7, DL, MVT::i64));
    SDValue HiPtr = DAG.getNode(ISD::AND, DL, MVT::i64, LastBytePtr, AlignMask);

    // Widened aligned loads touch bytes outside [Ptr, Ptr+8): use an unknown
    // pointer in the same address space with Align(8), empty AAInfo/Ranges,
    // and omit MOInvariant/MODereferenceable so neither AA nor MachineLICM
    // can mis-alias stores or hoist across writes to adjacent bytes.
    MachineMemOperand::Flags MMOFlags = MachineMemOperand::MOLoad;
    if (LD->isNonTemporal())
      MMOFlags |= MachineMemOperand::MONonTemporal;
    MachinePointerInfo WidePI(LD->getAddressSpace());

    // If LoPtr == HiPtr (e.g., constant 8-byte-aligned address or poison/undef),
    // a single aligned ld8 is exact; short-circuit here so DAG.getLoad CSE
    // cannot leave mismatched {Res != LD, Chain == LD} with orphaned shift ops.
    if (LoPtr == HiPtr) {
      SDValue V0 =
          DAG.getLoad(MVT::i64, DL, Chain, LoPtr, WidePI, Align(8), MMOFlags);
      return {V0, V0.getValue(1)};
    }

    // Bit shift counts:
    //   S1 = (Ptr & 7) * 8 in {0, 8, 16, 24, 32, 40, 48, 56} -> dep.z Base, 3, 3
    //   S2 = 64 - S1       in {64, 56, 48, 40, 32, 24, 16, 8} -> sub 64, S1
    // Stripping multiple-of-8 addends/subtrahends preserves (Ptr & 7) exactly
    // while enabling CSE across adjacent loads (p, p+8) and MachineLICM
    // hoisting of dep.z + sub 64 out of stride-8 loops (base + (i << 3)).
    SDValue ShiftPtr = stripMultipleOf8Offset(Ptr, DAG);
    SDValue ByteOff = DAG.getNode(ISD::AND, DL, MVT::i64, ShiftPtr,
                                  DAG.getConstant(7, DL, MVT::i64));
    SDValue S1 = DAG.getNode(ISD::SHL, DL, MVT::i64, ByteOff,
                             DAG.getConstant(3, DL, MVT::i64));
    SDValue S2 = DAG.getNode(ISD::SUB, DL, MVT::i64,
                             DAG.getConstant(64, DL, MVT::i64), S1);

    SDValue V0 =
        DAG.getLoad(MVT::i64, DL, Chain, LoPtr, WidePI, Align(8), MMOFlags);
    SDValue V1 =
        DAG.getLoad(MVT::i64, DL, Chain, HiPtr, WidePI, Align(8), MMOFlags);

    // S1 is always in [0..56], so generic ISD::SRL is well-defined.
    // S2 equals 64 when Ptr is 8-byte aligned: use IA64ISD::SHL so
    // DAGCombiner never treats shift-by-64 as poison/UB (hardware `shl`
    // returns 0 for any unsigned count > 63).
    SDValue T0 = DAG.getNode(ISD::SRL, DL, MVT::i64, V0, S1);
    SDValue T1 = DAG.getNode(IA64ISD::SHL, DL, MVT::i64, V1, S2);
    SDValue Res = DAG.getNode(ISD::OR, DL, MVT::i64, T0, T1);
    SDValue TF = DAG.getNode(ISD::TokenFactor, DL, MVT::Other,
                             V0.getValue(1), V1.getValue(1));
    return {Res, TF};
  }

  return TargetLowering::expandUnalignedLoad(LD, DAG);
}
