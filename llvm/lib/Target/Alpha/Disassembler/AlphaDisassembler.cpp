//===-- AlphaDisassembler.cpp - Disassembler for Alpha --------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file implements the AlphaDisassembler class.
//
//===----------------------------------------------------------------------===//

#include "MCTargetDesc/AlphaMCTargetDesc.h"
#include "TargetInfo/AlphaTargetInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCDecoder.h"
#include "llvm/MC/MCDecoderOps.h"
#include "llvm/MC/MCDisassembler/MCDisassembler.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include <cstdint>

using namespace llvm;
using namespace llvm::MCD;

#define DEBUG_TYPE "alpha-disassembler"

using DecodeStatus = MCDisassembler::DecodeStatus;

namespace {

class AlphaDisassembler : public MCDisassembler {
public:
  AlphaDisassembler(const MCSubtargetInfo &STI, MCContext &Ctx)
      : MCDisassembler(STI, Ctx) {}
  ~AlphaDisassembler() override = default;

  DecodeStatus getInstruction(MCInst &Instr, uint64_t &Size,
                              ArrayRef<uint8_t> Bytes, uint64_t Address,
                              raw_ostream &CStream) const override;
};

} // end anonymous namespace

static MCDisassembler *createAlphaDisassembler(const Target &T,
                                               const MCSubtargetInfo &STI,
                                               MCContext &Ctx) {
  return new AlphaDisassembler(STI, Ctx);
}

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeAlphaDisassembler() {
  TargetRegistry::RegisterMCDisassembler(getTheAlphaTarget(),
                                         createAlphaDisassembler);
  TargetRegistry::RegisterMCDisassembler(getTheAlpha32Target(),
                                         createAlphaDisassembler);
}

static constexpr MCPhysReg GPRDecoderTable[32] = {
    Alpha::R0,  Alpha::R1,  Alpha::R2,  Alpha::R3,  Alpha::R4,  Alpha::R5,
    Alpha::R6,  Alpha::R7,  Alpha::R8,  Alpha::R9,  Alpha::R10, Alpha::R11,
    Alpha::R12, Alpha::R13, Alpha::R14, Alpha::R15, Alpha::R16, Alpha::R17,
    Alpha::R18, Alpha::R19, Alpha::R20, Alpha::R21, Alpha::R22, Alpha::R23,
    Alpha::R24, Alpha::R25, Alpha::R26, Alpha::R27, Alpha::R28, Alpha::R29,
    Alpha::R30, Alpha::R31,
};

static constexpr MCPhysReg FPRDecoderTable[32] = {
    Alpha::F0,  Alpha::F1,  Alpha::F2,  Alpha::F3,  Alpha::F4,  Alpha::F5,
    Alpha::F6,  Alpha::F7,  Alpha::F8,  Alpha::F9,  Alpha::F10, Alpha::F11,
    Alpha::F12, Alpha::F13, Alpha::F14, Alpha::F15, Alpha::F16, Alpha::F17,
    Alpha::F18, Alpha::F19, Alpha::F20, Alpha::F21, Alpha::F22, Alpha::F23,
    Alpha::F24, Alpha::F25, Alpha::F26, Alpha::F27, Alpha::F28, Alpha::F29,
    Alpha::F30, Alpha::F31,
};

static DecodeStatus DecodeGPRCRegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const MCDisassembler *Decoder) {
  if (RegNo >= 32)
    return MCDisassembler::Fail;
  Inst.addOperand(MCOperand::createReg(GPRDecoderTable[RegNo]));
  return MCDisassembler::Success;
}

static DecodeStatus DecodeF4RCRegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const MCDisassembler *Decoder) {
  if (RegNo >= 32)
    return MCDisassembler::Fail;
  Inst.addOperand(MCOperand::createReg(FPRDecoderTable[RegNo]));
  return MCDisassembler::Success;
}

static DecodeStatus DecodeF8RCRegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const MCDisassembler *Decoder) {
  if (RegNo >= 32)
    return MCDisassembler::Fail;
  Inst.addOperand(MCOperand::createReg(FPRDecoderTable[RegNo]));
  return MCDisassembler::Success;
}

