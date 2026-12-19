//===-- RISCVTargetStreamer.cpp - RISC-V Target Streamer Methods ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file provides RISC-V specific target streamer methods.
//
//===----------------------------------------------------------------------===//

#include "RISCVTargetStreamer.h"
#include "RISCVBaseInfo.h"
#include "RISCVMCTargetDesc.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/FormattedStream.h"
#include "llvm/Support/RISCVAttributes.h"
#include "llvm/Support/Win64EH.h"
#include "llvm/TargetParser/RISCVISAInfo.h"

using namespace llvm;

RISCVTargetStreamer::RISCVTargetStreamer(MCStreamer &S)
    : MCTargetStreamer(S),
      CLOpts(RISCV_MC::getCLOpts(S.getContext().getTargetOptions())) {}

void RISCVTargetStreamer::finish() { finishAttributeSection(); }
void RISCVTargetStreamer::reset() {}

void RISCVTargetStreamer::emitDirectiveOptionArch(
    ArrayRef<RISCVOptionArchArg> Args) {}
void RISCVTargetStreamer::emitDirectiveOptionExact() {}
void RISCVTargetStreamer::emitDirectiveOptionNoExact() {}
void RISCVTargetStreamer::emitDirectiveOptionPIC() {}
void RISCVTargetStreamer::emitDirectiveOptionNoPIC() {}
void RISCVTargetStreamer::emitDirectiveOptionPop() {}
void RISCVTargetStreamer::emitDirectiveOptionPush() {}
void RISCVTargetStreamer::emitDirectiveOptionRelax() {}
void RISCVTargetStreamer::emitDirectiveOptionNoRelax() {}
void RISCVTargetStreamer::emitDirectiveOptionRVC() {}
void RISCVTargetStreamer::emitDirectiveOptionNoRVC() {}
void RISCVTargetStreamer::emitDirectiveVariantCC(MCSymbol &Symbol) {}
void RISCVTargetStreamer::emitAttribute(unsigned Attribute, unsigned Value) {}
void RISCVTargetStreamer::finishAttributeSection() {}
void RISCVTargetStreamer::emitTextAttribute(unsigned Attribute,
                                            StringRef String) {}
void RISCVTargetStreamer::emitIntTextAttribute(unsigned Attribute,
                                               unsigned IntValue,
                                               StringRef StringValue) {}

void RISCVTargetStreamer::setTargetABI(RISCVABI::ABI ABI) {
  assert(ABI != RISCVABI::ABI::Unknown && "Improperly initialized target ABI");
  TargetABI = ABI;
}

void RISCVTargetStreamer::setFlagsFromFeatures(const MCSubtargetInfo &STI) {
  HasRVC = STI.hasFeature(RISCV::FeatureStdExtZca);
  HasTSO = STI.hasFeature(RISCV::FeatureStdExtZtso);
}

void RISCVTargetStreamer::emitTargetAttributes(const MCSubtargetInfo &STI,
                                               bool EmitStackAlign) {
  if (EmitStackAlign && TargetABI != RISCVABI::ABI::Unknown)
    emitAttribute(RISCVAttrs::STACK_ALIGN,
                  RISCVABI::getStackAlignment(TargetABI).value());

  auto ParseResult = RISCVFeatures::parseFeatureBits(STI);
  if (!ParseResult) {
    report_fatal_error(ParseResult.takeError());
  } else {
    auto &ISAInfo = *ParseResult;
    std::string Arch = ISAInfo->toString();
    emitTextAttribute(RISCVAttrs::ARCH, Arch);
    setArchString(Arch);
  }

  if (CLOpts.abi_attributes && STI.hasFeature(RISCV::FeatureStdExtA)) {
    unsigned AtomicABITag;
    if (STI.hasFeature(RISCV::FeatureStdExtZalasr))
      AtomicABITag = static_cast<unsigned>(RISCVAttrs::RISCVAtomicAbiTag::A7);
    else if (STI.hasFeature(RISCV::FeatureNoTrailingSeqCstFence))
      AtomicABITag = static_cast<unsigned>(RISCVAttrs::RISCVAtomicAbiTag::A6C);
    else
      AtomicABITag = static_cast<unsigned>(RISCVAttrs::RISCVAtomicAbiTag::A6S);
    emitAttribute(RISCVAttrs::ATOMIC_ABI, AtomicABITag);
  }
}

// This part is for ascii assembly output
RISCVTargetAsmStreamer::RISCVTargetAsmStreamer(MCStreamer &S,
                                               formatted_raw_ostream &OS)
    : RISCVTargetStreamer(S), OS(OS) {}

void RISCVTargetAsmStreamer::emitDirectiveOptionPush() {
  OS << "\t.option\tpush\n";
}

void RISCVTargetAsmStreamer::emitDirectiveOptionPop() {
  OS << "\t.option\tpop\n";
}

void RISCVTargetAsmStreamer::emitDirectiveOptionPIC() {
  OS << "\t.option\tpic\n";
}

void RISCVTargetAsmStreamer::emitDirectiveOptionNoPIC() {
  OS << "\t.option\tnopic\n";
}

void RISCVTargetAsmStreamer::emitDirectiveOptionRVC() {
  OS << "\t.option\trvc\n";
}

void RISCVTargetAsmStreamer::emitDirectiveOptionNoRVC() {
  OS << "\t.option\tnorvc\n";
}

void RISCVTargetAsmStreamer::emitDirectiveOptionExact() {
  OS << "\t.option\texact\n";
}

void RISCVTargetAsmStreamer::emitDirectiveOptionNoExact() {
  OS << "\t.option\tnoexact\n";
}

void RISCVTargetAsmStreamer::emitDirectiveOptionRelax() {
  OS << "\t.option\trelax\n";
}

