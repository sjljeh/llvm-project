//===-- IA64MachineFunctionInfo.h - IA-64 machine function info -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Per-MachineFunction target state for Intel Itanium (IA-64), tracking the
// Register Stack Engine (RSE) frame partition (in / local / out), assigned
// stacked save registers (ar.pfs, b0, gp, sp, ar.unat), varargs homing,
// hidden sret pointer, and Windows IA-64 8 KB stack probing parameters.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64MACHINEFUNCTIONINFO_H
#define LLVM_LIB_TARGET_IA64_IA64MACHINEFUNCTIONINFO_H

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/Register.h"
#include "llvm/MC/MCRegister.h"
#include <cstdint>
#include <limits>

namespace llvm {

class Function;
class TargetSubtargetInfo;

class IA64MachineFunctionInfo : public MachineFunctionInfo {
  /// Number of incoming parameter registers in0..in{NumIns-1} (R32..R39).
  unsigned NumIns = 0;

  /// Number of local stacked registers (compacted user locals + saved state).
  unsigned NumLocals = 0;

  /// Number of outgoing call parameter registers out0..out{NumOuts-1}.
  unsigned NumOuts = 0;

  /// Number of rotating general registers (multiple of 8, `sor * 8`, r32..).
  unsigned NumRotGRs = 0;

  /// Stacked local GR assigned to save ar.pfs (written by entry `alloc`).
  MCRegister SavePfsReg;

  /// Stacked local GR assigned to save return pointer b0 (rp).
  MCRegister SaveRpReg;

  /// Stacked local GR assigned to save global pointer r1 (gp).
  MCRegister SaveGpReg;

  /// Stacked local GR assigned to save entry stack pointer r12 (psp) when
  /// the function uses a dynamic frame / frame pointer.
  MCRegister SaveSpReg;

  /// Stacked local GR assigned to save caller's ar.unat before st8.spill.
  MCRegister SaveUnatReg;

  /// Stacked local GR assigned to save post-prologue primary ar.unat
  /// (@priunat) when both prologue GR CSR spills and body varargs homing
  /// execute st8.spill in the same function.
  MCRegister SavePriUnatReg;

  /// Stacked local GR assigned to bulk-save caller's preserved predicates (pr).
  MCRegister SavePrReg;

  /// Stacked local GR assigned to save caller's callee-saved loop count
  /// register ar.lc (AR65) when hardware counted loops are used.
  MCRegister SaveLcReg;

  /// Frame index of the start of the variadic argument homing area.
  int VarArgsFrameIndex = 0;

  /// Fixed frame index at offset 0 (psp / incoming sp) for Windows IA-64
  /// llvm.localaddress / LOCAL_ESCAPE frame recovery.
  int WinEHLocalAddressFI = std::numeric_limits<int>::max();

  /// Virtual register holding the hidden input-only sret pointer from r8.
  Register SRetReturnReg;

  /// True if the function makes any normal call (clobbering b0 / ar.pfs / gp).
  bool HasCalls = false;

  /// True if IA64RSEFrameFinalizer emitted an entry `alloc` instruction.
  bool UsesAlloc = false;

  /// True if an entry `alloc` is required even without calls/locals (e.g. varargs).
  bool ForceAlloc = false;

  /// True if callee-saved GRs (r4..r7) or varargs require saving ar.unat.
  bool NeedsUnatSave = false;

  /// True if varargs homing emits body st8.spill stores that modify ar.unat.
  bool HasVarArgsSpill = false;

  /// True if both prologue GR CSR st8.spill and body varargs st8.spill require
  /// saving/restoring primary ar.unat (@priunat).
  bool NeedsPriUnatSave = false;

  /// True if callee-saved predicates (p1..p5, p16..p63) require saving pr.
  bool NeedsPrSave = false;

  /// True if this function writes callee-saved ar.lc (AR65) and must save/
  /// restore it in a stacked local GR.
  bool NeedsLcSave = false;

  /// True if any outgoing call passes arguments on the stack beyond the
  /// mandatory 16-byte caller scratch area.
  bool HasStackCallArgs = false;

  /// True once IA64ExpandPseudoPass has expanded all CodeGen pseudos.
  bool ExpandedPseudos = false;

  /// True while post-RA IfConverter is executing (gates off br.cloop analysis
  /// during IfConverter while keeping it analyzable in BranchFolder and
  /// MachineBlockPlacement).
  bool InIfConverter = false;

  /// True if IA64RSEFrameFinalizer prepared RSE/PR state for rotating-register
  /// `br.ctop` software pipelining in this function.
  bool HasRotatingSWP = false;

  /// Finalized fixed stack frame size in bytes (16-byte aligned).
  uint64_t FixedFrameSize = 0;

