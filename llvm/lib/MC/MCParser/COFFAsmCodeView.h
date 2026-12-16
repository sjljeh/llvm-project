//===- COFFAsmCodeView.h - Shared COFF Assembler CodeView Helpers -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_MC_MCPARSER_COFFASMCODEVIEW_H
#define LLVM_LIB_MC_MCPARSER_COFFASMCODEVIEW_H

#include "llvm/ADT/StringRef.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include <cstdint>
#include <optional>
#include <string>

namespace llvm {

class MCContext;
class MCStreamer;
class MCSymbol;

namespace COFFAsmCodeView {

/// Type index of the shared 0-argument LF_ARGLIST record.
constexpr uint32_t VoidProcArgListIndex = 0x1000;
/// Type index of the shared `void ()` LF_PROCEDURE record.
constexpr uint32_t VoidProcTypeIndex = 0x1001;
/// Type index of the optional LF_STRING_ID SourceLink record.
constexpr uint32_t SourceLinkTypeIndex = 0x1002;

/// Normalize \p Path relative to \p CompDir, collapsing dot components.
std::string normalizeAbsolutePath(StringRef Path, StringRef CompDir);

/// Begin/end a 4-byte aligned CodeView debug subsection in `.debug$S`.
MCSymbol *beginSubsection(MCContext &Ctx, MCStreamer &OS,
                          codeview::DebugSubsectionKind Kind);
void endSubsection(MCStreamer &OS, MCSymbol *End);

/// Begin/end a 4-byte aligned CodeView symbol record inside a Symbols
/// subsection.
MCSymbol *beginSymbolRecord(MCContext &Ctx, MCStreamer &OS,
                            codeview::SymbolKind Kind);
void endSymbolRecord(MCStreamer &OS, MCSymbol *End);

/// Emit a NUL-terminated string.
void emitCString(MCStreamer &OS, StringRef Value);

/// Emit an S_OBJNAME symbol record.
void emitObjNameRecord(MCContext &Ctx, MCStreamer &OS,
                       StringRef ObjectFilename);

/// Emit an S_COMPILE3 symbol record with the LLVM version fields.
void emitCompile3Record(MCContext &Ctx, MCStreamer &OS, codeview::CPUType CPU,
                        uint32_t Flags, StringRef VersionString);

/// Emit an S_GPROC32 or S_LPROC32 symbol record followed by S_END.
void emitProcRecord(MCContext &Ctx, MCStreamer &OS, MCSymbol *Begin,
                    MCSymbol *End, StringRef DisplayName, bool IsGlobal,
                    uint32_t TypeIndex = VoidProcTypeIndex);

/// Emit `.debug$T` containing the shared `0x1000` LF_ARGLIST (0 args),
/// `0x1001` LF_PROCEDURE (`void ()`), and optional `0x1002` LF_STRING_ID
/// SourceLink payload, preserving 1-byte COFF section alignment.
void emitVoidProcDebugTypes(
    MCContext &Ctx, MCStreamer &OS,
    std::optional<StringRef> SourceLinkPayload = std::nullopt);

} // namespace COFFAsmCodeView

} // namespace llvm

#endif // LLVM_LIB_MC_MCPARSER_COFFASMCODEVIEW_H
