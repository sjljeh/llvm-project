//===- lib/MC/MCWin64EH.cpp - MCWin64EH implementation --------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "llvm/MC/MCWin64EH.h"
#include "llvm/ADT/Twine.h"
#include "llvm/MC/MCAssembler.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCObjectStreamer.h"
#include "llvm/MC/MCSection.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/MC/MCValue.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/Win64EH.h"

namespace llvm {
class MCSection;
}

using namespace llvm;

namespace {
/// MCExpr that represents the epilog unwind code in an unwind table.
class MCUnwindV2EpilogTargetExpr final : public MCTargetExpr {
  const WinEH::FrameInfo &FrameInfo;
  const MCSymbol *UnwindV2Start;
  const MCSymbol *EpilogEnd;
  uint8_t EpilogSize;
  SMLoc Loc;

  MCUnwindV2EpilogTargetExpr(const WinEH::FrameInfo &FrameInfo,
                             const WinEH::FrameInfo::Epilog &Epilog,
                             uint8_t EpilogSize_)
      : FrameInfo(FrameInfo), UnwindV2Start(Epilog.UnwindV2Start),
        EpilogEnd(Epilog.End), EpilogSize(EpilogSize_), Loc(Epilog.Loc) {
    assert(UnwindV2Start && "Epilog must have a start");
    assert(EpilogEnd && "Epilog must have an end");
  }

public:
  static MCUnwindV2EpilogTargetExpr *
  create(const WinEH::FrameInfo &FrameInfo,
         const WinEH::FrameInfo::Epilog &Epilog, uint8_t EpilogSize_,
         MCContext &Ctx) {
    return new (Ctx) MCUnwindV2EpilogTargetExpr(FrameInfo, Epilog, EpilogSize_);
  }

  void printImpl(raw_ostream &OS, const MCAsmInfo *MAI) const override {
    OS << ":epilog:";
    UnwindV2Start->print(OS, MAI);
  }

  bool evaluateAsRelocatableImpl(MCValue &Res,
                                 const MCAssembler *Asm) const override;

  void visitUsedExpr(MCStreamer &Streamer) const override {
    // Contains no sub-expressions.
  }

  MCFragment *findAssociatedFragment() const override {
    return UnwindV2Start->getFragment();
  }
};

/// MCExpr representing a V3 epilog's tail-relative EpilogOffset field. The
/// first epilog descriptor is encoded relative to the fragment end, and each
/// subsequent descriptor relative to the previous epilog's start. Measuring
/// from the tail keeps the magnitude small (epilogs sit near the end of the
/// function), avoiding overflow of the signed 16-bit field for large
/// functions. The fragment end may not have a symbol yet when the unwind info
/// is emitted (e.g. via .seh_handlerdata), so the value is resolved lazily
/// through the FrameInfo reference.
class MCUnwindV3EpilogOffsetTargetExpr final : public MCTargetExpr {
  const WinEH::FrameInfo &FrameInfo;
  const MCSymbol *EpilogStart;
  const MCSymbol *PrevEpilogStart;
  const MCSymbol *FragEnd;
  SMLoc Loc;

  MCUnwindV3EpilogOffsetTargetExpr(const WinEH::FrameInfo &FrameInfo,
                                   const MCSymbol *EpilogStart,
                                   const MCSymbol *PrevEpilogStart,
                                   const MCSymbol *FragEnd, SMLoc Loc)
      : FrameInfo(FrameInfo), EpilogStart(EpilogStart),
        PrevEpilogStart(PrevEpilogStart), FragEnd(FragEnd), Loc(Loc) {}

public:
  static MCUnwindV3EpilogOffsetTargetExpr *
  create(const WinEH::FrameInfo &FrameInfo, const MCSymbol *EpilogStart,
         const MCSymbol *PrevEpilogStart, const MCSymbol *FragEnd, SMLoc Loc,
         MCContext &Ctx) {
    return new (Ctx) MCUnwindV3EpilogOffsetTargetExpr(
        FrameInfo, EpilogStart, PrevEpilogStart, FragEnd, Loc);
  }

  void printImpl(raw_ostream &OS, const MCAsmInfo *MAI) const override {
    OS << ":epilogoffset:";
    EpilogStart->print(OS, MAI);
  }

  bool evaluateAsRelocatableImpl(MCValue &Res,
                                 const MCAssembler *Asm) const override;

  void visitUsedExpr(MCStreamer &Streamer) const override {
    // Contains no sub-expressions.
  }

  MCFragment *findAssociatedFragment() const override {
    return EpilogStart->getFragment();
  }
};
} // namespace

// NOTE: All relocations generated here are 4-byte image-relative.

static size_t CountOfUnwindCodes(std::vector<WinEH::Instruction> &Insns) {
  size_t Count = 0;
  for (const auto &I : Insns) {
    switch (static_cast<Win64EH::UnwindOpcodes>(I.Operation)) {
    default:
      llvm_unreachable("Unsupported unwind code");
    case Win64EH::UOP_PushNonVol:
    case Win64EH::UOP_AllocSmall:
    case Win64EH::UOP_SetFPReg:
    case Win64EH::UOP_PushMachFrame:
      Count += 1;
      break;
    case Win64EH::UOP_SaveNonVol:
    case Win64EH::UOP_SaveXMM128:
      Count += 2;
      break;
    case Win64EH::UOP_SaveNonVolBig:
    case Win64EH::UOP_SaveXMM128Big:
      Count += 3;
      break;
    case Win64EH::UOP_AllocLarge:
      Count += (I.Offset > 512 * 1024 - 8) ? 3 : 2;
      break;
    }
  }
  return Count;
}

static void EmitAbsDifference(MCStreamer &Streamer, const MCSymbol *LHS,
                              const MCSymbol *RHS) {
  MCContext &Context = Streamer.getContext();
  const MCExpr *Diff =
      MCBinaryExpr::createSub(MCSymbolRefExpr::create(LHS, Context),
                              MCSymbolRefExpr::create(RHS, Context), Context);
  Streamer.emitValue(Diff, 1);
}

/// Emit a 16-bit (2-byte LE) label difference. If the difference is
/// evaluatable at this point, validate that it fits in [0, UINT16_MAX]
/// and emit it as a constant; otherwise emit a 16-bit fixup.
static void EmitAbsDifference16(MCStreamer &Streamer, const MCSymbol *LHS,
                                const MCSymbol *RHS) {
  MCContext &Context = Streamer.getContext();
  const MCExpr *Diff =
      MCBinaryExpr::createSub(MCSymbolRefExpr::create(LHS, Context),
                              MCSymbolRefExpr::create(RHS, Context), Context);
  int64_t Value;
  if (Diff->evaluateAsAbsolute(
          Value, static_cast<MCObjectStreamer &>(Streamer).getAssembler())) {
    if (Value < 0 || Value > UINT16_MAX)
      Context.reportError(
          SMLoc(),
          "Label difference out of 16-bit unsigned range for V3 unwind info");
  }
  // Always emit a 2-byte value so subsequent emission stays in sync; if a
  // diagnostic was reported, the object file will be discarded by the caller.
  Streamer.emitValue(Diff, 2);
}

static void EmitUnwindCode(MCStreamer &streamer, const MCSymbol *begin,
                           const WinEH::Instruction &inst) {
  uint8_t b2;
  uint16_t w;
  b2 = (inst.Operation & 0x0F);
  switch (static_cast<Win64EH::UnwindOpcodes>(inst.Operation)) {
  default:
    llvm_unreachable("Unsupported unwind code");
  case Win64EH::UOP_Push2:
    // Reachable from hand-written .s if a UOP_Push2 ends up in a V1/V2
    // frame (e.g. via a per-function `.seh_unwindversion` downgrade after
    // `.seh_push2regs`). Emit a recoverable diagnostic and skip the op so
    // the assembler doesn't keep writing malformed bytes.
    streamer.getContext().reportError(
        SMLoc(), "UOP_Push2 (PUSH2 with two registers) requires V3 unwind "
                 "info. Use `.seh_unwindversion 3`.");
    return;
  case Win64EH::UOP_PushNonVol:
    EmitAbsDifference(streamer, inst.Label, begin);
    b2 |= (inst.Register & 0x0F) << 4;
    streamer.emitInt8(b2);
    break;
  case Win64EH::UOP_AllocLarge:
    EmitAbsDifference(streamer, inst.Label, begin);
    if (inst.Offset > 512 * 1024 - 8) {
      b2 |= 0x10;
      streamer.emitInt8(b2);
      w = inst.Offset & 0xFFF8;
      streamer.emitInt16(w);
      w = inst.Offset >> 16;
    } else {
      streamer.emitInt8(b2);
      w = inst.Offset >> 3;
    }
    streamer.emitInt16(w);
    break;
  case Win64EH::UOP_AllocSmall:
    b2 |= (((inst.Offset - 8) >> 3) & 0x0F) << 4;
    EmitAbsDifference(streamer, inst.Label, begin);
    streamer.emitInt8(b2);
    break;
  case Win64EH::UOP_SetFPReg:
    EmitAbsDifference(streamer, inst.Label, begin);
    streamer.emitInt8(b2);
    break;
  case Win64EH::UOP_SaveNonVol:
  case Win64EH::UOP_SaveXMM128:
    b2 |= (inst.Register & 0x0F) << 4;
    EmitAbsDifference(streamer, inst.Label, begin);
    streamer.emitInt8(b2);
    w = inst.Operation == Win64EH::UOP_SaveXMM128 ? (inst.Offset >> 4)
                                                  : (inst.Offset >> 3);
    streamer.emitInt16(w);
    break;
  case Win64EH::UOP_SaveNonVolBig:
  case Win64EH::UOP_SaveXMM128Big:
    b2 |= (inst.Register & 0x0F) << 4;
    EmitAbsDifference(streamer, inst.Label, begin);
    streamer.emitInt8(b2);
    if (inst.Operation == Win64EH::UOP_SaveXMM128Big)
      w = inst.Offset & 0xFFF0;
    else
      w = inst.Offset & 0xFFF8;
    streamer.emitInt16(w);
    w = inst.Offset >> 16;
    streamer.emitInt16(w);
    break;
  case Win64EH::UOP_PushMachFrame:
    if (inst.Offset == 1)
      b2 |= 0x10;
    EmitAbsDifference(streamer, inst.Label, begin);
    streamer.emitInt8(b2);
    break;
  }
}

static void EmitSymbolRefWithOfs(MCStreamer &streamer,
                                 const MCSymbol *Base,
                                 int64_t Offset) {
  MCContext &Context = streamer.getContext();
  const MCConstantExpr *OffExpr = MCConstantExpr::create(Offset, Context);
  const MCSymbolRefExpr *BaseRefRel = MCSymbolRefExpr::create(Base,
                                              MCSymbolRefExpr::VK_COFF_IMGREL32,
                                              Context);
  streamer.emitValue(MCBinaryExpr::createAdd(BaseRefRel, OffExpr, Context), 4);
}

static void EmitSymbolRefWithOfsAndAdjust(MCStreamer &streamer,
                                          const MCSymbol *Base,
                                          const MCSymbol *Other,
                                          int64_t ExtraOffset) {
  MCContext &Context = streamer.getContext();
  const MCSymbolRefExpr *BaseRef = MCSymbolRefExpr::create(Base, Context);
  const MCSymbolRefExpr *OtherRef = MCSymbolRefExpr::create(Other, Context);
  const MCExpr *Ofs = MCBinaryExpr::createSub(OtherRef, BaseRef, Context);
  if (ExtraOffset != 0)
    Ofs = MCBinaryExpr::createAdd(
        Ofs, MCConstantExpr::create(ExtraOffset, Context), Context);
  const MCSymbolRefExpr *BaseRefRel = MCSymbolRefExpr::create(
      Base, MCSymbolRefExpr::VK_COFF_IMGREL32, Context);
  streamer.emitValue(MCBinaryExpr::createAdd(BaseRefRel, Ofs, Context), 4);
}

static void EmitSymbolRefWithOfs(MCStreamer &streamer,
                                 const MCSymbol *Base,
                                 const MCSymbol *Other) {
  EmitSymbolRefWithOfsAndAdjust(streamer, Base, Other, 0);
}

namespace {
struct V3FragmentRange {
  const MCSymbol *Base = nullptr;
  const MCSymbol *BeginSym = nullptr;
  const MCSymbol *EndSym = nullptr;
  const MCSymbol *XDataSym = nullptr;
};
} // namespace

static void EmitV3FragmentRuntimeFunction(MCStreamer &Streamer,
                                          const V3FragmentRange &Range) {
  MCContext &Context = Streamer.getContext();
  Streamer.emitValueToAlignment(Align(4));
  EmitSymbolRefWithOfs(Streamer, Range.Base, Range.BeginSym);
  EmitSymbolRefWithOfs(Streamer, Range.Base, Range.EndSym);
  Streamer.emitValue(MCSymbolRefExpr::create(Range.XDataSym,
                                             MCSymbolRefExpr::VK_COFF_IMGREL32,
                                             Context),
                     4);
}

static void EmitRuntimeFunction(MCStreamer &streamer,
                                const WinEH::FrameInfo *info) {
  MCContext &context = streamer.getContext();

  streamer.emitValueToAlignment(Align(4));
  EmitSymbolRefWithOfs(streamer, info->Begin, info->Begin);
  EmitSymbolRefWithOfs(streamer, info->Begin, info->End);
  streamer.emitValue(MCSymbolRefExpr::create(info->Symbol,
                                             MCSymbolRefExpr::VK_COFF_IMGREL32,
                                             context), 4);
}

static std::optional<int64_t>
GetOptionalAbsDifference(const MCAssembler &Assembler, const MCSymbol *LHS,
                         const MCSymbol *RHS) {
  MCContext &Context = Assembler.getContext();
  const MCExpr *Diff =
      MCBinaryExpr::createSub(MCSymbolRefExpr::create(LHS, Context),
                              MCSymbolRefExpr::create(RHS, Context), Context);
  // It should normally be possible to calculate the length of a function
  // at this point, but it might not be possible in the presence of certain
  // unusual constructs, like an inline asm with an alignment directive.
  int64_t value;
  if (!Diff->evaluateAsAbsolute(value, Assembler))
    return std::nullopt;
  return value;
}

//===----------------------------------------------------------------------===//
// V3 UNWIND_INFO Emission
// See https://learn.microsoft.com/en-us/cpp/build/x64-unwind-information-v3
//===----------------------------------------------------------------------===//

/// Encode a single WinEH::Instruction as V3 WOD bytes.
/// Appends encoded bytes to Out.
void Win64EH::EncodeWOD(const WinEH::Instruction &Inst,
                        SmallVectorImpl<uint8_t> &Out) {
  switch (static_cast<Win64EH::UnwindOpcodes>(Inst.Operation)) {
  case Win64EH::UOP_PushNonVol: {
    // WOD_PUSH: 1 byte, bits [2:0] = 4, bits [7:3] = register (5-bit)
    uint8_t Reg = Inst.Register & 0x1F;
    Out.push_back((Reg << 3) | Win64EH::WOD_PUSH);
    break;
  }
  case Win64EH::UOP_AllocSmall: {
    // WOD_ALLOC_SMALL: 1 byte, bits [3:0] = 8, bits [7:4] = (size/8 - 1)
    // V1/V2 stores (size-8)/8 in OpInfo; actual size = Offset.
    // Inst.Offset is the raw allocation size.
    if (Inst.Offset < 8 || Inst.Offset > 128 || Inst.Offset % 8 != 0)
      reportFatalInternalError(
          "UOP_AllocSmall outside expected range or alignment");
    uint8_t Encoded = ((Inst.Offset / 8 - 1) & 0x0F);
    Out.push_back((Encoded << 4) | Win64EH::WOD_ALLOC_SMALL);
    break;
  }
  case Win64EH::UOP_AllocLarge: {
    if (Inst.Offset > 512 * 1024 - 8) {
      // WOD_ALLOC_HUGE: 5 bytes, byte[0] = 1, bytes[1:4] = LE32(size)
      Out.push_back(Win64EH::WOD_ALLOC_HUGE);
      uint32_t Size = Inst.Offset;
      Out.push_back(Size & 0xFF);
      Out.push_back((Size >> 8) & 0xFF);
      Out.push_back((Size >> 16) & 0xFF);
      Out.push_back((Size >> 24) & 0xFF);
    } else {
      // WOD_ALLOC_LARGE: 3 bytes, byte[0] = 2, bytes[1:2] = LE16(size/8)
      Out.push_back(Win64EH::WOD_ALLOC_LARGE);
      uint16_t Scaled = Inst.Offset / 8;
      Out.push_back(Scaled & 0xFF);
      Out.push_back((Scaled >> 8) & 0xFF);
    }
    break;
  }
  case Win64EH::UOP_SetFPReg: {
    // WOD_SET_FPREG: 2 bytes, byte[0] = 0, byte[1] = reg(4) | (offset/16)(4)
    // The frame register field is only 4 bits, so EGPR (R16-R31) cannot be
    // used as the frame pointer in V3 unwind info.
    if (Inst.Register > 0x0F)
      reportFatalInternalError(
          "SET_FPREG frame register does not fit in 4 bits");
    Out.push_back(Win64EH::WOD_SET_FPREG);
    uint8_t Reg = Inst.Register & 0x0F;
    uint8_t Off = (Inst.Offset / 16) & 0x0F;
    Out.push_back(Reg | (Off << 4));
    break;
  }
  case Win64EH::UOP_SaveNonVol: {
    // WOD_SAVE_NONVOL: 3 bytes, bits [2:0] = 6, bits [7:3] = reg,
    // bytes[1:2] = LE16(displacement/8)
    uint8_t Reg = Inst.Register & 0x1F;
    Out.push_back((Reg << 3) | Win64EH::WOD_SAVE_NONVOL);
    uint16_t Disp = Inst.Offset / 8;
    Out.push_back(Disp & 0xFF);
    Out.push_back((Disp >> 8) & 0xFF);
    break;
  }
  case Win64EH::UOP_SaveNonVolBig: {
    // WOD_SAVE_NONVOL_FAR: 5 bytes, bits [2:0] = 5, bits [7:3] = reg,
    // bytes[1:4] = LE32(displacement)
    uint8_t Reg = Inst.Register & 0x1F;
    Out.push_back((Reg << 3) | Win64EH::WOD_SAVE_NONVOL_FAR);
    uint32_t Disp = Inst.Offset;
    Out.push_back(Disp & 0xFF);
    Out.push_back((Disp >> 8) & 0xFF);
    Out.push_back((Disp >> 16) & 0xFF);
    Out.push_back((Disp >> 24) & 0xFF);
    break;
  }
  case Win64EH::UOP_SaveXMM128: {
    // WOD_SAVE_XMM128: 3 bytes, bits [3:0] = 10, bits [7:4] = reg,
    // bytes[1:2] = LE16(displacement/16)
    // The XMM register field is only 4 bits, so XMM16-XMM31 (AVX-512 EVEX)
    // cannot be encoded. Such registers are caller-saved on Win64 and should
    // never reach here from codegen.
    if (Inst.Register > 0x0F)
      reportFatalInternalError(
          "SAVE_XMM128 register does not fit in 4 bits (XMM16-31 unsupported)");
    uint8_t Reg = Inst.Register & 0x0F;
    Out.push_back((Reg << 4) | Win64EH::WOD_SAVE_XMM128);
    uint16_t Disp = Inst.Offset / 16;
    Out.push_back(Disp & 0xFF);
    Out.push_back((Disp >> 8) & 0xFF);
    break;
  }
  case Win64EH::UOP_SaveXMM128Big: {
    // WOD_SAVE_XMM128_FAR: 5 bytes, bits [3:0] = 9, bits [7:4] = reg,
    // bytes[1:4] = LE32(displacement)
    if (Inst.Register > 0x0F)
      reportFatalInternalError("SAVE_XMM128_FAR register does not fit in 4 "
                               "bits (XMM16-31 unsupported)");
    uint8_t Reg = Inst.Register & 0x0F;
    Out.push_back((Reg << 4) | Win64EH::WOD_SAVE_XMM128_FAR);
    uint32_t Disp = Inst.Offset;
    Out.push_back(Disp & 0xFF);
    Out.push_back((Disp >> 8) & 0xFF);
    Out.push_back((Disp >> 16) & 0xFF);
    Out.push_back((Disp >> 24) & 0xFF);
    break;
  }
  case Win64EH::UOP_PushMachFrame: {
    // WOD_PUSH_CANONICAL_FRAME: 2 bytes, byte[0] = 3, byte[1] = type
    Out.push_back(Win64EH::WOD_PUSH_CANONICAL_FRAME);
    Out.push_back(Inst.Offset == 1 ? 1 : 0);
    break;
  }
  case Win64EH::UOP_Push2: {
    uint8_t Reg1 = Inst.Register & 0x1F;
    uint8_t Reg2 = Inst.Register2 & 0x1F;
    // Optimization: if registers are consecutive, use WOD_PUSH_CONSECUTIVE_2
    // (opcode 7, 1 byte) instead of WOD_PUSH2 (opcode 32, 2 bytes).
    if (Reg2 == Reg1 + 1) {
      // WOD_PUSH_CONSECUTIVE_2: bits [2:0] = 111b, bits [7:3] = Register
      Out.push_back((Reg1 << 3) | Win64EH::WOD_PUSH_CONSECUTIVE_2);
    } else {
      // WOD_PUSH2: 2 bytes
      // Byte 0: [5:0] = 100000b (opcode 32), [7:6] = Register1[1:0]
      // Byte 1: [2:0] = Register1[4:2], [7:3] = Register2
      Out.push_back(((Reg1 & 0x03) << 6) | Win64EH::WOD_PUSH2);
      Out.push_back(((Reg2 & 0x1F) << 3) | ((Reg1 >> 2) & 0x07));
    }
    break;
  }
  default:
    llvm_unreachable("Unsupported unwind operation for V3 encoding");
  }
}

/// Try to find Needle as a contiguous subsequence within Haystack.
/// Returns the byte offset if found, or std::nullopt.
static std::optional<uint16_t> FindInPool(ArrayRef<uint8_t> Haystack,
                                          ArrayRef<uint8_t> Needle) {
  assert(!Needle.empty() && "FindInPool called with empty Needle");
  auto It = std::search(Haystack.begin(), Haystack.end(), Needle.begin(),
                        Needle.end());
  if (It == Haystack.end())
    return std::nullopt;
  return static_cast<uint16_t>(std::distance(Haystack.begin(), It));
}

/// Validate that a WinEH::Instruction can be encoded in V3 WOD format,
/// emitting a recoverable diagnostic instead of crashing on invalid operands.
static bool ValidateV3Instruction(MCContext &Context, SMLoc Loc,
                                  const WinEH::Instruction &Inst) {
  auto Op = static_cast<Win64EH::UnwindOpcodes>(Inst.Operation);
  if (Op == Win64EH::UOP_SetFPReg) {
    if (Inst.Register > 0x0F) {
      Context.reportError(Loc,
                          "SET_FPREG frame register does not fit in 4 bits "
                          "(R16-R31 unsupported)");
      return false;
    }
  } else if (Op == Win64EH::UOP_SaveXMM128 ||
             Op == Win64EH::UOP_SaveXMM128Big) {
    if (Inst.Register > 0x0F) {
      Context.reportError(Loc,
                          "SAVE_XMM128 register does not fit in 4 bits "
                          "(XMM16-XMM31 unsupported)");
      return false;
    }
  } else if (Op == Win64EH::UOP_AllocSmall) {
    if (Inst.Offset < 8 || Inst.Offset > 128 || Inst.Offset % 8 != 0) {
      Context.reportError(
          Loc, "UOP_AllocSmall outside expected range or alignment");
      return false;
    }
  }
  return true;
}

/// Compare the relative IP offset arrays and IpOffsetOfLastInstruction of two
/// epilogs.
static bool EpilogIpOffsetsMatch(const WinEH::FrameInfo::Epilog &A,
                                 const WinEH::FrameInfo::Epilog &B,
                                 const MCAssembler &Asm) {
  if (A.Instructions.size() != B.Instructions.size())
    return false;
  auto LastA = GetOptionalAbsDifference(Asm, A.End, A.Start);
  auto LastB = GetOptionalAbsDifference(Asm, B.End, B.Start);
  if (!LastA || !LastB || *LastA != *LastB)
    return false;
  for (unsigned I = 0; I < A.Instructions.size(); ++I) {
    auto OffA = GetOptionalAbsDifference(Asm, A.Instructions[I].Label, A.Start);
    auto OffB = GetOptionalAbsDifference(Asm, B.Instructions[I].Label, B.Start);
    if (!OffA || !OffB || *OffA != *OffB)
      return false;
  }
  return true;
}

/// Estimate an upper bound on `EndSym - StartSym` prior to MCAssembler layout.
/// Uses the exact difference when available and falls back to summing
/// conservative per-fragment upper bounds along the section's fragment list.
static int64_t EstimateV3UpperBoundDistance(const MCAssembler &Asm,
                                            const MCSymbol *StartSym,
                                            const MCSymbol *EndSym) {
  if (auto Exact = GetOptionalAbsDifference(Asm, EndSym, StartSym))
    return *Exact;

  const MCFragment *StartFrag = StartSym ? StartSym->getFragment() : nullptr;
  const MCFragment *EndFrag = EndSym ? EndSym->getFragment() : nullptr;
  if (!StartFrag || !EndFrag || StartFrag->getParent() != EndFrag->getParent())
    return INT64_MAX / 4;

  int64_t Bound = -static_cast<int64_t>(StartSym->getOffset());
  for (const MCFragment *F = StartFrag; F; F = F->getNext()) {
    if (F == EndFrag) {
      Bound += static_cast<int64_t>(EndSym->getOffset());
      return Bound;
    }
    MCFragment::FragmentType Kind = F->getKind();
    if (Kind == MCFragment::FT_Data) {
      Bound += static_cast<int64_t>(F->getSize());
    } else if (Kind == MCFragment::FT_Relaxable) {
      Bound += static_cast<int64_t>(F->getFixedSize()) +
               static_cast<int64_t>(std::max<size_t>(F->getVarSize(), 15));
    } else if (Kind == MCFragment::FT_Align) {
      Bound += static_cast<int64_t>(F->getFixedSize()) +
               static_cast<int64_t>(F->getAlignment().value());
    } else if (Kind == MCFragment::FT_PrefAlign) {
      Bound += static_cast<int64_t>(F->getFixedSize()) +
               static_cast<int64_t>(F->getPrefAlignPreferred().value());
    } else if (Kind == MCFragment::FT_Fill) {
      const auto &FF = cast<MCFillFragment>(*F);
      int64_t Count = 0;
      if (!FF.getNumValues().evaluateAsAbsolute(Count, Asm) || Count < 0)
        return INT64_MAX / 4;
      Bound += static_cast<int64_t>(FF.getFixedSize()) +
               Count * static_cast<int64_t>(FF.getValueSize());
    } else if (Kind == MCFragment::FT_Nops) {
      const auto &NF = cast<MCNopsFragment>(*F);
      Bound += static_cast<int64_t>(NF.getFixedSize()) + NF.getNumBytes();
    } else if (Kind == MCFragment::FT_LEB) {
      Bound += static_cast<int64_t>(F->getFixedSize()) + 10;
    } else {
      return INT64_MAX / 4;
    }
  }
  return INT64_MAX / 4;
}

namespace {
struct V3EpilogEmitInfo {
  const WinEH::FrameInfo::Epilog *Epilog = nullptr;
  SmallVector<uint8_t, 32> WODBytes;
  uint16_t FirstOp = 0;
  uint8_t NumberOfOps = 0;
  bool Inherited = false;
  bool NeedsLarge = false; // EPILOG_INFO_LARGE needed for this epilog
};

struct V3PreparedFragment {
  SmallVector<uint8_t, 64> WODPool;
  SmallVector<std::pair<const MCSymbol *, const MCSymbol *>, 16> PrologIpLabels;
  SmallVector<V3EpilogEmitInfo, 8> EpilogInfos;
  unsigned PrologOpCount = 0;
  bool NeedsLargeProlog = false;
  unsigned TotalPayloadBytes = 0;
};
} // namespace

