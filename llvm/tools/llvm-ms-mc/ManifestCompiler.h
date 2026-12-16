//===-- ManifestCompiler.h - ETW XML Manifest Compiler ----------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_MS_MC_MANIFESTCOMPILER_H
#define LLVM_TOOLS_LLVM_MS_MC_MANIFESTCOMPILER_H

#include "llvm/ADT/StringRef.h"
#include <string>
#include <vector>

namespace llvm {
namespace msmc {

struct ManifestOptions {
  std::vector<std::string> InputFiles;
  std::string HeaderDir = ".";
  std::string ResourceDir = ".";
  std::string Basename;
  std::string HeaderExtension = "h";
  std::string Encoding = "ansi";
  std::string FuncPrefix;
  std::string RemovePrefix;
  std::string ContextSuffix = "ForContext";
  bool KernelMode = false;
  bool Callout = false;
  bool IncludeBasenameInBin = false;
  bool NullTerminate = false;
  bool UnicodeInput = false;
  bool Verbose = false;
};

/// Returns true if the input path or bytes represent an XML ETW instrumentation
/// manifest (.man) rather than a classic .mc message table.
bool isManifestInput(StringRef InputPath, StringRef RawBytes);

/// Compile one or more ETW XML instrumentation manifests into:
///   - <base>TEMP.BIN (WEVT_TEMPLATE binary resource)
///   - MSG00001.bin / <base>_MSG00001.bin (Win32 message table binary)
///   - <base>.rc (Win32 resource script referencing message table + WEVT_TEMPLATE)
///   - <base>.h (C/C++ ETW logging header)
int compileManifests(const ManifestOptions &Opts);

} // namespace msmc
} // namespace llvm

#endif // LLVM_TOOLS_LLVM_MS_MC_MANIFESTCOMPILER_H
