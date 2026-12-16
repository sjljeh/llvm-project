//===- MtGenerators.h - Manifest generators for llvm-mt ---------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_TOOLS_LLVM_MT_MTGENERATORS_H
#define LLVM_TOOLS_LLVM_MT_MTGENERATORS_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <memory>
#include <string>

namespace llvm {
namespace mt {

/// Escape special XML attribute characters (&, <, >, ").
std::string xmlEscapeAttr(StringRef S);

/// Escape special XML text characters (&, <, >).
std::string xmlEscapeText(StringRef S);

/// Generate a combined COM manifest from one or more -tlb: and/or -rgs: inputs
/// (with optional -replacements:<xml>) for the given -dll:<name>.
Expected<std::unique_ptr<MemoryBuffer>>
generateManifestFromComInputs(ArrayRef<std::string> TlbPaths,
                              ArrayRef<std::string> RgsPaths,
                              StringRef ReplacementsPath, StringRef DllName);

/// Generate a manifest from a managed .NET assembly (-managedassemblyname:).
Expected<std::unique_ptr<MemoryBuffer>>
generateManifestFromManagedAssembly(StringRef AssemblyPath, bool NoDependency,
                                    bool Category, raw_ostream &WarnOS);

/// Generate a standalone manifest containing an <assemblyIdentity> from
/// -identity:"<name>, k=v, ...".
Expected<std::unique_ptr<MemoryBuffer>>
generateManifestFromIdentity(StringRef IdentityStr);

/// Write a Catalog Definition File (<OutManifestPath>.cdf) for -makecdfs.
Error writeCatalogDefinitionFile(StringRef OutManifestPath);

} // namespace mt
} // namespace llvm

#endif // LLVM_TOOLS_LLVM_MT_MTGENERATORS_H
