//===-- RISCVMCTargetDesc.cpp - RISC-V Target Descriptions ----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// This file provides RISC-V specific target descriptions.
///
//===----------------------------------------------------------------------===//

#include "RISCVMCTargetDesc.h"
#include "RISCVELFStreamer.h"
#include "RISCVInstPrinter.h"
#include "RISCVMCAsmInfo.h"
#include "RISCVMCObjectFileInfo.h"
#include "RISCVMCOptions.h"
#include "RISCVTargetStreamer.h"
#include "TargetInfo/RISCVTargetInfo.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCInstrAnalysis.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCObjectFileInfo.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Option/LibraryOptions.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <bitset>

#define GET_INSTRINFO_MC_DESC
#define ENABLE_INSTR_PREDICATE_VERIFIER
#define GET_INSTRINFO_NAMED_OPS
#include "RISCVGenInstrInfo.inc"

#define GET_REGINFO_MC_DESC
#include "RISCVGenRegisterInfo.inc"

#define GET_SUBTARGETINFO_MC_DESC
#include "RISCVGenSubtargetInfo.inc"

#define OPTIONS_STRUCT_DEFS
#include "RISCVMCOptions.inc"

using namespace llvm;

static MCInstrInfo *createRISCVMCInstrInfo() {
  MCInstrInfo *X = new MCInstrInfo();
  InitRISCVMCInstrInfo(X);
  return X;
}

