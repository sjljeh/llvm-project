//===-- AlphaMCCodeEmitter.cpp - Alpha machine code emitter ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AlphaMCTargetDesc.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCFixup.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/Support/EndianStream.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"

using namespace llvm;

#define DEBUG_TYPE "mccodeemitter"

namespace {

class AlphaMCCodeEmitter : public MCCodeEmitter {
  MCContext &Ctx;
  const MCRegisterInfo &MRI;

public:
  AlphaMCCodeEmitter(const MCInstrInfo &, MCContext &Ctx)
      : Ctx(Ctx), MRI(*Ctx.getRegisterInfo()) {}

  AlphaMCCodeEmitter(const AlphaMCCodeEmitter &) = delete;
  void operator=(const AlphaMCCodeEmitter &) = delete;

  void encodeInstruction(const MCInst &MI, SmallVectorImpl<char> &CB,
                         SmallVectorImpl<MCFixup> &Fixups,
                         const MCSubtargetInfo &STI) const override;

  // TableGen-generated binary encoder.
  uint64_t getBinaryCodeForInstr(const MCInst &MI,
                                 SmallVectorImpl<MCFixup> &Fixups,
                                 const MCSubtargetInfo &STI) const;

  unsigned getMachineOpValue(const MCInst &MI, const MCOperand &MO,
                             SmallVectorImpl<MCFixup> &Fixups,
                             const MCSubtargetInfo &STI) const;

  unsigned getMemDispOpValue(const MCInst &MI, unsigned OpNo,
                             SmallVectorImpl<MCFixup> &Fixups,
                             const MCSubtargetInfo &STI) const;

  unsigned getBranchTargetOpValue(const MCInst &MI, unsigned OpNo,
                                  SmallVectorImpl<MCFixup> &Fixups,
                                  const MCSubtargetInfo &STI) const;

  unsigned getHintTargetOpValue(const MCInst &MI, unsigned OpNo,
                                SmallVectorImpl<MCFixup> &Fixups,
                                const MCSubtargetInfo &STI) const;

  unsigned getUImm8OpValue(const MCInst &MI, unsigned OpNo,
                           SmallVectorImpl<MCFixup> &Fixups,
                           const MCSubtargetInfo &STI) const;

  unsigned getCallPalOpValue(const MCInst &MI, unsigned OpNo,
                             SmallVectorImpl<MCFixup> &Fixups,
                             const MCSubtargetInfo &STI) const;

private:
  MCFixupKind getFixupKind(const MCExpr *Expr, MCFixupKind DefaultKind) const;
  const MCExpr *getFixupExpr(const MCExpr *Expr) const;
  MCFixupKind getDefaultMemFixupKind(unsigned Opcode) const;
};

} // end anonymous namespace

MCFixupKind AlphaMCCodeEmitter::getFixupKind(const MCExpr *Expr,
                                             MCFixupKind DefaultKind) const {
  const auto *Specifier = dyn_cast<MCSpecifierExpr>(Expr);
  if (!Specifier)
    return DefaultKind;
  switch (static_cast<Alpha::Specifier>(Specifier->getSpecifier())) {
  case Alpha::S_LITERAL:
    return Alpha::fixup_Alpha_LITERAL;
  case Alpha::S_LITUSE_ADDR:
  case Alpha::S_LITUSE_BASE:
  case Alpha::S_LITUSE_BYTOFF:
  case Alpha::S_LITUSE_JSR:
  case Alpha::S_LITUSE_TLSGD:
  case Alpha::S_LITUSE_TLSLDM:
  case Alpha::S_LITUSE_JSRDIRECT:
    return DefaultKind;
  case Alpha::S_GPDISP:
    return Alpha::fixup_Alpha_GPDISP;
  case Alpha::S_GPRELHIGH:
    return Alpha::fixup_Alpha_REFHI;
  case Alpha::S_GPRELLOW:
    return Alpha::fixup_Alpha_REFLO;
  case Alpha::S_GPREL16:
    return Alpha::fixup_Alpha_GPREL16;
  case Alpha::S_GPREL32:
    return DefaultKind;
  case Alpha::S_BRSGP:
    return Alpha::fixup_Alpha_BRSGP;
  case Alpha::S_TLSGD:
    return Alpha::fixup_Alpha_TLSGD;
  case Alpha::S_TLSLDM:
    return Alpha::fixup_Alpha_TLSLDM;
  case Alpha::S_GOTDTPREL:
    return Alpha::fixup_Alpha_GOTDTPREL;
  case Alpha::S_DTPRELHI:
    return Alpha::fixup_Alpha_DTPRELHI;
  case Alpha::S_DTPRELLO:
    return Alpha::fixup_Alpha_DTPRELLO;
  case Alpha::S_DTPREL16:
    return Alpha::fixup_Alpha_DTPREL16;
  case Alpha::S_GOTTPREL:
    return Alpha::fixup_Alpha_GOTTPREL;
  case Alpha::S_TPRELHI:
    return Alpha::fixup_Alpha_TPRELHI;
  case Alpha::S_TPRELLO:
    return Alpha::fixup_Alpha_TPRELLO;
  case Alpha::S_TPREL16:
    return Alpha::fixup_Alpha_TPREL16;
  case Alpha::S_REFQ3:
    return Alpha::fixup_Alpha_REFQ3;
  case Alpha::S_REFQ2:
    return Alpha::fixup_Alpha_REFQ2;
  case Alpha::S_REFQ1:
    return Alpha::fixup_Alpha_REFQ1;
  case Alpha::S_SECRELHI:
    return Alpha::fixup_Alpha_SECRELHI;
  case Alpha::S_SECRELLO:
    return Alpha::fixup_Alpha_SECRELLO;
  case Alpha::S_None:
    return DefaultKind;
  }
  llvm_unreachable("invalid Alpha relocation specifier");
}

