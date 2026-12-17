//===-- IA64TargetStreamer.cpp - IA-64 Target Streamer --------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements IA64TargetStreamer, IA64TargetAsmStreamer, and the shared SCRA
// unwind descriptor builder state machine (IA64TargetObjectStreamer).
//
//===----------------------------------------------------------------------===//

#include "IA64TargetStreamer.h"
#include "IA64InstPrinter.h"
#include "IA64MCTargetDesc.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/ADT/Twine.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstPrinter.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/Support/FormattedStream.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/SMLoc.h"
#include <algorithm>
#include <limits>

using namespace llvm;

//===----------------------------------------------------------------------===//
// IA64TargetStreamer
//===----------------------------------------------------------------------===//

IA64TargetStreamer::IA64TargetStreamer(MCStreamer &S) : MCTargetStreamer(S) {}
IA64TargetStreamer::~IA64TargetStreamer() = default;

//===----------------------------------------------------------------------===//
// IA64TargetAsmStreamer
//===----------------------------------------------------------------------===//

IA64TargetAsmStreamer::IA64TargetAsmStreamer(MCStreamer &S,
                                             formatted_raw_ostream &OS)
    : IA64TargetStreamer(S), OS(OS) {}

static void printSymbolList(formatted_raw_ostream &OS,
                            ArrayRef<MCSymbol *> Syms) {
  for (size_t I = 0; I < Syms.size(); ++I) {
    if (I != 0)
      OS << ", ";
    OS << Syms[I]->getName();
  }
}

static unsigned rawGRNum(unsigned Reg) {
  if (Reg >= IA64::R0 && Reg <= IA64::R127)
    return Reg - IA64::R0;
  return Reg & 0x7FU;
}

static unsigned rawBRNum(unsigned Reg) {
  if (Reg >= IA64::B0 && Reg <= IA64::B7)
    return Reg - IA64::B0;
  return Reg & 0x7U;
}

void IA64TargetAsmStreamer::emitSlotDirective(std::string Dir,
                                              uint64_t SlotOffset) {
  if (SlotOffset > 0) {
    DeferredSlotDirectives.emplace_back(static_cast<unsigned>(SlotOffset),
                                        std::move(Dir));
    return;
  }
  OS << '\t' << Dir << '\n';
}

void IA64TargetAsmStreamer::flushDeferredSlotDirectives() {
  for (const auto &[Slot, Dir] : DeferredSlotDirectives) {
    (void)Slot;
    OS << '\t' << Dir << '\n';
  }
  DeferredSlotDirectives.clear();
}

void IA64TargetAsmStreamer::prettyPrintAsm(MCInstPrinter &InstPrinter,
                                           uint64_t Address, const MCInst &Inst,
                                           const MCSubtargetInfo &STI,
                                           raw_ostream &Out) {
  if (!DeferredSlotDirectives.empty()) {
    if (Inst.getOpcode() == IA64::BUNDLE) {
      static_cast<IA64InstPrinter &>(InstPrinter)
          .printBundle(&Inst, Address, STI, Out, DeferredSlotDirectives);
      DeferredSlotDirectives.clear();
      return;
    }
    flushDeferredSlotDirectives();
  }
  InstPrinter.printInst(&Inst, Address, "", STI, Out);
}

void IA64TargetAsmStreamer::emitProc(ArrayRef<MCSymbol *> Syms) {
  flushDeferredSlotDirectives();
  OS << "\t.proc";
  if (!Syms.empty()) {
    OS << ' ';
    printSymbolList(OS, Syms);
  }
  OS << '\n';
}

void IA64TargetAsmStreamer::emitEndp(ArrayRef<MCSymbol *> Syms) {
  flushDeferredSlotDirectives();
  OS << "\t.endp";
  if (!Syms.empty()) {
    OS << ' ';
    printSymbolList(OS, Syms);
  }
  OS << '\n';
}

void IA64TargetAsmStreamer::emitUnwindPrologue(uint32_t Mask, int32_t GrSave) {
  flushDeferredSlotDirectives();
  OS << "\t.prologue";
  if (Mask != 0 || GrSave >= 0) {
    OS << ' ' << formatv("{0:x}", Mask);
    if (GrSave >= 0)
      OS << ", r" << rawGRNum(static_cast<unsigned>(GrSave));
  }
  OS << '\n';
}

void IA64TargetAsmStreamer::emitUnwindBody() {
  flushDeferredSlotDirectives();
  OS << "\t.body\n";
}

void IA64TargetAsmStreamer::emitUnwindSave(StringRef RegName, unsigned SaveReg,
                                           uint64_t SlotOffset) {
  emitSlotDirective(
      (".save " + RegName + ", r" + Twine(rawGRNum(SaveReg))).str(),
      SlotOffset);
}

void IA64TargetAsmStreamer::emitUnwindSaveReg(StringRef RegName,
                                              StringRef TargetReg,
                                              uint64_t SlotOffset) {
  emitSlotDirective((".savereg " + RegName + ", " + TargetReg).str(),
                    SlotOffset);
}