void RISCV_MC::initLLVMToCVRegMapping(MCRegisterInfo *MRI) {
  // Mapping from CodeView register ID to LLVM MC register ID (Spec §8.1).
  static const struct {
    codeview::RegisterId CVReg;
    MCPhysReg Reg;
  } RegMap[] = {
      // 64-bit GPRs (x0..x31)
      {codeview::RegisterId::RISCV64_X0, RISCV::X0},
      {codeview::RegisterId::RISCV64_X1, RISCV::X1},
      {codeview::RegisterId::RISCV64_X2, RISCV::X2},
      {codeview::RegisterId::RISCV64_X3, RISCV::X3},
      {codeview::RegisterId::RISCV64_X4, RISCV::X4},
      {codeview::RegisterId::RISCV64_X5, RISCV::X5},
      {codeview::RegisterId::RISCV64_X6, RISCV::X6},
      {codeview::RegisterId::RISCV64_X7, RISCV::X7},
      {codeview::RegisterId::RISCV64_X8, RISCV::X8},
      {codeview::RegisterId::RISCV64_X9, RISCV::X9},
      {codeview::RegisterId::RISCV64_X10, RISCV::X10},
      {codeview::RegisterId::RISCV64_X11, RISCV::X11},
      {codeview::RegisterId::RISCV64_X12, RISCV::X12},
      {codeview::RegisterId::RISCV64_X13, RISCV::X13},
      {codeview::RegisterId::RISCV64_X14, RISCV::X14},
      {codeview::RegisterId::RISCV64_X15, RISCV::X15},
      {codeview::RegisterId::RISCV64_X16, RISCV::X16},
      {codeview::RegisterId::RISCV64_X17, RISCV::X17},
      {codeview::RegisterId::RISCV64_X18, RISCV::X18},
      {codeview::RegisterId::RISCV64_X19, RISCV::X19},
      {codeview::RegisterId::RISCV64_X20, RISCV::X20},
      {codeview::RegisterId::RISCV64_X21, RISCV::X21},
      {codeview::RegisterId::RISCV64_X22, RISCV::X22},
      {codeview::RegisterId::RISCV64_X23, RISCV::X23},
      {codeview::RegisterId::RISCV64_X24, RISCV::X24},
      {codeview::RegisterId::RISCV64_X25, RISCV::X25},
      {codeview::RegisterId::RISCV64_X26, RISCV::X26},
      {codeview::RegisterId::RISCV64_X27, RISCV::X27},
      {codeview::RegisterId::RISCV64_X28, RISCV::X28},
      {codeview::RegisterId::RISCV64_X29, RISCV::X29},
      {codeview::RegisterId::RISCV64_X30, RISCV::X30},
      {codeview::RegisterId::RISCV64_X31, RISCV::X31},
      // 64-bit FP registers (D)
      {codeview::RegisterId::RISCV64_F0, RISCV::F0_D},
      {codeview::RegisterId::RISCV64_F1, RISCV::F1_D},
      {codeview::RegisterId::RISCV64_F2, RISCV::F2_D},
      {codeview::RegisterId::RISCV64_F3, RISCV::F3_D},
      {codeview::RegisterId::RISCV64_F4, RISCV::F4_D},
      {codeview::RegisterId::RISCV64_F5, RISCV::F5_D},
      {codeview::RegisterId::RISCV64_F6, RISCV::F6_D},
      {codeview::RegisterId::RISCV64_F7, RISCV::F7_D},
      {codeview::RegisterId::RISCV64_F8, RISCV::F8_D},
      {codeview::RegisterId::RISCV64_F9, RISCV::F9_D},
      {codeview::RegisterId::RISCV64_F10, RISCV::F10_D},
      {codeview::RegisterId::RISCV64_F11, RISCV::F11_D},
      {codeview::RegisterId::RISCV64_F12, RISCV::F12_D},
      {codeview::RegisterId::RISCV64_F13, RISCV::F13_D},
      {codeview::RegisterId::RISCV64_F14, RISCV::F14_D},
      {codeview::RegisterId::RISCV64_F15, RISCV::F15_D},
      {codeview::RegisterId::RISCV64_F16, RISCV::F16_D},
      {codeview::RegisterId::RISCV64_F17, RISCV::F17_D},
      {codeview::RegisterId::RISCV64_F18, RISCV::F18_D},
      {codeview::RegisterId::RISCV64_F19, RISCV::F19_D},
      {codeview::RegisterId::RISCV64_F20, RISCV::F20_D},
      {codeview::RegisterId::RISCV64_F21, RISCV::F21_D},
      {codeview::RegisterId::RISCV64_F22, RISCV::F22_D},
      {codeview::RegisterId::RISCV64_F23, RISCV::F23_D},
      {codeview::RegisterId::RISCV64_F24, RISCV::F24_D},
      {codeview::RegisterId::RISCV64_F25, RISCV::F25_D},
      {codeview::RegisterId::RISCV64_F26, RISCV::F26_D},
      {codeview::RegisterId::RISCV64_F27, RISCV::F27_D},
      {codeview::RegisterId::RISCV64_F28, RISCV::F28_D},
      {codeview::RegisterId::RISCV64_F29, RISCV::F29_D},
      {codeview::RegisterId::RISCV64_F30, RISCV::F30_D},
      {codeview::RegisterId::RISCV64_F31, RISCV::F31_D},
      // 32-bit FP sub-registers (F)
      {codeview::RegisterId::RISCV64_F0_32, RISCV::F0_F},
      {codeview::RegisterId::RISCV64_F1_32, RISCV::F1_F},
      {codeview::RegisterId::RISCV64_F2_32, RISCV::F2_F},
      {codeview::RegisterId::RISCV64_F3_32, RISCV::F3_F},
      {codeview::RegisterId::RISCV64_F4_32, RISCV::F4_F},
      {codeview::RegisterId::RISCV64_F5_32, RISCV::F5_F},
      {codeview::RegisterId::RISCV64_F6_32, RISCV::F6_F},
      {codeview::RegisterId::RISCV64_F7_32, RISCV::F7_F},
      {codeview::RegisterId::RISCV64_F8_32, RISCV::F8_F},
      {codeview::RegisterId::RISCV64_F9_32, RISCV::F9_F},
      {codeview::RegisterId::RISCV64_F10_32, RISCV::F10_F},
      {codeview::RegisterId::RISCV64_F11_32, RISCV::F11_F},
      {codeview::RegisterId::RISCV64_F12_32, RISCV::F12_F},
      {codeview::RegisterId::RISCV64_F13_32, RISCV::F13_F},
      {codeview::RegisterId::RISCV64_F14_32, RISCV::F14_F},
      {codeview::RegisterId::RISCV64_F15_32, RISCV::F15_F},
      {codeview::RegisterId::RISCV64_F16_32, RISCV::F16_F},
      {codeview::RegisterId::RISCV64_F17_32, RISCV::F17_F},
      {codeview::RegisterId::RISCV64_F18_32, RISCV::F18_F},
      {codeview::RegisterId::RISCV64_F19_32, RISCV::F19_F},
      {codeview::RegisterId::RISCV64_F20_32, RISCV::F20_F},
      {codeview::RegisterId::RISCV64_F21_32, RISCV::F21_F},
      {codeview::RegisterId::RISCV64_F22_32, RISCV::F22_F},
      {codeview::RegisterId::RISCV64_F23_32, RISCV::F23_F},
      {codeview::RegisterId::RISCV64_F24_32, RISCV::F24_F},
      {codeview::RegisterId::RISCV64_F25_32, RISCV::F25_F},
      {codeview::RegisterId::RISCV64_F26_32, RISCV::F26_F},
      {codeview::RegisterId::RISCV64_F27_32, RISCV::F27_F},
      {codeview::RegisterId::RISCV64_F28_32, RISCV::F28_F},
      {codeview::RegisterId::RISCV64_F29_32, RISCV::F29_F},
      {codeview::RegisterId::RISCV64_F30_32, RISCV::F30_F},
      {codeview::RegisterId::RISCV64_F31_32, RISCV::F31_F},
      // 16-bit FP sub-registers (Zfhmin / Zfh)
      {codeview::RegisterId::RISCV64_F0_16, RISCV::F0_H},
      {codeview::RegisterId::RISCV64_F1_16, RISCV::F1_H},
      {codeview::RegisterId::RISCV64_F2_16, RISCV::F2_H},
      {codeview::RegisterId::RISCV64_F3_16, RISCV::F3_H},
      {codeview::RegisterId::RISCV64_F4_16, RISCV::F4_H},
      {codeview::RegisterId::RISCV64_F5_16, RISCV::F5_H},
      {codeview::RegisterId::RISCV64_F6_16, RISCV::F6_H},
      {codeview::RegisterId::RISCV64_F7_16, RISCV::F7_H},
      {codeview::RegisterId::RISCV64_F8_16, RISCV::F8_H},
      {codeview::RegisterId::RISCV64_F9_16, RISCV::F9_H},
      {codeview::RegisterId::RISCV64_F10_16, RISCV::F10_H},
      {codeview::RegisterId::RISCV64_F11_16, RISCV::F11_H},
      {codeview::RegisterId::RISCV64_F12_16, RISCV::F12_H},
      {codeview::RegisterId::RISCV64_F13_16, RISCV::F13_H},
      {codeview::RegisterId::RISCV64_F14_16, RISCV::F14_H},
      {codeview::RegisterId::RISCV64_F15_16, RISCV::F15_H},
      {codeview::RegisterId::RISCV64_F16_16, RISCV::F16_H},
      {codeview::RegisterId::RISCV64_F17_16, RISCV::F17_H},
      {codeview::RegisterId::RISCV64_F18_16, RISCV::F18_H},
      {codeview::RegisterId::RISCV64_F19_16, RISCV::F19_H},
      {codeview::RegisterId::RISCV64_F20_16, RISCV::F20_H},
      {codeview::RegisterId::RISCV64_F21_16, RISCV::F21_H},
      {codeview::RegisterId::RISCV64_F22_16, RISCV::F22_H},
      {codeview::RegisterId::RISCV64_F23_16, RISCV::F23_H},
      {codeview::RegisterId::RISCV64_F24_16, RISCV::F24_H},
      {codeview::RegisterId::RISCV64_F25_16, RISCV::F25_H},
      {codeview::RegisterId::RISCV64_F26_16, RISCV::F26_H},
      {codeview::RegisterId::RISCV64_F27_16, RISCV::F27_H},
      {codeview::RegisterId::RISCV64_F28_16, RISCV::F28_H},
      {codeview::RegisterId::RISCV64_F29_16, RISCV::F29_H},
      {codeview::RegisterId::RISCV64_F30_16, RISCV::F30_H},
      {codeview::RegisterId::RISCV64_F31_16, RISCV::F31_H},
      // Scalable RVV vector registers (V 1.0)
      {codeview::RegisterId::RISCV64_V0, RISCV::V0},
      {codeview::RegisterId::RISCV64_V1, RISCV::V1},
      {codeview::RegisterId::RISCV64_V2, RISCV::V2},
      {codeview::RegisterId::RISCV64_V3, RISCV::V3},
      {codeview::RegisterId::RISCV64_V4, RISCV::V4},
      {codeview::RegisterId::RISCV64_V5, RISCV::V5},
      {codeview::RegisterId::RISCV64_V6, RISCV::V6},
      {codeview::RegisterId::RISCV64_V7, RISCV::V7},
      {codeview::RegisterId::RISCV64_V8, RISCV::V8},
      {codeview::RegisterId::RISCV64_V9, RISCV::V9},
      {codeview::RegisterId::RISCV64_V10, RISCV::V10},
      {codeview::RegisterId::RISCV64_V11, RISCV::V11},
      {codeview::RegisterId::RISCV64_V12, RISCV::V12},
      {codeview::RegisterId::RISCV64_V13, RISCV::V13},
      {codeview::RegisterId::RISCV64_V14, RISCV::V14},
      {codeview::RegisterId::RISCV64_V15, RISCV::V15},
      {codeview::RegisterId::RISCV64_V16, RISCV::V16},
      {codeview::RegisterId::RISCV64_V17, RISCV::V17},
      {codeview::RegisterId::RISCV64_V18, RISCV::V18},
      {codeview::RegisterId::RISCV64_V19, RISCV::V19},
      {codeview::RegisterId::RISCV64_V20, RISCV::V20},
      {codeview::RegisterId::RISCV64_V21, RISCV::V21},
      {codeview::RegisterId::RISCV64_V22, RISCV::V22},
      {codeview::RegisterId::RISCV64_V23, RISCV::V23},
      {codeview::RegisterId::RISCV64_V24, RISCV::V24},
      {codeview::RegisterId::RISCV64_V25, RISCV::V25},
      {codeview::RegisterId::RISCV64_V26, RISCV::V26},
      {codeview::RegisterId::RISCV64_V27, RISCV::V27},
      {codeview::RegisterId::RISCV64_V28, RISCV::V28},
      {codeview::RegisterId::RISCV64_V29, RISCV::V29},
      {codeview::RegisterId::RISCV64_V30, RISCV::V30},
      {codeview::RegisterId::RISCV64_V31, RISCV::V31},
  };
  for (const auto &Entry : RegMap)
    MRI->mapLLVMRegToCVReg(Entry.Reg, static_cast<int>(Entry.CVReg));
}