const MCExpr *AlphaMCCodeEmitter::getFixupExpr(const MCExpr *Expr) const {
  const auto *Specifier = dyn_cast<MCSpecifierExpr>(Expr);
  if (!Specifier)
    return Expr;
  if (static_cast<Alpha::Specifier>(Specifier->getSpecifier()) ==
      Alpha::S_GPDISP)
    return MCConstantExpr::create(4, Ctx);
  return Specifier->getSubExpr();
}

MCFixupKind
AlphaMCCodeEmitter::getDefaultMemFixupKind(unsigned Opcode) const {
  switch (Opcode) {
  case Alpha::LDAHr:
    return Alpha::fixup_Alpha_REFHI;
  case Alpha::LDAq3:
    return Alpha::fixup_Alpha_REFQ3;
  case Alpha::LDAHq2:
    return Alpha::fixup_Alpha_REFQ2;
  case Alpha::LDAq1:
  case Alpha::LDQq1:
    return Alpha::fixup_Alpha_REFQ1;
  case Alpha::LDAHsr:
    return Alpha::fixup_Alpha_SECRELHI;
  case Alpha::LDAsr:
    return Alpha::fixup_Alpha_SECRELLO;
  case Alpha::LDAHt:
    return Alpha::fixup_Alpha_TPRELHI;
  case Alpha::LDAt:
    return Alpha::fixup_Alpha_TPRELLO;
  case Alpha::LDQt:
    return Alpha::fixup_Alpha_GOTTPREL;
  case Alpha::LDQl:
    return Ctx.getTargetTriple().isOSBinFormatELF()
               ? Alpha::fixup_Alpha_LITERAL
               : Alpha::fixup_Alpha_REFLO;
  default:
    return Alpha::fixup_Alpha_REFLO;
  }
}

unsigned AlphaMCCodeEmitter::getMachineOpValue(
    const MCInst &MI, const MCOperand &MO, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  if (MO.isReg())
    return MRI.getEncodingValue(MO.getReg());
  if (MO.isImm())
    return static_cast<unsigned>(MO.getImm());
  Ctx.reportError(MI.getLoc(), "unexpected Alpha operand");
  return 0;
}

unsigned AlphaMCCodeEmitter::getMemDispOpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  unsigned Opcode = MI.getOpcode();
  if (Opcode == Alpha::LDAHg) {
    const MCExpr *Distance = MCConstantExpr::create(4, Ctx);
    Fixups.push_back(MCFixup::create(0, Distance, Alpha::fixup_Alpha_GPDISP));
    return 0;
  }
  if (Opcode == Alpha::LDAg)
    return 0;

  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isExpr()) {
    MCFixupKind Kind =
        getFixupKind(MO.getExpr(), getDefaultMemFixupKind(Opcode));
    if (Kind == Alpha::fixup_Alpha_GPDISP &&
        (Opcode == Alpha::LDA || Opcode == Alpha::LDAr))
      return 0;
    Fixups.push_back(
        MCFixup::create(0, getFixupExpr(MO.getExpr()), Kind, false));
    return 0;
  }
  if (!MO.isImm()) {
    Ctx.reportError(MI.getLoc(), "expected Alpha memory displacement operand");
    return 0;
  }
  int64_t Disp = MO.getImm();
  if (!isInt<16>(Disp))
    Ctx.reportError(MI.getLoc(), "Alpha memory displacement out of range");
  return static_cast<uint32_t>(Disp) & 0xffff;
}

unsigned AlphaMCCodeEmitter::getBranchTargetOpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isExpr()) {
    MCFixupKind Kind = getFixupKind(MO.getExpr(), Alpha::fixup_Alpha_Branch);
    Fixups.push_back(
        MCFixup::create(0, getFixupExpr(MO.getExpr()), Kind, true));
    return 0;
  }
  if (!MO.isImm()) {
    Ctx.reportError(MI.getLoc(), "expected Alpha branch target operand");
    return 0;
  }
  int64_t Disp = MO.getImm();
  if (!isInt<21>(Disp))
    Ctx.reportError(MI.getLoc(), "Alpha branch displacement out of range");
  return static_cast<uint32_t>(Disp) & 0x1fffff;
}

