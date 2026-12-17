//===-- IA64RecoveryEmitter.cpp - IA-64 Cold Recovery Stub Emitter --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Implements IA64RecoveryEmitter: lowers PSEUDO_CHK_S_{M,I,FR,GR} instructions
// to hardware chk.s.m / chk.s.i / chk.s (FP) targeting out-of-line 16-byte
// `.mmb` recovery bundles in `.text$zy` (Windows PE/COFF) or `.text.cold`
// (ELF64), preserving COMDAT association and SCRA §11.4 unwind fidelity.
//
//===----------------------------------------------------------------------===//

#include "IA64RecoveryEmitter.h"
#include "IA64.h"
#include "IA64MachineFunctionInfo.h"
#include "MCTargetDesc/IA64BaseInfo.h"
#include "MCTargetDesc/IA64MCTargetDesc.h"
#include "MCTargetDesc/IA64TargetStreamer.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/TargetFrameLowering.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstBuilder.h"
#include "llvm/MC/MCSectionCOFF.h"
#include "llvm/MC/MCSectionELF.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/MC/MCSymbolELF.h"
#include "llvm/Support/Alignment.h"
#include "llvm/TargetParser/Triple.h"
#include <cassert>
#include <string>

using namespace llvm;

bool IA64RecoveryEmitter::isChkSPseudoOpc(unsigned Opc) {
  switch (Opc) {
  case IA64::PSEUDO_CHK_S_M:
  case IA64::PSEUDO_CHK_S_I:
  case IA64::PSEUDO_CHK_S_FR:
  case IA64::PSEUDO_CHK_S_GR:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_GR:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_M:
  case IA64::PSEUDO_CHK_S_CHAIN_IMM_I:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_GR:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_M:
  case IA64::PSEUDO_CHK_S_CHAIN_REG_I:
    return true;
  default:
    return false;
  }
}

static bool isChkSChainImmOpc(unsigned Opc) {
  return Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_GR ||
         Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_M ||
         Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_I;
}

static bool isChkSChainRegOpc(unsigned Opc) {
  return Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_GR ||
         Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_M ||
         Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_I;
}

static MCInst buildReplayAluImmMCInst(unsigned AluOpc, MCRegister DstReg,
                                      MCRegister SrcReg, int64_t Imm1,
                                      int64_t Imm2, uint8_t &OutUnit) {
  switch (AluOpc) {
  case IA64::ADDS:
  case IA64::ADDP4_IMM:
  case IA64::SUB_IMM:
  case IA64::AND_IMM:
  case IA64::ANDCM_IMM:
  case IA64::OR_IMM:
  case IA64::XOR_IMM:
    OutUnit = IA64::UnitA;
    return MCInstBuilder(AluOpc)
        .addReg(DstReg)
        .addImm(Imm1)
        .addReg(SrcReg)
        .addReg(IA64::P0);
  case IA64::EXTR:
  case IA64::EXTR_U:
  case IA64::DEP_Z:
    OutUnit = IA64::UnitI;
    return MCInstBuilder(AluOpc)
        .addReg(DstReg)
        .addReg(SrcReg)
        .addImm(Imm1)
        .addImm(Imm2)
        .addReg(IA64::P0);
  case IA64::MUX2:
    OutUnit = IA64::UnitI;
    return MCInstBuilder(AluOpc)
        .addReg(DstReg)
        .addReg(SrcReg)
        .addImm(Imm1)
        .addReg(IA64::P0);
  case IA64::ZXT1:
  case IA64::ZXT2:
  case IA64::ZXT4:
  case IA64::SXT1:
  case IA64::SXT2:
  case IA64::SXT4:
    OutUnit = IA64::UnitI;
    return MCInstBuilder(AluOpc).addReg(DstReg).addReg(SrcReg).addReg(IA64::P0);
  default:
    llvm_unreachable("Unsupported immediate ALU opcode in PSEUDO_CHK_S_CHAIN");
  }
}

