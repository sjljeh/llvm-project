//===- ArmAsmDebugInfo.cpp - ARMASM CodeView Debug Info Emitter -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "ArmAsmDebugInfo.h"
#include "COFFAsmCodeView.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCObjectFileInfo.h"
#include "llvm/MC/MCSection.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/MD5.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/SHA1.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;
using namespace llvm::codeview;

unsigned ArmAsmDebugInfo::getOrCreateFileNumber(StringRef Filename) {
  std::string Canonical = COFFAsmCodeView::normalizeAbsolutePath(
      Filename, Ctx.getCompilationDir());
  if (Canonical.empty())
    Canonical = COFFAsmCodeView::normalizeAbsolutePath(
        Opts.InputFilename, Ctx.getCompilationDir());

  auto It = FileNumbers.find(Canonical);
  if (It != FileNumbers.end())
    return It->second;

  // Locate file contents for checksum computation (preferring in-memory main
  // buffer if matching, then reading from disk if present).
  std::unique_ptr<MemoryBuffer> DiskBuf;
  std::optional<StringRef> Contents;

  if (const MemoryBuffer *MainBuf =
          SrcMgr.getMemoryBuffer(SrcMgr.getMainFileID())) {
    std::string MainCanon = COFFAsmCodeView::normalizeAbsolutePath(
        Opts.InputFilename.empty() ? MainBuf->getBufferIdentifier()
                                   : StringRef(Opts.InputFilename),
        Ctx.getCompilationDir());
    if (MainCanon == Canonical)
      Contents = MainBuf->getBuffer();
  }
  if (!Contents) {
    if (auto MB = MemoryBuffer::getFile(Canonical)) {
      DiskBuf = std::move(*MB);
      Contents = DiskBuf->getBuffer();
    } else if (auto MB2 = MemoryBuffer::getFile(Filename)) {
      DiskBuf = std::move(*MB2);
      Contents = DiskBuf->getBuffer();
    }
  }

  SmallVector<uint8_t, 32> Checksum;
  unsigned ChecksumKind = static_cast<unsigned>(FileChecksumKind::None);
  if (Contents) {
    ArrayRef<uint8_t> Bytes(
        reinterpret_cast<const uint8_t *>(Contents->data()), Contents->size());
    switch (Opts.DebugHash) {
    case ArmAsmDebugHash::SHA256: {
      std::array<uint8_t, 32> Digest = SHA256::hash(Bytes);
      Checksum.append(Digest.begin(), Digest.end());
      ChecksumKind = static_cast<unsigned>(FileChecksumKind::SHA256);
      break;
    }
    case ArmAsmDebugHash::SHA1: {
      std::array<uint8_t, 20> Digest = SHA1::hash(Bytes);
      Checksum.append(Digest.begin(), Digest.end());
      ChecksumKind = static_cast<unsigned>(FileChecksumKind::SHA1);
      break;
    }
    case ArmAsmDebugHash::MD5: {
      MD5::MD5Result Digest = MD5::hash(Bytes);
      Checksum.append(Digest.begin(), Digest.end());
      ChecksumKind = static_cast<unsigned>(FileChecksumKind::MD5);
      break;
    }
    }
  }

  ArrayRef<uint8_t> StoredChecksum;
  if (!Checksum.empty()) {
    void *Mem = Ctx.allocate(Checksum.size(), 1);
    llvm::copy(Checksum, static_cast<uint8_t *>(Mem));
    StoredChecksum =
        ArrayRef<uint8_t>(static_cast<uint8_t *>(Mem), Checksum.size());
  }

  unsigned FileNo = NextFileNumber++;
  OS.emitCVFileDirective(FileNo, Canonical, StoredChecksum, ChecksumKind);
  FileNumbers[Canonical] = FileNo;
  return FileNo;
}

void ArmAsmDebugInfo::recordLine(MCSection *Section, StringRef Filename,
                                 unsigned LineNo) {
  if (!Section || LineNo == 0)
    return;

  auto It = llvm::find_if(CodeSections, [Section](const CodeSectionInfo &Info) {
    return Info.Section == Section;
  });
  if (It == CodeSections.end()) {
    unsigned FuncId = CodeSections.size();
    MCSymbol *Begin = Ctx.createTempSymbol("armasm_cv_begin");
    MCSymbol *End = Ctx.createTempSymbol("armasm_cv_end");
    OS.emitLabel(Begin);
    OS.emitCVFuncIdDirective(FuncId);
    CodeSections.push_back({Section, Begin, End, FuncId});
    It = std::prev(CodeSections.end());
  }

  unsigned FileNo = getOrCreateFileNumber(Filename);
  OS.emitCVLocDirective(It->FunctionId, FileNo, LineNo, /*Column=*/0,
                        /*PrologueEnd=*/false, /*IsStmt=*/true, StringRef(),
                        SMLoc());
}

void ArmAsmDebugInfo::onProcBegin(MCSymbol *ProcSym, StringRef Name,
                                  bool IsGlobal) {
  if (ActiveProcIdx >= 0)
    onProcEnd();
  ProcInfo Info;
  Info.DisplayName = Name.str();
  Info.Begin = ProcSym;
  Info.End = Ctx.createTempSymbol("armasm_proc_end");
  Info.IsGlobal = IsGlobal;
  ActiveProcIdx = static_cast<int>(Procs.size());
  Procs.push_back(std::move(Info));
}