/// Prepare all V3 UNWIND_INFO metadata (WOD pool, prolog/epilog IP offsets,
/// inheritance, and payload size) for one fragment without emitting bytes.
static V3PreparedFragment PrepareV3FragmentPayload(
    const WinEH::FrameInfo *Info, const MCAssembler &Asm, bool HasProlog,
    ArrayRef<const WinEH::FrameInfo::Epilog *> Epilogs) {
  V3PreparedFragment Prep;

  // --- Build prolog WOD pool and IP offset label pairs (body-to-entry) ---
  if (HasProlog) {
    for (auto It = Info->Instructions.rbegin(); It != Info->Instructions.rend();
         ++It)
      Win64EH::EncodeWOD(*It, Prep.WODPool);

    Prep.PrologOpCount = Info->Instructions.size();
    if (Prep.PrologOpCount > 31) {
      reportFatalUsageError(
          "Too many prolog unwind codes for V3 encoding. Maximum "
          "is 31. This function has " +
          Twine(Prep.PrologOpCount));
    }
    for (auto It = Info->Instructions.rbegin(); It != Info->Instructions.rend();
         ++It)
      Prep.PrologIpLabels.push_back({It->Label, Info->Begin});

    // --- Determine if UNW_FLAG_LARGE is needed for the prolog ---
    if (Info->PrologEnd) {
      auto MaybePrologSize =
          GetOptionalAbsDifference(Asm, Info->PrologEnd, Info->Begin);
      if (MaybePrologSize) {
        if (*MaybePrologSize < 0)
          reportFatalUsageError("Negative SizeOfProlog in V3 unwind info");
        if (*MaybePrologSize > UINT16_MAX)
          reportFatalUsageError(
              "SizeOfProlog exceeds 16-bit range for V3 unwind info");
        Prep.NeedsLargeProlog = (*MaybePrologSize > 255);
      } else {
        Prep.NeedsLargeProlog = true; // Can't measure -> be conservative
      }
    }
    for (auto &[InstLabel, BeginLabel] : Prep.PrologIpLabels) {
      if (Prep.NeedsLargeProlog)
        break;
      auto MaybeOffset = GetOptionalAbsDifference(Asm, InstLabel, BeginLabel);
      if (MaybeOffset) {
        if (*MaybeOffset < 0)
          reportFatalUsageError("Negative prolog IP offset in V3 unwind info");
        if (*MaybeOffset > UINT16_MAX)
          reportFatalUsageError(
              "Prolog IP offset exceeds 16-bit range for V3 unwind info");
        Prep.NeedsLargeProlog = (*MaybeOffset > 255);
      } else {
        Prep.NeedsLargeProlog = true; // Can't measure -> be conservative
      }
    }
  }

  // --- Per-epilog data preparation ---
  for (const WinEH::FrameInfo::Epilog *EpilogPtr : Epilogs) {
    const auto &Epilog = *EpilogPtr;
    V3EpilogEmitInfo EI;
    EI.Epilog = EpilogPtr;
    EI.NumberOfOps = Epilog.Instructions.size();
    if (EI.NumberOfOps > 31)
      reportFatalUsageError(
          "Too many epilog unwind codes for V3 encoding. Maximum "
          "is 31. This epilog has " +
          Twine(EI.NumberOfOps));

    // Determine if EPILOG_INFO_LARGE is needed.
    auto MaybeLastInstOfs =
        GetOptionalAbsDifference(Asm, Epilog.End, Epilog.Start);
    if (MaybeLastInstOfs) {
      if (*MaybeLastInstOfs < 0)
        reportFatalUsageError(
            "Negative IpOffsetOfLastInstruction in V3 unwind info");
      if (*MaybeLastInstOfs > UINT16_MAX)
        reportFatalUsageError(
            "IpOffsetOfLastInstruction exceeds 16-bit range for "
            "V3 unwind info");
      EI.NeedsLarge = (*MaybeLastInstOfs > 255);
    } else {
      EI.NeedsLarge = true; // Can't measure -> be conservative
    }

    for (const auto &EpiInst : Epilog.Instructions) {
      if (EI.NeedsLarge)
        break;
      auto MaybeOffset =
          GetOptionalAbsDifference(Asm, EpiInst.Label, Epilog.Start);
      if (MaybeOffset) {
        if (*MaybeOffset < 0)
          reportFatalUsageError("Negative epilog IP offset in V3 unwind info");
        if (*MaybeOffset > UINT16_MAX)
          reportFatalUsageError(
              "Epilog IP offset exceeds 16-bit range for V3 unwind info");
        EI.NeedsLarge = (*MaybeOffset > 255);
      } else {
        EI.NeedsLarge = true; // Can't measure -> be conservative
      }
    }

    // Encode this epilog's WODs (forward order: body-to-terminator).
    for (const auto &Inst : Epilog.Instructions)
      Win64EH::EncodeWOD(Inst, EI.WODBytes);

    // Pool sharing: try to re-use existing bytes in the pool rather than
    // appending.
    if (auto Offset = FindInPool(Prep.WODPool, EI.WODBytes)) {
      EI.FirstOp = *Offset;
    } else {
      EI.FirstOp = Prep.WODPool.size();
      Prep.WODPool.append(EI.WODBytes.begin(), EI.WODBytes.end());
    }

    Prep.EpilogInfos.push_back(std::move(EI));
  }

  // V3 epilog offsets are always encoded tail-relative in descending address
  // order ("descending from tail").
  std::reverse(Prep.EpilogInfos.begin(), Prep.EpilogInfos.end());

  // --- Inheritance decisions ---
  // Per the V3 spec, an epilog descriptor with NumberOfOps == 0 inherits its
  // effective NumberOfOps, FirstOp, IpOffsetOfLastInstruction, and IP offset
  // array from the first preceding descriptor with NumberOfOps != 0 (the
  // "base"). EpilogIpOffsetsMatch checks both IpOffsetOfLastInstruction and
  // every relative IP offset, which guarantees NeedsLarge matches too.
  for (unsigned I = 1, Base = 0; I < Prep.EpilogInfos.size(); ++I) {
    auto &BaseEI = Prep.EpilogInfos[Base];
    auto &Curr = Prep.EpilogInfos[I];
    if (Curr.FirstOp == BaseEI.FirstOp &&
        Curr.NumberOfOps == BaseEI.NumberOfOps &&
        EpilogIpOffsetsMatch(*Curr.Epilog, *BaseEI.Epilog, Asm)) {
      assert(Curr.NeedsLarge == BaseEI.NeedsLarge &&
             "NeedsLarge must follow from matching FirstOp, NumberOfOps, "
             "IpOffsetOfLastInstruction, and IP offsets");
      Curr.Inherited = true;
    } else {
      Base = I; // Curr is a full descriptor; it becomes the new base.
    }
  }

  // --- Compute payload sizes ---
  unsigned PrologIpEntrySize = Prep.NeedsLargeProlog ? 2 : 1;
  unsigned EpilogDescBytes = 0;
  for (const auto &EI : Prep.EpilogInfos) {
    if (EI.Inherited) {
      EpilogDescBytes += 3;
    } else if (EI.NeedsLarge) {
      // EPILOG_INFO_V3 (3) + EPILOG_INFO_LARGE_EX_V3 (4) + IP offsets (N*2)
      EpilogDescBytes += 7 + EI.NumberOfOps * 2;
    } else {
      // EPILOG_INFO_V3 (3) + EPILOG_INFO_EX_V3 (3) + IP offsets (N*1)
      EpilogDescBytes += 6 + EI.NumberOfOps;
    }
  }

  unsigned PrologIpBytes = Prep.PrologOpCount * PrologIpEntrySize;
  unsigned WODPoolBytes = Prep.WODPool.size();
  unsigned LargeHeaderBytes = Prep.NeedsLargeProlog ? 1 : 0;
  Prep.TotalPayloadBytes =
      LargeHeaderBytes + PrologIpBytes + EpilogDescBytes + WODPoolBytes;
  return Prep;
}

/// Emit one prepared V3 UNWIND_INFO fragment and return its .xdata symbol.
static MCSymbol *EmitUnwindInfoV3Fragment(
    MCStreamer &Streamer, const WinEH::FrameInfo *Info,
    const V3PreparedFragment &Prep, bool HasProlog, const MCSymbol *FragEndSym,
    const V3FragmentRange *ChainedRange) {
  MCContext &Context = Streamer.getContext();
  MCObjectStreamer *OS = static_cast<MCObjectStreamer *>(&Streamer);
  const MCAssembler &Asm = OS->getAssembler();

  if (Prep.EpilogInfos.size() > 7)
    reportFatalUsageError("Too many epilogs for V3 encoding. Maximum is 7."
                          " This function has " +
                          Twine(Prep.EpilogInfos.size()));
  if (Prep.TotalPayloadBytes > 255 * 2) {
    reportFatalUsageError("Too much unwind info for V3 encoding. Maximum is "
                          "510 bytes. This function has " +
                          Twine(Prep.TotalPayloadBytes));
  }
  uint8_t PayloadWords = (Prep.TotalPayloadBytes + 1) / 2;

  MCSymbol *Label = Context.createTempSymbol();
  Streamer.emitValueToAlignment(Align(4));
  Streamer.emitLabel(Label);

  // --- Emit header (4 bytes, or 5 when UNW_FLAG_LARGE) ---
  uint8_t Flags = 0;
  bool HasChained = (ChainedRange != nullptr) ||
                    (HasProlog && Info->ChainedParent != nullptr);
  if (HasChained) {
    Flags |= Win64EH::UNW_ChainInfo;
  } else if (HasProlog) {
    if (Info->HandlesUnwind)
      Flags |= Win64EH::UNW_TerminateHandler;
    if (Info->HandlesExceptions)
      Flags |= Win64EH::UNW_ExceptionHandler;
  }
  if (Prep.NeedsLargeProlog)
    Flags |= Win64EH::UNW_FlagLarge;

  // Byte 0: (Flags << 3) | Version(3)
  Streamer.emitInt8((Flags << 3) | 3);

  // Byte 1: SizeOfProlog (low byte, or full 8-bit value when not LARGE)
  if (HasProlog && Info->PrologEnd) {
    if (Prep.NeedsLargeProlog) {
      auto MaybePrologSize =
          GetOptionalAbsDifference(Asm, Info->PrologEnd, Info->Begin);
      if (MaybePrologSize) {
        Streamer.emitInt8(*MaybePrologSize & 0xFF);
      } else {
        EmitAbsDifference(Streamer, Info->PrologEnd, Info->Begin);
      }
    } else {
      EmitAbsDifference(Streamer, Info->PrologEnd, Info->Begin);
    }
  } else {
    Streamer.emitInt8(0);
  }

  // Byte 2: PayloadWords
  Streamer.emitInt8(PayloadWords);

  // Byte 3: (NumberOfEpilogs << 5) | NumberOfPrologOps
  uint8_t NumberOfEpilogs = Prep.EpilogInfos.size();
  Streamer.emitInt8((NumberOfEpilogs << 5) | (Prep.PrologOpCount & 0x1F));

  // Byte 4 (LARGE only): SizeOfPrologHighByte
  if (Prep.NeedsLargeProlog) {
    if (HasProlog && Info->PrologEnd) {
      auto MaybePrologSize =
          GetOptionalAbsDifference(Asm, Info->PrologEnd, Info->Begin);
      if (MaybePrologSize) {
        Streamer.emitInt8((*MaybePrologSize >> 8) & 0xFF);
      } else {
        const MCExpr *Diff = MCBinaryExpr::createSub(
            MCSymbolRefExpr::create(Info->PrologEnd, Context),
            MCSymbolRefExpr::create(Info->Begin, Context), Context);
        const MCExpr *HighByte = MCBinaryExpr::createLShr(
            Diff, MCConstantExpr::create(8, Context), Context);
        Streamer.emitValue(HighByte, 1);
      }
    } else {
      Streamer.emitInt8(0);
    }
  }

  // --- Emit prolog IP offsets (8-bit or 16-bit) ---
  for (auto &[InstLabel, BeginLabel] : Prep.PrologIpLabels) {
    if (Prep.NeedsLargeProlog)
      EmitAbsDifference16(Streamer, InstLabel, BeginLabel);
    else
      EmitAbsDifference(Streamer, InstLabel, BeginLabel);
  }

  // --- Emit epilog descriptors ---
  const MCSymbol *PrevEpilogStart = nullptr;
  [[maybe_unused]] uint8_t BaseEpiFlags = 0;
  for (const auto &EI : Prep.EpilogInfos) {
    const auto &Epilog = *EI.Epilog;

    uint8_t EpiFlags = 0;
    if (EI.NeedsLarge)
      EpiFlags |= Win64EH::EPILOG_INFO_LARGE;
    assert((!EI.Inherited || (EpiFlags & 0x03) == (BaseEpiFlags & 0x03)) &&
           "inherited epilog must replicate base descriptor's flags bits 0-1");
    if (!EI.Inherited)
      BaseEpiFlags = EpiFlags;
    uint8_t EpiNumOps = EI.Inherited ? 0 : EI.NumberOfOps;
    Streamer.emitInt8((EpiNumOps << 3) | EpiFlags);

    // EpilogOffset: signed 16-bit, always tail-relative.
    {
      const MCExpr *EpilogOffsetExpr = MCUnwindV3EpilogOffsetTargetExpr::create(
          *Info, Epilog.Start, PrevEpilogStart, FragEndSym, Epilog.Loc,
          Context);
      OS->ensureHeadroom(2);
      OS->addFixup(EpilogOffsetExpr, FK_Data_2);
      OS->appendContents(2, 0);
    }
    PrevEpilogStart = Epilog.Start;

    if (!EI.Inherited) {
      Streamer.emitInt8(EI.FirstOp & 0xFF);
      Streamer.emitInt8((EI.FirstOp >> 8) & 0xFF);

      {
        const MCExpr *LastInstOffsetExpr = MCBinaryExpr::createSub(
            MCSymbolRefExpr::create(Epilog.End, Context),
            MCSymbolRefExpr::create(Epilog.Start, Context), Context);
        unsigned FixupSize = EI.NeedsLarge ? 2 : 1;
        OS->ensureHeadroom(FixupSize);
        OS->addFixup(LastInstOffsetExpr, EI.NeedsLarge ? FK_Data_2 : FK_Data_1);
        OS->appendContents(FixupSize, 0);
      }

      for (const auto &EpiInst : Epilog.Instructions) {
        if (EI.NeedsLarge)
          EmitAbsDifference16(Streamer, EpiInst.Label, Epilog.Start);
        else
          EmitAbsDifference(Streamer, EpiInst.Label, Epilog.Start);
      }
    }
  }

  // --- Emit WOD pool ---
  for (uint8_t B : Prep.WODPool)
    Streamer.emitInt8(B);

  // --- Pad to PayloadWords * 2 bytes ---
  if (Prep.TotalPayloadBytes % 2 != 0)
    Streamer.emitInt8(0);

  // --- Pad to 4-byte boundary before handler/chain info ---
  if (PayloadWords % 2 != 0)
    Streamer.emitInt16(0);

  // --- Emit handler/chained info (same position as V1/V2) ---
  if (ChainedRange)
    EmitV3FragmentRuntimeFunction(Streamer, *ChainedRange);
  else if (Flags & Win64EH::UNW_ChainInfo)
    EmitRuntimeFunction(Streamer, Info->ChainedParent);
  else if (Flags &
           (Win64EH::UNW_TerminateHandler | Win64EH::UNW_ExceptionHandler))
    Streamer.emitValue(
        MCSymbolRefExpr::create(Info->ExceptionHandler,
                                MCSymbolRefExpr::VK_COFF_IMGREL32, Context),
        4);
  else if (PayloadWords == 0) {
    // Minimum size: pad to 8 bytes total.
    Streamer.emitInt32(0);
  }

  return Label;
}

/// Emit V3 UNWIND_INFO for a single frame. When SplitOut is non-null and the
/// frame has >7 epilogs, epilog offsets exceeding signed 16-bit range (>32 KB),
/// or >510 payload bytes, automatically partitions the frame into chained
/// RUNTIME_FUNCTION fragments (matching ml64 /unwindv3).
///
/// When EmitFirstOnly is true (invoked eagerly from .seh_handlerdata), emits
/// only Fragment 0 (carrying the prolog, exception handler, and inline handler
/// data) and, if additional fragments are needed, records Fragment 0 in
/// Info->Segments and the next epilog index in Info->NextSegmentToEmit so
/// UnwindEmitter::Emit() can emit the chained continuation fragments 1..N.
/// When ResumeContinuation is true (invoked from UnwindEmitter::Emit() after
/// EmitFirstOnly), seeds SplitOut with Fragment 0 from Info->Segments and emits
/// the remaining chained continuation fragments.
static void EmitUnwindInfoV3(
    MCStreamer &Streamer, WinEH::FrameInfo *Info,
    SmallVectorImpl<V3FragmentRange> *SplitOut = nullptr,
    const V3FragmentRange *ParentChainedRange = nullptr,
    bool EmitFirstOnly = false, bool ResumeContinuation = false) {
  assert((ResumeContinuation ? Info->Symbol != nullptr : !Info->Symbol) &&
         "unexpected UNWIND_INFO symbol state");

  MCContext &Context = Streamer.getContext();
  MCObjectStreamer *OS = static_cast<MCObjectStreamer *>(&Streamer);
  const MCAssembler &Asm = OS->getAssembler();

  // Validate all prolog and epilog instructions up front so invalid 5-bit
  // registers in 4-bit WOD fields produce clean diagnostics instead of
  // crashing inside EncodeWOD.
  bool Valid = true;
  if (!ResumeContinuation) {
    for (const auto &Inst : Info->Instructions)
      Valid &= ValidateV3Instruction(Context, Info->FunctionLoc, Inst);
  }
  SmallVector<const WinEH::FrameInfo::Epilog *, 8> AllEpilogs;
  for (const auto &[EpilogSym, Epilog] : Info->EpilogMap) {
    if (Epilog.Instructions.empty())
      continue;
    if (!ResumeContinuation) {
      for (const auto &Inst : Epilog.Instructions)
        Valid &= ValidateV3Instruction(Context, Epilog.Loc, Inst);
    }
    AllEpilogs.push_back(&Epilog);
  }
  if (!Valid) {
    MCSymbol *Sym = Context.createTempSymbol();
    Streamer.emitLabel(Sym);
    Info->Symbol = Sym;
    return;
  }

  constexpr int64_t MaxEpilogDelta = 32768; // -INT16_MIN
  constexpr unsigned MaxPayloadBytes = 255 * 2;
  constexpr size_t MaxEpilogsPerFragment = 7;

  const MCSymbol *EndSym = Info->End ? Info->End : Info->FuncletOrFuncEnd;

  if (!ResumeContinuation) {
    // Check whether the whole frame fits into a single V3 fragment.
    bool CanEmitSingle =
        (!SplitOut && !EmitFirstOnly) || !Info->Begin || !EndSym ||
        AllEpilogs.empty();
    if (!CanEmitSingle) {
      bool FitsCountAndRange = AllEpilogs.size() <= MaxEpilogsPerFragment;
      if (FitsCountAndRange && !AllEpilogs.empty()) {
        if (EstimateV3UpperBoundDistance(Asm, AllEpilogs.back()->Start,
                                         EndSym) > MaxEpilogDelta)
          FitsCountAndRange = false;
        for (size_t I = 0; FitsCountAndRange && I + 1 < AllEpilogs.size();
             ++I) {
          if (EstimateV3UpperBoundDistance(Asm, AllEpilogs[I]->Start,
                                           AllEpilogs[I + 1]->Start) >
              MaxEpilogDelta)
            FitsCountAndRange = false;
        }
      }
      if (FitsCountAndRange) {
        V3PreparedFragment Prep = PrepareV3FragmentPayload(
            Info, Asm, /*HasProlog=*/true, AllEpilogs);
        if (Prep.TotalPayloadBytes <= MaxPayloadBytes) {
          Info->Symbol = EmitUnwindInfoV3Fragment(
              Streamer, Info, Prep, /*HasProlog=*/true, /*FragEndSym=*/nullptr,
              ParentChainedRange);
          return;
        }
      }
    } else {
      V3PreparedFragment Prep =
          PrepareV3FragmentPayload(Info, Asm, /*HasProlog=*/true, AllEpilogs);
      Info->Symbol = EmitUnwindInfoV3Fragment(
          Streamer, Info, Prep, /*HasProlog=*/true, /*FragEndSym=*/nullptr,
          ParentChainedRange);
      return;
    }
  }

  // Automatic chained fragment splitting: partition AllEpilogs into contiguous
  // fragments, with Fragment 0 carrying the prolog (and exception handler +
  // inline handler data, if any) and subsequent fragments chaining to
  // Fragment 0 via UNW_ChainInfo.
  //
  // FrameHandler4 (FuncInfo4) encodes IP-to-state deltas and non-RVA
  // continuations relative to each .pdata fragment's StartAddress, so an
  // unannounced MC-only chained split that WinException did not record in
  // SeparatedIPToStateMap would silently corrupt C++ EH state lookup at
  // runtime. Diagnose instead of emitting broken metadata.
  if (!ResumeContinuation) {
    const WinEH::FrameInfo *RootInfo = Info;
    while (RootInfo->ChainedParent)
      RootInfo = RootInfo->ChainedParent;
    if (RootInfo->ExceptionHandler) {
      StringRef HandlerName = RootInfo->ExceptionHandler->getName();
      if (HandlerName == "__CxxFrameHandler4" ||
          HandlerName == "__GSHandlerCheck_EH4") {
        Context.reportError(
            Info->FunctionLoc,
            "Unwind v3 MC-level chained split is incompatible with "
            "__CxxFrameHandler4 metadata in " +
                Info->Function->getName());
        MCSymbol *Sym = Context.createTempSymbol();
        Streamer.emitLabel(Sym);
        Info->Symbol = Sym;
        return;
      }
    }
  }
  const MCSymbol *CurBeginSym = Info->Begin;
  size_t Idx = 0;

  if (ResumeContinuation) {
    assert(SplitOut && !Info->Segments.empty() &&
           "missing deferred Fragment 0 state");
    const WinEH::FrameInfo::Segment &Seg0 = Info->Segments.front();
    SplitOut->push_back({Info->Begin, Seg0.BeginSym, Seg0.EndSym, Seg0.Symbol});
    CurBeginSym = Seg0.EndSym;
    Idx = Info->NextSegmentToEmit;
  }

  while (Idx < AllEpilogs.size()) {
    bool IsFirst = !ResumeContinuation && (!SplitOut || SplitOut->empty());
    size_t MaxTake = std::min(AllEpilogs.size() - Idx, MaxEpilogsPerFragment);
    size_t Take = 0;
    V3PreparedFragment BestPrep;

    for (size_t Count = 1; Count <= MaxTake; ++Count) {
      if (Count > 1) {
        const auto *PrevEp = AllEpilogs[Idx + Count - 2];
        const auto *CurrEp = AllEpilogs[Idx + Count - 1];
        if (EstimateV3UpperBoundDistance(Asm, PrevEp->Start, CurrEp->Start) >
            MaxEpilogDelta)
          break;
      }
      ArrayRef<const WinEH::FrameInfo::Epilog *> Slice(AllEpilogs.data() + Idx,
                                                       Count);
      V3PreparedFragment Cand =
          PrepareV3FragmentPayload(Info, Asm, /*HasProlog=*/IsFirst, Slice);
      if (Cand.TotalPayloadBytes > MaxPayloadBytes)
        break;
      BestPrep = std::move(Cand);
      Take = Count;
    }

    const V3FragmentRange *ChainTarget =
        IsFirst ? ParentChainedRange : &SplitOut->front();

    if (Take == 0) {
      if (!IsFirst) {
        reportFatalUsageError("Too much unwind info for V3 encoding. Maximum "
                              "is 510 bytes.");
      }
      // Prolog alone + first epilog exceeded 510 bytes: emit Fragment 0 with
      // the prolog and 0 epilogs ending at the start of AllEpilogs[0].
      V3PreparedFragment PrologOnly =
          PrepareV3FragmentPayload(Info, Asm, /*HasProlog=*/true, {});
      const MCSymbol *FragEndSym = AllEpilogs[0]->Start;
      MCSymbol *XDataSym = EmitUnwindInfoV3Fragment(
          Streamer, Info, PrologOnly, /*HasProlog=*/true, FragEndSym,
          ChainTarget);
      Info->Symbol = XDataSym;
      if (EmitFirstOnly) {
        WinEH::FrameInfo::Segment Seg0(/*Offset=*/0, /*Length=*/0,
                                       /*HasProlog=*/true);
        Seg0.Symbol = XDataSym;
        Seg0.BeginSym = CurBeginSym;
        Seg0.EndSym = FragEndSym;
        Info->Segments.push_back(std::move(Seg0));
        Info->NextSegmentToEmit = 0;
        return;
      }
      SplitOut->push_back({Info->Begin, CurBeginSym, FragEndSym, XDataSym});
      CurBeginSym = FragEndSym;
      continue;
    }

    size_t EndIdx = Idx + Take;
    const WinEH::FrameInfo::Epilog *LastEp = AllEpilogs[EndIdx - 1];
    const MCSymbol *NextBound =
        EndIdx < AllEpilogs.size() ? AllEpilogs[EndIdx]->Start : EndSym;
    const MCSymbol *FragEndSym = nullptr;

    if (EstimateV3UpperBoundDistance(Asm, LastEp->Start, NextBound) <=
        MaxEpilogDelta) {
      FragEndSym = NextBound;
    } else if (LastEp->AfterTerminator &&
               EstimateV3UpperBoundDistance(Asm, LastEp->Start,
                                            LastEp->AfterTerminator) <=
                   MaxEpilogDelta) {
      FragEndSym = LastEp->AfterTerminator;
    } else {
      FragEndSym = LastEp->End;
    }

    MCSymbol *XDataSym = EmitUnwindInfoV3Fragment(
        Streamer, Info, BestPrep, /*HasProlog=*/IsFirst, FragEndSym,
        ChainTarget);
    if (IsFirst)
      Info->Symbol = XDataSym;
    if (EmitFirstOnly) {
      WinEH::FrameInfo::Segment Seg0(/*Offset=*/0, /*Length=*/0,
                                     /*HasProlog=*/true);
      Seg0.Symbol = XDataSym;
      Seg0.BeginSym = CurBeginSym;
      Seg0.EndSym = FragEndSym;
      Info->Segments.push_back(std::move(Seg0));
      Info->NextSegmentToEmit = EndIdx;
      return;
    }
    SplitOut->push_back({Info->Begin, CurBeginSym, FragEndSym, XDataSym});

    CurBeginSym = FragEndSym;
    Idx = EndIdx;
  }

  // If the last epilog ended >32 KB before EndSym, emit a final trailing
  // chained fragment covering [CurBegin, EndSym) with 0 epilogs.
  if (CurBeginSym != EndSym) {
    V3PreparedFragment EmptyPrep =
        PrepareV3FragmentPayload(Info, Asm, /*HasProlog=*/false, {});
    const V3FragmentRange *ChainTarget =
        SplitOut->empty() ? ParentChainedRange : &SplitOut->front();
    MCSymbol *XDataSym = EmitUnwindInfoV3Fragment(
        Streamer, Info, EmptyPrep, /*HasProlog=*/false, EndSym, ChainTarget);
    SplitOut->push_back({Info->Begin, CurBeginSym, EndSym, XDataSym});
    if (!Info->Symbol)
      Info->Symbol = XDataSym;
  }
}