static MCRegisterInfo *createRISCVMCRegisterInfo(const Triple &TT) {
  MCRegisterInfo *X = new MCRegisterInfo();
  InitRISCVMCRegisterInfo(X, RISCV::X1);
  RISCV_MC::initLLVMToCVRegMapping(X);
  return X;
}

static MCAsmInfo *createRISCVMCAsmInfo(const MCRegisterInfo &MRI,
                                       const Triple &TT,
                                       const MCTargetOptions &Options) {
  MCAsmInfo *MAI = nullptr;
  if (TT.isOSBinFormatELF())
    MAI = new RISCVMCAsmInfo(TT, Options);
  else if (TT.isOSBinFormatMachO())
    MAI = new RISCVMCAsmInfoDarwin(Options);
  else if (TT.isOSBinFormatCOFF()) {
    if (TT.isWindowsGNUEnvironment())
      MAI = new RISCVMCAsmInfoGNUCOFF(Options);
    else
      MAI = new RISCVMCAsmInfoMicrosoftCOFF(Options);
  } else
    reportFatalUsageError("unsupported object format");

  unsigned SP = MRI.getDwarfRegNum(RISCV::X2, true);
  MCCFIInstruction Inst = MCCFIInstruction::cfiDefCfa(nullptr, SP, 0);
  MAI->addInitialFrameState(Inst);

  return MAI;
}

