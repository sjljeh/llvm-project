//===- AsmParserTest.cpp --------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCObjectFileInfo.h"
#include "llvm/MC/MCParser/MCAsmParser.h"
#include "llvm/MC/MCParser/MCTargetAsmParser.h"
#include "llvm/MC/MCParser/MasmParser.h"
#include "llvm/MC/MCSymbolCOFF.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCTargetOptions.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/TargetParser/Triple.h"
#include "gtest/gtest.h"

#include <memory>
#include <string>
#include <vector>

using namespace llvm;

namespace {

TEST(AsmParserTest, SavedDiagHandlerReceivesRemappedLineInfo) {
  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargetMCs();
  llvm::InitializeAllAsmParsers();

  Triple TT("x86_64-pc-linux");
  std::string Error;
  const Target *TheTarget = TargetRegistry::lookupTarget(TT, Error);
  if (!TheTarget)
    GTEST_SKIP();

  MCTargetOptions MCOptions;
  std::unique_ptr<MCRegisterInfo> MRI(TheTarget->createMCRegInfo(TT));
  std::unique_ptr<MCAsmInfo> MAI(
      TheTarget->createMCAsmInfo(*MRI, TT, MCOptions));
  std::unique_ptr<const MCSubtargetInfo> STI(
      TheTarget->createMCSubtargetInfo(TT, "", ""));
  std::unique_ptr<const MCInstrInfo> MII(TheTarget->createMCInstrInfo());

  SourceMgr SrcMgr;
  struct CapturedDiag {
    std::string Filename;
    int LineNo;
    std::string Message;
  };
  std::vector<CapturedDiag> Diags;
  SrcMgr.setDiagHandler(
      [](const SMDiagnostic &Diag, void *Context) {
        auto *Out = static_cast<std::vector<CapturedDiag> *>(Context);
        Out->push_back({std::string(Diag.getFilename()), Diag.getLineNo(),
                        std::string(Diag.getMessage())});
      },
      &Diags);

  SrcMgr.AddNewSourceBuffer(
      MemoryBuffer::getMemBuffer("# 100 \"virtual.s\"\n.error \"boom\"\n",
                                 "real.s"),
      SMLoc());

  MCContext Ctx(TT, *MAI, *MRI, *STI, &SrcMgr);
  std::unique_ptr<MCObjectFileInfo> MOFI(
      TheTarget->createMCObjectFileInfo(Ctx, /*PIC=*/false));
  Ctx.setObjectFileInfo(MOFI.get());

  std::unique_ptr<MCStreamer> Streamer(createNullStreamer(Ctx));
  std::unique_ptr<MCAsmParser> Parser(
      createMCAsmParser(SrcMgr, Ctx, *Streamer, *MAI));
  std::unique_ptr<MCTargetAsmParser> TAP(
      TheTarget->createMCAsmParser(*STI, *Parser, *MII));
  ASSERT_TRUE(TAP);
  Parser->setTargetParser(*TAP);

  EXPECT_TRUE(Parser->Run(/*NoInitialTextSection=*/false));
  ASSERT_EQ(Diags.size(), 1u);
  EXPECT_EQ(Diags[0].Filename, "virtual.s");
  EXPECT_EQ(Diags[0].LineNo, 100);
  EXPECT_EQ(Diags[0].Message, "boom");
}

TEST(AsmParserTest, MasmParserCOFFSymbolVisibility) {
  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargetMCs();
  llvm::InitializeAllAsmParsers();

  Triple TT("x86_64-pc-windows-msvc");
  std::string Error;
  const Target *TheTarget = TargetRegistry::lookupTarget(TT, Error);
  if (!TheTarget)
    GTEST_SKIP();

  MCTargetOptions MCOptions;
  MCOptions.AssemblyLanguage = "masm";
  std::unique_ptr<MCRegisterInfo> MRI(TheTarget->createMCRegInfo(TT));
  std::unique_ptr<MCAsmInfo> MAI(
      TheTarget->createMCAsmInfo(*MRI, TT, MCOptions));
  std::unique_ptr<const MCSubtargetInfo> STI(
      TheTarget->createMCSubtargetInfo(TT, "", ""));
  std::unique_ptr<const MCInstrInfo> MII(TheTarget->createMCInstrInfo());

  SourceMgr SrcMgr;
  SrcMgr.AddNewSourceBuffer(
      MemoryBuffer::getMemBuffer(
          "EXTERN ext_sym:QWORD\n"
          "EXTERNDEF extdef_sym:QWORD\n"
          "MYREC RECORD f1:4, f2:4\n"
          "VAL1 EQU 42\n"
          "VAL2 = 7\n"
          "LEN SIZESTR <hello>\n"
          "POS INSTR <hello>, <ll>\n"
          ".data\n"
          "DQ extdef_sym\n"
          "END\n",
          "coff_vis.asm"),
      SMLoc());

  MCContext Ctx(TT, *MAI, *MRI, *STI, &SrcMgr);
  std::unique_ptr<MCObjectFileInfo> MOFI(
      TheTarget->createMCObjectFileInfo(Ctx, /*PIC=*/false));
  Ctx.setObjectFileInfo(MOFI.get());

  std::unique_ptr<MCStreamer> Streamer(createNullStreamer(Ctx));
  struct tm TM = {};
  std::unique_ptr<MCAsmParser> Parser(
      createMCMasmParser(SrcMgr, Ctx, *Streamer, *MAI, TM));
  std::unique_ptr<MCTargetAsmParser> TAP(
      TheTarget->createMCAsmParser(*STI, *Parser, *MII));
  ASSERT_TRUE(TAP);
  Parser->setTargetParser(*TAP);

  EXPECT_FALSE(Parser->Run(/*NoInitialTextSection=*/true));
  ASSERT_EQ(Ctx.getObjectFileType(), MCContext::IsCOFF);
  auto *ExtSym = static_cast<MCSymbolCOFF *>(Ctx.lookupSymbol("ext_sym"));
  auto *ExtDefSym = static_cast<MCSymbolCOFF *>(Ctx.lookupSymbol("extdef_sym"));
  auto *RecField = static_cast<MCSymbolCOFF *>(Ctx.lookupSymbol("f1"));
  auto *Val1 = static_cast<MCSymbolCOFF *>(Ctx.lookupSymbol("VAL1"));
  ASSERT_TRUE(ExtSym && ExtDefSym && RecField && Val1);
  EXPECT_TRUE(ExtSym->isExternal());
  EXPECT_TRUE(ExtDefSym->isExternal());
  EXPECT_FALSE(RecField->isExternal());
  EXPECT_FALSE(Val1->isExternal());
}

} // namespace
