//===-- IA64BaseInfo.h - Top-level definitions for IA-64 MC -----*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Architectural constants, bundle template metadata, 128-bit bundle pack and
// unpack utilities, TSFlags accessors, and relocation specifiers for the Intel
// Itanium (IA-64) architecture (Intel Itanium Architecture SDM, Vol. 3).
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64BASEINFO_H
#define LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64BASEINFO_H

#include "llvm/Support/MathExtras.h"
#include <cstdint>

namespace llvm::IA64 {

/// Execution unit / instruction type classification (SDM Vol. 3, Table 4-1).
/// Must match IA64Unit values in IA64InstrFormats.td.
enum UnitKind : uint8_t {
  UnitNone = 0,
  UnitM = 1, // Memory unit
  UnitI = 2, // Integer unit
  UnitF = 3, // Floating-point unit
  UnitB = 4, // Branch unit
  UnitL = 5, // Long immediate payload (Slot 1 of MLX)
  UnitX = 6, // Extended 2-slot instruction (Slot 2 of MLX)
  UnitA = 7  // Integer ALU / Compare (executes in either M or I slot)
};

/// Instruction-group and bundle slot placement constraints (SDM Vol. 3,
/// Table 4-7). Bitmask values stored in TSFlags[7:3].
enum PlacementFlags : uint8_t {
  PlaceNormal = 0x00,
  PlaceFirst = 0x01,      // Must be first in instruction group (alloc, flushrs)
  PlaceLast = 0x02,       // Must be last in instruction group (brl, rfi, etc.)
  PlaceSlot2 = 0x04,      // Must occupy Slot 2 (br.cloop/ctop/cexit/wtop/wexit)
  PlaceStopBefore = 0x08, // Requires stop bit before instruction
  PlaceStopAfter = 0x10   // Requires stop bit after instruction
};

/// Microarchitectural port / slot dispersal sub-class (TSFlags[15:13]).
enum SlotClass : uint8_t {
  SlotAny = 0,
  SlotM0Only = 1, // System / control / alloc / chk.s.m / chk.a (M0-only)
  SlotM0M1 = 2,   // Integer loads / atomics / getf (M0/M1)
  SlotI0Only = 3, // Shifts / MM / imul / br/pr/ar moves / chk.s.i (I0-only)
  SlotB0Only = 4, // br.call / br.ret / indirect br / B-unit system ops
  SlotF0F1 = 5    // F-unit arithmetic / compare / misc
};

/// Parallel compare combiner kind (TSFlags[23:21]).
enum ParallelCmpKind : uint8_t {
  ParCmpNone = 0,
  ParCmpAnd = 1,
  ParCmpOr = 2,
  ParCmpAndCm = 3,
  ParCmpOrCm = 4,
  ParCmpOrAndCm = 5,
  ParCmpAndOrCm = 6
};

/// Floating-point status field sf0..sf3 (TSFlags[29:27]).
enum FPSRStatusField : uint8_t {
  FPSR_None = 0,
  FPSR_S0 = 1,
  FPSR_S1 = 2,
  FPSR_S2 = 3,
  FPSR_S3 = 4
};

/// ALAT resource access classification (TSFlags[32:30], SDM Vol. 3 Ch. 5).
enum ALATKind : uint8_t {
  ALAT_None = 0,
  ALAT_Alloc = 1,      // ld.a / ld.sa / ldf.a / ldf.sa / ldfp.a / ldfp.sa
  ALAT_CheckClear = 2, // ld.c.clr / ld.c.clr.acq / ldf.c.clr / ldfp.c.clr / chk.a.clr
  ALAT_CheckNC = 3,    // ld.c.nc / ldf.c.nc / ldfp.c.nc / chk.a.nc
  ALAT_InvalAll = 4,   // invala
  ALAT_InvalEntry = 5, // invala.e r1 / f1
  ALAT_Store = 6       // st* / stf* / cmpxchg* / xchg* / fetchadd*
};

/// Speculative load kind (TSFlags[34:33]).
enum SpecKind : uint8_t {
  Spec_None = 0,
  Spec_Control = 1,     // ld.s / ldf.s / ldfp.s
  Spec_Data = 2,        // ld.a / ldf.a / ldfp.a
  Spec_ControlData = 3  // ld.sa / ldf.sa / ldfp.sa
};

/// Post-increment addressing kind (TSFlags[37:36]).
enum PostIncKind : uint8_t {
  PostInc_None = 0,
  PostInc_Imm = 1, // Format M3 / M5 / M8 / M10 / M12 / M15
  PostInc_Reg = 2  // Format M2 / M7 / M14
};

/// Speculation / ALAT check kind (TSFlags[40:38]).
enum CheckKind : uint8_t {
  Check_None = 0,
  Check_ChkSM = 1, // chk.s.m / chk.s (FP)
  Check_ChkSI = 2, // chk.s.i
  Check_ChkAM = 3, // chk.a.{nc,clr} (GR)
  Check_ChkAF = 4  // chk.a.{nc,clr} (FR)
};

/// 41-bit TSFlags layout matching IA64BaseInst in IA64InstrFormats.td.
enum TSFlagsBits : uint64_t {
  TSFlagsUnitShift = 0,
  TSFlagsUnitMask = 0x7ULL,