static MCInst buildReplayAluRegMCInst(unsigned AluOpc, MCRegister DstReg,
                                      MCRegister SrcReg, MCRegister OtherReg,
                                      int64_t Imm1, int64_t RegPos,
                                      uint8_t &OutUnit) {
  MCRegister R2 = (RegPos == 0) ? SrcReg : OtherReg;
  MCRegister R3 = (RegPos == 0) ? OtherReg : SrcReg;
  switch (AluOpc) {
  case IA64::ADD:
  case IA64::SUB:
  case IA64::ADDP4:
  case IA64::AND:
  case IA64::ANDCM:
  case IA64::OR:
  case IA64::XOR:
    OutUnit = IA64::UnitA;
    return MCInstBuilder(AluOpc)
        .addReg(DstReg)
        .addReg(R2)
        .addReg(R3)
        .addReg(IA64::P0);
  case IA64::SHL:
  case IA64::SHR:
  case IA64::SHR_U:
  case IA64::MIX1_R:
  case IA64::MIX2_R:
  case IA64::MIX4_R:
  case IA64::PMPY2_R:
  case IA64::PMPY2_L:
    OutUnit = IA64::UnitI;
    return MCInstBuilder(AluOpc)
        .addReg(DstReg)
        .addReg(R2)
        .addReg(R3)
        .addReg(IA64::P0);
  case IA64::PMPYSHR2:
  case IA64::PMPYSHR2_U:
    OutUnit = IA64::UnitI;
    return MCInstBuilder(AluOpc)
        .addReg(DstReg)
        .addReg(R2)
        .addReg(R3)
        .addImm(Imm1)
        .addReg(IA64::P0);
  case IA64::SHLADD:
    OutUnit = IA64::UnitA;
    return MCInstBuilder(AluOpc)
        .addReg(DstReg)
        .addReg(R2)
        .addImm(Imm1)
        .addReg(R3)
        .addReg(IA64::P0);
  default:
    llvm_unreachable("Unsupported register ALU opcode in PSEUDO_CHK_S_CHAIN");
  }
}

static std::string formatCSRUnwindName(MCRegister Reg) {
  if (Reg >= IA64::R4 && Reg <= IA64::R7)
    return ("r" + Twine(Reg - IA64::R0)).str();
  if ((Reg >= IA64::F2 && Reg <= IA64::F5) ||
      (Reg >= IA64::F16 && Reg <= IA64::F31))
    return ("f" + Twine(Reg - IA64::F0)).str();
  if (Reg >= IA64::B1 && Reg <= IA64::B5)
    return ("b" + Twine(Reg - IA64::B0)).str();
  return {};
}

static void emitClonedPrologueUnwind(const MachineFunction &MF,
                                     const MachineBasicBlock *ScopeEntry,
                                     IA64TargetStreamer &TS) {
  const IA64MachineFunctionInfo &IA64MFI =
      *MF.getInfo<IA64MachineFunctionInfo>();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const bool IsFunclet = (ScopeEntry != nullptr);
  const bool HasFP = MF.getSubtarget().getFrameLowering()->hasFP(MF);
  const IA64ScopeRSEInfo RSE = IA64MFI.getScopeRSEInfo(ScopeEntry);

  // SCRA §11.4 zero-length cloned prologue (`R1: prologue(rlen=0)`): describes
  // the active frame state at slot t = 0 so stack unwinding through a faulting
  // recovery reload in `.text$zy` / `.text.cold` unwinds cleanly to the caller.
  TS.emitUnwindPrologue(0, -1);

  if (RSE.UsesAlloc && RSE.SavePfsReg.isValid())
    TS.emitUnwindSave("ar.pfs", RSE.SavePfsReg, 0);
  if (RSE.SaveRpReg.isValid())
    TS.emitUnwindSave("rp", RSE.SaveRpReg, 0);
  if (RSE.SaveUnatReg.isValid())
    TS.emitUnwindSave("ar.unat", RSE.SaveUnatReg, 0);
  if (RSE.SavePriUnatReg.isValid())
    TS.emitUnwindSave("@priunat", RSE.SavePriUnatReg, 0);
  if (RSE.SavePrReg.isValid())
    TS.emitUnwindSave("pr", RSE.SavePrReg, 0);
  if (RSE.SaveLcReg.isValid())
    TS.emitUnwindSave("ar.lc", RSE.SaveLcReg, 0);

  if (!IsFunclet && HasFP && RSE.SaveSpReg.isValid())
    TS.emitUnwindVframe(RSE.SaveSpReg, 0);
  else if (IA64MFI.getFixedFrameSize() > 0)
    TS.emitUnwindFframe(static_cast<int64_t>(IA64MFI.getFixedFrameSize()), 0);

  for (const CalleeSavedInfo &CS : MFI.getCalleeSavedInfo()) {
    if (CS.isSpilledToReg())
      continue;
    int64_t PspOff = MFI.getObjectOffset(CS.getFrameIdx());
    if (PspOff > 16 || ((16 - PspOff) & 3) != 0)
      continue;
    std::string RegName = formatCSRUnwindName(CS.getReg());
    if (!RegName.empty())
      TS.emitUnwindSavePsp(RegName, PspOff, 0);
  }
}