void RISCVTargetAsmStreamer::emitDirectiveOptionNoRelax() {
  OS << "\t.option\tnorelax\n";
}

void RISCVTargetAsmStreamer::emitDirectiveOptionArch(
    ArrayRef<RISCVOptionArchArg> Args) {
  OS << "\t.option\tarch";
  for (const auto &Arg : Args) {
    OS << ", ";
    switch (Arg.Type) {
    case RISCVOptionArchArgType::Full:
      break;
    case RISCVOptionArchArgType::Plus:
      OS << "+";
      break;
    case RISCVOptionArchArgType::Minus:
      OS << "-";
      break;
    }
    OS << Arg.Value;
  }
  OS << "\n";
}

void RISCVTargetAsmStreamer::emitDirectiveVariantCC(MCSymbol &Symbol) {
  OS << "\t.variant_cc\t" << Symbol.getName() << "\n";
}

void RISCVTargetAsmStreamer::emitAttribute(unsigned Attribute, unsigned Value) {
  OS << "\t.attribute\t" << Attribute << ", " << Twine(Value) << "\n";
}

void RISCVTargetAsmStreamer::emitTextAttribute(unsigned Attribute,
                                               StringRef String) {
  OS << "\t.attribute\t" << Attribute << ", \"" << String << "\"\n";
}

void RISCVTargetAsmStreamer::emitIntTextAttribute(unsigned Attribute,
                                                  unsigned IntValue,
                                                  StringRef StringValue) {}

void RISCVTargetAsmStreamer::finishAttributeSection() {}

void RISCVTargetAsmStreamer::emitRISCVWinCFIAllocStackC(unsigned Size) {
  OS << "\t.seh_stackalloc_c\t" << Size << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIAllocStack(unsigned Size) {
  OS << "\t.seh_stackalloc\t" << Size << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIAllocStackW(unsigned Size) {
  OS << "\t.seh_stackalloc_w\t" << Size << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIAllocStackL(unsigned Size) {
  OS << "\t.seh_stackalloc_l\t" << Size << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIAllocChkStk(unsigned Size) {
  OS << "\t.seh_stackalloc_chkstk\t" << Size << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISaveRegC(unsigned RegIdx,
                                                     unsigned Offset) {
  OS << "\t.seh_save_reg_c\t" << Win64EH::RISCV64::getIntRegName(RegIdx) << ", "
     << Offset << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISaveReg(unsigned RegIdx,
                                                    unsigned Offset) {
  OS << "\t.seh_save_reg\t" << Win64EH::RISCV64::getIntRegName(RegIdx) << ", "
     << Offset << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISaveFRegC(unsigned FRegIdx,
                                                      unsigned Offset) {
  OS << "\t.seh_save_freg_c\t" << Win64EH::RISCV64::getFPRegName(FRegIdx)
     << ", " << Offset << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISaveFReg(unsigned FRegIdx,
                                                     unsigned Offset) {
  OS << "\t.seh_save_freg\t" << Win64EH::RISCV64::getFPRegName(FRegIdx) << ", "
     << Offset << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISaveRegFar(unsigned RegIdx,
                                                       unsigned Offset,
                                                       bool IsFP, bool IsWide) {
  StringRef Name = IsFP ? Win64EH::RISCV64::getFPRegName(RegIdx)
                        : Win64EH::RISCV64::getIntRegName(RegIdx);
  OS << "\t.seh_save_reg_far\t" << Name << ", " << Offset;
  if (IsWide)
    OS << ", 1";
  OS << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISaveNextC() {
  OS << "\t.seh_save_next_c\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISaveNext() {
  OS << "\t.seh_save_next\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISetFPC() {
  OS << "\t.seh_set_fp_c\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISetFP() {
  OS << "\t.seh_set_fp\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIAddFP(unsigned Offset,
                                                  bool IsWide) {
  if (IsWide)
    OS << "\t.seh_add_fp_w\t" << Offset << "\n";
  else
    OS << "\t.seh_add_fp\t" << Offset << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISSPushRAC() {
  OS << "\t.seh_sspush_ra_c\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISSPushRA() {
  OS << "\t.seh_sspush_ra\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFILpad() {
  OS << "\t.seh_lpad\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIAllocV(unsigned Count) {
  OS << "\t.seh_alloc_v\t" << Count << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFISaveVReg(unsigned VReg,
                                                     unsigned LMULLog2,
                                                     unsigned VLenBOffset) {
  OS << "\t.seh_save_vreg\tv" << VReg << ", " << (1u << LMULLog2) << ", "
     << VLenBOffset << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFITrapFrame() {
  OS << "\t.seh_trap_frame\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIMachineFrame() {
  OS << "\t.seh_pushframe\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIContext() {
  OS << "\t.seh_context\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFINopC() {
  OS << "\t.seh_nop_c\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFINop() {
  OS << "\t.seh_nop\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIPrologEnd() {
  OS << "\t.seh_endprologue\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIEndChain(
    const MCSymbol *ParentSym) {
  OS << "\t.seh_end_chain";
  if (ParentSym) {
    OS << "\t";
    ParentSym->print(OS, getStreamer().getContext().getAsmInfo());
  }
  OS << "\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIClearUnwoundToCall() {
  OS << "\t.seh_clear_unwound_to_call\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIEpilogStart() {
  OS << "\t.seh_startepilogue\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIEpilogEnd() {
  OS << "\t.seh_endepilogue\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIEpilogEndRetC() {
  OS << "\t.seh_endepilogue_c\n";
}

void RISCVTargetAsmStreamer::emitRISCVWinCFIEpilogEndRet() {
  OS << "\t.seh_endepilogue_w\n";
}
