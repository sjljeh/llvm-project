//===- WinEH4EncodingTest.cpp ---------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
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
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCTargetOptions.h"
#include "llvm/MC/MCWinEH4.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/MemoryBufferRef.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/TargetParser/Triple.h"
#include "gtest/gtest.h"

#include <array>
#include <cstdint>
#include <initializer_list>
#include <string>

using namespace llvm;

namespace {

static void checkEncoding(uint32_t Value,
                          std::initializer_list<uint8_t> Expected) {
  std::array<uint8_t, 5> Buffer{};
  unsigned Size = encodeWinEH4Unsigned(Value, Buffer.data());
  EXPECT_EQ(Size, Expected.size());
  EXPECT_EQ(ArrayRef(Buffer).take_front(Size), ArrayRef(Expected));
}

TEST(WinEH4EncodingTest, UnsignedBoundaries) {
  checkEncoding(0, {0x00});
  checkEncoding((1U << 7) - 1, {0xfe});
  checkEncoding(1U << 7, {0x01, 0x02});

  checkEncoding((1U << 14) - 1, {0xfd, 0xff});
  checkEncoding(1U << 14, {0x03, 0x00, 0x02});

  checkEncoding((1U << 21) - 1, {0xfb, 0xff, 0xff});
  checkEncoding(1U << 21, {0x07, 0x00, 0x00, 0x02});

  checkEncoding((1U << 28) - 1, {0xf7, 0xff, 0xff, 0xff});
  checkEncoding(1U << 28, {0x0f, 0x00, 0x00, 0x00, 0x10});
  checkEncoding(UINT32_MAX, {0x0f, 0xff, 0xff, 0xff, 0xff});
}

TEST(WinEH4EncodingTest, MonotonicMinSizePadding) {
  std::array<uint8_t, 5> Buffer{};
  EXPECT_EQ(encodeWinEH4Unsigned(0, Buffer.data(), /*MinSize=*/2), 2u);
  EXPECT_EQ(ArrayRef(Buffer).take_front(2), ArrayRef<uint8_t>({0x01, 0x00}));
  EXPECT_EQ(encodeWinEH4Unsigned(5, Buffer.data(), /*MinSize=*/3), 3u);
  EXPECT_EQ(ArrayRef(Buffer).take_front(3),
            ArrayRef<uint8_t>({0x2b, 0x00, 0x00}));
  EXPECT_EQ(encodeWinEH4Unsigned(5, Buffer.data(), /*MinSize=*/4), 4u);
  EXPECT_EQ(ArrayRef(Buffer).take_front(4),
            ArrayRef<uint8_t>({0x57, 0x00, 0x00, 0x00}));
  EXPECT_EQ(encodeWinEH4Unsigned(5, Buffer.data(), /*MinSize=*/5), 5u);
  EXPECT_EQ(ArrayRef(Buffer).take_front(5),
            ArrayRef<uint8_t>({0x0f, 0x05, 0x00, 0x00, 0x00}));
}

class WinEH4StreamerTest : public ::testing::Test {
protected:
  static constexpr const char *TripleName = "x86_64-pc-windows-msvc";
  Triple TT;
  const Target *TheTarget = nullptr;
  std::unique_ptr<MCRegisterInfo> MRI;
  std::unique_ptr<MCAsmInfo> MAI;
  std::unique_ptr<const MCSubtargetInfo> STI;
  MCTargetOptions MCOptions;

  struct StreamerContext {
    SourceMgr SrcMgr;
    std::string DiagMessages;
    std::unique_ptr<MCContext> Ctx;
    std::unique_ptr<MCObjectFileInfo> MOFI;
    std::unique_ptr<const MCInstrInfo> MII;
    std::unique_ptr<MCStreamer> Streamer;
  };

  WinEH4StreamerTest() : TT(TripleName) {
    llvm::InitializeAllTargetInfos();
    llvm::InitializeAllTargetMCs();

    std::string Error;
    TheTarget = TargetRegistry::lookupTarget(TT, Error);
    if (!TheTarget)
      return;

    MRI.reset(TheTarget->createMCRegInfo(TT));
    MAI.reset(TheTarget->createMCAsmInfo(*MRI, TT, MCOptions));
    STI.reset(TheTarget->createMCSubtargetInfo(TT, "", ""));
  }