  TSFlagsPlacementShift = 3,
  TSFlagsPlacementMask = 0x1FULL << 3,
  TSFlagsPlaceFirst = 1ULL << 3,
  TSFlagsPlaceLast = 1ULL << 4,
  TSFlagsPlaceSlot2 = 1ULL << 5,
  TSFlagsPlaceStopBefore = 1ULL << 6,
  TSFlagsPlaceStopAfter = 1ULL << 7,

  TSFlagsIsPredicated = 1ULL << 8,
  TSFlagsIsMLX = 1ULL << 9,
  TSFlagsIsUncondPredWriter = 1ULL << 10,
  TSFlagsIsCheckLoad = 1ULL << 11,
  TSFlagsIsFP = 1ULL << 12,

  TSFlagsSlotClassShift = 13,
  TSFlagsSlotClassMask = 0x7ULL,

  TSFlagsIsA9MMALU = 1ULL << 16,
  TSFlagsIsModSchedBranch = 1ULL << 17,
  TSFlagsIsCountedBranch = 1ULL << 18,
  TSFlagsIsDirectBrCond = 1ULL << 19, // Format B1 direct PC-relative br.cond
  TSFlagsIsDualComplementCompare = 1ULL << 20,

  TSFlagsParallelCmpShift = 21,
  TSFlagsParallelCmpMask = 0x7ULL,

  TSFlagsIsNopOrHint = 1ULL << 24,
  TSFlagsIsLdfp = 1ULL << 25,
  TSFlagsIsFPArithFlagWriter = 1ULL << 26,

  TSFlagsFPSRFieldShift = 27,
  TSFlagsFPSRFieldMask = 0x7ULL,

  TSFlagsALATKindShift = 30,
  TSFlagsALATKindMask = 0x7ULL,

  TSFlagsSpecKindShift = 33,
  TSFlagsSpecKindMask = 0x3ULL,

  TSFlagsIsPredicable = 1ULL << 35,

  TSFlagsPostIncKindShift = 36,
  TSFlagsPostIncKindMask = 0x3ULL,