void IA64TargetAsmStreamer::emitUnwindSaveSp(StringRef RegName, int64_t Offset,
                                             uint64_t SlotOffset) {
  emitSlotDirective((".savesp " + RegName + ", " + Twine(Offset)).str(),
                    SlotOffset);
}

void IA64TargetAsmStreamer::emitUnwindSavePsp(StringRef RegName, int64_t Offset,
                                              uint64_t SlotOffset) {
  emitSlotDirective((".savepsp " + RegName + ", " + Twine(Offset)).str(),
                    SlotOffset);
}

void IA64TargetAsmStreamer::emitUnwindSaveG(unsigned Mask, unsigned GrSave) {
  flushDeferredSlotDirectives();
  OS << "\t.save.g " << formatv("{0:x}", Mask);
  if (GrSave != 0)
    OS << ", r" << rawGRNum(GrSave);
  OS << '\n';
}

void IA64TargetAsmStreamer::emitUnwindSaveF(unsigned Mask) {
  flushDeferredSlotDirectives();
  OS << "\t.save.f " << formatv("{0:x}", Mask) << '\n';
}

void IA64TargetAsmStreamer::emitUnwindSaveB(unsigned Mask, unsigned GrSave) {
  flushDeferredSlotDirectives();
  OS << "\t.save.b " << formatv("{0:x}", Mask);
  if (GrSave != 0)
    OS << ", r" << rawGRNum(GrSave);
  OS << '\n';
}

void IA64TargetAsmStreamer::emitUnwindSaveGF(unsigned GMask, unsigned FMask) {
  flushDeferredSlotDirectives();
  OS << "\t.save.gf " << formatv("{0:x}", GMask) << ", "
     << formatv("{0:x}", FMask) << '\n';
}

void IA64TargetAsmStreamer::emitUnwindFframe(int64_t FrameSize,
                                             uint64_t SlotOffset) {
  emitSlotDirective((".fframe " + Twine(FrameSize)).str(), SlotOffset);
}

void IA64TargetAsmStreamer::emitUnwindVframe(unsigned FrameReg,
                                             uint64_t SlotOffset) {
  emitSlotDirective((".vframe r" + Twine(rawGRNum(FrameReg))).str(),
                    SlotOffset);
}

void IA64TargetAsmStreamer::emitUnwindVframePsp(int64_t Offset,
                                                uint64_t SlotOffset) {
  emitSlotDirective((".vframepsp " + Twine(Offset)).str(), SlotOffset);
}

void IA64TargetAsmStreamer::emitUnwindSpill(int64_t Offset) {
  flushDeferredSlotDirectives();
  OS << "\t.spill " << Offset << '\n';
}

void IA64TargetAsmStreamer::emitUnwindSpillReg(StringRef RegName,
                                               StringRef TargetReg) {
  OS << "\t.spillreg " << RegName << ", " << TargetReg << '\n';
}

void IA64TargetAsmStreamer::emitUnwindSpillSp(StringRef RegName,
                                              int64_t Offset) {
  OS << "\t.spillsp " << RegName << ", " << Offset << '\n';
}

void IA64TargetAsmStreamer::emitUnwindSpillPsp(StringRef RegName,
                                               int64_t Offset) {
  OS << "\t.spillpsp " << RegName << ", " << Offset << '\n';
}

void IA64TargetAsmStreamer::emitUnwindSpillMem(StringRef RegName,
                                               int64_t Offset, bool IsPspRel) {
  OS << (IsPspRel ? "\t.spillpsp " : "\t.spillsp ") << RegName << ", " << Offset
     << '\n';
}

void IA64TargetAsmStreamer::emitUnwindRestoreSp(uint64_t SlotOffset) {
  emitSlotDirective(".restore sp", SlotOffset);
}

void IA64TargetAsmStreamer::emitUnwindLabelState(uint32_t Label) {
  flushDeferredSlotDirectives();
  OS << "\t.label_state " << Label << '\n';
}

void IA64TargetAsmStreamer::emitUnwindCopyState(uint32_t Label) {
  flushDeferredSlotDirectives();
  OS << "\t.copy_state " << Label << '\n';
}

void IA64TargetAsmStreamer::emitUnwindPersonality(MCSymbol *Personality) {
  flushDeferredSlotDirectives();
  OS << "\t.personality " << Personality->getName() << '\n';
}

void IA64TargetAsmStreamer::emitUnwindHandlerData() {
  flushDeferredSlotDirectives();
  OS << "\t.handlerdata\n";
}

void IA64TargetAsmStreamer::emitUnwindUnwabi(uint8_t Abi, uint8_t Context) {
  OS << "\t.unwabi " << unsigned(Abi) << ", " << unsigned(Context) << '\n';
}

void IA64TargetAsmStreamer::emitUnwindAltrp(unsigned BReg) {
  OS << "\t.altrp b" << rawBRNum(BReg) << '\n';
}

void IA64TargetAsmStreamer::emitPlabel(MCSymbol *FuncSym, MCSymbol *CodeSym) {
  OS << "\t// plabel " << FuncSym->getName() << " -> " << CodeSym->getName()
     << '\n';
}

//===----------------------------------------------------------------------===//
// IA64TargetObjectStreamer (Shared SCRA Unwind State Machine)
//===----------------------------------------------------------------------===//