static void EmitUnwindInfo(MCStreamer &streamer, WinEH::FrameInfo *info) {
  // If this UNWIND_INFO already has a symbol, it's already been emitted.
  if (info->Symbol)
    return;

  // V3 has a completely different binary layout; dispatch to separate emitter.
  if (info->Version == 3) {
    EmitUnwindInfoV3(streamer, info);
    return;
  }

  // UOP_Push2 is V3-only and cannot be encoded in V1/V2. Detect this early
  // (before counting codes) so the error is reported cleanly. This is
  // reachable from hand-written .s if `.seh_push2regs` is followed by a
  // per-function `.seh_unwindversion 1` or `2` downgrade.
  for (const auto &Inst : info->Instructions) {
    if (Inst.Operation == Win64EH::UOP_Push2) {
      streamer.getContext().reportError(
          SMLoc(), "UOP_Push2 (PUSH2 with two registers) requires V3 unwind "
                   "info. Use `.seh_unwindversion 3`.");
      // Mark the frame as emitted (with no UNWIND_INFO) and bail so we don't
      // emit malformed bytes or hit a downstream assertion.
      info->Symbol = streamer.getContext().createTempSymbol();
      return;
    }
  }

  MCContext &context = streamer.getContext();
  MCObjectStreamer *OS = (MCObjectStreamer *)(&streamer);
  MCSymbol *Label = context.createTempSymbol();

  streamer.emitValueToAlignment(Align(4));
  streamer.emitLabel(Label);
  info->Symbol = Label;

  size_t numCodes = CountOfUnwindCodes(info->Instructions);
  bool LastEpilogIsAtEnd = false;
  bool AddPaddingEpilogCode = false;
  uint8_t EpilogSize = 0;
  bool EnableUnwindV2 = (info->Version >= 2) && !info->EpilogMap.empty();
  if (EnableUnwindV2) {
    auto &LastEpilog = info->EpilogMap.back().second;

    // Calculate the size of the epilogs. Note that we +1 to the size so that
    // the terminator instruction is also included in the epilog (the Windows
    // unwinder does a simple range check versus the current instruction pointer
    // so, although there are terminators that are large than 1 byte, the
    // starting address of the terminator instruction will always be considered
    // inside the epilog).
    assert(
        LastEpilog.UnwindV2Start &&
        "If unwind v2 is enabled, epilog must have a unwind v2 start marker");
    assert(LastEpilog.End && "Epilog must have an end");
    auto MaybeSize = GetOptionalAbsDifference(
        OS->getAssembler(), LastEpilog.End, LastEpilog.UnwindV2Start);
    if (!MaybeSize) {
      context.reportError(LastEpilog.Loc,
                          "Failed to evaluate epilog size for Unwind v2 in " +
                              info->Function->getName());
      return;
    }
    assert(*MaybeSize >= 0);
    if (*MaybeSize >= (int64_t)UINT8_MAX) {
      context.reportError(LastEpilog.Loc,
                          "Epilog size is too large for Unwind v2 in " +
                              info->Function->getName());
      return;
    }
    EpilogSize = *MaybeSize + 1;

    // If the last epilog is at the end of the function, we can use a special
    // encoding for it. Because of our +1 trick for the size, this will only
    // work where that final terminator instruction is 1 byte long.
    // NOTE: At the point where the unwind info is emitted, the function may not
    // have ended yet (e.g., if there is EH Handler Data), so assume that we
    // aren't at the end (since we can't calculate it).
    if (info->End) {
      auto LastEpilogToFuncEnd = GetOptionalAbsDifference(
          OS->getAssembler(), info->End, LastEpilog.UnwindV2Start);
      LastEpilogIsAtEnd = (LastEpilogToFuncEnd == EpilogSize);
    }

    // If we have an odd number of epilog codes, we need to add a padding code.
    size_t numEpilogCodes =
        info->EpilogMap.size() + (LastEpilogIsAtEnd ? 0 : 1);
    if ((numEpilogCodes % 2) != 0) {
      AddPaddingEpilogCode = true;
      numEpilogCodes++;
    }

    // Too many epilogs to handle.
    if (numCodes + numEpilogCodes > UINT8_MAX) {
      context.reportError(info->FunctionLoc,
                          "Too many unwind codes with Unwind v2 enabled in " +
                              info->Function->getName());
      return;
    }

    numCodes += numEpilogCodes;
  }

  if (numCodes > UINT8_MAX) {
    context.reportError(info->FunctionLoc,
                        "Too many unwind codes in " + info->Function->getName());
    return;
  }

  // Upper 3 bits are the version number.
  uint8_t flags = info->Version;
  if (info->ChainedParent)
    flags |= Win64EH::UNW_ChainInfo << 3;
  else {
    if (info->HandlesUnwind)
      flags |= Win64EH::UNW_TerminateHandler << 3;
    if (info->HandlesExceptions)
      flags |= Win64EH::UNW_ExceptionHandler << 3;
  }
  streamer.emitInt8(flags);

  if (info->PrologEnd)
    EmitAbsDifference(streamer, info->PrologEnd, info->Begin);
  else
    streamer.emitInt8(0);

  streamer.emitInt8(numCodes);

  // Windows ntdll!RtlVirtualUnwind and CRT __GSHandlerCheckCommon read
  // FrameRegister and FrameOffset directly from the leaf (chained) UNWIND_INFO
  // header without walking UNW_FLAG_CHAININFO. Propagate any active frame
  // pointer definition from the chained parent chain so chained fragments keep
  // the right EstablisherFrame and GS cookie frame offset.
  const WinEH::FrameInfo *FrameSource = info;
  while (FrameSource && FrameSource->LastFrameInst < 0)
    FrameSource = FrameSource->ChainedParent;
  uint8_t frame = 0;
  if (FrameSource) {
    const WinEH::Instruction &frameInst =
        FrameSource->Instructions[FrameSource->LastFrameInst];
    assert(frameInst.Operation == Win64EH::UOP_SetFPReg);
    frame = (frameInst.Register & 0x0F) | (frameInst.Offset & 0xF0);
  }
  streamer.emitInt8(frame);

  // Emit the epilog instructions.
  if (EnableUnwindV2) {
    // Ensure the fixups and appended content apply to the same fragment.
    // size byte + flags byte + 2 per epilog (for the distance).
    OS->ensureHeadroom(2 + info->EpilogMap.size() * 2);

    bool IsLast = true;
    for (const auto &Epilog : llvm::reverse(info->EpilogMap)) {
      if (IsLast) {
        IsLast = false;
        uint8_t Flags = LastEpilogIsAtEnd ? 0x01 : 0;
        OS->emitInt8(EpilogSize);
        OS->emitInt8((Flags << 4) | Win64EH::UOP_Epilog);

        if (LastEpilogIsAtEnd)
          continue;
      }

      // Each epilog is emitted as a fixup, since we can't measure the distance
      // between the start of the epilog and the end of the function until
      // layout has been completed.
      auto *MCE = MCUnwindV2EpilogTargetExpr::create(*info, Epilog.second,
                                                     EpilogSize, context);
      OS->addFixup(MCE, FK_Data_2);
      OS->appendContents(2, 0);
    }
  }
  if (AddPaddingEpilogCode)
    streamer.emitInt16(Win64EH::UOP_Epilog << 8);

  // Emit unwind instructions (in reverse order). Keep info->Instructions
  // intact so chained child fragments can inspect ChainedParent's LastFrameInst.
  for (const WinEH::Instruction &inst : llvm::reverse(info->Instructions))
    EmitUnwindCode(streamer, info->Begin, inst);

  // For alignment purposes, the instruction array will always have an even
  // number of entries, with the final entry potentially unused (in which case
  // the array will be one longer than indicated by the count of unwind codes
  // field).
  if (numCodes & 1) {
    streamer.emitInt16(0);
  }

  if (flags & (Win64EH::UNW_ChainInfo << 3))
    EmitRuntimeFunction(streamer, info->ChainedParent);
  else if (flags &
           ((Win64EH::UNW_TerminateHandler|Win64EH::UNW_ExceptionHandler) << 3))
    streamer.emitValue(MCSymbolRefExpr::create(info->ExceptionHandler,
                                              MCSymbolRefExpr::VK_COFF_IMGREL32,
                                              context), 4);
  else if (numCodes == 0) {
    // The minimum size of an UNWIND_INFO struct is 8 bytes. If we're not
    // a chained unwind info, if there is no handler, and if there are fewer
    // than 2 slots used in the unwind code array, we have to pad to 8 bytes.
    streamer.emitInt32(0);
  }
}

bool MCUnwindV2EpilogTargetExpr::evaluateAsRelocatableImpl(
    MCValue &Res, const MCAssembler *Asm) const {
  // Calculate the offset to this epilog, and validate it's within the allowed
  // range.
  auto Offset = GetOptionalAbsDifference(*Asm, FrameInfo.End, UnwindV2Start);
  if (!Offset) {
    Asm->getContext().reportError(
        Loc, "Failed to evaluate epilog offset for Unwind v2 in " +
                 FrameInfo.Function->getName());
    return false;
  }
  assert(*Offset > 0);
  constexpr uint16_t MaxEpilogOffset = 0x0fff;
  if (*Offset > MaxEpilogOffset) {
    Asm->getContext().reportError(
        Loc, "Epilog offset is too large for Unwind v2 in " +
                 FrameInfo.Function->getName());
    return false;
  }

  // Validate that all epilogs are the same size.
  auto Size = GetOptionalAbsDifference(*Asm, EpilogEnd, UnwindV2Start);
  if (Size != (EpilogSize - 1)) {
    Asm->getContext().reportError(
        Loc, "Size of this epilog does not match size of last epilog in " +
                 FrameInfo.Function->getName());
    return false;
  }

  auto HighBits = *Offset >> 8;
  Res = MCValue::get((HighBits << 12) | (Win64EH::UOP_Epilog << 8) |
                     (*Offset & 0xFF));
  return true;
}

bool MCUnwindV3EpilogOffsetTargetExpr::evaluateAsRelocatableImpl(
    MCValue &Res, const MCAssembler *Asm) const {
  // The first epilog descriptor is encoded relative to the fragment tail (the
  // first byte past the end of the fragment); subsequent descriptors are
  // encoded relative to the previous epilog's start. Both bases yield a
  // non-positive offset, as required by the V3 "same sign" rule.
  const MCSymbol *Base = PrevEpilogStart
                             ? PrevEpilogStart
                             : (FragEnd ? FragEnd : FrameInfo.End);
  if (!Base) {
    Asm->getContext().reportError(
        Loc, "Missing fragment end for V3 epilog offset in " +
                 FrameInfo.Function->getName());
    return false;
  }

  auto Offset = GetOptionalAbsDifference(*Asm, EpilogStart, Base);
  if (!Offset) {
    Asm->getContext().reportError(
        Loc, "Failed to evaluate epilog offset for V3 unwind info in " +
                 FrameInfo.Function->getName());
    return false;
  }
  if (*Offset < INT16_MIN || *Offset > INT16_MAX) {
    Asm->getContext().reportError(
        Loc, "Epilog offset " + Twine(*Offset) +
                 " out of signed 16-bit range for V3 encoding in " +
                 FrameInfo.Function->getName());
    return false;
  }

  Res = MCValue::get(*Offset);
  return true;
}

void llvm::Win64EH::UnwindEmitter::Emit(MCStreamer &Streamer) const {
  DenseMap<const WinEH::FrameInfo *, SmallVector<V3FragmentRange, 4>>
      SplitFragments;

  // Emit the unwind info structs first.
  for (const auto &CFI : Streamer.getWinFrameInfos()) {
    MCSection *XData = Streamer.getAssociatedXDataSection(CFI->TextSection);
    Streamer.switchSection(XData);
    if (CFI->Version == 3 && !CFI->Symbol) {
      SmallVector<V3FragmentRange, 4> Frags;
      const V3FragmentRange *ParentRange = nullptr;
      if (CFI->ChainedParent) {
        auto It = SplitFragments.find(CFI->ChainedParent);
        if (It != SplitFragments.end() && !It->second.empty())
          ParentRange = &It->second.front();
      }
      EmitUnwindInfoV3(Streamer, CFI.get(), &Frags, ParentRange);
      if (!Frags.empty())
        SplitFragments[CFI.get()] = std::move(Frags);
    } else if (CFI->Version == 3 && CFI->Symbol && !CFI->Segments.empty()) {
      // Fragment 0 was emitted eagerly on .seh_handlerdata; emit chained
      // continuation fragments 1..N now that Info->End is known.
      SmallVector<V3FragmentRange, 4> Frags;
      EmitUnwindInfoV3(Streamer, CFI.get(), &Frags,
                       /*ParentChainedRange=*/nullptr,
                       /*EmitFirstOnly=*/false, /*ResumeContinuation=*/true);
      if (!Frags.empty())
        SplitFragments[CFI.get()] = std::move(Frags);
    } else {
      ::EmitUnwindInfo(Streamer, CFI.get());
    }
  }

  // Now emit RUNTIME_FUNCTION entries.
  for (const auto &CFI : Streamer.getWinFrameInfos()) {
    MCSection *PData = Streamer.getAssociatedPDataSection(CFI->TextSection);
    Streamer.switchSection(PData);
    auto It = SplitFragments.find(CFI.get());
    if (It != SplitFragments.end()) {
      for (const auto &Range : It->second)
        EmitV3FragmentRuntimeFunction(Streamer, Range);
    } else {
      EmitRuntimeFunction(Streamer, CFI.get());
    }
  }
}

void llvm::Win64EH::UnwindEmitter::EmitUnwindInfo(MCStreamer &Streamer,
                                                  WinEH::FrameInfo *info,
                                                  bool HandlerData) const {
  // Defer V3 emission without handler data to Emit() so frames exceeding
  // single-fragment limits (>7 epilogs, >32KB offset, >510B payload) can be
  // automatically split into chained RUNTIME_FUNCTION fragments.
  if (info->Version == 3 && !HandlerData)
    return;

  if (info->Version == 3 && HandlerData && !info->Symbol) {
    // Capture the current end of code in TextSection before switching to .xdata
    // so we can detect >32 KB epilog-to-end distances and split Fragment 0
    // eagerly while deferring chained continuation fragments 1..N to Emit().
    if (!info->End && !info->FuncletOrFuncEnd) {
      Streamer.switchSection(info->TextSection);
      info->FuncletOrFuncEnd = Streamer.emitCFILabel();
    }
    MCSection *XData = Streamer.getAssociatedXDataSection(info->TextSection);
    Streamer.switchSection(XData);
    EmitUnwindInfoV3(Streamer, info, /*SplitOut=*/nullptr,
                     /*ParentChainedRange=*/nullptr, /*EmitFirstOnly=*/true);
    return;
  }

  // Switch sections (the static function above is meant to be called from
  // here and from Emit().
  MCSection *XData = Streamer.getAssociatedXDataSection(info->TextSection);
  Streamer.switchSection(XData);

  ::EmitUnwindInfo(Streamer, info);
}

static const MCExpr *GetSubDivExpr(MCStreamer &Streamer, const MCSymbol *LHS,
                                   const MCSymbol *RHS, int Div) {
  MCContext &Context = Streamer.getContext();
  const MCExpr *Expr =
      MCBinaryExpr::createSub(MCSymbolRefExpr::create(LHS, Context),
                              MCSymbolRefExpr::create(RHS, Context), Context);
  if (Div != 1)
    Expr = MCBinaryExpr::createDiv(Expr, MCConstantExpr::create(Div, Context),
                                   Context);
  return Expr;
}

static std::optional<int64_t> GetOptionalAbsDifference(MCStreamer &Streamer,
                                                       const MCSymbol *LHS,
                                                       const MCSymbol *RHS) {
  MCObjectStreamer *OS = (MCObjectStreamer *)(&Streamer);
  return GetOptionalAbsDifference(OS->getAssembler(), LHS, RHS);
}

static int64_t GetAbsDifference(MCStreamer &Streamer, const MCSymbol *LHS,
                                const MCSymbol *RHS) {
  std::optional<int64_t> MaybeDiff =
      GetOptionalAbsDifference(Streamer, LHS, RHS);
  if (!MaybeDiff)
    report_fatal_error("Failed to evaluate function length in SEH unwind info");
  return *MaybeDiff;
}

static uint32_t ARM64CountOfInstructions(ArrayRef<WinEH::Instruction> Insns,
                                         bool IsPrologue) {
  auto EndC = llvm::find_if(Insns, [](const WinEH::Instruction &Instruction) {
    return Instruction.Operation == Win64EH::UOP_EndC;
  });
  if (EndC == Insns.end())
    return Insns.size() - 1;
  return IsPrologue ? std::distance(EndC + 1, Insns.end())
                    : std::distance(Insns.begin(), EndC);
}

static void checkARM64Instructions(MCStreamer &Streamer,
                                   ArrayRef<WinEH::Instruction> Insns,
                                   const MCSymbol *Begin, const MCSymbol *End,
                                   StringRef Name, bool IsPrologue) {
  if (!End)
    return;
  std::optional<int64_t> MaybeDistance =
      GetOptionalAbsDifference(Streamer, End, Begin);
  if (!MaybeDistance)
    return;
  uint32_t Distance = (uint32_t)*MaybeDistance;

  for (const auto &I : Insns) {
    switch (static_cast<Win64EH::UnwindOpcodes>(I.Operation)) {
    default:
      break;
    case Win64EH::UOP_TrapFrame:
    case Win64EH::UOP_PushMachFrame:
    case Win64EH::UOP_Context:
    case Win64EH::UOP_ECContext:
    case Win64EH::UOP_ClearUnwoundToCall:
      // Can't reason about these opcodes and how they map to actual
      // instructions.
      return;
    }
  }
  uint32_t InstructionBytes = 4 * ARM64CountOfInstructions(Insns, IsPrologue);
  if (Distance != InstructionBytes) {
    StringRef Type = IsPrologue ? "prologue" : "epilogue";
    Streamer.getContext().reportError(
        SMLoc(), "Incorrect size for " + Name + " " + Type + ": " +
                     Twine(Distance) +
                     " bytes of instructions in range, but .seh directives "
                     "corresponding to " +
                     Twine(InstructionBytes) + " bytes\n");
  }
}

static uint32_t ARM64CountOfUnwindCodes(ArrayRef<WinEH::Instruction> Insns) {
  uint32_t Count = 0;
  for (const auto &I : Insns) {
    switch (static_cast<Win64EH::UnwindOpcodes>(I.Operation)) {
    default:
      llvm_unreachable("Unsupported ARM64 unwind code");
    case Win64EH::UOP_AllocSmall:
      Count += 1;
      break;
    case Win64EH::UOP_AllocMedium:
      Count += 2;
      break;
    case Win64EH::UOP_AllocLarge:
      Count += 4;
      break;
    case Win64EH::UOP_SaveR19R20X:
      Count += 1;
      break;
    case Win64EH::UOP_SaveFPLRX:
      Count += 1;
      break;
    case Win64EH::UOP_SaveFPLR:
      Count += 1;
      break;
    case Win64EH::UOP_SaveReg:
      Count += 2;
      break;
    case Win64EH::UOP_SaveRegP:
      Count += 2;
      break;
    case Win64EH::UOP_SaveRegPX:
      Count += 2;
      break;
    case Win64EH::UOP_SaveRegX:
      Count += 2;
      break;
    case Win64EH::UOP_SaveLRPair:
      Count += 2;
      break;
    case Win64EH::UOP_SaveFReg:
      Count += 2;
      break;
    case Win64EH::UOP_SaveFRegP:
      Count += 2;
      break;
    case Win64EH::UOP_SaveFRegX:
      Count += 2;
      break;
    case Win64EH::UOP_SaveFRegPX:
      Count += 2;
      break;
    case Win64EH::UOP_SetFP:
      Count += 1;
      break;
    case Win64EH::UOP_AddFP:
      Count += 2;
      break;
    case Win64EH::UOP_Nop:
      Count += 1;
      break;
    case Win64EH::UOP_End:
    case Win64EH::UOP_EndC:
      Count += 1;
      break;
    case Win64EH::UOP_SaveNext:
      Count += 1;
      break;
    case Win64EH::UOP_TrapFrame:
      Count += 1;
      break;
    case Win64EH::UOP_PushMachFrame:
      Count += 1;
      break;
    case Win64EH::UOP_Context:
      Count += 1;
      break;
    case Win64EH::UOP_ECContext:
      Count += 1;
      break;
    case Win64EH::UOP_ClearUnwoundToCall:
      Count += 1;
      break;
    case Win64EH::UOP_PACSignLR:
      Count += 1;
      break;
    case Win64EH::UOP_AllocZ:
      Count += 2;
      break;
    case Win64EH::UOP_SaveAnyRegI:
    case Win64EH::UOP_SaveAnyRegIP:
    case Win64EH::UOP_SaveAnyRegD:
    case Win64EH::UOP_SaveAnyRegDP:
    case Win64EH::UOP_SaveAnyRegQ:
    case Win64EH::UOP_SaveAnyRegQP:
    case Win64EH::UOP_SaveAnyRegIX:
    case Win64EH::UOP_SaveAnyRegIPX:
    case Win64EH::UOP_SaveAnyRegDX:
    case Win64EH::UOP_SaveAnyRegDPX:
    case Win64EH::UOP_SaveAnyRegQX:
    case Win64EH::UOP_SaveAnyRegQPX:
    case Win64EH::UOP_SaveZReg:
    case Win64EH::UOP_SavePReg:
      Count += 3;
      break;
    }
  }
  return Count;
}

// Unwind opcode encodings and restrictions are documented at
// https://docs.microsoft.com/en-us/cpp/build/arm64-exception-handling
static void ARM64EmitUnwindCode(MCStreamer &streamer,
                                const WinEH::Instruction &inst) {
  uint8_t b, reg;
  switch (static_cast<Win64EH::UnwindOpcodes>(inst.Operation)) {
  default:
    llvm_unreachable("Unsupported ARM64 unwind code");
  case Win64EH::UOP_AllocSmall:
    b = (inst.Offset >> 4) & 0x1F;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_AllocMedium: {
    uint16_t hw = (inst.Offset >> 4) & 0x7FF;
    b = 0xC0;
    b |= (hw >> 8);
    streamer.emitInt8(b);
    b = hw & 0xFF;
    streamer.emitInt8(b);
    break;
  }
  case Win64EH::UOP_AllocLarge: {
    uint32_t w;
    b = 0xE0;
    streamer.emitInt8(b);
    w = inst.Offset >> 4;
    b = (w & 0x00FF0000) >> 16;
    streamer.emitInt8(b);
    b = (w & 0x0000FF00) >> 8;
    streamer.emitInt8(b);
    b = w & 0x000000FF;
    streamer.emitInt8(b);
    break;
  }
  case Win64EH::UOP_SetFP:
    b = 0xE1;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_AddFP:
    b = 0xE2;
    streamer.emitInt8(b);
    b = (inst.Offset >> 3);
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_Nop:
    b = 0xE3;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveR19R20X:
    b = 0x20;
    b |= (inst.Offset >> 3) & 0x1F;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveFPLRX:
    b = 0x80;
    b |= ((inst.Offset >> 3) - 1) & 0x3F;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveFPLR:
    b = 0x40;
    b |= (inst.Offset >> 3) & 0x3F;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveReg:
    assert(inst.Register >= 19 && "Saved reg must be >= 19");
    reg = inst.Register - 19;
    b = 0xD0 | ((reg & 0xC) >> 2);
    streamer.emitInt8(b);
    b = ((reg & 0x3) << 6) | (inst.Offset >> 3);
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveRegX:
    assert(inst.Register >= 19 && "Saved reg must be >= 19");
    reg = inst.Register - 19;
    b = 0xD4 | ((reg & 0x8) >> 3);
    streamer.emitInt8(b);
    b = ((reg & 0x7) << 5) | ((inst.Offset >> 3) - 1);
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveRegP:
    assert(inst.Register >= 19 && "Saved registers must be >= 19");
    reg = inst.Register - 19;
    b = 0xC8 | ((reg & 0xC) >> 2);
    streamer.emitInt8(b);
    b = ((reg & 0x3) << 6) | (inst.Offset >> 3);
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveRegPX:
    assert(inst.Register >= 19 && "Saved registers must be >= 19");
    reg = inst.Register - 19;
    b = 0xCC | ((reg & 0xC) >> 2);
    streamer.emitInt8(b);
    b = ((reg & 0x3) << 6) | ((inst.Offset >> 3) - 1);
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveLRPair:
    assert(inst.Register >= 19 && "Saved reg must be >= 19");
    reg = inst.Register - 19;
    assert((reg % 2) == 0 && "Saved reg must be 19+2*X");
    reg /= 2;
    b = 0xD6 | ((reg & 0x7) >> 2);
    streamer.emitInt8(b);
    b = ((reg & 0x3) << 6) | (inst.Offset >> 3);
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveFReg:
    assert(inst.Register >= 8 && "Saved dreg must be >= 8");
    reg = inst.Register - 8;
    b = 0xDC | ((reg & 0x4) >> 2);
    streamer.emitInt8(b);
    b = ((reg & 0x3) << 6) | (inst.Offset >> 3);
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveFRegX:
    assert(inst.Register >= 8 && "Saved dreg must be >= 8");
    reg = inst.Register - 8;
    b = 0xDE;
    streamer.emitInt8(b);
    b = ((reg & 0x7) << 5) | ((inst.Offset >> 3) - 1);
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveFRegP:
    assert(inst.Register >= 8 && "Saved dregs must be >= 8");
    reg = inst.Register - 8;
    b = 0xD8 | ((reg & 0x4) >> 2);
    streamer.emitInt8(b);
    b = ((reg & 0x3) << 6) | (inst.Offset >> 3);
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveFRegPX:
    assert(inst.Register >= 8 && "Saved dregs must be >= 8");
    reg = inst.Register - 8;
    b = 0xDA | ((reg & 0x4) >> 2);
    streamer.emitInt8(b);
    b = ((reg & 0x3) << 6) | ((inst.Offset >> 3) - 1);
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_End:
    b = 0xE4;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_EndC:
    streamer.emitInt8(0xE5);
    break;
  case Win64EH::UOP_SaveNext:
    b = 0xE6;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_TrapFrame:
    b = 0xE8;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_PushMachFrame:
    b = 0xE9;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_Context:
    b = 0xEA;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_ECContext:
    b = 0xEB;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_ClearUnwoundToCall:
    b = 0xEC;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_PACSignLR:
    b = 0xFC;
    streamer.emitInt8(b);
    break;
  case Win64EH::UOP_SaveAnyRegI:
  case Win64EH::UOP_SaveAnyRegIP:
  case Win64EH::UOP_SaveAnyRegD:
  case Win64EH::UOP_SaveAnyRegDP:
  case Win64EH::UOP_SaveAnyRegQ:
  case Win64EH::UOP_SaveAnyRegQP:
  case Win64EH::UOP_SaveAnyRegIX:
  case Win64EH::UOP_SaveAnyRegIPX:
  case Win64EH::UOP_SaveAnyRegDX:
  case Win64EH::UOP_SaveAnyRegDPX:
  case Win64EH::UOP_SaveAnyRegQX:
  case Win64EH::UOP_SaveAnyRegQPX: {
    // This assumes the opcodes are listed in the enum in a particular order.
    int Op = inst.Operation - Win64EH::UOP_SaveAnyRegI;
    int Writeback = Op / 6;
    int Paired = Op % 2;
    int Mode = (Op / 2) % 3;
    int Offset = inst.Offset >> 3;
    if (Writeback || Paired || Mode == 2)
      Offset >>= 1;
    if (Writeback)
      --Offset;
    b = 0xE7;
    streamer.emitInt8(b);
    assert(inst.Register < 32);
    b = inst.Register | (Writeback << 5) | (Paired << 6);
    streamer.emitInt8(b);
    b = Offset | (Mode << 6);
    streamer.emitInt8(b);
    break;
  }
  case Win64EH::UOP_AllocZ: {
    b = 0xDF;
    streamer.emitInt8(b);
    b = inst.Offset;
    streamer.emitInt8(b);
    break;
  }
  case Win64EH::UOP_SaveZReg: {
    assert(inst.Register >= 8 && inst.Register <= 23);
    assert(inst.Offset < 256);
    b = 0xE7;
    streamer.emitInt8(b);
    reg = inst.Register - 8;
    b = ((inst.Offset & 0xC0) >> 1) | reg;
    streamer.emitInt8(b);
    b = 0xC0 | (inst.Offset & 0x3F);
    streamer.emitInt8(b);
    break;
  }
  case Win64EH::UOP_SavePReg: {
    assert(inst.Register >= 4 && inst.Register <= 15);
    assert(inst.Offset < 256);
    b = 0xE7;
    streamer.emitInt8(b);
    reg = inst.Register;
    b = ((inst.Offset & 0xC0) >> 1) | 0x10 | reg;
    streamer.emitInt8(b);
    b = 0xC0 | (inst.Offset & 0x3F);
    streamer.emitInt8(b);
    break;
  }
  }
}

// Returns the epilog symbol of an epilog with the exact same unwind code
// sequence, if it exists.  Otherwise, returns nullptr.
// EpilogInstrs - Unwind codes for the current epilog.
// Epilogs - Epilogs that potentialy match the current epilog.
static MCSymbol*
FindMatchingEpilog(const std::vector<WinEH::Instruction>& EpilogInstrs,
                   const std::vector<MCSymbol *>& Epilogs,
                   const WinEH::FrameInfo *info) {
  for (auto *EpilogStart : Epilogs) {
    auto InstrsIter = info->EpilogMap.find(EpilogStart);
    assert(InstrsIter != info->EpilogMap.end() &&
           "Epilog not found in EpilogMap");
    const auto &Instrs = InstrsIter->second.Instructions;

    if (Instrs.size() != EpilogInstrs.size())
      continue;

    bool Match = true;
    for (unsigned i = 0; i < Instrs.size(); ++i)
      if (Instrs[i] != EpilogInstrs[i]) {
        Match = false;
        break;
      }

    if (Match)
      return EpilogStart;
  }
  return nullptr;
}

