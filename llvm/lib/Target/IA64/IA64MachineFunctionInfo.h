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
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/CallingConvLower.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/Register.h"
#include "llvm/MC/MCRegister.h"
#include <cstdint>
#include <limits>

namespace llvm {

class Function;
class MachineBasicBlock;
class TargetSubtargetInfo;

/// Per-procedure-scope RSE save registers (one for the parent function and one
/// independent compact layout for each outlined Windows EH funclet).
struct IA64ScopeRSEInfo {
  MCRegister SavePfsReg;
  MCRegister SaveRpReg;
  MCRegister SaveGpReg;
  MCRegister SaveSpReg;
  MCRegister SaveUnatReg;
  MCRegister SavePriUnatReg;
  MCRegister SavePrReg;
  MCRegister SaveLcReg;
  MCRegister ScratchBRReg;
  bool UsesAlloc = false;
};

class IA64MachineFunctionInfo : public MachineFunctionInfo {
  /// Number of incoming parameter registers in0..in{NumIns-1} (R32..R39).
  unsigned NumIns = 0;

  /// Number of local stacked registers (compacted user locals + saved state).
  unsigned NumLocals = 0;

  /// Number of outgoing call parameter registers out0..out{NumOuts-1}.
  unsigned NumOuts = 0;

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

  /// Stacked local GR assigned to save caller's loop count register (ar.lc).
  MCRegister SaveLcReg;

  /// Dedicated compacted stacked local GR (from reserved r112) used as a
  /// SCRA-safe scratch temporary for PSEUDO_COPY_BR fallback expansion.
  MCRegister ScratchBRReg;

  /// Frame index of the start of the variadic argument homing area.
  int VarArgsFrameIndex = 0;

  /// Fixed frame index at offset 0 (psp / incoming sp) for Windows IA-64
  /// llvm.localaddress / LOCAL_ESCAPE frame recovery.
  int WinEHLocalAddressFI = std::numeric_limits<int>::max();

  /// Virtual register holding the hidden sret pointer (from r8 or inreg r32/r33).
  Register SRetReturnReg;

  /// True if the hidden sret pointer arrived `inreg` (in a stacked parameter
  /// slot) and must be returned in r8 on exit.
  bool SRetInReg = false;

  /// Unallocated incoming argument registers forwarded untouched through
  /// variadic `musttail` thunks (r32..r39, f8..f15, r8).
  SmallVector<ForwardedRegister, 16> ForwardedMustTailRegParms;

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

  /// True if the function contains any control-speculative GR load (ld*.s).
  bool HasControlSpecGRLoads = false;

  /// True if body speculative GR spills emit st8.spill stores modifying ar.unat.
  bool HasBodyUnatSpill = false;

  /// Stack frame indices holding NaT-tainted GR spills (must use st8.spill /
  /// ld8.fill consistently for every store and reload).
  DenseSet<int> SpeculativeSpillFIs;

  /// Per-funclet compacted RSE save register assignments keyed by funclet
  /// entry MBB, plus MBB -> scope entry mapping for O(1) lookup in
  /// IA64ExpandPseudo and IA64AsmPrinter.
  DenseMap<const MachineBasicBlock *, IA64ScopeRSEInfo> FuncletRSEInfo;
  DenseMap<const MachineBasicBlock *, const MachineBasicBlock *>
      BlockToScopeEntry;

  /// True if both prologue GR CSR st8.spill and body varargs st8.spill require
  /// saving/restoring primary ar.unat (@priunat).
  bool NeedsPriUnatSave = false;

  /// True if callee-saved predicates (p1..p5, p16..p63) require saving pr.
  bool NeedsPrSave = false;

  /// True if a br.ctop modulo-scheduled loop modifies callee-saved ar.lc.
  bool NeedsLcSave = false;

  /// True if this function contains a br.ctop / br.wtop software-pipelined
  /// loop using hardware rotating registers (requires reserving f32..f127,
  /// p16..p63, and saving ar.pfs / pr).
  bool HasRotatingSWP = false;

  /// Number of rotating stacked GRs (r32 .. r(32 + RotatingGRs - 1), always a
  /// multiple of 8, matching `alloc`'s `sor * 8`).
  unsigned RotatingGRs = 0;

  /// True once IA64ExpandPseudoPass has expanded all CodeGen pseudos.
  bool ExpandedPseudos = false;

  /// Finalized fixed stack frame size in bytes (16-byte aligned).
  uint64_t FixedFrameSize = 0;

  /// Extra call-frame space reserved inside fixed frames of outlined WinEH
  /// funclets when the parent function uses dynamic `_alloca` (so funclets
  /// never emit unrecorded dynamic `adds r12` adjustments in their body).
  uint64_t FuncletReservedCallFrameSize = 0;
  bool HasAddedFuncletCallFrame = false;
  bool HasComputedFuncletMBBs = false;

