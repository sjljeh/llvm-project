//===-- WinException.h - Windows Exception Handling ----------*- C++ -*--===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file contains support for writing windows exception info into asm files.
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_CODEGEN_ASMPRINTER_WIN64EXCEPTION_H
#define LLVM_LIB_CODEGEN_ASMPRINTER_WIN64EXCEPTION_H

#include "EHStreamer.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include <optional>
#include <vector>

namespace llvm {
class FuncletPadInst;
class GlobalValue;
class MCExpr;
class MCSection;
struct WinEHFuncInfo;

class LLVM_LIBRARY_VISIBILITY WinException : public EHStreamer {
  /// Top-level state used to represent unwind to caller.
  static constexpr int NullState = -1;

  struct WinEHStateChange {
    /// EH label immediately after the last range in the previous state, or
    /// nullptr if the previous state was BaseState.
    const MCSymbol *PreviousEndLabel;

    /// EH label immediately before the first range in the new state, or nullptr
    /// if the new state is BaseState.
    const MCSymbol *NewStartLabel;

    /// New EH state starting at NewStartLabel (or BaseState when closing out).
    int NewState;
  };

  struct WinEHFuncletSlice {
    MachineFunction::const_iterator Begin;
    MachineFunction::const_iterator End;
    const FuncletPadInst *Owner = nullptr;
  };

  /// Per-function flag to indicate if personality info should be emitted.
  bool shouldEmitPersonality = false;

  /// Per-function flag to indicate if the LSDA should be emitted.
  bool shouldEmitLSDA = false;

  /// True once endFuncletImpl() has already emitted the inline LSDA inside
  /// .seh_handlerdata before .seh_endproc.
  bool EmittedInlineLSDA = false;

  /// Per-function flag to indicate if frame moves info should be emitted.
  bool shouldEmitMoves = false;

  /// Whether the current function or funclet has its own personality data.
  bool CurrentFuncletUsesPersonality = false;

  /// True if this is a 64-bit target and we should use image relative offsets.
  bool useImageRel32 = false;

  /// True if we are generating exception handling on Windows for ARM64.
  bool isAArch64 = false;

  /// True if we are generating exception handling on Windows for RISC-V64.
  bool isRISCV64 = false;

  /// Target-supplied /GS unwind handler metadata when the function's unwind
  /// handler validates the stack protector cookie (__GSHandlerCheck*).
  std::optional<TargetFrameLowering::WinGSHandlerInfo> GSHandlerInfo;

  /// True when explicit pseudos control this function's SEH range boundaries.
  bool HasExplicitWinCFIRanges = false;

  /// Pointer to the current funclet entry BB.
  const MachineBasicBlock *CurrentFuncletEntry = nullptr;

  /// The section of the last funclet start.
  MCSection *CurrentFuncletTextSection = nullptr;

  /// The list of symbols to add to the ehcont section
  std::vector<const MCSymbol *> EHContTargets;

  /// Synthesized leaf filter returning EXCEPTION_EXECUTE_HANDLER (1) for
  /// Windows NT targets whose __C_specific_handler calls HandlerAddress
  /// unconditionally without checking for literal 1.
  MCSymbol *CatchAllFilterSym = nullptr;

  void emitCSpecificHandlerTable(const MachineFunction *MF);

  /// Win64 /GS unwind handler support (target-agnostic; offsets come from
  /// TargetFrameLowering::getWinGSHandlerInfo).
  std::optional<TargetFrameLowering::WinGSHandlerInfo>
  getWin64GSHandlerInfo(const MachineFunction &MF);
  const MCSymbol *getWin64GSHandlerSymbol(StringRef Name);
  const MCSymbol *getWin64GSHandler(const Function &F);
  void emitWin64GSHandlerData();

  static const FuncletPadInst *getFuncletPad(const MachineBasicBlock &MBB);
  static MCSymbol *getMCSymbolForMBB(AsmPrinter *Asm,
                                     const MachineBasicBlock *MBB);
  static SmallVector<WinEHFuncletSlice, 4>
  collectWinEHFuncletSlices(const MachineFunction &MF);
  static SmallVector<WinEHStateChange, 8>
  buildWinEHStateChanges(const WinEHFuncInfo &EHInfo,
                         MachineFunction::const_iterator Begin,
                         MachineFunction::const_iterator End,
                         int BaseState = NullState);  void emitSEHActionsForRange(const WinEHFuncInfo &FuncInfo,
                              const MCSymbol *BeginLabel,
                              const MCSymbol *EndLabel, int State);