static void simplifyARM64Opcodes(std::vector<WinEH::Instruction> &Instructions,
                                 bool Reverse) {
  unsigned PrevOffset = -1;
  unsigned PrevRegister = -1;

  // Iterate over instructions in a forward order (for prologues),
  // backwards for epilogues (i.e. always reverse compared to how the
  // opcodes are stored).
  for (WinEH::Instruction &Inst :
       llvm::reverse_conditionally(Instructions, Reverse)) {
    // Convert 2-byte opcodes into equivalent 1-byte ones.
    if (Inst.Operation == Win64EH::UOP_SaveRegP && Inst.Register == 29) {
      Inst.Operation = Win64EH::UOP_SaveFPLR;
      Inst.Register = -1;
    } else if (Inst.Operation == Win64EH::UOP_SaveRegPX &&
               Inst.Register == 29) {
      Inst.Operation = Win64EH::UOP_SaveFPLRX;
      Inst.Register = -1;
    } else if (Inst.Operation == Win64EH::UOP_SaveRegPX &&
               Inst.Register == 19 && Inst.Offset <= 248) {
      Inst.Operation = Win64EH::UOP_SaveR19R20X;
      Inst.Register = -1;
    } else if (Inst.Operation == Win64EH::UOP_AddFP && Inst.Offset == 0) {
      Inst.Operation = Win64EH::UOP_SetFP;
    } else if (Inst.Operation == Win64EH::UOP_SaveRegP &&
               Inst.Register == PrevRegister + 2 &&
               Inst.Offset == PrevOffset + 16) {
      Inst.Operation = Win64EH::UOP_SaveNext;
      Inst.Register = -1;
      Inst.Offset = 0;
      // Intentionally not creating UOP_SaveNext for float register pairs,
      // as current versions of Windows (up to at least 20.04) is buggy
      // regarding SaveNext for float pairs.
    }
    // Update info about the previous instruction, for detecting if
    // the next one can be made a UOP_SaveNext
    if (Inst.Operation == Win64EH::UOP_SaveR19R20X) {
      PrevOffset = 0;
      PrevRegister = 19;
    } else if (Inst.Operation == Win64EH::UOP_SaveRegPX) {
      PrevOffset = 0;
      PrevRegister = Inst.Register;
    } else if (Inst.Operation == Win64EH::UOP_SaveRegP) {
      PrevOffset = Inst.Offset;
      PrevRegister = Inst.Register;
    } else if (Inst.Operation == Win64EH::UOP_SaveNext) {
      PrevRegister += 2;
      PrevOffset += 16;
    } else {
      PrevRegister = -1;
      PrevOffset = -1;
    }
  }
}

// Check if an epilog exists as a subset of the end of a prolog (backwards).
static int getARM64OffsetInProlog(ArrayRef<WinEH::Instruction> Prolog,
                                  ArrayRef<WinEH::Instruction> Epilog) {
  // Can't find an epilog as a subset if it is longer than the prolog.
  if (Epilog.size() > Prolog.size())
    return -1;

  // Check that the epilog actually is a perfect match for the end (backwrds)
  // of the prolog.
  for (int I = Epilog.size() - 1; I >= 0; I--) {
    if (Prolog[I] != Epilog[Epilog.size() - 1 - I])
      return -1;
  }

  if (Epilog.size() == Prolog.size())
    return 0;

  // If the epilog was a subset of the prolog, find its offset.
  return ARM64CountOfUnwindCodes(Prolog.drop_front(Epilog.size()));
}

static int checkARM64PackedEpilog(MCStreamer &streamer, WinEH::FrameInfo *info,
                                  WinEH::FrameInfo::Segment *Seg,
                                  ArrayRef<WinEH::Instruction> Prolog,
                                  int PrologCodeBytes) {
  // Can only pack if there's one single epilog
  if (Seg->Epilogs.size() != 1)
    return -1;

  MCSymbol *Sym = Seg->Epilogs.begin()->first;
  const std::vector<WinEH::Instruction> &Epilog =
      info->EpilogMap[Sym].Instructions;

  // Check that the epilog actually is at the very end of the function,
  // otherwise it can't be packed.
  uint32_t DistanceFromEnd =
      (uint32_t)(Seg->Offset + Seg->Length - Seg->Epilogs.begin()->second);
  if (DistanceFromEnd / 4 != Epilog.size())
    return -1;

  int RetVal = -1;
  // Even if we don't end up sharing opcodes with the prolog, we can still
  // write the offset as a packed offset, if the single epilog is located at
  // the end of the function and the offset (pointing after the prolog) fits
  // as a packed offset.
  if (PrologCodeBytes <= 31 &&
      PrologCodeBytes + ARM64CountOfUnwindCodes(Epilog) <= 124)
    RetVal = PrologCodeBytes;

  int Offset = getARM64OffsetInProlog(Prolog, Epilog);
  if (Offset < 0)
    return RetVal;

  // Check that the offset and prolog size fits in the first word; it's
  // unclear whether the epilog count in the extension word can be taken
  // as packed epilog offset.
  if (Offset > 31 || PrologCodeBytes > 124)
    return RetVal;

  // As we choose to express the epilog as part of the prolog, remove the
  // epilog from the map, so we don't try to emit its opcodes.
  info->EpilogMap.erase(Sym);
  return Offset;
}

static bool tryARM64PackedUnwind(WinEH::FrameInfo *info, uint32_t FuncLength,
                                 int PackedEpilogOffset) {
  if (PackedEpilogOffset == 0) {
    // Fully symmetric prolog and epilog, should be ok for packed format.
    // For CR=3, the corresponding synthesized epilog actually lacks the
    // SetFP opcode, but unwinding should work just fine despite that
    // (if at the SetFP opcode, the unwinder considers it as part of the
    // function body and just unwinds the full prolog instead).
  } else if (PackedEpilogOffset == 1) {
    // One single case of differences between prolog and epilog is allowed:
    // The epilog can lack a single SetFP that is the last opcode in the
    // prolog, for the CR=3 case.
    if (info->Instructions.back().Operation != Win64EH::UOP_SetFP)
      return false;
  } else {
    // Too much difference between prolog and epilog.
    return false;
  }
  unsigned RegI = 0, RegF = 0;
  int Predecrement = 0;
  enum {
    Start,
    Start2,
    Start3,
    IntRegs,
    FloatRegs,
    InputArgs,
    StackAdjust,
    FrameRecord,
    End
  } Location = Start;
  bool StandaloneLR = false, FPLRPair = false;
  bool PAC = false;
  int StackOffset = 0;
  int Nops = 0;
  // Iterate over the prolog and check that all opcodes exactly match
  // the canonical order and form. A more lax check could verify that
  // all saved registers are in the expected locations, but not enforce
  // the order - that would work fine when unwinding from within
  // functions, but not be exactly right if unwinding happens within
  // prologs/epilogs.
  for (auto It = info->Instructions.begin(), EndIt = info->Instructions.end();
       It != EndIt; It++) {
    const WinEH::Instruction &Inst = *It;
    switch (Inst.Operation) {
    case Win64EH::UOP_End:
      if (Location != Start)
        return false;
      Location = Start2;
      break;
    case Win64EH::UOP_PACSignLR:
      if (Location != Start2)
        return false;
      PAC = true;
      Location = Start3;
      break;
    case Win64EH::UOP_SaveR19R20X:
      if (Location != Start2 && Location != Start3)
        return false;
      Predecrement = Inst.Offset;
      RegI = 2;
      Location = IntRegs;
      break;
    case Win64EH::UOP_SaveRegX:
      if (Location != Start2 && Location != Start3)
        return false;
      Predecrement = Inst.Offset;
      if (Inst.Register == 19)
        RegI += 1;
      else if (Inst.Register == 30)
        StandaloneLR = true;
      else
        return false;
      // Odd register; can't be any further int registers.
      Location = FloatRegs;
      break;
    case Win64EH::UOP_SaveRegPX:
      // Can't have this in a canonical prologue. Either this has been
      // canonicalized into SaveR19R20X or SaveFPLRX, or it's an unsupported
      // register pair.
      // It can't be canonicalized into SaveR19R20X if the offset is
      // larger than 248 bytes, but even with the maximum case with
      // RegI=10/RegF=8/CR=1/H=1, we end up with SavSZ = 216, which should
      // fit into SaveR19R20X.
      // The unwinding opcodes can't describe the otherwise seemingly valid
      // case for RegI=1 CR=1, that would start with a
      // "stp x19, lr, [sp, #-...]!" as that fits neither SaveRegPX nor
      // SaveLRPair.
      return false;
    case Win64EH::UOP_SaveRegP:
      if (Location != IntRegs || Inst.Offset != 8 * RegI ||
          Inst.Register != 19 + RegI)
        return false;
      RegI += 2;
      break;
    case Win64EH::UOP_SaveReg:
      if (Location != IntRegs || Inst.Offset != 8 * RegI)
        return false;
      if (Inst.Register == 19 + RegI)
        RegI += 1;
      else if (Inst.Register == 30)
        StandaloneLR = true;
      else
        return false;
      // Odd register; can't be any further int registers.
      Location = FloatRegs;
      break;
    case Win64EH::UOP_SaveLRPair:
      if (Location != IntRegs || Inst.Offset != 8 * RegI ||
          Inst.Register != 19 + RegI)
        return false;
      RegI += 1;
      StandaloneLR = true;
      Location = FloatRegs;
      break;
    case Win64EH::UOP_SaveFRegX:
      // Packed unwind can't handle prologs that only save one single
      // float register.
      return false;
    case Win64EH::UOP_SaveFReg:
      if (Location != FloatRegs || RegF == 0 || Inst.Register != 8 + RegF ||
          Inst.Offset != 8 * (RegI + (StandaloneLR ? 1 : 0) + RegF))
        return false;
      RegF += 1;
      Location = InputArgs;
      break;
    case Win64EH::UOP_SaveFRegPX:
      if ((Location != Start2 && Location != Start3) || Inst.Register != 8)
        return false;
      Predecrement = Inst.Offset;
      RegF = 2;
      Location = FloatRegs;
      break;
    case Win64EH::UOP_SaveFRegP:
      if ((Location != IntRegs && Location != FloatRegs) ||
          Inst.Register != 8 + RegF ||
          Inst.Offset != 8 * (RegI + (StandaloneLR ? 1 : 0) + RegF))
        return false;
      RegF += 2;
      Location = FloatRegs;
      break;
    case Win64EH::UOP_SaveNext:
      if (Location == IntRegs)
        RegI += 2;
      else if (Location == FloatRegs)
        RegF += 2;
      else
        return false;
      break;
    case Win64EH::UOP_Nop:
      if (Location != IntRegs && Location != FloatRegs && Location != InputArgs)
        return false;
      Location = InputArgs;
      Nops++;
      break;
    case Win64EH::UOP_AllocSmall:
    case Win64EH::UOP_AllocMedium:
      if (Location != Start2 && Location != Start3 && Location != IntRegs &&
          Location != FloatRegs && Location != InputArgs &&
          Location != StackAdjust)
        return false;
      // Becuase there's no save_lrpair_x opcode, the case of CR=01,
      // RegI=1 is handled as a special case with a pair of instructions; an
      // alloc followed by a regular save_lrpair. So when encountering an
      // alloc here, check if this is the start of such an instruction pair.
      if (Location == Start2) { // Can't have this at Start3, after PACSignLR
        auto NextIt = It + 1;
        if (NextIt != EndIt) {
          const WinEH::Instruction &NextInst = *NextIt;
          if (NextInst.Operation == Win64EH::UOP_SaveLRPair &&
              NextInst.Offset == 0 && NextInst.Register == 19) {
            assert(Predecrement == 0);
            assert(RegI == 0);
            assert(!StandaloneLR);
            Predecrement = Inst.Offset;
            RegI = 1;
            StandaloneLR = true;
            Location = FloatRegs;
            It++; // Consume both the Alloc and the SaveLRPair
            continue;
          }
        }
      }
      // Can have either a single decrement, or a pair of decrements with
      // 4080 and another decrement.
      if (StackOffset == 0)
        StackOffset = Inst.Offset;
      else if (StackOffset != 4080)
        return false;
      else
        StackOffset += Inst.Offset;
      Location = StackAdjust;
      break;
    case Win64EH::UOP_SaveFPLRX:
      // Not allowing FPLRX after StackAdjust; if a StackAdjust is used, it
      // should be followed by a FPLR instead.
      if (Location != Start2 && Location != Start3 && Location != IntRegs &&
          Location != FloatRegs && Location != InputArgs)
        return false;
      StackOffset = Inst.Offset;
      Location = FrameRecord;
      FPLRPair = true;
      break;
    case Win64EH::UOP_SaveFPLR:
      // This can only follow after a StackAdjust
      if (Location != StackAdjust || Inst.Offset != 0)
        return false;
      Location = FrameRecord;
      FPLRPair = true;
      break;
    case Win64EH::UOP_SetFP:
      if (Location != FrameRecord)
        return false;
      Location = End;
      break;
    case Win64EH::UOP_SaveAnyRegI:
    case Win64EH::UOP_SaveAnyRegIP:
    case Win64EH::UOP_SaveAnyRegD:
    case Win64EH::UOP_SaveAnyRegDP:
    case Win64EH::UOP_SaveAnyRegQ:
    case Win64EH::UOP_SaveAnyRegQP:
    case Win64EH::UOP_SaveAnyRegIX:
    case Win64EH::UOP_SaveAnyRegIPX:
    case Win64EH::UOP_SaveAnyRegDX:
    case Win64EH::UOP_SaveAnyRegDPX:
    case Win64EH::UOP_SaveAnyRegQX:
    case Win64EH::UOP_SaveAnyRegQPX:
      // These are never canonical; they don't show up with the usual Arm64
      // calling convention.
      return false;
    case Win64EH::UOP_AllocLarge:
      // Allocations this large can't be represented in packed unwind (and
      // usually don't fit the canonical form anyway because we need to use
      // __chkstk to allocate the stack space).
      return false;
    case Win64EH::UOP_AddFP:
      // "add x29, sp, #N" doesn't show up in the canonical pattern (except for
      // N=0, which is UOP_SetFP).
      return false;
    case Win64EH::UOP_AllocZ:
    case Win64EH::UOP_SaveZReg:
    case Win64EH::UOP_SavePReg:
      // Canonical prologues don't support spilling SVE registers.
      return false;
    case Win64EH::UOP_TrapFrame:
    case Win64EH::UOP_Context:
    case Win64EH::UOP_ECContext:
    case Win64EH::UOP_ClearUnwoundToCall:
    case Win64EH::UOP_PushMachFrame:
      // These are special opcodes that aren't normally generated.
      return false;
    default:
      report_fatal_error("Unknown Arm64 unwind opcode");
    }
  }
  if (RegI > 10 || RegF > 8)
    return false;
  if (StandaloneLR && FPLRPair)
    return false;
  if (FPLRPair && Location != End)
    return false;
  if (Nops != 0 && Nops != 4)
    return false;
  if (PAC && !FPLRPair)
    return false;
  int H = Nops == 4;
  // For packed unwind info with the H bit set, the prolog and epilog
  // actually shouldn't be symmetrical; the epilog shouldn't have any
  // nop instructions/opcodes while the prolog has them. We currently
  // require exactly symmetrical prologs/epilogs, which is wrong for this
  // case - therefore, don't emit packed unwind info for this case.
  // See https://github.com/llvm/llvm-project/issues/54879 for details.
  //
  // Additionally - older versions of Windows also deviated from the
  // documentation here; older versions of Windows (at least up until
  // 10.0.22000.2176) incorrectly did assume that the epilog has matching
  // nop instructions. This is fixed at least in version 10.0.26100.6899.
  // As long as we can't assume that the generated code always will run on
  // a new enough version, don't emit the packed format here, even if the
  // implementation would be fixed to match for the asymmetrical form
  // according to the documentation.
  if (H)
    return false;
  // Older versions of Windows (at least in 10.0.22000.2176) incorrectly
  // unwind packed unwind info with CR=01, RegI=1, RegF>0, see
  // https://github.com/llvm/llvm-project/issues/169588#issuecomment-3584907886.
  // This issue only exists in older versions; current versions
  // (10.0.26100.6899) do handle it correctly. As long as we can't be sure
  // that we won't run on older versions, avoid producing the packed form
  // here.
  if (StandaloneLR && RegI == 1 && RegF > 0)
    return false;
  int IntSZ = 8 * RegI;
  if (StandaloneLR)
    IntSZ += 8;
  int FpSZ = 8 * RegF; // RegF not yet decremented
  int SavSZ = (IntSZ + FpSZ + 8 * 8 * H + 0xF) & ~0xF;
  if (Predecrement != SavSZ)
    return false;
  if (FPLRPair && StackOffset < 16)
    return false;
  if (StackOffset % 16)
    return false;
  uint32_t FrameSize = (StackOffset + SavSZ) / 16;
  if (FrameSize > 0x1FF)
    return false;
  assert(RegF != 1 && "One single float reg not allowed");
  if (RegF > 0)
    RegF--; // Convert from actual number of registers, to value stored
  assert(FuncLength <= 0x7FF && "FuncLength should have been checked earlier");
  int Flag = 0x01; // Function segments not supported yet
  int CR = PAC ? 2 : FPLRPair ? 3 : StandaloneLR ? 1 : 0;
  info->PackedInfo |= Flag << 0;
  info->PackedInfo |= (FuncLength & 0x7FF) << 2;
  info->PackedInfo |= (RegF & 0x7) << 13;
  info->PackedInfo |= (RegI & 0xF) << 16;
  info->PackedInfo |= (H & 0x1) << 20;
  info->PackedInfo |= (CR & 0x3) << 21;
  info->PackedInfo |= (FrameSize & 0x1FF) << 23;
  return true;
}

static void ARM64ProcessEpilogs(WinEH::FrameInfo *info,
                                WinEH::FrameInfo::Segment *Seg,
                                ArrayRef<WinEH::Instruction> Prolog,
                                uint32_t &TotalCodeBytes,
                                MapVector<MCSymbol *, uint32_t> &EpilogInfo) {

  std::vector<MCSymbol *> EpilogStarts;
  for (auto &I : Seg->Epilogs)
    EpilogStarts.push_back(I.first);

  // Epilogs processed so far.
  std::vector<MCSymbol *> AddedEpilogs;
  for (auto *S : EpilogStarts) {
    MCSymbol *EpilogStart = S;
    auto &EpilogInstrs = info->EpilogMap[S].Instructions;
    uint32_t CodeBytes = ARM64CountOfUnwindCodes(EpilogInstrs);

    MCSymbol* MatchingEpilog =
      FindMatchingEpilog(EpilogInstrs, AddedEpilogs, info);
    int PrologOffset;
    if (MatchingEpilog) {
      assert(EpilogInfo.contains(MatchingEpilog) &&
             "Duplicate epilog not found");
      EpilogInfo[EpilogStart] = EpilogInfo.lookup(MatchingEpilog);
      // Clear the unwind codes in the EpilogMap, so that they don't get output
      // in ARM64EmitUnwindInfoForSegment().
      EpilogInstrs.clear();
    } else if ((PrologOffset = getARM64OffsetInProlog(Prolog, EpilogInstrs)) >=
               0) {
      EpilogInfo[EpilogStart] = PrologOffset;
      // Clear the unwind codes in the EpilogMap, so that they don't get output
      // in ARM64EmitUnwindInfoForSegment().
      EpilogInstrs.clear();
    } else {
      EpilogInfo[EpilogStart] = TotalCodeBytes;
      TotalCodeBytes += CodeBytes;
      AddedEpilogs.push_back(EpilogStart);
    }
  }
}

static void ARM64FindSegmentsInFunction(MCStreamer &streamer,
                                        WinEH::FrameInfo *info,
                                        int64_t RawFuncLength) {
  if (info->PrologEnd)
    checkARM64Instructions(streamer, info->Instructions, info->Begin,
                           info->PrologEnd, info->Function->getName(), true);
  struct EpilogStartEnd {
    MCSymbol *Start;
    int64_t Offset;
    int64_t End;
  };
  // Record Start and End of each epilog.
  SmallVector<struct EpilogStartEnd, 4> Epilogs;
  for (auto &I : info->EpilogMap) {
    MCSymbol *Start = I.first;
    auto &Instrs = I.second.Instructions;
    int64_t Offset = GetAbsDifference(streamer, Start, info->Begin);
    checkARM64Instructions(streamer, Instrs, Start, I.second.End,
                           info->Function->getName(), false);
    assert((Epilogs.size() == 0 || Offset >= Epilogs.back().End) &&
           "Epilogs should be monotonically ordered");
    Epilogs.push_back(
        {Start, Offset,
         Offset + (int64_t)ARM64CountOfInstructions(Instrs, false) * 4});
  }

  unsigned E = 0;
  int64_t SegLimit = 0xFFFFC;
  int64_t SegOffset = 0;

  if (RawFuncLength > SegLimit) {

    int64_t RemainingLength = RawFuncLength;

    while (RemainingLength > SegLimit) {
      // Try divide the function into segments, requirements:
      // 1. Segment length <= 0xFFFFC;
      // 2. Each Prologue or Epilogue must be fully within a segment.
      int64_t SegLength = SegLimit;
      int64_t SegEnd = SegOffset + SegLength;
      // Keep record on symbols and offsets of epilogs in this segment.
      MapVector<MCSymbol *, int64_t> EpilogsInSegment;

      while (E < Epilogs.size() && Epilogs[E].End < SegEnd) {
        // Epilogs within current segment.
        EpilogsInSegment[Epilogs[E].Start] = Epilogs[E].Offset;
        ++E;
      }

      // At this point, we have:
      // 1. Put all epilogs in segments already. No action needed here; or
      // 2. Found an epilog that will cross segments boundry. We need to
      //    move back current segment's end boundry, so the epilog is entirely
      //    in the next segment; or
      // 3. Left at least one epilog that is entirely after this segment.
      //    It'll be handled by the next iteration, or the last segment.
      if (E < Epilogs.size() && Epilogs[E].Offset <= SegEnd)
        // Move back current Segment's end boundry.
        SegLength = Epilogs[E].Offset - SegOffset;

      auto Seg = WinEH::FrameInfo::Segment(
          SegOffset, SegLength, /* HasProlog */!SegOffset);
      Seg.Epilogs = std::move(EpilogsInSegment);
      info->Segments.push_back(Seg);

      SegOffset += SegLength;
      RemainingLength -= SegLength;
    }
  }

  // Add the last segment when RawFuncLength > 0xFFFFC,
  // or the only segment otherwise.
  auto LastSeg =
      WinEH::FrameInfo::Segment(SegOffset, RawFuncLength - SegOffset,
                                /* HasProlog */!SegOffset);
  for (; E < Epilogs.size(); ++E)
    LastSeg.Epilogs[Epilogs[E].Start] = Epilogs[E].Offset;
  info->Segments.push_back(LastSeg);
}

struct WinEHCapturedHandlerData {
  struct Piece {
    enum Kind { Data, Fill, Align, LEB, WinEH4 } K = Data;
    SmallVector<char, 64> Bytes;
    SmallVector<MCFixup, 8> Fixups;
    uint64_t FillValue = 0;
    uint8_t FillValueSize = 0;
    const MCExpr *FillCount = nullptr;
    SMLoc Loc;
    llvm::Align Alignment;
    int64_t AlignFill = 0;
    uint8_t AlignFillLen = 0;
    unsigned AlignMaxBytes = 0;
    bool AlignEmitNops = false;
    const MCSubtargetInfo *STI = nullptr;
    bool IsSigned = false;
    const MCExpr *Expr = nullptr;
  };
  SmallVector<Piece, 4> Pieces;
};

static WinEHCapturedHandlerData
WinEHCaptureHandlerData(MCStreamer &streamer,
                        const MCSymbol *HandlerDataStart) {
  WinEHCapturedHandlerData Captured;
  auto *OS = static_cast<MCObjectStreamer *>(&streamer);
  if (!HandlerDataStart)
    return Captured;
  MCFragment *StartFrag = HandlerDataStart->getFragment();
  MCFragment *EndFrag = OS->getCurrentFragment();
  if (!StartFrag || !EndFrag)
    return Captured;
  size_t StartOff = HandlerDataStart->getOffset();
  size_t EndOff = EndFrag->getContents().size();
  for (MCFragment *F = StartFrag; F; F = F->getNext()) {
    size_t Begin = (F == StartFrag) ? StartOff : 0;
    ArrayRef<char> Contents = F->getContents();
    size_t End = (F == EndFrag) ? EndOff : Contents.size();
    if (End > Begin) {
      WinEHCapturedHandlerData::Piece P;
      P.K = WinEHCapturedHandlerData::Piece::Data;
      P.Bytes.append(Contents.begin() + Begin, Contents.begin() + End);
      for (const MCFixup &Fix : F->getFixups()) {
        if (Fix.getOffset() >= Begin && Fix.getOffset() < End) {
          MCFixup Copy = Fix;
          Copy.setOffset(Fix.getOffset() - Begin);
          P.Fixups.push_back(Copy);
        }
      }
      Captured.Pieces.push_back(std::move(P));
    }
    switch (F->getKind()) {
    case MCFragment::FT_Data:
      break;
    case MCFragment::FT_Fill: {
      const auto &FF = cast<MCFillFragment>(*F);
      WinEHCapturedHandlerData::Piece P;
      P.K = WinEHCapturedHandlerData::Piece::Fill;
      P.FillValue = FF.getValue();
      P.FillValueSize = FF.getValueSize();
      P.FillCount = &FF.getNumValues();
      P.Loc = FF.getLoc();
      Captured.Pieces.push_back(std::move(P));
      break;
    }
    case MCFragment::FT_Align: {
      WinEHCapturedHandlerData::Piece P;
      P.K = WinEHCapturedHandlerData::Piece::Align;
      P.Alignment = F->getAlignment();
      P.AlignFill = F->getAlignFill();
      P.AlignFillLen = F->getAlignFillLen();
      P.AlignMaxBytes = F->getAlignMaxBytesToEmit();
      P.AlignEmitNops = F->hasAlignEmitNops();
      if (P.AlignEmitNops)
        P.STI = F->getSubtargetInfo();
      Captured.Pieces.push_back(std::move(P));
      break;
    }
    case MCFragment::FT_LEB: {
      WinEHCapturedHandlerData::Piece P;
      P.K = WinEHCapturedHandlerData::Piece::LEB;
      P.IsSigned = F->isLEBSigned();
      P.Expr = &F->getLEBValue();
      Captured.Pieces.push_back(std::move(P));
      break;
    }
    case MCFragment::FT_WinEH4: {
      WinEHCapturedHandlerData::Piece P;
      P.K = WinEHCapturedHandlerData::Piece::WinEH4;
      P.Expr = &F->getWinEH4Value();
      Captured.Pieces.push_back(std::move(P));
      break;
    }
    default:
      streamer.getContext().reportError(
          SMLoc(), "unsupported fragment kind in replicated .seh_handlerdata");
      break;
    }
    if (F == EndFrag)
      break;
  }
  return Captured;
}

static void WinEHReplayHandlerData(MCStreamer &streamer,
                                   const WinEHCapturedHandlerData &Captured) {
  auto *OS = static_cast<MCObjectStreamer *>(&streamer);
  for (const auto &P : Captured.Pieces) {
    switch (P.K) {
    case WinEHCapturedHandlerData::Piece::Data: {
      OS->ensureHeadroom(P.Bytes.size());
      MCFragment *DestFrag = OS->getCurrentFragment();
      size_t BaseOff = DestFrag->getContents().size();
      OS->appendContents(P.Bytes);
      for (const MCFixup &Fix : P.Fixups) {
        MCFixup Copy = Fix;
        Copy.setOffset(BaseOff + Fix.getOffset());
        DestFrag->addFixup(Copy);
      }
      break;
    }
    case WinEHCapturedHandlerData::Piece::Fill:
      OS->emitFill(*P.FillCount, P.FillValueSize,
                   static_cast<int64_t>(P.FillValue), P.Loc);
      break;
    case WinEHCapturedHandlerData::Piece::Align:
      if (P.AlignEmitNops && P.STI)
        OS->emitCodeAlignment(P.Alignment, *P.STI, P.AlignMaxBytes);
      else
        OS->emitValueToAlignment(P.Alignment, P.AlignFill, P.AlignFillLen,
                                 P.AlignMaxBytes);
      break;
    case WinEHCapturedHandlerData::Piece::LEB:
      if (P.IsSigned)
        OS->emitSLEB128Value(P.Expr);
      else
        OS->emitULEB128Value(P.Expr);
      break;
    case WinEHCapturedHandlerData::Piece::WinEH4:
      OS->emitWinEH4Value(P.Expr);
      break;
    }
  }
}

