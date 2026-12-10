//===- MCWin64EH.h - Machine Code Win64 EH support --------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file contains declarations to support the Win64 Exception Handling
// scheme in MC.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_MC_MCWIN64EH_H
#define LLVM_MC_MCWIN64EH_H

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/MC/MCWinEH.h"
#include "llvm/Support/NTRISCWinEH.h"
#include "llvm/Support/Win64EH.h"

namespace llvm {
class MCStreamer;
class MCSymbol;
class Triple;

namespace Win64EH {
struct Instruction {
  static WinEH::Instruction PushNonVol(MCSymbol *L, unsigned Reg) {
    return WinEH::Instruction(Win64EH::UOP_PushNonVol, L, Reg, -1);
  }
  static WinEH::Instruction Push2(MCSymbol *L, unsigned Reg1, unsigned Reg2) {
    return WinEH::Instruction(Win64EH::UOP_Push2, L, Reg1, Reg2, -1);
  }
  static WinEH::Instruction Alloc(MCSymbol *L, unsigned Size) {
    return WinEH::Instruction(Size > 128 ? UOP_AllocLarge : UOP_AllocSmall, L,
                              -1, Size);
  }
  static WinEH::Instruction PushMachFrame(MCSymbol *L, bool Code) {
    return WinEH::Instruction(UOP_PushMachFrame, L, -1, Code ? 1 : 0);
  }
  static WinEH::Instruction SaveNonVol(MCSymbol *L, unsigned Reg,
                                       unsigned Offset) {
    return WinEH::Instruction(Offset > 512 * 1024 - 8 ? UOP_SaveNonVolBig
                                                      : UOP_SaveNonVol,
                              L, Reg, Offset);
  }
  static WinEH::Instruction SaveXMM(MCSymbol *L, unsigned Reg,
                                    unsigned Offset) {
    return WinEH::Instruction(Offset > 1024 * 1024 - 16 ? UOP_SaveXMM128Big
                                                        : UOP_SaveXMM128,
                              L, Reg, Offset);
  }
  static WinEH::Instruction SetFPReg(MCSymbol *L, unsigned Reg, unsigned Off) {
    return WinEH::Instruction(UOP_SetFPReg, L, Reg, Off);
  }
};

class LLVM_ABI UnwindEmitter : public WinEH::UnwindEmitter {
public:
  void Emit(MCStreamer &Streamer) const override;
  void EmitUnwindInfo(MCStreamer &Streamer, WinEH::FrameInfo *FI,
                      bool HandlerData) const override;
};

/// Emit the five-field runtime-function records used by historical Windows
/// MIPS, PowerPC, and Alpha targets. This is not the RISC-V unwind format.
class LLVM_ABI RISCUnwindEmitter : public WinEH::UnwindEmitter {
  bool Is64Bit = false;

public:
  explicit RISCUnwindEmitter(bool Is64Bit = false) : Is64Bit(Is64Bit) {}
  void Emit(MCStreamer &Streamer) const override;
  void EmitUnwindInfo(MCStreamer &Streamer, WinEH::FrameInfo *FI,
                      bool HandlerData) const override;
};

/// Emit NTUW records and 8-byte image-relative runtime-function entries for
/// Alpha, MIPS and PowerPC code built for MSVC 13.0 or later. Records are
/// written when the streamer finishes, after any language-specific data.
class LLVM_ABI NTUWUnwindEmitter : public WinEH::UnwindEmitter {
  mutable DenseMap<const WinEH::FrameInfo *, MCSymbol *> HandlerDataSymbols;
  /// Frames described by a packed .pdata word instead of a record, and
  /// frames that chained records name as their parent (never packed).
  mutable SmallPtrSet<const WinEH::FrameInfo *, 16> PackedFrames;
  mutable SmallPtrSet<const WinEH::FrameInfo *, 4> ChainParents;

  void emitRecord(MCStreamer &Streamer, WinEH::FrameInfo *Info) const;

public:
  void Emit(MCStreamer &Streamer) const override;
  void EmitUnwindInfo(MCStreamer &Streamer, WinEH::FrameInfo *FI,
                      bool HandlerData) const override;
  /// Defines the @unwind.00 symbol that marks an NTUW object.
  static void emitObjectMarker(MCStreamer &Streamer);
  /// The NTUW machine of a target, if NTUW defines one for its architecture.
  static std::optional<NTRISCWinEH::Machine> getMachine(const Triple &TT);
};

class LLVM_ABI ARMUnwindEmitter : public WinEH::UnwindEmitter {
public:
  void Emit(MCStreamer &Streamer) const override;
  void EmitUnwindInfo(MCStreamer &Streamer, WinEH::FrameInfo *FI,
                      bool HandlerData) const override;
};

class LLVM_ABI ARM64UnwindEmitter : public WinEH::UnwindEmitter {
public:
  void Emit(MCStreamer &Streamer) const override;
  void EmitUnwindInfo(MCStreamer &Streamer, WinEH::FrameInfo *FI,
                      bool HandlerData) const override;
};
/// Encode a single WinEH::Instruction as V3 WOD bytes.
/// Appends encoded bytes to Out.
LLVM_ABI void EncodeWOD(const WinEH::Instruction &Inst,
                        SmallVectorImpl<uint8_t> &Out);
} // namespace Win64EH
} // namespace llvm

#endif
