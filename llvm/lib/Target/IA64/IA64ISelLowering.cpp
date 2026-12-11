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
#include "llvm/ADT/SmallVector.h"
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
#include "llvm/IR/IntrinsicsIA64.h"
#include "llvm/IR/Type.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <cstdint>
#include <limits>

#define DEBUG_TYPE "ia64-lower"

using namespace llvm;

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

static bool isSmallCOFFGlobal(const GlobalValue *GV, const DataLayout &DL) {
  const auto *GVar = dyn_cast<GlobalVariable>(GV);
  if (!GVar || GVar->isThreadLocal() || GVar->hasDLLImportStorageClass())
    return false;
  // Respect explicit section placement (never emit GPREL22 against non-short
  // custom sections like .data/.rdata).
  if (GVar->hasSection()) {
    StringRef Sec = GVar->getSection();
    return Sec == ".sdata" || Sec == ".srdata" || Sec == ".sbss";
  }
  if (!GVar->hasInitializer() || !GVar->isStrongDefinitionForLinker())
    return false;
  Type *ValTy = GVar->getValueType();
  if (!ValTy->isSized())
    return false;
  return DL.getTypeAllocSize(ValTy) <= 8;
}

static MCRegister mapInRegToOutReg(MCRegister Reg) {
  if (Reg >= IA64::R32 && Reg <= IA64::R39)
    return IA64::OUT0 + (Reg - IA64::R32);
  return Reg;
}

static bool isValidIA64Inc3(int64_t Inc) {
  switch (Inc) {
  case -16:
  case -8:
  case -4:
  case -1:
  case 1:
  case 4:
  case 8:
  case 16:
    return true;
  default:
    return false;
  }
}

//===----------------------------------------------------------------------===//
// IA64TargetLowering Constructor & Target Queries
//===----------------------------------------------------------------------===//