static void ARM64EmitUnwindInfoForSegment(MCStreamer &streamer,
                                          WinEH::FrameInfo *info,
                                          WinEH::FrameInfo::Segment &Seg,
                                          bool TryPacked = true) {
  MCContext &context = streamer.getContext();
  MCSymbol *Label = context.createTempSymbol();

  streamer.emitValueToAlignment(Align(4));
  streamer.emitLabel(Label);
  Seg.Symbol = Label;
  // Use the 1st segemnt's label as function's.
  if (Seg.Offset == 0)
    info->Symbol = Label;

  bool HasProlog = Seg.HasProlog;
  bool HasEpilogs = (Seg.Epilogs.size() != 0);
  SmallVector<WinEH::Instruction> PhantomProlog;
  ArrayRef<WinEH::Instruction> Prolog = info->Instructions;
  if (!HasProlog) {
    for (const WinEH::Instruction &Inst : Prolog)
      if (Inst.Operation != Win64EH::UOP_EndC)
        PhantomProlog.push_back(Inst);
    PhantomProlog.emplace_back(Win64EH::UOP_EndC, nullptr, -1, 0);
    Prolog = PhantomProlog;
  }

  uint32_t SegLength = (uint32_t)Seg.Length / 4;
  uint32_t PrologCodeBytes = ARM64CountOfUnwindCodes(Prolog);

  int PackedEpilogOffset = HasEpilogs
                               ? checkARM64PackedEpilog(streamer, info, &Seg,
                                                        Prolog, PrologCodeBytes)
                               : -1;

  // TODO:
  // 1. Enable packed unwind info (.pdata only) for multi-segment functions.
  // 2. Emit packed unwind info (.pdata only) for segments that have neithor
  //    prolog nor epilog.
  if (info->Segments.size() == 1 && PackedEpilogOffset >= 0 &&
      uint32_t(PackedEpilogOffset) < PrologCodeBytes &&
      !info->ExceptionHandler && SegLength <= 0x7ff && TryPacked) {
    // Matching prolog/epilog and no exception handlers; check if the
    // prolog matches the patterns that can be described by the packed
    // format.

    // info->Symbol was already set even if we didn't actually write any
    // unwind info there. Keep using that as indicator that this unwind
    // info has been generated already.
    if (tryARM64PackedUnwind(info, SegLength, PackedEpilogOffset))
      return;
  }

  uint32_t TotalCodeBytes = PrologCodeBytes;

  // Process epilogs.
  MapVector<MCSymbol *, uint32_t> EpilogInfo;
  ARM64ProcessEpilogs(info, &Seg, Prolog, TotalCodeBytes, EpilogInfo);

  // Code Words, Epilog count, E, X, Vers, Function Length
  uint32_t row1 = 0x0;
  uint32_t CodeWords = TotalCodeBytes / 4;
  uint32_t CodeWordsMod = TotalCodeBytes % 4;
  if (CodeWordsMod)
    CodeWords++;
  uint32_t EpilogCount =
      PackedEpilogOffset >= 0 ? PackedEpilogOffset : Seg.Epilogs.size();
  bool ExtensionWord = EpilogCount > 31 || TotalCodeBytes > 124;
  if (!ExtensionWord) {
    row1 |= (EpilogCount & 0x1F) << 22;
    row1 |= (CodeWords & 0x1F) << 27;
  }
  if (info->ExceptionHandler) // X
    row1 |= 1 << 20;
  if (PackedEpilogOffset >= 0) // E
    row1 |= 1 << 21;
  row1 |= SegLength & 0x3FFFF;
  streamer.emitInt32(row1);

  // Extended Code Words, Extended Epilog Count
  if (ExtensionWord) {
    // FIXME: We should be able to split unwind info into multiple sections.
    if (CodeWords > 0xFF || EpilogCount > 0xFFFF)
      report_fatal_error(
          "SEH unwind data splitting is only implemented for large functions, "
          "cases of too many code words or too many epilogs will be done "
          "later");
    uint32_t row2 = 0x0;
    row2 |= (CodeWords & 0xFF) << 16;
    row2 |= (EpilogCount & 0xFFFF);
    streamer.emitInt32(row2);
  }

  if (PackedEpilogOffset < 0) {
    // Epilog Start Index, Epilog Start Offset
    for (auto &I : EpilogInfo) {
      MCSymbol *EpilogStart = I.first;
      uint32_t EpilogIndex = I.second;
      // Epilog offset within the Segment.
      uint32_t EpilogOffset = (uint32_t)(Seg.Epilogs[EpilogStart] - Seg.Offset);
      if (EpilogOffset)
        EpilogOffset /= 4;
      uint32_t row3 = EpilogOffset;
      row3 |= (EpilogIndex & 0x3FF) << 22;
      streamer.emitInt32(row3);
    }
  }

  // Note that even for segments that have no prolog, we still need to emit
  // prolog unwinding opcodes so that the unwinder knows how to unwind from
  // such a segment.
  // The end_c opcode at the start indicates to the unwinder that the actual
  // prolog is outside of the current segment, and the unwinder shouldn't try
  // to check for unwinding from a partial prolog.

  // Emit prolog unwind instructions (in reverse order).
  for (auto Inst : llvm::reverse(Prolog))
    ARM64EmitUnwindCode(streamer, Inst);

  // Emit epilog unwind instructions
  for (auto &I : Seg.Epilogs) {
    auto &EpilogInstrs = info->EpilogMap[I.first].Instructions;
    for (const WinEH::Instruction &inst : EpilogInstrs)
      ARM64EmitUnwindCode(streamer, inst);
  }

  int32_t BytesMod = CodeWords * 4 - TotalCodeBytes;
  assert(BytesMod >= 0);
  for (int i = 0; i < BytesMod; i++)
    streamer.emitInt8(0xE3);

  if (info->ExceptionHandler)
    streamer.emitValue(
        MCSymbolRefExpr::create(info->ExceptionHandler,
                                MCSymbolRefExpr::VK_COFF_IMGREL32, context),
        4);
}

// Populate the .xdata section.  The format of .xdata on ARM64 is documented at
// https://docs.microsoft.com/en-us/cpp/build/arm64-exception-handling
static void ARM64EmitUnwindInfo(MCStreamer &streamer, WinEH::FrameInfo *info,
                                bool TryPacked = true,
                                bool HandlerData = false) {
  // Complete any pending continuation segments after .seh_handlerdata payload.
  if (info->HandlerDataStart) {
    WinEHCapturedHandlerData Captured =
        WinEHCaptureHandlerData(streamer, info->HandlerDataStart);
    for (size_t SI = info->NextSegmentToEmit; SI < info->Segments.size();
         ++SI) {
      ARM64EmitUnwindInfoForSegment(streamer, info, info->Segments[SI],
                                    /*TryPacked=*/false);
      WinEHReplayHandlerData(streamer, Captured);
    }
    info->HandlerDataStart = nullptr;
    info->NextSegmentToEmit = info->Segments.size();
    info->Instructions.clear();
    return;
  }
  // If this UNWIND_INFO already has a symbol, it's already been emitted.
  if (info->Symbol)
    return;
  // If there's no unwind info here (not even a terminating UOP_End), the
  // unwind info is considered bogus and skipped. If this was done in
  // response to an explicit .seh_handlerdata, the associated trailing
  // handler data is left orphaned in the xdata section.
  if (info->empty()) {
    info->EmitAttempted = true;
    return;
  }
  if (info->EmitAttempted) {
    // If we tried to emit unwind info before (due to an explicit
    // .seh_handlerdata directive), but skipped it (because there was no
    // valid information to emit at the time), and it later got valid unwind
    // opcodes, we can't emit it here, because the trailing handler data
    // was already emitted elsewhere in the xdata section.
    streamer.getContext().reportError(
        SMLoc(), "Earlier .seh_handlerdata for " + info->Function->getName() +
                     " skipped due to no unwind info at the time "
                     "(.seh_handlerdata too early?), but the function later "
                     "did get unwind info that can't be emitted");
    return;
  }

  simplifyARM64Opcodes(info->Instructions, false);
  for (auto &I : info->EpilogMap)
    simplifyARM64Opcodes(I.second.Instructions, true);

  int64_t RawFuncLength;
  if (!info->FuncletOrFuncEnd) {
    report_fatal_error("FuncletOrFuncEnd not set");
  } else {
    // FIXME: GetAbsDifference tries to compute the length of the function
    // immediately, before the whole file is emitted, but in general
    // that's impossible: the size in bytes of certain assembler directives
    // like .align and .fill is not known until the whole file is parsed and
    // relaxations are applied. Currently, GetAbsDifference fails with a fatal
    // error in that case. (We mostly don't hit this because inline assembly
    // specifying those directives is rare, and we don't normally try to
    // align loops on AArch64.)
    //
    // There are two potential approaches to delaying the computation. One,
    // we could emit something like ".word (endfunc-beginfunc)/4+0x10800000",
    // as long as we have some conservative estimate we could use to prove
    // that we don't need to split the unwind data. Emitting the constant
    // is straightforward, but there's no existing code for estimating the
    // size of the function.
    //
    // The other approach would be to use a dedicated, relaxable fragment,
    // which could grow to accommodate splitting the unwind data if
    // necessary. This is more straightforward, since it automatically works
    // without any new infrastructure, and it's consistent with how we handle
    // relaxation in other contexts.  But it would require some refactoring
    // to move parts of the pdata/xdata emission into the implementation of
    // a fragment. We could probably continue to encode the unwind codes
    // here, but we'd have to emit the pdata, the xdata header, and the
    // epilogue scopes later, since they depend on whether the we need to
    // split the unwind data.
    //
    // If this is fixed, remove code in AArch64ISelLowering.cpp that
    // disables loop alignment on Windows.
    RawFuncLength = GetAbsDifference(streamer, info->FuncletOrFuncEnd,
                                     info->Begin);
  }

  ARM64FindSegmentsInFunction(streamer, info, RawFuncLength);

  info->PrologCodeBytes = ARM64CountOfUnwindCodes(info->Instructions);
  if (info->ExceptionHandler && HandlerData && info->Segments.size() > 1) {
    ARM64EmitUnwindInfoForSegment(streamer, info, info->Segments[0], TryPacked);
    info->NextSegmentToEmit = 1;
    MCSymbol *HDStart = streamer.getContext().createTempSymbol();
    streamer.emitLabel(HDStart);
    info->HandlerDataStart = HDStart;
    return;
  }
  for (auto &S : info->Segments)
    ARM64EmitUnwindInfoForSegment(streamer, info, S, TryPacked);

  // Clear prolog instructions after unwind info is emitted for all segments.
  info->Instructions.clear();
}

static uint32_t ARMCountOfUnwindCodes(ArrayRef<WinEH::Instruction> Insns) {
  uint32_t Count = 0;
  for (const auto &I : Insns) {
    switch (static_cast<Win64EH::UnwindOpcodes>(I.Operation)) {
    default:
      llvm_unreachable("Unsupported ARM unwind code");
    case Win64EH::UOP_AllocSmall:
      Count += 1;
      break;
    case Win64EH::UOP_AllocLarge:
      Count += 3;
      break;
    case Win64EH::UOP_AllocHuge:
      Count += 4;
      break;
    case Win64EH::UOP_WideAllocMedium:
      Count += 2;
      break;
    case Win64EH::UOP_WideAllocLarge:
      Count += 3;
      break;
    case Win64EH::UOP_WideAllocHuge:
      Count += 4;
      break;
    case Win64EH::UOP_WideSaveRegMask:
      Count += 2;
      break;
    case Win64EH::UOP_SaveSP:
      Count += 1;
      break;
    case Win64EH::UOP_SaveRegsR4R7LR:
      Count += 1;
      break;
    case Win64EH::UOP_WideSaveRegsR4R11LR:
      Count += 1;
      break;
    case Win64EH::UOP_SaveFRegD8D15:
      Count += 1;
      break;
    case Win64EH::UOP_SaveRegMask:
      Count += 2;
      break;
    case Win64EH::UOP_SaveLR:
      Count += 2;
      break;
    case Win64EH::UOP_SaveFRegD0D15:
      Count += 2;
      break;
    case Win64EH::UOP_SaveFRegD16D31:
      Count += 2;
      break;
    case Win64EH::UOP_Nop:
    case Win64EH::UOP_WideNop:
    case Win64EH::UOP_End:
    case Win64EH::UOP_EndNop:
    case Win64EH::UOP_WideEndNop:
      Count += 1;
      break;
    case Win64EH::UOP_Custom: {
      int J;
      for (J = 3; J > 0; J--)
        if (I.Offset & (0xffu << (8 * J)))
          break;
      Count += J + 1;
      break;
    }
    }
  }
  return Count;
}

static uint32_t ARMCountOfInstructionBytes(ArrayRef<WinEH::Instruction> Insns,
                                           bool *HasCustom = nullptr) {
  uint32_t Count = 0;
  for (const auto &I : Insns) {
    switch (static_cast<Win64EH::UnwindOpcodes>(I.Operation)) {
    default:
      llvm_unreachable("Unsupported ARM unwind code");
    case Win64EH::UOP_AllocSmall:
    case Win64EH::UOP_AllocLarge:
    case Win64EH::UOP_AllocHuge:
      Count += 2;
      break;
    case Win64EH::UOP_WideAllocMedium:
    case Win64EH::UOP_WideAllocLarge:
    case Win64EH::UOP_WideAllocHuge:
      Count += 4;
      break;
    case Win64EH::UOP_WideSaveRegMask:
    case Win64EH::UOP_WideSaveRegsR4R11LR:
      Count += 4;
      break;
    case Win64EH::UOP_SaveSP:
      Count += 2;
      break;
    case Win64EH::UOP_SaveRegMask:
    case Win64EH::UOP_SaveRegsR4R7LR:
      Count += 2;
      break;
    case Win64EH::UOP_SaveFRegD8D15:
    case Win64EH::UOP_SaveFRegD0D15:
    case Win64EH::UOP_SaveFRegD16D31:
      Count += 4;
      break;
    case Win64EH::UOP_SaveLR:
      Count += 4;
      break;
    case Win64EH::UOP_Nop:
    case Win64EH::UOP_EndNop:
      Count += 2;
      break;
    case Win64EH::UOP_WideNop:
    case Win64EH::UOP_WideEndNop:
      Count += 4;
      break;
    case Win64EH::UOP_End:
      // This doesn't map to any instruction
      break;
    case Win64EH::UOP_Custom:
      // We can't reason about what instructions this maps to; return a
      // phony number to make sure we don't accidentally do epilog packing.
      Count += 1000;
      if (HasCustom)
        *HasCustom = true;
      break;
    }
  }
  return Count;
}

static void checkARMInstructions(MCStreamer &Streamer,
                                 ArrayRef<WinEH::Instruction> Insns,
                                 const MCSymbol *Begin, const MCSymbol *End,
                                 StringRef Name, StringRef Type) {
  if (!End)
    return;
  std::optional<int64_t> MaybeDistance =
      GetOptionalAbsDifference(Streamer, End, Begin);
  if (!MaybeDistance)
    return;
  uint32_t Distance = (uint32_t)*MaybeDistance;
  bool HasCustom = false;
  uint32_t InstructionBytes = ARMCountOfInstructionBytes(Insns, &HasCustom);
  if (HasCustom)
    return;
  if (Distance != InstructionBytes) {
    Streamer.getContext().reportError(
        SMLoc(), "Incorrect size for " + Name + " " + Type + ": " +
                     Twine(Distance) +
                     " bytes of instructions in range, but .seh directives "
                     "corresponding to " +
                     Twine(InstructionBytes) + " bytes\n");
  }
}

static bool isARMTerminator(const WinEH::Instruction &inst) {
  switch (static_cast<Win64EH::UnwindOpcodes>(inst.Operation)) {
  case Win64EH::UOP_End:
  case Win64EH::UOP_EndNop:
  case Win64EH::UOP_WideEndNop:
    return true;
  default:
    return false;
  }
}

// Unwind opcode encodings and restrictions are documented at
// https://docs.microsoft.com/en-us/cpp/build/arm-exception-handling
static void ARMEmitUnwindCode(MCStreamer &streamer,
                              const WinEH::Instruction &inst) {
  uint32_t w, lr;
  int i;
  switch (static_cast<Win64EH::UnwindOpcodes>(inst.Operation)) {
  default:
    llvm_unreachable("Unsupported ARM unwind code");
  case Win64EH::UOP_AllocSmall:
    assert((inst.Offset & 3) == 0);
    assert(inst.Offset / 4 <= 0x7f);
    streamer.emitInt8(inst.Offset / 4);
    break;
  case Win64EH::UOP_WideSaveRegMask:
    assert((inst.Register & ~0x5fff) == 0);
    lr = (inst.Register >> 14) & 1;
    w = 0x8000 | (inst.Register & 0x1fff) | (lr << 13);
    streamer.emitInt8((w >> 8) & 0xff);
    streamer.emitInt8((w >> 0) & 0xff);
    break;
  case Win64EH::UOP_SaveSP:
    assert(inst.Register <= 0x0f);
    streamer.emitInt8(0xc0 | inst.Register);
    break;
  case Win64EH::UOP_SaveRegsR4R7LR:
    assert(inst.Register >= 4 && inst.Register <= 7);
    assert(inst.Offset <= 1);
    streamer.emitInt8(0xd0 | (inst.Register - 4) | (inst.Offset << 2));
    break;
  case Win64EH::UOP_WideSaveRegsR4R11LR:
    assert(inst.Register >= 8 && inst.Register <= 11);
    assert(inst.Offset <= 1);
    streamer.emitInt8(0xd8 | (inst.Register - 8) | (inst.Offset << 2));
    break;
  case Win64EH::UOP_SaveFRegD8D15:
    assert(inst.Register >= 8 && inst.Register <= 15);
    streamer.emitInt8(0xe0 | (inst.Register - 8));
    break;
  case Win64EH::UOP_WideAllocMedium:
    assert((inst.Offset & 3) == 0);
    assert(inst.Offset / 4 <= 0x3ff);
    w = 0xe800 | (inst.Offset / 4);
    streamer.emitInt8((w >> 8) & 0xff);
    streamer.emitInt8((w >> 0) & 0xff);
    break;
  case Win64EH::UOP_SaveRegMask:
    assert((inst.Register & ~0x40ff) == 0);
    lr = (inst.Register >> 14) & 1;
    w = 0xec00 | (inst.Register & 0x0ff) | (lr << 8);
    streamer.emitInt8((w >> 8) & 0xff);
    streamer.emitInt8((w >> 0) & 0xff);
    break;
  case Win64EH::UOP_SaveLR:
    assert((inst.Offset & 3) == 0);
    assert(inst.Offset / 4 <= 0x0f);
    streamer.emitInt8(0xef);
    streamer.emitInt8(inst.Offset / 4);
    break;
  case Win64EH::UOP_SaveFRegD0D15:
    assert(inst.Register <= 15);
    assert(inst.Offset <= 15);
    assert(inst.Register <= inst.Offset);
    streamer.emitInt8(0xf5);
    streamer.emitInt8((inst.Register << 4) | inst.Offset);
    break;
  case Win64EH::UOP_SaveFRegD16D31:
    assert(inst.Register >= 16 && inst.Register <= 31);
    assert(inst.Offset >= 16 && inst.Offset <= 31);
    assert(inst.Register <= inst.Offset);
    streamer.emitInt8(0xf6);
    streamer.emitInt8(((inst.Register - 16) << 4) | (inst.Offset - 16));
    break;
  case Win64EH::UOP_AllocLarge:
    assert((inst.Offset & 3) == 0);
    assert(inst.Offset / 4 <= 0xffff);
    w = inst.Offset / 4;
    streamer.emitInt8(0xf7);
    streamer.emitInt8((w >> 8) & 0xff);
    streamer.emitInt8((w >> 0) & 0xff);
    break;
  case Win64EH::UOP_AllocHuge:
    assert((inst.Offset & 3) == 0);
    if (inst.Offset / 4 > 0xffffff) {
      streamer.getContext().reportError(
          SMLoc(), "stack allocation size exceeds ARMNT 24-bit unwind limit");
      return;
    }
    w = inst.Offset / 4;
    streamer.emitInt8(0xf8);
    streamer.emitInt8((w >> 16) & 0xff);
    streamer.emitInt8((w >> 8) & 0xff);
    streamer.emitInt8((w >> 0) & 0xff);
    break;
  case Win64EH::UOP_WideAllocLarge:
    assert((inst.Offset & 3) == 0);
    assert(inst.Offset / 4 <= 0xffff);
    w = inst.Offset / 4;
    streamer.emitInt8(0xf9);
    streamer.emitInt8((w >> 8) & 0xff);
    streamer.emitInt8((w >> 0) & 0xff);
    break;
  case Win64EH::UOP_WideAllocHuge:
    assert((inst.Offset & 3) == 0);
    if (inst.Offset / 4 > 0xffffff) {
      streamer.getContext().reportError(
          SMLoc(), "stack allocation size exceeds ARMNT 24-bit unwind limit");
      return;
    }
    w = inst.Offset / 4;
    streamer.emitInt8(0xfa);
    streamer.emitInt8((w >> 16) & 0xff);
    streamer.emitInt8((w >> 8) & 0xff);
    streamer.emitInt8((w >> 0) & 0xff);
    break;
  case Win64EH::UOP_Nop:
    streamer.emitInt8(0xfb);
    break;
  case Win64EH::UOP_WideNop:
    streamer.emitInt8(0xfc);
    break;
  case Win64EH::UOP_EndNop:
    streamer.emitInt8(0xfd);
    break;
  case Win64EH::UOP_WideEndNop:
    streamer.emitInt8(0xfe);
    break;
  case Win64EH::UOP_End:
    streamer.emitInt8(0xff);
    break;
  case Win64EH::UOP_Custom:
    for (i = 3; i > 0; i--)
      if (inst.Offset & (0xffu << (8 * i)))
        break;
    for (; i >= 0; i--)
      streamer.emitInt8((inst.Offset >> (8 * i)) & 0xff);
    break;
  }
}

// Check if an epilog exists as a subset of the end of a prolog (backwards).
// An epilog may end with one out of three different end opcodes; if this
// is the first epilog that shares opcodes with the prolog, we can tolerate
// that this opcode differs (and the caller will update the prolog to use
// the same end opcode as the epilog). If another epilog already shares
// opcodes with the prolog, the ending opcode must be a strict match.
static int getARMOffsetInProlog(const std::vector<WinEH::Instruction> &Prolog,
                                const std::vector<WinEH::Instruction> &Epilog,
                                bool CanTweakProlog) {
  // Can't find an epilog as a subset if it is longer than the prolog.
  if (Epilog.size() > Prolog.size())
    return -1;

  // Check that the epilog actually is a perfect match for the end (backwrds)
  // of the prolog.
  // If we can adjust the prolog afterwards, don't check that the end opcodes
  // match.
  int EndIdx = CanTweakProlog ? 1 : 0;
  for (int I = Epilog.size() - 1; I >= EndIdx; I--) {
    // TODO: Could also allow minor mismatches, e.g. "add sp, #16" vs
    // "push {r0-r3}".
    if (Prolog[I] != Epilog[Epilog.size() - 1 - I])
      return -1;
  }

  if (CanTweakProlog) {
    // Check that both prolog and epilog end with an expected end opcode.
    if (Prolog.front().Operation != Win64EH::UOP_End)
      return -1;
    if (Epilog.back().Operation != Win64EH::UOP_End &&
        Epilog.back().Operation != Win64EH::UOP_EndNop &&
        Epilog.back().Operation != Win64EH::UOP_WideEndNop)
      return -1;
  }

  // If the epilog was a subset of the prolog, find its offset.
  if (Epilog.size() == Prolog.size())
    return 0;
  return ARMCountOfUnwindCodes(ArrayRef<WinEH::Instruction>(
      &Prolog[Epilog.size()], Prolog.size() - Epilog.size()));
}

static int checkARMPackedEpilog(MCStreamer &streamer, WinEH::FrameInfo *info,
                                int PrologCodeBytes) {
  // Can only pack if there's one single epilog
  if (info->EpilogMap.size() != 1)
    return -1;

  const WinEH::FrameInfo::Epilog &EpilogInfo = info->EpilogMap.begin()->second;
  // Can only pack if the epilog is unconditional
  if (EpilogInfo.Condition != 0xe) // ARMCC::AL
    return -1;

  const std::vector<WinEH::Instruction> &Epilog = EpilogInfo.Instructions;
  // Make sure we have at least the trailing end opcode
  if (info->Instructions.empty() || Epilog.empty())
    return -1;

  // Check that the epilog actually is at the very end of the function,
  // otherwise it can't be packed.
  std::optional<int64_t> MaybeDistance = GetOptionalAbsDifference(
      streamer, info->FuncletOrFuncEnd, info->EpilogMap.begin()->first);
  if (!MaybeDistance)
    return -1;
  uint32_t DistanceFromEnd = (uint32_t)*MaybeDistance;
  uint32_t InstructionBytes = ARMCountOfInstructionBytes(Epilog);
  if (DistanceFromEnd != InstructionBytes)
    return -1;

  int RetVal = -1;
  // Even if we don't end up sharing opcodes with the prolog, we can still
  // write the offset as a packed offset, if the single epilog is located at
  // the end of the function and the offset (pointing after the prolog) fits
  // as a packed offset.
  if (PrologCodeBytes <= 31 &&
      PrologCodeBytes + ARMCountOfUnwindCodes(Epilog) <= 63)
    RetVal = PrologCodeBytes;

  int Offset =
      getARMOffsetInProlog(info->Instructions, Epilog, /*CanTweakProlog=*/true);
  if (Offset < 0)
    return RetVal;

  // Check that the offset and prolog size fits in the first word; it's
  // unclear whether the epilog count in the extension word can be taken
  // as packed epilog offset.
  if (Offset > 31 || PrologCodeBytes > 63)
    return RetVal;

  // Replace the regular end opcode of the prolog with the one from the
  // epilog.
  info->Instructions.front() = Epilog.back();

  // As we choose to express the epilog as part of the prolog, remove the
  // epilog from the map, so we don't try to emit its opcodes.
  info->EpilogMap.clear();
  return Offset;
}

static bool parseRegMask(unsigned Mask, bool &HasLR, bool &HasR11,
                         unsigned &Folded, int &IntRegs) {
  if (Mask & (1 << 14)) {
    HasLR = true;
    Mask &= ~(1 << 14);
  }
  if (Mask & (1 << 11)) {
    HasR11 = true;
    Mask &= ~(1 << 11);
  }
  Folded = 0;
  IntRegs = -1;
  if (!Mask)
    return true;
  int First = 0;
  // Shift right until we have the bits at the bottom
  while ((Mask & 1) == 0) {
    First++;
    Mask >>= 1;
  }
  if ((Mask & (Mask + 1)) != 0)
    return false; // Not a consecutive series of bits? Can't be packed.
  // Count the bits
  int N = 0;
  while (Mask & (1 << N))
    N++;
  if (First < 4) {
    if (First + N < 4)
      return false;
    Folded = 4 - First;
    N -= Folded;
    First = 4;
  }
  if (First > 4)
    return false; // Can't be packed
  if (N >= 1)
    IntRegs = N - 1;
  return true;
}