  /// MachineBasicBlocks belonging to outlined WinEH funclets (populated before
  /// PEI eliminates call-frame pseudos).
  SmallPtrSet<const MachineBasicBlock *, 8> FuncletMBBs;

  /// Stack probe interval in bytes (8192 bytes on Windows IA-64).
  unsigned WinStackProbeSize = 8192;

public:
  IA64MachineFunctionInfo() = default;

  IA64MachineFunctionInfo(const Function &F, const TargetSubtargetInfo *STI) {}

  MachineFunctionInfo *
  clone(BumpPtrAllocator &Allocator, MachineFunction &DestMF,
        const DenseMap<MachineBasicBlock *, MachineBasicBlock *> &Src2DstMBB)
      const override {
    auto *Cloned = DestMF.cloneInfo<IA64MachineFunctionInfo>(*this);
    Cloned->FuncletRSEInfo.clear();
    for (const auto &[MBB, Info] : FuncletRSEInfo) {
      if (auto It = Src2DstMBB.find(const_cast<MachineBasicBlock *>(MBB));
          It != Src2DstMBB.end())
        Cloned->FuncletRSEInfo[It->second] = Info;
    }
    Cloned->BlockToScopeEntry.clear();
    for (const auto &[MBB, Entry] : BlockToScopeEntry) {
      auto BIt = Src2DstMBB.find(const_cast<MachineBasicBlock *>(MBB));
      auto EIt = Src2DstMBB.find(const_cast<MachineBasicBlock *>(Entry));
      if (BIt != Src2DstMBB.end() && EIt != Src2DstMBB.end())
        Cloned->BlockToScopeEntry[BIt->second] = EIt->second;
    }
    return Cloned;
  }

  unsigned getNumIns() const { return NumIns; }
  void setNumIns(unsigned N) { NumIns = N; }

  unsigned getNumLocals() const { return NumLocals; }
  void setNumLocals(unsigned N) { NumLocals = N; }

  unsigned getNumOuts() const { return NumOuts; }
  void setNumOuts(unsigned N) { NumOuts = N; }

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

  MCRegister getScratchBRReg() const { return ScratchBRReg; }
  void setScratchBRReg(MCRegister Reg) { ScratchBRReg = Reg; }

  int getVarArgsFrameIndex() const { return VarArgsFrameIndex; }
  void setVarArgsFrameIndex(int FI) { VarArgsFrameIndex = FI; }

  int getWinEHLocalAddressFI() const { return WinEHLocalAddressFI; }
  void setWinEHLocalAddressFI(int FI) { WinEHLocalAddressFI = FI; }

  Register getSRetReturnReg() const { return SRetReturnReg; }
  void setSRetReturnReg(Register Reg) { SRetReturnReg = Reg; }

  bool getSRetInReg() const { return SRetInReg; }
  void setSRetInReg(bool V) { SRetInReg = V; }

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

  bool getHasControlSpecGRLoads() const { return HasControlSpecGRLoads; }
  void setHasControlSpecGRLoads(bool V) { HasControlSpecGRLoads = V; }

  bool getHasBodyUnatSpill() const { return HasBodyUnatSpill; }
  void setHasBodyUnatSpill(bool V) { HasBodyUnatSpill = V; }

  void markSpeculativeSpillFI(int FI) { SpeculativeSpillFIs.insert(FI); }
  bool isSpeculativeSpillFI(int FI) const {
    return SpeculativeSpillFIs.contains(FI);
  }
  const DenseSet<int> &getSpeculativeSpillFIs() const {
    return SpeculativeSpillFIs;
  }

  void setFuncletRSEInfo(const MachineBasicBlock *FuncletEntry,
                         const IA64ScopeRSEInfo &Info) {
    FuncletRSEInfo[FuncletEntry] = Info;
  }
  void mapBlockToScopeEntry(const MachineBasicBlock *MBB,
                            const MachineBasicBlock *ScopeEntry) {
    BlockToScopeEntry[MBB] = ScopeEntry;
  }

  IA64ScopeRSEInfo
  getScopeRSEInfo(const MachineBasicBlock *ScopeEntry) const {
    if (ScopeEntry) {
      if (auto It = FuncletRSEInfo.find(ScopeEntry);
          It != FuncletRSEInfo.end())
        return It->second;
    }
    IA64ScopeRSEInfo Parent;
    Parent.SavePfsReg = SavePfsReg;
    Parent.SaveRpReg = SaveRpReg;
    Parent.SaveGpReg = SaveGpReg;
    Parent.SaveSpReg = SaveSpReg;
    Parent.SaveUnatReg = SaveUnatReg;
    Parent.SavePriUnatReg = SavePriUnatReg;
    Parent.SavePrReg = SavePrReg;
    Parent.SaveLcReg = SaveLcReg;
    Parent.ScratchBRReg = ScratchBRReg;
    Parent.UsesAlloc = UsesAlloc;
    return Parent;
  }