IA64TargetObjectStreamer::IA64TargetObjectStreamer(MCStreamer &S)
    : IA64TargetStreamer(S) {}
IA64TargetObjectStreamer::~IA64TargetObjectStreamer() = default;

uint8_t IA64TargetObjectStreamer::normalizeGR(unsigned Reg) {
  if (Reg >= IA64::R0 && Reg <= IA64::R127)
    return static_cast<uint8_t>(Reg - IA64::R0);
  return static_cast<uint8_t>(Reg & 0x7FU);
}

uint8_t IA64TargetObjectStreamer::normalizeBR(unsigned Reg) {
  if (Reg >= IA64::B0 && Reg <= IA64::B7)
    return static_cast<uint8_t>(Reg - IA64::B0);
  return static_cast<uint8_t>(Reg & 0x7U);
}

bool IA64TargetObjectStreamer::parseRegSpec(StringRef Name, uint8_t &AB,
                                            uint8_t &Reg) {
  StringRef Lower = Name;
  if (Lower.starts_with("@"))
    Lower = Lower.drop_front(1);

  if (Lower.size() >= 2 && (Lower[0] == 'r' || Lower[0] == 'R')) {
    unsigned Num = 0;
    if (!Lower.drop_front(1).getAsInteger(10, Num) && Num <= 127) {
      AB = 0;
      Reg = static_cast<uint8_t>(Num);
      return true;
    }
  }
  if (Lower.size() >= 2 && (Lower[0] == 'f' || Lower[0] == 'F')) {
    unsigned Num = 0;
    if (!Lower.drop_front(1).getAsInteger(10, Num) && Num <= 127) {
      AB = 1;
      Reg = static_cast<uint8_t>(Num);
      return true;
    }
  }
  if (Lower.size() >= 2 && (Lower[0] == 'b' || Lower[0] == 'B')) {
    unsigned Num = 0;
    if (!Lower.drop_front(1).getAsInteger(10, Num) && Num <= 7) {
      AB = 2;
      Reg = static_cast<uint8_t>(Num);
      return true;
    }
  }

  int Special = StringSwitch<int>(Lower)
                    .Cases({"pr", "preds"}, 0)
                    .Cases({"psp", "sp"}, 1)
                    .Case("priunat", 2)
                    .Case("rp", 3)
                    .Case("ar.bsp", 4)
                    .Case("ar.bspstore", 5)
                    .Case("ar.rnat", 6)
                    .Case("ar.unat", 7)
                    .Case("ar.fpsr", 8)
                    .Case("ar.pfs", 9)
                    .Case("ar.lc", 10)
                    .Default(-1);
  if (Special >= 0) {
    AB = 3;
    Reg = static_cast<uint8_t>(Special);
    return true;
  }
  return false;
}

uint64_t IA64TargetObjectStreamer::encodeSpoff(int64_t ByteOff) {
  if (ByteOff < 0 || (ByteOff & 3) != 0) {
    getContext().reportError(
        SMLoc(), "IA-64 sp-relative unwind offset must be non-negative and "
                 "4-byte aligned");
    return 0ULL;
  }
  return static_cast<uint64_t>(ByteOff) / 4ULL;
}

uint64_t IA64TargetObjectStreamer::encodePspoff(int64_t ByteOff) {
  if (ByteOff > 16 || ((16 - ByteOff) & 3) != 0) {
    getContext().reportError(
        SMLoc(),
        "IA-64 psp-relative unwind offset must be <= 16 and 4-byte aligned");
    return 0ULL;
  }
  return static_cast<uint64_t>(16 - ByteOff) / 4ULL;
}

void IA64TargetObjectStreamer::emitValidatedX1(UnwindRegion &R, bool IsSprel,
                                               StringRef RegName, uint64_t Time,
                                               uint64_t Offset) {
  if (getContext().getTargetTriple().isOSBinFormatCOFF()) {
    getContext().reportError(
        SMLoc(),
        "Windows IA-64 COFF unwind info does not support SCRA X1 descriptors");
    return;
  }
  uint8_t AB = 0, Reg = 0;
  if (!parseRegSpec(RegName, AB, Reg))
    return;
  if (Reg >= 32) {
    getContext().reportError(
        SMLoc(), "IA-64 SCRA X1 spill descriptor register index must be < 32");
    return;
  }
  R.Body.emitX1(IsSprel, AB, Reg, Time, Offset);
}

void IA64TargetObjectStreamer::emitValidatedX2(UnwindRegion &R,
                                               StringRef RegName, uint8_t DstAB,
                                               uint8_t DstReg, uint64_t Time) {
  if (getContext().getTargetTriple().isOSBinFormatCOFF()) {
    getContext().reportError(
        SMLoc(),
        "Windows IA-64 COFF unwind info does not support SCRA X2 descriptors");
    return;
  }
  uint8_t SrcAB = 0, SrcReg = 0;
  if (!parseRegSpec(RegName, SrcAB, SrcReg))
    return;
  if (SrcReg >= 32) {
    getContext().reportError(
        SMLoc(), "IA-64 SCRA X2 spill source register index must be < 32");
    return;
  }
  if (DstAB >= 3) {
    getContext().reportError(
        SMLoc(), "IA-64 SCRA X2 spill target must be a GR, FR, or BR");
    return;
  }
  R.Body.emitX2(DstAB, SrcAB, SrcReg, DstReg, Time);
}