static bool tryARMPackedUnwind(MCStreamer &streamer, WinEH::FrameInfo *info,
                               uint32_t FuncLength) {
  int Step = 0;
  bool Homing = false;
  bool HasR11 = false;
  bool HasChain = false;
  bool HasLR = false;
  int IntRegs = -1;   // r4 - r(4+N)
  int FloatRegs = -1; // d8 - d(8+N)
  unsigned PF = 0;    // Number of extra pushed registers
  unsigned StackAdjust = 0;
  // Iterate over the prolog and check that all opcodes exactly match
  // the canonical order and form.
  for (const WinEH::Instruction &Inst : info->Instructions) {
    switch (Inst.Operation) {
    default:
      llvm_unreachable("Unsupported ARM unwind code");
    case Win64EH::UOP_Custom:
    case Win64EH::UOP_AllocLarge:
    case Win64EH::UOP_AllocHuge:
    case Win64EH::UOP_WideAllocLarge:
    case Win64EH::UOP_WideAllocHuge:
    case Win64EH::UOP_SaveFRegD0D15:
    case Win64EH::UOP_SaveFRegD16D31:
      // Can't be packed
      return false;
    case Win64EH::UOP_SaveSP:
      // Can't be packed; we can't rely on restoring sp from r11 when
      // unwinding a packed prologue.
      return false;
    case Win64EH::UOP_SaveLR:
      // Can't be present in a packed prologue
      return false;

    case Win64EH::UOP_End:
    case Win64EH::UOP_EndNop:
    case Win64EH::UOP_WideEndNop:
      if (Step != 0)
        return false;
      Step = 1;
      break;

    case Win64EH::UOP_SaveRegsR4R7LR:
    case Win64EH::UOP_WideSaveRegsR4R11LR:
      // push {r4-r11,lr}
      if (Step != 1 && Step != 2)
        return false;
      assert(Inst.Register >= 4 && Inst.Register <= 11); // r4-rX
      assert(Inst.Offset <= 1);                          // Lr
      IntRegs = Inst.Register - 4;
      if (Inst.Register == 11) {
        HasR11 = true;
        IntRegs--;
      }
      if (Inst.Offset)
        HasLR = true;
      Step = 3;
      break;

    case Win64EH::UOP_SaveRegMask:
      if (Step == 1 && Inst.Register == 0x0f) {
        // push {r0-r3}
        Homing = true;
        Step = 2;
        break;
      }
      [[fallthrough]];
    case Win64EH::UOP_WideSaveRegMask:
      if (Step != 1 && Step != 2)
        return false;
      // push {r4-r9,r11,lr}
      // push {r11,lr}
      // push {r1-r5}
      if (!parseRegMask(Inst.Register, HasLR, HasR11, PF, IntRegs))
        return false;
      Step = 3;
      break;

    case Win64EH::UOP_Nop:
      // mov r11, sp
      if (Step != 3 || !HasR11 || IntRegs >= 0 || PF > 0)
        return false;
      HasChain = true;
      Step = 4;
      break;
    case Win64EH::UOP_WideNop:
      // add.w r11, sp, #xx
      if (Step != 3 || !HasR11 || (IntRegs < 0 && PF == 0))
        return false;
      HasChain = true;
      Step = 4;
      break;

    case Win64EH::UOP_SaveFRegD8D15:
      if (Step != 1 && Step != 2 && Step != 3 && Step != 4)
        return false;
      assert(Inst.Register >= 8 && Inst.Register <= 15);
      if (Inst.Register == 15)
        return false; // Can't pack this case, R==7 means no IntRegs
      if (IntRegs >= 0)
        return false;
      FloatRegs = Inst.Register - 8;
      Step = 5;
      break;

    case Win64EH::UOP_AllocSmall:
    case Win64EH::UOP_WideAllocMedium:
      if (Step != 1 && Step != 2 && Step != 3 && Step != 4 && Step != 5)
        return false;
      if (PF > 0) // Can't have both folded and explicit stack allocation
        return false;
      if (Inst.Offset / 4 >= 0x3f4)
        return false;
      StackAdjust = Inst.Offset / 4;
      Step = 6;
      break;
    }
  }
  if (HasR11 && !HasChain) {
    if (IntRegs + 4 == 10) {
      // r11 stored, but not chaining; can be packed if already saving r4-r10
      // and we can fit r11 into this range.
      IntRegs++;
      HasR11 = false;
    } else
      return false;
  }
  if (HasChain && !HasLR)
    return false;

  // Packed uneind info can't express multiple epilogues.
  if (info->EpilogMap.size() > 1)
    return false;

  unsigned EF = 0;
  int Ret = 0;
  if (info->EpilogMap.size() == 0) {
    Ret = 3; // No epilogue
  } else {
    // As the prologue and epilogue aren't exact mirrors of each other,
    // we have to check the epilogue too and see if it matches what we've
    // concluded from the prologue.
    const WinEH::FrameInfo::Epilog &EpilogInfo =
        info->EpilogMap.begin()->second;
    if (EpilogInfo.Condition != 0xe) // ARMCC::AL
      return false;
    const std::vector<WinEH::Instruction> &Epilog = EpilogInfo.Instructions;
    std::optional<int64_t> MaybeDistance = GetOptionalAbsDifference(
        streamer, info->FuncletOrFuncEnd, info->EpilogMap.begin()->first);
    if (!MaybeDistance)
      return false;
    uint32_t DistanceFromEnd = (uint32_t)*MaybeDistance;
    uint32_t InstructionBytes = ARMCountOfInstructionBytes(Epilog);
    if (DistanceFromEnd != InstructionBytes)
      return false;

    bool GotStackAdjust = false;
    bool GotFloatRegs = false;
    bool GotIntRegs = false;
    bool GotHomingRestore = false;
    bool GotLRRestore = false;
    bool NeedsReturn = false;
    bool GotReturn = false;

    Step = 6;
    for (const WinEH::Instruction &Inst : Epilog) {
      switch (Inst.Operation) {
      default:
        llvm_unreachable("Unsupported ARM unwind code");
      case Win64EH::UOP_Custom:
      case Win64EH::UOP_AllocLarge:
      case Win64EH::UOP_AllocHuge:
      case Win64EH::UOP_WideAllocLarge:
      case Win64EH::UOP_WideAllocHuge:
      case Win64EH::UOP_SaveFRegD0D15:
      case Win64EH::UOP_SaveFRegD16D31:
      case Win64EH::UOP_SaveSP:
      case Win64EH::UOP_Nop:
      case Win64EH::UOP_WideNop:
        // Can't be packed in an epilogue
        return false;

      case Win64EH::UOP_AllocSmall:
      case Win64EH::UOP_WideAllocMedium:
        if (Inst.Offset / 4 >= 0x3f4)
          return false;
        if (Step == 6) {
          if (Homing && FloatRegs < 0 && IntRegs < 0 && StackAdjust == 0 &&
              PF == 0 && Inst.Offset == 16) {
            GotHomingRestore = true;
            Step = 10;
          } else {
            if (StackAdjust > 0) {
              // Got stack adjust in prologue too; must match.
              if (StackAdjust != Inst.Offset / 4)
                return false;
              GotStackAdjust = true;
            } else if (PF == Inst.Offset / 4) {
              // Folded prologue, non-folded epilogue
              StackAdjust = Inst.Offset / 4;
              GotStackAdjust = true;
            } else {
              // StackAdjust == 0 in prologue, mismatch
              return false;
            }
            Step = 7;
          }
        } else if (Step == 7 || Step == 8 || Step == 9) {
          if (!Homing || Inst.Offset != 16)
            return false;
          GotHomingRestore = true;
          Step = 10;
        } else
          return false;
        break;

      case Win64EH::UOP_SaveFRegD8D15:
        if (Step != 6 && Step != 7)
          return false;
        assert(Inst.Register >= 8 && Inst.Register <= 15);
        if (FloatRegs != (int)(Inst.Register - 8))
          return false;
        GotFloatRegs = true;
        Step = 8;
        break;

      case Win64EH::UOP_SaveRegsR4R7LR:
      case Win64EH::UOP_WideSaveRegsR4R11LR: {
        // push {r4-r11,lr}
        if (Step != 6 && Step != 7 && Step != 8)
          return false;
        assert(Inst.Register >= 4 && Inst.Register <= 11); // r4-rX
        assert(Inst.Offset <= 1);                          // Lr
        if (Homing && HasLR) {
          // If homing and LR is backed up, we can either restore LR here
          // and return with Ret == 1 or 2, or return with SaveLR below
          if (Inst.Offset) {
            GotLRRestore = true;
            NeedsReturn = true;
          } else {
            // Expecting a separate SaveLR below
          }
        } else {
          if (HasLR != (Inst.Offset == 1))
            return false;
        }
        GotLRRestore = Inst.Offset == 1;
        if (IntRegs < 0) // This opcode must include r4
          return false;
        int Expected = IntRegs;
        if (HasChain) {
          // Can't express r11 here unless IntRegs describe r4-r10
          if (IntRegs != 6)
            return false;
          Expected++;
        }
        if (Expected != (int)(Inst.Register - 4))
          return false;
        GotIntRegs = true;
        Step = 9;
        break;
      }

      case Win64EH::UOP_SaveRegMask:
      case Win64EH::UOP_WideSaveRegMask: {
        if (Step != 6 && Step != 7 && Step != 8)
          return false;
        // push {r4-r9,r11,lr}
        // push {r11,lr}
        // push {r1-r5}
        bool CurHasLR = false, CurHasR11 = false;
        int Regs;
        if (!parseRegMask(Inst.Register, CurHasLR, CurHasR11, EF, Regs))
          return false;
        if (EF > 0) {
          if (EF != PF && EF != StackAdjust)
            return false;
        }
        if (Homing && HasLR) {
          // If homing and LR is backed up, we can either restore LR here
          // and return with Ret == 1 or 2, or return with SaveLR below
          if (CurHasLR) {
            GotLRRestore = true;
            NeedsReturn = true;
          } else {
            // Expecting a separate SaveLR below
          }
        } else {
          if (CurHasLR != HasLR)
            return false;
          GotLRRestore = CurHasLR;
        }
        int Expected = IntRegs;
        if (HasChain) {
          // If we have chaining, the mask must have included r11.
          if (!CurHasR11)
            return false;
        } else if (Expected == 7) {
          // If we don't have chaining, the mask could still include r11,
          // expressed as part of IntRegs Instead.
          Expected--;
          if (!CurHasR11)
            return false;
        } else {
          // Neither HasChain nor r11 included in IntRegs, must not have r11
          // here either.
          if (CurHasR11)
            return false;
        }
        if (Expected != Regs)
          return false;
        GotIntRegs = true;
        Step = 9;
        break;
      }

      case Win64EH::UOP_SaveLR:
        if (Step != 6 && Step != 7 && Step != 8 && Step != 9)
          return false;
        if (!Homing || Inst.Offset != 20 || GotLRRestore)
          return false;
        GotLRRestore = true;
        GotHomingRestore = true;
        Step = 10;
        break;

      case Win64EH::UOP_EndNop:
      case Win64EH::UOP_WideEndNop:
        GotReturn = true;
        Ret = (Inst.Operation == Win64EH::UOP_EndNop) ? 1 : 2;
        [[fallthrough]];
      case Win64EH::UOP_End:
        if (Step != 6 && Step != 7 && Step != 8 && Step != 9 && Step != 10)
          return false;
        Step = 11;
        break;
      }
    }

    if (Step != 11)
      return false;
    if (StackAdjust > 0 && !GotStackAdjust && EF == 0)
      return false;
    if (FloatRegs >= 0 && !GotFloatRegs)
      return false;
    if (IntRegs >= 0 && !GotIntRegs)
      return false;
    if (Homing && !GotHomingRestore)
      return false;
    if (HasLR && !GotLRRestore)
      return false;
    if (NeedsReturn && !GotReturn)
      return false;
  }

  assert(PF == 0 || EF == 0 ||
         StackAdjust == 0); // Can't have adjust in all three
  if (PF > 0 || EF > 0) {
    StackAdjust = PF > 0 ? (PF - 1) : (EF - 1);
    assert(StackAdjust <= 3);
    StackAdjust |= 0x3f0;
    if (PF > 0)
      StackAdjust |= 1 << 2;
    if (EF > 0)
      StackAdjust |= 1 << 3;
  }

  assert(FuncLength <= 0x7FF && "FuncLength should have been checked earlier");
  int Flag = info->Fragment ? 0x02 : 0x01;
  int H = Homing ? 1 : 0;
  int L = HasLR ? 1 : 0;
  int C = HasChain ? 1 : 0;
  assert(IntRegs < 0 || FloatRegs < 0);
  unsigned Reg, R;
  if (IntRegs >= 0) {
    Reg = IntRegs;
    assert(Reg <= 7);
    R = 0;
  } else if (FloatRegs >= 0) {
    Reg = FloatRegs;
    assert(Reg < 7);
    R = 1;
  } else {
    // No int or float regs stored (except possibly R11,LR)
    Reg = 7;
    R = 1;
  }
  info->PackedInfo |= Flag << 0;
  info->PackedInfo |= (FuncLength & 0x7FF) << 2;
  info->PackedInfo |= (Ret & 0x3) << 13;
  info->PackedInfo |= H << 15;
  info->PackedInfo |= Reg << 16;
  info->PackedInfo |= R << 19;
  info->PackedInfo |= L << 20;
  info->PackedInfo |= C << 21;
  assert(StackAdjust <= 0x3ff);
  info->PackedInfo |= StackAdjust << 22;
  return true;
}

// Populate the .xdata section.  The format of .xdata on ARM is documented at
// https://docs.microsoft.com/en-us/cpp/build/arm-exception-handling
static void ARMEmitSplitSegment(MCStreamer &streamer, WinEH::FrameInfo *info,
                                size_t SI, MCSymbol *FirstSegLabel) {
  MCContext &context = streamer.getContext();
  auto &Seg = info->Segments[SI];
  MCSymbol *SegLabel = SI == 0 ? FirstSegLabel : context.createTempSymbol();
  Seg.Symbol = SegLabel;
  if (SI != 0) {
    streamer.emitValueToAlignment(Align(4));
    streamer.emitLabel(SegLabel);
  }

  uint32_t SegPrologBytes = ARMCountOfUnwindCodes(info->Instructions);
  uint32_t SegTotalBytes = SegPrologBytes;
  MapVector<MCSymbol *, uint32_t> SegEpilogIdx;
  SmallVector<MCSymbol *, 4> SegUniqueEpilogs;
  for (auto &EP : Seg.Epilogs) {
    SegEpilogIdx[EP.first] = SegTotalBytes;
    SegTotalBytes +=
        ARMCountOfUnwindCodes(info->EpilogMap[EP.first].Instructions);
    SegUniqueEpilogs.push_back(EP.first);
  }

  uint32_t SegCodeWords = (SegTotalBytes + 3) / 4;
  uint32_t SegEpilogCount = Seg.Epilogs.size();
  bool SegExtWord = SegEpilogCount > 31 || SegCodeWords > 15;
  uint32_t SegRow1Flags = 0;
  if (!SegExtWord) {
    SegRow1Flags |= (SegEpilogCount & 0x1F) << 23;
    SegRow1Flags |= (SegCodeWords & 0x0F) << 28;
  }
  if (info->ExceptionHandler)
    SegRow1Flags |= 1 << 20;
  if (info->Fragment || !Seg.HasProlog) // F (Fragment)
    SegRow1Flags |= 1 << 22;

  if (Seg.EndSym && Seg.BeginSym && Seg.EndSym != Seg.BeginSym) {
    const MCExpr *Diff = MCBinaryExpr::createSub(
        MCSymbolRefExpr::create(Seg.EndSym, context),
        MCSymbolRefExpr::create(Seg.BeginSym, context), context);
    int64_t Adj = Seg.EndOffset - Seg.Offset;
    if (Adj != 0)
      Diff = MCBinaryExpr::createAdd(
          Diff, MCConstantExpr::create(Adj, context), context);
    const MCExpr *LenExpr =
        MCBinaryExpr::createDiv(Diff, MCConstantExpr::create(2, context),
                                context);
    streamer.emitValue(
        MCBinaryExpr::createOr(
            LenExpr, MCConstantExpr::create(SegRow1Flags, context), context),
        4);
  } else {
    int64_t ByteLen = Seg.EndSym ? (Seg.EndOffset - Seg.Offset) : Seg.Length;
    uint32_t SegRow1 = (((uint32_t)(ByteLen / 2)) & 0x3FFFF) | SegRow1Flags;
    streamer.emitInt32(SegRow1);
  }

  if (SegExtWord) {
    if (SegCodeWords > 0xFF || SegEpilogCount > 0xFFFF) {
      context.reportError(info->FunctionLoc,
                          "SEH unwind data exceeds ARMNT .xdata limits in " +
                              info->Function->getName());
      return;
    }
    uint32_t SegRow2 =
        ((SegCodeWords & 0xFF) << 16) | (SegEpilogCount & 0xFFFF);
    streamer.emitInt32(SegRow2);
  }

  for (auto &EP : Seg.Epilogs) {
    unsigned Cond = info->EpilogMap[EP.first].Condition;
    uint32_t EpIdx = SegEpilogIdx[EP.first];
    if (EpIdx > 0xFF) {
      context.reportError(
          info->FunctionLoc,
          "Epilogue start index exceeds 8-bit ARMNT .xdata limit in " +
              info->Function->getName());
      return;
    }
    uint32_t EpFlags = ((Cond & 0xF) << 20) | ((EpIdx & 0xFF) << 24);
    if (Seg.BeginSym) {
      const MCExpr *Diff = MCBinaryExpr::createSub(
          MCSymbolRefExpr::create(EP.first, context),
          MCSymbolRefExpr::create(Seg.BeginSym, context), context);
      if (Seg.Offset != 0)
        Diff = MCBinaryExpr::createSub(
            Diff, MCConstantExpr::create(Seg.Offset, context), context);
      const MCExpr *OffExpr =
          MCBinaryExpr::createDiv(Diff, MCConstantExpr::create(2, context),
                                  context);
      streamer.emitValue(
          MCBinaryExpr::createOr(
              OffExpr, MCConstantExpr::create(EpFlags, context), context),
          4);
    } else {
      uint32_t RelOff = (uint32_t)((EP.second - Seg.Offset) / 2);
      streamer.emitInt32((RelOff & 0x3FFFF) | EpFlags);
    }
  }

  for (const WinEH::Instruction &Inst : llvm::reverse(info->Instructions))
    ARMEmitUnwindCode(streamer, Inst);
  for (MCSymbol *EpSym : SegUniqueEpilogs)
    for (const WinEH::Instruction &Inst :
         info->EpilogMap[EpSym].Instructions)
      ARMEmitUnwindCode(streamer, Inst);

  int32_t SegPad = (int32_t)(SegCodeWords * 4 - SegTotalBytes);
  for (int i = 0; i < SegPad; ++i)
    streamer.emitInt8(0xFB);

  if (info->ExceptionHandler)
    streamer.emitValue(
        MCSymbolRefExpr::create(info->ExceptionHandler,
                                MCSymbolRefExpr::VK_COFF_IMGREL32, context),
        4);
}

static void ARMEmitUnwindInfo(MCStreamer &streamer, WinEH::FrameInfo *info,
                              bool TryPacked = true,
                              bool HandlerData = false) {
  // Complete any pending continuation segments after .seh_handlerdata payload.
  if (info->HandlerDataStart) {
    WinEHCapturedHandlerData Captured =
        WinEHCaptureHandlerData(streamer, info->HandlerDataStart);
    for (size_t SI = info->NextSegmentToEmit; SI < info->Segments.size();
         ++SI) {
      ARMEmitSplitSegment(streamer, info, SI, nullptr);
      WinEHReplayHandlerData(streamer, Captured);
    }
    info->HandlerDataStart = nullptr;
    info->NextSegmentToEmit = info->Segments.size();
    info->Instructions.clear();
    return;
  }
  // If this UNWIND_INFO already has a symbol, it's already been emitted.
  if (info->Symbol)
    return;
  // If there's no unwind info here (not even a terminating UOP_End), the
  // unwind info is considered bogus and skipped. If this was done in
  // response to an explicit .seh_handlerdata, the associated trailing
  // handler data is left orphaned in the xdata section.
  if (info->empty()) {
    info->EmitAttempted = true;
    return;
  }
  if (info->EmitAttempted) {
    // If we tried to emit unwind info before (due to an explicit
    // .seh_handlerdata directive), but skipped it (because there was no
    // valid information to emit at the time), and it later got valid unwind
    // opcodes, we can't emit it here, because the trailing handler data
    // was already emitted elsewhere in the xdata section.
    streamer.getContext().reportError(
        SMLoc(), "Earlier .seh_handlerdata for " + info->Function->getName() +
                     " skipped due to no unwind info at the time "
                     "(.seh_handlerdata too early?), but the function later "
                     "did get unwind info that can't be emitted");
    return;
  }

  MCContext &context = streamer.getContext();
  MCSymbol *Label = context.createTempSymbol();

  streamer.emitValueToAlignment(Align(4));
  streamer.emitLabel(Label);
  info->Symbol = Label;

  if (!info->PrologEnd)
    streamer.getContext().reportError(SMLoc(), "Prologue in " +
                                                   info->Function->getName() +
                                                   " not correctly terminated");

  if (info->PrologEnd && !info->Fragment)
    checkARMInstructions(streamer, info->Instructions, info->Begin,
                         info->PrologEnd, info->Function->getName(),
                         "prologue");
  for (auto &I : info->EpilogMap) {
    MCSymbol *EpilogStart = I.first;
    auto &Epilog = I.second;
    checkARMInstructions(streamer, Epilog.Instructions, EpilogStart, Epilog.End,
                         info->Function->getName(), "epilogue");
    if (Epilog.Instructions.empty() ||
        !isARMTerminator(Epilog.Instructions.back()))
      streamer.getContext().reportError(
          SMLoc(), "Epilogue in " + info->Function->getName() +
                       " not correctly terminated");
  }

  std::optional<int64_t> RawFuncLength;
  const MCExpr *FuncLengthExpr = nullptr;
  if (!info->FuncletOrFuncEnd) {
    report_fatal_error("FuncletOrFuncEnd not set");
  } else {
    // As the size of many thumb2 instructions isn't known until later,
    // we can't always rely on being able to calculate the absolute
    // length of the function here. If we can't calculate it, defer it
    // to a relocation.
    //
    // In such a case, we won't know if the function is too long so that
    // the unwind info would need to be split (but this isn't implemented
    // anyway).
    RawFuncLength =
        GetOptionalAbsDifference(streamer, info->FuncletOrFuncEnd, info->Begin);
    if (!RawFuncLength)
      FuncLengthExpr =
          GetSubDivExpr(streamer, info->FuncletOrFuncEnd, info->Begin, 2);
  }
  uint32_t FuncLength = 0;
  if (RawFuncLength)
    FuncLength = (uint32_t)*RawFuncLength / 2;

  // Split functions exceeding the 18-bit ARMNT halfword length limit
  // (0x3FFFF * 2 = 524,286 bytes) into multiple .pdata/.xdata segments,
  // marking continuation segments with F=1 (Fragment).
  bool NeedsSplit = RawFuncLength && FuncLength > 0x3FFFF;
  if (!RawFuncLength) {
    auto *OS = static_cast<MCObjectStreamer *>(&streamer);
    int64_t UpperBound = EstimateV3UpperBoundDistance(
        OS->getAssembler(), info->Begin, info->FuncletOrFuncEnd);
    if (UpperBound > 0x7FFFE)
      NeedsSplit = true;
  }
  if (NeedsSplit) {
    if (RawFuncLength) {
      struct EpilogRange {
        MCSymbol *Start;
        int64_t Offset;
        int64_t End;
      };
      SmallVector<EpilogRange, 4> Epilogs;
      for (auto &I : info->EpilogMap) {
        int64_t EpOff = GetAbsDifference(streamer, I.first, info->Begin);
        int64_t EpEnd = GetAbsDifference(streamer, I.second.End, info->Begin);
        Epilogs.push_back({I.first, EpOff, EpEnd});
      }
      llvm::sort(Epilogs, [](const EpilogRange &A, const EpilogRange &B) {
        return A.Offset < B.Offset;
      });

      constexpr int64_t SegLimit = 0x7FFFC; // <= 0x3FFFF * 2, 4-byte aligned
      int64_t SegOffset = 0;
      size_t E = 0;
      while (*RawFuncLength - SegOffset > SegLimit) {
        int64_t SegLength = SegLimit;
        int64_t SegEnd = SegOffset + SegLength;
        MapVector<MCSymbol *, int64_t> EpilogsInSeg;
        while (E < Epilogs.size() && Epilogs[E].End <= SegEnd) {
          EpilogsInSeg[Epilogs[E].Start] = Epilogs[E].Offset;
          ++E;
        }
        if (E < Epilogs.size() && Epilogs[E].Offset < SegEnd)
          SegLength = Epilogs[E].Offset - SegOffset;
        WinEH::FrameInfo::Segment Seg(SegOffset, SegLength, SegOffset == 0);
        Seg.Epilogs = std::move(EpilogsInSeg);
        info->Segments.push_back(std::move(Seg));
        SegOffset += SegLength;
      }
      WinEH::FrameInfo::Segment LastSeg(SegOffset, *RawFuncLength - SegOffset,
                                        SegOffset == 0);
      for (; E < Epilogs.size(); ++E)
        LastSeg.Epilogs[Epilogs[E].Start] = Epilogs[E].Offset;
      info->Segments.push_back(std::move(LastSeg));
    } else {
      auto *OS = static_cast<MCObjectStreamer *>(&streamer);
      MCAssembler &Asm = OS->getAssembler();
      constexpr int64_t SegLimit = 0x7F000; // conservative <= 0x7FFFC
      auto makeFragSym = [&](MCFragment *F, uint64_t FragOff) -> MCSymbol * {
        MCSymbol *Sym = context.createTempSymbol();
        Sym->setFragment(F);
        Sym->setOffset(FragOff);
        Asm.registerSymbol(*Sym);
        return Sym;
      };
      auto fragUpperBound = [&](const MCFragment *F) -> int64_t {
        MCFragment::FragmentType Kind = F->getKind();
        if (Kind == MCFragment::FT_Data)
          return static_cast<int64_t>(F->getSize());
        if (Kind == MCFragment::FT_Relaxable)
          return static_cast<int64_t>(F->getFixedSize()) +
                 static_cast<int64_t>(std::max<size_t>(F->getVarSize(), 4));
        if (Kind == MCFragment::FT_Align)
          return static_cast<int64_t>(F->getFixedSize()) +
                 static_cast<int64_t>(F->getAlignment().value());
        if (Kind == MCFragment::FT_PrefAlign)
          return static_cast<int64_t>(F->getFixedSize()) +
                 static_cast<int64_t>(F->getPrefAlignPreferred().value());
        if (Kind == MCFragment::FT_Fill) {
          const auto &FF = cast<MCFillFragment>(*F);
          int64_t Count = 0;
          if (FF.getNumValues().evaluateAsAbsolute(Count, Asm) && Count >= 0)
            return static_cast<int64_t>(FF.getFixedSize()) +
                   Count * static_cast<int64_t>(FF.getValueSize());
          return SegLimit + 1;
        }
        if (Kind == MCFragment::FT_Nops) {
          const auto &NF = cast<MCNopsFragment>(*F);
          return static_cast<int64_t>(NF.getFixedSize()) + NF.getNumBytes();
        }
        return 16;
      };

      DenseMap<const MCFragment *, SmallVector<MCSymbol *, 2>> EpStartsByFrag;
      DenseMap<const MCFragment *, unsigned> EpEndsInFrag;
      for (auto &I : info->EpilogMap) {
        EpStartsByFrag[I.first->getFragment()].push_back(I.first);
        if (I.second.End)
          EpEndsInFrag[I.second.End->getFragment()]++;
      }
      for (auto &KV : EpStartsByFrag) {
        llvm::sort(KV.second, [](MCSymbol *A, MCSymbol *B) {
          return A->getOffset() < B->getOffset();
        });
      }

      MCFragment *StartFrag = info->Begin->getFragment();
      MCFragment *EndFrag = info->FuncletOrFuncEnd->getFragment();
      const MCSymbol *CurBeginSym = info->Begin;
      int64_t CurBeginOff = 0;
      int64_t CurBound = 0;
      MapVector<MCSymbol *, int64_t> CurEpilogs;
      unsigned ActiveEpilogs = 0;

      for (MCFragment *F = StartFrag; F; F = F->getNext()) {
        int64_t FStart = (F == StartFrag) ? info->Begin->getOffset() : 0;
        int64_t FEnd = (F == EndFrag) ? info->FuncletOrFuncEnd->getOffset()
                                      : fragUpperBound(F);
        int64_t FSize = std::max<int64_t>(0, FEnd - FStart);

        if (CurBound > 0 && CurBound + FSize > SegLimit && ActiveEpilogs == 0) {
          MCSymbol *Boundary = makeFragSym(F, 0);
          WinEH::FrameInfo::Segment Seg(CurBeginOff, 0,
                                        info->Segments.empty());
          Seg.BeginSym = CurBeginSym;
          Seg.EndSym = Boundary;
          Seg.EndOffset = 0;
          Seg.Epilogs = std::move(CurEpilogs);
          info->Segments.push_back(std::move(Seg));
          CurBeginSym = Boundary;
          CurBeginOff = 0;
          CurBound = 0;
          CurEpilogs.clear();
        }

        auto EpIt = EpStartsByFrag.find(F);
        if (EpIt != EpStartsByFrag.end()) {
          for (MCSymbol *EpSym : EpIt->second) {
            CurEpilogs[EpSym] = 0;
            ++ActiveEpilogs;
          }
        }
        auto EndIt = EpEndsInFrag.find(F);
        if (EndIt != EpEndsInFrag.end()) {
          assert(ActiveEpilogs >= EndIt->second);
          ActiveEpilogs -= EndIt->second;
        }

        if (FSize > SegLimit && CurEpilogs.empty() && ActiveEpilogs == 0) {
          const MCSymbol *FragBaseSym =
              (F == StartFrag && FStart == 0) ? info->Begin
                                              : makeFragSym(F, FStart);
          int64_t ChunkOff = 0;
          while (FSize - ChunkOff > SegLimit) {
            WinEH::FrameInfo::Segment Seg(ChunkOff, SegLimit,
                                          info->Segments.empty());
            Seg.BeginSym = FragBaseSym;
            Seg.EndSym = FragBaseSym;
            Seg.EndOffset = ChunkOff + SegLimit;
            info->Segments.push_back(std::move(Seg));
            ChunkOff += SegLimit;
          }
          CurBeginSym = FragBaseSym;
          CurBeginOff = ChunkOff;
          CurBound = FSize - ChunkOff;
        } else {
          CurBound += FSize;
        }

        if (F == EndFrag)
          break;
      }

      WinEH::FrameInfo::Segment LastSeg(CurBeginOff, 0,
                                        info->Segments.empty());
      LastSeg.BeginSym = CurBeginSym;
      LastSeg.EndSym = info->FuncletOrFuncEnd;
      LastSeg.EndOffset = 0;
      LastSeg.Epilogs = std::move(CurEpilogs);
      info->Segments.push_back(std::move(LastSeg));
    }

    if (info->ExceptionHandler && HandlerData && info->Segments.size() > 1) {
      ARMEmitSplitSegment(streamer, info, 0, Label);
      info->NextSegmentToEmit = 1;
      MCSymbol *HDStart = context.createTempSymbol();
      streamer.emitLabel(HDStart);
      info->HandlerDataStart = HDStart;
      return;
    }

    for (size_t SI = 0; SI < info->Segments.size(); ++SI)
      ARMEmitSplitSegment(streamer, info, SI, Label);
    info->NextSegmentToEmit = info->Segments.size();
    info->Instructions.clear();
    return;
  }
  uint32_t PrologCodeBytes = ARMCountOfUnwindCodes(info->Instructions);
  uint32_t TotalCodeBytes = PrologCodeBytes;

  if (!info->ExceptionHandler && RawFuncLength && FuncLength <= 0x7ff &&
      TryPacked) {
    // No exception handlers; check if the prolog and epilog matches the
    // patterns that can be described by the packed format. If we don't
    // know the exact function length yet, we can't do this.

    // info->Symbol was already set even if we didn't actually write any
    // unwind info there. Keep using that as indicator that this unwind
    // info has been generated already.

    if (tryARMPackedUnwind(streamer, info, FuncLength))
      return;
  }

  int PackedEpilogOffset =
      checkARMPackedEpilog(streamer, info, PrologCodeBytes);

  // Process epilogs.
  MapVector<MCSymbol *, uint32_t> EpilogInfo;
  // Epilogs processed so far.
  std::vector<MCSymbol *> AddedEpilogs;

  bool CanTweakProlog = true;
  for (auto &I : info->EpilogMap) {
    MCSymbol *EpilogStart = I.first;
    auto &EpilogInstrs = I.second.Instructions;
    uint32_t CodeBytes = ARMCountOfUnwindCodes(EpilogInstrs);

    MCSymbol *MatchingEpilog =
        FindMatchingEpilog(EpilogInstrs, AddedEpilogs, info);
    int PrologOffset;
    if (MatchingEpilog) {
      assert(EpilogInfo.contains(MatchingEpilog) &&
             "Duplicate epilog not found");
      EpilogInfo[EpilogStart] = EpilogInfo.lookup(MatchingEpilog);
      // Clear the unwind codes in the EpilogMap, so that they don't get output
      // in the logic below.
      EpilogInstrs.clear();
    } else if ((PrologOffset = getARMOffsetInProlog(
                    info->Instructions, EpilogInstrs, CanTweakProlog)) >= 0) {
      if (CanTweakProlog) {
        // Replace the regular end opcode of the prolog with the one from the
        // epilog.
        info->Instructions.front() = EpilogInstrs.back();
        // Later epilogs need a strict match for the end opcode.
        CanTweakProlog = false;
      }
      EpilogInfo[EpilogStart] = PrologOffset;
      // Clear the unwind codes in the EpilogMap, so that they don't get output
      // in the logic below.
      EpilogInstrs.clear();
    } else {
      EpilogInfo[EpilogStart] = TotalCodeBytes;
      TotalCodeBytes += CodeBytes;
      AddedEpilogs.push_back(EpilogStart);
    }
  }

  // Code Words, Epilog count, F, E, X, Vers, Function Length
  uint32_t row1 = 0x0;
  uint32_t CodeWords = TotalCodeBytes / 4;
  uint32_t CodeWordsMod = TotalCodeBytes % 4;
  if (CodeWordsMod)
    CodeWords++;
  uint32_t EpilogCount =
      PackedEpilogOffset >= 0 ? PackedEpilogOffset : info->EpilogMap.size();
  bool ExtensionWord = EpilogCount > 31 || CodeWords > 15;
  if (!ExtensionWord) {
    row1 |= (EpilogCount & 0x1F) << 23;
    row1 |= (CodeWords & 0x0F) << 28;
  }
  if (info->ExceptionHandler) // X
    row1 |= 1 << 20;
  if (PackedEpilogOffset >= 0) // E
    row1 |= 1 << 21;
  if (info->Fragment) // F
    row1 |= 1 << 22;
  row1 |= FuncLength & 0x3FFFF;
  if (RawFuncLength)
    streamer.emitInt32(row1);
  else
    streamer.emitValue(
        MCBinaryExpr::createOr(FuncLengthExpr,
                               MCConstantExpr::create(row1, context), context),
        4);

  // Extended Code Words, Extended Epilog Count
  if (ExtensionWord) {
    // FIXME: We should be able to split unwind info into multiple sections.
    if (CodeWords > 0xFF || EpilogCount > 0xFFFF)
      report_fatal_error("SEH unwind data splitting not yet implemented");
    uint32_t row2 = 0x0;
    row2 |= (CodeWords & 0xFF) << 16;
    row2 |= (EpilogCount & 0xFFFF);
    streamer.emitInt32(row2);
  }

  if (PackedEpilogOffset < 0) {
    // Epilog Start Index, Epilog Start Offset
    for (auto &I : EpilogInfo) {
      MCSymbol *EpilogStart = I.first;
      uint32_t EpilogIndex = I.second;
      if (EpilogIndex > 0xFF) {
        context.reportError(
            info->FunctionLoc,
            "Epilogue start index exceeds 8-bit ARMNT .xdata limit in " +
                info->Function->getName());
        return;
      }

      std::optional<int64_t> MaybeEpilogOffset =
          GetOptionalAbsDifference(streamer, EpilogStart, info->Begin);
      const MCExpr *OffsetExpr = nullptr;
      uint32_t EpilogOffset = 0;
      if (MaybeEpilogOffset)
        EpilogOffset = *MaybeEpilogOffset / 2;
      else
        OffsetExpr = GetSubDivExpr(streamer, EpilogStart, info->Begin, 2);

      assert(info->EpilogMap.contains(EpilogStart));
      unsigned Condition = info->EpilogMap[EpilogStart].Condition;
      assert(Condition <= 0xf);

      uint32_t row3 = EpilogOffset;
      row3 |= Condition << 20;
      row3 |= (EpilogIndex & 0xFF) << 24;
      if (MaybeEpilogOffset)
        streamer.emitInt32(row3);
      else
        streamer.emitValue(
            MCBinaryExpr::createOr(
                OffsetExpr, MCConstantExpr::create(row3, context), context),
            4);
    }
  }

  // Emit prolog unwind instructions (in reverse order).
  size_t numInst = info->Instructions.size();
  for (size_t c = 0; c < numInst; ++c) {
    WinEH::Instruction inst = info->Instructions.back();
    info->Instructions.pop_back();
    ARMEmitUnwindCode(streamer, inst);
  }

  // Emit epilog unwind instructions
  for (auto &I : info->EpilogMap) {
    auto &EpilogInstrs = I.second.Instructions;
    for (const WinEH::Instruction &inst : EpilogInstrs)
      ARMEmitUnwindCode(streamer, inst);
  }

  int32_t BytesMod = CodeWords * 4 - TotalCodeBytes;
  assert(BytesMod >= 0);
  for (int i = 0; i < BytesMod; i++)
    streamer.emitInt8(0xFB);

  if (info->ExceptionHandler)
    streamer.emitValue(
        MCSymbolRefExpr::create(info->ExceptionHandler,
                                MCSymbolRefExpr::VK_COFF_IMGREL32, context),
        4);
}