void ArmAsmDebugInfo::onProcEnd() {
  if (ActiveProcIdx < 0)
    return;
  ProcInfo &Info = Procs[ActiveProcIdx];
  if (Info.End && !Info.End->isDefined())
    OS.emitLabel(Info.End);
  ActiveProcIdx = -1;
}

void ArmAsmDebugInfo::emit(
    std::function<void(unsigned, const Twine &)> EmitError) {
  // Close any unclosed PROC and emit end labels for tracked code sections.
  onProcEnd();
  for (CodeSectionInfo &Sec : CodeSections) {
    OS.switchSection(Sec.Section);
    OS.emitLabel(Sec.End);
  }

  // Ensure the main file is registered even if no instructions were emitted.
  if (FileNumbers.empty() && !Opts.InputFilename.empty())
    getOrCreateFileNumber(Opts.InputFilename);

  // Read optional -sourcelink:<file> JSON payload.
  std::optional<std::string> SourceLinkData;
  if (!Opts.SourceLinkFile.empty()) {
    auto SLBuf = MemoryBuffer::getFile(Opts.SourceLinkFile);
    if (SLBuf) {
      StringRef Payload = (*SLBuf)->getBuffer();
      size_t UnpaddedLen = 2 + 4 + Payload.size() + 1;
      size_t Pad = (4 - ((2 + UnpaddedLen) % 4)) % 4;
      if (UnpaddedLen + Pad > 0xFFFF) {
        if (EmitError)
          EmitError(2209, "sourcelink file exceeds CodeView record size limit: " +
                              Opts.SourceLinkFile);
        return;
      }
      SourceLinkData = Payload.str();
    } else {
      if (EmitError)
        EmitError(2027, "can't open file: " + Opts.SourceLinkFile);
      return;
    }
  }

  // Emit .debug$T containing the shared `void ()` LF_PROCEDURE (0x1001) and
  // optional SourceLink LF_STRING_ID (0x1002).
  bool HasValidProcs = llvm::any_of(Procs, [](const ProcInfo &P) {
    return P.Begin && P.End && P.Begin->isInSection() && P.End->isInSection() &&
           &P.Begin->getSection() == &P.End->getSection();
  });

  if (HasValidProcs || SourceLinkData) {
    std::optional<StringRef> SLPayload;
    if (SourceLinkData)
      SLPayload = StringRef(*SourceLinkData);
    COFFAsmCodeView::emitVoidProcDebugTypes(Ctx, OS, SLPayload);
  }

  // Emit .debug$S using standard MCStreamer CodeView directives.
  MCSection *DebugS = Ctx.getObjectFileInfo()->getCOFFDebugSymbolsSection();
  OS.switchSection(DebugS);
  OS.emitInt32(COFF::DEBUG_SECTION_MAGIC);

  // Module header symbols subsection: S_OBJNAME, S_COMPILE3, optional
  // S_SOURCELINK.
  MCSymbol *HeaderEnd = COFFAsmCodeView::beginSubsection(
      Ctx, OS, DebugSubsectionKind::Symbols);

  COFFAsmCodeView::emitObjNameRecord(
      Ctx, OS,
      COFFAsmCodeView::normalizeAbsolutePath(Opts.ObjectFilename,
                                             Ctx.getCompilationDir()));

  CPUType CPU = CPUType::ARMNT;
  if (Opts.Machine == ArmAsmMachine::ARM64EC)
    CPU = CPUType::ARM64EC;
  else if (Opts.Is64Bit)
    CPU = CPUType::ARM64;
  COFFAsmCodeView::emitCompile3Record(
      Ctx, OS, CPU, static_cast<uint32_t>(SourceLanguage::Masm),
      "LLVM ARM Macro Assembler " LLVM_VERSION_STRING);

  if (SourceLinkData) {
    OS.emitInt16(6);
    OS.emitInt16(static_cast<uint16_t>(SymbolKind::S_SOURCELINK));
    OS.emitInt32(COFFAsmCodeView::SourceLinkTypeIndex);
  }

  COFFAsmCodeView::endSubsection(OS, HeaderEnd);

  // String table, file checksums, and per-section line tables.
  OS.emitCVStringTableDirective();
  OS.emitCVFileChecksumsDirective();
  for (const CodeSectionInfo &Sec : CodeSections)
    OS.emitCVLinetableDirective(Sec.FunctionId, Sec.Begin, Sec.End);

  // Procedure symbols subsection: S_GPROC32 / S_LPROC32 + S_END.
  if (HasValidProcs) {
    MCSymbol *ProcsEnd = COFFAsmCodeView::beginSubsection(
        Ctx, OS, DebugSubsectionKind::Symbols);
    for (const ProcInfo &P : Procs) {
      if (!P.Begin || !P.End || !P.Begin->isInSection() ||
          !P.End->isInSection() ||
          &P.Begin->getSection() != &P.End->getSection())
        continue;
      COFFAsmCodeView::emitProcRecord(Ctx, OS, P.Begin, P.End, P.DisplayName,
                                      P.IsGlobal);
    }
    COFFAsmCodeView::endSubsection(OS, ProcsEnd);
  }

  // Keep 1-byte section alignment on .debug$S without altering WinCOFFObjectWriter.
  DebugS->setAlignment(Align(1));
}
