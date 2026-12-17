//===-- IA64MCTargetDesc.cpp - IA-64 Target Descriptions ------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file provides IA-64 (Intel Itanium) MC target description registration.
//
//===----------------------------------------------------------------------===//

#include "IA64MCTargetDesc.h"
#include "IA64InstPrinter.h"
#include "IA64MCAsmInfo.h"
#include "IA64TargetStreamer.h"
#include "TargetInfo/IA64TargetInfo.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/MC/MCDwarf.h"
#include "llvm/MC/MCInstrAnalysis.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Compiler.h"
#include "llvm/TargetParser/Triple.h"

#define GET_INSTRINFO_MC_DESC
#include "IA64GenInstrInfo.inc"

#define GET_SUBTARGETINFO_MC_DESC
#include "IA64GenSubtargetInfo.inc"

#define GET_REGINFO_MC_DESC
#include "IA64GenRegisterInfo.inc"

using namespace llvm;

static MCAsmInfo *createIA64MCAsmInfo(const MCRegisterInfo &MRI,
                                      const Triple &TT,
                                      const MCTargetOptions &Options) {
  if (TT.isOSBinFormatCOFF())
    return new IA64WinCOFFMCAsmInfo(TT, Options);
  auto *MAI = new IA64ELFMCAsmInfo(TT, Options);
  unsigned SP = MRI.getDwarfRegNum(IA64::R12, true);
  MAI->addInitialFrameState(MCCFIInstruction::cfiDefCfa(nullptr, SP, 0));
  return MAI;
}

static MCInstrInfo *createIA64MCInstrInfo() {
  MCInstrInfo *X = new MCInstrInfo();
  InitIA64MCInstrInfo(X);
  return X;
}

void llvm::initIA64LLVMToCVRegMapping(MCRegisterInfo *MRI) {
  static_assert(IA64::R127 - IA64::R0 == 127, "IA64 GR enum not contiguous");
  static_assert(IA64::F127 - IA64::F0 == 127, "IA64 FR enum not contiguous");
  static_assert(IA64::P63 - IA64::P0 == 63, "IA64 PR enum not contiguous");
  static_assert(IA64::B7 - IA64::B0 == 7, "IA64 BR enum not contiguous");
  static_assert(IA64::AR127 - IA64::AR0 == 127, "IA64 AR enum not contiguous");
  static_assert(IA64::CR127 - IA64::CR0 == 127, "IA64 CR enum not contiguous");

  // Map LLVM IA-64 registers to Microsoft CodeView CV_IA64_* register IDs
  // (CodeViewRegisters.def):
  //   BR0..7:    512..519   (IA64_BR0 + i)
  //   PR0..63:   704..767   (IA64_PR0 + i)
  //   PR_REG:    768        (IA64_PREDS)
  //   IP:        1016       (IA64_IP)
  //   UM/PSR_UM: 1017       (IA64_UMASK)
  //   PSR/PSR_L: 1019       (IA64_PSR)
  //   R0..127:   1024..1151 (IA64_GR0 + i)
  //   F0..127:   2048..2175 (IA64_FR0 + i)
  //   AR0..127:  3072..3199 (IA64_AR0 + i)
  //   CR0..127:  4096..4223 (IA64_CR0 + i)
  for (unsigned I = 0; I < 8; ++I)
    MRI->mapLLVMRegToCVReg(
        IA64::B0 + I, static_cast<int>(codeview::RegisterId::IA64_BR0) + int(I));
  for (unsigned I = 0; I < 64; ++I)
    MRI->mapLLVMRegToCVReg(
        IA64::P0 + I, static_cast<int>(codeview::RegisterId::IA64_PR0) + int(I));
  MRI->mapLLVMRegToCVReg(IA64::PR_REG,
                         static_cast<int>(codeview::RegisterId::IA64_PREDS));
  MRI->mapLLVMRegToCVReg(IA64::IP,
                         static_cast<int>(codeview::RegisterId::IA64_IP));
  MRI->mapLLVMRegToCVReg(IA64::UM,
                         static_cast<int>(codeview::RegisterId::IA64_UMASK));
  MRI->mapLLVMRegToCVReg(IA64::PSR_UM,
                         static_cast<int>(codeview::RegisterId::IA64_UMASK));
  MRI->mapLLVMRegToCVReg(IA64::PSR,
                         static_cast<int>(codeview::RegisterId::IA64_PSR));
  MRI->mapLLVMRegToCVReg(IA64::PSR_L,
                         static_cast<int>(codeview::RegisterId::IA64_PSR));
  for (unsigned I = 0; I < 128; ++I) {
    MRI->mapLLVMRegToCVReg(
        IA64::R0 + I, static_cast<int>(codeview::RegisterId::IA64_GR0) + int(I));
    MRI->mapLLVMRegToCVReg(
        IA64::F0 + I, static_cast<int>(codeview::RegisterId::IA64_FR0) + int(I));
    MRI->mapLLVMRegToCVReg(
        IA64::AR0 + I,
        static_cast<int>(codeview::RegisterId::IA64_AR0) + int(I));
    MRI->mapLLVMRegToCVReg(
        IA64::CR0 + I,
        static_cast<int>(codeview::RegisterId::IA64_CR0) + int(I));
  }
}

