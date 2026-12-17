//===-- RISCVTargetStreamer.h - RISC-V Target Streamer ---------*- C++ -*--===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_RISCV_MCTARGETDESC_RISCVTARGETSTREAMER_H
#define LLVM_LIB_TARGET_RISCV_MCTARGETDESC_RISCVTARGETSTREAMER_H

#include "RISCV.h"
#include "RISCVMCOptions.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSubtargetInfo.h"

namespace llvm {

class formatted_raw_ostream;

enum class RISCVOptionArchArgType {
  Full,
  Plus,
  Minus,
};

struct RISCVOptionArchArg {
  RISCVOptionArchArgType Type;
  std::string Value;

  RISCVOptionArchArg(RISCVOptionArchArgType Type, std::string Value)
      : Type(Type), Value(Value) {}
};

class RISCVTargetStreamer : public MCTargetStreamer {
  const RISCVMCOptions &CLOpts;
  RISCVABI::ABI TargetABI = RISCVABI::ABI::Unknown;
  bool HasRVC = false;
  bool HasTSO = false;

public:
  RISCVTargetStreamer(MCStreamer &S);
  void finish() override;
  virtual void reset();

  virtual void emitDirectiveOptionArch(ArrayRef<RISCVOptionArchArg> Args);
  virtual void emitDirectiveOptionExact();
  virtual void emitDirectiveOptionNoExact();
  virtual void emitDirectiveOptionPIC();
  virtual void emitDirectiveOptionNoPIC();
  virtual void emitDirectiveOptionPop();
  virtual void emitDirectiveOptionPush();
  virtual void emitDirectiveOptionRelax();
  virtual void emitDirectiveOptionNoRelax();
  virtual void emitDirectiveOptionRVC();
  virtual void emitDirectiveOptionNoRVC();
  virtual void setArchString(StringRef Arch) {}
  virtual void emitDirectiveVariantCC(MCSymbol &Symbol);
  virtual void emitAttribute(unsigned Attribute, unsigned Value);
  virtual void finishAttributeSection();
  virtual void emitTextAttribute(unsigned Attribute, StringRef String);
  virtual void emitIntTextAttribute(unsigned Attribute, unsigned IntValue,
                                    StringRef StringValue);

  void emitTargetAttributes(const MCSubtargetInfo &STI, bool EmitStackAlign);
  void setTargetABI(RISCVABI::ABI ABI);
  RISCVABI::ABI getTargetABI() const { return TargetABI; }
  bool hasTargetABI() const { return TargetABI != RISCVABI::ABI::Unknown; }
  virtual void setFlagsFromFeatures(const MCSubtargetInfo &STI);
  bool hasRVC() const { return HasRVC; }
  bool hasTSO() const { return HasTSO; }