static void ARM64EmitRuntimeFunction(MCStreamer &streamer,
                                     const WinEH::FrameInfo *info) {
  MCContext &context = streamer.getContext();

  streamer.emitValueToAlignment(Align(4));
  for (const auto &S : info->Segments) {
    EmitSymbolRefWithOfs(streamer, info->Begin, S.Offset);
    if (info->PackedInfo)
      streamer.emitInt32(info->PackedInfo);
    else
      streamer.emitValue(
          MCSymbolRefExpr::create(S.Symbol, MCSymbolRefExpr::VK_COFF_IMGREL32,
                                  context),
          4);
  }
}


static void ARMEmitRuntimeFunction(MCStreamer &streamer,
                                   const WinEH::FrameInfo *info) {
  MCContext &context = streamer.getContext();

  streamer.emitValueToAlignment(Align(4));
  if (!info->Segments.empty()) {
    for (const auto &S : info->Segments) {
      if (S.BeginSym)
        EmitSymbolRefWithOfsAndAdjust(streamer, info->Begin, S.BeginSym,
                                      S.Offset);
      else
        EmitSymbolRefWithOfs(streamer, info->Begin, S.Offset);
      streamer.emitValue(
          MCSymbolRefExpr::create(S.Symbol, MCSymbolRefExpr::VK_COFF_IMGREL32,
                                  context),
          4);
    }
    return;
  }
  EmitSymbolRefWithOfs(streamer, info->Begin, info->Begin);
  if (info->PackedInfo)
    streamer.emitInt32(info->PackedInfo);
  else
    streamer.emitValue(
        MCSymbolRefExpr::create(info->Symbol, MCSymbolRefExpr::VK_COFF_IMGREL32,
                                context),
        4);
}

void llvm::Win64EH::ARM64UnwindEmitter::Emit(MCStreamer &Streamer) const {
  // Emit the unwind info structs first.
  for (const auto &CFI : Streamer.getWinFrameInfos()) {
    WinEH::FrameInfo *Info = CFI.get();
    if (Info->empty())
      continue;
    MCSection *XData = Streamer.getAssociatedXDataSection(CFI->TextSection);
    Streamer.switchSection(XData);
    ARM64EmitUnwindInfo(Streamer, Info);
  }

  // Now emit RUNTIME_FUNCTION entries.
  for (const auto &CFI : Streamer.getWinFrameInfos()) {
    WinEH::FrameInfo *Info = CFI.get();
    // ARM64EmitUnwindInfo above clears the info struct, so we can't check
    // empty here. But if a Symbol is set, we should create the corresponding
    // pdata entry.
    if (!Info->Symbol)
      continue;
    MCSection *PData = Streamer.getAssociatedPDataSection(CFI->TextSection);
    Streamer.switchSection(PData);
    ARM64EmitRuntimeFunction(Streamer, Info);
  }
}

void llvm::Win64EH::ARM64UnwindEmitter::EmitUnwindInfo(MCStreamer &Streamer,
                                                       WinEH::FrameInfo *info,
                                                       bool HandlerData) const {
  // Called if there's an .seh_handlerdata directive before the end of the
  // function. This forces writing the xdata record already here - and
  // in this case, the function isn't actually ended already, but the xdata
  // record needs to know the function length. In these cases, if the funclet
  // end hasn't been marked yet, the xdata function length won't cover the
  // whole function, only up to this point.
  if (!info->FuncletOrFuncEnd) {
    Streamer.switchSection(info->TextSection);
    info->FuncletOrFuncEnd = Streamer.emitCFILabel();
  }
  // Switch sections (the static function above is meant to be called from
  // here and from Emit().
  MCSection *XData = Streamer.getAssociatedXDataSection(info->TextSection);
  Streamer.switchSection(XData);
  ARM64EmitUnwindInfo(Streamer, info, /* TryPacked = */ !HandlerData,
                      HandlerData);
}

void llvm::Win64EH::ARMUnwindEmitter::Emit(MCStreamer &Streamer) const {
  // Emit the unwind info structs first.
  for (const auto &CFI : Streamer.getWinFrameInfos()) {
    WinEH::FrameInfo *Info = CFI.get();
    if (Info->empty())
      continue;
    MCSection *XData = Streamer.getAssociatedXDataSection(CFI->TextSection);
    Streamer.switchSection(XData);
    ARMEmitUnwindInfo(Streamer, Info);
  }

  // Now emit RUNTIME_FUNCTION entries.
  for (const auto &CFI : Streamer.getWinFrameInfos()) {
    WinEH::FrameInfo *Info = CFI.get();
    // ARMEmitUnwindInfo above clears the info struct, so we can't check
    // empty here. But if a Symbol is set, we should create the corresponding
    // pdata entry.
    if (!Info->Symbol)
      continue;
    MCSection *PData = Streamer.getAssociatedPDataSection(CFI->TextSection);
    Streamer.switchSection(PData);
    ARMEmitRuntimeFunction(Streamer, Info);
  }
}

void llvm::Win64EH::ARMUnwindEmitter::EmitUnwindInfo(MCStreamer &Streamer,
                                                     WinEH::FrameInfo *info,
                                                     bool HandlerData) const {
  // Called if there's an .seh_handlerdata directive before the end of the
  // function. This forces writing the xdata record already here - and
  // in this case, the function isn't actually ended already, but the xdata
  // record needs to know the function length. In these cases, if the funclet
  // end hasn't been marked yet, the xdata function length won't cover the
  // whole function, only up to this point.
  if (!info->FuncletOrFuncEnd) {
    Streamer.switchSection(info->TextSection);
    info->FuncletOrFuncEnd = Streamer.emitCFILabel();
  }
  // Switch sections (the static function above is meant to be called from
  // here and from Emit().
  MCSection *XData = Streamer.getAssociatedXDataSection(info->TextSection);
  Streamer.switchSection(XData);
  ARMEmitUnwindInfo(Streamer, info, /* TryPacked = */ !HandlerData,
                    HandlerData);
}

//===----------------------------------------------------------------------===//
// RISC-V 64-bit Windows Unwind Information (.pdata / .xdata)
//===----------------------------------------------------------------------===//

static uint32_t
RISCV64CountOfUnwindCodes(ArrayRef<WinEH::Instruction> Insns) {
  uint32_t Count = 0;
  for (const auto &I : Insns) {
    switch (static_cast<Win64EH::UnwindOpcodes>(I.Operation)) {
    default:
      llvm_unreachable("Unsupported RISC-V64 Windows unwind code");
    case Win64EH::UOP_RV_AllocSmallC:
    case Win64EH::UOP_RV_AllocSmall:
    case Win64EH::UOP_RV_SetFPC:
    case Win64EH::UOP_RV_SetFP:
    case Win64EH::UOP_RV_SaveNextC:
    case Win64EH::UOP_RV_SaveNext:
    case Win64EH::UOP_RV_SSPushRA:
    case Win64EH::UOP_RV_SSPushRAC:
    case Win64EH::UOP_RV_Lpad:
    case Win64EH::UOP_RV_TrapFrame:
    case Win64EH::UOP_RV_MachineFrame:
    case Win64EH::UOP_RV_Context:
    case Win64EH::UOP_RV_NopC:
    case Win64EH::UOP_RV_Nop:
    case Win64EH::UOP_RV_End:
    case Win64EH::UOP_RV_EndChain:
    case Win64EH::UOP_RV_ClearUnwoundToCall:
    case Win64EH::UOP_RV_EndRetC:
    case Win64EH::UOP_RV_EndRet:
      Count += 1;
      break;
    case Win64EH::UOP_RV_SaveRegC:
    case Win64EH::UOP_RV_SaveReg:
    case Win64EH::UOP_RV_SaveFRegC:
    case Win64EH::UOP_RV_SaveFReg:
    case Win64EH::UOP_RV_AllocMedium:
    case Win64EH::UOP_RV_AddFP:
    case Win64EH::UOP_RV_AllocV:
      Count += 2;
      break;
    case Win64EH::UOP_RV_SaveVReg:
      Count += 3;
      break;
    case Win64EH::UOP_RV_SaveRegFar:
    case Win64EH::UOP_RV_AllocLarge:
    case Win64EH::UOP_RV_AllocChkStk:
      Count += 4;
      break;
    }
  }
  return Count;
}

static uint32_t RISCV64CountOfInstructions(ArrayRef<WinEH::Instruction> Insns,
                                           bool IsProlog) {
  uint32_t Bytes = 0;
  for (const auto &I : Insns) {
    switch (static_cast<Win64EH::UnwindOpcodes>(I.Operation)) {
    default:
      llvm_unreachable("Unsupported RISC-V64 Windows unwind code");
    case Win64EH::UOP_RV_AllocSmallC:
    case Win64EH::UOP_RV_SaveRegC:
    case Win64EH::UOP_RV_SaveFRegC:
    case Win64EH::UOP_RV_SetFPC:
    case Win64EH::UOP_RV_SaveNextC:
    case Win64EH::UOP_RV_SSPushRAC:
    case Win64EH::UOP_RV_NopC:
      Bytes += 2;
      break;
    case Win64EH::UOP_RV_AllocSmall:
    case Win64EH::UOP_RV_SaveReg:
    case Win64EH::UOP_RV_SaveFReg:
    case Win64EH::UOP_RV_SetFP:
    case Win64EH::UOP_RV_SaveNext:
    case Win64EH::UOP_RV_AllocChkStk:
    case Win64EH::UOP_RV_SSPushRA:
    case Win64EH::UOP_RV_AllocV:
    case Win64EH::UOP_RV_SaveVReg:
    case Win64EH::UOP_RV_Nop:
      Bytes += 4;
      break;
    case Win64EH::UOP_RV_AllocMedium:
    case Win64EH::UOP_RV_AddFP:
      Bytes += I.Register ? 8 : 4;
      break;
    case Win64EH::UOP_RV_SaveRegFar:
      Bytes += (I.Register2 & 2) ? 12 : 8;
      break;
    case Win64EH::UOP_RV_AllocLarge:
      Bytes += 8;
      break;
    case Win64EH::UOP_RV_Lpad:
      Bytes += IsProlog ? 4 : 0;
      break;
    case Win64EH::UOP_RV_EndRetC:
      Bytes += IsProlog ? 0 : 2;
      break;
    case Win64EH::UOP_RV_EndRet:
      Bytes += IsProlog ? 0 : 4;
      break;
    case Win64EH::UOP_RV_TrapFrame:
    case Win64EH::UOP_RV_MachineFrame:
    case Win64EH::UOP_RV_Context:
    case Win64EH::UOP_RV_End:
    case Win64EH::UOP_RV_EndChain:
    case Win64EH::UOP_RV_ClearUnwoundToCall:
      break;
    }
  }
  return Bytes;
}

static bool isRISCV64Terminator(const WinEH::Instruction &Inst) {
  switch (static_cast<Win64EH::UnwindOpcodes>(Inst.Operation)) {
  case Win64EH::UOP_RV_End:
  case Win64EH::UOP_RV_EndChain:
  case Win64EH::UOP_RV_EndRetC:
  case Win64EH::UOP_RV_EndRet:
    return true;
  default:
    return false;
  }
}

static void RISCV64EmitUnwindCode(MCStreamer &Streamer,
                                  const WinEH::Instruction &Inst) {
  using namespace Win64EH::RISCV64;
  switch (static_cast<Win64EH::UnwindOpcodes>(Inst.Operation)) {
  default:
    llvm_unreachable("Unsupported RISC-V64 Windows unwind code");
  case Win64EH::UOP_RV_AllocSmallC: {
    assert(Inst.Offset >= 16 && Inst.Offset <= 512 && (Inst.Offset % 16) == 0);
    uint8_t B = OP_ALLOC_S_C_BASE | (((Inst.Offset / 16) - 1) & 0x1F);
    Streamer.emitInt8(B);
    break;
  }
  case Win64EH::UOP_RV_AllocSmall: {
    assert(Inst.Offset >= 16 && Inst.Offset <= 512 && (Inst.Offset % 16) == 0);
    uint8_t B = OP_ALLOC_S_BASE | (((Inst.Offset / 16) - 1) & 0x1F);
    Streamer.emitInt8(B);
    break;
  }
  case Win64EH::UOP_RV_SaveRegC: {
    assert(Inst.Register <= 12 && (Inst.Offset % 8) == 0 &&
           (Inst.Offset / 8) <= 63);
    Streamer.emitInt8(OP_SAVE_REG_C_BASE | (Inst.Register & 0x0F));
    Streamer.emitInt8((Inst.Offset / 8) & 0xFF);
    break;
  }
  case Win64EH::UOP_RV_SaveReg: {
    assert(Inst.Register <= 12 && (Inst.Offset % 8) == 0 &&
           (Inst.Offset / 8) <= 255);
    Streamer.emitInt8(OP_SAVE_REG_BASE | (Inst.Register & 0x0F));
    Streamer.emitInt8((Inst.Offset / 8) & 0xFF);
    break;
  }
  case Win64EH::UOP_RV_SaveFRegC: {
    assert(Inst.Register <= 11 && (Inst.Offset % 8) == 0 &&
           (Inst.Offset / 8) <= 63);
    Streamer.emitInt8(OP_SAVE_FREG_C_BASE | (Inst.Register & 0x0F));
    Streamer.emitInt8((Inst.Offset / 8) & 0xFF);
    break;
  }
  case Win64EH::UOP_RV_SaveFReg: {
    assert(Inst.Register <= 11 && (Inst.Offset % 8) == 0 &&
           (Inst.Offset / 8) <= 255);
    Streamer.emitInt8(OP_SAVE_FREG_BASE | (Inst.Register & 0x0F));
    Streamer.emitInt8((Inst.Offset / 8) & 0xFF);
    break;
  }
  case Win64EH::UOP_RV_AllocMedium: {
    assert((Inst.Offset % 16) == 0 && (Inst.Offset / 16) <= 0x7FF);
    uint32_t Scaled = Inst.Offset / 16;
    uint8_t WideBit = Inst.Register ? 0x08 : 0x00;
    Streamer.emitInt8(OP_ALLOC_M_BASE | WideBit | ((Scaled >> 8) & 0x07));
    Streamer.emitInt8(Scaled & 0xFF);
    break;
  }
  case Win64EH::UOP_RV_AddFP: {
    assert((Inst.Offset % 8) == 0 && (Inst.Offset / 8) <= 0x7FF);
    uint32_t Scaled = Inst.Offset / 8;
    uint8_t WideBit = Inst.Register ? 0x08 : 0x00;
    Streamer.emitInt8(OP_ADD_FP_BASE | WideBit | ((Scaled >> 8) & 0x07));
    Streamer.emitInt8(Scaled & 0xFF);
    break;
  }
  case Win64EH::UOP_RV_SetFPC:
    Streamer.emitInt8(OP_SET_FP_C);
    break;
  case Win64EH::UOP_RV_SetFP:
    Streamer.emitInt8(OP_SET_FP);
    break;
  case Win64EH::UOP_RV_SaveNextC:
    Streamer.emitInt8(OP_SAVE_NEXT_C);
    break;
  case Win64EH::UOP_RV_SaveNext:
    Streamer.emitInt8(OP_SAVE_NEXT);
    break;
  case Win64EH::UOP_RV_SaveRegFar: {
    assert((Inst.Offset % 8) == 0 && (Inst.Offset / 8) <= 0xFFFF);
    uint8_t WideBit = (Inst.Register2 & 2) ? 0x80 : 0x00;
    uint8_t FPBit = (Inst.Register2 & 1) ? 0x40 : 0x00;
    uint16_t Scaled = static_cast<uint16_t>(Inst.Offset / 8);
    Streamer.emitInt8(OP_SAVE_REG_FAR);
    Streamer.emitInt8(WideBit | FPBit | (Inst.Register & 0x1F));
    Streamer.emitInt8(Scaled & 0xFF);
    Streamer.emitInt8((Scaled >> 8) & 0xFF);
    break;
  }
  case Win64EH::UOP_RV_AllocLarge: {
    assert((Inst.Offset % 16) == 0 && (Inst.Offset / 16) <= 0xFFFFFF);
    uint32_t Scaled = Inst.Offset / 16;
    Streamer.emitInt8(OP_ALLOC_L);
    Streamer.emitInt8(Scaled & 0xFF);
    Streamer.emitInt8((Scaled >> 8) & 0xFF);
    Streamer.emitInt8((Scaled >> 16) & 0xFF);
    break;
  }
  case Win64EH::UOP_RV_AllocChkStk: {
    assert((Inst.Offset % 16) == 0 && (Inst.Offset / 16) <= 0xFFFFFF);
    uint32_t Scaled = Inst.Offset / 16;
    Streamer.emitInt8(OP_ALLOC_CHKSTK);
    Streamer.emitInt8(Scaled & 0xFF);
    Streamer.emitInt8((Scaled >> 8) & 0xFF);
    Streamer.emitInt8((Scaled >> 16) & 0xFF);
    break;
  }
  case Win64EH::UOP_RV_SSPushRA:
    Streamer.emitInt8(OP_SSPUSH_RA);
    break;
  case Win64EH::UOP_RV_SSPushRAC:
    Streamer.emitInt8(OP_SSPUSH_RA_C);
    break;
  case Win64EH::UOP_RV_Lpad:
    Streamer.emitInt8(OP_LPAD);
    break;
  case Win64EH::UOP_RV_AllocV:
    assert(Inst.Offset <= 0xFF);
    Streamer.emitInt8(OP_ALLOC_V);
    Streamer.emitInt8(Inst.Offset & 0xFF);
    break;
  case Win64EH::UOP_RV_SaveVReg:
    assert(Inst.Register <= 31 && Inst.Register2 <= 3 && Inst.Offset <= 0xFF);
    Streamer.emitInt8(OP_SAVE_VREG);
    Streamer.emitInt8(((Inst.Register2 & 0x03) << 6) | (Inst.Register & 0x1F));
    Streamer.emitInt8(Inst.Offset & 0xFF);
    break;
  case Win64EH::UOP_RV_TrapFrame:
    Streamer.emitInt8(OP_TRAP_FRAME);
    break;
  case Win64EH::UOP_RV_MachineFrame:
    Streamer.emitInt8(OP_MACHINE_FRAME);
    break;
  case Win64EH::UOP_RV_Context:
    Streamer.emitInt8(OP_CONTEXT);
    break;
  case Win64EH::UOP_RV_NopC:
    Streamer.emitInt8(OP_NOP_C);
    break;
  case Win64EH::UOP_RV_Nop:
    Streamer.emitInt8(OP_NOP);
    break;
  case Win64EH::UOP_RV_End:
    Streamer.emitInt8(OP_END);
    break;
  case Win64EH::UOP_RV_EndChain:
    Streamer.emitInt8(OP_END_CHAIN);
    break;
  case Win64EH::UOP_RV_ClearUnwoundToCall:
    Streamer.emitInt8(OP_CLEAR_UNWOUND_TO_CALL);
    break;
  case Win64EH::UOP_RV_EndRetC:
    Streamer.emitInt8(OP_END_RET_C);
    break;
  case Win64EH::UOP_RV_EndRet:
    Streamer.emitInt8(OP_END_RET);
    break;
  }
}

static void checkRISCV64Instructions(MCStreamer &Streamer,
                                     ArrayRef<WinEH::Instruction> Insns,
                                     const MCSymbol *Begin, const MCSymbol *End,
                                     StringRef Name, bool IsProlog) {
  std::optional<int64_t> ActualBytes =
      GetOptionalAbsDifference(Streamer, End, Begin);
  if (!ActualBytes)
    return;
  uint32_t ExpectedBytes = RISCV64CountOfInstructions(Insns, IsProlog);
  if (*ActualBytes != static_cast<int64_t>(ExpectedBytes)) {
    Streamer.getContext().reportError(
        SMLoc(), Twine(IsProlog ? "Prologue" : "Epilogue") + " in " + Name +
                     " has " + Twine(*ActualBytes) +
                     " bytes, but unwind codes describe " +
                     Twine(ExpectedBytes) + " bytes");
  }
}