IA64TargetLowering::IA64TargetLowering(const TargetMachine &TM,
                                       const IA64Subtarget &STI)
    : TargetLowering(TM, STI), Subtarget(STI) {
  // Architectural register classes.
  addRegisterClass(MVT::i64, &IA64::GRRegClass);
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
  setPrefFunctionAlignment(Align(32));
  setPrefLoopAlignment(Align(32));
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
  setOperationAction(ISD::SMUL_LOHI, MVT::i64, Legal);
  setOperationAction(ISD::UMUL_LOHI, MVT::i64, Legal);

  setOperationAction(ISD::SDIV, MVT::i64, Legal);
  setOperationAction(ISD::UDIV, MVT::i64, Legal);
  setOperationAction(ISD::SREM, MVT::i64, Legal);
  setOperationAction(ISD::UREM, MVT::i64, Legal);
  setOperationAction(ISD::SDIVREM, MVT::i64, Legal);
  setOperationAction(ISD::UDIVREM, MVT::i64, Legal);

  setOperationAction(ISD::CTPOP, MVT::i64, Legal);
  setOperationAction(ISD::BSWAP, MVT::i64, Legal);
  setOperationAction(ISD::CTLZ, MVT::i64, STI.hasPoulson() ? Legal : Custom);
  setOperationAction(ISD::CTTZ, MVT::i64, Legal);
  setOperationAction(ISD::CTLZ_ZERO_POISON, MVT::i64, Legal);
  setOperationAction(ISD::CTTZ_ZERO_POISON, MVT::i64, Legal);
  setOperationAction(ISD::BITREVERSE, MVT::i64, Expand);
  setOperationAction(ISD::ROTL, MVT::i64, Custom);
  setOperationAction(ISD::ROTR, MVT::i64, Custom);
  setOperationAction(ISD::FSHL, MVT::i64, Custom);
  setOperationAction(ISD::FSHR, MVT::i64, Custom);
  // Custom-lower constant-count 32-bit rotates and funnel shifts via
  // `mix4.r` + `shrp` before integer type promotion expands them.
  setOperationAction(ISD::ROTL, MVT::i32, Custom);
  setOperationAction(ISD::ROTR, MVT::i32, Custom);
  setOperationAction(ISD::FSHL, MVT::i32, Custom);
  setOperationAction(ISD::FSHR, MVT::i32, Custom);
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

  // Predicate MVT::i1 operations: keep AND/OR/XOR legal in PR_NO0 so boolean
  // logic executes in predicate registers without GR round-trips; promote
  // other arithmetic ops to i64.
  for (unsigned Opc : {ISD::ADD, ISD::SUB, ISD::MUL, ISD::SDIV, ISD::UDIV,
                       ISD::SREM, ISD::UREM, ISD::SHL, ISD::SRL, ISD::SRA,
                       ISD::ROTL, ISD::ROTR, ISD::SELECT, ISD::CTPOP,
                       ISD::CTLZ, ISD::CTTZ, ISD::CTLZ_ZERO_POISON,
                       ISD::CTTZ_ZERO_POISON, ISD::ABS, ISD::SMIN, ISD::SMAX,
                       ISD::UMIN, ISD::UMAX}) {
    setOperationAction(Opc, MVT::i1, Promote);
    AddPromotedToType(Opc, MVT::i1, MVT::i64);
  }
  setOperationAction(ISD::AND, MVT::i1, Legal);
  setOperationAction(ISD::OR, MVT::i1, Legal);
  setOperationAction(ISD::XOR, MVT::i1, Legal);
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
  setTruncStoreAction(MVT::i64, MVT::i1, Custom);
  // IA-64 stfs/stfd pack register-format FP values without IEEE rounding;
  // expand FP truncating stores so LegalizeDAG inserts ISD::FP_ROUND
  // (fma.s.s0 / fma.d.s0) before stfs/stfd.
  setTruncStoreAction(MVT::f64, MVT::f32, Expand);
  setTruncStoreAction(MVT::f80, MVT::f32, Expand);
  setTruncStoreAction(MVT::f80, MVT::f64, Expand);

  // Floating-point operations.
  SmallVector<MVT, 3> FPVTs = {MVT::f32, MVT::f64};
  if (STI.isTargetELF())
    FPVTs.push_back(MVT::f80);

  for (MVT FVT : FPVTs) {
    setOperationAction(ISD::FMA, FVT, Legal);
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
    setOperationAction(ISD::FMINNUM, FVT, Custom);
    setOperationAction(ISD::FMAXNUM, FVT, Custom);
    setOperationAction(ISD::FMINIMUM, FVT, Custom);
    setOperationAction(ISD::FMAXIMUM, FVT, Custom);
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
  if (STI.isTargetELF()) {
    setOperationAction(ISD::FDIV, MVT::f80, Expand);
    setOperationAction(ISD::FSQRT, MVT::f80, Expand);
  }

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
  setOperationAction(ISD::RETURNADDR, MVT::i64, Custom);
  setOperationAction(ISD::TRAP, MVT::Other, Legal);
  setOperationAction(ISD::DEBUGTRAP, MVT::Other, Legal);
  setOperationAction(ISD::PREFETCH, MVT::Other, Legal);

  // Post-increment loads (M2 reg stride, M3 simm9; M7/M8 FP) and stores
  // (M5/M10 simm9 stride).
  for (MVT VT : {MVT::i8, MVT::i16, MVT::i32, MVT::i64, MVT::f32, MVT::f64}) {
    setIndexedLoadAction(ISD::POST_INC, VT, Legal);
    setIndexedStoreAction(ISD::POST_INC, VT, Legal);
  }
  if (STI.isTargetELF()) {
    setIndexedLoadAction(ISD::POST_INC, MVT::f80, Legal);
    setIndexedStoreAction(ISD::POST_INC, MVT::f80, Legal);
  }

  setTargetDAGCombine(ISD::SELECT);
  setTargetDAGCombine(ISD::OR);

  // Atomic operations: mf, ld/st, xchg, cmpxchg, and inc3 fetchadd4/8 are
  // selected directly; all other atomicrmw ops expand to cmpxchg loops in
  // AtomicExpandPass.
  setOperationAction(ISD::ATOMIC_FENCE, MVT::Other, Legal);
  setOperationAction(ISD::ATOMIC_LOAD, MVT::i64, Legal);
  setOperationAction(ISD::ATOMIC_STORE, MVT::i64, Legal);
  setOperationAction(ISD::ATOMIC_SWAP, MVT::i64, Legal);
  setOperationAction(ISD::ATOMIC_CMP_SWAP, MVT::i64, Legal);
  setOperationAction(ISD::ATOMIC_CMP_SWAP_WITH_SUCCESS, MVT::i64, Expand);
  setOperationAction(ISD::ATOMIC_LOAD_ADD, MVT::i64, Legal);
  setOperationAction(ISD::ATOMIC_LOAD_SUB, MVT::i64, Legal);
  setOperationAction(ISD::INTRINSIC_WO_CHAIN, MVT::Other, Custom);
  setOperationAction(ISD::INTRINSIC_W_CHAIN, MVT::i32, Custom);
  for (MVT VT : {MVT::i8, MVT::i16}) {
    setOperationAction(ISD::ATOMIC_LOAD_ADD, VT, Expand);
    setOperationAction(ISD::ATOMIC_LOAD_SUB, VT, Expand);
  }
  for (MVT VT : {MVT::i8, MVT::i16, MVT::i32, MVT::i64}) {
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
  case IA64ISD::CHKSTK:
    return "IA64ISD::CHKSTK";
  case IA64ISD::LOAD_GLOBAL_ADDR:
    return "IA64ISD::LOAD_GLOBAL_ADDR";
  case IA64ISD::LOAD_FPTR:
    return "IA64ISD::LOAD_FPTR";
  case IA64ISD::GET_GP:
    return "IA64ISD::GET_GP";
  case IA64ISD::MUL64:
    return "IA64ISD::MUL64";
  case IA64ISD::MULH64:
    return "IA64ISD::MULH64";
  case IA64ISD::MULHU64:
    return "IA64ISD::MULHU64";
  case IA64ISD::SDIV64:
    return "IA64ISD::SDIV64";
  case IA64ISD::UDIV64:
    return "IA64ISD::UDIV64";
  case IA64ISD::SREM64:
    return "IA64ISD::SREM64";
  case IA64ISD::UREM64:
    return "IA64ISD::UREM64";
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
  case IA64ISD::BR_COND:
    return "IA64ISD::BR_COND";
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
  case IA64ISD::MIX4_R:
    return "IA64ISD::MIX4_R";
  case IA64ISD::FMIN:
    return "IA64ISD::FMIN";
  case IA64ISD::FMAX:
    return "IA64ISD::FMAX";
  case IA64ISD::FAMIN:
    return "IA64ISD::FAMIN";
  case IA64ISD::FAMAX:
    return "IA64ISD::FAMAX";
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
  EVT MemVT;
  if (auto *LD = dyn_cast<LoadSDNode>(N)) {
    if (LD->isVolatile() || LD->isAtomic())
      return false;
    EVT ValVT = LD->getValueType(0);
    MemVT = LD->getMemoryVT();
    if (!isTypeLegal(ValVT))
      return false;
    if (ValVT == MVT::i64) {
      if (MemVT != MVT::i8 && MemVT != MVT::i16 && MemVT != MVT::i32 &&
          MemVT != MVT::i64)
        return false;
    } else if (ValVT.isFloatingPoint()) {
      if (MemVT != MVT::f32 && MemVT != MVT::f64 &&
          !(Subtarget.isTargetELF() && MemVT == MVT::f80))
        return false;
    } else {
      return false;
    }
    IsLoad = true;
    Ptr = LD->getBasePtr();
  } else if (auto *ST = dyn_cast<StoreSDNode>(N)) {
    if (ST->isVolatile() || ST->isAtomic())
      return false;
    EVT ValVT = ST->getValue().getValueType();
    MemVT = ST->getMemoryVT();
    if (!isTypeLegal(ValVT))
      return false;
    if (ValVT == MVT::i64) {
      if (MemVT != MVT::i8 && MemVT != MVT::i16 && MemVT != MVT::i32 &&
          MemVT != MVT::i64)
        return false;
    } else if (ValVT.isFloatingPoint()) {
      if (ST->isTruncatingStore())
        return false;
      if (MemVT != MVT::f32 && MemVT != MVT::f64 &&
          !(Subtarget.isTargetELF() && MemVT == MVT::f80))
        return false;
    } else {
      return false;
    }
    Ptr = ST->getBasePtr();
  } else {
    return false;
  }

  unsigned Opc = Op->getOpcode();
  if (Opc == ISD::ADD) {
    SDValue Op0 = Op->getOperand(0);
    SDValue Op1 = Op->getOperand(1);
    SDValue Stride;
    if (Op0 == Ptr)
      Stride = Op1;
    else if (Op1 == Ptr)
      Stride = Op0;
    else
      return false;

    if (auto *CN = dyn_cast<ConstantSDNode>(Stride)) {
      int64_t Imm = CN->getSExtValue();
      if (!isInt<9>(Imm) || Imm == 0)
        return false;
      Base = Ptr;
      Offset = Stride;
      AM = ISD::POST_INC;
      return true;
    }
    // IA-64 loads support register post-increment (Formats M2 / M7); stores
    // only support signed 9-bit immediate post-increment (Formats M5 / M10).
    if (!IsLoad || Stride.getValueType() != MVT::i64)
      return false;
    Base = Ptr;
    Offset = Stride;
    AM = ISD::POST_INC;
    return true;
  }

  if (Opc == ISD::SUB) {
    if (Op->getOperand(0) != Ptr)
      return false;
    auto *CN = dyn_cast<ConstantSDNode>(Op->getOperand(1));
    if (!CN)
      return false;
    int64_t Val = CN->getSExtValue();
    if (Val == std::numeric_limits<int64_t>::min())
      return false;
    int64_t NegImm = -Val;
    if (!isInt<9>(NegImm) || NegImm == 0)
      return false;
    Base = Ptr;
    Offset = DAG.getConstant(static_cast<uint64_t>(NegImm), SDLoc(Op), MVT::i64);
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
  auto Op = RMW->getOperation();
  unsigned Bits = RMW->getType()->getPrimitiveSizeInBits();
  if (Op == AtomicRMWInst::Xchg) {
    if (Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64)
      return AtomicExpansionKind::None;
  }
  if ((Op == AtomicRMWInst::Add || Op == AtomicRMWInst::Sub) &&
      (Bits == 32 || Bits == 64)) {
    if (const auto *CI = dyn_cast<ConstantInt>(RMW->getValOperand())) {
      if (CI->getValue().getSignificantBits() <= 64) {
        int64_t Val = CI->getSExtValue();
        if (Val != std::numeric_limits<int64_t>::min()) {
          int64_t Inc = (Op == AtomicRMWInst::Sub) ? -Val : Val;
          if (isValidIA64Inc3(Inc))
            return AtomicExpansionKind::None;
        }
      }
    }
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

SDValue IA64TargetLowering::LowerFormalArguments(
    SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
    const SmallVectorImpl<ISD::InputArg> &Ins, const SDLoc &DL,
    SelectionDAG &DAG, SmallVectorImpl<SDValue> &InVals) const {
  MachineFunction &MF = DAG.getMachineFunction();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();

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
    // caller passed fewer than 8 arguments.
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

      if (Arg.Flags.isSRet())
        IA64MFI->setSRetReturnReg(VReg);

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
      // 16-byte caller scratch area.
      unsigned ObjSize = VA.getLocVT().getStoreSize();
      int FI = MFI.CreateFixedObject(
          ObjSize, 16 + static_cast<int64_t>(VA.getLocMemOffset()),
          /*IsImmutable=*/true);
      SDValue FIN = DAG.getFrameIndex(FI, MVT::i64);
      SDValue LoadVal;
      if (VA.getValVT() == MVT::i1) {
        SDValue ByteVal = DAG.getExtLoad(
            ISD::ZEXTLOAD, DL, MVT::i64, Chain, FIN,
            MachinePointerInfo::getFixedStack(MF, FI), MVT::i8);
        LoadVal = DAG.getNode(ISD::TRUNCATE, DL, MVT::i1, ByteVal);
      } else if (VA.getLocVT() != VA.getValVT()) {
        LoadVal = DAG.getLoad(VA.getLocVT(), DL, Chain, FIN,
                              MachinePointerInfo::getFixedStack(MF, FI));
        LoadVal = DAG.getNode(ISD::TRUNCATE, DL, VA.getValVT(), LoadVal);
      } else {
        LoadVal = DAG.getLoad(VA.getValVT(), DL, Chain, FIN,
                              MachinePointerInfo::getFixedStack(MF, FI));
      }
      InVals.push_back(LoadVal);
    }
  }

  // Varargs homing: store unallocated parameter registers R{32+First}..R39
  // immediately below [entry_sp + 16] (spanning [-48 + 8*First .. +16)),
  // reusing the caller's 16-byte scratch area [0..+16) so va_list is a flat
  // contiguous pointer into both homed registers and stack overflow arguments.
  if (IsVarArg) {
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

  MachineFunction &MF = DAG.getMachineFunction();
  IA64MachineFunctionInfo *IA64MFI = MF.getInfo<IA64MachineFunctionInfo>();
  const DataLayout &DLay = DAG.getDataLayout();

  // Check conservative sibling tail-call eligibility: direct dso_local callee
  // sharing GP, compatible C/Fast CC, no varargs/byval/sret/WinEH/vframe, and
  // not -O0 or Large code model.
  bool IsTailCall = CLI.IsTailCall;
  if (IsTailCall) {
    const Function &CallerF = MF.getFunction();
    auto *G = dyn_cast<GlobalAddressSDNode>(Callee);
    bool SafeCallee =
        G && G->getOffset() == 0 && G->getGlobal()->isDSOLocal() &&
        !(Subtarget.isTargetCOFF() &&
          G->getGlobal()->hasDLLImportStorageClass());
    bool CompatibleCC =
        (CallConv == CallerF.getCallingConv()) &&
        (CallConv == CallingConv::C || CallConv == CallingConv::Fast);
    bool HasSpecialArg = llvm::any_of(Outs, [](const ISD::OutputArg &Out) {
      return Out.Flags.isByVal() || Out.Flags.isSRet() ||
             Out.Flags.isInAlloca();
    });
    if (getTargetMachine().getOptLevel() == CodeGenOptLevel::None ||
        getTargetMachine().getCodeModel() == CodeModel::Large ||
        !SafeCallee || !CompatibleCC || IsVarArg || CallerF.isVarArg() ||
        HasSpecialArg || MF.hasEHFunclets() || CallerF.hasPersonalityFn() ||
        MF.getFrameInfo().hasVarSizedObjects() ||
        IA64MFI->getSRetReturnReg().isValid())
      IsTailCall = false;
  }

  SmallVector<CCValAssign, 16> ArgLocs;
  IA64CCState CCInfo(CallConv, IsVarArg, MF, ArgLocs, *DAG.getContext());

  for (unsigned I = 0, E = Outs.size(); I != E; ++I) {
    CCInfo.setArgContext(!Outs[I].Flags.isVarArg(), Outs[I].OrigArgIndex,
                         Outs[I].PartOffset);
    if (CC_IA64(I, Outs[I].VT, Outs[I].VT, CCValAssign::Full, Outs[I].Flags,
                Outs[I].OrigTy, CCInfo))
      report_fatal_error("Unhandled IA-64 call argument");
  }

  unsigned NumOutSlots = CCInfo.getFirstUnallocated(IA64IntArgRegs);
  if (IsTailCall) {
    // Require all tail-call arguments to fit in registers within the caller's
    // incoming RSE parameter window so r32..r{32+k-1} are guaranteed allocated
    // even in a leaf caller without `alloc` and never collide with RSE save
    // locals.
    bool HasF80GRPair = false;
    for (const CCValAssign &VA : ArgLocs)
      if (CCInfo.findF80GRPairInfo(VA.getValNo()))
        HasF80GRPair = true;
    if (CCInfo.getStackSize() != 0 || HasF80GRPair ||
        NumOutSlots > IA64MFI->getNumIns())
      IsTailCall = false;
  }
  CLI.IsTailCall = IsTailCall;

  // Record outgoing call presence and max OUT0..OUT7 slots for RSE alloc
  // (sibling tail calls branch directly without rotating RSE or clobbering b0).
  unsigned NumBytes = 0;
  if (!IsTailCall) {
    IA64MFI->setHasCalls(true);
    IA64MFI->setNumOuts(std::max(IA64MFI->getNumOuts(), NumOutSlots));
    if (CCInfo.getStackSize() > 0)
      IA64MFI->setHasStackCallArgs(true);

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
        MCRegister OutReg = IA64::OUT0 + Info->FirstRegSlot + Slot;
        RegsToPass.push_back({OutReg, WordVal});
      }

      unsigned RegBytes = Info->NumRegSlots * 8U;
      if (Info->Size > RegBytes) {
        unsigned TailBytes = Info->Size - RegBytes;
        SDValue SrcPtr = DAG.getNode(ISD::ADD, DL, MVT::i64, Arg,
                                     DAG.getConstant(RegBytes, DL, MVT::i64));
        SDValue DstPtr = DAG.getNode(
            ISD::ADD, DL, MVT::i64, getSP(),
            DAG.getConstant(16 + Info->StackOffset, DL, MVT::i64));
        Align DstAlign = (Info->NumRegSlots > 0) ? Align(8) : Info->Alignment;
        Align SrcTailAlign = commonAlignment(SrcBaseAlign, RegBytes);
        // Always inline outgoing byval stack-tail copies inside CALLSEQ_START
        // .. CALLSEQ_END so SelectionDAG never nests a memcpy libcall.
        MemOpChains.push_back(DAG.getMemcpy(
            Chain, DL, DstPtr, SrcPtr,
            DAG.getConstant(TailBytes, DL, MVT::i64), DstAlign, SrcTailAlign,
            /*isVol=*/false, /*AlwaysInline=*/true,
            /*CI=*/nullptr, std::nullopt,
            MachinePointerInfo::getStack(MF, 16 + Info->StackOffset),
            MachinePointerInfo()));
      }
      continue;
    }

    if (const IA64F80GRPairInfo *F80Info =
            CCInfo.findF80GRPairInfo(VA.getValNo())) {
      // Pass f80 in even-aligned OUT{2k}:OUT{2k+1} via stfe + two ld8 loads
      // (preserving exact 80-bit IEEE memory representation per SCRA §8.5.3).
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
      RegsToPass.push_back({IA64::OUT0 + F80Info->FirstRegSlot, Lo});
      RegsToPass.push_back({IA64::OUT0 + F80Info->FirstRegSlot + 1, Hi});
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
      // Sibling tail calls branch without rotating the RSE frame, so integer
      // arguments go directly into the incoming parameter window R32..R39.
      MCRegister TargetReg =
          IsTailCall ? MCRegister(VA.getLocReg())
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
      SDValue Ptr = DAG.getNode(ISD::ADD, DL, MVT::i64, getSP(),
                                DAG.getConstant(StackOff, DL, MVT::i64));
      MemOpChains.push_back(DAG.getStore(
          Chain, DL, Arg, Ptr, MachinePointerInfo::getStack(MF, StackOff)));
    }
  }

  if (!MemOpChains.empty())
    Chain = DAG.getNode(ISD::TokenFactor, DL, MVT::Other, MemOpChains);

  // Copy argument values into physical OUT0..OUT7, F8..F15, and R8 (sret).
  SDValue InGlue;
  for (const auto &[Reg, Val] : RegsToPass) {
    Chain = DAG.getCopyToReg(Chain, DL, Reg, Val, InGlue);
    InGlue = Chain.getValue(1);
  }

  // Classify direct vs. indirect call target.
  bool IsDirect = false;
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

  if (IsTailCall) {
    MF.getFrameInfo().setHasTailCall();
    for (const auto &[Reg, Val] : RegsToPass)
      Ops.push_back(DAG.getRegister(Reg, Val.getValueType()));
    if (InGlue)
      Ops.push_back(InGlue);
    (void)DLay;
    return DAG.getNode(IA64ISD::TAIL_CALL, DL, MVT::Other, Ops);
  }

  // Attach call-preserved register mask so RAGreedy preserves stacked locals
  // R32..R112 across calls without spilling.
  const TargetRegisterInfo *TRI = Subtarget.getRegisterInfo();
  const uint32_t *Mask = TRI->getCallPreservedMask(MF, CallConv);
  assert(Mask && "Missing IA-64 call-preserved register mask");
  Ops.push_back(DAG.getRegisterMask(Mask));

  for (const auto &[Reg, Val] : RegsToPass)
    Ops.push_back(DAG.getRegister(Reg, Val.getValueType()));

  if (InGlue)
    Ops.push_back(InGlue);

  SDVTList NodeTys = DAG.getVTList(MVT::Other, MVT::Glue);
  unsigned CallOpc = IsDirect ? IA64ISD::CALL : IA64ISD::CALL_IND;
  Chain = DAG.getNode(CallOpc, DL, NodeTys, Ops);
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

    if (VA.getValVT() != VA.getLocVT())
      Val = DAG.getNode(ISD::TRUNCATE, DL, VA.getValVT(), Val);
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
    default:
      llvm_unreachable("Unsupported IA-64 return LocInfo");
    }

    Chain = DAG.getCopyToReg(Chain, DL, VA.getLocReg(), Val, Glue);
    Glue = Chain.getValue(1);
    RetOps.push_back(DAG.getRegister(VA.getLocReg(), VA.getLocVT()));
  }

  RetOps[0] = Chain;
  if (Glue)
    RetOps.push_back(Glue);

  return DAG.getNode(IA64ISD::RET_FLAG, DL, MVT::Other, RetOps);
}

