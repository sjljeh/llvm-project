//===- MipsNTUWRuleTracker.cpp - MIPS NTUW instruction semantics ----------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Describes the MIPS instructions that Windows prologues and epilogues use to
// the target-independent NTUW rule tracker.
//
//===----------------------------------------------------------------------===//

#include "MCTargetDesc/MipsMCTargetDesc.h"
#include "Mips.h"
#include "MipsRegisterInfo.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/NTUWRuleTracker.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrDesc.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Target/TargetMachine.h"

using namespace llvm;

namespace {

class MipsNTUWRuleTracker final : public NTUWRuleTracker {
  const MCRegisterInfo &MRI;
  const MachineInstr *CurMI = nullptr;
  const MachineBasicBlock *CurMBB = nullptr;

  // On MIPS I (without sdc1/ldc1), an AFGR64 register is spilled and restored
  // as two 4-byte swc1/lwc1 halves. Track the first half seen for each even
  // FPR pair so the matching second half synthesizes an 8-byte save/load.
  struct PendingFPHalf {
    uint8_t BaseReg = 0;
    int64_t Offset = 0;
    bool IsOdd = false;
  };
  std::optional<PendingFPHalf> PendingStoreHalf[16];
  std::optional<PendingFPHalf> PendingLoadHalf[16];
  std::optional<int64_t> CompletedFPPairOffset;

  void clearPendingFPHalves() {
    for (unsigned I = 0; I != 16; ++I) {
      PendingStoreHalf[I].reset();
      PendingLoadHalf[I].reset();
    }
    CompletedFPPairOffset.reset();
  }

public:
  explicit MipsNTUWRuleTracker(AsmPrinter &AP)
      : NTUWRuleTracker(AP, NTRISCWinEH::Machine::MIPS, /*FramePointer=*/30),
        MRI(AP.TM.getMCRegisterInfo()) {}

  void beginFunction(const MachineFunction *MF) override {
    CurMI = nullptr;
    CurMBB = nullptr;
    clearPendingFPHalves();
    NTUWRuleTracker::beginFunction(MF);
  }

  void endFunclet() override {
    CurMI = nullptr;
    CurMBB = nullptr;
    clearPendingFPHalves();
    NTUWRuleTracker::endFunclet();
  }

  void beginInstruction(const MachineInstr *MI) override {
    CurMI = MI;
    if (MI && MI->getParent() != CurMBB) {
      CurMBB = MI->getParent();
      clearPendingFPHalves();
    }
    NTUWRuleTracker::beginInstruction(MI);
  }

  void endInstruction() override {
    NTUWRuleTracker::endInstruction();
    CurMI = nullptr;
  }

  void observeInstruction(const MCInst &Inst,
                          const MCSubtargetInfo &STI) override {
    CompletedFPPairOffset.reset();
    unsigned Opc = Inst.getOpcode();
    std::optional<unsigned> HalfPairIdx;

    if ((Opc == Mips::SWC1 || Opc == Mips::LWC1) &&
        Inst.getNumOperands() >= 3 && Inst.getOperand(0).isReg() &&
        Inst.getOperand(1).isReg() && Inst.getOperand(2).isImm()) {
      unsigned FPReg = Inst.getOperand(0).getReg();
      unsigned BaseMCReg = Inst.getOperand(1).getReg();
      if (Mips::FGR32RegClass.contains(FPReg) &&
          Mips::GPR32RegClass.contains(BaseMCReg)) {
        unsigned RawFP = MRI.getEncodingValue(FPReg);
        unsigned PairIdx = RawFP >> 1;
        bool IsOdd = (RawFP & 1u) != 0;
        uint8_t BaseNum = uint8_t(MRI.getEncodingValue(BaseMCReg));
        int64_t Off = SignExtend64<16>(Inst.getOperand(2).getImm());
        bool IsLE = AP.TM.getTargetTriple().isLittleEndian();
        auto &Table = (Opc == Mips::SWC1) ? PendingStoreHalf : PendingLoadHalf;

        if (PairIdx < 16 && Table[PairIdx] &&
            Table[PairIdx]->BaseReg == BaseNum &&
            Table[PairIdx]->IsOdd != IsOdd) {
          int64_t PrevOff = Table[PairIdx]->Offset;
          bool Adjacent =
              IsLE ? (IsOdd ? PrevOff + 4 == Off : Off + 4 == PrevOff)
                   : (IsOdd ? Off + 4 == PrevOff : PrevOff + 4 == Off);
          if (Adjacent) {
            CompletedFPPairOffset = std::min(PrevOff, Off);
            Table[PairIdx].reset();
            HalfPairIdx = PairIdx;
          }
        }
        if (PairIdx < 16 && !CompletedFPPairOffset) {
          Table[PairIdx] = PendingFPHalf{BaseNum, Off, IsOdd};
          HalfPairIdx = PairIdx;
        }
      }
    }

    NTUWRuleTracker::observeInstruction(Inst, STI);
    CompletedFPPairOffset.reset();

    const MCInstrDesc &Desc = AP.TM.getMCInstrInfo()->get(Opc);
    if (Desc.isCall() || Desc.isBranch() || Desc.isIndirectBranch() ||
        Desc.isReturn()) {
      clearPendingFPHalves();
      return;
    }
    auto InvalidateReg = [&](unsigned Reg) {
      if (Mips::GPR32RegClass.contains(Reg)) {
        uint8_t Num = uint8_t(MRI.getEncodingValue(Reg));
        if (Num == 0)
          return;
        for (unsigned I = 0; I != 16; ++I) {
          if (PendingStoreHalf[I] && PendingStoreHalf[I]->BaseReg == Num)
            PendingStoreHalf[I].reset();
          if (PendingLoadHalf[I] && PendingLoadHalf[I]->BaseReg == Num)
            PendingLoadHalf[I].reset();
        }
      } else if (Mips::FGR32RegClass.contains(Reg) ||
                 Mips::AFGR64RegClass.contains(Reg) ||
                 Mips::FGR64RegClass.contains(Reg)) {
        unsigned PairIdx = MRI.getEncodingValue(Reg) >> 1;
        if (PairIdx < 16) {
          PendingStoreHalf[PairIdx].reset();
          if (!(Opc == Mips::LWC1 && HalfPairIdx && *HalfPairIdx == PairIdx))
            PendingLoadHalf[PairIdx].reset();
        }
      }
    };
    for (unsigned I = 0, E = Desc.getNumDefs();
         I != E && I < Inst.getNumOperands(); ++I)
      if (Inst.getOperand(I).isReg())
        InvalidateReg(Inst.getOperand(I).getReg());
    for (MCPhysReg Def : Desc.implicit_defs())
      InvalidateReg(Def);
    if (Desc.mayStore()) {
      for (unsigned I = 0; I != 16; ++I)
        PendingLoadHalf[I].reset();
    }
  }