  // Windows RISC-V 64-bit SEH unwind directives.
  virtual void emitRISCVWinCFIAllocStackC(unsigned Size) {}
  virtual void emitRISCVWinCFIAllocStack(unsigned Size) {}
  virtual void emitRISCVWinCFIAllocStackW(unsigned Size) {}
  virtual void emitRISCVWinCFIAllocStackL(unsigned Size) {}
  virtual void emitRISCVWinCFIAllocChkStk(unsigned Size) {}
  virtual void emitRISCVWinCFISaveRegC(unsigned RegIdx, unsigned Offset) {}
  virtual void emitRISCVWinCFISaveReg(unsigned RegIdx, unsigned Offset) {}
  virtual void emitRISCVWinCFISaveFRegC(unsigned FRegIdx, unsigned Offset) {}
  virtual void emitRISCVWinCFISaveFReg(unsigned FRegIdx, unsigned Offset) {}
  virtual void emitRISCVWinCFISaveRegFar(unsigned RegIdx, unsigned Offset,
                                         bool IsFP, bool IsWide) {}
  virtual void emitRISCVWinCFISaveNextC() {}
  virtual void emitRISCVWinCFISaveNext() {}
  virtual void emitRISCVWinCFISetFPC() {}
  virtual void emitRISCVWinCFISetFP() {}
  virtual void emitRISCVWinCFIAddFP(unsigned Offset, bool IsWide) {}
  virtual void emitRISCVWinCFISSPushRAC() {}
  virtual void emitRISCVWinCFISSPushRA() {}
  virtual void emitRISCVWinCFILpad() {}
  virtual void emitRISCVWinCFIAllocV(unsigned Count) {}
  virtual void emitRISCVWinCFISaveVReg(unsigned VReg, unsigned LMULLog2,
                                       unsigned VLenBOffset) {}
  virtual void emitRISCVWinCFITrapFrame() {}
  virtual void emitRISCVWinCFIMachineFrame() {}
  virtual void emitRISCVWinCFIContext() {}
  virtual void emitRISCVWinCFINopC() {}
  virtual void emitRISCVWinCFINop() {}
  virtual void emitRISCVWinCFIPrologEnd() {}
  virtual void emitRISCVWinCFIEndChain(const MCSymbol *ParentSym) {}
  virtual void emitRISCVWinCFIClearUnwoundToCall() {}
  virtual void emitRISCVWinCFIEpilogStart() {}
  virtual void emitRISCVWinCFIEpilogEnd() {}
  virtual void emitRISCVWinCFIEpilogEndRetC() {}
  virtual void emitRISCVWinCFIEpilogEndRet() {}
};

// This part is for ascii assembly output
class RISCVTargetAsmStreamer : public RISCVTargetStreamer {
  formatted_raw_ostream &OS;

  void finishAttributeSection() override;
  void emitAttribute(unsigned Attribute, unsigned Value) override;
  void emitTextAttribute(unsigned Attribute, StringRef String) override;
  void emitIntTextAttribute(unsigned Attribute, unsigned IntValue,
                            StringRef StringValue) override;

public:
  RISCVTargetAsmStreamer(MCStreamer &S, formatted_raw_ostream &OS);

  void emitDirectiveOptionArch(ArrayRef<RISCVOptionArchArg> Args) override;
  void emitDirectiveOptionExact() override;
  void emitDirectiveOptionNoExact() override;
  void emitDirectiveOptionPIC() override;
  void emitDirectiveOptionNoPIC() override;
  void emitDirectiveOptionPop() override;
  void emitDirectiveOptionPush() override;
  void emitDirectiveOptionRelax() override;
  void emitDirectiveOptionNoRelax() override;
  void emitDirectiveOptionRVC() override;
  void emitDirectiveOptionNoRVC() override;
  void emitDirectiveVariantCC(MCSymbol &Symbol) override;