unsigned IA64RecoveryEmitter::lowerChkSPseudo(
    const MachineInstr &MI, MCContext &Ctx, const MachineBasicBlock *ScopeEntry,
    MCInst &OutMI, MCSymbol *CustomResSym) {
  unsigned Opc = MI.getOpcode();
  assert(isChkSPseudoOpc(Opc) && "Expected PSEUDO_CHK_S_* instruction");
  assert(MI.getNumOperands() >= 5 && "Malformed PSEUDO_CHK_S_* operands");

  const bool IsChainImm = isChkSChainImmOpc(Opc);
  const bool IsChainReg = isChkSChainRegOpc(Opc);

  MCRegister DstReg = MI.getOperand(0).getReg().asMCReg();
  MCRegister ValReg = MI.getOperand(1).getReg().asMCReg();
  MCRegister BaseReg = MI.getOperand(2).getReg().asMCReg();
  unsigned OrigLoadOpc = 0;
  MCRegister QPReg = IA64::P0;

  assert(DstReg == ValReg && "PSEUDO_CHK_S_* dst and val must be tied");
  assert(DstReg != BaseReg &&
         "PSEUDO_CHK_S_* destination must not clobber reload base register");
  (void)ValReg;

  RecoveryStub Stub;
  if (IsChainImm) {
    assert(MI.getNumOperands() >= 9 && "Malformed PSEUDO_CHK_S_CHAIN_IMM_*");
    OrigLoadOpc = static_cast<unsigned>(MI.getOperand(3).getImm());
    unsigned AluOpc = static_cast<unsigned>(MI.getOperand(4).getImm());
    int64_t Imm1 = MI.getOperand(5).getImm();
    int64_t Imm2 = MI.getOperand(6).getImm();
    bool AluFirst = MI.getOperand(7).getImm() != 0;
    QPReg = MI.getOperand(8).getReg().asMCReg();
    Stub.HasReplayAlu = true;
    Stub.ReplayAluBeforeLoad = AluFirst;
    MCRegister AluSrcReg = AluFirst ? BaseReg : DstReg;
    Stub.ReplayAluInst = buildReplayAluImmMCInst(AluOpc, DstReg, AluSrcReg,
                                                 Imm1, Imm2, Stub.ReplayAluUnit);
  } else if (IsChainReg) {
    assert(MI.getNumOperands() >= 10 && "Malformed PSEUDO_CHK_S_CHAIN_REG_*");
    MCRegister OtherReg = MI.getOperand(3).getReg().asMCReg();
    assert(DstReg != OtherReg &&
           "PSEUDO_CHK_S_CHAIN_REG_* destination must not clobber other reg");
    OrigLoadOpc = static_cast<unsigned>(MI.getOperand(4).getImm());
    unsigned AluOpc = static_cast<unsigned>(MI.getOperand(5).getImm());
    int64_t Imm1 = MI.getOperand(6).getImm();
    int64_t RegPos = MI.getOperand(7).getImm();
    bool AluFirst = MI.getOperand(8).getImm() != 0;
    QPReg = MI.getOperand(9).getReg().asMCReg();
    Stub.HasReplayAlu = true;
    Stub.ReplayAluBeforeLoad = AluFirst;
    MCRegister AluSrcReg = AluFirst ? BaseReg : DstReg;
    Stub.ReplayAluInst = buildReplayAluRegMCInst(
        AluOpc, DstReg, AluSrcReg, OtherReg, Imm1, RegPos, Stub.ReplayAluUnit);
  } else {
    OrigLoadOpc = static_cast<unsigned>(MI.getOperand(3).getImm());
    QPReg = MI.getOperand(4).getReg().asMCReg();
  }

  unsigned HwOpc = IA64::CHK_S_M;
  if (Opc == IA64::PSEUDO_CHK_S_I || Opc == IA64::PSEUDO_CHK_S_CHAIN_IMM_I ||
      Opc == IA64::PSEUDO_CHK_S_CHAIN_REG_I)
    HwOpc = IA64::CHK_S_I;
  else if (Opc == IA64::PSEUDO_CHK_S_FR)
    HwOpc = IA64::CHK_S_FP;

  MCSymbol *RecSym = Ctx.createTempSymbol("chk_rec");
  MCSymbol *ResSym =
      CustomResSym ? CustomResSym : Ctx.createTempSymbol("chk_res");

  OutMI.clear();
  OutMI.setOpcode(HwOpc);
  OutMI.addOperand(MCOperand::createReg(DstReg));
  OutMI.addOperand(MCOperand::createExpr(MCSymbolRefExpr::create(RecSym, Ctx)));
  OutMI.addOperand(MCOperand::createReg(QPReg));

  unsigned StubIdx = static_cast<unsigned>(Stubs.size());
  Stub.RecSym = RecSym;
  Stub.ResSym = ResSym;
  Stub.ScopeEntry = ScopeEntry;
  Stub.DstReg = DstReg;
  Stub.BaseReg = BaseReg;
  Stub.OrigLoadOpc = OrigLoadOpc;
  Stubs.push_back(std::move(Stub));
  return StubIdx;
}

