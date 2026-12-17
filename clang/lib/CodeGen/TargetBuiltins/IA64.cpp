//===------ IA64.cpp - Emit LLVM Code for IA-64 builtins ------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This contains code to emit IA-64 (Intel Itanium) Builtin calls as LLVM IR
// intrinsics and atomic operations.
//
//===----------------------------------------------------------------------===//

#include "CGBuiltin.h"
#include "clang/Basic/TargetBuiltins.h"
#include "llvm/IR/IntrinsicsIA64.h"

using namespace clang;
using namespace CodeGen;
using namespace llvm;

static std::optional<CodeGenFunction::MSVCIntrin>
translateIA64ToMsvcIntrin(unsigned BuiltinID) {
  using MSVCIntrin = CodeGenFunction::MSVCIntrin;
  switch (BuiltinID) {
  default:
    return std::nullopt;
  case clang::IA64::BI_ReadWriteBarrier:
  case clang::IA64::BI_ReadBarrier:
  case clang::IA64::BI_WriteBarrier:
    return MSVCIntrin::_ReadWriteBarrier;
  case clang::IA64::BI_BitScanForward:
  case clang::IA64::BI_BitScanForward64:
    return MSVCIntrin::_BitScanForward;
  case clang::IA64::BI_BitScanReverse:
  case clang::IA64::BI_BitScanReverse64:
    return MSVCIntrin::_BitScanReverse;
  case clang::IA64::BI_InterlockedAdd:
  case clang::IA64::BI_InterlockedAdd64:
    return MSVCIntrin::_InterlockedAdd;
  case clang::IA64::BI_InterlockedAdd_acq:
  case clang::IA64::BI_InterlockedAdd64_acq:
    return MSVCIntrin::_InterlockedAdd_acq;
  case clang::IA64::BI_InterlockedAdd_rel:
  case clang::IA64::BI_InterlockedAdd64_rel:
    return MSVCIntrin::_InterlockedAdd_rel;
  case clang::IA64::BI_InterlockedAnd64:
    return MSVCIntrin::_InterlockedAnd;
  case clang::IA64::BI_InterlockedAnd8_acq:
  case clang::IA64::BI_InterlockedAnd16_acq:
  case clang::IA64::BI_InterlockedAnd_acq:
  case clang::IA64::BI_InterlockedAnd64_acq:
    return MSVCIntrin::_InterlockedAnd_acq;
  case clang::IA64::BI_InterlockedAnd8_rel:
  case clang::IA64::BI_InterlockedAnd16_rel:
  case clang::IA64::BI_InterlockedAnd_rel:
  case clang::IA64::BI_InterlockedAnd64_rel:
    return MSVCIntrin::_InterlockedAnd_rel;
  case clang::IA64::BI_InterlockedOr64:
    return MSVCIntrin::_InterlockedOr;
  case clang::IA64::BI_InterlockedOr8_acq:
  case clang::IA64::BI_InterlockedOr16_acq:
  case clang::IA64::BI_InterlockedOr_acq:
  case clang::IA64::BI_InterlockedOr64_acq:
    return MSVCIntrin::_InterlockedOr_acq;
  case clang::IA64::BI_InterlockedOr8_rel:
  case clang::IA64::BI_InterlockedOr16_rel:
  case clang::IA64::BI_InterlockedOr_rel:
  case clang::IA64::BI_InterlockedOr64_rel:
    return MSVCIntrin::_InterlockedOr_rel;
  case clang::IA64::BI_InterlockedXor64:
    return MSVCIntrin::_InterlockedXor;
  case clang::IA64::BI_InterlockedXor8_acq:
  case clang::IA64::BI_InterlockedXor16_acq:
  case clang::IA64::BI_InterlockedXor_acq:
  case clang::IA64::BI_InterlockedXor64_acq:
    return MSVCIntrin::_InterlockedXor_acq;
  case clang::IA64::BI_InterlockedXor8_rel:
  case clang::IA64::BI_InterlockedXor16_rel:
  case clang::IA64::BI_InterlockedXor_rel:
  case clang::IA64::BI_InterlockedXor64_rel:
    return MSVCIntrin::_InterlockedXor_rel;
  case clang::IA64::BI_InterlockedExchange64:
    return MSVCIntrin::_InterlockedExchange;
  case clang::IA64::BI_InterlockedExchange_acq:
  case clang::IA64::BI_InterlockedExchange64_acq:
  case clang::IA64::BI_InterlockedExchangePointer_acq:
    return MSVCIntrin::_InterlockedExchange_acq;
  case clang::IA64::BI_InterlockedExchange_rel:
  case clang::IA64::BI_InterlockedExchange64_rel:
  case clang::IA64::BI_InterlockedExchangePointer_rel:
    return MSVCIntrin::_InterlockedExchange_rel;
  case clang::IA64::BI_InterlockedCompareExchange16_acq:
  case clang::IA64::BI_InterlockedCompareExchange_acq:
  case clang::IA64::BI_InterlockedCompareExchange64_acq:
  case clang::IA64::BI_InterlockedCompareExchangePointer_acq:
    return MSVCIntrin::_InterlockedCompareExchange_acq;
  case clang::IA64::BI_InterlockedCompareExchange16_rel:
  case clang::IA64::BI_InterlockedCompareExchange_rel:
  case clang::IA64::BI_InterlockedCompareExchange64_rel:
  case clang::IA64::BI_InterlockedCompareExchangePointer_rel:
    return MSVCIntrin::_InterlockedCompareExchange_rel;
  case clang::IA64::BI_InterlockedExchangeAdd64:
    return MSVCIntrin::_InterlockedExchangeAdd;
  case clang::IA64::BI_InterlockedExchangeAdd_acq:
  case clang::IA64::BI_InterlockedExchangeAdd64_acq:
    return MSVCIntrin::_InterlockedExchangeAdd_acq;
  case clang::IA64::BI_InterlockedExchangeAdd_rel:
  case clang::IA64::BI_InterlockedExchangeAdd64_rel:
    return MSVCIntrin::_InterlockedExchangeAdd_rel;
  case clang::IA64::BI_InterlockedExchangeSub64:
    return MSVCIntrin::_InterlockedExchangeSub;
  case clang::IA64::BI_InterlockedIncrement64:
    return MSVCIntrin::_InterlockedIncrement;
  case clang::IA64::BI_InterlockedIncrement16_acq:
  case clang::IA64::BI_InterlockedIncrement_acq:
  case clang::IA64::BI_InterlockedIncrement64_acq:
    return MSVCIntrin::_InterlockedIncrement_acq;
  case clang::IA64::BI_InterlockedIncrement16_rel:
  case clang::IA64::BI_InterlockedIncrement_rel:
  case clang::IA64::BI_InterlockedIncrement64_rel:
    return MSVCIntrin::_InterlockedIncrement_rel;
  case clang::IA64::BI_InterlockedDecrement64:
    return MSVCIntrin::_InterlockedDecrement;
  case clang::IA64::BI_InterlockedDecrement16_acq:
  case clang::IA64::BI_InterlockedDecrement_acq:
  case clang::IA64::BI_InterlockedDecrement64_acq:
    return MSVCIntrin::_InterlockedDecrement_acq;
  case clang::IA64::BI_InterlockedDecrement16_rel:
  case clang::IA64::BI_InterlockedDecrement_rel:
  case clang::IA64::BI_InterlockedDecrement64_rel:
    return MSVCIntrin::_InterlockedDecrement_rel;
  }
}