unsigned AlphaMCCodeEmitter::getHintTargetOpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (MO.isExpr()) {
    Fixups.push_back(MCFixup::create(0, getFixupExpr(MO.getExpr()),
                                     Alpha::fixup_Alpha_HINT, true));
    return 0;
  }
  if (!MO.isImm()) {
    Ctx.reportError(MI.getLoc(), "expected Alpha jump hint operand");
    return 0;
  }
  int64_t Disp = MO.getImm();
  if (!isInt<14>(Disp))
    Ctx.reportError(MI.getLoc(), "Alpha jump hint displacement out of range");
  return static_cast<uint32_t>(Disp) & 0x3fff;
}

unsigned AlphaMCCodeEmitter::getUImm8OpValue(const MCInst &MI, unsigned OpNo,
                                             SmallVectorImpl<MCFixup> &Fixups,
                                             const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (!MO.isImm()) {
    Ctx.reportError(MI.getLoc(), "expected Alpha literal operand");
    return 0;
  }
  int64_t Lit = MO.getImm();
  if (Lit < 0 || Lit > 255)
    Ctx.reportError(MI.getLoc(), "Alpha literal operand out of range");
  return static_cast<uint32_t>(Lit) & 0xff;
}

unsigned AlphaMCCodeEmitter::getCallPalOpValue(
    const MCInst &MI, unsigned OpNo, SmallVectorImpl<MCFixup> &Fixups,
    const MCSubtargetInfo &STI) const {
  const MCOperand &MO = MI.getOperand(OpNo);
  if (!MO.isImm()) {
    Ctx.reportError(MI.getLoc(), "expected Alpha call_pal function operand");
    return 0;
  }
  int64_t Val = MO.getImm();
  if (!isUInt<26>(Val))
    Ctx.reportError(MI.getLoc(), "Alpha call_pal function out of range");
  return static_cast<uint32_t>(Val) & 0x03ffffff;
}

void AlphaMCCodeEmitter::encodeInstruction(
    const MCInst &MI, SmallVectorImpl<char> &CB,
    SmallVectorImpl<MCFixup> &Fixups, const MCSubtargetInfo &STI) const {
  if (Ctx.getTargetTriple().isOSBinFormatELF()) {
    bool HasLituse = false;
    for (const MCOperand &Op : MI) {
      if (!Op.isExpr())
        continue;
      const auto *Specifier = dyn_cast<MCSpecifierExpr>(Op.getExpr());
      if (!Specifier)
        continue;
      unsigned Use = 0;
      switch (static_cast<Alpha::Specifier>(Specifier->getSpecifier())) {
      case Alpha::S_LITUSE_ADDR:
        Use = ELF::LITUSE_ALPHA_ADDR;
        break;
      case Alpha::S_LITUSE_BASE:
        Use = ELF::LITUSE_ALPHA_BASE;
        break;
      case Alpha::S_LITUSE_BYTOFF:
        Use = ELF::LITUSE_ALPHA_BYTOFF;
        break;
      case Alpha::S_LITUSE_JSR:
        Use = ELF::LITUSE_ALPHA_JSR;
        break;
      case Alpha::S_LITUSE_TLSGD:
        Use = ELF::LITUSE_ALPHA_TLSGD;
        break;
      case Alpha::S_LITUSE_TLSLDM:
        Use = ELF::LITUSE_ALPHA_TLSLDM;
        break;
      case Alpha::S_LITUSE_JSRDIRECT:
        Use = ELF::LITUSE_ALPHA_JSRDIRECT;
        break;
      default:
        continue;
      }
      Fixups.push_back(MCFixup::create(0, MCConstantExpr::create(Use, Ctx),
                                       Alpha::fixup_Alpha_LITUSE));
      HasLituse = true;
      break;
    }
    if (!HasLituse && MI.getOpcode() == Alpha::JSRl) {
      Fixups.push_back(
          MCFixup::create(0, MCConstantExpr::create(ELF::LITUSE_ALPHA_JSR, Ctx),
                          Alpha::fixup_Alpha_LITUSE));
    }
  }

  uint32_t Bits = static_cast<uint32_t>(getBinaryCodeForInstr(MI, Fixups, STI));
  support::endian::write(CB, Bits, endianness::little);
}

MCCodeEmitter *llvm::createAlphaMCCodeEmitter(const MCInstrInfo &MCII,
                                              MCContext &Ctx) {
  return new AlphaMCCodeEmitter(MCII, Ctx);
}

#include "AlphaGenMCCodeEmitter.inc"
