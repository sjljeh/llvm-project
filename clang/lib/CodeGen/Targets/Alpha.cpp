//===- Alpha.cpp ----------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "ABIInfoImpl.h"
#include "TargetInfo.h"

using namespace clang;
using namespace clang::CodeGen;

//===----------------------------------------------------------------------===//
// Alpha ABI Implementation (OSF/ELF and Windows NT)
//===----------------------------------------------------------------------===//

namespace {
class AlphaABIInfo : public DefaultABIInfo {
  bool IsWindows;
  ABIArgInfo extendType(QualType Ty) const;

public:
  AlphaABIInfo(CodeGenTypes &CGT)
      : DefaultABIInfo(CGT),
        IsWindows(CGT.getTarget().getTriple().isOSWindows()) {}

  ABIArgInfo classifyReturnType(QualType RetTy) const;
  ABIArgInfo classifyArgumentType(QualType Ty) const;

  void computeInfo(CGFunctionInfo &FI) const override {
    if (!getCXXABI().classifyReturnType(FI))
      FI.getReturnInfo() = classifyReturnType(FI.getReturnType());
    for (auto &I : FI.arguments())
      I.info = classifyArgumentType(I.type);
  }

  RValue EmitVAArg(CodeGenFunction &CGF, Address VAListAddr, QualType Ty,
                   AggValueSlot Slot) const override;
};

class AlphaTargetCodeGenInfo : public TargetCodeGenInfo {
public:
  AlphaTargetCodeGenInfo(CodeGenTypes &CGT)
      : TargetCodeGenInfo(std::make_unique<AlphaABIInfo>(CGT)) {}

  int getDwarfEHStackPointer(CodeGen::CodeGenModule &M) const override {
    return 30;
  }

  bool extendPointerWithSExt() const override { return true; }
};

class WindowsAlphaTargetCodeGenInfo : public AlphaTargetCodeGenInfo {
public:
  WindowsAlphaTargetCodeGenInfo(CodeGenTypes &CGT)
      : AlphaTargetCodeGenInfo(CGT) {}

  void setTargetAttributes(const Decl *D, llvm::GlobalValue *GV,
                           CodeGen::CodeGenModule &CGM) const override {
    AlphaTargetCodeGenInfo::setTargetAttributes(D, GV, CGM);
    if (GV->isDeclaration())
      return;
    addStackProbeTargetAttributes(D, GV, CGM);
  }

  void getDependentLibraryOption(llvm::StringRef Lib,
                                 llvm::SmallString<24> &Opt) const override {
    Opt = "/DEFAULTLIB:";
    Opt += qualifyWindowsLibrary(Lib);
  }

  void getDetectMismatchOption(llvm::StringRef Name, llvm::StringRef Value,
                               llvm::SmallString<32> &Opt) const override {
    Opt = "/FAILIFMISMATCH:\"" + Name.str() + "=" + Value.str() + "\"";
  }
};
} // end anonymous namespace

ABIArgInfo AlphaABIInfo::extendType(QualType Ty) const {
  uint64_t TySize = getContext().getTypeSize(Ty);
  // Both Alpha OSF/ELF and Windows NT Alpha ABIs mandate that 32-bit integers
  // (signed and unsigned) be canonically sign-extended to 64 bits.
  if (TySize == 32 && Ty->isIntegralOrEnumerationType())
    return ABIArgInfo::getSignExtend(Ty);
  if (isPromotableIntegerTypeForABI(Ty))
    return ABIArgInfo::getExtend(Ty);
  return ABIArgInfo::getDirect();
}