static MCObjectFileInfo *
createRISCVMCObjectFileInfo(MCContext &Ctx, bool PIC,
                            bool LargeCodeModel = false) {
  MCObjectFileInfo *MOFI = new RISCVMCObjectFileInfo();
  MOFI->initMCObjectFileInfo(Ctx, PIC, LargeCodeModel);
  return MOFI;
}

void RISCV::updateCZceFeatureImplications(MCSubtargetInfo &STI) {
  // Zce implies Zcmp and Zcmt, except on RV64Y where they conflict with Zcy.
  if (STI.hasFeature(RISCV::FeatureStdExtZce) &&
      !(STI.hasFeature(RISCV::Feature64Bit) &&
        STI.hasFeature(RISCV::FeatureStdExtY)))
    STI.SetFeatureBitsTransitively(
        {RISCV::FeatureStdExtZcmp, RISCV::FeatureStdExtZcmt});

  // Add Zcy if Y and C or Zce are enabled.
  if (STI.hasFeature(RISCV::FeatureStdExtY) &&
      (STI.hasFeature(RISCV::FeatureStdExtC) ||
       STI.hasFeature(RISCV::FeatureStdExtZce)) &&
      !STI.hasFeature(RISCV::FeatureStdExtZcy))
    STI.ToggleFeature(RISCV::FeatureStdExtZcy);

  // Add Zcd if C and D are enabled and we aren't targeting 64-bit RVY.
  if (STI.hasFeature(RISCV::FeatureStdExtC) &&
      STI.hasFeature(RISCV::FeatureStdExtD) &&
      !STI.hasFeature(RISCV::FeatureStdExtZcd) &&
      !(STI.hasFeature(RISCV::Feature64Bit) &&
        STI.hasFeature(RISCV::FeatureStdExtY)))
    STI.ToggleFeature(RISCV::FeatureStdExtZcd);

  // Add Zcf if F and C or Zce are enabled on RV32 and Y is not enabled.
  if (!STI.hasFeature(RISCV::FeatureStdExtZcf) &&
      !STI.hasFeature(RISCV::Feature64Bit) &&
      !STI.hasFeature(RISCV::FeatureStdExtY) &&
      STI.hasFeature(RISCV::FeatureStdExtF) &&
      (STI.hasFeature(RISCV::FeatureStdExtC) ||
       STI.hasFeature(RISCV::FeatureStdExtZce)))
    STI.ToggleFeature(RISCV::FeatureStdExtZcf);

  // We don't infer C or Zce because no code should be looking at those
  // subtarget feature flags and they can cause issues like #229758.
}

