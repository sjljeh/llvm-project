//===--- EHPersonality.cpp - Shared EH personality descriptions -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/CodeGenUtils/EHPersonality.h"
#include "clang/AST/Decl.h"
#include "clang/Basic/CodeGenOptions.h"
#include "clang/Basic/LangOptions.h"
#include "clang/Basic/TargetInfo.h"

namespace clang::CodeGenUtils {

const EHPersonality EHPersonality::GNU_C = {"__gcc_personality_v0", nullptr};
const EHPersonality EHPersonality::GNU_C_SJLJ = {"__gcc_personality_sj0",
                                                 nullptr};
const EHPersonality EHPersonality::GNU_C_SEH = {"__gcc_personality_seh0",
                                                nullptr};
const EHPersonality EHPersonality::NeXT_ObjC = {"__objc_personality_v0",
                                                nullptr};
const EHPersonality EHPersonality::GNU_CPlusPlus = {"__gxx_personality_v0",
                                                    nullptr};
const EHPersonality EHPersonality::GNU_CPlusPlus_SJLJ = {
    "__gxx_personality_sj0", nullptr};
const EHPersonality EHPersonality::GNU_CPlusPlus_SEH = {
    "__gxx_personality_seh0", nullptr};
const EHPersonality EHPersonality::GNU_ObjC = {"__gnu_objc_personality_v0",
                                               "objc_exception_throw"};
const EHPersonality EHPersonality::GNU_ObjC_SJLJ = {
    "__gnu_objc_personality_sj0", "objc_exception_throw"};
const EHPersonality EHPersonality::GNU_ObjC_SEH = {
    "__gnu_objc_personality_seh0", "objc_exception_throw"};
const EHPersonality EHPersonality::GNU_ObjCXX = {
    "__gnustep_objcxx_personality_v0", nullptr};
const EHPersonality EHPersonality::GNUstep_ObjC = {
    "__gnustep_objc_personality_v0", nullptr};
const EHPersonality EHPersonality::MSVC_except_handler = {"_except_handler3",
                                                          nullptr};
const EHPersonality EHPersonality::MSVC_except_handler_noexcept = {
    "_except_handler3_noexcept", nullptr};
const EHPersonality EHPersonality::MSVC_C_specific_handler = {
    "__C_specific_handler", nullptr};
const EHPersonality EHPersonality::MSVC_C_specific_handler_noexcept = {
    "__C_specific_handler_noexcept", nullptr};
const EHPersonality EHPersonality::MSVC_CxxFrameHandler = {
    "__CxxFrameHandler", nullptr};
const EHPersonality EHPersonality::MSVC_CxxFrameHandler_Alpha = {
    "_CxxFrameHandler", nullptr};
const EHPersonality EHPersonality::MSVC_CxxFrameHandler3 = {
    "__CxxFrameHandler3", nullptr};
const EHPersonality EHPersonality::MSVC_CxxFrameHandler4 = {
    "__CxxFrameHandler4", nullptr};
const EHPersonality EHPersonality::GNU_Wasm_CPlusPlus = {
    "__gxx_wasm_personality_v0", nullptr};
const EHPersonality EHPersonality::XL_CPlusPlus = {"__xlcxx_personality_v1",
                                                   nullptr};
const EHPersonality EHPersonality::ZOS_CPlusPlus = {"__zos_cxx_personality_v2",
                                                    nullptr};

static const EHPersonality &getCPersonality(const TargetInfo &Target,
                                            const CodeGenOptions &CGOpts,
                                            const LangOptions &LangOpts) {
  const llvm::Triple &T = Target.getTriple();
  if (T.isWindowsMSVCEnvironment()) {
    if (T.isAlpha())
      return EHPersonality::MSVC_CxxFrameHandler_Alpha;
    if (T.isMIPS() || T.isPPC32())
      return EHPersonality::MSVC_CxxFrameHandler;
    if (T.getArch() == llvm::Triple::x86 && LangOpts.isCompatibleWithMSVC() &&
        !LangOpts.isCompatibleWithMSVC(LangOptions::MSVC2005))
      return EHPersonality::MSVC_CxxFrameHandler;
    if (T.getArch() == llvm::Triple::riscv64 ||
        (T.getArch() == llvm::Triple::x86_64 && CGOpts.MSVCCXXEH4))
      return EHPersonality::MSVC_CxxFrameHandler4;
    return EHPersonality::MSVC_CxxFrameHandler3;
  }
  if (CGOpts.hasSjLjExceptions())
    return EHPersonality::GNU_C_SJLJ;
  if (CGOpts.hasDWARFExceptions())
    return EHPersonality::GNU_C;
  if (CGOpts.hasSEHExceptions())
    return EHPersonality::GNU_C_SEH;
  return EHPersonality::GNU_C;
}

static const EHPersonality &getObjCPersonality(const TargetInfo &Target,
                                               const CodeGenOptions &CGOpts,
                                               const LangOptions &L) {
  const llvm::Triple &T = Target.getTriple();
  if (T.isWindowsMSVCEnvironment())
    return getCPersonality(Target, CGOpts, L);
  if (T.isWasm())
    return EHPersonality::GNU_Wasm_CPlusPlus;

  switch (L.ObjCRuntime.getKind()) {
  case ObjCRuntime::FragileMacOSX:
    return getCPersonality(Target, CGOpts, L);
  case ObjCRuntime::MacOSX:
  case ObjCRuntime::iOS:
  case ObjCRuntime::WatchOS:
    return EHPersonality::NeXT_ObjC;
  case ObjCRuntime::GNUstep:
    if (T.isOSCygMing())
      return EHPersonality::GNU_CPlusPlus_SEH;
    if (L.ObjCRuntime.getVersion() >= VersionTuple(1, 7))
      return EHPersonality::GNUstep_ObjC;
    [[fallthrough]];
  case ObjCRuntime::GCC:
  case ObjCRuntime::ObjFW:
    if (CGOpts.hasSjLjExceptions())
      return EHPersonality::GNU_ObjC_SJLJ;
    if (CGOpts.hasSEHExceptions())
      return EHPersonality::GNU_ObjC_SEH;
    return EHPersonality::GNU_ObjC;
  }
  llvm_unreachable("bad runtime kind");
}

const EHPersonality &getCXXEHPersonality(const TargetInfo &Target,
                                         const CodeGenOptions &CGOpts,
                                         const LangOptions &LangOpts) {
  const llvm::Triple &T = Target.getTriple();
  if (T.isWindowsMSVCEnvironment())
    return getCPersonality(Target, CGOpts, LangOpts);
  if (T.isOSAIX())
    return EHPersonality::XL_CPlusPlus;
  if (CGOpts.hasSjLjExceptions())
    return EHPersonality::GNU_CPlusPlus_SJLJ;
  if (CGOpts.hasDWARFExceptions())
    return EHPersonality::GNU_CPlusPlus;
  if (CGOpts.hasSEHExceptions())
    return EHPersonality::GNU_CPlusPlus_SEH;
  if (CGOpts.hasWasmExceptions())
    return EHPersonality::GNU_Wasm_CPlusPlus;
  if (T.isOSzOS())
    return EHPersonality::ZOS_CPlusPlus;
  return EHPersonality::GNU_CPlusPlus;
}

/// Determines the personality function to use when both C++
/// and Objective-C exceptions are being caught.
static const EHPersonality &getObjCXXPersonality(const TargetInfo &Target,
                                                 const CodeGenOptions &CGOpts,
                                                 const LangOptions &L) {
  auto Triple = Target.getTriple();
  if (Triple.isWindowsMSVCEnvironment())
    return getCPersonality(Target, CGOpts, L);
  if (Triple.isWasm())
    return EHPersonality::GNU_Wasm_CPlusPlus;

  switch (L.ObjCRuntime.getKind()) {
  // In the fragile ABI, just use C++ exception handling and hope
  // they're not doing crazy exception mixing.
  case ObjCRuntime::FragileMacOSX:
    return getCXXEHPersonality(Target, CGOpts, L);

  // The ObjC personality defers to the C++ personality for non-ObjC
  // handlers.  Unlike the C++ case, we use the same personality
  // function on targets using (backend-driven) SJLJ EH.
  case ObjCRuntime::MacOSX:
  case ObjCRuntime::iOS:
  case ObjCRuntime::WatchOS:
    return getObjCPersonality(Target, CGOpts, L);

  case ObjCRuntime::GNUstep:
    if (Triple.isOSCygMing())
      return EHPersonality::GNU_CPlusPlus_SEH;
    return EHPersonality::GNU_ObjCXX;

  // The GCC runtime's personality function inherently doesn't support
  // mixed EH.  Use the ObjC personality just to avoid returning null.
  case ObjCRuntime::GCC:
  case ObjCRuntime::ObjFW:
    return getObjCPersonality(Target, CGOpts, L);
  }
  llvm_unreachable("bad runtime kind");
}

/// Return true if \p Target and \p LangOpts support MSVC 2017+ (vcruntime140)
/// metadata-based noexcept enforcement (FI_EHNOEXCEPT_FLAG / *_noexcept SEH).
static bool supportsMSVCNoexceptMetadata(const TargetInfo &Target,
                                         const LangOptions &LangOpts) {
  const llvm::Triple &T = Target.getTriple();
  if (!T.isWindowsMSVCEnvironment())
    return false;
  if (!T.isX86() && !T.isAArch64() && !T.isARM() && !T.isThumb())
    return false;
  return !LangOpts.isCompatibleWithMSVC() ||
         LangOpts.isCompatibleWithMSVC(LangOptions::MSVC2017);
}

bool useMSVCNoexceptEHMetadata(const TargetInfo &Target,
                               const LangOptions &LangOpts,
                               const EHPersonality &Personality) {
  if (&Personality == &EHPersonality::MSVC_CxxFrameHandler4 ||
      &Personality == &EHPersonality::MSVC_C_specific_handler_noexcept ||
      &Personality == &EHPersonality::MSVC_except_handler_noexcept)
    return true;
  if (&Personality == &EHPersonality::MSVC_CxxFrameHandler3)
    return supportsMSVCNoexceptMetadata(Target, LangOpts);
  return false;
}

static bool isMSVCSEHNoexceptFunction(const TargetInfo &Target,
                                      const LangOptions &LangOpts,
                                      const FunctionDecl *FD) {
  if (!FD || !LangOpts.CXXExceptions ||
      !supportsMSVCNoexceptMetadata(Target, LangOpts))
    return false;
  const auto *Proto = FD->getType()->getAs<FunctionProtoType>();
  if (!Proto || Proto->canThrow() != CT_Cannot)
    return false;
  ExceptionSpecificationType EST = Proto->getExceptionSpecType();
  return EST != EST_NoThrow && (EST != EST_DynamicNone || LangOpts.CPlusPlus17);
}

static const EHPersonality &getSEHPersonalityMSVC(const TargetInfo &Target,
                                                  const LangOptions &LangOpts,
                                                  const FunctionDecl *FD) {
  const llvm::Triple &T = Target.getTriple();
  bool Noexcept = isMSVCSEHNoexceptFunction(Target, LangOpts, FD);
  if (T.getArch() == llvm::Triple::x86)
    return Noexcept ? EHPersonality::MSVC_except_handler_noexcept
                    : EHPersonality::MSVC_except_handler;
  return Noexcept ? EHPersonality::MSVC_C_specific_handler_noexcept
                  : EHPersonality::MSVC_C_specific_handler;
}

const EHPersonality &getEHPersonality(const TargetInfo &Target,
                                      const LangOptions &LangOpts,
                                      const CodeGenOptions &CGOpts,
                                      const FunctionDecl *FD) {
  // Functions using SEH get an SEH personality.
  if (FD && FD->usesSEHTry())
    return getSEHPersonalityMSVC(Target, LangOpts, FD);

  if (LangOpts.ObjC)
    return LangOpts.CPlusPlus ? getObjCXXPersonality(Target, CGOpts, LangOpts)
                              : getObjCPersonality(Target, CGOpts, LangOpts);
  return LangOpts.CPlusPlus ? getCXXEHPersonality(Target, CGOpts, LangOpts)
                            : getCPersonality(Target, CGOpts, LangOpts);
}

} // namespace clang::CodeGenUtils