  std::optional<Reg> mapRegister(unsigned R) const override {
    if (Mips::GPR32RegClass.contains(R))
      return Reg{RegClass::GPR, uint8_t(MRI.getEncodingValue(R))};
    // With FR=1 (-mfp64), each 64-bit FPR has its own register number.
    if (Mips::FGR64RegClass.contains(R))
      return Reg{RegClass::FPR, uint8_t(MRI.getEncodingValue(R))};
    // With FR=0, a double occupies an even/odd pair named by the even half.
    if (Mips::FGR32RegClass.contains(R) || Mips::AFGR64RegClass.contains(R))
      return Reg{RegClass::FPR, uint8_t(MRI.getEncodingValue(R) & ~1u)};
    return std::nullopt;
  }

  bool decode(const MCInst &I, Decoded &D) const override {
    auto R = [&](unsigned N) -> std::optional<Reg> {
      if (N >= I.getNumOperands() || !I.getOperand(N).isReg())
        return std::nullopt;
      return mapRegister(I.getOperand(N).getReg());
    };
    auto Imm = [&](unsigned N) -> std::optional<int64_t> {
      if (N >= I.getNumOperands() || !I.getOperand(N).isImm())
        return std::nullopt;
      return I.getOperand(N).getImm();
    };
    auto Add = [&](Effect::Kind K, std::optional<Reg> Dst,
                   std::optional<Reg> Src, std::optional<Reg> Src2,
                   int64_t Value, uint8_t Size = 0) {
      Effect E;
      E.K = K;
      E.Dst = *Dst;
      if (Src)
        E.Src = *Src;
      if (Src2)
        E.Src2 = *Src2;
      E.Imm = Value;
      E.Size = Size;
      D.Effects.push_back(E);
    };

    switch (I.getOpcode()) {
    case Mips::ADDiu: {
      auto Dst = R(0), Src = R(1);
      auto Value = Imm(2);
      if (!Dst || !Src)
        return false;
      if (Value)
        Add(Effect::AddImm, Dst, Src, std::nullopt, SignExtend64<16>(*Value));
      else
        Add(Effect::Clobber, Dst, std::nullopt, std::nullopt, 0);
      break;
    }
    case Mips::ORi: {
      auto Dst = R(0), Src = R(1);
      auto Value = Imm(2);
      if (!Dst || !Src)
        return false;
      if (Value)
        Add(Effect::OrImm, Dst, Src, std::nullopt, *Value & 0xffff);
      else
        Add(Effect::Clobber, Dst, std::nullopt, std::nullopt, 0);
      break;
    }
    case Mips::LUi: {
      auto Dst = R(0);
      auto Value = Imm(1);
      if (!Dst)
        return false;
      if (Value)
        Add(Effect::SetConst, Dst, std::nullopt, std::nullopt,
            SignExtend64<32>(uint64_t(*Value & 0xffff) << 16));
      else
        Add(Effect::Clobber, Dst, std::nullopt, std::nullopt, 0);
      break;
    }
    case Mips::SLL: {
      auto Dst = R(0), Src = R(1);
      auto Shamt = Imm(2);
      if (!Dst || !Src || !Shamt)
        return false;
      // `sll $zero, $zero, 0` is nop; writes to $zero are no-ops.
      if (Dst->Class == RegClass::GPR && Dst->Num == 0)
        break;
      if (*Shamt == 0)
        Add(Effect::Copy, Dst, Src, std::nullopt, 0);
      else if (*Shamt > 0 && *Shamt < 32)
        Add(Effect::ShlImm, Dst, Src, std::nullopt, *Shamt);
      else
        Add(Effect::Clobber, Dst, std::nullopt, std::nullopt, 0);
      break;
    }
    case Mips::ADDu:
    case Mips::SUBu: {
      auto Dst = R(0), A = R(1), B = R(2);
      if (!Dst || !A || !B)
        return false;
      Add(I.getOpcode() == Mips::ADDu ? Effect::AddReg : Effect::SubReg, Dst, A,
          B, 0);
      break;
    }
    case Mips::OR: {
      auto Dst = R(0), A = R(1), B = R(2);
      if (!Dst || !A || !B)
        return false;
      // move rd, rs is `or rd, rs, $zero`.
      if (B->Class == RegClass::GPR && B->Num == 0)
        Add(Effect::Copy, Dst, A, std::nullopt, 0);
      else if (A->Class == RegClass::GPR && A->Num == 0)
        Add(Effect::Copy, Dst, B, std::nullopt, 0);
      else if (*A == *B)
        Add(Effect::Copy, Dst, A, std::nullopt, 0);
      else
        Add(Effect::Clobber, Dst, std::nullopt, std::nullopt, 0);
      break;
    }
    case Mips::SW:
    case Mips::SDC1:
    case Mips::SDC164:
    case Mips::SWC1: {
      auto Src = R(0), Base = R(1);
      auto Offset = Imm(2);
      if (!Src || !Base)
        return false;
      // A store with a relocated offset is not a frame store.
      if (!Offset)
        break;
      Effect E;
      E.K = Effect::Store;
      E.Src = *Src;
      E.Src2 = *Base;
      if (I.getOpcode() == Mips::SWC1 && CompletedFPPairOffset) {
        E.Imm = *CompletedFPPairOffset;
        E.Size = 8;
      } else {
        E.Imm = SignExtend64<16>(*Offset);
        E.Size =
            (I.getOpcode() == Mips::SDC1 || I.getOpcode() == Mips::SDC164) ? 8
                                                                           : 4;
      }
      D.Effects.push_back(E);
      break;
    }
    case Mips::LW:
    case Mips::LDC1:
    case Mips::LDC164:
    case Mips::LWC1: {
      auto Dst = R(0), Base = R(1);
      auto Offset = Imm(2);
      if (!Dst || !Base)
        return false;
      if (!Offset) {
        Add(Effect::Clobber, Dst, std::nullopt, std::nullopt, 0);
      } else if (I.getOpcode() == Mips::LWC1 && CompletedFPPairOffset) {
        Add(Effect::Load, Dst, Base, std::nullopt, *CompletedFPPairOffset, 8);
      } else {
        uint8_t Size =
            (I.getOpcode() == Mips::LDC1 || I.getOpcode() == Mips::LDC164) ? 8
                                                                           : 4;
        Add(Effect::Load, Dst, Base, std::nullopt, SignExtend64<16>(*Offset),
            Size);
      }
      break;
    }
    case Mips::JR:
    case Mips::JR_HB: {
      // Distinguish returns and indirect tail calls (`PseudoReturn`,
      // `TAILCALLREG`, `CATCHRET`, `CLEANUPRET`) from intra-function jump
      // tables (`PseudoIndirectBranch`) using the originating MachineInstr.
      D.IsBranch = true;
      if (CurMI && !CurMI->isInlineAsm()) {
        D.LeavesFunction = CurMI->isReturn();
        D.IsCall = CurMI->isCall();
      } else {
        D.LeavesFunction = true;
      }
      break;
    }
    case Mips::J: {
      // Distinguish direct tail calls (including to private `.L*` functions)
      // from intra-function branches using the originating MachineInstr.
      D.IsBranch = true;
      if (CurMI && !CurMI->isInlineAsm()) {
        D.LeavesFunction = CurMI->isReturn();
        D.IsCall = CurMI->isCall();
      } else if (I.getNumOperands() && I.getOperand(0).isExpr()) {
        if (const auto *Ref =
                dyn_cast<MCSymbolRefExpr>(I.getOperand(0).getExpr()))
          D.LeavesFunction = !Ref->getSymbol().isTemporary();
      }
      break;
    }
    default:
      return false;
    }
    D.Known = true;
    return true;
  }
};

} // namespace

std::unique_ptr<AsmPrinterHandler>
llvm::createMipsNTUWRuleTracker(AsmPrinter &AP) {
  return std::make_unique<MipsNTUWRuleTracker>(AP);
}