//===----------------------------------------------------------------------===//
// Custom Operation Lowering
//===----------------------------------------------------------------------===//

static SDValue synthesizeOddMul(SDValue X, uint64_t Odd, unsigned Budget,
                                const SDLoc &DL, SelectionDAG &DAG) {
  auto shl = [&](SDValue V, unsigned Sh) {
    return DAG.getNode(ISD::SHL, DL, MVT::i64, V,
                       DAG.getConstant(Sh, DL, MVT::i64));
  };
  auto shladd = [&](SDValue V, unsigned Sh, SDValue Add) {
    return DAG.getNode(ISD::ADD, DL, MVT::i64, shl(V, Sh), Add);
  };

  if (Odd == 1)
    return X;
  if (Budget == 0)
    return SDValue();

  // 1-op single shladd primitives: {3, 5, 9, 17}.
  switch (Odd) {
  case 3:
    return shladd(X, 1, X);
  case 5:
    return shladd(X, 2, X);
  case 9:
    return shladd(X, 3, X);
  case 17:
    return shladd(X, 4, X);
  default:
    break;
  }

  if (Budget < 2)
    return SDValue();

  // 2-op 2^k + 1 or 2^k - 1 (covers 7, 15, 31, 33, 63, 65, 127, 255, ...).
  if (isPowerOf2_64(Odd - 1)) {
    unsigned K = llvm::Log2_64(Odd - 1);
    return DAG.getNode(ISD::ADD, DL, MVT::i64, shl(X, K), X);
  }
  if (Odd < std::numeric_limits<uint64_t>::max() && isPowerOf2_64(Odd + 1)) {
    unsigned K = llvm::Log2_64(Odd + 1);
    return DAG.getNode(ISD::SUB, DL, MVT::i64, shl(X, K), X);
  }

  // Factor through 1-op shladd factors {3, 5, 9, 17}: e.g., 15=3*5, 25=5*5,
  // 27=3*9, 45=5*9, 51=3*17, 75=3*5*5, 125=5*5*5, 21=3*7, 35=5*7, 63=9*7.
  for (uint64_t F : {17ULL, 9ULL, 5ULL, 3ULL}) {
    if (Odd % F == 0) {
      if (SDValue Sub =
              synthesizeOddMul(X, Odd / F, Budget - 1, DL, DAG)) {
        unsigned Sh = llvm::Log2_64(F - 1);
        return shladd(Sub, Sh, Sub);
      }
    }
  }

  // (Sub << k) + 1 for k in 1..4 via shladd(Sub, k, X): e.g., 11, 13, 19, 21,
  // 37, 41, 49, 69, 73, ...
  for (unsigned K = 4; K >= 1; --K) {
    uint64_t Rem = Odd - 1;
    if ((Rem & ((1ULL << K) - 1)) == 0) {
      uint64_t Q = Rem >> K;
      if ((Q & 1ULL) != 0) {
        if (SDValue Sub = synthesizeOddMul(X, Q, Budget - 1, DL, DAG))
          return shladd(Sub, K, X);
      }
    }
  }

  // (1 << k) + Sub for k in 1..4 via shladd(X, k, Sub).
  for (unsigned K = 4; K >= 1; --K) {
    uint64_t P = 1ULL << K;
    if (Odd > P) {
      uint64_t Rem = Odd - P;
      if ((Rem & 1ULL) != 0) {
        if (SDValue Sub = synthesizeOddMul(X, Rem, Budget - 1, DL, DAG))
          return shladd(X, K, Sub);
      }
    }
  }

  // 3-op 2^k - F where F in {3, 5, 9, 17}: e.g., 29=32-3, 59=64-5, 119=128-9.
  if (Budget >= 3) {
    for (uint64_t F : {3ULL, 5ULL, 9ULL, 17ULL}) {
      if (Odd <= std::numeric_limits<uint64_t>::max() - F &&
          isPowerOf2_64(Odd + F)) {
        unsigned K = llvm::Log2_64(Odd + F);
        unsigned Sh = llvm::Log2_64(F - 1);
        return DAG.getNode(ISD::SUB, DL, MVT::i64, shl(X, K),
                           shladd(X, Sh, X));
      }
    }
    // 3-op (2^k ± 2^m) ± 1 when Odd ± 1 has exactly 2 set bits.
    for (int Sign : {1, -1}) {
      uint64_t Adj = (Sign == 1) ? (Odd - 1) : (Odd + 1);
      if (Sign == -1 && Odd == std::numeric_limits<uint64_t>::max())
        continue;
      if (llvm::popcount(Adj) == 2) {
        unsigned Lo = llvm::countr_zero(Adj);
        unsigned Hi = llvm::Log2_64(Adj);
        SDValue Sum = (Hi - Lo <= 4)
                          ? shl(shladd(X, Hi - Lo, X), Lo)
                          : DAG.getNode(ISD::ADD, DL, MVT::i64, shl(X, Hi),
                                        shl(X, Lo));
        return DAG.getNode(Sign == 1 ? ISD::ADD : ISD::SUB, DL, MVT::i64, Sum,
                           X);
      }
    }
  }

  return SDValue();
}