  void emitRISCVWinCFIAllocStackC(unsigned Size) override;
  void emitRISCVWinCFIAllocStack(unsigned Size) override;
  void emitRISCVWinCFIAllocStackW(unsigned Size) override;
  void emitRISCVWinCFIAllocStackL(unsigned Size) override;
  void emitRISCVWinCFIAllocChkStk(unsigned Size) override;
  void emitRISCVWinCFISaveRegC(unsigned RegIdx, unsigned Offset) override;
  void emitRISCVWinCFISaveReg(unsigned RegIdx, unsigned Offset) override;
  void emitRISCVWinCFISaveFRegC(unsigned FRegIdx, unsigned Offset) override;
  void emitRISCVWinCFISaveFReg(unsigned FRegIdx, unsigned Offset) override;
  void emitRISCVWinCFISaveRegFar(unsigned RegIdx, unsigned Offset, bool IsFP,
                                 bool IsWide) override;
  void emitRISCVWinCFISaveNextC() override;
  void emitRISCVWinCFISaveNext() override;
  void emitRISCVWinCFISetFPC() override;
  void emitRISCVWinCFISetFP() override;
  void emitRISCVWinCFIAddFP(unsigned Offset, bool IsWide) override;
  void emitRISCVWinCFISSPushRAC() override;
  void emitRISCVWinCFISSPushRA() override;
  void emitRISCVWinCFILpad() override;
  void emitRISCVWinCFIAllocV(unsigned Count) override;
  void emitRISCVWinCFISaveVReg(unsigned VReg, unsigned LMULLog2,
                               unsigned VLenBOffset) override;
  void emitRISCVWinCFITrapFrame() override;
  void emitRISCVWinCFIMachineFrame() override;
  void emitRISCVWinCFIContext() override;
  void emitRISCVWinCFINopC() override;
  void emitRISCVWinCFINop() override;
  void emitRISCVWinCFIPrologEnd() override;
  void emitRISCVWinCFIEndChain(const MCSymbol *ParentSym) override;
  void emitRISCVWinCFIClearUnwoundToCall() override;
  void emitRISCVWinCFIEpilogStart() override;
  void emitRISCVWinCFIEpilogEnd() override;
  void emitRISCVWinCFIEpilogEndRetC() override;
  void emitRISCVWinCFIEpilogEndRet() override;
};

class RISCVTargetWinCOFFStreamer : public RISCVTargetStreamer {
  void emitWinUnwindCode(unsigned UnwindCode, int Reg, unsigned Offset,
                         unsigned Reg2 = 0, const MCSymbol *Label = nullptr);

public:
  RISCVTargetWinCOFFStreamer(MCStreamer &S) : RISCVTargetStreamer(S) {}

  void emitRISCVWinCFIAllocStackC(unsigned Size) override;
  void emitRISCVWinCFIAllocStack(unsigned Size) override;
  void emitRISCVWinCFIAllocStackW(unsigned Size) override;
  void emitRISCVWinCFIAllocStackL(unsigned Size) override;
  void emitRISCVWinCFIAllocChkStk(unsigned Size) override;
  void emitRISCVWinCFISaveRegC(unsigned RegIdx, unsigned Offset) override;
  void emitRISCVWinCFISaveReg(unsigned RegIdx, unsigned Offset) override;
  void emitRISCVWinCFISaveFRegC(unsigned FRegIdx, unsigned Offset) override;
  void emitRISCVWinCFISaveFReg(unsigned FRegIdx, unsigned Offset) override;
  void emitRISCVWinCFISaveRegFar(unsigned RegIdx, unsigned Offset, bool IsFP,
                                 bool IsWide) override;
  void emitRISCVWinCFISaveNextC() override;
  void emitRISCVWinCFISaveNext() override;
  void emitRISCVWinCFISetFPC() override;
  void emitRISCVWinCFISetFP() override;
  void emitRISCVWinCFIAddFP(unsigned Offset, bool IsWide) override;
  void emitRISCVWinCFISSPushRAC() override;
  void emitRISCVWinCFISSPushRA() override;
  void emitRISCVWinCFILpad() override;
  void emitRISCVWinCFIAllocV(unsigned Count) override;
  void emitRISCVWinCFISaveVReg(unsigned VReg, unsigned LMULLog2,
                               unsigned VLenBOffset) override;
  void emitRISCVWinCFITrapFrame() override;
  void emitRISCVWinCFIMachineFrame() override;
  void emitRISCVWinCFIContext() override;
  void emitRISCVWinCFINopC() override;
  void emitRISCVWinCFINop() override;
  void emitRISCVWinCFIPrologEnd() override;
  void emitRISCVWinCFIEndChain(const MCSymbol *ParentSym) override;
  void emitRISCVWinCFIClearUnwoundToCall() override;
  void emitRISCVWinCFIEpilogStart() override;
  void emitRISCVWinCFIEpilogEnd() override;
  void emitRISCVWinCFIEpilogEndRetC() override;
  void emitRISCVWinCFIEpilogEndRet() override;
};

}
#endif
