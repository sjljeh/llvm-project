//===--- IA64.h - Declare IA-64 target feature support ----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_BASIC_TARGETS_IA64_H
#define LLVM_CLANG_LIB_BASIC_TARGETS_IA64_H

#include "OSTargets.h"
#include "clang/Basic/TargetOptions.h"

namespace clang {
namespace targets {

class LLVM_LIBRARY_VISIBILITY IA64TargetInfo : public TargetInfo {
  static const char *const GCCRegNames[];
  static const TargetInfo::GCCRegAlias GCCRegAliases[];

protected:
  std::string CPU = "itanium2";
  bool HasBrLong = true;
  bool HasCmp8Xchg16 = false;
  bool HasHintPause = false;
  bool HasPoulson = false;
  bool HasConstantGP = false;
  bool HasAutoPIC = false;
  bool HasVolatileAsmStop = true;
  bool HasReserveF32F127 = false;

public:
  IA64TargetInfo(const llvm::Triple &Triple, const TargetOptions &Opts)
      : TargetInfo(Triple) {
    PointerWidth = PointerAlign = 64;
    LongWidth = LongAlign = 64;
    LongDoubleWidth = LongDoubleAlign = 128;
    LongDoubleFormat = &llvm::APFloat::x87DoubleExtended();
    HasFloat128 = true;
    HasFloat16 = false;
    Int128Align = SuitableAlign = NewAlign = 128;
    SizeType = UnsignedLong;
    PtrDiffType = IntPtrType = SignedLong;
    IntMaxType = Int64Type = SignedLong;
    MaxAtomicPromoteWidth = 128;
    MaxAtomicInlineWidth = 64;
    resetDataLayout();
  }

  void getTargetDefines(const LangOptions &Opts,
                        MacroBuilder &Builder) const override;

  ArrayRef<const char *> getGCCRegNames() const override;

  ArrayRef<TargetInfo::GCCRegAlias> getGCCRegAliases() const override;

  bool isValidCPUName(StringRef Name) const override;

  void fillValidCPUList(SmallVectorImpl<StringRef> &Values) const override;

  bool isValidTuneCPUName(StringRef Name) const override {
    return isValidCPUName(Name);
  }

  void fillValidTuneCPUList(SmallVectorImpl<StringRef> &Values) const override {
    fillValidCPUList(Values);
  }

  bool setCPU(StringRef Name) override {
    if (!isValidCPUName(Name))
      return false;
    CPU = Name.str();
    return true;
  }

  bool
  initFeatureMap(llvm::StringMap<bool> &Features, DiagnosticsEngine &Diags,
                 StringRef CPU,
                 const std::vector<std::string> &FeaturesVec) const override;

  bool handleTargetFeatures(std::vector<std::string> &Features,
                            DiagnosticsEngine &Diags) override;

  bool hasFeature(StringRef Feature) const override;

  bool hasBitIntType() const override { return true; }

  BuiltinVaListKind getBuiltinVaListKind() const override {
    return TargetInfo::CharPtrBuiltinVaList;
  }

  int getEHDataRegisterNumber(unsigned RegNo) const override {
    if (RegNo == 0)
      return 15;
    if (RegNo == 1)
      return 16;
    return -1;
  }

  llvm::SmallVector<Builtin::InfosShard> getTargetBuiltins() const override;

  bool validateAsmConstraint(const char *&Name,
                             TargetInfo::ConstraintInfo &Info) const override;

  std::string_view getClobbers() const override { return ""; }

  static StringRef canonicalizeCPU(StringRef Name);
};

class LLVM_LIBRARY_VISIBILITY WindowsIA64TargetInfo
    : public WindowsTargetInfo<IA64TargetInfo> {
public:
  WindowsIA64TargetInfo(const llvm::Triple &Triple, const TargetOptions &Opts)
      : WindowsTargetInfo<IA64TargetInfo>(Triple, Opts) {
    // Windows IA-64 uses LLP64 with 64-bit IEEE double long double.
    LongWidth = LongAlign = 32;
    LongDoubleWidth = LongDoubleAlign = 64;
    LongDoubleFormat = &llvm::APFloat::IEEEdouble();
    HasFloat128 = false;
    SizeType = UnsignedLongLong;
    PtrDiffType = IntPtrType = SignedLongLong;
    IntMaxType = Int64Type = SignedLongLong;
    resetDataLayout();
  }

  CallingConvCheckResult
  checkCallingConvention(CallingConv CC) const override {
    switch (CC) {
    case CC_X86StdCall:
    case CC_X86FastCall:
    case CC_X86ThisCall:
    case CC_X86VectorCall:
      return CCCR_Ignore;
    case CC_Win64:
      return CCCR_OK;
    default:
      return IA64TargetInfo::checkCallingConvention(CC);
    }
  }
};

class LLVM_LIBRARY_VISIBILITY MicrosoftIA64TargetInfo
    : public WindowsIA64TargetInfo {
public:
  MicrosoftIA64TargetInfo(const llvm::Triple &Triple, const TargetOptions &Opts)
      : WindowsIA64TargetInfo(Triple, Opts) {
    TheCXXABI.set(TargetCXXABI::Microsoft);
    HasMicrosoftRecordLayout = true;
  }

  TargetInfo::CallingConvKind
  getCallingConvKind(bool ClangABICompat4) const override {
    return CCK_MicrosoftWin64;
  }

  void getTargetDefines(const LangOptions &Opts,
                        MacroBuilder &Builder) const override {
    WindowsIA64TargetInfo::getTargetDefines(Opts, Builder);
    // VS 2010 defines _M_IA64=64100 for Itanium 1 (/G1) and 64200 for
    // Itanium 2+ (/G2), and intentionally does NOT predefine _IA64_.
    StringRef Canon = canonicalizeCPU(CPU);
    Builder.defineMacro("_M_IA64", Canon == "itanium1" ? "64100" : "64200");
  }
};

class LLVM_LIBRARY_VISIBILITY MinGWIA64TargetInfo
    : public WindowsIA64TargetInfo {
public:
  MinGWIA64TargetInfo(const llvm::Triple &Triple, const TargetOptions &Opts)
      : WindowsIA64TargetInfo(Triple, Opts) {
    TheCXXABI.set(TargetCXXABI::GenericItanium);
  }
};

} // namespace targets
} // namespace clang

#endif // LLVM_CLANG_LIB_BASIC_TARGETS_IA64_H
