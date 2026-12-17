//===-- IA64TargetStreamer.h - IA-64 Target Streamer ------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Shared target streamer interface for Intel Itanium (IA-64) procedures,
// SCRA unwind directives, Plabels, and 128-bit bundle tracking across ASM,
// ELF, and Windows PE/COFF backends.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64TARGETSTREAMER_H
#define LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64TARGETSTREAMER_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/Support/IA64Unwind.h"
#include <cstdint>
#include <string>
#include <utility>

namespace llvm {

class formatted_raw_ostream;
class MCInst;
class MCInstPrinter;
class MCSection;
class MCSubtargetInfo;
class MCSymbol;
class raw_ostream;

/// Base IA-64 target streamer defining the full directive and unwind contract.
class IA64TargetStreamer : public MCTargetStreamer {
  uint64_t GenuineSyllables = 0;
  uint64_t AddedNops = 0;

public:
  explicit IA64TargetStreamer(MCStreamer &S);
  ~IA64TargetStreamer() override;

  // Procedure boundaries.
  virtual void emitProc(ArrayRef<MCSymbol *> Syms) {}
  virtual void emitSplitColdProc(MCSymbol *Sym) { emitProc({Sym}); }
  virtual void promoteProcSymbol(MCSymbol *OldSym, MCSymbol *NewSym) {}
  virtual void emitEndp(ArrayRef<MCSymbol *> Syms) {}
  virtual bool isProcActive() const { return false; }
  virtual void setUnwindFlags(uint16_t Flags) {}

  // SCRA unwind region & descriptor directives.
  virtual void emitUnwindPrologue(uint32_t Mask, int32_t GrSave) {}
  virtual void emitUnwindBody() {}
  virtual void emitUnwindSave(StringRef RegName, unsigned SaveReg,
                              uint64_t SlotOffset = 0) {}
  virtual void emitUnwindSaveReg(StringRef RegName, StringRef TargetReg,
                                 uint64_t SlotOffset = 0) {}
  virtual void emitUnwindSaveSp(StringRef RegName, int64_t Offset,
                                uint64_t SlotOffset = 0) {}
  virtual void emitUnwindSavePsp(StringRef RegName, int64_t Offset,
                                 uint64_t SlotOffset = 0) {}
  virtual void emitUnwindSaveG(unsigned Mask, unsigned GrSave = 0) {}
  virtual void emitUnwindSaveF(unsigned Mask) {}
  virtual void emitUnwindSaveB(unsigned Mask, unsigned GrSave) {}
  virtual void emitUnwindSaveGF(unsigned GMask, unsigned FMask) {}
  virtual void emitUnwindFframe(int64_t FrameSize, uint64_t SlotOffset = 0) {}
  virtual void emitUnwindVframe(unsigned FrameReg, uint64_t SlotOffset = 0) {}
  virtual void emitUnwindVframePsp(int64_t Offset, uint64_t SlotOffset = 0) {}
  virtual void emitUnwindSpill(int64_t Offset) {}
  virtual void emitUnwindSpillReg(StringRef RegName, StringRef TargetReg) {}
  virtual void emitUnwindSpillSp(StringRef RegName, int64_t Offset) {}
  virtual void emitUnwindSpillPsp(StringRef RegName, int64_t Offset) {}
  virtual void emitUnwindSpillMem(StringRef RegName, int64_t Offset,
                                  bool IsPspRel) {}
  virtual void emitUnwindRestoreSp(uint64_t SlotOffset = 0) {}
  virtual void emitUnwindLabelState(uint32_t Label) {}
  virtual void emitUnwindCopyState(uint32_t Label) {}
  virtual void emitUnwindPersonality(MCSymbol *Personality) {}
  virtual void emitUnwindHandlerData() {}
  virtual void emitUnwindUnwabi(uint8_t Abi, uint8_t Context) {}
  virtual void emitUnwindAltrp(unsigned BReg) {}

  // Function descriptor (Plabel), bundle slot tracking, and `-S nops` stats.
  virtual void emitPlabel(MCSymbol *FuncSym, MCSymbol *CodeSym) {}
  virtual void noteBundleEmitted() {}
  virtual void noteBundleStats(uint64_t Genuine, uint64_t Added) {
    GenuineSyllables += Genuine;
    AddedNops += Added;
  }
  uint64_t getGenuineSyllables() const { return GenuineSyllables; }
  uint64_t getAddedNops() const { return AddedNops; }
};

/// Assembly text streamer for IA-64 directives and bundle pretty-printing.
class IA64TargetAsmStreamer final : public IA64TargetStreamer {
  formatted_raw_ostream &OS;
  SmallVector<std::pair<unsigned, std::string>, 4> DeferredSlotDirectives;