  /// Stack probe interval in bytes (8192 bytes on Windows IA-64).
  unsigned WinStackProbeSize = 8192;

  /// Pre-RA adjacent aligned FP load-pair mates (maps each virtual FR in a
  /// pair to its partner so RA hints opposite register parity for `ldfp*`).
  DenseMap<Register, Register> FPPairMate;

  /// Inline `chk.s` recovery blocks originating outside a shrink-wrapped frame
  /// (pre-prologue / post-epilogue state-2 blocks) so IA64AsmPrinter emits
  /// `.body ; .copy_state 2` for them even though recovery blocks have no CFG
  /// predecessors.
  SmallPtrSet<const MachineBasicBlock *, 4> OutsideFrameRecMBBs;

public:
  /// Sentinel operand indices for hardwired constant registers in a
  /// `PSEUDO_CHK_S_GROUP_{INT,FP}` replay step descriptor.
  static constexpr uint8_t ChkSOpNone = 252;
  static constexpr uint8_t ChkSOpF1 = 253;
  static constexpr uint8_t ChkSOpF0 = 254;
  static constexpr uint8_t ChkSOpR0 = 255;

  /// Single replay step (either a non-speculative load or a NaT-propagating
  /// combine operation) inside a merged `PSEUDO_CHK_S_GROUP_{INT,FP}` recovery
  /// block. Register references are stored as operand indices into the
  /// `PSEUDO_CHK_S_GROUP_*` instruction so post-speculation register remapping
  /// (RSE finalization, anti-dep breaking) automatically stays in sync.
  struct ChkSGroupStep {
    bool IsLoad = false;
    uint16_t Opc = 0;
    uint8_t DstOpIdx = ChkSOpNone;
    uint8_t SrcOpIdx[3] = {ChkSOpNone, ChkSOpNone, ChkSOpNone};
    uint8_t NumSrcs = 0;
    uint8_t NumImms = 0;
    uint8_t FirstMMO = 0;
    uint8_t NumMMOs = 0;
    int64_t Imms[3] = {0, 0, 0};
  };

  struct ChkSGroupDesc {
    SmallVector<ChkSGroupStep, 8> Steps;
  };

private:
  /// Side-table of merged NaT-propagating speculative load/combine recovery
  /// sequences indexed by the `$group_id` immediate operand on
  /// `PSEUDO_CHK_S_GROUP_{INT,FP}`.
  SmallVector<ChkSGroupDesc, 8> ChkSGroups;

public:
  IA64MachineFunctionInfo() = default;

  IA64MachineFunctionInfo(const Function &F, const TargetSubtargetInfo *STI) {}

  MachineFunctionInfo *
  clone(BumpPtrAllocator &Allocator, MachineFunction &DestMF,
        const DenseMap<MachineBasicBlock *, MachineBasicBlock *> &Src2DstMBB)
      const override {
    auto *Copy = DestMF.cloneInfo<IA64MachineFunctionInfo>(*this);
    Copy->OutsideFrameRecMBBs.clear();
    for (const MachineBasicBlock *MBB : OutsideFrameRecMBBs) {
      if (auto *Dst = Src2DstMBB.lookup(const_cast<MachineBasicBlock *>(MBB)))
        Copy->OutsideFrameRecMBBs.insert(Dst);
    }
    return Copy;
  }

  unsigned getNumIns() const { return NumIns; }
  void setNumIns(unsigned N) { NumIns = N; }

  unsigned getNumLocals() const { return NumLocals; }
  void setNumLocals(unsigned N) { NumLocals = N; }

  unsigned getNumOuts() const { return NumOuts; }
  void setNumOuts(unsigned N) { NumOuts = N; }

  unsigned getNumRotGRs() const { return NumRotGRs; }
  void setNumRotGRs(unsigned N) { NumRotGRs = N; }

  bool getHasRotatingSWP() const { return HasRotatingSWP; }
  void setHasRotatingSWP(bool V) { HasRotatingSWP = V; }

  unsigned getSol() const { return NumIns + NumLocals; }
  unsigned getSof() const { return NumIns + NumLocals + NumOuts; }

  MCRegister getSavePfsReg() const { return SavePfsReg; }
  void setSavePfsReg(MCRegister Reg) { SavePfsReg = Reg; }

  MCRegister getSaveRpReg() const { return SaveRpReg; }
  void setSaveRpReg(MCRegister Reg) { SaveRpReg = Reg; }

  MCRegister getSaveGpReg() const { return SaveGpReg; }
  void setSaveGpReg(MCRegister Reg) { SaveGpReg = Reg; }