  std::unique_ptr<StreamerContext> createStreamer(raw_pwrite_stream &OS) {
    auto Res = std::make_unique<StreamerContext>();
    Res->Ctx =
        std::make_unique<MCContext>(TT, *MAI, *MRI, *STI, &Res->SrcMgr);
    Res->Ctx->setDiagnosticHandler(
        [Msgs = &Res->DiagMessages](const SMDiagnostic &Diag, bool,
                                    const SourceMgr &,
                                    std::vector<const MDNode *> &) {
          *Msgs += Diag.getMessage();
          *Msgs += "\n";
        });
    Res->MOFI.reset(
        TheTarget->createMCObjectFileInfo(*Res->Ctx, /*PIC=*/false));
    Res->Ctx->setObjectFileInfo(Res->MOFI.get());

    Res->MII.reset(TheTarget->createMCInstrInfo());
    MCCodeEmitter *MCE = TheTarget->createMCCodeEmitter(*Res->MII, *Res->Ctx);
    MCAsmBackend *MAB =
        TheTarget->createMCAsmBackend(*STI, *MRI, MCTargetOptions());
    std::unique_ptr<MCObjectWriter> OW = MAB->createObjectWriter(OS);
    Res->Streamer.reset(TheTarget->createMCObjectStreamer(
        TT, *Res->Ctx, std::unique_ptr<MCAsmBackend>(MAB), std::move(OW),
        std::unique_ptr<MCCodeEmitter>(MCE), *STI));
    return Res;
  }
};

TEST_F(WinEH4StreamerTest, RelaxSymbolDifferences) {
  if (!TheTarget)
    GTEST_SKIP();

  SmallVector<char, 0> ObjBuf;
  raw_svector_ostream OS(ObjBuf);
  auto SC = createStreamer(OS);
  MCStreamer &S = *SC->Streamer;
  MCContext &Ctx = *SC->Ctx;

  MCSection *TextSec = SC->MOFI->getTextSection();
  MCSection *DataSec = SC->MOFI->getReadOnlySection();

  // Emit labels in .text at offsets that cross 1-, 2-, and 3-byte WinEH4
  // encoding boundaries (0, 127, 128, 16384).
  S.switchSection(TextSec);
  MCSymbol *Start = Ctx.createTempSymbol("start");
  MCSymbol *At127 = Ctx.createTempSymbol("at127");
  MCSymbol *At128 = Ctx.createTempSymbol("at128");
  MCSymbol *At16384 = Ctx.createTempSymbol("at16384");

  S.emitLabel(Start);
  S.emitZeros(127);
  S.emitLabel(At127);
  S.emitZeros(1);
  S.emitLabel(At128);
  S.emitZeros(16384 - 128);
  S.emitLabel(At16384);

  auto diff = [&](MCSymbol *End, MCSymbol *Begin) {
    return MCBinaryExpr::createSub(MCSymbolRefExpr::create(End, Ctx),
                                   MCSymbolRefExpr::create(Begin, Ctx), Ctx);
  };

  S.switchSection(DataSec);
  S.emitWinEH4Value(diff(Start, Start));
  S.emitWinEH4Value(diff(At127, Start));
  S.emitWinEH4Value(diff(At128, Start));
  S.emitWinEH4Value(diff(At16384, Start));

  // Also test self-referential forward delta relaxation in the same section:
  // SelfEnd - SelfStart includes the relaxed FT_WinEH4 fragment itself (1 byte)
  // plus 127 bytes = 128, which forces relaxation from 1 byte to 2 bytes (total
  // 129).
  MCSymbol *SelfStart = Ctx.createTempSymbol("self_start");
  MCSymbol *SelfEnd = Ctx.createTempSymbol("self_end");
  S.emitLabel(SelfStart);
  S.emitWinEH4Value(diff(SelfEnd, SelfStart));
  S.emitZeros(127);
  S.emitLabel(SelfEnd);

  S.finish();
  ASSERT_FALSE(Ctx.hadError()) << SC->DiagMessages;

  auto ObjOrErr = object::ObjectFile::createObjectFile(
      MemoryBufferRef(StringRef(ObjBuf.data(), ObjBuf.size()), "eh4.o"));
  ASSERT_TRUE(static_cast<bool>(ObjOrErr));

  StringRef RDataContents;
  for (const auto &Sec : (*ObjOrErr)->sections()) {
    auto NameOrErr = Sec.getName();
    ASSERT_TRUE(static_cast<bool>(NameOrErr));
    if (*NameOrErr == ".rdata") {
      auto ContentsOrErr = Sec.getContents();
      ASSERT_TRUE(static_cast<bool>(ContentsOrErr));
      RDataContents = *ContentsOrErr;
      break;
    }
  }
  ASSERT_FALSE(RDataContents.empty());

  // Expected prefix:
  //   0     -> 0x00
  //   127   -> 0xfe
  //   128   -> 0x01, 0x02
  //   16384 -> 0x03, 0x00, 0x02
  //   129   -> 0x05, 0x02  (2 bytes for fragment + 127 zeros = 129)
  const uint8_t ExpectedPrefix[] = {
      0x00, 0xfe, 0x01, 0x02, 0x03, 0x00, 0x02, 0x05, 0x02,
  };
  ASSERT_GE(RDataContents.size(), sizeof(ExpectedPrefix) + 127);
  EXPECT_EQ(arrayRefFromStringRef(RDataContents).take_front(
                sizeof(ExpectedPrefix)),
            ArrayRef(ExpectedPrefix));
}

TEST_F(WinEH4StreamerTest, RelaxInvalidValuesReportError) {
  if (!TheTarget)
    GTEST_SKIP();

  SmallVector<char, 0> ObjBuf;
  raw_svector_ostream OS(ObjBuf);
  auto SC = createStreamer(OS);
  MCStreamer &S = *SC->Streamer;
  MCContext &Ctx = *SC->Ctx;

  S.switchSection(SC->MOFI->getTextSection());
  MCSymbol *A = Ctx.createTempSymbol("a");
  MCSymbol *B = Ctx.createTempSymbol("b");
  S.emitLabel(A);
  S.emitZeros(4);
  S.emitLabel(B);

  // Negative symbol difference (A - B = -4) must report an error during
  // relaxation.
  S.switchSection(SC->MOFI->getReadOnlySection());
  S.emitWinEH4Value(MCBinaryExpr::createSub(MCSymbolRefExpr::create(A, Ctx),
                                            MCSymbolRefExpr::create(B, Ctx),
                                            Ctx));
  // Out-of-range constant (> UINT32_MAX) also falls through to FT_WinEH4 and
  // reports an error during relaxation.
  S.emitWinEH4Value(MCConstantExpr::create(int64_t{1} << 32, Ctx));

  S.finish();
  EXPECT_TRUE(Ctx.hadError());
  EXPECT_NE(SC->DiagMessages.find(
                "FH4 compressed expression is not a 32-bit unsigned absolute value"),
            std::string::npos)
      << SC->DiagMessages;
}

} // namespace