  void emitSlotDirective(std::string Dir, uint64_t SlotOffset);
  void flushDeferredSlotDirectives();

public:
  IA64TargetAsmStreamer(MCStreamer &S, formatted_raw_ostream &OS);

  void prettyPrintAsm(MCInstPrinter &InstPrinter, uint64_t Address,
                      const MCInst &Inst, const MCSubtargetInfo &STI,
                      raw_ostream &OS) override;

  void emitProc(ArrayRef<MCSymbol *> Syms) override;
  void emitEndp(ArrayRef<MCSymbol *> Syms) override;
  void emitUnwindPrologue(uint32_t Mask, int32_t GrSave) override;
  void emitUnwindBody() override;
  void emitUnwindSave(StringRef RegName, unsigned SaveReg,
                      uint64_t SlotOffset = 0) override;
  void emitUnwindSaveReg(StringRef RegName, StringRef TargetReg,
                         uint64_t SlotOffset = 0) override;
  void emitUnwindSaveSp(StringRef RegName, int64_t Offset,
                        uint64_t SlotOffset = 0) override;
  void emitUnwindSavePsp(StringRef RegName, int64_t Offset,
                         uint64_t SlotOffset = 0) override;
  void emitUnwindSaveG(unsigned Mask, unsigned GrSave = 0) override;
  void emitUnwindSaveF(unsigned Mask) override;
  void emitUnwindSaveB(unsigned Mask, unsigned GrSave) override;
  void emitUnwindSaveGF(unsigned GMask, unsigned FMask) override;
  void emitUnwindFframe(int64_t FrameSize, uint64_t SlotOffset = 0) override;
  void emitUnwindVframe(unsigned FrameReg, uint64_t SlotOffset = 0) override;
  void emitUnwindVframePsp(int64_t Offset, uint64_t SlotOffset = 0) override;
  void emitUnwindSpill(int64_t Offset) override;
  void emitUnwindSpillReg(StringRef RegName, StringRef TargetReg) override;
  void emitUnwindSpillSp(StringRef RegName, int64_t Offset) override;
  void emitUnwindSpillPsp(StringRef RegName, int64_t Offset) override;
  void emitUnwindSpillMem(StringRef RegName, int64_t Offset,
                          bool IsPspRel) override;
  void emitUnwindRestoreSp(uint64_t SlotOffset = 0) override;
  void emitUnwindLabelState(uint32_t Label) override;
  void emitUnwindCopyState(uint32_t Label) override;
  void emitUnwindPersonality(MCSymbol *Personality) override;
  void emitUnwindHandlerData() override;
  void emitUnwindUnwabi(uint8_t Abi, uint8_t Context) override;
  void emitUnwindAltrp(unsigned BReg) override;
  void emitPlabel(MCSymbol *FuncSym, MCSymbol *CodeSym) override;
};

/// Shared SCRA unwind state machine for IA-64 object target streamers (ELF and
/// Windows PE/COFF). Subclasses emit format-specific unwind sections and
/// Plabels.
class IA64TargetObjectStreamer : public IA64TargetStreamer {
protected:
  struct WinPrologueCSRSpill {
    uint8_t Kind = 0; // 0 = FR, 1 = BR, 2 = GR
    uint8_t Bit = 0;
    int64_t ByteOff = 0;
  };

  struct UnwindRegion {
    bool IsPrologue = false;
    bool HasPrologueGR = false;
    uint8_t PrologueMask = 0;
    uint8_t PrologueGRSave = 0;
    uint64_t StartSlot = 0;
    uint64_t EndSlot = 0;
    IA64Unwind::IA64UnwindBuilder Body;
    SmallVector<uint64_t, 2> RestoreSpSlots;
    SmallVector<WinPrologueCSRSpill, 8> WinPrologueCSRSpills;
  };

  struct ProcState {
    bool Active = false;
    bool HasUnwindInfo = false;
    bool HasFixedFrame = false;
    bool HandlerDataEmitted = false;
    bool PlabelEmitted = false;
    bool SuppressPlabel = false;
    bool SuppressELFSize = false;
    uint16_t UnwindFlags = 0;
    int64_t FixedFrameSize = 0;
    uint64_t CurrentSlot = 0;
    MCSection *CodeSection = nullptr;
    uint32_t CodeSubSection = 0;
    MCSymbol *BeginSym = nullptr;
    MCSymbol *EndSym = nullptr;
    MCSymbol *UnwindInfoSym = nullptr;
    MCSymbol *PersonalitySym = nullptr;
    SmallVector<MCSymbol *, 4> ProcSyms;
    SmallVector<UnwindRegion, 4> Regions;

