//===- IA64.cpp -----------------------------------------------------------===//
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
// IA-64 (Intel Itanium) ABI Implementation (Linux ELF64 & Windows PE/COFF)
//===----------------------------------------------------------------------===//

namespace {
class IA64ABIInfo : public ABIInfo {
public:
  IA64ABIInfo(CodeGenTypes &CGT) : ABIInfo(CGT) {}

  bool isHomogeneousAggregateBaseType(QualType Ty) const override;
  bool isHomogeneousAggregateSmallEnough(const Type *Base,
                                         uint64_t Members) const override;

  ABIArgInfo classifyReturnType(QualType RetTy) const;
  ABIArgInfo classifyArgumentType(QualType Ty, bool IsNamedArg) const;

  void computeInfo(CGFunctionInfo &FI) const override;

  RValue EmitVAArg(CodeGenFunction &CGF, Address VAListAddr, QualType Ty,
                   AggValueSlot Slot) const override;
};

class IA64TargetCodeGenInfo : public TargetCodeGenInfo {
public:
  IA64TargetCodeGenInfo(CodeGenTypes &CGT)
      : TargetCodeGenInfo(std::make_unique<IA64ABIInfo>(CGT)) {}

  int getDwarfEHStackPointer(CodeGen::CodeGenModule &M) const override {
    return 12;
  }

  bool doesReturnSlotInterfereWithArgs() const override { return false; }
};

class WindowsIA64TargetCodeGenInfo : public IA64TargetCodeGenInfo {
public:
  WindowsIA64TargetCodeGenInfo(CodeGenTypes &CGT)
      : IA64TargetCodeGenInfo(CGT) {}