Value *CodeGenFunction::EmitIA64BuiltinExpr(unsigned BuiltinID,
                                            const CallExpr *E,
                                            ReturnValueSlot ReturnValue) {
  if (auto MsvcIntId = translateIA64ToMsvcIntrin(BuiltinID))
    return EmitMSVCBuiltinExpr(*MsvcIntId, E);

  auto EmitIntrinsic0 = [&](Intrinsic::ID ID) -> Value * {
    return Builder.CreateCall(CGM.getIntrinsic(ID));
  };
  auto EmitConstImm32 = [&](unsigned ArgIdx) -> Value * {
    llvm::APSInt Val = E->getArg(ArgIdx)->EvaluateKnownConstInt(getContext());
    return llvm::ConstantInt::get(Int32Ty, Val.getZExtValue());
  };
  auto EmitIntrinsicImm32 = [&](Intrinsic::ID ID) -> Value * {
    return Builder.CreateCall(CGM.getIntrinsic(ID), {EmitConstImm32(0)});
  };
  auto EmitPtrArg = [&](unsigned ArgIdx) -> Value * {
    Value *Arg = EmitScalarExpr(E->getArg(ArgIdx));
    if (Arg->getType()->isPointerTy())
      return Builder.CreateBitOrPointerCast(Arg, Int8PtrTy);
    if (Arg->getType() != Int64Ty)
      Arg = Builder.CreateZExtOrTrunc(Arg, Int64Ty);
    return Builder.CreateIntToPtr(Arg, Int8PtrTy);
  };
  auto EmitI64Arg = [&](unsigned ArgIdx) -> Value * {
    Value *Arg = EmitScalarExpr(E->getArg(ArgIdx));
    if (Arg->getType()->isPointerTy())
      return Builder.CreatePtrToInt(Arg, Int64Ty);
    if (Arg->getType() != Int64Ty)
      return Builder.CreateZExtOrTrunc(Arg, Int64Ty);
    return Arg;
  };
  auto EmitIntrinsic1I64Ret = [&](Intrinsic::ID ID) -> Value * {
    if (E->getNumArgs() < 1)
      return nullptr;
    Value *Res = Builder.CreateCall(CGM.getIntrinsic(ID), {EmitI64Arg(0)});
    llvm::Type *RetTy = ConvertType(E->getType());
    if (RetTy->isVoidTy())
      return Res;
    if (RetTy->isPointerTy())
      return Builder.CreateIntToPtr(Res, RetTy);
    if (Res->getType() != RetTy)
      return Builder.CreateZExtOrTrunc(Res, RetTy);
    return Res;
  };
  auto EmitIntrinsic1I64Void = [&](Intrinsic::ID ID) -> Value * {
    if (E->getNumArgs() < 1)
      return nullptr;
    return Builder.CreateCall(CGM.getIntrinsic(ID), {EmitI64Arg(0)});
  };
  auto EmitIntrinsic2I64Void = [&](Intrinsic::ID ID) -> Value * {
    if (E->getNumArgs() < 2)
      return nullptr;
    return Builder.CreateCall(CGM.getIntrinsic(ID),
                              {EmitI64Arg(0), EmitI64Arg(1)});
  };
  auto EmitIntrinsic2I64 = [&](Intrinsic::ID ID) -> Value * {
    Value *X = EmitScalarExpr(E->getArg(0));
    Value *Y = EmitScalarExpr(E->getArg(1));
    if (X->getType() != Int64Ty)
      X = Builder.CreateZExtOrTrunc(X, Int64Ty);
    if (Y->getType() != Int64Ty)
      Y = Builder.CreateZExtOrTrunc(Y, Int64Ty);
    Value *Res = Builder.CreateCall(CGM.getIntrinsic(ID), {X, Y});
    llvm::Type *RetTy = ConvertType(E->getType());
    if (Res->getType() != RetTy)
      Res = Builder.CreateZExtOrTrunc(Res, RetTy);
    return Res;
  };

  switch (BuiltinID) {
  default:
    return nullptr;

  case IA64::BI__getReg: {
    Value *Res = Builder.CreateCall(CGM.getIntrinsic(Intrinsic::ia64_getreg),
                                    {EmitConstImm32(0)});
    llvm::Type *RetTy = ConvertType(E->getType());
    if (Res->getType() != RetTy)
      Res = Builder.CreateZExtOrTrunc(Res, RetTy);
    return Res;
  }
  case IA64::BI__setReg: {
    Value *RegID = EmitConstImm32(0);
    Value *Val = EmitScalarExpr(E->getArg(1));
    if (Val->getType() != Int64Ty)
      Val = Builder.CreateZExtOrTrunc(Val, Int64Ty);
    return Builder.CreateCall(CGM.getIntrinsic(Intrinsic::ia64_setreg),
                              {RegID, Val});
  }
  case IA64::BINtCurrentTeb:
  case IA64::BI_rdteb:
  case IA64::BI_rdtebex: {
    Value *Teb = EmitIntrinsic0(Intrinsic::ia64_ntcurrentteb);
    llvm::Type *RetTy = ConvertType(E->getType());
    if (RetTy->isVoidTy())
      return Teb;
    if (RetTy->isPointerTy())
      return Builder.CreateBitOrPointerCast(Teb, RetTy);
    return Builder.CreatePtrToInt(Teb, RetTy);
  }
  case IA64::BI__builtin_ia64_bsp: {
    Value *Bsp = EmitIntrinsic0(Intrinsic::ia64_bsp);
    llvm::Type *RetTy = ConvertType(E->getType());
    return Builder.CreateBitOrPointerCast(Bsp, RetTy);
  }
  case IA64::BI__mf:
  case IA64::BI__builtin_ia64_mf:
    return EmitIntrinsic0(Intrinsic::ia64_mf);
  case IA64::BI__mfa:
  case IA64::BI__builtin_ia64_mfa:
    return EmitIntrinsic0(Intrinsic::ia64_mfa);
  case IA64::BI__synci:
  case IA64::BI__builtin_ia64_synci:
    return EmitIntrinsic0(Intrinsic::ia64_synci);
  case IA64::BI__isrlz:
  case IA64::BI__builtin_ia64_isrlz:
    return EmitIntrinsic0(Intrinsic::ia64_isrlz);
  case IA64::BI__dsrlz:
  case IA64::BI__builtin_ia64_dsrlz:
    return EmitIntrinsic0(Intrinsic::ia64_dsrlz);
  case IA64::BI__invalat:
  case IA64::BI__builtin_ia64_invala:
    return EmitIntrinsic0(Intrinsic::ia64_invala);
  case IA64::BI__fwb:
  case IA64::BI__builtin_ia64_fwb:
    return EmitIntrinsic0(Intrinsic::ia64_fwb);
  case IA64::BI__flushrs:
  case IA64::BI__builtin_ia64_flushrs:
    return EmitIntrinsic0(Intrinsic::ia64_flushrs);
  case IA64::BI__loadrs:
    return EmitIntrinsic0(Intrinsic::ia64_loadrs);
  case IA64::BI__copy_br:
    return Builder.CreateFence(llvm::AtomicOrdering::SequentiallyConsistent,
                               llvm::SyncScope::SingleThread);
  case IA64::BI__yield:
    return EmitIntrinsic0(Intrinsic::ia64_yield);

  case IA64::BI__fc:
  case IA64::BI__builtin_ia64_fc:
    if (E->getNumArgs() < 1)
      return nullptr;
    return Builder.CreateCall(CGM.getIntrinsic(Intrinsic::ia64_fc),
                              {EmitPtrArg(0)});
  case IA64::BI__fci:
    if (E->getNumArgs() < 1)
      return nullptr;
    return Builder.CreateCall(CGM.getIntrinsic(Intrinsic::ia64_fci),
                              {EmitPtrArg(0)});

  case IA64::BI_ReleaseSpinLock: {
    if (E->getNumArgs() < 1)
      return nullptr;
    Value *Ptr = EmitPtrArg(0);
    llvm::StoreInst *SI = Builder.CreateAlignedStore(
        llvm::ConstantInt::get(Int64Ty, 0), Ptr, CharUnits::fromQuantity(8));
    SI->setAtomic(llvm::AtomicOrdering::Release);
    return SI;
  }

  case IA64::BI__thash:
    return EmitIntrinsic1I64Ret(Intrinsic::ia64_thash);
  case IA64::BI__ttag:
    return EmitIntrinsic1I64Ret(Intrinsic::ia64_ttag);
  case IA64::BI__tpa:
    return EmitIntrinsic1I64Ret(Intrinsic::ia64_tpa);
  case IA64::BI__tak:
    return EmitIntrinsic1I64Ret(Intrinsic::ia64_tak);
  case IA64::BI__ptce:
    return EmitIntrinsic1I64Void(Intrinsic::ia64_ptce);
  case IA64::BI__ptcl:
    return EmitIntrinsic2I64Void(Intrinsic::ia64_ptcl);
  case IA64::BI__ptcg:
    return EmitIntrinsic2I64Void(Intrinsic::ia64_ptcg);
  case IA64::BI__ptcga:
    return EmitIntrinsic2I64Void(Intrinsic::ia64_ptcga);
  case IA64::BI__ptri:
    return EmitIntrinsic2I64Void(Intrinsic::ia64_ptri);
  case IA64::BI__ptrd:
    return EmitIntrinsic2I64Void(Intrinsic::ia64_ptrd);
  case IA64::BI__itcd:
    return EmitIntrinsic1I64Void(Intrinsic::ia64_itcd);
  case IA64::BI__itci:
    return EmitIntrinsic1I64Void(Intrinsic::ia64_itci);
  case IA64::BI__itrd:
    return EmitIntrinsic2I64Void(Intrinsic::ia64_itrd);
  case IA64::BI__itri:
    return EmitIntrinsic2I64Void(Intrinsic::ia64_itri);

  case IA64::BI_mul128:
  case IA64::BI_umul128: {
    bool IsSigned = (BuiltinID == IA64::BI_mul128);
    llvm::Type *ResType = ConvertType(E->getType());
    llvm::Type *Int128Ty = llvm::IntegerType::get(getLLVMContext(), 128);
    Value *LHS = Builder.CreateIntCast(EmitScalarExpr(E->getArg(0)), Int128Ty,
                                       IsSigned);
    Value *RHS = Builder.CreateIntCast(EmitScalarExpr(E->getArg(1)), Int128Ty,
                                       IsSigned);
    Value *MulResult = IsSigned ? Builder.CreateNSWMul(LHS, RHS)
                                : Builder.CreateNUWMul(LHS, RHS);
    Value *HigherBits = IsSigned ? Builder.CreateAShr(MulResult, 64)
                                 : Builder.CreateLShr(MulResult, 64);
    HigherBits = Builder.CreateIntCast(HigherBits, ResType, IsSigned);
    Address HighBitsAddress = EmitPointerWithAlignment(E->getArg(2));
    Builder.CreateStore(HigherBits, HighBitsAddress);
    return Builder.CreateIntCast(MulResult, ResType, IsSigned);
  }

  case IA64::BI_InterlockedCompare64Exchange128:
  case IA64::BI_InterlockedCompare64Exchange128_acq:
  case IA64::BI_InterlockedCompare64Exchange128_rel: {
    Value *Dest = EmitPtrArg(0);
    Value *ExchHi = EmitI64Arg(1);
    Value *ExchLo = EmitI64Arg(2);
    Value *Cmp = EmitI64Arg(3);
    bool FullBarrier =
        (BuiltinID == IA64::BI_InterlockedCompare64Exchange128);
    Intrinsic::ID ID =
        (BuiltinID == IA64::BI_InterlockedCompare64Exchange128_rel)
            ? Intrinsic::ia64_cmp8xchg16_rel
            : Intrinsic::ia64_cmp8xchg16_acq;
    if (FullBarrier)
      EmitIntrinsic0(Intrinsic::ia64_mf);
    Value *Res =
        Builder.CreateCall(CGM.getIntrinsic(ID), {Dest, ExchHi, ExchLo, Cmp});
    if (FullBarrier)
      EmitIntrinsic0(Intrinsic::ia64_mf);
    llvm::Type *RetTy = ConvertType(E->getType());
    if (Res->getType() != RetTy)
      Res = Builder.CreateZExtOrTrunc(Res, RetTy);
    return Res;
  }

  case IA64::BI__lfetch:
  case IA64::BI__lfetchfault:
  case IA64::BI__lfetch_excl:
  case IA64::BI__lfetchfault_excl: {
    // VS 2010 <intrin.h>: void __lfetch*(int Level, volatile void const *Addr)
    // llvm.ia64.lfetch signature: void(ptr Addr, i32 imm Hint)
    //   Hint bits [1:0] = locality (0..3), bit 2 = .excl, bit 3 = .fault.
    if (E->getNumArgs() < 2)
      return nullptr;
    llvm::APSInt Val = E->getArg(0)->EvaluateKnownConstInt(getContext());
    uint64_t Hint = Val.getZExtValue() & 0x3ULL;
    if (BuiltinID == IA64::BI__lfetch_excl ||
        BuiltinID == IA64::BI__lfetchfault_excl)
      Hint |= 0x4ULL;
    if (BuiltinID == IA64::BI__lfetchfault ||
        BuiltinID == IA64::BI__lfetchfault_excl)
      Hint |= 0x8ULL;
    Value *HintVal = llvm::ConstantInt::get(Int32Ty, Hint);
    Value *Addr = EmitPtrArg(1);
    return Builder.CreateCall(CGM.getIntrinsic(Intrinsic::ia64_lfetch),
                              {Addr, HintVal});
  }

  case IA64::BI__break:
    return EmitIntrinsicImm32(Intrinsic::ia64_break);
  case IA64::BI__rsm:
    return EmitIntrinsicImm32(Intrinsic::ia64_rsm);
  case IA64::BI__ssm:
    return EmitIntrinsicImm32(Intrinsic::ia64_ssm);
  case IA64::BI__rum:
    return EmitIntrinsicImm32(Intrinsic::ia64_rum);
  case IA64::BI__sum:
    return EmitIntrinsicImm32(Intrinsic::ia64_sum);

  case IA64::BI__UMULH:
  case IA64::BI__umulh:
  case IA64::BI__builtin_ia64_umulh:
    return EmitIntrinsic2I64(Intrinsic::ia64_umulh);

  case IA64::BI__MULH:
  case IA64::BI__mulh:
  case IA64::BI__builtin_ia64_mulh:
    return EmitIntrinsic2I64(Intrinsic::ia64_mulh);

  case IA64::BI__builtin_ia64_popcnt:
  case IA64::BI__m64_popcnt: {
    if (E->getNumArgs() < 1)
      return nullptr;
    const Expr *Arg0 = E->getArg(0);
    Value *In64 = nullptr;
    if (hasAggregateEvaluationKind(Arg0->getType())) {
      // VS 2010 __m64 is a 64-bit union aggregate; handle mismatched sizes
      // safely when IgnoreSignature permits custom declarations.
      uint64_t ArgSizeBytes =
          getContext().getTypeSizeInChars(Arg0->getType()).getQuantity();
      Address Tmp = CreateMemTemp(Arg0->getType(), "m64.tmp");
      EmitAggExpr(Arg0, AggValueSlot::forAddr(
                            Tmp, Arg0->getType().getQualifiers(),
                            AggValueSlot::IsDestructed,
                            AggValueSlot::DoesNotNeedGCBarriers,
                            AggValueSlot::IsNotAliased,
                            AggValueSlot::DoesNotOverlap));
      if (ArgSizeBytes == 8) {
        In64 = Builder.CreateLoad(Tmp.withElementType(Int64Ty));
      } else {
        Address Buf = CreateTempAlloca(Int64Ty, CharUnits::fromQuantity(8),
                                       "m64.buf");
        Builder.CreateStore(llvm::ConstantInt::get(Int64Ty, 0), Buf);
        if (ArgSizeBytes > 0)
          Builder.CreateMemCpy(Buf, Tmp, std::min<uint64_t>(ArgSizeBytes, 8));
        In64 = Builder.CreateLoad(Buf);
      }
    } else {
      In64 = EmitScalarExpr(Arg0);
      if (In64->getType()->isVectorTy())
        In64 = Builder.CreateBitCast(In64, Int64Ty);
      else if (In64->getType() != Int64Ty)
        In64 = Builder.CreateZExtOrTrunc(In64, Int64Ty);
    }

    Value *Res =
        Builder.CreateCall(CGM.getIntrinsic(Intrinsic::ia64_popcnt), {In64});

    if (getEvaluationKind(E->getType()) == TEK_Aggregate) {
      Address Dst = ReturnValue.isNull()
                        ? Address(CreateMemTemp(E->getType(), "m64.ret"))
                        : ReturnValue.getAddress();
      uint64_t RetSizeBytes =
          getContext().getTypeSizeInChars(E->getType()).getQuantity();
      if (RetSizeBytes == 8) {
        Builder.CreateStore(Res, Dst.withElementType(Int64Ty));
      } else {
        Address Buf = CreateTempAlloca(Int64Ty, CharUnits::fromQuantity(8),
                                       "m64.ret");
        Builder.CreateStore(Res, Buf);
        if (RetSizeBytes > 0)
          Builder.CreateMemCpy(Dst, Buf, std::min<uint64_t>(RetSizeBytes, 8));
      }
      return Dst.emitRawPointer(*this);
    }
    llvm::Type *RetTy = ConvertType(E->getType());
    if (RetTy->isVoidTy())
      return Res;
    if (RetTy->isVectorTy())
      return Builder.CreateBitCast(Res, RetTy);
    if (Res->getType() != RetTy)
      return Builder.CreateZExtOrTrunc(Res, RetTy);
    return Res;
  }

  case IA64::BI__builtin_ia64_fetchadd4_acq:
  case IA64::BI__builtin_ia64_fetchadd4_rel: {
    Intrinsic::ID ID = (BuiltinID == IA64::BI__builtin_ia64_fetchadd4_acq)
                           ? Intrinsic::ia64_fetchadd4_acq
                           : Intrinsic::ia64_fetchadd4_rel;
    Value *Ptr = EmitPtrArg(0);
    Value *Imm = EmitConstImm32(1);
    return Builder.CreateCall(CGM.getIntrinsic(ID), {Ptr, Imm});
  }
  case IA64::BI__builtin_ia64_fetchadd8_acq:
  case IA64::BI__builtin_ia64_fetchadd8_rel: {
    Intrinsic::ID ID = (BuiltinID == IA64::BI__builtin_ia64_fetchadd8_acq)
                           ? Intrinsic::ia64_fetchadd8_acq
                           : Intrinsic::ia64_fetchadd8_rel;
    Value *Ptr = EmitPtrArg(0);
    llvm::APSInt Val = E->getArg(1)->EvaluateKnownConstInt(getContext());
    Value *Imm = llvm::ConstantInt::get(Int64Ty, Val.getSExtValue(), true);
    return Builder.CreateCall(CGM.getIntrinsic(ID), {Ptr, Imm});
  }
  }
}