  const MachineBasicBlock *
  getScopeEntryForMBB(const MachineBasicBlock &MBB) const {
    if (!FuncletRSEInfo.empty()) {
      if (auto BIt = BlockToScopeEntry.find(&MBB);
          BIt != BlockToScopeEntry.end())
        return BIt->second;
    }
    return nullptr;
  }

  void eraseBlockFromScopeMap(const MachineBasicBlock *MBB) {
    BlockToScopeEntry.erase(MBB);
  }

  IA64ScopeRSEInfo getScopeRSEInfoForMBB(const MachineBasicBlock &MBB) const {
    if (!FuncletRSEInfo.empty()) {
      if (auto BIt = BlockToScopeEntry.find(&MBB);
          BIt != BlockToScopeEntry.end()) {
        if (auto FIt = FuncletRSEInfo.find(BIt->second);
            FIt != FuncletRSEInfo.end())
          return FIt->second;
      }
    }
    return getScopeRSEInfo(nullptr);
  }

  MCRegister getSaveGpRegForMBB(const MachineBasicBlock &MBB) const {
    if (FuncletRSEInfo.empty())
      return SaveGpReg;
    if (auto BIt = BlockToScopeEntry.find(&MBB); BIt != BlockToScopeEntry.end())
      if (auto FIt = FuncletRSEInfo.find(BIt->second);
          FIt != FuncletRSEInfo.end())
        return FIt->second.SaveGpReg;
    return SaveGpReg;
  }

  MCRegister getScratchBRRegForMBB(const MachineBasicBlock &MBB) const {
    if (FuncletRSEInfo.empty())
      return ScratchBRReg;
    if (auto BIt = BlockToScopeEntry.find(&MBB); BIt != BlockToScopeEntry.end())
      if (auto FIt = FuncletRSEInfo.find(BIt->second);
          FIt != FuncletRSEInfo.end())
        return FIt->second.ScratchBRReg;
    return ScratchBRReg;
  }

  bool getNeedsPriUnatSave() const { return NeedsPriUnatSave; }
  void setNeedsPriUnatSave(bool V) { NeedsPriUnatSave = V; }

  bool getNeedsPrSave() const { return NeedsPrSave; }
  void setNeedsPrSave(bool V) { NeedsPrSave = V; }

  bool getNeedsLcSave() const { return NeedsLcSave; }
  void setNeedsLcSave(bool V) { NeedsLcSave = V; }

  bool getHasRotatingSWP() const { return HasRotatingSWP; }
  void setHasRotatingSWP(bool V) { HasRotatingSWP = V; }

  unsigned getRotatingGRs() const { return RotatingGRs; }
  void setRotatingGRs(unsigned N) {
    if (N > RotatingGRs)
      RotatingGRs = N;
  }

  bool getExpandedPseudos() const { return ExpandedPseudos; }
  void setExpandedPseudos(bool V) { ExpandedPseudos = V; }

  uint64_t getFixedFrameSize() const { return FixedFrameSize; }
  void setFixedFrameSize(uint64_t Size) { FixedFrameSize = Size; }

  uint64_t getFuncletReservedCallFrameSize() const {
    return FuncletReservedCallFrameSize;
  }
  void setFuncletReservedCallFrameSize(uint64_t Size) {
    FuncletReservedCallFrameSize = Size;
  }

  bool getHasAddedFuncletCallFrame() const { return HasAddedFuncletCallFrame; }
  void setHasAddedFuncletCallFrame(bool V) { HasAddedFuncletCallFrame = V; }

  bool getHasComputedFuncletMBBs() const { return HasComputedFuncletMBBs; }
  void setHasComputedFuncletMBBs(bool V) { HasComputedFuncletMBBs = V; }

  void addFuncletMBB(const MachineBasicBlock *MBB) { FuncletMBBs.insert(MBB); }
  bool isFuncletMBB(const MachineBasicBlock *MBB) const {
    return FuncletMBBs.contains(MBB);
  }

  unsigned getWinStackProbeSize() const { return WinStackProbeSize; }
  void setWinStackProbeSize(unsigned Size) { WinStackProbeSize = Size; }

  SmallVectorImpl<ForwardedRegister> &getForwardedMustTailRegParms() {
    return ForwardedMustTailRegParms;
  }
  ArrayRef<ForwardedRegister> getForwardedMustTailRegParms() const {
    return ForwardedMustTailRegParms;
  }
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64MACHINEFUNCTIONINFO_H