  void setTargetAttributes(const Decl *D, llvm::GlobalValue *GV,
                           CodeGen::CodeGenModule &CGM) const override {
    IA64TargetCodeGenInfo::setTargetAttributes(D, GV, CGM);
    if (GV->isDeclaration())
      return;
    addStackProbeTargetAttributes(D, GV, CGM);
    // Windows IA-64 has an 8 KB (8192-byte) page size; default stack probing
    // uses 8192 bytes unless overridden explicitly via /Gs or
    // -mstack-probe-size.
    if (auto *Fn = dyn_cast_or_null<llvm::Function>(GV)) {
      if (!Fn->hasFnAttribute("stack-probe-size"))
        Fn->addFnAttr("stack-probe-size", "8192");
    }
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

bool IA64ABIInfo::isHomogeneousAggregateBaseType(QualType Ty) const {
  // Intel Itanium SCRA psABI: HFAs consist of float, double, or long double
  // (__float80 on ELF, IEEE double on Windows). __float128 is not an HFA base.
  if (const BuiltinType *BT = Ty->getAs<BuiltinType>()) {
    switch (BT->getKind()) {
    case BuiltinType::Float:
    case BuiltinType::Double:
    case BuiltinType::LongDouble:
      return true;
    default:
      return false;
    }
  }
  return false;
}

bool IA64ABIInfo::isHomogeneousAggregateSmallEnough(const Type *Base,
                                                    uint64_t Members) const {
  // IA-64 passes and returns HFAs of up to 8 elements in f8..f15.
  return Members <= 8;
}

void IA64ABIInfo::computeInfo(CGFunctionInfo &FI) const {
  if (!getCXXABI().classifyReturnType(FI))
    FI.getReturnInfo() = classifyReturnType(FI.getReturnType());

  bool IsVariadic = FI.isVariadic();
  unsigned NumRequired = FI.getNumRequiredArgs();
  unsigned ArgIdx = 0;
  for (auto &I : FI.arguments()) {
    bool IsNamedArg = !IsVariadic || ArgIdx < NumRequired;
    I.info = classifyArgumentType(I.type, IsNamedArg);
    ++ArgIdx;
  }
}

ABIArgInfo IA64ABIInfo::classifyReturnType(QualType RetTy) const {
  if (RetTy->isVoidType())
    return ABIArgInfo::getIgnore();

  uint64_t Size = getContext().getTypeSize(RetTy);

  if (const auto *CT = RetTy->getAs<ComplexType>()) {
    QualType ElemTy = CT->getElementType();
    if (isHomogeneousAggregateBaseType(ElemTy))
      return ABIArgInfo::getDirect(
          llvm::ArrayType::get(CGT.ConvertType(ElemTy), 2));
    if (Size <= 64) {
      unsigned CoerceBits =
          Size <= 8 ? 8 : Size <= 16 ? 16 : Size <= 32 ? 32 : 64;
      return ABIArgInfo::getDirect(
          llvm::IntegerType::get(getVMContext(), CoerceBits));
    }
    if (Size <= 256) {
      llvm::IntegerType *I64 = llvm::Type::getInt64Ty(getVMContext());
      uint64_t NumSlots = llvm::alignTo(Size, 64) / 64;
      return ABIArgInfo::getDirect(llvm::ArrayType::get(I64, NumSlots),
                                   /*Offset=*/0, /*Padding=*/nullptr,
                                   /*CanBeFlattened=*/false);
    }
    return getNaturalAlignIndirect(RetTy, getDataLayout().getAllocaAddrSpace(),
                                   /*ByVal=*/false);
  }

  if (isAggregateTypeForABI(RetTy)) {
    if (Size == 0 ||
        (!getContext().getLangOpts().CPlusPlus &&
         isEmptyRecord(getContext(), RetTy, true)))
      return ABIArgInfo::getIgnore();

    // Up to 8-element HFAs are returned directly in f8..f15.
    const Type *Base = nullptr;
    uint64_t Members = 0;
    if (isHomogeneousAggregate(RetTy, Base, Members))
      return ABIArgInfo::getDirect(
          llvm::ArrayType::get(CGT.ConvertType(QualType(Base, 0)), Members));

    // Non-HFA aggregates up to 32 bytes are returned directly in r8..r11.
    if (Size <= 256) {
      if (Size <= 64) {
        unsigned CoerceBits =
            Size <= 8 ? 8 : Size <= 16 ? 16 : Size <= 32 ? 32 : 64;
        return ABIArgInfo::getDirect(
            llvm::IntegerType::get(getVMContext(), CoerceBits));
      }
      llvm::IntegerType *I64 = llvm::Type::getInt64Ty(getVMContext());
      uint64_t NumSlots = llvm::alignTo(Size, 64) / 64;
      return ABIArgInfo::getDirect(llvm::ArrayType::get(I64, NumSlots),
                                   /*Offset=*/0, /*Padding=*/nullptr,
                                   /*CanBeFlattened=*/false);
    }

    // Aggregates > 32 bytes (and HFAs > 8 elements) use hidden sret in r8.
    return getNaturalAlignIndirect(RetTy, getDataLayout().getAllocaAddrSpace(),
                                   /*ByVal=*/false);
  }

  // Treat an enum type as its underlying type.
  if (const auto *ED = RetTy->getAsEnumDecl())
    RetTy = ED->getIntegerType();

  if (const auto *EIT = RetTy->getAs<BitIntType>())
    if (EIT->getNumBits() > 128)
      return getNaturalAlignIndirect(RetTy,
                                     getDataLayout().getAllocaAddrSpace(),
                                     /*ByVal=*/false);

  return isPromotableIntegerTypeForABI(RetTy) ? ABIArgInfo::getExtend(RetTy)
                                             : ABIArgInfo::getDirect();
}

ABIArgInfo IA64ABIInfo::classifyArgumentType(QualType Ty,
                                             bool IsNamedArg) const {
  Ty = useFirstFieldIfTransparentUnion(Ty);

  if (const auto *CT = Ty->getAs<ComplexType>()) {
    QualType ElemTy = CT->getElementType();
    if (IsNamedArg && isHomogeneousAggregateBaseType(ElemTy)) {
      unsigned Align =
          getContext().getTypeAlignInChars(Ty).getQuantity() >= 16 ? 16 : 0;
      return ABIArgInfo::getDirect(
          llvm::ArrayType::get(CGT.ConvertType(ElemTy), 2), /*Offset=*/0,
          /*Padding=*/nullptr, /*CanBeFlattened=*/false, Align);
    }
    // Variadic _Complex and integer/_Float128 _Complex pack into integer slots.
    uint64_t Size = getContext().getTypeSize(Ty);
    CharUnits Align = getContext().getTypeAlignInChars(Ty);
    bool NeedsEvenSlotAlign = Align >= CharUnits::fromQuantity(16);
    if (Size > 512 || (NeedsEvenSlotAlign && Size > 128))
      return getNaturalAlignIndirect(Ty, getDataLayout().getAllocaAddrSpace(),
                                     /*ByVal=*/true);
    if (NeedsEvenSlotAlign)
      return ABIArgInfo::getDirect(llvm::Type::getInt128Ty(getVMContext()));
    llvm::IntegerType *I64 = llvm::Type::getInt64Ty(getVMContext());
    if (Size <= 64)
      return ABIArgInfo::getDirect(I64);
    uint64_t NumSlots = llvm::alignTo(Size, 64) / 64;
    return ABIArgInfo::getDirect(llvm::ArrayType::get(I64, NumSlots),
                                 /*Offset=*/0, /*Padding=*/nullptr,
                                 /*CanBeFlattened=*/false);
  }

  if (isAggregateTypeForABI(Ty)) {
    uint64_t Size = getContext().getTypeSize(Ty);
    if (Size == 0 ||
        (!getContext().getLangOpts().CPlusPlus &&
         isEmptyRecord(getContext(), Ty, true)))
      return ABIArgInfo::getIgnore();

    // Records with non-trivial copy constructors or destructors follow C++ ABI.
    if (CGCXXABI::RecordArgABI RAA = getRecordArgABI(Ty, getCXXABI()))
      return getNaturalAlignIndirect(Ty, getDataLayout().getAllocaAddrSpace(),
                                     RAA == CGCXXABI::RAA_DirectInMemory);

    // Named HFA arguments up to 8 elements pass in f8..f15 while consuming
    // parameter slots (2 floats per 8-byte slot). Keep CanBeFlattened=false so
    // the backend's CC_IA64_AssignFP sees all HFA elements under one argument.
    const Type *Base = nullptr;
    uint64_t Members = 0;
    if (IsNamedArg && isHomogeneousAggregate(Ty, Base, Members)) {
      unsigned Align =
          getContext().getTypeAlignInChars(Ty).getQuantity() >= 16 ? 16 : 0;
      return ABIArgInfo::getDirect(
          llvm::ArrayType::get(CGT.ConvertType(QualType(Base, 0)), Members),
          /*Offset=*/0, /*Padding=*/nullptr, /*CanBeFlattened=*/false, Align);
    }

    CharUnits Align = getContext().getTypeAlignInChars(Ty);
    bool NeedsEvenSlotAlign = Align >= CharUnits::fromQuantity(16);

    // Large aggregates (> 64 bytes, which straddle register slots and stack)
    // and > 16-byte aggregates requiring 16-byte even-slot alignment use ByVal,
    // which CC_IA64_ByVal lays out across r32..r39 and [entry_sp+16].
    if (Size > 512 || (NeedsEvenSlotAlign && Size > 128))
      return getNaturalAlignIndirect(Ty, getDataLayout().getAllocaAddrSpace(),
                                     /*ByVal=*/true);

    // 16-byte aligned aggregates <= 16 bytes coerce to i128 so CC_IA64 sees
    // OrigAlign == 16 and aligns them to an even parameter slot.
    if (NeedsEvenSlotAlign)
      return ABIArgInfo::getDirect(llvm::Type::getInt128Ty(getVMContext()));

    llvm::IntegerType *I64 = llvm::Type::getInt64Ty(getVMContext());
    if (Size <= 64)
      return ABIArgInfo::getDirect(I64);

    uint64_t NumSlots = llvm::alignTo(Size, 64) / 64;
    return ABIArgInfo::getDirect(llvm::ArrayType::get(I64, NumSlots),
                                 /*Offset=*/0, /*Padding=*/nullptr,
                                 /*CanBeFlattened=*/false);
  }

  // Treat an enum type as its underlying type.
  if (const auto *ED = Ty->getAsEnumDecl())
    Ty = ED->getIntegerType();

  if (const auto *EIT = Ty->getAs<BitIntType>())
    if (EIT->getNumBits() > 128)
      return getNaturalAlignIndirect(Ty, getDataLayout().getAllocaAddrSpace(),
                                     /*ByVal=*/true);

  return isPromotableIntegerTypeForABI(Ty) ? ABIArgInfo::getExtend(Ty)
                                           : ABIArgInfo::getDirect();
}

RValue IA64ABIInfo::EmitVAArg(CodeGenFunction &CGF, Address VAListAddr,
                              QualType Ty, AggValueSlot Slot) const {
  if (isAggregateTypeForABI(Ty) &&
      (getContext().getTypeSize(Ty) == 0 ||
       (!getContext().getLangOpts().CPlusPlus &&
        isEmptyRecord(getContext(), Ty, true))))
    return Slot.asRValue();

  bool IsIndirect =
      isAggregateTypeForABI(Ty) &&
      getRecordArgABI(Ty, getCXXABI()) != CGCXXABI::RAA_Default;

  auto TyInfo = getContext().getTypeInfoInChars(Ty);
  // IA-64 parameter slots are 8 bytes wide and at most 16-byte aligned.
  TyInfo.Align = std::min(TyInfo.Align, CharUnits::fromQuantity(16));

  return emitVoidPtrVAArg(CGF, VAListAddr, Ty, IsIndirect, TyInfo,
                          CharUnits::fromQuantity(8),
                          /*AllowHigherAlign=*/true, Slot);
}

std::unique_ptr<TargetCodeGenInfo>
CodeGen::createIA64TargetCodeGenInfo(CodeGenModule &CGM) {
  return std::make_unique<IA64TargetCodeGenInfo>(CGM.getTypes());
}

std::unique_ptr<TargetCodeGenInfo>
CodeGen::createWindowsIA64TargetCodeGenInfo(CodeGenModule &CGM) {
  return std::make_unique<WindowsIA64TargetCodeGenInfo>(CGM.getTypes());
}