static MCSubtargetInfo *
createRISCVMCSubtargetInfo(const Triple &TT, StringRef CPU, StringRef FS) {
  if (CPU.empty() || CPU == "generic")
    CPU = TT.isArch64Bit() ? "generic-rv64" : "generic-rv32";

  std::string EffectiveFS;
  if (TT.isOSWindows() && TT.isRISCV64() && CPU != "help") {
    EffectiveFS = "+rva22u64";
    if (!FS.empty()) {
      EffectiveFS += ',';
      EffectiveFS += FS;
    }
    FS = EffectiveFS;
  }

  MCSubtargetInfo *X =
      createRISCVMCSubtargetInfoImpl(TT, CPU, /*TuneCPU*/ CPU, FS);

  // If the CPU is "help" fill in 64 or 32 bit feature so we can pass
  // RISCVFeatures::validate.
  // FIXME: Why does llvm-mc still expect a source file with -mcpu=help?
  if (CPU == "help") {
    llvm::FeatureBitset Features = X->getFeatureBits();
    if (TT.isArch64Bit())
      Features.set(RISCV::Feature64Bit);
    else
      Features.set(RISCV::Feature32Bit);
    X->setFeatureBits(Features);
  }

  if (TT.isOSBinFormatCOFF() && X->hasFeature(RISCV::FeatureRelax))
    X->ToggleFeature(RISCV::FeatureRelax);

  RISCV::updateCZceFeatureImplications(*X);

  return X;
}