static bool tryRISCV64PackedUnwind(MCStreamer &Streamer, WinEH::FrameInfo *Info,
                                   uint32_t FuncLength) {
  using namespace Win64EH::RISCV64;
  if (Info->ExceptionHandler || FuncLength > 0xFFF ||
      Info->EpilogMap.size() > 1)
    return false;

  const auto &Prolog = Info->Instructions;
  if (Prolog.empty() || Prolog.front().Operation != Win64EH::UOP_RV_End)
    return false;

  bool HasEpilog = !Info->EpilogMap.empty();
  if (HasEpilog) {
    auto EpIt = Info->EpilogMap.begin();
    std::optional<int64_t> EpEndDiff = GetOptionalAbsDifference(
        Streamer, Info->FuncletOrFuncEnd, EpIt->second.End);
    if (!EpEndDiff || *EpEndDiff != 0)
      return false;
  }

  size_t Idx = 1;
  bool HasZicfiss = false;
  if (Idx < Prolog.size() &&
      Prolog[Idx].Operation == Win64EH::UOP_RV_SSPushRAC) {
    HasZicfiss = true;
    ++Idx;
  }

  uint32_t FrameBytes = 0;
  if (Idx < Prolog.size()) {
    auto Op = static_cast<Win64EH::UnwindOpcodes>(Prolog[Idx].Operation);
    if (Op == Win64EH::UOP_RV_AllocSmallC && Prolog[Idx].Offset >= 16 &&
        Prolog[Idx].Offset <= 512 && (Prolog[Idx].Offset % 16) == 0) {
      FrameBytes = Prolog[Idx].Offset;
      ++Idx;
    } else if (Op == Win64EH::UOP_RV_AllocMedium && Prolog[Idx].Register == 0 &&
               Prolog[Idx].Offset >= 528 && Prolog[Idx].Offset <= 2032 &&
               (Prolog[Idx].Offset % 16) == 0) {
      FrameBytes = Prolog[Idx].Offset;
      ++Idx;
    }
  }
  if (FrameBytes > 2032 || (FrameBytes % 16) != 0)
    return false;

  auto IsCanonicalFRegSave = [](const WinEH::Instruction &I, unsigned FIdx,
                                uint32_t ExpectedOff) -> bool {
    if (I.Register != FIdx || I.Offset != ExpectedOff)
      return false;
    auto ExpectedOp = ExpectedOff <= 504 ? Win64EH::UOP_RV_SaveFRegC
                                         : Win64EH::UOP_RV_SaveFReg;
    return I.Operation == ExpectedOp;
  };
  auto IsCanonicalIntRegSave = [](const WinEH::Instruction &I, unsigned RIdx,
                                  uint32_t ExpectedOff) -> bool {
    if (I.Register != RIdx || I.Offset != ExpectedOff)
      return false;
    auto ExpectedOp = ExpectedOff <= 504 ? Win64EH::UOP_RV_SaveRegC
                                         : Win64EH::UOP_RV_SaveReg;
    return I.Operation == ExpectedOp;
  };

  // Scan FP saves (fs0..fs(RegF-1)), then int saves (s1..s(RegI)), then fp/ra.
  uint32_t RegF = 0;
  while (Idx < Prolog.size() &&
         (Prolog[Idx].Operation == Win64EH::UOP_RV_SaveFRegC ||
          Prolog[Idx].Operation == Win64EH::UOP_RV_SaveFReg)) {
    if (RegF >= 12 || Prolog[Idx].Register != RegF)
      return false;
    ++RegF;
    ++Idx;
  }

  uint32_t RegI = 0;
  while (Idx < Prolog.size() &&
         (Prolog[Idx].Operation == Win64EH::UOP_RV_SaveRegC ||
          Prolog[Idx].Operation == Win64EH::UOP_RV_SaveReg) &&
         Prolog[Idx].Register >= 2) {
    if (RegI >= 11 || Prolog[Idx].Register != RegI + 2)
      return false;
    ++RegI;
    ++Idx;
  }

  bool HasFP = false;
  if (Idx < Prolog.size() &&
      (Prolog[Idx].Operation == Win64EH::UOP_RV_SaveRegC ||
       Prolog[Idx].Operation == Win64EH::UOP_RV_SaveReg) &&
      Prolog[Idx].Register == 1) {
    HasFP = true;
    ++Idx;
  }

  bool HasRA = false;
  if (Idx < Prolog.size() &&
      (Prolog[Idx].Operation == Win64EH::UOP_RV_SaveRegC ||
       Prolog[Idx].Operation == Win64EH::UOP_RV_SaveReg) &&
      Prolog[Idx].Register == 0) {
    HasRA = true;
    ++Idx;
  }

  uint32_t CR = 0;
  if (!HasRA && !HasFP && !HasZicfiss)
    CR = CR_Leaf;
  else if (HasRA && !HasFP && !HasZicfiss)
    CR = CR_SaveRA;
  else if (HasRA && HasFP && HasZicfiss)
    CR = CR_ChainedZicfiss;
  else if (HasRA && HasFP && !HasZicfiss)
    CR = CR_Chained;
  else
    return false;

  // Optional variadic homing of a0..a7 (8 NOP_C/NOP stores at [Top..N-8]).
  uint32_t H = 0;
  if (FrameBytes >= 64 && Idx + 8 <= Prolog.size()) {
    bool MatchesHoming = true;
    uint32_t HomeBase = FrameBytes - 64;
    for (unsigned I = 0; I < 8; ++I) {
      uint32_t Off = HomeBase + I * 8;
      auto ExpectedOp = Off <= 504 ? Win64EH::UOP_RV_NopC : Win64EH::UOP_RV_Nop;
      if (Prolog[Idx + I].Operation != ExpectedOp) {
        MatchesHoming = false;
        break;
      }
    }
    if (MatchesHoming) {
      H = 1;
      Idx += 8;
    }
  }

  int64_t Top = static_cast<int64_t>(FrameBytes) - (H ? 64 : 0);
  int64_t FrameRecSize = (CR == CR_Leaf) ? 0 : (CR == CR_SaveRA) ? 8 : 16;
  int64_t SaveBase = Top - FrameRecSize - 8 * static_cast<int64_t>(RegI + RegF);
  if (SaveBase < 0)
    return false;

  // Verify exact canonical ascending offsets and shortest-legal encodings.
  size_t SaveCheckIdx = 1 + (HasZicfiss ? 1 : 0) + (FrameBytes > 0 ? 1 : 0);
  for (unsigned I = 0; I < RegF; ++I) {
    uint32_t ExpectedOff = static_cast<uint32_t>(SaveBase + I * 8);
    if (!IsCanonicalFRegSave(Prolog[SaveCheckIdx++], I, ExpectedOff))
      return false;
  }
  for (unsigned I = 0; I < RegI; ++I) {
    uint32_t ExpectedOff = static_cast<uint32_t>(SaveBase + (RegF + I) * 8);
    if (!IsCanonicalIntRegSave(Prolog[SaveCheckIdx++], I + 2, ExpectedOff))
      return false;
  }
  if (HasFP) {
    if (!IsCanonicalIntRegSave(Prolog[SaveCheckIdx++], 1,
                               static_cast<uint32_t>(Top - 16)))
      return false;
  }
  if (HasRA) {
    if (!IsCanonicalIntRegSave(Prolog[SaveCheckIdx++], 0,
                               static_cast<uint32_t>(Top - 8)))
      return false;
  }

  // Verify frame pointer setup iff CR == 10 or 11.
  if (CR == CR_Chained || CR == CR_ChainedZicfiss) {
    if (Idx >= Prolog.size())
      return false;
    uint32_t FPOffset = static_cast<uint32_t>(Top - 16);
    if (FPOffset == 0) {
      if (Prolog[Idx].Operation != Win64EH::UOP_RV_SetFPC)
        return false;
    } else {
      if (Prolog[Idx].Operation != Win64EH::UOP_RV_AddFP ||
          Prolog[Idx].Register != 0 || Prolog[Idx].Offset != FPOffset)
        return false;
    }
    ++Idx;
  }

  if (Idx != Prolog.size())
    return false;

  // Verify canonical epilogue mirror when Flag == 0b01.
  if (HasEpilog) {
    const auto &Epilog = Info->EpilogMap.begin()->second.Instructions;
    SmallVector<WinEH::Instruction, 16> Expected;
    if (HasRA) {
      uint32_t Off = static_cast<uint32_t>(Top - 8);
      Expected.emplace_back(
          Off <= 504 ? Win64EH::UOP_RV_SaveRegC : Win64EH::UOP_RV_SaveReg,
          nullptr, 0, Off);
    }
    if (HasFP) {
      uint32_t Off = static_cast<uint32_t>(Top - 16);
      Expected.emplace_back(
          Off <= 504 ? Win64EH::UOP_RV_SaveRegC : Win64EH::UOP_RV_SaveReg,
          nullptr, 1, Off);
    }
    for (int I = static_cast<int>(RegI) - 1; I >= 0; --I) {
      uint32_t Off = static_cast<uint32_t>(SaveBase + (RegF + I) * 8);
      Expected.emplace_back(
          Off <= 504 ? Win64EH::UOP_RV_SaveRegC : Win64EH::UOP_RV_SaveReg,
          nullptr, I + 2, Off);
    }
    for (int I = static_cast<int>(RegF) - 1; I >= 0; --I) {
      uint32_t Off = static_cast<uint32_t>(SaveBase + I * 8);
      Expected.emplace_back(
          Off <= 504 ? Win64EH::UOP_RV_SaveFRegC : Win64EH::UOP_RV_SaveFReg,
          nullptr, I, Off);
    }
    if (FrameBytes > 0) {
      if (FrameBytes <= 496)
        Expected.emplace_back(Win64EH::UOP_RV_AllocSmallC, nullptr, -1,
                              FrameBytes);
      else if (FrameBytes == 512)
        Expected.emplace_back(Win64EH::UOP_RV_AllocSmall, nullptr, -1,
                              FrameBytes);
      else
        Expected.emplace_back(Win64EH::UOP_RV_AllocMedium, nullptr, 0,
                              FrameBytes);
    }
    if (CR == CR_ChainedZicfiss)
      Expected.emplace_back(Win64EH::UOP_RV_SSPushRAC, nullptr, -1, 0);
    Expected.emplace_back(Win64EH::UOP_RV_EndRetC, nullptr, -1, 0);

    if (Epilog.size() != Expected.size())
      return false;
    for (size_t I = 0; I < Expected.size(); ++I)
      if (Epilog[I] != Expected[I])
        return false;
  }

  uint32_t Flag = HasEpilog ? PF_Packed : PF_PackedFragment;
  uint32_t FrameSizeUnits = FrameBytes / 16;
  Info->PackedInfo = (FrameSizeUnits << 25) | (CR << 23) | (H << 22) |
                     (RegF << 18) | (RegI << 14) | ((FuncLength & 0xFFF) << 2) |
                     Flag;
  return true;
}

static int getRISCV64OffsetInProlog(ArrayRef<WinEH::Instruction> Prolog,
                                    ArrayRef<WinEH::Instruction> Epilog,
                                    bool CanTweakProlog) {
  if (Epilog.empty() || Epilog.size() > Prolog.size())
    return -1;

  // Prolog[0] is the terminator (emitted last in reverse order);
  // Prolog[1..N-1] are the prologue ops in forward execution order.
  // Epilog[0..M-2] are epilogue ops in forward execution order;
  // Epilog[M-1] is the epilogue terminator.
  const WinEH::Instruction &PrologTerm = Prolog.front();
  const WinEH::Instruction &EpilogTerm = Epilog.back();
  bool TermMatches = (PrologTerm == EpilogTerm);
  if (!TermMatches) {
    if (!CanTweakProlog || PrologTerm.Operation != Win64EH::UOP_RV_End ||
        (EpilogTerm.Operation != Win64EH::UOP_RV_EndRetC &&
         EpilogTerm.Operation != Win64EH::UOP_RV_EndRet))
      return -1;
  }

  size_t M = Epilog.size();
  for (size_t K = 0; K + 1 < M; ++K) {
    if (Epilog[K] != Prolog[M - 1 - K])
      return -1;
  }

  // Offset into the reversed prologue code stream is the byte size of all
  // prologue ops before Prolog[M-1] (i.e. Prolog[M .. Prolog.size()-1]).
  uint32_t Offset = 0;
  for (size_t I = M; I < Prolog.size(); ++I)
    Offset += RISCV64CountOfUnwindCodes(Prolog.slice(I, 1));
  return static_cast<int>(Offset);
}

static void RISCV64EmitUnwindInfo(
    MCStreamer &Streamer, WinEH::FrameInfo *Info, bool TryPacked = true,
    bool HandlerData = false,
    const DenseMap<const MCSymbol *, MCSymbol *> *ParentPDataSyms = nullptr) {
  if (Info->Symbol)
    return;
  if (Info->empty()) {
    Info->EmitAttempted = true;
    return;
  }
  if (Info->EmitAttempted) {
    Streamer.getContext().reportError(
        SMLoc(), "Earlier .seh_handlerdata for " + Info->Function->getName() +
                     " skipped due to no unwind info at the time");
    return;
  }

  MCContext &Context = Streamer.getContext();
  MCSymbol *Label = Context.createTempSymbol();
  Info->Symbol = Label;

  if (!Info->PrologEnd)
    Context.reportError(SMLoc(), "Prologue in " + Info->Function->getName() +
                                     " not correctly terminated");

  if (Info->PrologEnd && !Info->Fragment)
    checkRISCV64Instructions(Streamer, Info->Instructions, Info->Begin,
                             Info->PrologEnd, Info->Function->getName(),
                             /*IsProlog=*/true);

  for (auto &I : Info->EpilogMap) {
    MCSymbol *EpilogStart = I.first;
    auto &Epilog = I.second;
    for (const WinEH::Instruction &Inst : Epilog.Instructions) {
      if (Inst.Operation == Win64EH::UOP_RV_AllocSmallC && Inst.Offset > 496) {
        Context.reportError(
            SMLoc(), "Illegal epilogue ALLOC_S_C size " + Twine(Inst.Offset) +
                         " in " + Info->Function->getName() +
                         " (maximum epilogue c.addi16sp size is 496)");
      }
    }
    checkRISCV64Instructions(Streamer, Epilog.Instructions, EpilogStart,
                             Epilog.End, Info->Function->getName(),
                             /*IsProlog=*/false);
    if (Epilog.Instructions.empty() ||
        !isRISCV64Terminator(Epilog.Instructions.back()))
      Context.reportError(SMLoc(), "Epilogue in " + Info->Function->getName() +
                                       " not correctly terminated");
  }

  std::optional<int64_t> RawFuncLength;
  const MCExpr *FuncLengthExpr = nullptr;
  if (!Info->FuncletOrFuncEnd) {
    report_fatal_error("FuncletOrFuncEnd not set");
  } else {
    RawFuncLength =
        GetOptionalAbsDifference(Streamer, Info->FuncletOrFuncEnd, Info->Begin);
    if (!RawFuncLength)
      FuncLengthExpr =
          GetSubDivExpr(Streamer, Info->FuncletOrFuncEnd, Info->Begin, 2);
  }
  if (RawFuncLength && (*RawFuncLength < 0 || *RawFuncLength > 0x7FFFE)) {
    Info->Symbol = nullptr;
    Info->EmitAttempted = true;
    Context.reportError(SMLoc(), "Function " + Info->Function->getName() +
                                     " length (" + Twine(*RawFuncLength) +
                                     " bytes) exceeds maximum RISC-V64 SEH "
                                     "unwind record size of 524286 bytes");
    return;
  }
  uint32_t FuncLength = RawFuncLength ? static_cast<uint32_t>(*RawFuncLength / 2)
                                      : 0;

  const bool HasHandler = Info->ExceptionHandler != nullptr;
  if (!HasHandler && RawFuncLength && FuncLength <= 0xFFF && TryPacked) {
    if (tryRISCV64PackedUnwind(Streamer, Info, FuncLength))
      return;
  }

  MCSection *XData = Streamer.getAssociatedXDataSection(Info->TextSection);
  Streamer.switchSection(XData);
  Streamer.emitValueToAlignment(Align(4));
  Streamer.emitLabel(Label);

  uint32_t PrologCodeBytes = RISCV64CountOfUnwindCodes(Info->Instructions);
  uint32_t TotalCodeBytes = PrologCodeBytes;

  MapVector<MCSymbol *, uint32_t> EpilogInfo;
  std::vector<MCSymbol *> AddedEpilogs;
  bool CanTweakProlog = true;

  for (auto &I : Info->EpilogMap) {
    MCSymbol *EpilogStart = I.first;
    auto &EpilogInstrs = I.second.Instructions;
    uint32_t CodeBytes = RISCV64CountOfUnwindCodes(EpilogInstrs);

    MCSymbol *MatchingEpilog =
        FindMatchingEpilog(EpilogInstrs, AddedEpilogs, Info);
    int PrologOffset;
    if (MatchingEpilog) {
      assert(EpilogInfo.contains(MatchingEpilog) &&
             "Duplicate epilog not found");
      EpilogInfo[EpilogStart] = EpilogInfo.lookup(MatchingEpilog);
      EpilogInstrs.clear();
    } else if ((PrologOffset = getRISCV64OffsetInProlog(
                    Info->Instructions, EpilogInstrs, CanTweakProlog)) >= 0) {
      if (CanTweakProlog &&
          Info->Instructions.front().Operation == Win64EH::UOP_RV_End &&
          (EpilogInstrs.back().Operation == Win64EH::UOP_RV_EndRetC ||
           EpilogInstrs.back().Operation == Win64EH::UOP_RV_EndRet)) {
        Info->Instructions.front() = EpilogInstrs.back();
        CanTweakProlog = false;
      }
      EpilogInfo[EpilogStart] = static_cast<uint32_t>(PrologOffset);
      EpilogInstrs.clear();
    } else {
      EpilogInfo[EpilogStart] = TotalCodeBytes;
      TotalCodeBytes += CodeBytes;
      AddedEpilogs.push_back(EpilogStart);
    }
  }

  uint32_t CodeWords = (TotalCodeBytes + 3) / 4;

  // Pack single epilog into header (E=1) iff there is exactly 1 epilog at the
  // very end of the function, its start index fits in 5 bits (<= 31), and
  // CodeWords fits in 5 bits (<= 31).
  int PackedEpilogIndex = -1;
  if (Info->EpilogMap.size() == 1 && CodeWords <= 31) {
    auto EpIt = Info->EpilogMap.begin();
    std::optional<int64_t> EpEndDiff = GetOptionalAbsDifference(
        Streamer, Info->FuncletOrFuncEnd, EpIt->second.End);
    uint32_t EpStartIdx = EpilogInfo.lookup(EpIt->first);
    if (EpEndDiff && *EpEndDiff == 0 && EpStartIdx <= 31)
      PackedEpilogIndex = static_cast<int>(EpStartIdx);
  }

  uint32_t EpilogCount =
      PackedEpilogIndex >= 0 ? static_cast<uint32_t>(PackedEpilogIndex)
                             : static_cast<uint32_t>(Info->EpilogMap.size());
  bool ExtensionWord =
      PackedEpilogIndex < 0 && (EpilogCount > 31 || CodeWords > 31);

  // Header Word:
  //   [17:0]  FunctionLength/2
  //   [19:18] Vers = 0
  //   [20]    X (Exception Handler RVA present)
  //   [21]    E (Single epilog packed in header)
  //   [26:22] EpilogCount (or EpilogStartIndex if E=1)
  //   [31:27] CodeWords
  uint32_t Header = 0;
  if (!ExtensionWord) {
    Header |= (EpilogCount & 0x1F) << 22;
    Header |= (CodeWords & 0x1F) << 27;
  }
  if (HasHandler)
    Header |= 1u << 20;
  if (PackedEpilogIndex >= 0)
    Header |= 1u << 21;

  if (RawFuncLength) {
    Header |= FuncLength & 0x3FFFF;
    Streamer.emitInt32(Header);
  } else {
    Streamer.emitValue(
        MCBinaryExpr::createOr(FuncLengthExpr,
                               MCConstantExpr::create(Header, Context),
                               Context),
        4);
  }

  // Optional Extended Header Word:
  //   [15:0]  ExtendedEpilogCount
  //   [23:16] ExtendedCodeWords
  //   [31:24] Reserved = 0
  if (ExtensionWord) {
    if (CodeWords > 0xFF || EpilogCount > 0xFFFF)
      report_fatal_error("RISC-V64 SEH unwind data exceeds extended header");
    uint32_t ExtHeader =
        ((CodeWords & 0xFF) << 16) | (EpilogCount & 0xFFFF);
    Streamer.emitInt32(ExtHeader);
  }

  // Epilog Scope Array (iff E == 0):
  //   [17:0]  EpilogStartOffset/2
  //   [21:18] Reserved = 0
  //   [31:22] EpilogStartIndex
  if (PackedEpilogIndex < 0) {
    for (auto &I : EpilogInfo) {
      MCSymbol *EpilogStart = I.first;
      uint32_t EpilogIndex = I.second;
      std::optional<int64_t> MaybeEpilogOffset =
          GetOptionalAbsDifference(Streamer, EpilogStart, Info->Begin);
      uint32_t ScopeHi = (EpilogIndex & 0x3FF) << 22;
      if (MaybeEpilogOffset) {
        if (*MaybeEpilogOffset < 0 || *MaybeEpilogOffset > 0x7FFFE) {
          Context.reportError(SMLoc(),
                              "Epilogue offset in " +
                                  Info->Function->getName() + " (" +
                                  Twine(*MaybeEpilogOffset) +
                                  " bytes) exceeds maximum RISC-V64 SEH "
                                  "epilogue offset of 524286 bytes");
          continue;
        }
        uint32_t EpilogOffset = static_cast<uint32_t>(*MaybeEpilogOffset / 2);
        Streamer.emitInt32((EpilogOffset & 0x3FFFF) | ScopeHi);
      } else {
        const MCExpr *OffsetExpr =
            GetSubDivExpr(Streamer, EpilogStart, Info->Begin, 2);
        Streamer.emitValue(
            MCBinaryExpr::createOr(OffsetExpr,
                                   MCConstantExpr::create(ScopeHi, Context),
                                   Context),
            4);
      }
    }
  }

  // Track optional END_CHAIN parent symbol before popping Info->Instructions.
  const MCSymbol *ChainParentSym = nullptr;
  bool HasEndChain = false;
  for (const WinEH::Instruction &Inst : Info->Instructions) {
    if (Inst.Operation == Win64EH::UOP_RV_EndChain) {
      HasEndChain = true;
      if (Inst.Label)
        ChainParentSym = Inst.Label;
    }
  }

  // Emit prolog unwind codes in reverse order (body-to-entry).
  for (const WinEH::Instruction &Inst : llvm::reverse(Info->Instructions))
    RISCV64EmitUnwindCode(Streamer, Inst);
  Info->Instructions.clear();

  // Emit non-shared epilog unwind codes in forward order (body-to-return).
  for (auto &I : Info->EpilogMap) {
    for (const WinEH::Instruction &Inst : I.second.Instructions)
      RISCV64EmitUnwindCode(Streamer, Inst);
    I.second.Instructions.clear();
  }

  // Pad unwind code stream to 4-byte boundary with END (0xE5).
  uint32_t PadBytes = CodeWords * 4 - TotalCodeBytes;
  for (uint32_t I = 0; I < PadBytes; ++I)
    Streamer.emitInt8(Win64EH::RISCV64::OP_END);

  if (HasHandler) {
    Streamer.emitValue(
        MCSymbolRefExpr::create(Info->ExceptionHandler,
                                MCSymbolRefExpr::VK_COFF_IMGREL32, Context),
        4);
  } else if (HasEndChain && ChainParentSym) {
    const MCSymbol *TargetSym = ChainParentSym;
    if (ParentPDataSyms) {
      if (auto It = ParentPDataSyms->find(ChainParentSym);
          It != ParentPDataSyms->end())
        TargetSym = It->second;
    }
    Streamer.emitValue(
        MCSymbolRefExpr::create(TargetSym, MCSymbolRefExpr::VK_COFF_IMGREL32,
                                Context),
        4);
  }
}

static void RISCV64EmitRuntimeFunction(MCStreamer &Streamer,
                                       const WinEH::FrameInfo *Info,
                                       MCSymbol *PDataLabel = nullptr) {
  MCContext &Context = Streamer.getContext();
  Streamer.emitValueToAlignment(Align(4));
  if (PDataLabel)
    Streamer.emitLabel(PDataLabel);
  EmitSymbolRefWithOfs(Streamer, Info->Begin, Info->Begin);
  if (Info->PackedInfo)
    Streamer.emitInt32(Info->PackedInfo);
  else
    Streamer.emitValue(
        MCSymbolRefExpr::create(Info->Symbol, MCSymbolRefExpr::VK_COFF_IMGREL32,
                                Context),
        4);
}

void llvm::Win64EH::RISCV64UnwindEmitter::Emit(MCStreamer &Streamer) const {
  MCContext &Context = Streamer.getContext();
  // Map parent function/begin symbols referenced by .seh_end_chain to labels
  // placed on their corresponding .pdata RUNTIME_FUNCTION entries so END_CHAIN
  // emits the parent .pdata RVA per Spec §5.2/§5.4 (not the parent code RVA).
  DenseMap<const MCSymbol *, MCSymbol *> ParentPDataSyms;
  DenseMap<const WinEH::FrameInfo *, MCSymbol *> FramePDataLabels;
  for (const auto &CFI : Streamer.getWinFrameInfos()) {
    const WinEH::FrameInfo *Info = CFI.get();
    for (const WinEH::Instruction &Inst : Info->Instructions) {
      if (Inst.Operation != Win64EH::UOP_RV_EndChain || !Inst.Label)
        continue;
      if (ParentPDataSyms.contains(Inst.Label))
        continue;
      for (const auto &ParentCFI : Streamer.getWinFrameInfos()) {
        const WinEH::FrameInfo *ParentInfo = ParentCFI.get();
        if (ParentInfo->Function == Inst.Label ||
            ParentInfo->Begin == Inst.Label) {
          MCSymbol *PDataSym = FramePDataLabels.lookup(ParentInfo);
          if (!PDataSym) {
            PDataSym = Context.createTempSymbol();
            FramePDataLabels[ParentInfo] = PDataSym;
          }
          ParentPDataSyms[Inst.Label] = PDataSym;
          break;
        }
      }
    }
  }

  for (const auto &CFI : Streamer.getWinFrameInfos()) {
    WinEH::FrameInfo *Info = CFI.get();
    if (Info->empty() || Info->EmitAttempted)
      continue;
    RISCV64EmitUnwindInfo(Streamer, Info, /*TryPacked=*/true,
                          /*HandlerData=*/false, &ParentPDataSyms);
  }

  for (const auto &CFI : Streamer.getWinFrameInfos()) {
    WinEH::FrameInfo *Info = CFI.get();
    if (!Info->Symbol)
      continue;
    MCSection *PData = Streamer.getAssociatedPDataSection(CFI->TextSection);
    Streamer.switchSection(PData);
    RISCV64EmitRuntimeFunction(Streamer, Info, FramePDataLabels.lookup(Info));
  }
}

void llvm::Win64EH::RISCV64UnwindEmitter::EmitUnwindInfo(
    MCStreamer &Streamer, WinEH::FrameInfo *Info, bool HandlerData) const {
  if (!Info->FuncletOrFuncEnd) {
    Streamer.switchSection(Info->TextSection);
    Info->FuncletOrFuncEnd = Streamer.emitCFILabel();
  }
  // Defer END_CHAIN frames until Emit() so ParentPDataSyms resolves the parent
  // symbol to its .pdata RUNTIME_FUNCTION label (even for forward references).
  if (!HandlerData &&
      llvm::any_of(Info->Instructions, [](const WinEH::Instruction &Inst) {
        return Inst.Operation == Win64EH::UOP_RV_EndChain;
      }))
    return;
  if (HandlerData) {
    MCSection *XData = Streamer.getAssociatedXDataSection(Info->TextSection);
    Streamer.switchSection(XData);
  }
  RISCV64EmitUnwindInfo(Streamer, Info, /*TryPacked=*/!HandlerData,
                        HandlerData);
}
