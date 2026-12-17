//===-- IA64Disassembler.cpp - Disassembler for Intel Itanium (IA-64) -----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Fixed 16-byte (128-bit) bundle disassembler for Intel Itanium (IA-64).
// Unpacks the 5-bit bundle template and three 41-bit instruction slots,
// decodes each slot against the unit-specific TableGen decoder tables
// (A/M/I/F/B/X) including MLX L+X 2-slot immediate/branch assembly, and
// returns a populated IA64::BUNDLE MCInst.
//
//===----------------------------------------------------------------------===//

#include "MCTargetDesc/IA64BaseInfo.h"
#include "MCTargetDesc/IA64MCTargetDesc.h"
#include "TargetInfo/IA64TargetInfo.h"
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

#define DEBUG_TYPE "ia64-disassembler"

using DecodeStatus = MCDisassembler::DecodeStatus;

namespace {

class IA64Disassembler final : public MCDisassembler {
  mutable uint64_t CurrentLSlot = 0;

  DecodeStatus decodeSlot(uint64_t SlotBits, IA64::UnitKind Unit, MCInst &Sub,
                          uint64_t Address) const;

public:
  IA64Disassembler(const MCSubtargetInfo &STI, MCContext &Ctx)
      : MCDisassembler(STI, Ctx) {}
  ~IA64Disassembler() override = default;

  uint64_t getCurrentLSlot() const { return CurrentLSlot; }

  DecodeStatus getInstruction(MCInst &Instr, uint64_t &Size,
                              ArrayRef<uint8_t> Bytes, uint64_t Address,
                              raw_ostream &CStream) const override;
};

} // end anonymous namespace

static MCDisassembler *createIA64Disassembler(const Target &T,
                                              const MCSubtargetInfo &STI,
                                              MCContext &Ctx) {
  return new IA64Disassembler(STI, Ctx);
}

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeIA64Disassembler() {
  TargetRegistry::RegisterMCDisassembler(getTheIA64Target(),
                                         createIA64Disassembler);
}

//===----------------------------------------------------------------------===//
// Register Class Decoders
//===----------------------------------------------------------------------===//

static DecodeStatus DecodeGRRegisterClass(MCInst &Inst, uint64_t RegNo,
                                          uint64_t Address,
                                          const MCDisassembler *Decoder) {
  if (RegNo >= 128)
    return MCDisassembler::Fail;
  Inst.addOperand(MCOperand::createReg(IA64::R0 + static_cast<unsigned>(RegNo)));
  return MCDisassembler::Success;
}

static DecodeStatus DecodeGR0_3RegisterClass(MCInst &Inst, uint64_t RegNo,
                                             uint64_t Address,
                                             const MCDisassembler *Decoder) {
  if (RegNo >= 4)
    return MCDisassembler::Fail;
  Inst.addOperand(MCOperand::createReg(IA64::R0 + static_cast<unsigned>(RegNo)));
  return MCDisassembler::Success;
}

static DecodeStatus DecodeFRRegisterClass(MCInst &Inst, uint64_t RegNo,
                                          uint64_t Address,
                                          const MCDisassembler *Decoder) {
  if (RegNo >= 128)
    return MCDisassembler::Fail;
  Inst.addOperand(MCOperand::createReg(IA64::F0 + static_cast<unsigned>(RegNo)));
  return MCDisassembler::Success;
}

static DecodeStatus DecodePRRegisterClass(MCInst &Inst, uint64_t RegNo,
                                          uint64_t Address,
                                          const MCDisassembler *Decoder) {
  if (RegNo >= 64)
    return MCDisassembler::Fail;
  Inst.addOperand(MCOperand::createReg(IA64::P0 + static_cast<unsigned>(RegNo)));
  return MCDisassembler::Success;
}

static DecodeStatus DecodeBRRegisterClass(MCInst &Inst, uint64_t RegNo,
                                          uint64_t Address,
                                          const MCDisassembler *Decoder) {
  if (RegNo >= 8)
    return MCDisassembler::Fail;
  Inst.addOperand(MCOperand::createReg(IA64::B0 + static_cast<unsigned>(RegNo)));
  return MCDisassembler::Success;
}

