//===- COFFAsmCodeView.cpp - Shared COFF Assembler CodeView Helpers -------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "COFFAsmCodeView.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCObjectFileInfo.h"
#include "llvm/MC/MCSection.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/Path.h"

using namespace llvm;
using namespace llvm::codeview;

std::string COFFAsmCodeView::normalizeAbsolutePath(StringRef Path,
                                                   StringRef CompDir) {
  if (Path.empty() || Path == "-" || Path.starts_with("<"))
    return Path.str();
  SmallString<256> Result(Path);
  if (!sys::path::is_absolute(Result) && !CompDir.empty()) {
    SmallString<256> Abs(CompDir);
    sys::path::append(Abs, Result);
    Result = Abs;
  }
  sys::path::remove_dots(Result, /*remove_dot_dot=*/true);
  return Result.str().str();
}

MCSymbol *COFFAsmCodeView::beginSubsection(MCContext &Ctx, MCStreamer &OS,
                                           DebugSubsectionKind Kind) {
  MCSymbol *Begin = Ctx.createTempSymbol();
  MCSymbol *End = Ctx.createTempSymbol();
  OS.emitInt32(static_cast<uint32_t>(Kind));
  OS.emitAbsoluteSymbolDiff(End, Begin, 4);
  OS.emitLabel(Begin);
  return End;
}

void COFFAsmCodeView::endSubsection(MCStreamer &OS, MCSymbol *End) {
  OS.emitLabel(End);
  OS.emitValueToAlignment(Align(4));
}

MCSymbol *COFFAsmCodeView::beginSymbolRecord(MCContext &Ctx, MCStreamer &OS,
                                             SymbolKind Kind) {
  MCSymbol *Begin = Ctx.createTempSymbol();
  MCSymbol *End = Ctx.createTempSymbol();
  OS.emitAbsoluteSymbolDiff(End, Begin, 2);
  OS.emitLabel(Begin);
  OS.emitInt16(static_cast<uint16_t>(Kind));
  return End;
}

void COFFAsmCodeView::endSymbolRecord(MCStreamer &OS, MCSymbol *End) {
  OS.emitValueToAlignment(Align(4));
  OS.emitLabel(End);
}

void COFFAsmCodeView::emitCString(MCStreamer &OS, StringRef Value) {
  OS.emitBytes(Value);
  OS.emitInt8(0);
}

void COFFAsmCodeView::emitObjNameRecord(MCContext &Ctx, MCStreamer &OS,
                                        StringRef ObjectFilename) {
  MCSymbol *RecEnd = beginSymbolRecord(Ctx, OS, SymbolKind::S_OBJNAME);
  OS.emitInt32(0); // Signature
  emitCString(OS, ObjectFilename);
  endSymbolRecord(OS, RecEnd);
}

void COFFAsmCodeView::emitCompile3Record(MCContext &Ctx, MCStreamer &OS,
                                         CPUType CPU, uint32_t Flags,
                                         StringRef VersionString) {
  MCSymbol *RecEnd = beginSymbolRecord(Ctx, OS, SymbolKind::S_COMPILE3);
  OS.emitInt32(Flags);
  OS.emitInt16(static_cast<uint16_t>(CPU));
  for (unsigned I = 0; I < 4; ++I)
    OS.emitInt16(0); // Frontend version
  OS.emitInt16(LLVM_VERSION_MAJOR);
  OS.emitInt16(LLVM_VERSION_MINOR);
  OS.emitInt16(LLVM_VERSION_PATCH);
  OS.emitInt16(0);
  emitCString(OS, VersionString);
  endSymbolRecord(OS, RecEnd);
}

void COFFAsmCodeView::emitProcRecord(MCContext &Ctx, MCStreamer &OS,
                                     MCSymbol *Begin, MCSymbol *End,
                                     StringRef DisplayName, bool IsGlobal,
                                     uint32_t TypeIndex) {
  MCSymbol *RecEnd = beginSymbolRecord(
      Ctx, OS, IsGlobal ? SymbolKind::S_GPROC32 : SymbolKind::S_LPROC32);
  OS.emitInt32(0); // PtrParent
  OS.emitInt32(0); // PtrEnd
  OS.emitInt32(0); // PtrNext
  OS.emitAbsoluteSymbolDiff(End, Begin, 4); // CodeSize
  OS.emitInt32(0); // DbgStart
  OS.emitAbsoluteSymbolDiff(End, Begin, 4); // DbgEnd
  OS.emitInt32(TypeIndex); // FunctionType
  OS.emitCOFFSecRel32(Begin, 0); // CodeOffset
  OS.emitCOFFSectionIndex(Begin); // Segment
  OS.emitInt8(0); // Flags
  emitCString(OS, DisplayName);
  endSymbolRecord(OS, RecEnd);

  OS.emitInt16(2);
  OS.emitInt16(static_cast<uint16_t>(SymbolKind::S_END));
}

void COFFAsmCodeView::emitVoidProcDebugTypes(
    MCContext &Ctx, MCStreamer &OS,
    std::optional<StringRef> SourceLinkPayload) {
  MCSection *DebugT = Ctx.getObjectFileInfo()->getCOFFDebugTypesSection();
  OS.switchSection(DebugT);
  OS.emitInt32(COFF::DEBUG_SECTION_MAGIC);

  // 0x1000: LF_ARGLIST (0 args)
  OS.emitInt16(6);
  OS.emitInt16(static_cast<uint16_t>(TypeLeafKind::LF_ARGLIST));
  OS.emitInt32(0);

  // 0x1001: LF_PROCEDURE (void ())
  OS.emitInt16(14);
  OS.emitInt16(static_cast<uint16_t>(TypeLeafKind::LF_PROCEDURE));
  OS.emitInt32(static_cast<uint32_t>(SimpleTypeKind::Void));
  OS.emitInt8(static_cast<uint8_t>(CallingConvention::NearC));
  OS.emitInt8(0); // FunctionOptions
  OS.emitInt16(0); // ParameterCount
  OS.emitInt32(VoidProcArgListIndex); // ArgListType

  // 0x1002: optional LF_STRING_ID for SourceLink
  if (SourceLinkPayload) {
    StringRef Str = *SourceLinkPayload;
    size_t UnpaddedLen = 2 + 4 + Str.size() + 1;
    size_t TotalWithLen = 2 + UnpaddedLen;
    size_t Pad = (4 - (TotalWithLen % 4)) % 4;
    OS.emitInt16(static_cast<uint16_t>(UnpaddedLen + Pad));
    OS.emitInt16(static_cast<uint16_t>(TypeLeafKind::LF_STRING_ID));
    OS.emitInt32(0); // Substring ID = 0
    emitCString(OS, Str);
    for (size_t I = Pad; I > 0; --I)
      OS.emitInt8(static_cast<uint8_t>(0xF0 + I));
  }

  // Keep 1-byte section alignment on .debug$T (matching ml/ml64/armasm).
  DebugT->setAlignment(Align(1));
}