IA64TargetObjectStreamer::UnwindRegion &
IA64TargetObjectStreamer::ensureActiveRegion(bool DefaultPrologue) {
  CurProc.HasUnwindInfo = true;
  if (CurProc.Regions.empty()) {
    UnwindRegion R;
    R.IsPrologue = DefaultPrologue;
    R.StartSlot = CurProc.CurrentSlot;
    R.EndSlot = CurProc.CurrentSlot;
    CurProc.Regions.push_back(std::move(R));
  }
  return CurProc.Regions.back();
}

void IA64TargetObjectStreamer::closeCurrentRegion() {
  if (!CurProc.Regions.empty())
    CurProc.Regions.back().EndSlot = CurProc.CurrentSlot;
}

uint64_t IA64TargetObjectStreamer::currentRegionSlotOffset() const {
  if (CurProc.Regions.empty())
    return 0;
  uint64_t Start = CurProc.Regions.back().StartSlot;
  return CurProc.CurrentSlot >= Start ? (CurProc.CurrentSlot - Start) : 0;
}

void IA64TargetObjectStreamer::serializeRegions(
    SmallVectorImpl<uint8_t> &OutBytes) const {
  OutBytes.clear();
  for (const UnwindRegion &R : CurProc.Regions) {
    uint64_t RLen = R.EndSlot >= R.StartSlot ? (R.EndSlot - R.StartSlot) : 0;
    IA64Unwind::IA64UnwindBuilder Header;
    if (R.IsPrologue) {
      if (R.HasPrologueGR)
        Header.emitPrologueGR(R.PrologueMask, R.PrologueGRSave, RLen);
      else
        Header.emitPrologue(RLen);
    } else {
      Header.emitBody(RLen);
    }
    OutBytes.append(Header.bytes().begin(), Header.bytes().end());
    OutBytes.append(R.Body.bytes().begin(), R.Body.bytes().end());

    // Emit coalesced Windows COFF prologue CSR spill descriptors using
    // P7:spill_base + P1/P5/P6 instead of unsupported X1 descriptors.
    if (!R.WinPrologueCSRSpills.empty()) {
      unsigned GRMask = 0;
      unsigned FRMask = 0;
      unsigned BRMask = 0;
      int64_t TopPspOffset = std::numeric_limits<int64_t>::min();
      for (const WinPrologueCSRSpill &E : R.WinPrologueCSRSpills) {
        if (E.Kind == 0) {
          FRMask |= 1U << E.Bit;
          TopPspOffset = std::max(TopPspOffset, E.ByteOff + 16);
        } else if (E.Kind == 1) {
          BRMask |= 1U << E.Bit;
          TopPspOffset = std::max(TopPspOffset, E.ByteOff + 8);
        } else if (E.Kind == 2) {
          GRMask |= 1U << E.Bit;
          TopPspOffset = std::max(TopPspOffset, E.ByteOff + 8);
        }
      }
      IA64Unwind::IA64UnwindBuilder WinSpills;
      uint64_t SpillBasePspOff =
          TopPspOffset <= 16 ? static_cast<uint64_t>(16 - TopPspOffset) / 4ULL
                             : 0ULL;
      WinSpills.emitSpillBase(SpillBasePspOff);
      if (BRMask != 0)
        WinSpills.emitBrMem(static_cast<uint8_t>(BRMask & 0x1FU));
      if ((FRMask & ~0x0FU) != 0 || (GRMask != 0 && FRMask != 0))
        WinSpills.emitFrgrMem(static_cast<uint8_t>(GRMask & 0x0FU),
                              FRMask & 0xFFFFFU);
      else if (FRMask != 0)
        WinSpills.emitFrMem(static_cast<uint8_t>(FRMask & 0x0FU));
      else if (GRMask != 0)
        WinSpills.emitGrMem(static_cast<uint8_t>(GRMask & 0x0FU));
      OutBytes.append(WinSpills.bytes().begin(), WinSpills.bytes().end());
    }

    // Emit body epilogue descriptors (B2/B3) for any .restore sp directives.
    // Per SCRA Appendix B, t is slots remaining after the restore slot until
    // the end of the body region (0 = last slot rlen - 1).
    if (!R.RestoreSpSlots.empty()) {
      assert(R.RestoreSpSlots.size() <= 1 &&
             "SCRA body region may contain at most one epilogue (.restore sp)");
      IA64Unwind::IA64UnwindBuilder Epilog;
      for (uint64_t RestoreSlot : R.RestoreSpSlots) {
        uint64_t T = (R.EndSlot > RestoreSlot + 1)
                         ? (R.EndSlot - 1 - RestoreSlot)
                         : 0ULL;
        Epilog.emitEpilogue(T, 0);
      }
      OutBytes.append(Epilog.bytes().begin(), Epilog.bytes().end());
    }
  }
  while (OutBytes.size() % 8 != 0)
    OutBytes.push_back(0x00);
}

