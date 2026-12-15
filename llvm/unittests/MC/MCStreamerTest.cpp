//===- MCStreamerTest.cpp -------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/SmallVector.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCObjectFileInfo.h"
#include "llvm/MC/MCObjectStreamer.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCSectionCOFF.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCTargetOptions.h"
#include "llvm/MC/MCWinCOFFObjectWriter.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"
#include "gtest/gtest.h"

#include <memory>
#include <string>

using namespace llvm;

namespace {

TEST(MCStreamerTest, PopSectionToEmptyClearsFragmentState) {
  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargetMCs();

  Triple TT("x86_64-pc-windows-msvc");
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

  MCContext Ctx(TT, *MAI, *MRI, *STI);
  std::unique_ptr<MCObjectFileInfo> MOFI(
      TheTarget->createMCObjectFileInfo(Ctx, /*PIC=*/false));
  Ctx.setObjectFileInfo(MOFI.get());

  SmallVector<char, 0> ObjBuf;
  raw_svector_ostream OS(ObjBuf);
  MCCodeEmitter *MCE = TheTarget->createMCCodeEmitter(*MII, Ctx);
  MCAsmBackend *MAB =
      TheTarget->createMCAsmBackend(*STI, *MRI, MCTargetOptions());
  std::unique_ptr<MCObjectWriter> OW = MAB->createObjectWriter(OS);
  std::unique_ptr<MCStreamer> Streamer(TheTarget->createMCObjectStreamer(
      TT, Ctx, std::unique_ptr<MCAsmBackend>(MAB), std::move(OW),
      std::unique_ptr<MCCodeEmitter>(MCE), *STI));

  // Push before any section is active, switch to .text and emit bytes so
  // CurFrag and FragSpace are populated, then pop back to the empty section.
  ASSERT_EQ(Streamer->getCurrentSection().first, nullptr);
  ASSERT_EQ(Streamer->getCurrentFragment(), nullptr);

  Streamer->pushSection();
  Streamer->switchSection(MOFI->getTextSection());
  Streamer->emitInt8(0x90);
  ASSERT_EQ(Streamer->getCurrentSection().first, MOFI->getTextSection());
  ASSERT_NE(Streamer->getCurrentFragment(), nullptr);

  ASSERT_TRUE(Streamer->popSection());
  EXPECT_EQ(Streamer->getCurrentSection().first, nullptr);
  EXPECT_EQ(Streamer->getCurrentFragment(), nullptr);

  // Switching to another section afterwards should emit cleanly without
  // writing into stale fragment space from the popped section.
  Streamer->switchSection(MOFI->getDataSection());
  Streamer->emitInt8(0x42);
  Streamer->finish();
  EXPECT_FALSE(Ctx.hadError());
}

TEST(MCStreamerTest, COFFExecuteSectionIsText) {
  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargetMCs();

  Triple TT("x86_64-pc-windows-msvc");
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

  MCContext Ctx(TT, *MAI, *MRI, *STI);
  MCSectionCOFF *ExecOnly = Ctx.getCOFFSection(
      "EXEC_ONLY", COFF::IMAGE_SCN_MEM_EXECUTE | COFF::IMAGE_SCN_MEM_READ);
  MCSectionCOFF *DataOnly = Ctx.getCOFFSection(
      "DATA_ONLY",
      COFF::IMAGE_SCN_CNT_INITIALIZED_DATA | COFF::IMAGE_SCN_MEM_READ);
  EXPECT_TRUE(ExecOnly->isText());
  EXPECT_FALSE(DataOnly->isText());
}

TEST(MCStreamerTest, ARMNTUnsupportedRelocationReportsError) {
  llvm::InitializeAllTargetInfos();
  llvm::InitializeAllTargetMCs();

  Triple TT("thumbv7-pc-windows-msvc");
  std::string Error;
  const Target *TheTarget = TargetRegistry::lookupTarget(TT, Error);
  if (!TheTarget)
    GTEST_SKIP();

  class UnsupportedARMRelocTargetWriter : public MCWinCOFFObjectTargetWriter {
  public:
    UnsupportedARMRelocTargetWriter()
        : MCWinCOFFObjectTargetWriter(COFF::IMAGE_FILE_MACHINE_ARMNT) {}
    unsigned getRelocType(MCContext &, const MCValue &, const MCFixup &, bool,
                          const MCAsmBackend &) const override {
      return COFF::IMAGE_REL_ARM_BRANCH11;
    }
  };

  MCTargetOptions MCOptions;
  std::unique_ptr<MCRegisterInfo> MRI(TheTarget->createMCRegInfo(TT));
  std::unique_ptr<MCAsmInfo> MAI(
      TheTarget->createMCAsmInfo(*MRI, TT, MCOptions));
  std::unique_ptr<const MCSubtargetInfo> STI(
      TheTarget->createMCSubtargetInfo(TT, "", ""));
  std::unique_ptr<const MCInstrInfo> MII(TheTarget->createMCInstrInfo());

  SourceMgr SrcMgr;
  std::string DiagMessages;
  MCContext Ctx(TT, *MAI, *MRI, *STI, &SrcMgr);
  Ctx.setDiagnosticHandler([&](const SMDiagnostic &Diag, bool,
                               const SourceMgr &,
                               std::vector<const MDNode *> &) {
    DiagMessages += Diag.getMessage();
    DiagMessages += "\n";
  });
  std::unique_ptr<MCObjectFileInfo> MOFI(
      TheTarget->createMCObjectFileInfo(Ctx, /*PIC=*/false));
  Ctx.setObjectFileInfo(MOFI.get());

  SmallVector<char, 0> ObjBuf;
  raw_svector_ostream OS(ObjBuf);
  MCCodeEmitter *MCE = TheTarget->createMCCodeEmitter(*MII, Ctx);
  MCAsmBackend *MAB =
      TheTarget->createMCAsmBackend(*STI, *MRI, MCTargetOptions());
  std::unique_ptr<MCObjectWriter> OW = createWinCOFFObjectWriter(
      std::make_unique<UnsupportedARMRelocTargetWriter>(), OS);
  std::unique_ptr<MCStreamer> Streamer(TheTarget->createMCObjectStreamer(
      TT, Ctx, std::unique_ptr<MCAsmBackend>(MAB), std::move(OW),
      std::unique_ptr<MCCodeEmitter>(MCE), *STI));

  Streamer->switchSection(MOFI->getTextSection());
  MCSymbol *ExtSym = Ctx.getOrCreateSymbol("ext_target");
  Streamer->emitValue(MCSymbolRefExpr::create(ExtSym, Ctx), 4);
  Streamer->finish();

  EXPECT_TRUE(Ctx.hadError());
  EXPECT_NE(DiagMessages.find("unsupported relocation"), std::string::npos)
      << DiagMessages;
}

} // namespace