static MCInstPrinter *createRISCVMCInstPrinter(const Triple &T,
                                               unsigned SyntaxVariant,
                                               const MCAsmInfo &MAI,
                                               const MCInstrInfo &MII,
                                               const MCRegisterInfo &MRI) {
  return new RISCVInstPrinter(MAI, MII, MRI);
}

static MCTargetStreamer *
createRISCVObjectTargetStreamer(MCStreamer &S, const MCSubtargetInfo &STI) {
  const Triple &TT = STI.getTargetTriple();
  if (TT.isOSBinFormatELF())
    return new RISCVTargetELFStreamer(S, STI);
  if (TT.isOSBinFormatCOFF())
    return new RISCVTargetWinCOFFStreamer(S);
  return new RISCVTargetStreamer(S);
}

static MCStreamer *
createMachOStreamer(MCContext &Ctx, std::unique_ptr<MCAsmBackend> &&TAB,
                    std::unique_ptr<MCObjectWriter> &&OW,
                    std::unique_ptr<MCCodeEmitter> &&Emitter) {
  return createMachOStreamer(Ctx, std::move(TAB), std::move(OW),
                             std::move(Emitter),
                             /*DWARFMustBeAtTheEnd*/ false,
                             /*LabelSections*/ true);
}

static MCTargetStreamer *
createRISCVAsmTargetStreamer(MCStreamer &S, formatted_raw_ostream &OS,
                             MCInstPrinter *InstPrint) {
  return new RISCVTargetAsmStreamer(S, OS);
}

static MCTargetStreamer *createRISCVNullTargetStreamer(MCStreamer &S) {
  return new RISCVTargetStreamer(S);
}

namespace {

class RISCVMCInstrAnalysis : public MCInstrAnalysis {
  int64_t GPRState[31] = {};
  std::bitset<31> GPRValidMask;

  static bool isGPR(MCRegister Reg) {
    return Reg >= RISCV::X0 && Reg <= RISCV::X31;
  }
  static bool isYGPR(MCRegister Reg) {
    return Reg >= RISCV::X0_Y && Reg <= RISCV::X31_Y;
  }
  static bool isZeroReg(MCRegister Reg) {
    return Reg == RISCV::X0 || Reg == RISCV::X0_Y;
  }

  static unsigned getRegIndex(MCRegister Reg) {
    if (isYGPR(Reg)) {
      assert(Reg != RISCV::X0_Y && "Invalid GPR reg");
      return Reg - RISCV::X1_Y;
    }
    assert(isGPR(Reg) && Reg != RISCV::X0 && "Invalid GPR reg");
    return Reg - RISCV::X1;
  }

  void setGPRState(MCRegister Reg, std::optional<int64_t> Value) {
    if (isZeroReg(Reg))
      return;

    auto Index = getRegIndex(Reg);

    if (Value) {
      GPRState[Index] = *Value;
      GPRValidMask.set(Index);
    } else {
      GPRValidMask.reset(Index);
    }
  }

  std::optional<int64_t> getGPRState(MCRegister Reg) const {
    if (isZeroReg(Reg))
      return 0;

    auto Index = getRegIndex(Reg);

    if (GPRValidMask.test(Index))
      return GPRState[Index];
    return std::nullopt;
  }

public:
  explicit RISCVMCInstrAnalysis(const MCInstrInfo *Info)
      : MCInstrAnalysis(Info) {}

  void resetState() override { GPRValidMask.reset(); }

  void updateState(const MCInst &Inst, const MCSubtargetInfo *STI,
                   uint64_t Addr) override {
    // Terminators mark the end of a basic block which means the sequentially
    // next instruction will be the first of another basic block and the current
    // state will typically not be valid anymore. For calls, we assume all
    // registers may be clobbered by the callee (TODO: should we take the
    // calling convention into account?).
    if (isTerminator(Inst) || isCall(Inst)) {
      resetState();
      return;
    }

    switch (Inst.getOpcode()) {
    default: {
      // Clear the state of all defined registers for instructions that we don't
      // explicitly support.
      auto NumDefs = Info->get(Inst.getOpcode()).getNumDefs();
      for (unsigned I = 0; I < NumDefs; ++I) {
        auto DefReg = Inst.getOperand(I).getReg();
        if (isGPR(DefReg))
          setGPRState(DefReg, std::nullopt);
      }
      break;
    }
    case RISCV::AUIPC:
      setGPRState(Inst.getOperand(0).getReg(),
                  Addr + SignExtend64<32>(Inst.getOperand(1).getImm() << 12));
      break;
    }
  }

