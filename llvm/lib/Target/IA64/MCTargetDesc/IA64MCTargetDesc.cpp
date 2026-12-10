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

static MCRegisterInfo *createIA64MCRegisterInfo(const Triple & /*TT*/) {
  MCRegisterInfo *X = new MCRegisterInfo();
  InitIA64MCRegisterInfo(X, IA64::B0);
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