void IA64TargetObjectStreamer::emitProc(ArrayRef<MCSymbol *> Syms) {
  CurProc.reset();
  CurProc.Active = true;
  auto CurSec = Streamer.getCurrentSection();
  CurProc.CodeSection = CurSec.first;
  CurProc.CodeSubSection = CurSec.second;
  CurProc.ProcSyms.assign(Syms.begin(), Syms.end());

  MCContext &Ctx = getContext();
  CurProc.BeginSym = Ctx.createTempSymbol("ia64_proc_begin");
  CurProc.EndSym = Ctx.createTempSymbol("ia64_proc_end");
  CurProc.UnwindInfoSym = Ctx.createTempSymbol("ia64_unw_info");

  Streamer.emitLabel(CurProc.BeginSym);
  onBeginProc(Syms);
}

void IA64TargetObjectStreamer::emitSplitColdProc(MCSymbol *Sym) {
  emitProc({Sym});
  CurProc.SuppressPlabel = true;
  CurProc.SuppressELFSize = true;
}

void IA64TargetObjectStreamer::promoteProcSymbol(MCSymbol *OldSym,
                                                 MCSymbol *NewSym) {
  if (!CurProc.Active)
    return;
  bool Updated = false;
  for (MCSymbol *&S : CurProc.ProcSyms) {
    if (S == OldSym) {
      S = NewSym;
      Updated = true;
    }
  }
  if (Updated)
    onBeginProc({NewSym});
}

void IA64TargetObjectStreamer::emitUnwindPrologue(uint32_t Mask,
                                                  int32_t GrSave) {
  if (!CurProc.Active)
    return;
  CurProc.HasUnwindInfo = true;
  closeCurrentRegion();
  UnwindRegion R;
  R.IsPrologue = true;
  R.StartSlot = CurProc.CurrentSlot;
  R.EndSlot = CurProc.CurrentSlot;
  if (Mask != 0 || GrSave >= 0) {
    R.HasPrologueGR = true;
    R.PrologueMask = static_cast<uint8_t>(Mask & 0x0FU);
    R.PrologueGRSave = GrSave >= 0 ? normalizeGR(static_cast<unsigned>(GrSave))
                                   : 0;
  }
  CurProc.Regions.push_back(std::move(R));
}

void IA64TargetObjectStreamer::emitUnwindBody() {
  if (!CurProc.Active)
    return;
  CurProc.HasUnwindInfo = true;
  closeCurrentRegion();
  UnwindRegion R;
  R.IsPrologue = false;
  R.StartSlot = CurProc.CurrentSlot;
  R.EndSlot = CurProc.CurrentSlot;
  CurProc.Regions.push_back(std::move(R));
}

void IA64TargetObjectStreamer::emitUnwindSave(StringRef RegName,
                                              unsigned SaveReg,
                                              uint64_t SlotOffset) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  uint64_t T = currentRegionSlotOffset() + SlotOffset;
  uint8_t GR = normalizeGR(SaveReg);

  if (R.IsPrologue) {
    StringRef Key = RegName.starts_with("@") ? RegName.drop_front(1) : RegName;
    if (Key == "rp" || Key == "b0") {
      R.Body.emitRpWhen(T);
      R.Body.emitRpGR(GR);
      return;
    }
    if (Key == "ar.pfs") {
      R.Body.emitPfsWhen(T);
      R.Body.emitPfsGR(GR);
      return;
    }
    if (Key == "pr" || Key == "preds") {
      R.Body.emitPredsWhen(T);
      R.Body.emitPredsGR(GR);
      return;
    }
    if (Key == "ar.unat") {
      R.Body.emitUnatWhen(T);
      R.Body.emitUnatGR(GR);
      return;
    }
    if (Key == "ar.lc") {
      R.Body.emitLcWhen(T);
      R.Body.emitLcGR(GR);
      return;
    }
    if (Key == "ar.fpsr") {
      R.Body.emitFpsrWhen(T);
      R.Body.emitFpsrGR(GR);
      return;
    }
    if (Key == "ar.rnat") {
      R.Body.emitRnatWhen(T);
      R.Body.emitRnatGR(GR);
      return;
    }
    if (Key == "ar.bsp") {
      R.Body.emitBspWhen(T);
      R.Body.emitBspGR(GR);
      return;
    }
    if (Key == "ar.bspstore") {
      R.Body.emitBspstoreWhen(T);
      R.Body.emitBspstoreGR(GR);
      return;
    }
    if (Key == "priunat") {
      R.Body.emitPriunatWhenGR(T);
      R.Body.emitPriunatGR(GR);
      return;
    }
    if (Key == "psp" || Key == "sp") {
      R.Body.emitMemStackV(T);
      R.Body.emitPspGR(GR);
      return;
    }
  }

  emitValidatedX2(R, RegName, /*DstAB=GR*/ 0, GR, T);
}

void IA64TargetObjectStreamer::emitUnwindSaveReg(StringRef RegName,
                                                 StringRef TargetReg,
                                                 uint64_t SlotOffset) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  uint64_t T = currentRegionSlotOffset() + SlotOffset;
  uint8_t DstAB = 0, DstReg = 0;
  if (!parseRegSpec(TargetReg, DstAB, DstReg))
    return;
  if (DstAB == 0 && R.IsPrologue) {
    emitUnwindSave(RegName, DstReg, SlotOffset);
    return;
  }
  emitValidatedX2(R, RegName, DstAB, DstReg, T);
}