  bool evaluateBranch(const MCInst &Inst, uint64_t Addr, uint64_t Size,
                      uint64_t &Target) const override {
    if (isConditionalBranch(Inst)) {
      int64_t Imm;
      if (Size == 2)
        Imm = Inst.getOperand(1).getImm();
      else
        Imm = Inst.getOperand(2).getImm();
      Target = Addr + Imm;
      return true;
    }

    switch (Inst.getOpcode()) {
    case RISCV::C_J:
    case RISCV::C_JAL:
    case RISCV::QC_E_J:
    case RISCV::QC_E_JAL:
      Target = Addr + Inst.getOperand(0).getImm();
      return true;
    case RISCV::JAL:
      Target = Addr + Inst.getOperand(1).getImm();
      return true;
    case RISCV::JALR: {
      if (auto TargetRegState = getGPRState(Inst.getOperand(1).getReg())) {
        Target = *TargetRegState + Inst.getOperand(2).getImm();
        return true;
      }
      return false;
    }
    }

    return false;
  }

  bool isTerminator(const MCInst &Inst) const override {
    if (MCInstrAnalysis::isTerminator(Inst))
      return true;

    switch (Inst.getOpcode()) {
    default:
      return false;
    case RISCV::JAL:
    case RISCV::JALR:
      return Inst.getOperand(0).getReg() == RISCV::X0;
    }
  }

  bool isCall(const MCInst &Inst) const override {
    if (MCInstrAnalysis::isCall(Inst))
      return true;

    switch (Inst.getOpcode()) {
    default:
      return false;
    case RISCV::JAL:
    case RISCV::JALR:
      return Inst.getOperand(0).getReg() != RISCV::X0;
    }
  }

  bool isReturn(const MCInst &Inst) const override {
    if (MCInstrAnalysis::isReturn(Inst))
      return true;

    switch (Inst.getOpcode()) {
    default:
      return false;
    case RISCV::JALR:
      return Inst.getOperand(0).getReg() == RISCV::X0 &&
             maybeReturnAddress(Inst.getOperand(1).getReg());
    case RISCV::C_JR:
      return maybeReturnAddress(Inst.getOperand(0).getReg());
    }
  }

  bool isBranch(const MCInst &Inst) const override {
    if (MCInstrAnalysis::isBranch(Inst))
      return true;

    return isBranchImpl(Inst);
  }

  bool isUnconditionalBranch(const MCInst &Inst) const override {
    if (MCInstrAnalysis::isUnconditionalBranch(Inst))
      return true;

    return isBranchImpl(Inst);
  }

  bool isIndirectBranch(const MCInst &Inst) const override {
    if (MCInstrAnalysis::isIndirectBranch(Inst))
      return true;

    switch (Inst.getOpcode()) {
    default:
      return false;
    case RISCV::JALR:
      return Inst.getOperand(0).getReg() == RISCV::X0 &&
             !maybeReturnAddress(Inst.getOperand(1).getReg());
    case RISCV::C_JR:
      return !maybeReturnAddress(Inst.getOperand(0).getReg());
    }
  }

