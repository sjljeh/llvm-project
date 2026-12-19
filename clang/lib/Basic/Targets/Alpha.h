//===--- Alpha.h - Declare Alpha target feature support ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_CLANG_LIB_BASIC_TARGETS_ALPHA_H
#define LLVM_CLANG_LIB_BASIC_TARGETS_ALPHA_H

#include "OSTargets.h"
#include "clang/Basic/TargetOptions.h"

namespace clang {
namespace targets {

enum class AlphaAddrSpace : unsigned {
  ptr32_sptr = 270,
  ptr32_uptr = 271,
  ptr64 = 272,
};

static constexpr LangASMap AlphaAddrSpaceMap = {
    {LangAS::ptr32_sptr, static_cast<unsigned>(AlphaAddrSpace::ptr32_sptr)},
    {LangAS::ptr32_uptr, static_cast<unsigned>(AlphaAddrSpace::ptr32_uptr)},
    {LangAS::ptr64, static_cast<unsigned>(AlphaAddrSpace::ptr64)},
};

class LLVM_LIBRARY_VISIBILITY AlphaTargetInfo : public TargetInfo {
  static const char *const GCCRegNames[];
  static const TargetInfo::GCCRegAlias GCCRegAliases[];
  std::string CPU;
  bool HasBWX = false;
  bool HasCIX = false;
  bool HasFIX = false;
  bool HasMAX = false;

public:
  AlphaTargetInfo(const llvm::Triple &Triple, const TargetOptions &Opts)
      : TargetInfo(Triple) {
    PointerWidth = PointerAlign = 64;
    LongWidth = LongAlign = 64;
    if (Triple.isOSOpenBSD()) {
      LongDoubleWidth = LongDoubleAlign = 64;
      LongDoubleFormat = &llvm::APFloat::IEEEdouble();
    } else {
      LongDoubleWidth = LongDoubleAlign = 128;
      LongDoubleFormat = &llvm::APFloat::IEEEquad();
    }
    Int128Align = SuitableAlign = 128;
    SizeType = UnsignedLong;
    PtrDiffType = IntPtrType = SignedLong;
    IntMaxType = Int64Type = SignedLong;
    MaxAtomicPromoteWidth = MaxAtomicInlineWidth = 64;
    if (Triple.isOSWindows())
      AddrSpaceMap = &AlphaAddrSpaceMap;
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

  BuiltinVaListKind getBuiltinVaListKind() const override {
    return TargetInfo::AlphaABIBuiltinVaList;
  }

  llvm::SmallVector<Builtin::InfosShard> getTargetBuiltins() const override;

  bool validateAsmConstraint(const char *&Name,
                             TargetInfo::ConstraintInfo &Info) const override;

  std::string_view getClobbers() const override { return ""; }

  uint64_t getPointerWidthV(LangAS AddrSpace) const override {
    if (AddrSpace == LangAS::ptr32_sptr || AddrSpace == LangAS::ptr32_uptr)
      return 32;
    if (AddrSpace == LangAS::ptr64)
      return 64;
    return PointerWidth;
  }

  uint64_t getPointerAlignV(LangAS AddrSpace) const override {
    return getPointerWidthV(AddrSpace);
  }
};

class LLVM_LIBRARY_VISIBILITY Alpha32TargetInfo : public AlphaTargetInfo {
public:
  Alpha32TargetInfo(const llvm::Triple &Triple, const TargetOptions &Opts)
      : AlphaTargetInfo(Triple, Opts) {
    PointerWidth = PointerAlign = 32;
    LongWidth = LongAlign = 32;
    LongDoubleWidth = LongDoubleAlign = 64;
    LongDoubleFormat = &llvm::APFloat::IEEEdouble();
    SuitableAlign = 64;
    SizeType = UnsignedInt;
    PtrDiffType = IntPtrType = SignedInt;
    IntMaxType = Int64Type = SignedLongLong;
    resetDataLayout();
  }
};

class LLVM_LIBRARY_VISIBILITY WindowsAlpha32TargetInfo
    : public WindowsTargetInfo<Alpha32TargetInfo> {
public:
  WindowsAlpha32TargetInfo(const llvm::Triple &Triple,
                           const TargetOptions &Opts)
      : WindowsTargetInfo<Alpha32TargetInfo>(Triple, Opts) {}

  CallingConvCheckResult
  checkCallingConvention(CallingConv CC) const override {
    switch (CC) {
    case CC_X86StdCall:
    case CC_X86FastCall:
    case CC_X86ThisCall:
      return CCCR_Ignore;
    default:
      return Alpha32TargetInfo::checkCallingConvention(CC);
    }
  }
};

class LLVM_LIBRARY_VISIBILITY MicrosoftAlpha32TargetInfo
    : public WindowsAlpha32TargetInfo {
public:
  MicrosoftAlpha32TargetInfo(const llvm::Triple &Triple,
                             const TargetOptions &Opts)
      : WindowsAlpha32TargetInfo(Triple, Opts) {
    TheCXXABI.set(TargetCXXABI::Microsoft);
    HasMicrosoftRecordLayout = true;
  }

  void getTargetDefines(const LangOptions &Opts,
                        MacroBuilder &Builder) const override {
    WindowsAlpha32TargetInfo::getTargetDefines(Opts, Builder);
    Builder.defineMacro("__ALPHA");
    Builder.defineMacro("__Alpha_AXP");
    Builder.defineMacro("_ALPHA_");
    Builder.defineMacro("_M_ALPHA");
  }
};

class LLVM_LIBRARY_VISIBILITY Alpha64TargetInfo : public AlphaTargetInfo {
public:
  Alpha64TargetInfo(const llvm::Triple &Triple, const TargetOptions &Opts)
      : AlphaTargetInfo(Triple, Opts) {}
};

class LLVM_LIBRARY_VISIBILITY WindowsAlpha64TargetInfo
    : public WindowsTargetInfo<Alpha64TargetInfo> {
public:
  WindowsAlpha64TargetInfo(const llvm::Triple &Triple,
                           const TargetOptions &Opts)
      : WindowsTargetInfo<Alpha64TargetInfo>(Triple, Opts) {
    LongWidth = LongAlign = 32;
    LongDoubleWidth = LongDoubleAlign = 64;
    LongDoubleFormat = &llvm::APFloat::IEEEdouble();
    SuitableAlign = 64;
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
      return CCCR_Ignore;
    default:
      return Alpha64TargetInfo::checkCallingConvention(CC);
    }
  }
};

class LLVM_LIBRARY_VISIBILITY MicrosoftAlpha64TargetInfo
    : public WindowsAlpha64TargetInfo {
public:
  MicrosoftAlpha64TargetInfo(const llvm::Triple &Triple,
                             const TargetOptions &Opts)
      : WindowsAlpha64TargetInfo(Triple, Opts) {
    TheCXXABI.set(TargetCXXABI::Microsoft);
    HasMicrosoftRecordLayout = true;
  }

  void getTargetDefines(const LangOptions &Opts,
                        MacroBuilder &Builder) const override {
    WindowsAlpha64TargetInfo::getTargetDefines(Opts, Builder);
    Builder.defineMacro("__ALPHA");
    Builder.defineMacro("__Alpha_AXP");
    Builder.defineMacro("_ALPHA_");
    Builder.defineMacro("_AXP64_");
    Builder.defineMacro("_M_ALPHA");
    Builder.defineMacro("_M_ALPHA64");
    Builder.defineMacro("_M_AXP64");
  }
};

} // namespace targets
} // namespace clang

#endif // LLVM_CLANG_LIB_BASIC_TARGETS_ALPHA_H