static DecodeStatus decodeUImm8(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(static_cast<int64_t>(Imm & 0xff)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeSImm16(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                 const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(SignExtend64<16>(Imm)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeBranchTarget(MCInst &Inst, uint64_t Imm,
                                       uint64_t Address,
                                       const MCDisassembler *Decoder) {
  int64_t Disp = SignExtend64<21>(Imm);
  uint64_t TargetAddr =
      Address + 4 + (static_cast<uint64_t>(Disp) << 2);
  if (!Decoder->tryAddingSymbolicOperand(Inst, TargetAddr, Address,
                                         /*IsBranch=*/true, /*Offset=*/0,
                                         /*OpSize=*/0, /*InstSize=*/4))
    Inst.addOperand(MCOperand::createImm(Disp));
  return MCDisassembler::Success;
}

static DecodeStatus decodeHintTarget(MCInst &Inst, uint64_t Imm,
                                     uint64_t Address,
                                     const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(SignExtend64<14>(Imm)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeCallPal(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                  const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(static_cast<int64_t>(Imm & 0x03ffffff)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeFPCR(MCInst &Inst, uint32_t Insn, uint64_t Address,
                               const MCDisassembler *Decoder) {
  unsigned Fa = fieldFromInstruction(Insn, 21, 5);
  unsigned Fb = fieldFromInstruction(Insn, 16, 5);
  unsigned Fc = fieldFromInstruction(Insn, 0, 5);
  if (Fa == Fb && Fa == Fc)
    return DecodeF8RCRegisterClass(Inst, Fa, Address, Decoder);
  if (Inst.getOpcode() == Alpha::MF_FPCR) {
    Inst.setOpcode(Alpha::MF_FPCR3);
    if (DecodeF8RCRegisterClass(Inst, Fc, Address, Decoder) ==
            MCDisassembler::Fail ||
        DecodeF8RCRegisterClass(Inst, Fa, Address, Decoder) ==
            MCDisassembler::Fail ||
        DecodeF8RCRegisterClass(Inst, Fb, Address, Decoder) ==
            MCDisassembler::Fail)
      return MCDisassembler::Fail;
    return MCDisassembler::Success;
  }
  Inst.setOpcode(Alpha::MT_FPCR3);
  if (DecodeF8RCRegisterClass(Inst, Fa, Address, Decoder) ==
          MCDisassembler::Fail ||
      DecodeF8RCRegisterClass(Inst, Fb, Address, Decoder) ==
          MCDisassembler::Fail ||
      DecodeF8RCRegisterClass(Inst, Fc, Address, Decoder) ==
          MCDisassembler::Fail)
    return MCDisassembler::Fail;
  return MCDisassembler::Success;
}

static DecodeStatus decodeRPCC(MCInst &Inst, uint32_t Insn, uint64_t Address,
                               const MCDisassembler *Decoder) {
  unsigned Ra = fieldFromInstruction(Insn, 21, 5);
  unsigned Rb = fieldFromInstruction(Insn, 16, 5);
  if (Rb == 31) {
    Inst.setOpcode(Alpha::RPCC);
    return DecodeGPRCRegisterClass(Inst, Ra, Address, Decoder);
  }
  Inst.setOpcode(Alpha::RPCC_R);
  if (DecodeGPRCRegisterClass(Inst, Ra, Address, Decoder) ==
          MCDisassembler::Fail ||
      DecodeGPRCRegisterClass(Inst, Rb, Address, Decoder) ==
          MCDisassembler::Fail)
    return MCDisassembler::Fail;
  return MCDisassembler::Success;
}

static DecodeStatus decodeLDQU(MCInst &Inst, uint32_t Insn, uint64_t Address,
                               const MCDisassembler *Decoder) {
  if (Insn == 0x2ffe0000) {
    Inst.setOpcode(Alpha::UNOP);
    return MCDisassembler::Success;
  }
  unsigned Ra = fieldFromInstruction(Insn, 21, 5);
  unsigned Rb = fieldFromInstruction(Insn, 16, 5);
  unsigned Disp = fieldFromInstruction(Insn, 0, 16);
  if (DecodeGPRCRegisterClass(Inst, Ra, Address, Decoder) ==
          MCDisassembler::Fail ||
      decodeSImm16(Inst, Disp, Address, Decoder) == MCDisassembler::Fail ||
      DecodeGPRCRegisterClass(Inst, Rb, Address, Decoder) ==
          MCDisassembler::Fail)
    return MCDisassembler::Fail;
  return MCDisassembler::Success;
}

#include "AlphaGenDisassemblerTables.inc"

DecodeStatus AlphaDisassembler::getInstruction(MCInst &MI, uint64_t &Size,
                                               ArrayRef<uint8_t> Bytes,
                                               uint64_t Address,
                                               raw_ostream &CS) const {
  CommentStream = &CS;

  if (Bytes.size() < 4) {
    Size = 0;
    return MCDisassembler::Fail;
  }

  uint32_t Insn = support::endian::read32le(Bytes.data());
  // Memory-function barriers (trapb/excb/mb/wmb) ignore Ra/Rb per Alpha ARM
  // 4.11; DEC/Microsoft compilers often set Ra=Rb=$31 (e.g. 0x63ff0000).
  if ((Insn >> 26) == 0x18) {
    uint16_t Fc = Insn & 0xffff;
    if (Fc == 0x0000 || Fc == 0x0400 || Fc == 0x4000 || Fc == 0x4400)
      Insn &= 0xfc00ffff;
  }
  DecodeStatus Result =
      decodeInstruction(DecoderTable32, MI, Insn, Address, this, STI);
  Size = 4;
  return Result;
}