  /// Emit the EH table data for 32-bit and 64-bit functions using
  /// the __CxxFrameHandler3 personality.
  void emitCXXFrameHandler3Table(const MachineFunction *MF);

  /// Emit Windows NT MIPS __CxxFrameHandler tables (40-byte FuncInfo, 20-byte
  /// HandlerType, and per-catch-funclet FuncInfo records).
  void emitMIPSCXXFrameHandlerTable(const MachineFunction *MF,
                                    const MachineBasicBlock *CatchEntry,
                                    const MCSymbol *RangeEndSym);

  /// Emit Windows NT PowerPC __CxxFrameHandler tables (28-byte FuncInfo,
  /// 16-byte HandlerType, and shared parent FuncInfo for catch funclets).
  void emitPPCCXXFrameHandlerTable(const MachineFunction *MF);

  /// Emit Windows Alpha32 / Alpha64 _CxxFrameHandler tables (#pragma pack(4)
  /// with absolute VAs: 32/44-byte FuncInfo, 8/12-byte UnwindMapEntry,
  /// 16/20-byte TryBlockMapEntry without CatchHigh, and 16/24-byte HandlerType).
  void emitAlphaCXXFrameHandlerTable(const MachineFunction *MF);

  /// Emit compact C++ EH data for __CxxFrameHandler4.
  void emitCXXFrameHandler4Table(const MachineFunction *MF);
  bool
  funcletNeedsCXXFrameHandler4Personality(const MachineBasicBlock &MBB) const;

  MCSymbol *getCXXFuncInfoSymbol(const MachineBasicBlock &MBB) const;
  /// Emit the EH table data for _except_handler3 and _except_handler4
  /// personality functions. These are only used on 32-bit and do not use CFI
  /// tables.
  void emitExceptHandlerTable(const MachineFunction *MF);

  void emitCLRExceptionTable(const MachineFunction *MF);

  void computeIP2StateTable(
      const MachineFunction *MF, const WinEHFuncInfo &FuncInfo,
      SmallVectorImpl<std::pair<const MCExpr *, int>> &IPToStateTable);

  /// Emits the label used with llvm.eh.recoverfp, which is used by
  /// outlined funclets.
  void emitEHRegistrationOffsetLabel(const WinEHFuncInfo &FuncInfo,
                                     StringRef FLinkageName);

  const MCExpr *create32bitRef(const MCSymbol *Value);
  const MCExpr *create32bitRef(const GlobalValue *GV);
  const MCExpr *getLabel(const MCSymbol *Label);
  const MCExpr *getOffset(const MCSymbol *OffsetOf, const MCSymbol *OffsetFrom);
  const MCExpr *getOffsetPlusOne(const MCSymbol *OffsetOf,
                                 const MCSymbol *OffsetFrom);

  /// Gets the offset that we should use in a table for a stack object with the
  /// given index. For targets using CFI (Win64, etc), this is relative to the
  /// established SP at the end of the prologue. For targets without CFI (Win32
  /// only), it is relative to the frame pointer.
  int getFrameIndexOffset(int FrameIndex, const WinEHFuncInfo &FuncInfo);

  void endFuncletImpl();
public:
  //===--------------------------------------------------------------------===//
  // Main entry points.
  //
  WinException(AsmPrinter *A);
  ~WinException() override;

  /// Emit all exception information that should come after the content.
  void endModule() override;

  /// Gather pre-function exception information.  Assumes being emitted
  /// immediately after the function entry point.
  void beginFunction(const MachineFunction *MF) override;

  void markFunctionEnd() override;

  /// Gather and emit post-function exception information.
  void endFunction(const MachineFunction *) override;

  /// Emit target-specific EH funclet machinery.
  void beginFunclet(const MachineBasicBlock &MBB, MCSymbol *Sym) override;
  void endFunclet() override;
};
}

#endif

