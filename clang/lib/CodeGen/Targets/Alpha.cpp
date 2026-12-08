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
  ABIArgInfo extendType(QualType Ty) const;

public:
  AlphaABIInfo(CodeGenTypes &CGT) : DefaultABIInfo(CGT) {}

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

    // Aggregates up to 8 bytes (e.g. LARGE_INTEGER, FILETIME, POINT) are
    // returned directly in integer register $0.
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
  if (isAggregateTypeForABI(Ty)) {
    bool IsIndirect =
        getRecordArgABI(Ty, getCXXABI()) != CGCXXABI::RAA_Default;
    auto TypeInfo = getContext().getTypeInfoInChars(Ty);
    return emitVoidPtrVAArg(CGF, VAListAddr, Ty, IsIndirect, TypeInfo,
                            CharUnits::fromQuantity(8),
                            /*AllowHigherAlign=*/false, Slot);
  }

  return CGF.EmitLoadOfAnyValue(
      CGF.MakeAddrLValue(
          EmitVAArgInstr(CGF, VAListAddr, Ty, ABIArgInfo::getDirect()), Ty),
      Slot);
}

std::unique_ptr<TargetCodeGenInfo>
CodeGen::createAlphaTargetCodeGenInfo(CodeGenModule &CGM) {
  return std::make_unique<AlphaTargetCodeGenInfo>(CGM.getTypes());
}

std::unique_ptr<TargetCodeGenInfo>
CodeGen::createWindowsAlphaTargetCodeGenInfo(CodeGenModule &CGM) {
  return std::make_unique<WindowsAlphaTargetCodeGenInfo>(CGM.getTypes());
}