static MCRegisterInfo *createIA64MCRegisterInfo(const Triple & /*TT*/) {
  MCRegisterInfo *X = new MCRegisterInfo();
  InitIA64MCRegisterInfo(X, IA64::B0);
  initIA64LLVMToCVRegMapping(X);
  return X;
}

static MCSubtargetInfo *
createIA64MCSubtargetInfo(const Triple &TT, StringRef CPU, StringRef FS) {
  if (CPU.empty())
    CPU = "generic";
  return createIA64MCSubtargetInfoImpl(TT, CPU, /*TuneCPU=*/CPU, FS);
}

static MCInstPrinter *createIA64MCInstPrinter(const Triple & /*TT*/,
                                              unsigned /*SyntaxVariant*/,
                                              const MCAsmInfo &MAI,
                                              const MCInstrInfo &MII,
                                              const MCRegisterInfo &MRI) {
  return new IA64InstPrinter(MAI, MII, MRI);
}

static MCInstrAnalysis *createIA64MCInstrAnalysis(const MCInstrInfo *Info) {
  return new MCInstrAnalysis(Info);
}

static MCTargetStreamer *createIA64TargetAsmStreamer(MCStreamer &S,
                                                     formatted_raw_ostream &OS,
                                                     MCInstPrinter *) {
  return new IA64TargetAsmStreamer(S, OS);
}

static MCTargetStreamer *
createIA64ObjectTargetStreamer(MCStreamer &S, const MCSubtargetInfo &STI) {
  if (STI.getTargetTriple().isOSBinFormatELF())
    return createIA64ELFTargetStreamer(S, STI);
  if (STI.getTargetTriple().isOSBinFormatCOFF())
    return createIA64WinCOFFTargetStreamer(S);
  return new IA64TargetStreamer(S);
}

static MCTargetStreamer *createIA64NullTargetStreamer(MCStreamer &S) {
  return new IA64TargetStreamer(S);
}

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void LLVMInitializeIA64TargetMC() {
  TargetRegistry::RegisterMCAsmInfo(getTheIA64Target(), createIA64MCAsmInfo);
  TargetRegistry::RegisterMCInstrInfo(getTheIA64Target(),
                                      createIA64MCInstrInfo);
  TargetRegistry::RegisterMCRegInfo(getTheIA64Target(),
                                    createIA64MCRegisterInfo);
  TargetRegistry::RegisterMCSubtargetInfo(getTheIA64Target(),
                                          createIA64MCSubtargetInfo);
  TargetRegistry::RegisterMCInstPrinter(getTheIA64Target(),
                                        createIA64MCInstPrinter);
  TargetRegistry::RegisterMCInstrAnalysis(getTheIA64Target(),
                                          createIA64MCInstrAnalysis);
  TargetRegistry::RegisterMCCodeEmitter(getTheIA64Target(),
                                        createIA64MCCodeEmitter);
  TargetRegistry::RegisterMCAsmBackend(getTheIA64Target(),
                                       createIA64AsmBackend);
  TargetRegistry::RegisterELFStreamer(getTheIA64Target(),
                                      createIA64ELFStreamer);
  TargetRegistry::RegisterCOFFStreamer(getTheIA64Target(),
                                       createIA64WinCOFFStreamer);
  TargetRegistry::RegisterAsmTargetStreamer(getTheIA64Target(),
                                            createIA64TargetAsmStreamer);
  TargetRegistry::RegisterObjectTargetStreamer(getTheIA64Target(),
                                               createIA64ObjectTargetStreamer);
  TargetRegistry::RegisterNullTargetStreamer(getTheIA64Target(),
                                             createIA64NullTargetStreamer);
}
