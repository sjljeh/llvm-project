//====- AlphaMachineFuctionInfo.h - Alpha machine function info -*- C++ -*-===//
//
//                     The LLVM Compiler Infrastructure
//
// This file is distributed under the University of Illinois Open Source
// License. See LICENSE.TXT for details.
//
//===----------------------------------------------------------------------===//
//
// This file declares Alpha-specific per-machine-function information.
//
//===----------------------------------------------------------------------===//

#ifndef ALPHAMACHINEFUNCTIONINFO_H
#define ALPHAMACHINEFUNCTIONINFO_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/CallingConvLower.h"
#include "llvm/CodeGen/MachineFunction.h"
#include <climits>

namespace llvm {
class Function;
class TargetSubtargetInfo;

/// AlphaMachineFunctionInfo - This class is derived from MachineFunction
/// private Alpha target-specific information for each MachineFunction.
class AlphaMachineFunctionInfo : public MachineFunctionInfo {
  /// GlobalBaseReg - keeps track of the virtual register initialized for
  /// use as the global base register. This is used for PIC in some PIC
  /// relocation models.
  unsigned GlobalBaseReg;

  /// GlobalRetAddr = keeps track of the virtual register initialized for
  /// the return address value.
  unsigned GlobalRetAddr;

  /// VarArgsOffset - What is the offset to the first vaarg
  int VarArgsOffset;
  /// VarArgsBase - What is the base FrameIndex
  int VarArgsBase;

  /// A fixed object at the incoming $30, the Windows llvm.localaddress.
  int WinEHLocalAddressFI = INT_MAX;
  /// A fixed object at the current function/funclet's incoming $30 (FRAMEADDR).
  int WinEHFrameAddrFI = INT_MAX;
  /// A fixed object at the parent's unaligned incoming $30 (__jump_unwind).
  int WinEHLocalUnwindFI = INT_MAX;
  /// A fixed object at the current function/funclet's entry $30 (SPONENTRY).
  int WinEHSPOnEntryFI = INT_MAX;
  int64_t WinSaveAreaSize = 0;
  int64_t WinFuncletSaveAreaSize = 0;

  /// Virtual register holding the hidden sret pointer (returned in $0).
  Register SRetReturnReg;

  /// Parameter registers forwarded across a variadic musttail thunk.
  SmallVector<ForwardedRegister, 12> ForwardedMustTailRegParms;

public:
  AlphaMachineFunctionInfo() : GlobalBaseReg(0), GlobalRetAddr(0),
                               VarArgsOffset(0), VarArgsBase(0) {}

  explicit AlphaMachineFunctionInfo(MachineFunction &MF) : GlobalBaseReg(0),
                                                            GlobalRetAddr(0),
                                                            VarArgsOffset(0),
                                                            VarArgsBase(0) {}
  AlphaMachineFunctionInfo(const Function &F, const TargetSubtargetInfo *STI)
      : GlobalBaseReg(0), GlobalRetAddr(0), VarArgsOffset(0), VarArgsBase(0) {}

  unsigned getGlobalBaseReg() const { return GlobalBaseReg; }
  void setGlobalBaseReg(unsigned Reg) { GlobalBaseReg = Reg; }

  unsigned getGlobalRetAddr() const { return GlobalRetAddr; }
  void setGlobalRetAddr(unsigned Reg) { GlobalRetAddr = Reg; }

  int getVarArgsOffset() const { return VarArgsOffset; }
  void setVarArgsOffset(int Offset) { VarArgsOffset = Offset; }

  int getVarArgsBase() const { return VarArgsBase; }
  void setVarArgsBase(int Base) { VarArgsBase = Base; }

  /// The first step of a two-step Windows frame allocation, holding the
  /// callee-saved area (see AlphaFrameLowering::emitPrologue), or 0.
  int64_t getWinSaveAreaSize() const { return WinSaveAreaSize; }
  void setWinSaveAreaSize(int64_t Size) { WinSaveAreaSize = Size; }

  int64_t getWinFuncletSaveAreaSize() const { return WinFuncletSaveAreaSize; }
  void setWinFuncletSaveAreaSize(int64_t Size) {
    WinFuncletSaveAreaSize = Size;
  }

  SmallVectorImpl<ForwardedRegister> &getForwardedMustTailRegParms() {
    return ForwardedMustTailRegParms;
  }
  const SmallVectorImpl<ForwardedRegister> &
  getForwardedMustTailRegParms() const {
    return ForwardedMustTailRegParms;
  }

  int getWinEHLocalAddressFI() const { return WinEHLocalAddressFI; }
  void setWinEHLocalAddressFI(int FI) { WinEHLocalAddressFI = FI; }

  int getWinEHFrameAddrFI() const { return WinEHFrameAddrFI; }
  void setWinEHFrameAddrFI(int FI) { WinEHFrameAddrFI = FI; }

  int getWinEHLocalUnwindFI() const { return WinEHLocalUnwindFI; }
  void setWinEHLocalUnwindFI(int FI) { WinEHLocalUnwindFI = FI; }

  int getWinEHSPOnEntryFI() const { return WinEHSPOnEntryFI; }
  void setWinEHSPOnEntryFI(int FI) { WinEHSPOnEntryFI = FI; }

  Register getSRetReturnReg() const { return SRetReturnReg; }
  void setSRetReturnReg(Register Reg) { SRetReturnReg = Reg; }
};

} // End llvm namespace

#endif