    void reset() {
      Active = false;
      HasUnwindInfo = false;
      HasFixedFrame = false;
      HandlerDataEmitted = false;
      PlabelEmitted = false;
      SuppressPlabel = false;
      SuppressELFSize = false;
      UnwindFlags = 0;
      FixedFrameSize = 0;
      CurrentSlot = 0;
      CodeSection = nullptr;
      CodeSubSection = 0;
      BeginSym = nullptr;
      EndSym = nullptr;
      UnwindInfoSym = nullptr;
      PersonalitySym = nullptr;
      ProcSyms.clear();
      Regions.clear();
    }
  };

  ProcState CurProc;

  UnwindRegion &ensureActiveRegion(bool DefaultPrologue);
  void closeCurrentRegion();
  uint64_t currentRegionSlotOffset() const;
  void serializeRegions(SmallVectorImpl<uint8_t> &OutBytes) const;

  static uint8_t normalizeGR(unsigned Reg);
  static uint8_t normalizeBR(unsigned Reg);
  static bool parseRegSpec(StringRef Name, uint8_t &AB, uint8_t &Reg);
  uint64_t encodeSpoff(int64_t ByteOff);
  uint64_t encodePspoff(int64_t ByteOff);
  void emitValidatedX1(UnwindRegion &R, bool IsSprel, StringRef RegName,
                       uint64_t Time, uint64_t Offset);
  void emitValidatedX2(UnwindRegion &R, StringRef RegName, uint8_t DstAB,
                       uint8_t DstReg, uint64_t Time);

  // Hooks implemented by ELF and WinCOFF subclasses.
  virtual void onBeginProc(ArrayRef<MCSymbol *> Syms) = 0;
  virtual void emitUnwindInfoSection(ArrayRef<uint8_t> DescBytes,
                                     uint32_t LengthQwords, uint16_t Flags,
                                     MCSymbol *Personality,
                                     bool KeepInUnwindInfoSection) = 0;
  virtual void emitUnwindTableEntry() = 0;
  virtual void onEndProc(ArrayRef<MCSymbol *> Syms) = 0;

public:
  explicit IA64TargetObjectStreamer(MCStreamer &S);
  ~IA64TargetObjectStreamer() override;

  void emitProc(ArrayRef<MCSymbol *> Syms) override;
  void emitSplitColdProc(MCSymbol *Sym) override;
  void promoteProcSymbol(MCSymbol *OldSym, MCSymbol *NewSym) override;
  void emitEndp(ArrayRef<MCSymbol *> Syms) override;
  bool isProcActive() const override { return CurProc.Active; }
  void setUnwindFlags(uint16_t Flags) override;
  void emitUnwindPrologue(uint32_t Mask, int32_t GrSave) override;
  void emitUnwindBody() override;
  void emitUnwindSave(StringRef RegName, unsigned SaveReg,
                      uint64_t SlotOffset = 0) override;
  void emitUnwindSaveReg(StringRef RegName, StringRef TargetReg,
                         uint64_t SlotOffset = 0) override;
  void emitUnwindSaveSp(StringRef RegName, int64_t Offset,
                        uint64_t SlotOffset = 0) override;
  void emitUnwindSavePsp(StringRef RegName, int64_t Offset,
                         uint64_t SlotOffset = 0) override;
  void emitUnwindSaveG(unsigned Mask, unsigned GrSave = 0) override;
  void emitUnwindSaveF(unsigned Mask) override;
  void emitUnwindSaveB(unsigned Mask, unsigned GrSave) override;
  void emitUnwindSaveGF(unsigned GMask, unsigned FMask) override;
  void emitUnwindFframe(int64_t FrameSize, uint64_t SlotOffset = 0) override;
  void emitUnwindVframe(unsigned FrameReg, uint64_t SlotOffset = 0) override;
  void emitUnwindVframePsp(int64_t Offset, uint64_t SlotOffset = 0) override;
  void emitUnwindSpill(int64_t Offset) override;
  void emitUnwindSpillReg(StringRef RegName, StringRef TargetReg) override;
  void emitUnwindSpillSp(StringRef RegName, int64_t Offset) override;
  void emitUnwindSpillPsp(StringRef RegName, int64_t Offset) override;
  void emitUnwindSpillMem(StringRef RegName, int64_t Offset,
                          bool IsPspRel) override;
  void emitUnwindRestoreSp(uint64_t SlotOffset = 0) override;
  void emitUnwindLabelState(uint32_t Label) override;
  void emitUnwindCopyState(uint32_t Label) override;
  void emitUnwindPersonality(MCSymbol *Personality) override;
  void emitUnwindHandlerData() override;
  void emitUnwindUnwabi(uint8_t Abi, uint8_t Context) override;
  void emitUnwindAltrp(unsigned BReg) override;
  void noteBundleEmitted() override;
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64TARGETSTREAMER_H