  TSFlagsCheckKindShift = 38,
  TSFlagsCheckKindMask = 0x7ULL
};

inline UnitKind getUnitKind(uint64_t TSFlags) {
  return static_cast<UnitKind>((TSFlags >> TSFlagsUnitShift) & TSFlagsUnitMask);
}

inline uint8_t getPlacementFlags(uint64_t TSFlags) {
  return static_cast<uint8_t>((TSFlags & TSFlagsPlacementMask) >>
                              TSFlagsPlacementShift);
}

inline bool isPlaceFirst(uint64_t TSFlags) {
  return (TSFlags & TSFlagsPlaceFirst) != 0;
}

inline bool isPlaceLast(uint64_t TSFlags) {
  return (TSFlags & TSFlagsPlaceLast) != 0;
}

inline bool isPlaceSlot2(uint64_t TSFlags) {
  return (TSFlags & TSFlagsPlaceSlot2) != 0;
}

inline bool isPredicated(uint64_t TSFlags) {
  return (TSFlags & TSFlagsIsPredicated) != 0;
}

inline bool isMLX(uint64_t TSFlags) { return (TSFlags & TSFlagsIsMLX) != 0; }

inline bool isUncondPredWriter(uint64_t TSFlags) {
  return (TSFlags & TSFlagsIsUncondPredWriter) != 0;
}

inline bool isCheckLoad(uint64_t TSFlags) {
  return (TSFlags & TSFlagsIsCheckLoad) != 0;
}

inline bool isFP(uint64_t TSFlags) { return (TSFlags & TSFlagsIsFP) != 0; }

inline SlotClass getSlotClass(uint64_t TSFlags) {
  return static_cast<SlotClass>((TSFlags >> TSFlagsSlotClassShift) &
                                TSFlagsSlotClassMask);
}

inline bool isA9MMALU(uint64_t TSFlags) {
  return (TSFlags & TSFlagsIsA9MMALU) != 0;
}

inline bool isModSchedBranch(uint64_t TSFlags) {
  return (TSFlags & TSFlagsIsModSchedBranch) != 0;
}

inline bool isCountedBranch(uint64_t TSFlags) {
  return (TSFlags & TSFlagsIsCountedBranch) != 0;
}

inline bool isDirectBrCond(uint64_t TSFlags) {
  return (TSFlags & TSFlagsIsDirectBrCond) != 0;
}

inline bool isDualComplementCompare(uint64_t TSFlags) {
  return (TSFlags & TSFlagsIsDualComplementCompare) != 0;
}

inline ParallelCmpKind getParallelCmpKind(uint64_t TSFlags) {
  return static_cast<ParallelCmpKind>((TSFlags >> TSFlagsParallelCmpShift) &
                                      TSFlagsParallelCmpMask);
}

inline bool isNopOrHint(uint64_t TSFlags) {
  return (TSFlags & TSFlagsIsNopOrHint) != 0;
}

inline bool isLdfp(uint64_t TSFlags) { return (TSFlags & TSFlagsIsLdfp) != 0; }

inline bool isFPArithFlagWriter(uint64_t TSFlags) {
  return (TSFlags & TSFlagsIsFPArithFlagWriter) != 0;
}

inline FPSRStatusField getFPSRStatusField(uint64_t TSFlags) {
  return static_cast<FPSRStatusField>((TSFlags >> TSFlagsFPSRFieldShift) &
                                      TSFlagsFPSRFieldMask);
}

inline ALATKind getALATKind(uint64_t TSFlags) {
  return static_cast<ALATKind>((TSFlags >> TSFlagsALATKindShift) &
                               TSFlagsALATKindMask);
}

inline SpecKind getSpecKind(uint64_t TSFlags) {
  return static_cast<SpecKind>((TSFlags >> TSFlagsSpecKindShift) &
                               TSFlagsSpecKindMask);
}

inline bool isPredicableTS(uint64_t TSFlags) {
  return (TSFlags & TSFlagsIsPredicable) != 0;
}

inline PostIncKind getPostIncKind(uint64_t TSFlags) {
  return static_cast<PostIncKind>((TSFlags >> TSFlagsPostIncKindShift) &
                                  TSFlagsPostIncKindMask);
}

inline CheckKind getCheckKind(uint64_t TSFlags) {
  return static_cast<CheckKind>((TSFlags >> TSFlagsCheckKindShift) &
                                TSFlagsCheckKindMask);
}

/// Microarchitecture IDs matching IA64DispersalTable in IA64InstrTables.td.
enum MicroArchID : uint8_t {
  ArchItanium1 = 0,  // Merced
  ArchItanium2 = 1,  // McKinley / Madison
  ArchMontecito = 2, // Itanium 2 9000/9100
  ArchTukwila = 3,   // Itanium 9300
  ArchPoulson = 4    // Itanium 9500 (Poulson / Kittson)
};

/// Returns true if an instruction of type \p InsnUnit can execute in a bundle
/// slot of unit \p SlotUnit. A-type instructions can occupy either M or I.
inline bool unitFitsSlot(UnitKind InsnUnit, UnitKind SlotUnit) {
  if (InsnUnit == SlotUnit)
    return true;
  if (InsnUnit == UnitA && (SlotUnit == UnitM || SlotUnit == UnitI))
    return true;
  return false;
}

/// Canonical 41-bit zero-immediate NOP encodings (qp = p0, imm = 0).
/// Non-B NOPs share 0x00008000000 (major op 0, x4/x6 = 1, y = 0);
/// nop.b uses major op 2, x6 = 0 -> 0x04000000000.
constexpr uint64_t NOP_ENC_M = 0x00008000000ULL;
constexpr uint64_t NOP_ENC_I = 0x00008000000ULL;
constexpr uint64_t NOP_ENC_F = 0x00008000000ULL;
constexpr uint64_t NOP_ENC_X = 0x00008000000ULL;
constexpr uint64_t NOP_ENC_B = 0x04000000000ULL;

constexpr uint64_t SlotBitMask = (1ULL << 41) - 1;

inline uint64_t getCanonicalNopForUnit(UnitKind U) {
  switch (U) {
  case UnitM:
  case UnitA:
    return NOP_ENC_M;
  case UnitI:
    return NOP_ENC_I;
  case UnitF:
    return NOP_ENC_F;
  case UnitB:
    return NOP_ENC_B;
  case UnitX:
    return NOP_ENC_X;
  case UnitL:
  case UnitNone:
    return 0ULL;
  }
  return NOP_ENC_M;
}

/// Descriptor for one of the 32 5-bit bundle templates (SDM Vol. 3, Table 4-2).
struct TemplateInfo {
  bool Valid;
  const char *Name;
  UnitKind SlotUnits[3];
  int8_t MidStopSlot; // -1 = none, 0 = stop after Slot 0, 1 = stop after Slot 1
  bool EndStop;       // true iff template bit 0 is set (stop after Slot 2)
};

/// Complete 32-entry IA-64 bundle template table (0x00..0x1F).
/// Reserved encodings (0x06, 0x07, 0x14, 0x15, 0x1A, 0x1B, 0x1E, 0x1F) are
/// explicitly marked invalid.
inline constexpr TemplateInfo Templates[32] = {
    // 0x00..0x03: MII
    {true, ".mii", {UnitM, UnitI, UnitI}, -1, false},
    {true, ".mii", {UnitM, UnitI, UnitI}, -1, true},
    {true, ".mi;i", {UnitM, UnitI, UnitI}, 1, false},
    {true, ".mi;i", {UnitM, UnitI, UnitI}, 1, true},
    // 0x04..0x05: MLX
    {true, ".mlx", {UnitM, UnitL, UnitX}, -1, false},
    {true, ".mlx", {UnitM, UnitL, UnitX}, -1, true},
    // 0x06..0x07: Reserved
    {false, "", {UnitNone, UnitNone, UnitNone}, -1, false},
    {false, "", {UnitNone, UnitNone, UnitNone}, -1, false},
    // 0x08..0x0B: MMI
    {true, ".mmi", {UnitM, UnitM, UnitI}, -1, false},
    {true, ".mmi", {UnitM, UnitM, UnitI}, -1, true},
    {true, ".m;mi", {UnitM, UnitM, UnitI}, 0, false},
    {true, ".m;mi", {UnitM, UnitM, UnitI}, 0, true},
    // 0x0C..0x0D: MFI
    {true, ".mfi", {UnitM, UnitF, UnitI}, -1, false},
    {true, ".mfi", {UnitM, UnitF, UnitI}, -1, true},
    // 0x0E..0x0F: MMF
    {true, ".mmf", {UnitM, UnitM, UnitF}, -1, false},
    {true, ".mmf", {UnitM, UnitM, UnitF}, -1, true},
    // 0x10..0x11: MIB
    {true, ".mib", {UnitM, UnitI, UnitB}, -1, false},
    {true, ".mib", {UnitM, UnitI, UnitB}, -1, true},
    // 0x12..0x13: MBB
    {true, ".mbb", {UnitM, UnitB, UnitB}, -1, false},
    {true, ".mbb", {UnitM, UnitB, UnitB}, -1, true},
    // 0x14..0x15: Reserved
    {false, "", {UnitNone, UnitNone, UnitNone}, -1, false},
    {false, "", {UnitNone, UnitNone, UnitNone}, -1, false},
    // 0x16..0x17: BBB
    {true, ".bbb", {UnitB, UnitB, UnitB}, -1, false},
    {true, ".bbb", {UnitB, UnitB, UnitB}, -1, true},
    // 0x18..0x19: MMB
    {true, ".mmb", {UnitM, UnitM, UnitB}, -1, false},
    {true, ".mmb", {UnitM, UnitM, UnitB}, -1, true},
    // 0x1A..0x1B: Reserved
    {false, "", {UnitNone, UnitNone, UnitNone}, -1, false},
    {false, "", {UnitNone, UnitNone, UnitNone}, -1, false},
    // 0x1C..0x1D: MFB
    {true, ".mfb", {UnitM, UnitF, UnitB}, -1, false},
    {true, ".mfb", {UnitM, UnitF, UnitB}, -1, true},
    // 0x1E..0x1F: Reserved
    {false, "", {UnitNone, UnitNone, UnitNone}, -1, false},
    {false, "", {UnitNone, UnitNone, UnitNone}, -1, false},
};

inline const TemplateInfo &getTemplateInfo(uint8_t Template) {
  return Templates[Template & 0x1F];
}

/// Pack a 5-bit template and three 41-bit instruction slots into two 64-bit
/// little-endian bundle words (Lo64 = bytes 0..7, Hi64 = bytes 8..15).
inline void packBundle(uint8_t Template, uint64_t S0, uint64_t S1, uint64_t S2,
                       uint64_t &Lo64, uint64_t &Hi64) {
  S0 &= SlotBitMask;
  S1 &= SlotBitMask;
  S2 &= SlotBitMask;
  Lo64 = (static_cast<uint64_t>(Template) & 0x1FULL) | (S0 << 5) |
         ((S1 & 0x3FFFFULL) << 46);
  Hi64 = ((S1 >> 18) & 0x7FFFFFULL) | (S2 << 23);
}

/// Unpack two 64-bit little-endian bundle words into a 5-bit template and three
/// 41-bit instruction slots.
inline void unpackBundle(uint64_t Lo64, uint64_t Hi64, uint8_t &Template,
                         uint64_t &S0, uint64_t &S1, uint64_t &S2) {
  Template = static_cast<uint8_t>(Lo64 & 0x1FULL);
  S0 = (Lo64 >> 5) & SlotBitMask;
  S1 = ((Lo64 >> 46) | ((Hi64 & 0x7FFFFFULL) << 18)) & SlotBitMask;
  S2 = (Hi64 >> 23) & SlotBitMask;
}

/// Evaluate IA-64 `dep.z r1 = imm8, pos6, len6` (Format I13, SDM Vol. 3).
/// Requires Imm8 in [-128, 127], Pos in [0, 63], Len in [1, 64].
inline uint64_t evalDepZImm(int64_t Imm8, unsigned Pos, unsigned Len) {
  unsigned EffLen = (Pos + Len > 64u) ? (64u - Pos) : Len;
  uint64_t FieldMask = (EffLen == 64u) ? ~0ULL : ((1ULL << EffLen) - 1ULL);
  return (static_cast<uint64_t>(Imm8) & FieldMask) << Pos;
}

/// Match a 64-bit constant producible by a single 1-slot Format I13 instruction
/// `dep.z r1 = imm8, pos6, len6` (Imm8 in [-128, 127], Pos in [0, 63],
/// Len in [1, 64 - Pos]). Covers all contiguous 1-bit runs and all shifted
/// sign-extended 8-bit immediates.
inline bool matchDepZImm(uint64_t Val, int64_t &Imm8, unsigned &Pos,
                         unsigned &Len) {
  if (Val == 0) {
    Imm8 = 0;
    Pos = 0;
    Len = 1;
    return true;
  }
  unsigned T = static_cast<unsigned>(llvm::countr_zero(Val));
  uint64_t S = Val >> T;
  unsigned Width = 64u - static_cast<unsigned>(llvm::countl_zero(S));
  if (S <= 0x7FULL) {
    Imm8 = static_cast<int64_t>(S);
    Pos = T;
    Len = Width;
    return true;
  }
  uint64_t Hi = S >> 7;
  if (llvm::isMask_64(Hi)) {
    Imm8 = static_cast<int64_t>(S & 0x7FULL) - 128;
    Pos = T;
    Len = Width;
    return true;
  }
  return false;
}

/// Relocation expression specifiers for MCSpecifierExpr / IA64MCAsmInfo
/// (covering IAS/GAS `@spec(expr)` operators across ELF and PE/COFF).
enum Specifier : uint16_t {
  S_None = 0,
  S_GPREL,
  S_LTOFF,
  S_LTOFFX,
  S_FPTR,
  S_LTOFF_FPTR,
  S_IMGREL,
  S_SECREL,
  S_SEGREL,
  S_TPREL,
  S_LTOFF_TPREL,
  S_DTPMOD,
  S_DTPREL,
  S_LTOFF_DTPMOD,
  S_LTOFF_DTPREL,
  S_PLTOFF,
  S_IPLT,
  S_PCREL,
  S_SECTION,
  S_SREL,
  S_LTV
};

} // end namespace llvm::IA64

#endif // LLVM_LIB_TARGET_IA64_MCTARGETDESC_IA64BASEINFO_H