  MCRegister getSaveSpReg() const { return SaveSpReg; }
  void setSaveSpReg(MCRegister Reg) { SaveSpReg = Reg; }

  MCRegister getSaveUnatReg() const { return SaveUnatReg; }
  void setSaveUnatReg(MCRegister Reg) { SaveUnatReg = Reg; }

  MCRegister getSavePriUnatReg() const { return SavePriUnatReg; }
  void setSavePriUnatReg(MCRegister Reg) { SavePriUnatReg = Reg; }

  MCRegister getSavePrReg() const { return SavePrReg; }
  void setSavePrReg(MCRegister Reg) { SavePrReg = Reg; }

  MCRegister getSaveLcReg() const { return SaveLcReg; }
  void setSaveLcReg(MCRegister Reg) { SaveLcReg = Reg; }

  int getVarArgsFrameIndex() const { return VarArgsFrameIndex; }
  void setVarArgsFrameIndex(int FI) { VarArgsFrameIndex = FI; }

  int getWinEHLocalAddressFI() const { return WinEHLocalAddressFI; }
  void setWinEHLocalAddressFI(int FI) { WinEHLocalAddressFI = FI; }

  Register getSRetReturnReg() const { return SRetReturnReg; }
  void setSRetReturnReg(Register Reg) { SRetReturnReg = Reg; }

  bool getHasCalls() const { return HasCalls; }
  void setHasCalls(bool V) { HasCalls = V; }

  bool getUsesAlloc() const { return UsesAlloc; }
  void setUsesAlloc(bool V) { UsesAlloc = V; }

  bool getForceAlloc() const { return ForceAlloc; }
  void setForceAlloc(bool V) { ForceAlloc = V; }

  bool getNeedsUnatSave() const { return NeedsUnatSave; }
  void setNeedsUnatSave(bool V) { NeedsUnatSave = V; }

  bool getHasVarArgsSpill() const { return HasVarArgsSpill; }
  void setHasVarArgsSpill(bool V) { HasVarArgsSpill = V; }

  bool getNeedsPriUnatSave() const { return NeedsPriUnatSave; }
  void setNeedsPriUnatSave(bool V) { NeedsPriUnatSave = V; }

  bool getNeedsPrSave() const { return NeedsPrSave; }
  void setNeedsPrSave(bool V) { NeedsPrSave = V; }

  bool getNeedsLcSave() const { return NeedsLcSave; }
  void setNeedsLcSave(bool V) { NeedsLcSave = V; }

  bool getHasStackCallArgs() const { return HasStackCallArgs; }
  void setHasStackCallArgs(bool V) { HasStackCallArgs = V; }

  bool getExpandedPseudos() const { return ExpandedPseudos; }
  void setExpandedPseudos(bool V) { ExpandedPseudos = V; }

  bool isInIfConverter() const { return InIfConverter; }
  void setInIfConverter(bool V) { InIfConverter = V; }

  uint64_t getFixedFrameSize() const { return FixedFrameSize; }
  void setFixedFrameSize(uint64_t Size) { FixedFrameSize = Size; }

  unsigned getWinStackProbeSize() const { return WinStackProbeSize; }
  void setWinStackProbeSize(unsigned Size) { WinStackProbeSize = Size; }

  void setFPPairMate(Register VReg, Register Mate) { FPPairMate[VReg] = Mate; }
  Register getFPPairMate(Register VReg) const {
    return FPPairMate.lookup(VReg);
  }
  void updateFPPairMate(Register OldReg, Register NewReg) {
    auto It = FPPairMate.find(OldReg);
    if (It == FPPairMate.end())
      return;
    Register Mate = It->second;
    FPPairMate.erase(It);
    if (Mate != NewReg) {
      FPPairMate[NewReg] = Mate;
      auto MIt = FPPairMate.find(Mate);
      if (MIt != FPPairMate.end() && MIt->second == OldReg)
        MIt->second = NewReg;
    }
  }

  void addOutsideFrameRecMBB(const MachineBasicBlock *MBB) {
    OutsideFrameRecMBBs.insert(MBB);
  }
  const SmallPtrSetImpl<const MachineBasicBlock *> &
  getOutsideFrameRecMBBs() const {
    return OutsideFrameRecMBBs;
  }

  unsigned addChkSGroup(ChkSGroupDesc Desc) {
    unsigned ID = static_cast<unsigned>(ChkSGroups.size());
    ChkSGroups.push_back(std::move(Desc));
    return ID;
  }
  const ChkSGroupDesc *getChkSGroup(unsigned ID) const {
    return ID < ChkSGroups.size() ? &ChkSGroups[ID] : nullptr;
  }
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64MACHINEFUNCTIONINFO_H
