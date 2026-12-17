//===-- RISCVWinCOFFStreamer.cpp - RISC-V Windows COFF Streamer -----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "MCTargetDesc/RISCVMCTargetDesc.h"
#include "MCTargetDesc/RISCVTargetStreamer.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCWin64EH.h"
#include "llvm/MC/MCWinCOFFStreamer.h"

using namespace llvm;

namespace {

class RISCVWinCOFFStreamer : public MCWinCOFFStreamer {
  Win64EH::RISCV64UnwindEmitter EHStreamer;

public:
  RISCVWinCOFFStreamer(MCContext &C, std::unique_ptr<MCAsmBackend> AB,
                       std::unique_ptr<MCCodeEmitter> CE,
                       std::unique_ptr<MCObjectWriter> OW)
      : MCWinCOFFStreamer(C, std::move(AB), std::move(CE), std::move(OW)) {}

  void emitWinEHHandlerData(SMLoc Loc) override;
  void emitWindowsUnwindTables() override;
  void emitWindowsUnwindTables(WinEH::FrameInfo *Frame) override;
  void finishImpl() override;
};

void RISCVWinCOFFStreamer::emitWinEHHandlerData(SMLoc Loc) {
  MCStreamer::emitWinEHHandlerData(Loc);
  EHStreamer.EmitUnwindInfo(*this, getCurrentWinFrameInfo(),
                            /*HandlerData=*/true);
}

void RISCVWinCOFFStreamer::emitWindowsUnwindTables(WinEH::FrameInfo *Frame) {
  EHStreamer.EmitUnwindInfo(*this, Frame, /*HandlerData=*/false);
}

void RISCVWinCOFFStreamer::emitWindowsUnwindTables() {
  if (!getNumWinFrameInfos())
    return;
  EHStreamer.Emit(*this);
}

void RISCVWinCOFFStreamer::finishImpl() {
  emitFrames();
  emitWindowsUnwindTables();
  MCWinCOFFStreamer::finishImpl();
}

} // end anonymous namespace