ABIArgInfo AlphaABIInfo::classifyReturnType(QualType RetTy) const {
  if (RetTy->isVoidType())
    return ABIArgInfo::getIgnore();

  uint64_t Size = getContext().getTypeSize(RetTy);

  if (const auto *CT = RetTy->getAs<ComplexType>()) {
    QualType ElemTy = CT->getElementType();
    if (ElemTy->isRealFloatingType() && getContext().getTypeSize(ElemTy) <= 64)
      return ABIArgInfo::getDirect();
    if (ElemTy->isIntegerType() && Size <= 128)
      return ABIArgInfo::getDirect();
    return getNaturalAlignIndirect(RetTy,
                                   getDataLayout().getAllocaAddrSpace());
  }

  if (isAggregateTypeForABI(RetTy)) {
    if (Size == 0)
      return ABIArgInfo::getIgnore();

    // Alpha OSF/ELF returns all aggregates (except _Complex) indirectly via
    // hidden sret pointer in $16.
    if (!IsWindows)
      return getNaturalAlignIndirect(RetTy,
                                     getDataLayout().getAllocaAddrSpace());

    // Windows Alpha64 returns single-float or single-double POD structs in
    // $f0, and other <= 8-byte POD aggregates in $0.
    if (const Type *SingleTy = isSingleElementStruct(RetTy, getContext())) {
      if (SingleTy->isRealFloatingType() &&
          getContext().getTypeSize(SingleTy) <= 64) {
        llvm::Type *FPTy = getContext().getTypeSize(SingleTy) == 32
                               ? llvm::Type::getFloatTy(getVMContext())
                               : llvm::Type::getDoubleTy(getVMContext());
        return ABIArgInfo::getDirect(FPTy);
      }
    }

    if (Size <= 64) {
      unsigned CoerceBits =
          Size <= 8 ? 8 : Size <= 16 ? 16 : Size <= 32 ? 32 : 64;
      return ABIArgInfo::getDirect(
          llvm::IntegerType::get(getVMContext(), CoerceBits));
    }

    return getNaturalAlignIndirect(RetTy,
                                   getDataLayout().getAllocaAddrSpace());
  }

  // Treat an enum type as its underlying type.
  if (const auto *ED = RetTy->getAsEnumDecl())
    RetTy = ED->getIntegerType();

  if (const auto *EIT = RetTy->getAs<BitIntType>())
    if (EIT->getNumBits() >
        getContext().getTypeSize(getContext().getTargetInfo().hasInt128Type()
                                     ? getContext().Int128Ty
                                     : getContext().LongLongTy))
      return getNaturalAlignIndirect(RetTy,
                                     getDataLayout().getAllocaAddrSpace());

  return extendType(RetTy);
}

ABIArgInfo AlphaABIInfo::classifyArgumentType(QualType Ty) const {
  Ty = useFirstFieldIfTransparentUnion(Ty);

  if (const auto *CT = Ty->getAs<ComplexType>()) {
    QualType ElemTy = CT->getElementType();
    if (ElemTy->isRealFloatingType() && getContext().getTypeSize(ElemTy) <= 64)
      return ABIArgInfo::getDirect();
  }

  if (isAggregateTypeForABI(Ty)) {
    uint64_t Size = getContext().getTypeSize(Ty);
    if (Size == 0)
      return ABIArgInfo::getIgnore();

    // Records with non-trivial destructors or copy constructors are passed
    // indirectly according to the C++ ABI.
    if (CGCXXABI::RecordArgABI RAA = getRecordArgABI(Ty, getCXXABI()))
      return getNaturalAlignIndirect(Ty, getDataLayout().getAllocaAddrSpace(),
                                     RAA == CGCXXABI::RAA_DirectInMemory);

    // By-value aggregates are passed in 64-bit integer register slots
    // ($16-$21) and 8-byte stack slots.
    llvm::IntegerType *I64 = llvm::Type::getInt64Ty(getVMContext());
    if (Size <= 64)
      return ABIArgInfo::getDirect(I64);

    uint64_t NumSlots = llvm::alignTo(Size, 64) / 64;
    llvm::Type *CoerceTy = llvm::ArrayType::get(I64, NumSlots);
    return ABIArgInfo::getDirect(CoerceTy, /*Offset=*/0, /*Padding=*/nullptr,
                                 /*CanBeFlattened=*/false);
  }

  // Treat an enum type as its underlying type.
  if (const auto *ED = Ty->getAsEnumDecl())
    Ty = ED->getIntegerType();

  ASTContext &Context = getContext();
  if (const auto *EIT = Ty->getAs<BitIntType>())
    if (EIT->getNumBits() >
        Context.getTypeSize(Context.getTargetInfo().hasInt128Type()
                                ? Context.Int128Ty
                                : Context.LongLongTy))
      return getNaturalAlignIndirect(Ty, getDataLayout().getAllocaAddrSpace());

  return extendType(Ty);
}

