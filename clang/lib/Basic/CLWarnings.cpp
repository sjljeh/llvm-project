//===--- CLWarnings.h - Maps some cl.exe warning ids  -----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
//  This file implements the Diagnostic-related interfaces.
//
//===----------------------------------------------------------------------===//

#include "clang/Basic/CLWarnings.h"
#include "clang/Basic/DiagnosticCategories.h"

using namespace clang;

#define RETURN_GROUPS(...)                                                     \
  do {                                                                         \
    static constexpr diag::Group Groups[] = {__VA_ARGS__};                     \
    return Groups;                                                             \
  } while (false)

llvm::ArrayRef<diag::Group>
clang::diagGroupsFromCLWarningID(unsigned CLWarningID) {
  switch (CLWarningID) {
  case 4005: RETURN_GROUPS(diag::Group::MacroRedefined);
  case 4013: RETURN_GROUPS(diag::Group::ImplicitFunctionDeclare);
  case 4018: RETURN_GROUPS(diag::Group::SignCompare);
  case 4047: RETURN_GROUPS(diag::Group::IntConversion,
                           diag::Group::IncompatiblePointerTypes);
  case 4056: RETURN_GROUPS(diag::Group::LiteralRangeOverflow);
  case 4057: RETURN_GROUPS(diag::Group::PointerSign);
  case 4068: RETURN_GROUPS(diag::Group::UnknownPragmas);
  case 4090: RETURN_GROUPS(diag::Group::IncompatiblePointerTypesDiscardsQualifiers);
  case 4098: RETURN_GROUPS(diag::Group::ReturnMismatch);
  case 4100: RETURN_GROUPS(diag::Group::UnusedParameter);
  case 4101: RETURN_GROUPS(diag::Group::UnusedLocalVariable);
  case 4113: RETURN_GROUPS(diag::Group::IncompatibleFunctionPointerTypes);
  case 4115: RETURN_GROUPS(diag::Group::Visibility);
  case 4129: RETURN_GROUPS(diag::Group::UnknownEscapeSequence);
  case 4133: RETURN_GROUPS(diag::Group::IncompatiblePointerTypes);
  case 4189: RETURN_GROUPS(diag::Group::UnusedInitializedLocalVariable);
  case 4200: RETURN_GROUPS(diag::Group::MicrosoftFlexibleArray);
  case 4239: RETURN_GROUPS(diag::Group::MicrosoftRefBindToTemp);
  case 4244: RETURN_GROUPS(diag::Group::ImplicitIntConversion,
                           diag::Group::ImplicitFloatConversion,
                           diag::Group::FloatConversion);
  case 4245: RETURN_GROUPS(diag::Group::SignConversion);
  case 4263: RETURN_GROUPS(diag::Group::OverloadedVirtual);
  case 4267: RETURN_GROUPS(diag::Group::Shorten64To32);
  case 4273: RETURN_GROUPS(diag::Group::MicrosoftInconsistentDllImport);
  case 4290: RETURN_GROUPS(diag::Group::DynamicExceptionSpec);
  case 4305: RETURN_GROUPS(diag::Group::LiteralConversion,
                           diag::Group::ConstantConversion,
                           diag::Group::PointerToSmallIntCast,
                           diag::Group::PointerToEnumCast);
  case 4309: RETURN_GROUPS(diag::Group::ConstantConversion);
  case 4311: RETURN_GROUPS(diag::Group::PointerToInt32Cast);
  case 4312: RETURN_GROUPS(diag::Group::IntToPointerCast);
  case 4313: RETURN_GROUPS(diag::Group::FormatInsufficientArgs);
  case 4324: RETURN_GROUPS(diag::Group::Padded);
  case 4389: RETURN_GROUPS(diag::Group::SignCompare);
  case 4473: RETURN_GROUPS(diag::Group::FormatInsufficientArgs);
  case 4477: RETURN_GROUPS(diag::Group::FormatTypeMismatch);
  case 4505: RETURN_GROUPS(diag::Group::UnusedFunction);
  case 4532: RETURN_GROUPS(diag::Group::JumpSEHFinally);
  case 4701: RETURN_GROUPS(diag::Group::UninitializedSometimes,
                           diag::Group::UninitializedMaybe);
  case 4715: RETURN_GROUPS(diag::Group::ReturnType);
  case 4716: RETURN_GROUPS(diag::Group::ReturnType);
  case 4717: RETURN_GROUPS(diag::Group::InfiniteRecursion);
  case 4723: RETURN_GROUPS(diag::Group::DivZero);
  case 4838: RETURN_GROUPS(diag::Group::CXX11Narrowing);
  case 4910: RETURN_GROUPS(diag::Group::DllexportExplicitInstantiationDecl);
  case 4996: RETURN_GROUPS(diag::Group::DeprecatedDeclarations);
  case 5054: RETURN_GROUPS(diag::Group::DeprecatedEnumCompare,
                           diag::Group::DeprecatedEnumCompareConditional,
                           diag::Group::DeprecatedEnumEnumConversion);
  case 5286: RETURN_GROUPS(diag::Group::ImplicitEnumEnumCast,
                           diag::Group::EnumCompareSwitch);
  case 5287: RETURN_GROUPS(diag::Group::EnumCompare);
  }
  return {};
}

#undef RETURN_GROUPS