void IA64TargetObjectStreamer::emitUnwindSaveSp(StringRef RegName,
                                                int64_t Offset,
                                                uint64_t SlotOffset) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  uint64_t T = currentRegionSlotOffset() + SlotOffset;
  uint64_t SpOff = encodeSpoff(Offset);
  StringRef Key = RegName.starts_with("@") ? RegName.drop_front(1) : RegName;

  if (R.IsPrologue) {
    if (Key == "rp" || Key == "b0") {
      R.Body.emitRpWhen(T);
      R.Body.emitRpSprel(SpOff);
      return;
    }
    if (Key == "ar.pfs") {
      R.Body.emitPfsWhen(T);
      R.Body.emitPfsSprel(SpOff);
      return;
    }
    if (Key == "pr" || Key == "preds") {
      R.Body.emitPredsWhen(T);
      R.Body.emitPredsSprel(SpOff);
      return;
    }
    if (Key == "ar.lc") {
      R.Body.emitLcWhen(T);
      R.Body.emitLcSprel(SpOff);
      return;
    }
    if (Key == "ar.unat") {
      R.Body.emitUnatWhen(T);
      R.Body.emitUnatSprel(SpOff);
      return;
    }
    if (Key == "ar.fpsr") {
      R.Body.emitFpsrWhen(T);
      R.Body.emitFpsrSprel(SpOff);
      return;
    }
    if (Key == "ar.bsp") {
      R.Body.emitBspWhen(T);
      R.Body.emitBspSprel(SpOff);
      return;
    }
    if (Key == "ar.bspstore") {
      R.Body.emitBspstoreWhen(T);
      R.Body.emitBspstoreSprel(SpOff);
      return;
    }
    if (Key == "ar.rnat") {
      R.Body.emitRnatWhen(T);
      R.Body.emitRnatSprel(SpOff);
      return;
    }
    if (Key == "priunat") {
      R.Body.emitPriunatWhenMem(T);
      R.Body.emitPriunatSprel(SpOff);
      return;
    }
    if (Key == "psp" || Key == "sp") {
      R.Body.emitMemStackV(T);
      R.Body.emitPspSprel(SpOff);
      return;
    }
  }

  emitValidatedX1(R, /*IsSprel=*/true, RegName, T, SpOff);
}

void IA64TargetObjectStreamer::emitUnwindSavePsp(StringRef RegName,
                                                 int64_t Offset,
                                                 uint64_t SlotOffset) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  uint64_t T = currentRegionSlotOffset() + SlotOffset;
  uint64_t PspOff = encodePspoff(Offset);
  StringRef Key = RegName.starts_with("@") ? RegName.drop_front(1) : RegName;

  if (R.IsPrologue) {
    if (Key == "rp" || Key == "b0") {
      R.Body.emitRpWhen(T);
      R.Body.emitRpPsprel(PspOff);
      return;
    }
    if (Key == "ar.pfs") {
      R.Body.emitPfsWhen(T);
      R.Body.emitPfsPsprel(PspOff);
      return;
    }
    if (Key == "pr" || Key == "preds") {
      R.Body.emitPredsWhen(T);
      R.Body.emitPredsPsprel(PspOff);
      return;
    }
    if (Key == "ar.lc") {
      R.Body.emitLcWhen(T);
      R.Body.emitLcPsprel(PspOff);
      return;
    }
    if (Key == "ar.unat") {
      R.Body.emitUnatWhen(T);
      R.Body.emitUnatPsprel(PspOff);
      return;
    }
    if (Key == "ar.fpsr") {
      R.Body.emitFpsrWhen(T);
      R.Body.emitFpsrPsprel(PspOff);
      return;
    }
    if (Key == "ar.bsp") {
      R.Body.emitBspWhen(T);
      R.Body.emitBspPsprel(PspOff);
      return;
    }
    if (Key == "ar.bspstore") {
      R.Body.emitBspstoreWhen(T);
      R.Body.emitBspstorePsprel(PspOff);
      return;
    }
    if (Key == "ar.rnat") {
      R.Body.emitRnatWhen(T);
      R.Body.emitRnatPsprel(PspOff);
      return;
    }
    if (Key == "priunat") {
      R.Body.emitPriunatWhenMem(T);
      R.Body.emitPriunatPsprel(PspOff);
      return;
    }
    if (Key == "psp" || Key == "sp") {
      if (getContext().getTargetTriple().isOSBinFormatCOFF()) {
        getContext().reportError(
            SMLoc(), "Windows IA-64 COFF unwind info does not support SCRA X1 "
                     "psp_psprel descriptors");
        return;
      }
      R.Body.emitMemStackV(T);
      R.Body.emitPspPsprel(T, PspOff);
      return;
    }
    if (getContext().getTargetTriple().isOSBinFormatCOFF()) {
      uint8_t AB = 0, Reg = 0;
      if (parseRegSpec(RegName, AB, Reg)) {
        if (AB == 0 && Reg >= 4 && Reg <= 7) {
          R.WinPrologueCSRSpills.push_back(
              {2, static_cast<uint8_t>(Reg - 4), Offset});
          return;
        }
        if (AB == 1 && Reg >= 2 && Reg <= 5) {
          R.WinPrologueCSRSpills.push_back(
              {0, static_cast<uint8_t>(Reg - 2), Offset});
          return;
        }
        if (AB == 1 && Reg >= 16 && Reg <= 31) {
          R.WinPrologueCSRSpills.push_back(
              {0, static_cast<uint8_t>(4 + (Reg - 16)), Offset});
          return;
        }
        if (AB == 2 && Reg >= 1 && Reg <= 5) {
          R.WinPrologueCSRSpills.push_back(
              {1, static_cast<uint8_t>(Reg - 1), Offset});
          return;
        }
      }
    }
  }

  emitValidatedX1(R, /*IsSprel=*/false, RegName, T, PspOff);
}

