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
#include <optional>

using namespace clang;

llvm::SmallVector<diag::Group, 3>
clang::diagGroupsFromCLWarningID(unsigned CLWarningID) {
  switch (CLWarningID) {
  case 4005: return {diag::Group::MacroRedefined};
  case 4013: return {diag::Group::ImplicitFunctionDeclare};
  case 4018: return {diag::Group::SignCompare};
  case 4047: return {diag::Group::IntConversion,
                     diag::Group::IncompatiblePointerTypes};
  case 4056: return {diag::Group::LiteralRangeOverflow};
  case 4057: return {diag::Group::PointerSign};
  case 4068: return {diag::Group::UnknownPragmas};
  case 4090: return {diag::Group::IncompatiblePointerTypesDiscardsQualifiers};
  case 4098: return {diag::Group::ReturnMismatch};
  case 4100: return {diag::Group::UnusedParameter};
  case 4101: return {diag::Group::UnusedLocalVariable};
  case 4113: return {diag::Group::IncompatibleFunctionPointerTypes};
  case 4115: return {diag::Group::Visibility};
  case 4129: return {diag::Group::UnknownEscapeSequence};
  case 4133: return {diag::Group::IncompatiblePointerTypes};
  case 4189: return {diag::Group::UnusedInitializedLocalVariable};
  case 4200: return {diag::Group::MicrosoftFlexibleArray};
  case 4239: return {diag::Group::MicrosoftRefBindToTemp};
  case 4244: return {diag::Group::ImplicitIntConversion,
                     diag::Group::ImplicitFloatConversion,
                     diag::Group::FloatConversion};
  case 4245: return {diag::Group::SignConversion};
  case 4263: return {diag::Group::OverloadedVirtual};
  case 4267: return {diag::Group::Shorten64To32};
  case 4273: return {diag::Group::MicrosoftInconsistentDllImport};
  case 4290: return {diag::Group::DynamicExceptionSpec};
  case 4305: return {diag::Group::LiteralConversion,
                     diag::Group::ConstantConversion,
                     diag::Group::PointerToSmallIntCast,
                     diag::Group::PointerToEnumCast};
  case 4309: return {diag::Group::ConstantConversion};
  case 4311: return {diag::Group::PointerToInt32Cast};
  case 4312: return {diag::Group::IntToPointerCast};
  case 4313: return {diag::Group::FormatInsufficientArgs};
  case 4324: return {diag::Group::Padded};
  case 4389: return {diag::Group::SignCompare};
  case 4473: return {diag::Group::FormatInsufficientArgs};
  case 4477: return {diag::Group::FormatTypeMismatch};
  case 4505: return {diag::Group::UnusedFunction};
  case 4532: return {diag::Group::JumpSEHFinally};
  case 4701: return {diag::Group::UninitializedSometimes,
                     diag::Group::UninitializedMaybe};
  case 4715: return {diag::Group::ReturnType};
  case 4716: return {diag::Group::ReturnType};
  case 4717: return {diag::Group::InfiniteRecursion};
  case 4723: return {diag::Group::DivZero};
  case 4838: return {diag::Group::CXX11Narrowing};
  case 4910: return {diag::Group::DllexportExplicitInstantiationDecl};
  case 4996: return {diag::Group::DeprecatedDeclarations};
  case 5054: return {diag::Group::DeprecatedEnumCompare,
                     diag::Group::DeprecatedEnumCompareConditional,
                     diag::Group::DeprecatedEnumEnumConversion};
  case 5286: return {diag::Group::ImplicitEnumEnumCast,
                     diag::Group::EnumCompareSwitch};
  case 5287: return {diag::Group::EnumCompare};
  }
  return {};
}

std::optional<diag::Group>
clang::diagGroupFromCLWarningID(unsigned CLWarningID) {
  auto Groups = diagGroupsFromCLWarningID(CLWarningID);
  if (Groups.empty())
    return {};
  return Groups.front();
}
