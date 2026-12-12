//===-- IA64RecoveryEmitter.h - IA-64 Cold Recovery Stub Emitter -*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Linear O(K) emitter for Intel Itanium (IA-64) control-speculation (chk.s)
// out-of-line cold recovery stubs in `.text$zy` (Windows PE/COFF) and
// `.text.cold` (ELF64), annotated with SCRA §11.4 zero-length cloned-prologue
// unwind records (`R1: prologue(rlen=0)`).
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_IA64RECOVERYEMITTER_H
#define LLVM_LIB_TARGET_IA64_IA64RECOVERYEMITTER_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCRegister.h"
#include <cstdint>

namespace llvm {

class IA64TargetStreamer;
class MachineBasicBlock;
class MachineFunction;
class MachineInstr;
class MCContext;
class MCStreamer;
class MCSubtargetInfo;
class MCSymbol;

class IA64RecoveryEmitter {
public:
  struct TailBundle {
    uint8_t Template = 0x09;
    SmallVector<MCInst, 3> Slots;
    SmallVector<uint8_t, 3> Units; // IA64::UnitKind (UnitNone for NOP slots)
    bool EndsWithUncondBranch = false;
  };

  struct RecoveryStub {
    MCSymbol *RecSym = nullptr;
    MCSymbol *ResSym = nullptr;
    const MachineBasicBlock *ScopeEntry = nullptr;
    MCRegister DstReg;
    MCRegister BaseReg;
    unsigned OrigLoadOpc = 0;
    bool HasReplayAlu = false;
    bool ReplayAluBeforeLoad = false;
    uint8_t ReplayAluUnit = 0; // IA64::UnitKind
    MCInst ReplayAluInst;
    SmallVector<TailBundle, 2> TailBundles;
  };

private:
  SmallVector<RecoveryStub, 8> Stubs;

public:
  void clear() { Stubs.clear(); }
  bool empty() const { return Stubs.empty(); }

  static bool isChkSPseudoOpc(unsigned Opc);

  /// Lower a PSEUDO_CHK_S_{M,I,FR,GR} MachineInstr into its architectural
  /// CHK_S_{M,I,FP} MCInst, queue a cold recovery stub, and return its index.
  /// When \p CustomResSym is non-null, the recovery stub branches back to
  /// \p CustomResSym (used for front-loaded Resume-at-Bundle-0 cycles).
  unsigned lowerChkSPseudo(const MachineInstr &MI, MCContext &Ctx,
                           const MachineBasicBlock *ScopeEntry, MCInst &OutMI,
                           MCSymbol *CustomResSym = nullptr);

  /// Return the resume label to emit immediately after the cycle containing
  /// recovery stub \p StubIdx.
  MCSymbol *getResumeSym(unsigned StubIdx) const {
    return Stubs[StubIdx].ResSym;
  }

  /// Append a post-chk.s tail bundle to replay on recovery for \p StubIdx.
  void addTailBundle(unsigned StubIdx, TailBundle &&TB) {
    Stubs[StubIdx].TailBundles.push_back(std::move(TB));
  }

  /// Ensure the last recorded tail bundle for \p StubIdx ends with a stop bit.
  void ensureLastTailHasStop(unsigned StubIdx) {
    if (!Stubs[StubIdx].TailBundles.empty())
      Stubs[StubIdx].TailBundles.back().Template |= 1U;
  }

  /// Emit all queued cold recovery stubs for \p MF into `.text$zy` (COFF) or
  /// `.text.cold` (ELF) with SCRA §11.4 cloned-prologue unwind descriptors.
  void emitRecoveryStubs(const MachineFunction &MF, MCContext &Ctx,
                         const MCSubtargetInfo &STI, MCStreamer &OutStreamer,
                         IA64TargetStreamer &TS) const;
};

} // end namespace llvm

#endif // LLVM_LIB_TARGET_IA64_IA64RECOVERYEMITTER_H