void IA64TargetObjectStreamer::emitUnwindSaveG(unsigned Mask, unsigned GrSave) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  if (GrSave == 0)
    R.Body.emitGrMem(static_cast<uint8_t>(Mask & 0x0FU));
  else
    R.Body.emitGrGR(static_cast<uint8_t>(Mask & 0x0FU), normalizeGR(GrSave));
}

void IA64TargetObjectStreamer::emitUnwindSaveF(unsigned Mask) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  if ((Mask & ~0x0FU) == 0)
    R.Body.emitFrMem(static_cast<uint8_t>(Mask & 0x0FU));
  else
    R.Body.emitFrgrMem(0, Mask & 0xFFFFFU);
}

void IA64TargetObjectStreamer::emitUnwindSaveB(unsigned Mask, unsigned GrSave) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  if (GrSave == 0)
    R.Body.emitBrMem(static_cast<uint8_t>(Mask & 0x1FU));
  else
    R.Body.emitBrGR(static_cast<uint8_t>(Mask & 0x1FU), normalizeGR(GrSave));
}

void IA64TargetObjectStreamer::emitUnwindSaveGF(unsigned GMask,
                                                unsigned FMask) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  R.Body.emitFrgrMem(static_cast<uint8_t>(GMask & 0x0FU), FMask & 0xFFFFFU);
}

void IA64TargetObjectStreamer::emitUnwindFframe(int64_t FrameSize,
                                                uint64_t SlotOffset) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  uint64_t T = currentRegionSlotOffset() + SlotOffset;
  CurProc.HasFixedFrame = true;
  CurProc.FixedFrameSize = FrameSize;
  uint64_t SizeIn16B = FrameSize > 0 ? static_cast<uint64_t>(FrameSize) / 16ULL
                                     : 0ULL;
  R.Body.emitMemStackF(T, SizeIn16B);
}

void IA64TargetObjectStreamer::emitUnwindVframe(unsigned FrameReg,
                                                uint64_t SlotOffset) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  uint64_t T = currentRegionSlotOffset() + SlotOffset;
  R.Body.emitMemStackV(T);
  R.Body.emitPspGR(normalizeGR(FrameReg));
}

void IA64TargetObjectStreamer::emitUnwindVframePsp(int64_t Offset,
                                                   uint64_t SlotOffset) {
  if (!CurProc.Active)
    return;
  if (getContext().getTargetTriple().isOSBinFormatCOFF()) {
    getContext().reportError(
        SMLoc(), "Windows IA-64 COFF unwind info does not support SCRA X1 "
                 "psp_psprel descriptors");
    return;
  }
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  uint64_t T = currentRegionSlotOffset() + SlotOffset;
  R.Body.emitMemStackV(T);
  R.Body.emitPspPsprel(T, encodePspoff(Offset));
}

void IA64TargetObjectStreamer::emitUnwindSpill(int64_t Offset) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  // Per Intel IAS & GAS specification, `.spill offset` sets spill_base to
  // (psp - offset), encoded in SCRA P7:spill_base as pspoff = (16 + offset)/4.
  uint64_t PspOff = (Offset >= -16) ? static_cast<uint64_t>(16 + Offset) / 4ULL
                                    : encodePspoff(Offset);
  R.Body.emitSpillBase(PspOff);
}

void IA64TargetObjectStreamer::emitUnwindSpillReg(StringRef RegName,
                                                  StringRef TargetReg) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/false);
  uint64_t T = currentRegionSlotOffset();
  uint8_t DstAB = 0, DstReg = 0;
  if (parseRegSpec(TargetReg, DstAB, DstReg))
    emitValidatedX2(R, RegName, DstAB, DstReg, T);
}

void IA64TargetObjectStreamer::emitUnwindSpillSp(StringRef RegName,
                                                 int64_t Offset) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/false);
  uint64_t T = currentRegionSlotOffset();
  emitValidatedX1(R, /*IsSprel=*/true, RegName, T, encodeSpoff(Offset));
}

void IA64TargetObjectStreamer::emitUnwindSpillPsp(StringRef RegName,
                                                  int64_t Offset) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/false);
  uint64_t T = currentRegionSlotOffset();
  emitValidatedX1(R, /*IsSprel=*/false, RegName, T, encodePspoff(Offset));
}