void IA64RecoveryEmitter::emitRecoveryStubs(const MachineFunction &MF,
                                            MCContext &Ctx,
                                            const MCSubtargetInfo &STI,
                                            MCStreamer &OutStreamer,
                                            IA64TargetStreamer &TS) const {
  if (Stubs.empty())
    return;

  const Triple &TT = Ctx.getTargetTriple();
  MCSection *ColdSec = nullptr;
  if (TT.isOSBinFormatCOFF()) {
    MCSectionCOFF *COFFCold = Ctx.getCOFFSection(
        ".text$zy", COFF::IMAGE_SCN_CNT_CODE | COFF::IMAGE_SCN_MEM_EXECUTE |
                        COFF::IMAGE_SCN_MEM_READ);
    if (const auto *HotCOFF =
            static_cast<const MCSectionCOFF *>(MF.getSection())) {
      if (const MCSymbol *KeySym = HotCOFF->getCOMDATSymbol())
        COFFCold = Ctx.getAssociativeCOFFSection(COFFCold, KeySym);
    }
    COFFCold->ensureMinAlignment(Align(16));
    ColdSec = COFFCold;
  } else {
    const auto *HotELF = static_cast<const MCSectionELF *>(MF.getSection());
    const MCSymbolELF *Group = HotELF ? HotELF->getGroup() : nullptr;
    bool IsComdat = HotELF && HotELF->isComdat();
    unsigned Flags =
        ELF::SHF_ALLOC | ELF::SHF_EXECINSTR | (Group ? ELF::SHF_GROUP : 0U);
    std::string ColdSecName = ".text.cold";
    if (HotELF && !Group && HotELF->getName().starts_with(".text."))
      ColdSecName = (".text.cold." + HotELF->getName().drop_front(6)).str();
    MCSectionELF *ELFCold = Ctx.getELFSection(
        ColdSecName, ELF::SHT_PROGBITS, Flags, 0, Group, IsComdat,
        MCSection::NonUniqueID, nullptr);
    ELFCold->ensureMinAlignment(Align(16));
    ColdSec = ELFCold;
  }

  // Partition stubs by procedure scope (parent function vs any outlined EH
  // funclet) so each scope's cold recovery stubs carry exact cloned unwind.
  SmallVector<const MachineBasicBlock *, 2> Scopes;
  for (const RecoveryStub &S : Stubs) {
    if (!llvm::is_contained(Scopes, S.ScopeEntry))
      Scopes.push_back(S.ScopeEntry);
  }

  OutStreamer.pushSection();
  OutStreamer.switchSection(ColdSec);
  OutStreamer.emitValueToAlignment(Align(16));

  for (const MachineBasicBlock *ScopeEntry : Scopes) {
    MCSymbol *ColdProcSym = Ctx.createTempSymbol("chk_cold");
    TS.emitSplitColdProc(ColdProcSym);
    OutStreamer.emitLabel(ColdProcSym);
    emitClonedPrologueUnwind(MF, ScopeEntry, TS);
    TS.emitUnwindBody();

    auto emitBundle3 = [&](uint8_t Template, const MCInst &S0, const MCInst &S1,
                           const MCInst &S2) {
      MCInst *I0 = Ctx.createMCInst();
      MCInst *I1 = Ctx.createMCInst();
      MCInst *I2 = Ctx.createMCInst();
      *I0 = S0;
      *I1 = S1;
      *I2 = S2;
      MCInst Bundle;
      Bundle.setOpcode(IA64::BUNDLE);
      Bundle.addOperand(MCOperand::createImm(Template));
      Bundle.addOperand(MCOperand::createInst(I0));
      Bundle.addOperand(MCOperand::createInst(I1));
      Bundle.addOperand(MCOperand::createInst(I2));
      OutStreamer.emitInstruction(Bundle, STI);
    };

    const MCInst NopM = MCInstBuilder(IA64::NOP_M).addImm(0).addReg(IA64::P0);
    const MCInst NopI = MCInstBuilder(IA64::NOP_I).addImm(0).addReg(IA64::P0);

    for (const RecoveryStub &S : Stubs) {
      if (S.ScopeEntry != ScopeEntry)
        continue;
      OutStreamer.emitLabel(S.RecSym);

      MCInst LdInst = MCInstBuilder(S.OrigLoadOpc)
                          .addReg(S.DstReg)
                          .addReg(S.BaseReg)
                          .addReg(IA64::P0);
      MCInst BrResInst = MCInstBuilder(IA64::BR_COND_SPTK_MANY)
                             .addExpr(MCSymbolRefExpr::create(S.ResSym, Ctx))
                             .addReg(IA64::P0);

      if (!S.HasReplayAlu && S.TailBundles.empty()) {
        // Fast 1-bundle (16-byte) recovery stub:
        //   { .mmb ; ldX DstReg = [BaseReg] ; nop.m 0 ; br.sptk.many ResSym ;; }
        emitBundle3(0x19, LdInst, NopM, BrResInst);
        continue;
      }

      if (S.HasReplayAlu && S.ReplayAluBeforeLoad) {
        // Address-then-load chain recovery stub: reconstruct the effective
        // address in DstReg from BaseReg (DstReg != BaseReg via @earlyclobber),
        // then reload DstReg = [DstReg].
        const auto AluUnit = static_cast<IA64::UnitKind>(S.ReplayAluUnit);
        if (AluUnit == IA64::UnitI)
          emitBundle3(0x09, NopM, NopM, S.ReplayAluInst); // .mmi;;
        else
          emitBundle3(0x09, S.ReplayAluInst, NopM, NopI); // .mmi;;

        MCInst ChainLdInst = MCInstBuilder(S.OrigLoadOpc)
                                 .addReg(S.DstReg)
                                 .addReg(S.DstReg)
                                 .addReg(IA64::P0);
        if (S.TailBundles.empty()) {
          // Compact 2-bundle address+load recovery stub:
          //   { .mmb ; ldX DstReg = [DstReg] ; nop.m 0 ; br.sptk.many ResSym ;; }
          emitBundle3(0x19, ChainLdInst, NopM, BrResInst);
          continue;
        }
        emitBundle3(0x09, ChainLdInst, NopM, NopI);
      } else {
        // Reload DstReg in its own instruction group so the replayed ALU op
        // and/or post-chk.s tail ops observe the architectural reloaded value:
        //   { .mmi ; ldX DstReg = [BaseReg] ; nop.m 0 ; nop.i 0 ;; }
        emitBundle3(0x09, LdInst, NopM, NopI);

        if (S.HasReplayAlu) {
          const auto AluUnit = static_cast<IA64::UnitKind>(S.ReplayAluUnit);
          if (S.TailBundles.empty()) {
            // Compact 2-bundle chain recovery stub:
            //   { .mmb/.mib ; AluOp DstReg = ... ; nop ; br.sptk.many ResSym ;; }
            if (AluUnit == IA64::UnitI)
              emitBundle3(0x11, NopM, S.ReplayAluInst, BrResInst); // .mib;;
            else
              emitBundle3(0x19, S.ReplayAluInst, NopM, BrResInst); // .mmb;;
            continue;
          }
          // Replay dependent ALU op with a stop bit so post-chk.s tail ops
          // consume the reconstructed DstReg value cleanly.
          if (AluUnit == IA64::UnitI)
            emitBundle3(0x09, NopM, NopM, S.ReplayAluInst); // .mmi;;
          else
            emitBundle3(0x09, S.ReplayAluInst, NopM, NopI); // .mmi;;
        }
      }

      // Compact 2-bundle fast path: when a single tail bundle has 1-2 non-NOP
      // ops that fit alongside `br.sptk.many ResSym` in a single `.mmb`/`.mib`/
      // `.mfb`/`.mbb` bundle, fold the resume branch directly into Slot 2.
      bool FoldedResume = false;
      if (S.TailBundles.size() == 1 && !S.TailBundles[0].EndsWithUncondBranch) {
        const TailBundle &TB = S.TailBundles[0];
        SmallVector<MCInst, 3> RealOps;
        SmallVector<IA64::UnitKind, 3> RealUnits;
        for (unsigned I = 0; I < TB.Slots.size(); ++I) {
          auto U = static_cast<IA64::UnitKind>(TB.Units[I]);
          if (U != IA64::UnitNone) {
            RealOps.push_back(TB.Slots[I]);
            RealUnits.push_back(U);
          }
        }
        if (RealOps.size() == 1) {
          IA64::UnitKind U0 = RealUnits[0];
          if (U0 == IA64::UnitM || U0 == IA64::UnitA) {
            emitBundle3(0x19, RealOps[0], NopM, BrResInst); // .mmb;;
            FoldedResume = true;
          } else if (U0 == IA64::UnitI) {
            emitBundle3(0x11, NopM, RealOps[0], BrResInst); // .mib;;
            FoldedResume = true;
          } else if (U0 == IA64::UnitF) {
            emitBundle3(0x1D, NopM, RealOps[0], BrResInst); // .mfb;;
            FoldedResume = true;
          } else if (U0 == IA64::UnitB) {
            emitBundle3(0x13, NopM, RealOps[0], BrResInst); // .mbb;;
            FoldedResume = true;
          }
        } else if (RealOps.size() == 2) {
          IA64::UnitKind U0 = RealUnits[0];
          IA64::UnitKind U1 = RealUnits[1];
          if (U0 == IA64::UnitM || U0 == IA64::UnitA) {
            if (U1 == IA64::UnitM) {
              emitBundle3(0x19, RealOps[0], RealOps[1], BrResInst); // .mmb;;
              FoldedResume = true;
            } else if (U1 == IA64::UnitI || U1 == IA64::UnitA) {
              emitBundle3(0x11, RealOps[0], RealOps[1], BrResInst); // .mib;;
              FoldedResume = true;
            } else if (U1 == IA64::UnitF) {
              emitBundle3(0x1D, RealOps[0], RealOps[1], BrResInst); // .mfb;;
              FoldedResume = true;
            } else if (U1 == IA64::UnitB) {
              emitBundle3(0x13, RealOps[0], RealOps[1], BrResInst); // .mbb;;
              FoldedResume = true;
            }
          } else if (U0 == IA64::UnitB && U1 == IA64::UnitB) {
            emitBundle3(0x17, RealOps[0], RealOps[1], BrResInst); // .bbb;;
            FoldedResume = true;
          }
        }
      }

      if (!FoldedResume) {
        for (const TailBundle &TB : S.TailBundles) {
          assert(TB.Slots.size() == 3 &&
                 "Post-chk.s tail bundle must have 3 slots");
          emitBundle3(TB.Template, TB.Slots[0], TB.Slots[1], TB.Slots[2]);
        }
        if (!S.TailBundles.back().EndsWithUncondBranch)
          emitBundle3(0x19, NopM, NopM, BrResInst);
      }
    }

    TS.emitEndp({ColdProcSym});
  }

  OutStreamer.popSection();
}