static SDValue lowerMulConstant(SDValue Op, SelectionDAG &DAG) {
  auto *CN = dyn_cast<ConstantSDNode>(Op.getOperand(1));
  if (!CN)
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

  bool Neg = (C < 0);
  uint64_t AbsC = Neg ? (0ULL - static_cast<uint64_t>(C))
                      : static_cast<uint64_t>(C);

  unsigned Shift = llvm::countr_zero(AbsC);
  uint64_t Odd = AbsC >> Shift;

  // Strength-reduce constants into 1-3 cycle shladd/add/sub/shl DAGs instead
  // of a ~15-23 cycle setf.sig + xma.l + getf.sig FP round-trip.
  SDValue Res = synthesizeOddMul(X, Odd, /*Budget=*/3, DL, DAG);
  if (!Res)
    return SDValue();

  if (Shift > 0)
    Res = DAG.getNode(ISD::SHL, DL, MVT::i64, Res,
                      DAG.getConstant(Shift, DL, MVT::i64));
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
      else if (isSmallCOFFGlobal(GV, DAG.getDataLayout()))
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
  // On Windows COFF, IA64WinCOFFTargetObjectFile::getSectionForConstant places
  // non-relocatable constants within SSThreshold (default <= 8 bytes) directly
  // in `.srdata` (IMAGE_SCN_GPREL), so address them with 1-op `@gprel22`
  // instead of `@ltoff22` + `ld8` + GOT entry.
  if (Subtarget.isTargetCOFF() && !N->isMachineConstantPoolEntry() &&
      getTargetMachine().getCodeModel() != CodeModel::Large) {
    if (const Constant *C = N->getConstVal()) {
      Type *Ty = C->getType();
      if (Ty->isSized() && !C->needsRelocation()) {
        uint64_t Size = DAG.getDataLayout().getTypeAllocSize(Ty);
        const auto *TLOF = static_cast<const IA64WinCOFFTargetObjectFile *>(
            getTargetMachine().getObjFileLowering());
        if (TLOF && TLOF->isInSmallSection(Size))
          Flags = IA64II::MO_GPREL;
      }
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

unsigned IA64TargetLowering::getJumpTableEncoding() const {
  // Emit compact 4-byte signed GP-relative (`@gprel(.LBB...)`) jump table
  // entries in `.rdata` (WinCOFF) / `.rodata` (ELF) rather than inline in
  // `.text`, keeping `.text` strictly 16-byte bundle-aligned on all targets.
  return MachineJumpTableInfo::EK_Custom32;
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

  // Keep i1 equality/inequality in predicate registers without GR round-trips.
  if (OpVT == MVT::i1) {
    if (CC == ISD::SETNE)
      return DAG.getNode(ISD::XOR, DL, MVT::i1, LHS, RHS);
    if (CC == ISD::SETEQ) {
      SDValue Diff = DAG.getNode(ISD::XOR, DL, MVT::i1, LHS, RHS);
      return DAG.getNode(ISD::XOR, DL, MVT::i1, Diff,
                         DAG.getConstant(1, DL, MVT::i1));
    }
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

/// Match exact hardware IA-64 F8 fmin/fmax/famin/famax semantics from a
/// floating-point compare-and-select. Per Intel SDM Vol. 3, `fmin f1 = f2, f3`
/// returns `f2` iff `f2 < f3` (strictly ordered), and returns `f3` otherwise
/// (including NaN or equal +-0.0), which is bit-for-bit identical to
/// `f2 < f3 ? f2 : f3`.
static SDValue matchFPMinMaxSelect(SelectionDAG &DAG, const SDLoc &DL, EVT VT,
                                   SDValue LHS, SDValue RHS, ISD::CondCode CC,
                                   SDValue TrueV, SDValue FalseV) {
  if (!VT.isFloatingPoint() || LHS.getValueType() != VT ||
      RHS.getValueType() != VT)
    return SDValue();

  auto isFabsOf = [](SDValue MaybeAbs, SDValue Inner) {
    return MaybeAbs.getOpcode() == ISD::FABS && MaybeAbs.getOperand(0) == Inner;
  };

  if (CC == ISD::SETOLT || CC == ISD::SETLT) {
    if (TrueV == LHS && FalseV == RHS)
      return DAG.getNode(IA64ISD::FMIN, DL, VT, LHS, RHS);
    if (TrueV == RHS && FalseV == LHS)
      return DAG.getNode(IA64ISD::FMAX, DL, VT, RHS, LHS);
    if (isFabsOf(LHS, TrueV) && isFabsOf(RHS, FalseV))
      return DAG.getNode(IA64ISD::FAMIN, DL, VT, TrueV, FalseV);
    if (isFabsOf(LHS, FalseV) && isFabsOf(RHS, TrueV))
      return DAG.getNode(IA64ISD::FAMAX, DL, VT, TrueV, FalseV);
  } else if (CC == ISD::SETOGT || CC == ISD::SETGT) {
    if (TrueV == LHS && FalseV == RHS)
      return DAG.getNode(IA64ISD::FMAX, DL, VT, LHS, RHS);
    if (TrueV == RHS && FalseV == LHS)
      return DAG.getNode(IA64ISD::FMIN, DL, VT, RHS, LHS);
    if (isFabsOf(LHS, TrueV) && isFabsOf(RHS, FalseV))
      return DAG.getNode(IA64ISD::FAMAX, DL, VT, TrueV, FalseV);
    if (isFabsOf(LHS, FalseV) && isFabsOf(RHS, TrueV))
      return DAG.getNode(IA64ISD::FAMIN, DL, VT, TrueV, FalseV);
  }
  return SDValue();
}

SDValue IA64TargetLowering::lowerSELECT_CC(SDValue Op,
                                           SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue LHS = Op.getOperand(0);
  SDValue RHS = Op.getOperand(1);
  SDValue TrueV = Op.getOperand(2);
  SDValue FalseV = Op.getOperand(3);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(4))->get();

  if (SDValue MinMax = matchFPMinMaxSelect(DAG, DL, Op.getValueType(), LHS, RHS,
                                           CC, TrueV, FalseV))
    return MinMax;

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

SDValue IA64TargetLowering::LowerOperation(SDValue Op,
                                           SelectionDAG &DAG) const {
  SDLoc DL(Op);
  switch (Op.getOpcode()) {
  case ISD::MUL: {
    if (SDValue Res = lowerMulConstant(Op, DAG))
      return Res;
    return Op;
  }
  case ISD::FMINNUM:
  case ISD::FMAXNUM: {
    // IA-64 fmin/fmax return f3 if either operand is NaN, so only lower
    // FMINNUM/FMAXNUM directly when nnan is guaranteed; otherwise expand.
    if (!Op->getFlags().hasNoNaNs())
      return SDValue();
    unsigned Opc =
        (Op.getOpcode() == ISD::FMINNUM) ? IA64ISD::FMIN : IA64ISD::FMAX;
    return DAG.getNode(Opc, DL, Op.getValueType(), Op.getOperand(0),
                       Op.getOperand(1));
  }
  case ISD::FMINIMUM:
  case ISD::FMAXIMUM: {
    // FMINIMUM/FMAXIMUM also require signed-zero ordering unless nsz is set.
    if (!Op->getFlags().hasNoNaNs() || !Op->getFlags().hasNoSignedZeros())
      return SDValue();
    unsigned Opc =
        (Op.getOpcode() == ISD::FMINIMUM) ? IA64ISD::FMIN : IA64ISD::FMAX;
    return DAG.getNode(Opc, DL, Op.getValueType(), Op.getOperand(0),
                       Op.getOperand(1));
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
  case ISD::BR_CC:
    return lowerBR_CC(Op, DAG);
  case ISD::BRCOND: {
    SDValue Chain = Op.getOperand(0);
    SDValue Cond = Op.getOperand(1);
    SDValue Dest = Op.getOperand(2);
    // Fuse `br i1 (call @llvm.loop.decrement.i64(1)), label %loop, label %exit`
    // directly into IA-64 hardware counted-loop branch `br.cloop`.
    // SelectionDAGBuilder commonly chains CopyToReg/TokenFactor live-out
    // exports between loop_decrement's chain output and BRCOND's chain input;
    // walk those non-ar.lc chain ops so we fuse reliably.
    if (Cond.getOpcode() == ISD::INTRINSIC_W_CHAIN && Cond.getResNo() == 0 &&
        Cond.getConstantOperandVal(1) == Intrinsic::loop_decrement &&
        Cond.getNode()->hasNUsesOfValue(1, 0)) {
      if (auto *DecCN = dyn_cast<ConstantSDNode>(Cond.getOperand(2));
          DecCN && DecCN->getZExtValue() == 1) {
        SDValue DecChain = Cond.getValue(1);
        SmallVector<SDValue, 8> Worklist = {Chain};
        bool ReachesDecChain = false;
        bool SafeChain = true;
        unsigned Steps = 0;
        while (!Worklist.empty() && SafeChain && ++Steps <= 64) {
          SDValue Cur = Worklist.pop_back_val();
          if (Cur == DecChain) {
            ReachesDecChain = true;
            continue;
          }
          unsigned Opc = Cur.getOpcode();
          if (Opc == ISD::CopyToReg) {
            Worklist.push_back(Cur.getOperand(0));
          } else if (Opc == ISD::TokenFactor) {
            for (const SDValue &Opnd : Cur->op_values())
              Worklist.push_back(Opnd);
          } else if (Opc == ISD::EntryToken || Opc == ISD::LOAD ||
                     Opc == ISD::STORE || Opc == ISD::CopyFromReg) {
            // Unrelated chain branch inside a TokenFactor.
          } else {
            SafeChain = false;
          }
        }
        if (ReachesDecChain && SafeChain) {
          SDValue InChain = Cond.getOperand(0);
          SDValue NewChain = (Chain == DecChain) ? InChain : Chain;
          DAG.ReplaceAllUsesOfValueWith(DecChain, InChain);
          return DAG.getNode(IA64ISD::BR_CLOOP, DL, MVT::Other, NewChain, Dest);
        }
      }
    }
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

SDValue IA64TargetLowering::PerformDAGCombine(SDNode *N,
                                              DAGCombinerInfo &DCI) const {
  SelectionDAG &DAG = DCI.DAG;
  if (N->getOpcode() == ISD::SELECT) {
    SDValue Cond = N->getOperand(0);
    if (Cond.getOpcode() == IA64ISD::FCMP) {
      auto CC = static_cast<ISD::CondCode>(
          cast<ConstantSDNode>(Cond.getOperand(2))->getZExtValue());
      if (SDValue MinMax = matchFPMinMaxSelect(
              DAG, SDLoc(N), N->getValueType(0), Cond.getOperand(0),
              Cond.getOperand(1), CC, N->getOperand(1), N->getOperand(2)))
        return MinMax;
    }
  }
  // Canonicalize 32-bit `(or (shl Hi, k), (srl Lo, 32 - k))` to `ISD::FSHR`
  // before type legalization so ReplaceNodeResults emits `mix4.r` + `shrp`.
  if (N->getOpcode() == ISD::OR && N->getValueType(0) == MVT::i32 &&
      !DCI.isAfterLegalizeDAG()) {
    auto tryMatch32Funnel = [&](SDValue A, SDValue B) -> SDValue {
      if (A.getOpcode() != ISD::SHL || B.getOpcode() != ISD::SRL)
        return SDValue();
      auto *ShLCN = dyn_cast<ConstantSDNode>(A.getOperand(1));
      auto *ShRCN = dyn_cast<ConstantSDNode>(B.getOperand(1));
      if (!ShLCN || !ShRCN)
        return SDValue();
      uint64_t ShL = ShLCN->getZExtValue();
      uint64_t ShR = ShRCN->getZExtValue();
      if (ShL < 1 || ShL > 31 || ShR < 1 || ShR > 31 || ShL + ShR != 32)
        return SDValue();
      SDLoc DL(N);
      return DAG.getNode(ISD::FSHR, DL, MVT::i32, A.getOperand(0),
                         B.getOperand(0), DAG.getConstant(ShR, DL, MVT::i32));
    };
    if (SDValue V = tryMatch32Funnel(N->getOperand(0), N->getOperand(1)))
      return V;
    if (SDValue V = tryMatch32Funnel(N->getOperand(1), N->getOperand(0)))
      return V;
  }
  return SDValue();
}

void IA64TargetLowering::ReplaceNodeResults(SDNode *N,
                                            SmallVectorImpl<SDValue> &Results,
                                            SelectionDAG &DAG) const {
  unsigned Opc = N->getOpcode();
  if ((Opc == ISD::ROTL || Opc == ISD::ROTR || Opc == ISD::FSHL ||
       Opc == ISD::FSHR) &&
      N->getValueType(0) == MVT::i32) {
    const bool IsFunnel = (Opc == ISD::FSHL || Opc == ISD::FSHR);
    auto *CN = dyn_cast<ConstantSDNode>(N->getOperand(IsFunnel ? 2 : 1));
    if (!CN)
      return;
    uint64_t Shift = CN->getZExtValue() & 31ULL;
    SDValue Hi32 = N->getOperand(0);
    SDValue Lo32 = IsFunnel ? N->getOperand(1) : Hi32;
    if (Shift == 0) {
      Results.push_back((Opc == ISD::ROTL || Opc == ISD::FSHL) ? Hi32 : Lo32);
      return;
    }
    SDLoc DL(N);
    uint64_t Count =
        (Opc == ISD::ROTL || Opc == ISD::FSHL) ? (32ULL - Shift) : Shift;
    // mix4.r packs Hi32{31:0} into bits [63:32] and Lo32{31:0} into [31:0],
    // ignoring arbitrary upper 32 bits; shrp then extracts the exact 32-bit
    // rotated/funnel-shifted word into bits [31:0].
    SDValue Hi64 = DAG.getNode(ISD::ANY_EXTEND, DL, MVT::i64, Hi32);
    SDValue Lo64 = (Hi32 == Lo32)
                       ? Hi64
                       : DAG.getNode(ISD::ANY_EXTEND, DL, MVT::i64, Lo32);
    SDValue Pair = DAG.getNode(IA64ISD::MIX4_R, DL, MVT::i64, Hi64, Lo64);
    SDValue Rot = DAG.getNode(IA64ISD::SHRP, DL, MVT::i64, Pair, Pair,
                              DAG.getTargetConstant(Count, DL, MVT::i64));
    Results.push_back(DAG.getNode(ISD::TRUNCATE, DL, MVT::i32, Rot));
    return;
  }
  if (Opc == ISD::BITCAST) {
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