void RISCVTargetWinCOFFStreamer::emitWinUnwindCode(unsigned UnwindCode, int Reg,
                                                   unsigned Offset,
                                                   unsigned Reg2,
                                                   const MCSymbol *Label) {
  auto &S = getStreamer();
  WinEH::FrameInfo *CurFrame = S.EnsureValidWinFrameInfo(SMLoc());
  if (!CurFrame)
    return;
  WinEH::Instruction Inst(UnwindCode, const_cast<MCSymbol *>(Label), Reg, Reg2,
                          Offset);
  if (S.isInEpilogCFI())
    S.getCurrentWinEpilog()->Instructions.push_back(Inst);
  else
    CurFrame->Instructions.push_back(Inst);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIAllocStackC(unsigned Size) {
  emitWinUnwindCode(Win64EH::UOP_RV_AllocSmallC, -1, Size);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIAllocStack(unsigned Size) {
  // Asymmetric RV64I signed 12-bit immediate: prologue `addi sp, sp, -2048`
  // is 4 bytes (ALLOC_M w=0), whereas epilogue `+2048` requires 8 bytes (w=1).
  unsigned MaxSingleInsn = getStreamer().isInEpilogCFI() ? 2032u : 2048u;
  if (Size <= 512)
    emitWinUnwindCode(Win64EH::UOP_RV_AllocSmall, -1, Size);
  else if (Size <= MaxSingleInsn)
    emitWinUnwindCode(Win64EH::UOP_RV_AllocMedium, /*Wide=*/0, Size);
  else if (Size <= 32752)
    emitWinUnwindCode(Win64EH::UOP_RV_AllocMedium, /*Wide=*/1, Size);
  else
    emitWinUnwindCode(Win64EH::UOP_RV_AllocLarge, -1, Size);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIAllocStackW(unsigned Size) {
  emitWinUnwindCode(Win64EH::UOP_RV_AllocMedium, /*Wide=*/1, Size);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIAllocStackL(unsigned Size) {
  emitWinUnwindCode(Win64EH::UOP_RV_AllocLarge, -1, Size);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIAllocChkStk(unsigned Size) {
  emitWinUnwindCode(Win64EH::UOP_RV_AllocChkStk, -1, Size);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISaveRegC(unsigned RegIdx,
                                                         unsigned Offset) {
  emitWinUnwindCode(Win64EH::UOP_RV_SaveRegC, RegIdx, Offset);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISaveReg(unsigned RegIdx,
                                                        unsigned Offset) {
  emitWinUnwindCode(Win64EH::UOP_RV_SaveReg, RegIdx, Offset);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISaveFRegC(unsigned FRegIdx,
                                                          unsigned Offset) {
  emitWinUnwindCode(Win64EH::UOP_RV_SaveFRegC, FRegIdx, Offset);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISaveFReg(unsigned FRegIdx,
                                                         unsigned Offset) {
  emitWinUnwindCode(Win64EH::UOP_RV_SaveFReg, FRegIdx, Offset);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISaveRegFar(unsigned RegIdx,
                                                           unsigned Offset,
                                                           bool IsFP,
                                                           bool IsWide) {
  unsigned Flags = (IsWide ? 2u : 0u) | (IsFP ? 1u : 0u);
  emitWinUnwindCode(Win64EH::UOP_RV_SaveRegFar, RegIdx, Offset, Flags);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISaveNextC() {
  emitWinUnwindCode(Win64EH::UOP_RV_SaveNextC, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISaveNext() {
  emitWinUnwindCode(Win64EH::UOP_RV_SaveNext, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISetFPC() {
  emitWinUnwindCode(Win64EH::UOP_RV_SetFPC, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISetFP() {
  emitWinUnwindCode(Win64EH::UOP_RV_SetFP, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIAddFP(unsigned Offset,
                                                      bool IsWide) {
  emitWinUnwindCode(Win64EH::UOP_RV_AddFP, IsWide ? 1 : 0, Offset);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISSPushRAC() {
  emitWinUnwindCode(Win64EH::UOP_RV_SSPushRAC, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISSPushRA() {
  emitWinUnwindCode(Win64EH::UOP_RV_SSPushRA, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFILpad() {
  emitWinUnwindCode(Win64EH::UOP_RV_Lpad, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIAllocV(unsigned Count) {
  emitWinUnwindCode(Win64EH::UOP_RV_AllocV, -1, Count);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFISaveVReg(unsigned VReg,
                                                         unsigned LMULLog2,
                                                         unsigned VLenBOffset) {
  emitWinUnwindCode(Win64EH::UOP_RV_SaveVReg, VReg, VLenBOffset, LMULLog2);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFITrapFrame() {
  emitWinUnwindCode(Win64EH::UOP_RV_TrapFrame, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIMachineFrame() {
  emitWinUnwindCode(Win64EH::UOP_RV_MachineFrame, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIContext() {
  emitWinUnwindCode(Win64EH::UOP_RV_Context, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFINopC() {
  emitWinUnwindCode(Win64EH::UOP_RV_NopC, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFINop() {
  emitWinUnwindCode(Win64EH::UOP_RV_Nop, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIPrologEnd() {
  auto &S = getStreamer();
  WinEH::FrameInfo *CurFrame = S.EnsureValidWinFrameInfo(SMLoc());
  if (!CurFrame)
    return;
  CurFrame->PrologEnd = S.emitCFILabel();
  // If the prologue was already terminated by .seh_end_chain, keep END_CHAIN at
  // the front; otherwise insert END at the front (emitted last in reverse).
  if (CurFrame->Instructions.empty() ||
      CurFrame->Instructions.front().Operation != Win64EH::UOP_RV_EndChain) {
    CurFrame->Instructions.insert(
        CurFrame->Instructions.begin(),
        WinEH::Instruction(Win64EH::UOP_RV_End, nullptr, -1, 0));
  }
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIEndChain(
    const MCSymbol *ParentSym) {
  auto &S = getStreamer();
  WinEH::FrameInfo *CurFrame = S.EnsureValidWinFrameInfo(SMLoc());
  if (!CurFrame)
    return;
  WinEH::Instruction Inst(Win64EH::UOP_RV_EndChain,
                          const_cast<MCSymbol *>(ParentSym), -1, 0);
  if (S.isInEpilogCFI()) {
    S.getCurrentWinEpilog()->Instructions.push_back(Inst);
  } else {
    CurFrame->Instructions.insert(CurFrame->Instructions.begin(), Inst);
  }
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIClearUnwoundToCall() {
  emitWinUnwindCode(Win64EH::UOP_RV_ClearUnwoundToCall, -1, 0);
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIEpilogStart() {
  getStreamer().emitWinCFIBeginEpilogue();
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIEpilogEnd() {
  auto &S = getStreamer();
  WinEH::FrameInfo *CurFrame = S.EnsureValidWinFrameInfo(SMLoc());
  if (!CurFrame)
    return;
  if (S.isInEpilogCFI()) {
    auto &Insns = S.getCurrentWinEpilog()->Instructions;
    if (!Insns.empty() && Insns.back().Operation == Win64EH::UOP_RV_NopC) {
      Insns.back() = WinEH::Instruction(Win64EH::UOP_RV_EndRetC, nullptr, -1, 0);
    } else if (!Insns.empty() &&
               Insns.back().Operation == Win64EH::UOP_RV_Nop) {
      Insns.back() = WinEH::Instruction(Win64EH::UOP_RV_EndRet, nullptr, -1, 0);
    } else if (Insns.empty() ||
               Insns.back().Operation != Win64EH::UOP_RV_EndChain) {
      Insns.push_back(WinEH::Instruction(Win64EH::UOP_RV_End, nullptr, -1, 0));
    }
  }
  S.emitWinCFIEndEpilogue();
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIEpilogEndRetC() {
  auto &S = getStreamer();
  WinEH::FrameInfo *CurFrame = S.EnsureValidWinFrameInfo(SMLoc());
  if (!CurFrame)
    return;
  if (S.isInEpilogCFI()) {
    S.getCurrentWinEpilog()->Instructions.push_back(
        WinEH::Instruction(Win64EH::UOP_RV_EndRetC, nullptr, -1, 0));
  }
  S.emitWinCFIEndEpilogue();
}

void RISCVTargetWinCOFFStreamer::emitRISCVWinCFIEpilogEndRet() {
  auto &S = getStreamer();
  WinEH::FrameInfo *CurFrame = S.EnsureValidWinFrameInfo(SMLoc());
  if (!CurFrame)
    return;
  if (S.isInEpilogCFI()) {
    S.getCurrentWinEpilog()->Instructions.push_back(
        WinEH::Instruction(Win64EH::UOP_RV_EndRet, nullptr, -1, 0));
  }
  S.emitWinCFIEndEpilogue();
}

MCStreamer *llvm::createRISCVWinCOFFStreamer(
    MCContext &C, std::unique_ptr<MCAsmBackend> &&AB,
    std::unique_ptr<MCObjectWriter> &&OW,
    std::unique_ptr<MCCodeEmitter> &&CE) {
  return new RISCVWinCOFFStreamer(C, std::move(AB), std::move(CE),
                                  std::move(OW));
}