static DecodeStatus DecodeAR_MRegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const MCDisassembler *Decoder) {
  if (RegNo >= 128)
    return MCDisassembler::Fail;
  Inst.addOperand(
      MCOperand::createReg(IA64::AR0 + static_cast<unsigned>(RegNo)));
  // M-unit ARs are AR0..AR63 plus ignored AR112..AR127.
  return (RegNo < 64 || RegNo >= 112) ? MCDisassembler::Success
                                      : MCDisassembler::SoftFail;
}

static DecodeStatus DecodeAR_IRegisterClass(MCInst &Inst, uint64_t RegNo,
                                            uint64_t Address,
                                            const MCDisassembler *Decoder) {
  if (RegNo >= 128)
    return MCDisassembler::Fail;
  Inst.addOperand(
      MCOperand::createReg(IA64::AR0 + static_cast<unsigned>(RegNo)));
  // I-unit ARs are AR64..AR127 plus ignored AR48..AR63.
  return (RegNo >= 48) ? MCDisassembler::Success : MCDisassembler::SoftFail;
}

static DecodeStatus DecodeCRRegisterClass(MCInst &Inst, uint64_t RegNo,
                                          uint64_t Address,
                                          const MCDisassembler *Decoder) {
  if (RegNo >= 128)
    return MCDisassembler::Fail;
  Inst.addOperand(
      MCOperand::createReg(IA64::CR0 + static_cast<unsigned>(RegNo)));
  return MCDisassembler::Success;
}

//===----------------------------------------------------------------------===//
// Custom Immediate & Target Decoders
//===----------------------------------------------------------------------===//