RValue AlphaABIInfo::EmitVAArg(CodeGenFunction &CGF, Address VAListAddr,
                               QualType Ty, AggValueSlot Slot) const {
  // Alpha va_list on both ELF and Windows NT is:
  //   struct __va_list_tag {
  //     char *__base;   // pointer to integer register save area ($16-$21)
  //     int __offset;   // byte offset (multiple of 8); < 48 => in registers
  //   };
  // Floating-point registers ($f16-$f21) are saved 48 bytes below __base.
  CGBuilderTy &Builder = CGF.Builder;

  Address BaseAddr = Builder.CreateStructGEP(VAListAddr, 0, "va.base_addr");
  Address OffsetAddr = Builder.CreateStructGEP(VAListAddr, 1, "va.offset_addr");

  llvm::Value *BasePtr = Builder.CreateLoad(BaseAddr, "va.base");
  llvm::Value *Offset = Builder.CreateLoad(OffsetAddr, "va.offset");

  bool IsIndirect =
      isAggregateTypeForABI(Ty) &&
      getRecordArgABI(Ty, getCXXABI()) != CGCXXABI::RAA_Default;

  auto TypeInfo = getContext().getTypeInfoInChars(Ty);
  uint64_t SlotStep =
      IsIndirect ? 8
                 : std::max<uint64_t>(
                       8, llvm::alignTo(TypeInfo.Width.getQuantity(), 8));

  llvm::Value *NextOffset =
      Builder.CreateAdd(Offset, Builder.getInt32(SlotStep), "va.next_offset");
  Builder.CreateStore(NextOffset, OffsetAddr);

  llvm::Value *IntPtr =
      Builder.CreateGEP(CGF.Int8Ty, BasePtr, Offset, "va.int_ptr");
  llvm::Value *DataPtr = IntPtr;

  // Real floating-point scalars up to 64 bits (float, double) passed in the
  // first 6 argument slots ($f16-$f21) reside 48 bytes below __base, saved
  // with `stt` (64-bit T-floating double format).
  if (!IsIndirect && Ty->isRealFloatingType() &&
      getContext().getTypeSize(Ty) <= 64) {
    llvm::Value *InFPRegs =
        Builder.CreateICmpULT(Offset, Builder.getInt32(48), "va.in_fp_regs");
    if (getContext().getTypeSize(Ty) == 32) {
      llvm::BasicBlock *FPRegBB = CGF.createBasicBlock("vaarg.fp_reg");
      llvm::BasicBlock *StackBB = CGF.createBasicBlock("vaarg.stack");
      llvm::BasicBlock *ContBB = CGF.createBasicBlock("vaarg.end");
      Builder.CreateCondBr(InFPRegs, FPRegBB, StackBB);

      CGF.EmitBlock(FPRegBB);
      llvm::Value *FPPtr = Builder.CreateGEP(
          CGF.Int8Ty, IntPtr, Builder.getInt32(-48), "va.fp_ptr");
      Address FPAddr(FPPtr, CGF.DoubleTy, CharUnits::fromQuantity(8));
      llvm::Value *AsDouble = Builder.CreateLoad(FPAddr, "va.fp_double");
      llvm::Value *TruncFloat =
          Builder.CreateFPTrunc(AsDouble, CGF.FloatTy, "va.fp_float");
      Builder.CreateBr(ContBB);

      CGF.EmitBlock(StackBB);
      Address StackAddr(IntPtr, CGF.FloatTy, CharUnits::fromQuantity(4));
      llvm::Value *StackFloat = Builder.CreateLoad(StackAddr, "va.stack_float");
      Builder.CreateBr(ContBB);

      CGF.EmitBlock(ContBB);
      llvm::PHINode *Res = Builder.CreatePHI(CGF.FloatTy, 2, "va.float");
      Res->addIncoming(TruncFloat, FPRegBB);
      Res->addIncoming(StackFloat, StackBB);
      return RValue::get(Res);
    }

    llvm::Value *FPPtr = Builder.CreateGEP(
        CGF.Int8Ty, IntPtr, Builder.getInt32(-48), "va.fp_ptr");
    DataPtr = Builder.CreateSelect(InFPRegs, FPPtr, IntPtr, "va.ptr");
  }

  CharUnits SlotAlign = CharUnits::fromQuantity(8);
  if (IsIndirect) {
    Address PtrSlot(DataPtr, CGF.Int8PtrTy, SlotAlign);
    llvm::Value *ObjPtr = Builder.CreateLoad(PtrSlot, "va.indirect");
    Address ValAddr(ObjPtr, CGF.ConvertTypeForMem(Ty), TypeInfo.Align);
    return CGF.EmitLoadOfAnyValue(CGF.MakeAddrLValue(ValAddr, Ty), Slot);
  }

  Address ValAddr(DataPtr, CGF.ConvertTypeForMem(Ty),
                  std::min(SlotAlign, TypeInfo.Align));
  return CGF.EmitLoadOfAnyValue(CGF.MakeAddrLValue(ValAddr, Ty), Slot);
}

std::unique_ptr<TargetCodeGenInfo>
CodeGen::createAlphaTargetCodeGenInfo(CodeGenModule &CGM) {
  return std::make_unique<AlphaTargetCodeGenInfo>(CGM.getTypes());
}

std::unique_ptr<TargetCodeGenInfo>
CodeGen::createWindowsAlphaTargetCodeGenInfo(CodeGenModule &CGM) {
  return std::make_unique<WindowsAlphaTargetCodeGenInfo>(CGM.getTypes());
}