  /// Returns (PLT virtual address, GOT virtual address) pairs for PLT entries.
  std::vector<std::pair<uint64_t, uint64_t>>
  findPltEntries(uint64_t PltSectionVA, ArrayRef<uint8_t> PltContents,
                 const MCSubtargetInfo &STI) const override {
    uint32_t LoadInsnOpCode;
    if (const Triple &T = STI.getTargetTriple(); T.isRISCV64())
      LoadInsnOpCode = 0x3003; // ld
    else if (T.isRISCV32())
      LoadInsnOpCode = 0x2003; // lw
    else
      return {};

    constexpr uint64_t FirstEntryAt = 32, EntrySize = 16;
    if (PltContents.size() < FirstEntryAt + EntrySize)
      return {};

    std::vector<std::pair<uint64_t, uint64_t>> Results;
    for (uint64_t EntryStart = FirstEntryAt,
                  EntryStartEnd = PltContents.size() - EntrySize;
         EntryStart <= EntryStartEnd; EntryStart += EntrySize) {
      const uint32_t AuipcInsn =
          support::endian::read32le(PltContents.data() + EntryStart);
      const bool IsAuipc = (AuipcInsn & 0x7F) == 0x17;
      if (!IsAuipc)
        continue;

      const uint32_t LoadInsn =
          support::endian::read32le(PltContents.data() + EntryStart + 4);
      const bool IsLoad = (LoadInsn & 0x707F) == LoadInsnOpCode;
      if (!IsLoad)
        continue;

      const uint64_t GotPltSlotVA = PltSectionVA + EntryStart +
                                    (AuipcInsn & 0xFFFFF000) +
                                    SignExtend64<12>(LoadInsn >> 20);
      Results.emplace_back(PltSectionVA + EntryStart, GotPltSlotVA);
    }

    return Results;
  }

private:
  static bool maybeReturnAddress(MCRegister Reg) {
    // X1 is used for normal returns, X5 for returns from outlined functions.
    return Reg == RISCV::X1 || Reg == RISCV::X5;
  }

  static bool isBranchImpl(const MCInst &Inst) {
    switch (Inst.getOpcode()) {
    default:
      return false;
    case RISCV::JAL:
      return Inst.getOperand(0).getReg() == RISCV::X0;
    case RISCV::JALR:
      return Inst.getOperand(0).getReg() == RISCV::X0 &&
             !maybeReturnAddress(Inst.getOperand(1).getReg());
    case RISCV::C_JR:
      return !maybeReturnAddress(Inst.getOperand(0).getReg());
    }
  }
};

} // end anonymous namespace

static MCInstrAnalysis *createRISCVInstrAnalysis(const MCInstrInfo *Info) {
  return new RISCVMCInstrAnalysis(Info);
}

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeRISCVTargetMC() {
  static opt::RegisterLibraryOptions<RISCVMCOptions> O;
  for (Target *T : {&getTheRISCV32Target(), &getTheRISCV64Target(),
                    &getTheRISCV32beTarget(), &getTheRISCV64beTarget()}) {
    TargetRegistry::RegisterMCAsmInfo(*T, createRISCVMCAsmInfo);
    TargetRegistry::RegisterMCObjectFileInfo(*T, createRISCVMCObjectFileInfo);
    TargetRegistry::RegisterMCInstrInfo(*T, createRISCVMCInstrInfo);
    TargetRegistry::RegisterMCRegInfo(*T, createRISCVMCRegisterInfo);
    TargetRegistry::RegisterMCAsmBackend(*T, createRISCVAsmBackend);
    TargetRegistry::RegisterMCCodeEmitter(*T, createRISCVMCCodeEmitter);
    TargetRegistry::RegisterMCInstPrinter(*T, createRISCVMCInstPrinter);
    TargetRegistry::RegisterMCSubtargetInfo(*T, createRISCVMCSubtargetInfo);
    TargetRegistry::RegisterELFStreamer(*T, createRISCVELFStreamer);
    TargetRegistry::RegisterMachOStreamer(*T, createMachOStreamer);
    TargetRegistry::RegisterCOFFStreamer(*T, createRISCVWinCOFFStreamer);
    TargetRegistry::RegisterObjectTargetStreamer(
        *T, createRISCVObjectTargetStreamer);
    TargetRegistry::RegisterMCInstrAnalysis(*T, createRISCVInstrAnalysis);

    // Register the asm target streamer.
    TargetRegistry::RegisterAsmTargetStreamer(*T, createRISCVAsmTargetStreamer);
    // Register the null target streamer.
    TargetRegistry::RegisterNullTargetStreamer(*T,
                                               createRISCVNullTargetStreamer);
  }
}