static DecodeStatus decodeSImm1(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(SignExtend64<1>(Imm)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeSImm8(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(SignExtend64<8>(Imm)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeSImm9(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(SignExtend64<9>(Imm)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeSImm14(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                 const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(SignExtend64<14>(Imm)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeSImm22(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                 const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(SignExtend64<22>(Imm)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeImm64(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                const MCDisassembler *Decoder) {
  uint64_t LSlot =
      static_cast<const IA64Disassembler *>(Decoder)->getCurrentLSlot();
  // TableGen already assembled bit [63] and bits [21:0] into Imm; OR in the
  // 41-bit L-slot payload at bits [62:22].
  uint64_t Full = Imm | ((LSlot & IA64::SlotBitMask) << 22);
  Inst.addOperand(MCOperand::createImm(static_cast<int64_t>(Full)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeImm62(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                const MCDisassembler *Decoder) {
  uint64_t LSlot =
      static_cast<const IA64Disassembler *>(Decoder)->getCurrentLSlot();
  // X1/X5: bits [20:0] come from X-slot, bits [61:21] come from L-slot.
  uint64_t Full = (Imm & 0x1FFFFFULL) | ((LSlot & IA64::SlotBitMask) << 21);
  Inst.addOperand(MCOperand::createImm(static_cast<int64_t>(Full)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeCount2(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                 const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(static_cast<int64_t>((Imm & 0x3ULL) + 1)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeCount2_3(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                   const MCDisassembler *Decoder) {
  uint64_t Enc = Imm & 0x3ULL;
  if (Enc == 3)
    return MCDisassembler::Fail;
  Inst.addOperand(MCOperand::createImm(static_cast<int64_t>(Enc + 1)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeCCount5(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                  const MCDisassembler *Decoder) {
  Inst.addOperand(
      MCOperand::createImm(static_cast<int64_t>(31 - (Imm & 0x1FULL))));
  return MCDisassembler::Success;
}

static DecodeStatus decodePmpyShrCount(MCInst &Inst, uint64_t Imm,
                                       uint64_t Address,
                                       const MCDisassembler *Decoder) {
  static constexpr int64_t CountTable[4] = {0, 7, 15, 16};
  Inst.addOperand(MCOperand::createImm(CountTable[Imm & 0x3ULL]));
  return MCDisassembler::Success;
}

static DecodeStatus decodeTFImm5(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                 const MCDisassembler *Decoder) {
  Inst.addOperand(
      MCOperand::createImm(static_cast<int64_t>((Imm & 0x1FULL) + 32)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeLfetchStride(MCInst &Inst, uint64_t Imm,
                                       uint64_t Address,
                                       const MCDisassembler *Decoder) {
  Inst.addOperand(
      MCOperand::createImm(SignExtend64<5>(Imm & 0x1FULL) * 64));
  return MCDisassembler::Success;
}

static DecodeStatus decodeLen4(MCInst &Inst, uint64_t Imm, uint64_t Address,
                               const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(static_cast<int64_t>((Imm & 0xFULL) + 1)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeLen6(MCInst &Inst, uint64_t Imm, uint64_t Address,
                               const MCDisassembler *Decoder) {
  Inst.addOperand(
      MCOperand::createImm(static_cast<int64_t>((Imm & 0x3FULL) + 1)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeCPos6(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                const MCDisassembler *Decoder) {
  Inst.addOperand(
      MCOperand::createImm(static_cast<int64_t>(63 - (Imm & 0x3FULL))));
  return MCDisassembler::Success;
}

static DecodeStatus decodeInc3(MCInst &Inst, uint64_t Imm, uint64_t Address,
                               const MCDisassembler *Decoder) {
  static constexpr int64_t IncTable[8] = {16, 8, 4, 1, -1, -4, -8, -16};
  Inst.addOperand(MCOperand::createImm(IncTable[Imm & 0x7ULL]));
  return MCDisassembler::Success;
}

static DecodeStatus decodeMask17(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                 const MCDisassembler *Decoder) {
  // Format I23 stores bits [16:1] of mask17. Reconstruct bit 0 from sign bit
  // so 0xFFFF decodes to -1 (matching the canonical `mov pr = r2` alias) while
  // round-tripping cleanly through `(Val >> 1) & 0xFFFF`.
  uint64_t Shifted = ((Imm & 0xFFFFULL) << 1) | ((Imm & 0x8000ULL) ? 1ULL : 0ULL);
  Inst.addOperand(MCOperand::createImm(SignExtend64<17>(Shifted)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeImm44(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                const MCDisassembler *Decoder) {
  Inst.addOperand(
      MCOperand::createImm(SignExtend64<44>((Imm & 0xFFFFFFFULL) << 16)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeTag13(MCInst &Inst, uint64_t Imm, uint64_t Address,
                                const MCDisassembler *Decoder) {
  Inst.addOperand(MCOperand::createImm(SignExtend64<13>((Imm & 0x1FFULL) << 4)));
  return MCDisassembler::Success;
}

static DecodeStatus decodeBranchTarget25(MCInst &Inst, uint64_t Imm,
                                         uint64_t Address,
                                         const MCDisassembler *Decoder) {
  int64_t Disp = SignExtend64<25>((Imm & 0x1FFFFFULL) << 4);
  uint64_t TargetAddr = Address + static_cast<uint64_t>(Disp);
  if (!Decoder->tryAddingSymbolicOperand(Inst, TargetAddr, Address,
                                         /*IsBranch=*/true, /*Offset=*/0,
                                         /*OpSize=*/0, /*InstSize=*/16))
    Inst.addOperand(MCOperand::createImm(Disp));
  return MCDisassembler::Success;
}

static DecodeStatus decodeBranchTarget64(MCInst &Inst, uint64_t Imm,
                                         uint64_t Address,
                                         const MCDisassembler *Decoder) {
  uint64_t LSlot =
      static_cast<const IA64Disassembler *>(Decoder)->getCurrentLSlot();
  // TableGen already assembled bit [59] and bits [19:0] into Imm; OR in the
  // 39-bit L-slot payload (L[40:2]) at bits [58:20].
  uint64_t D60 = Imm | (((LSlot >> 2) & 0x7FFFFFFFFFULL) << 20);
  int64_t Disp = static_cast<int64_t>(D60 << 4);
  uint64_t TargetAddr = Address + static_cast<uint64_t>(Disp);
  if (!Decoder->tryAddingSymbolicOperand(Inst, TargetAddr, Address,
                                         /*IsBranch=*/true, /*Offset=*/0,
                                         /*OpSize=*/0, /*InstSize=*/16))
    Inst.addOperand(MCOperand::createImm(Disp));
  return MCDisassembler::Success;
}

#include "IA64GenDisassemblerTables.inc"

DecodeStatus IA64Disassembler::decodeSlot(uint64_t SlotBits,
                                          IA64::UnitKind Unit, MCInst &Sub,
                                          uint64_t Address) const {
  SlotBits &= IA64::SlotBitMask;
  switch (Unit) {
  case IA64::UnitM: {
    DecodeStatus S =
        decodeInstruction(DecoderTableM64, Sub, SlotBits, Address, this, STI);
    if (S != MCDisassembler::Fail)
      return S;
    return decodeInstruction(DecoderTableA64, Sub, SlotBits, Address, this, STI);
  }
  case IA64::UnitI: {
    DecodeStatus S =
        decodeInstruction(DecoderTableI64, Sub, SlotBits, Address, this, STI);
    if (S != MCDisassembler::Fail)
      return S;
    return decodeInstruction(DecoderTableA64, Sub, SlotBits, Address, this, STI);
  }
  case IA64::UnitF:
    return decodeInstruction(DecoderTableF64, Sub, SlotBits, Address, this, STI);
  case IA64::UnitB:
    return decodeInstruction(DecoderTableB64, Sub, SlotBits, Address, this, STI);
  case IA64::UnitX: {
    DecodeStatus S =
        decodeInstruction(DecoderTableX64, Sub, SlotBits, Address, this, STI);
    if (S != MCDisassembler::Fail)
      return S;
    if (CurrentLSlot == 0) {
      S = decodeInstruction(DecoderTableI64, Sub, SlotBits, Address, this, STI);
      if (S != MCDisassembler::Fail)
        return S;
      return decodeInstruction(DecoderTableA64, Sub, SlotBits, Address, this,
                               STI);
    }
    return MCDisassembler::Fail;
  }
  case IA64::UnitA:
    return decodeInstruction(DecoderTableA64, Sub, SlotBits, Address, this, STI);
  case IA64::UnitL:
  case IA64::UnitNone:
    return MCDisassembler::Fail;
  }
  return MCDisassembler::Fail;
}

DecodeStatus IA64Disassembler::getInstruction(MCInst &MI, uint64_t &Size,
                                              ArrayRef<uint8_t> Bytes,
                                              uint64_t Address,
                                              raw_ostream &CS) const {
  CommentStream = &CS;

  if (Bytes.size() < 16) {
    Size = 0;
    return MCDisassembler::Fail;
  }

  // IA-64 bundles are fixed 16 bytes (128 bits), little-endian.
  Size = 16;
  uint64_t Lo64 = support::endian::read64le(Bytes.data());
  uint64_t Hi64 = support::endian::read64le(Bytes.data() + 8);

  uint8_t Template = 0;
  uint64_t Slots[3] = {0, 0, 0};
  IA64::unpackBundle(Lo64, Hi64, Template, Slots[0], Slots[1], Slots[2]);

  const IA64::TemplateInfo &TI = IA64::getTemplateInfo(Template);
  if (!TI.Valid)
    return MCDisassembler::Fail;

  MI.clear();
  MI.setOpcode(IA64::BUNDLE);
  MI.addOperand(MCOperand::createImm(Template));

  DecodeStatus Status = MCDisassembler::Success;

  if (TI.SlotUnits[1] == IA64::UnitL) {
    // MLX bundle: Slot 0 is M-unit, Slot 1 is L-slot payload, Slot 2 is X-unit.
    MCInst *Sub0 = getContext().createMCInst();
    if (!Check(Status, decodeSlot(Slots[0], IA64::UnitM, *Sub0, Address)))
      return MCDisassembler::Fail;
    MI.addOperand(MCOperand::createInst(Sub0));

    MCInst *Sub2 = getContext().createMCInst();
    CurrentLSlot = Slots[1];
    DecodeStatus XStatus = decodeSlot(Slots[2], IA64::UnitX, *Sub2, Address);
    CurrentLSlot = 0;
    if (!Check(Status, XStatus))
      return MCDisassembler::Fail;
    MI.addOperand(MCOperand::createInst(Sub2));
    return Status;
  }

  for (unsigned S = 0; S < 3; ++S) {
    MCInst *Sub = getContext().createMCInst();
    if (!Check(Status, decodeSlot(Slots[S], TI.SlotUnits[S], *Sub, Address)))
      return MCDisassembler::Fail;
    MI.addOperand(MCOperand::createInst(Sub));
  }

  return Status;
}