void IA64TargetObjectStreamer::emitUnwindSpillMem(StringRef RegName,
                                                  int64_t Offset,
                                                  bool IsPspRel) {
  if (IsPspRel)
    emitUnwindSpillPsp(RegName, Offset);
  else
    emitUnwindSpillSp(RegName, Offset);
}

void IA64TargetObjectStreamer::emitUnwindRestoreSp(uint64_t SlotOffset) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/false);
  R.RestoreSpSlots.push_back(CurProc.CurrentSlot + SlotOffset);
}

void IA64TargetObjectStreamer::emitUnwindLabelState(uint32_t Label) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/false);
  R.Body.emitLabelState(Label);
}

void IA64TargetObjectStreamer::emitUnwindCopyState(uint32_t Label) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/false);
  R.Body.emitCopyState(Label);
}

void IA64TargetObjectStreamer::setUnwindFlags(uint16_t Flags) {
  if (!CurProc.Active)
    return;
  CurProc.HasUnwindInfo = true;
  CurProc.UnwindFlags = Flags;
}

void IA64TargetObjectStreamer::emitUnwindPersonality(MCSymbol *Personality) {
  if (!CurProc.Active)
    return;
  CurProc.HasUnwindInfo = true;
  CurProc.PersonalitySym = Personality;
  if (CurProc.UnwindFlags == 0)
    CurProc.UnwindFlags =
        IA64Unwind::UNW_FLAG_EHANDLER | IA64Unwind::UNW_FLAG_UHANDLER;
}

void IA64TargetObjectStreamer::emitUnwindHandlerData() {
  if (!CurProc.Active || CurProc.HandlerDataEmitted)
    return;

  CurProc.HasUnwindInfo = true;
  CurProc.HandlerDataEmitted = true;

  // Close the procedure's code range in its code section before switching to
  // the unwind info section so subsequent inline data directives land right
  // after the header and personality pointer.
  if (CurProc.CodeSection &&
      Streamer.getCurrentSectionOnly() != CurProc.CodeSection)
    Streamer.switchSection(CurProc.CodeSection, CurProc.CodeSubSection);
  Streamer.emitLabel(CurProc.EndSym);
  closeCurrentRegion();

  SmallVector<uint8_t, 64> DescBytes;
  serializeRegions(DescBytes);
  uint32_t LengthQwords = static_cast<uint32_t>(DescBytes.size() / 8);
  uint16_t Flags = CurProc.PersonalitySym
                       ? (CurProc.UnwindFlags
                              ? CurProc.UnwindFlags
                              : static_cast<uint16_t>(
                                    IA64Unwind::UNW_FLAG_EHANDLER |
                                    IA64Unwind::UNW_FLAG_UHANDLER))
                       : 0;
  emitUnwindInfoSection(DescBytes, LengthQwords, Flags, CurProc.PersonalitySym,
                        /*KeepInUnwindInfoSection=*/true);
}

void IA64TargetObjectStreamer::emitUnwindUnwabi(uint8_t Abi, uint8_t Context) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  R.Body.emitABI(Abi, Context);
}

void IA64TargetObjectStreamer::emitUnwindAltrp(unsigned BReg) {
  if (!CurProc.Active)
    return;
  UnwindRegion &R = ensureActiveRegion(/*DefaultPrologue=*/true);
  R.Body.emitRpBR(normalizeBR(BReg));
}

void IA64TargetObjectStreamer::noteBundleEmitted() {
  if (CurProc.Active && !CurProc.HandlerDataEmitted)
    CurProc.CurrentSlot += 3;
}

void IA64TargetObjectStreamer::emitEndp(ArrayRef<MCSymbol *> Syms) {
  if (!CurProc.Active)
    return;

  if (!CurProc.HandlerDataEmitted) {
    if (CurProc.CodeSection &&
        Streamer.getCurrentSectionOnly() != CurProc.CodeSection)
      Streamer.switchSection(CurProc.CodeSection, CurProc.CodeSubSection);
    Streamer.emitLabel(CurProc.EndSym);
    closeCurrentRegion();
    if (CurProc.HasUnwindInfo) {
      SmallVector<uint8_t, 64> DescBytes;
      serializeRegions(DescBytes);
      uint32_t LengthQwords = static_cast<uint32_t>(DescBytes.size() / 8);
      uint16_t Flags = CurProc.PersonalitySym
                           ? (CurProc.UnwindFlags
                                  ? CurProc.UnwindFlags
                                  : static_cast<uint16_t>(
                                        IA64Unwind::UNW_FLAG_EHANDLER |
                                        IA64Unwind::UNW_FLAG_UHANDLER))
                           : 0;
      emitUnwindInfoSection(DescBytes, LengthQwords, Flags,
                            CurProc.PersonalitySym,
                            /*KeepInUnwindInfoSection=*/false);
    }
  }

  if (CurProc.HasUnwindInfo)
    emitUnwindTableEntry();

  onEndProc(Syms.empty() ? ArrayRef<MCSymbol *>(CurProc.ProcSyms) : Syms);

  if (CurProc.CodeSection)
    Streamer.switchSection(CurProc.CodeSection, CurProc.CodeSubSection);

  CurProc.reset();
}
