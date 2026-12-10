//===-- llvm/Support/IA64Unwind.h - Intel Itanium SCRA unwind ---*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Shared Intel Itanium (IA-64) Software Conventions and Runtime Architecture
// (SCRA, Intel Doc. No. 245358, Ch. 11 & Appendix B) unwind descriptor decoder
// and encoder, together with container definitions for:
//   - Windows PE/COFF (.pdata 12-byte entries + .xdata Version 3 headers)
//   - ELF (.IA_64.unwind 24/12-byte entries + .IA_64.unwind_info Version 1)
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_SUPPORT_IA64UNWIND_H
#define LLVM_SUPPORT_IA64UNWIND_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/LEB128.h"
#include "llvm/Support/raw_ostream.h"
#include <algorithm>
#include <cstdint>
#include <string>

namespace llvm::IA64Unwind {

/// Unwind header flags (shared bit assignments for ELF v1 and Windows v3).
enum UnwindFlags : uint16_t {
  UNW_FLAG_EHANDLER = 0x0001, /// Exception handler (Phase 1 / SEH __except)
  UNW_FLAG_UHANDLER = 0x0002, /// Unwind/cleanup handler (Phase 2 / __finally)
};

constexpr uint16_t VersionELF = 1; /// SysV ELF psABI / Intel SCRA Version 1
constexpr uint16_t VersionWin = 3; /// Windows PE/COFF IA-64 .xdata Version 3

constexpr uint32_t WinRuntimeFunctionSize = 12;
constexpr uint32_t UnwindHeaderSize = 8;
constexpr uint32_t ELFUnwindEntry64Size = 24;
constexpr uint32_t ELFUnwindEntry32Size = 12;

/// Windows PE/COFF IA-64 .pdata RUNTIME_FUNCTION entry (12 bytes, RVAs).
struct WinRuntimeFunction {
  support::ulittle32_t BeginAddress;
  support::ulittle32_t EndAddress;
  support::ulittle32_t UnwindInfoAddress;
};
static_assert(sizeof(WinRuntimeFunction) == WinRuntimeFunctionSize,
              "IA-64 Windows RUNTIME_FUNCTION must be 12 bytes");

/// Windows PE/COFF IA-64 .xdata Version 3 header (8 bytes).
struct WinUnwindHeader {
  support::ulittle16_t Version;
  support::ulittle16_t Flags;
  support::ulittle32_t DataLength; /// Descriptor length in 8-byte qwords
};
static_assert(sizeof(WinUnwindHeader) == UnwindHeaderSize,
              "IA-64 Windows UNWIND_INFO header must be 8 bytes");

/// ELF LP64 .IA_64.unwind table entry (24 bytes, SEGREL64 offsets).
struct ELFUnwindEntry64 {
  uint64_t StartOffset = 0;
  uint64_t EndOffset = 0;
  uint64_t InfoOffset = 0;
};

/// ELF ILP32 .IA_64.unwind table entry (12 bytes, SEGREL32 offsets).
struct ELFUnwindEntry32 {
  uint32_t StartOffset = 0;
  uint32_t EndOffset = 0;
  uint32_t InfoOffset = 0;
};

/// Unified parsed unwind info header for both Windows v3 and ELF v1.
struct UnwindHeader {
  uint16_t Version = 0;
  uint16_t Flags = 0;
  uint32_t LengthQwords = 0;

  uint64_t descriptorByteSize() const {
    return static_cast<uint64_t>(LengthQwords) * 8ULL;
  }

  bool hasHandler() const {
    return (Flags & (UNW_FLAG_EHANDLER | UNW_FLAG_UHANDLER)) != 0;
  }
};

/// Parse a Windows PE/COFF IA-64 .xdata Version 3 header (8 bytes).
inline Expected<UnwindHeader> parseWinUnwindHeader(ArrayRef<uint8_t> Data) {
  if (Data.size() < UnwindHeaderSize)
    return createStringError("IA-64 Windows unwind header is truncated");
  UnwindHeader H;
  H.Version = support::endian::read16le(Data.data());
  H.Flags = support::endian::read16le(Data.data() + 2);
  H.LengthQwords = support::endian::read32le(Data.data() + 4);
  return H;
}

/// Encode an ELF .IA_64.unwind_info 64-bit header word:
///   bits [63:48] = version (1), bits [47:32] = flags, bits [31:0] = length.
inline uint64_t encodeELFUnwindHeader(uint16_t Version, uint16_t Flags,
                                      uint32_t LengthQwords) {
  return (static_cast<uint64_t>(Version) << 48) |
         (static_cast<uint64_t>(Flags) << 32) |
         static_cast<uint64_t>(LengthQwords);
}

/// Decode an ELF .IA_64.unwind_info 64-bit header word.
inline UnwindHeader decodeELFUnwindHeader(uint64_t RawWord) {
  UnwindHeader H;
  H.LengthQwords = static_cast<uint32_t>(RawWord & 0xFFFFFFFFULL);
  H.Flags = static_cast<uint16_t>((RawWord >> 32) & 0xFFFFU);
  H.Version = static_cast<uint16_t>((RawWord >> 48) & 0xFFFFU);
  return H;
}

/// Parse an ELF .IA_64.unwind_info 64-bit header from raw bytes.
inline Expected<UnwindHeader> parseELFUnwindHeader(ArrayRef<uint8_t> Data,
                                                   bool IsBigEndian = false) {
  if (Data.size() < UnwindHeaderSize)
    return createStringError("IA-64 ELF unwind info header is truncated");
  uint64_t Word = IsBigEndian ? support::endian::read64be(Data.data())
                              : support::endian::read64le(Data.data());
  return decodeELFUnwindHeader(Word);
}

/// Format unwind header flags into a readable string (e.g. "EHANDLER|UHANDLER").
inline std::string formatFlags(uint16_t Flags) {
  if (Flags == 0)
    return "NONE";
  std::string Out;
  auto Append = [&](StringRef Name) {
    if (!Out.empty())
      Out += "|";
    Out += Name.str();
  };
  if (Flags & UNW_FLAG_EHANDLER)
    Append("EHANDLER");
  if (Flags & UNW_FLAG_UHANDLER)
    Append("UHANDLER");
  uint16_t Unknown = Flags & ~(UNW_FLAG_EHANDLER | UNW_FLAG_UHANDLER);
  if (Unknown)
    Append(formatv("0x{0:X}", Unknown).str());
  return Out;
}

/// Intel Itanium SCRA unwind descriptor kinds (Appendix B).
enum class DescriptorKind : uint8_t {
  // Region headers (R1-R3)
  R1_Prologue,
  R1_Body,
  R2_PrologueGR,
  R3_Prologue,
  R3_Body,

  // Prologue descriptors (P1-P10)
  P1_BrMem,
  P2_BrGR,
  P3_PspGR,
  P3_RpGR,
  P3_PfsGR,
  P3_PredsGR,
  P3_UnatGR,
  P3_LcGR,
  P3_RpBR,
  P3_RnatGR,
  P3_BspGR,
  P3_BspstoreGR,
  P3_FpsrGR,
  P3_PriunatGR,
  P4_SpillMask,
  P5_FrgrMem,
  P6_FrMem,
  P6_GrMem,
  P7_MemStackF,
  P7_MemStackV,
  P7_SpillBase,
  P7_PspSprel,
  P7_RpWhen,
  P7_RpPsprel,
  P7_PfsWhen,
  P7_PfsPsprel,
  P7_PredsWhen,
  P7_PredsPsprel,
  P7_LcWhen,
  P7_LcPsprel,
  P7_UnatWhen,
  P7_UnatPsprel,
  P7_FpsrWhen,
  P7_FpsrPsprel,
  P8_RpSprel,
  P8_PfsSprel,
  P8_PredsSprel,
  P8_LcSprel,
  P8_UnatSprel,
  P8_FpsrSprel,
  P8_BspWhen,
  P8_BspPsprel,
  P8_BspSprel,
  P8_BspstoreWhen,
  P8_BspstorePsprel,
  P8_BspstoreSprel,
  P8_RnatWhen,
  P8_RnatPsprel,
  P8_RnatSprel,
  P8_PriunatWhenGR,
  P8_PriunatPsprel,
  P8_PriunatSprel,
  P8_PriunatWhenMem,
  P8_PspPsprel,
  P9_GrGR,
  P10_ABI,

  // Body descriptors (B1-B4)
  B1_LabelState,
  B1_CopyState,
  B2_Epilogue,
  B3_Epilogue,
  B4_LabelState,
  B4_CopyState,

  // General extended spill/restore descriptors (X1-X4)
  X1_SpillPsprel,
  X1_SpillSprel,
  X2_SpillReg,
  X2_Restore,
  X3_SpillPsprelP,
  X3_SpillSprelP,
  X4_SpillRegP,
  X4_RestoreP,
};

/// Decoded SCRA unwind descriptor record.
struct DecodedDescriptor {
  DescriptorKind Kind = DescriptorKind::R1_Prologue;
  uint32_t Offset = 0;   /// Byte offset in descriptor stream
  uint32_t ByteSize = 0; /// Encoded byte size
  uint64_t RLen = 0;     /// Region length in slots (R1/R2/R3, also P4 slot count)
  uint64_t Time = 0;     /// Slot time offset t (P7/P8/B2/B3/X1-X4)
  uint64_t Value = 0;    /// Size / pspoff / spoff / ecount / label
  uint32_t Mask = 0;     /// R2 mask, P1/P2 brmask, P6 rmask, P5/P9 grmask
  uint32_t FPMask = 0;   /// P5 20-bit frmask (f2..f5, f16..f31)
  uint8_t Reg = 0;       /// grsave (R2), gr/br (P2/P3/P9), reg (X1-X4)
  uint8_t RegSpace = 0;  /// X1-X4 (a,b) register space: 0=GR, 1=FR, 2=BR, 3=spec
  uint8_t TargetReg = 0; /// X2/X4 treg
  uint8_t TargetSpace = 0; /// X2/X4 (x,y) space: 0=GR/restore, 1=FR, 2=BR
  uint8_t QP = 0;        /// X3/X4 qualifying predicate (0..63)
  uint8_t ABI = 0;       /// P10 ABI identifier
  uint8_t Context = 0;   /// P10 ABI context code
  SmallVector<uint8_t, 8> SpillMaskBytes; /// P4 imask raw bytes
};

/// Return the SCRA format identifier ("R1"-"R3", "P1"-"P10", "B1"-"B4",
/// "X1"-"X4").
inline StringRef getFormatName(DescriptorKind Kind) {
  switch (Kind) {
  case DescriptorKind::R1_Prologue:
  case DescriptorKind::R1_Body:
    return "R1";
  case DescriptorKind::R2_PrologueGR:
    return "R2";
  case DescriptorKind::R3_Prologue:
  case DescriptorKind::R3_Body:
    return "R3";
  case DescriptorKind::P1_BrMem:
    return "P1";
  case DescriptorKind::P2_BrGR:
    return "P2";
  case DescriptorKind::P3_PspGR:
  case DescriptorKind::P3_RpGR:
  case DescriptorKind::P3_PfsGR:
  case DescriptorKind::P3_PredsGR:
  case DescriptorKind::P3_UnatGR:
  case DescriptorKind::P3_LcGR:
  case DescriptorKind::P3_RpBR:
  case DescriptorKind::P3_RnatGR:
  case DescriptorKind::P3_BspGR:
  case DescriptorKind::P3_BspstoreGR:
  case DescriptorKind::P3_FpsrGR:
  case DescriptorKind::P3_PriunatGR:
    return "P3";
  case DescriptorKind::P4_SpillMask:
    return "P4";
  case DescriptorKind::P5_FrgrMem:
    return "P5";
  case DescriptorKind::P6_FrMem:
  case DescriptorKind::P6_GrMem:
    return "P6";
  case DescriptorKind::P7_MemStackF:
  case DescriptorKind::P7_MemStackV:
  case DescriptorKind::P7_SpillBase:
  case DescriptorKind::P7_PspSprel:
  case DescriptorKind::P7_RpWhen:
  case DescriptorKind::P7_RpPsprel:
  case DescriptorKind::P7_PfsWhen:
  case DescriptorKind::P7_PfsPsprel:
  case DescriptorKind::P7_PredsWhen:
  case DescriptorKind::P7_PredsPsprel:
  case DescriptorKind::P7_LcWhen:
  case DescriptorKind::P7_LcPsprel:
  case DescriptorKind::P7_UnatWhen:
  case DescriptorKind::P7_UnatPsprel:
  case DescriptorKind::P7_FpsrWhen:
  case DescriptorKind::P7_FpsrPsprel:
    return "P7";
  case DescriptorKind::P8_RpSprel:
  case DescriptorKind::P8_PfsSprel:
  case DescriptorKind::P8_PredsSprel:
  case DescriptorKind::P8_LcSprel:
  case DescriptorKind::P8_UnatSprel:
  case DescriptorKind::P8_FpsrSprel:
  case DescriptorKind::P8_BspWhen:
  case DescriptorKind::P8_BspPsprel:
  case DescriptorKind::P8_BspSprel:
  case DescriptorKind::P8_BspstoreWhen:
  case DescriptorKind::P8_BspstorePsprel:
  case DescriptorKind::P8_BspstoreSprel:
  case DescriptorKind::P8_RnatWhen:
  case DescriptorKind::P8_RnatPsprel:
  case DescriptorKind::P8_RnatSprel:
  case DescriptorKind::P8_PriunatWhenGR:
  case DescriptorKind::P8_PriunatPsprel:
  case DescriptorKind::P8_PriunatSprel:
  case DescriptorKind::P8_PriunatWhenMem:
  case DescriptorKind::P8_PspPsprel:
    return "P8";
  case DescriptorKind::P9_GrGR:
    return "P9";
  case DescriptorKind::P10_ABI:
    return "P10";
  case DescriptorKind::B1_LabelState:
  case DescriptorKind::B1_CopyState:
    return "B1";
  case DescriptorKind::B2_Epilogue:
    return "B2";
  case DescriptorKind::B3_Epilogue:
    return "B3";
  case DescriptorKind::B4_LabelState:
  case DescriptorKind::B4_CopyState:
    return "B4";
  case DescriptorKind::X1_SpillPsprel:
  case DescriptorKind::X1_SpillSprel:
    return "X1";
  case DescriptorKind::X2_SpillReg:
  case DescriptorKind::X2_Restore:
    return "X2";
  case DescriptorKind::X3_SpillPsprelP:
  case DescriptorKind::X3_SpillSprelP:
    return "X3";
  case DescriptorKind::X4_SpillRegP:
  case DescriptorKind::X4_RestoreP:
    return "X4";
  }
  return "?";
}

/// Return the canonical SCRA descriptor name.
inline StringRef getDescriptorName(DescriptorKind Kind) {
  switch (Kind) {
  case DescriptorKind::R1_Prologue:
  case DescriptorKind::R3_Prologue:
    return "prologue";
  case DescriptorKind::R1_Body:
  case DescriptorKind::R3_Body:
    return "body";
  case DescriptorKind::R2_PrologueGR:
    return "prologue_gr";
  case DescriptorKind::P1_BrMem:
    return "br_mem";
  case DescriptorKind::P2_BrGR:
    return "br_gr";
  case DescriptorKind::P3_PspGR:
    return "psp_gr";
  case DescriptorKind::P3_RpGR:
    return "rp_gr";
  case DescriptorKind::P3_PfsGR:
    return "pfs_gr";
  case DescriptorKind::P3_PredsGR:
    return "preds_gr";
  case DescriptorKind::P3_UnatGR:
    return "unat_gr";
  case DescriptorKind::P3_LcGR:
    return "lc_gr";
  case DescriptorKind::P3_RpBR:
    return "rp_br";
  case DescriptorKind::P3_RnatGR:
    return "rnat_gr";
  case DescriptorKind::P3_BspGR:
    return "bsp_gr";
  case DescriptorKind::P3_BspstoreGR:
    return "bspstore_gr";
  case DescriptorKind::P3_FpsrGR:
    return "fpsr_gr";
  case DescriptorKind::P3_PriunatGR:
    return "priunat_gr";
  case DescriptorKind::P4_SpillMask:
    return "spill_mask";
  case DescriptorKind::P5_FrgrMem:
    return "frgr_mem";
  case DescriptorKind::P6_FrMem:
    return "fr_mem";
  case DescriptorKind::P6_GrMem:
    return "gr_mem";
  case DescriptorKind::P7_MemStackF:
    return "mem_stack_f";
  case DescriptorKind::P7_MemStackV:
    return "mem_stack_v";
  case DescriptorKind::P7_SpillBase:
    return "spill_base";
  case DescriptorKind::P7_PspSprel:
    return "psp_sprel";
  case DescriptorKind::P7_RpWhen:
    return "rp_when";
  case DescriptorKind::P7_RpPsprel:
    return "rp_psprel";
  case DescriptorKind::P7_PfsWhen:
    return "pfs_when";
  case DescriptorKind::P7_PfsPsprel:
    return "pfs_psprel";
  case DescriptorKind::P7_PredsWhen:
    return "preds_when";
  case DescriptorKind::P7_PredsPsprel:
    return "preds_psprel";
  case DescriptorKind::P7_LcWhen:
    return "lc_when";
  case DescriptorKind::P7_LcPsprel:
    return "lc_psprel";
  case DescriptorKind::P7_UnatWhen:
    return "unat_when";
  case DescriptorKind::P7_UnatPsprel:
    return "unat_psprel";
  case DescriptorKind::P7_FpsrWhen:
    return "fpsr_when";
  case DescriptorKind::P7_FpsrPsprel:
    return "fpsr_psprel";
  case DescriptorKind::P8_RpSprel:
    return "rp_sprel";
  case DescriptorKind::P8_PfsSprel:
    return "pfs_sprel";
  case DescriptorKind::P8_PredsSprel:
    return "preds_sprel";
  case DescriptorKind::P8_LcSprel:
    return "lc_sprel";
  case DescriptorKind::P8_UnatSprel:
    return "unat_sprel";
  case DescriptorKind::P8_FpsrSprel:
    return "fpsr_sprel";
  case DescriptorKind::P8_BspWhen:
    return "bsp_when";
  case DescriptorKind::P8_BspPsprel:
    return "bsp_psprel";
  case DescriptorKind::P8_BspSprel:
    return "bsp_sprel";
  case DescriptorKind::P8_BspstoreWhen:
    return "bspstore_when";
  case DescriptorKind::P8_BspstorePsprel:
    return "bspstore_psprel";
  case DescriptorKind::P8_BspstoreSprel:
    return "bspstore_sprel";
  case DescriptorKind::P8_RnatWhen:
    return "rnat_when";
  case DescriptorKind::P8_RnatPsprel:
    return "rnat_psprel";
  case DescriptorKind::P8_RnatSprel:
    return "rnat_sprel";
  case DescriptorKind::P8_PriunatWhenGR:
    return "priunat_when_gr";
  case DescriptorKind::P8_PriunatPsprel:
    return "priunat_psprel";
  case DescriptorKind::P8_PriunatSprel:
    return "priunat_sprel";
  case DescriptorKind::P8_PriunatWhenMem:
    return "priunat_when_mem";
  case DescriptorKind::P8_PspPsprel:
    return "psp_psprel";
  case DescriptorKind::P9_GrGR:
    return "gr_gr";
  case DescriptorKind::P10_ABI:
    return "abi";
  case DescriptorKind::B1_LabelState:
  case DescriptorKind::B4_LabelState:
    return "label_state";
  case DescriptorKind::B1_CopyState:
  case DescriptorKind::B4_CopyState:
    return "copy_state";
  case DescriptorKind::B2_Epilogue:
  case DescriptorKind::B3_Epilogue:
    return "epilogue";
  case DescriptorKind::X1_SpillPsprel:
    return "spill_psprel";
  case DescriptorKind::X1_SpillSprel:
    return "spill_sprel";
  case DescriptorKind::X2_SpillReg:
    return "spill_reg";
  case DescriptorKind::X2_Restore:
    return "restore";
  case DescriptorKind::X3_SpillPsprelP:
    return "spill_psprel_p";
  case DescriptorKind::X3_SpillSprelP:
    return "spill_sprel_p";
  case DescriptorKind::X4_SpillRegP:
    return "spill_reg_p";
  case DescriptorKind::X4_RestoreP:
    return "restore_p";
  }
  return "unknown";
}

/// Return human-readable name for P10 ABI identifier (SCRA Appendix B /
/// Intel IAS / ELFOSABI constants).
inline StringRef getABIName(uint8_t ABI) {
  switch (ABI) {
  case 0:
    return "SVR4";
  case 1:
    return "HP-UX";
  case 2:
    return "NT";
  case 3:
    return "VMS";
  case 9:
    return "FreeBSD";
  case 13:
    return "OpenVMS";
  case 14:
    return "NSK";
  default:
    return "unknown";
  }
}

/// Format an X1-X4 source register specification (ab, reg).
inline std::string formatXReg(uint8_t AB, uint8_t Reg) {
  switch (AB & 0x3) {
  case 0:
    return formatv("r{0}", unsigned(Reg)).str();
  case 1:
    return formatv("f{0}", unsigned(Reg)).str();
  case 2:
    return formatv("b{0}", unsigned(Reg)).str();
  case 3:
    switch (Reg) {
    case 0:
      return "pr";
    case 1:
      return "psp";
    case 2:
      return "priunat";
    case 3:
      return "rp";
    case 4:
      return "ar.bsp";
    case 5:
      return "ar.bspstore";
    case 6:
      return "ar.rnat";
    case 7:
      return "ar.unat";
    case 8:
      return "ar.fpsr";
    case 9:
      return "ar.pfs";
    case 10:
      return "ar.lc";
    default:
      return formatv("special({0})", unsigned(Reg)).str();
    }
  }
  return "?";
}

/// Format an X2/X4 target register specification (xy, treg).
inline std::string formatXTargetReg(uint8_t XY, uint8_t TReg) {
  switch (XY & 0x3) {
  case 0:
    return TReg == 0 ? std::string("restore")
                     : formatv("r{0}", unsigned(TReg)).str();
  case 1:
    return formatv("f{0}", unsigned(TReg)).str();
  case 2:
    return formatv("b{0}", unsigned(TReg)).str();
  default:
    return formatv("reserved({0})", unsigned(TReg)).str();
  }
}

/// Format a 4-bit preserved GR mask (bits 0..3 -> r4..r7).
inline std::string formatGRMask(uint32_t Mask) {
  std::string Out;
  for (unsigned I = 0; I < 4; ++I) {
    if (Mask & (1U << I)) {
      if (!Out.empty())
        Out += ",";
      Out += formatv("r{0}", 4 + I).str();
    }
  }
  return Out.empty() ? std::string("none") : Out;
}

/// Format a 5-bit preserved BR mask (bits 0..4 -> b1..b5).
inline std::string formatBRMask(uint32_t Mask) {
  std::string Out;
  for (unsigned I = 0; I < 5; ++I) {
    if (Mask & (1U << I)) {
      if (!Out.empty())
        Out += ",";
      Out += formatv("b{0}", 1 + I).str();
    }
  }
  return Out.empty() ? std::string("none") : Out;
}

/// Format a 20-bit preserved FR mask (bits 0..3 -> f2..f5, 4..19 -> f16..f31).
inline std::string formatFRMask(uint32_t Mask) {
  std::string Out;
  auto Append = [&](unsigned Reg) {
    if (!Out.empty())
      Out += ",";
    Out += formatv("f{0}", Reg).str();
  };
  for (unsigned I = 0; I < 4; ++I)
    if (Mask & (1U << I))
      Append(2 + I);
  for (unsigned I = 0; I < 16; ++I)
    if (Mask & (1U << (4 + I)))
      Append(16 + I);
  return Out.empty() ? std::string("none") : Out;
}

/// Format an R2 prologue_gr 4-bit mask (bit 3=rp, 2=pfs, 1=psp, 0=pr).
inline std::string formatR2Mask(uint32_t Mask) {
  std::string Out;
  auto Append = [&](StringRef Name) {
    if (!Out.empty())
      Out += ",";
    Out += Name.str();
  };
  if (Mask & 0x8)
    Append("rp");
  if (Mask & 0x4)
    Append("ar.pfs");
  if (Mask & 0x2)
    Append("psp");
  if (Mask & 0x1)
    Append("pr");
  return Out.empty() ? std::string("none") : Out;
}

/// Format a decoded SCRA descriptor as a concise human-readable line.
inline std::string formatDescriptor(const DecodedDescriptor &D) {
  std::string Result;
  raw_string_ostream OS(Result);
  OS << getFormatName(D.Kind) << ": " << getDescriptorName(D.Kind);

  switch (D.Kind) {
  case DescriptorKind::R1_Prologue:
  case DescriptorKind::R1_Body:
  case DescriptorKind::R3_Prologue:
  case DescriptorKind::R3_Body:
    OS << "(rlen=" << D.RLen << ")";
    break;
  case DescriptorKind::R2_PrologueGR:
    OS << "(mask=[" << formatR2Mask(D.Mask) << "], grsave=r"
       << unsigned(D.Reg) << ", rlen=" << D.RLen << ")";
    break;
  case DescriptorKind::P1_BrMem:
    OS << "(brmask=[" << formatBRMask(D.Mask) << "])";
    break;
  case DescriptorKind::P2_BrGR:
    OS << "(brmask=[" << formatBRMask(D.Mask) << "], gr=r" << unsigned(D.Reg)
       << ")";
    break;
  case DescriptorKind::P3_RpBR:
    OS << "(br=b" << unsigned(D.Reg) << ")";
    break;
  case DescriptorKind::P3_PspGR:
  case DescriptorKind::P3_RpGR:
  case DescriptorKind::P3_PfsGR:
  case DescriptorKind::P3_PredsGR:
  case DescriptorKind::P3_UnatGR:
  case DescriptorKind::P3_LcGR:
  case DescriptorKind::P3_RnatGR:
  case DescriptorKind::P3_BspGR:
  case DescriptorKind::P3_BspstoreGR:
  case DescriptorKind::P3_FpsrGR:
  case DescriptorKind::P3_PriunatGR:
    OS << "(gr=r" << unsigned(D.Reg) << ")";
    break;
  case DescriptorKind::P4_SpillMask: {
    OS << "(imask=[";
    bool First = true;
    for (uint64_t Slot = 0; Slot < D.RLen; ++Slot) {
      size_t ByteIdx = static_cast<size_t>(Slot / 4);
      if (ByteIdx >= D.SpillMaskBytes.size())
        break;
      unsigned Shift = 6 - 2 * static_cast<unsigned>(Slot % 4);
      unsigned Tag = (D.SpillMaskBytes[ByteIdx] >> Shift) & 0x3U;
      if (Tag == 0)
        continue;
      if (!First)
        OS << ", ";
      First = false;
      static const char *const TagNames[4] = {"-", "fr", "gr", "br"};
      OS << "t" << Slot << "=" << TagNames[Tag];
    }
    OS << "])";
    break;
  }
  case DescriptorKind::P5_FrgrMem:
    OS << "(grmask=[" << formatGRMask(D.Mask) << "], frmask=["
       << formatFRMask(D.FPMask) << "])";
    break;
  case DescriptorKind::P6_FrMem:
    OS << "(frmask=[" << formatFRMask(D.Mask) << "])";
    break;
  case DescriptorKind::P6_GrMem:
    OS << "(grmask=[" << formatGRMask(D.Mask) << "])";
    break;
  case DescriptorKind::P7_MemStackF:
    OS << "(t=" << D.Time << ", size=" << D.Value << " [" << (D.Value * 16)
       << "B])";
    break;
  case DescriptorKind::P7_MemStackV:
  case DescriptorKind::P7_RpWhen:
  case DescriptorKind::P7_PfsWhen:
  case DescriptorKind::P7_PredsWhen:
  case DescriptorKind::P7_LcWhen:
  case DescriptorKind::P7_UnatWhen:
  case DescriptorKind::P7_FpsrWhen:
  case DescriptorKind::P8_BspWhen:
  case DescriptorKind::P8_BspstoreWhen:
  case DescriptorKind::P8_RnatWhen:
  case DescriptorKind::P8_PriunatWhenGR:
  case DescriptorKind::P8_PriunatWhenMem:
    OS << "(t=" << D.Time << ")";
    break;
  case DescriptorKind::P7_SpillBase:
  case DescriptorKind::P7_RpPsprel:
  case DescriptorKind::P7_PfsPsprel:
  case DescriptorKind::P7_PredsPsprel:
  case DescriptorKind::P7_LcPsprel:
  case DescriptorKind::P7_UnatPsprel:
  case DescriptorKind::P7_FpsrPsprel:
  case DescriptorKind::P8_BspPsprel:
  case DescriptorKind::P8_BspstorePsprel:
  case DescriptorKind::P8_RnatPsprel:
  case DescriptorKind::P8_PriunatPsprel:
  case DescriptorKind::P8_PspPsprel:
    OS << "(pspoff=" << D.Value << ")";
    break;
  case DescriptorKind::P7_PspSprel:
  case DescriptorKind::P8_RpSprel:
  case DescriptorKind::P8_PfsSprel:
  case DescriptorKind::P8_PredsSprel:
  case DescriptorKind::P8_LcSprel:
  case DescriptorKind::P8_UnatSprel:
  case DescriptorKind::P8_FpsrSprel:
  case DescriptorKind::P8_BspSprel:
  case DescriptorKind::P8_BspstoreSprel:
  case DescriptorKind::P8_RnatSprel:
  case DescriptorKind::P8_PriunatSprel:
    OS << "(spoff=" << D.Value << ")";
    break;
  case DescriptorKind::P9_GrGR:
    OS << "(grmask=[" << formatGRMask(D.Mask) << "], gr=r" << unsigned(D.Reg)
       << ")";
    break;
  case DescriptorKind::P10_ABI:
    OS << "(abi=" << getABIName(D.ABI) << " (" << unsigned(D.ABI)
       << "), context=0x" << formatv("{0:X2}", unsigned(D.Context)) << ")";
    break;
  case DescriptorKind::B1_LabelState:
  case DescriptorKind::B1_CopyState:
  case DescriptorKind::B4_LabelState:
  case DescriptorKind::B4_CopyState:
    OS << "(label=" << D.Value << ")";
    break;
  case DescriptorKind::B2_Epilogue:
  case DescriptorKind::B3_Epilogue:
    OS << "(t=" << D.Time << ", ecount=" << D.Value << ")";
    break;
  case DescriptorKind::X1_SpillPsprel:
    OS << "(reg=" << formatXReg(D.RegSpace, D.Reg) << ", t=" << D.Time
       << ", pspoff=" << D.Value << ")";
    break;
  case DescriptorKind::X1_SpillSprel:
    OS << "(reg=" << formatXReg(D.RegSpace, D.Reg) << ", t=" << D.Time
       << ", spoff=" << D.Value << ")";
    break;
  case DescriptorKind::X2_SpillReg:
    OS << "(reg=" << formatXReg(D.RegSpace, D.Reg)
       << ", treg=" << formatXTargetReg(D.TargetSpace, D.TargetReg)
       << ", t=" << D.Time << ")";
    break;
  case DescriptorKind::X2_Restore:
    OS << "(reg=" << formatXReg(D.RegSpace, D.Reg) << ", t=" << D.Time << ")";
    break;
  case DescriptorKind::X3_SpillPsprelP:
    OS << "(qp=p" << unsigned(D.QP) << ", reg=" << formatXReg(D.RegSpace, D.Reg)
       << ", t=" << D.Time << ", pspoff=" << D.Value << ")";
    break;
  case DescriptorKind::X3_SpillSprelP:
    OS << "(qp=p" << unsigned(D.QP) << ", reg=" << formatXReg(D.RegSpace, D.Reg)
       << ", t=" << D.Time << ", spoff=" << D.Value << ")";
    break;
  case DescriptorKind::X4_SpillRegP:
    OS << "(qp=p" << unsigned(D.QP) << ", reg=" << formatXReg(D.RegSpace, D.Reg)
       << ", treg=" << formatXTargetReg(D.TargetSpace, D.TargetReg)
       << ", t=" << D.Time << ")";
    break;
  case DescriptorKind::X4_RestoreP:
    OS << "(qp=p" << unsigned(D.QP) << ", reg=" << formatXReg(D.RegSpace, D.Reg)
       << ", t=" << D.Time << ")";
    break;
  }
  return Result;
}

/// Decode a complete Itanium SCRA unwind descriptor byte stream.
/// Stops cleanly upon encountering trailing all-zero padding bytes, optionally
/// returning the count of trailing zero-padding bytes in \p PaddingBytes.
inline Expected<SmallVector<DecodedDescriptor, 16>>
parseSCRAUnwindDescriptors(ArrayRef<uint8_t> Bytes,
                           uint32_t *PaddingBytes = nullptr) {
  SmallVector<DecodedDescriptor, 16> Result;
  if (PaddingBytes)
    *PaddingBytes = 0;

  size_t Pos = 0;
  const size_t Size = Bytes.size();
  bool InBody = false;
  uint64_t CurrentRLen = 0;

  auto ReadULEB = [&](uint64_t &Out) -> Error {
    if (Pos >= Size)
      return createStringError(
          formatv("truncated ULEB128 operand at descriptor offset 0x{0:X}", Pos)
              .str());
    unsigned Consumed = 0;
    const char *ErrMsg = nullptr;
    Out = decodeULEB128(Bytes.data() + Pos, &Consumed, Bytes.data() + Size,
                        &ErrMsg);
    if (ErrMsg)
      return createStringError(
          formatv("invalid ULEB128 at descriptor offset 0x{0:X}: {1}", Pos,
                  ErrMsg)
              .str());
    Pos += Consumed;
    return Error::success();
  };

  auto NeedBytes = [&](size_t Count, StringRef Desc) -> Error {
    if (Count > Size - Pos)
      return createStringError(
          formatv("truncated {0} descriptor at offset 0x{1:X}", Desc, Pos)
              .str());
    return Error::success();
  };

  while (Pos < Size) {
    // Trailing zero bytes (0x00) pad the stream to an 8-byte boundary.
    if (Bytes[Pos] == 0x00 &&
        std::all_of(Bytes.begin() + Pos, Bytes.end(),
                    [](uint8_t B) { return B == 0x00; })) {
      if (PaddingBytes)
        *PaddingBytes = static_cast<uint32_t>(Size - Pos);
      break;
    }

    const size_t StartPos = Pos;
    uint8_t B0 = Bytes[Pos++];
    DecodedDescriptor D;
    D.Offset = static_cast<uint32_t>(StartPos);

    // Region header records (MSB == 0)
    if ((B0 & 0x80) == 0) {
      if ((B0 & 0xC0) == 0x00) {
        // R1: 0 0 r rlen[4:0]
        bool IsBody = (B0 & 0x20) != 0;
        D.Kind =
            IsBody ? DescriptorKind::R1_Body : DescriptorKind::R1_Prologue;
        D.RLen = B0 & 0x1F;
        InBody = IsBody;
        CurrentRLen = D.RLen;
      } else if ((B0 & 0xF8) == 0x40) {
        // R2: 0 1 0 0 0 mask[3:1], mask[0] grsave[6:0], rlen(ULEB128)
        if (Error E = NeedBytes(1, "R2 prologue_gr"))
          return std::move(E);
        uint8_t B1 = Bytes[Pos++];
        D.Kind = DescriptorKind::R2_PrologueGR;
        D.Mask = ((B0 & 0x07U) << 1) | ((B1 >> 7) & 0x01U);
        D.Reg = B1 & 0x7F;
        if (Error E = ReadULEB(D.RLen))
          return std::move(E);
        InBody = false;
        CurrentRLen = D.RLen;
      } else if (B0 == 0x60 || B0 == 0x61) {
        // R3: 0 1 1 0 0 0 0 r, rlen(ULEB128)
        bool IsBody = (B0 & 0x01) != 0;
        D.Kind =
            IsBody ? DescriptorKind::R3_Body : DescriptorKind::R3_Prologue;
        if (Error E = ReadULEB(D.RLen))
          return std::move(E);
        InBody = IsBody;
        CurrentRLen = D.RLen;
      } else {
        return createStringError(
            formatv("reserved SCRA region header byte 0x{0:X2} at offset "
                    "0x{1:X}",
                    unsigned(B0), StartPos)
                .str());
      }
      D.ByteSize = static_cast<uint32_t>(Pos - StartPos);
      Result.push_back(std::move(D));
      continue;
    }

    // General X1-X4 records (0xF9..0xFC, valid in both prologue and body)
    if (B0 >= 0xF9 && B0 <= 0xFC) {
      if (B0 == 0xF9) {
        // X1: 0xF9, r a b reg[4:0], t(ULEB128), offset(ULEB128)
        if (Error E = NeedBytes(1, "X1"))
          return std::move(E);
        uint8_t B1 = Bytes[Pos++];
        bool IsSprel = (B1 & 0x80) != 0;
        D.Kind = IsSprel ? DescriptorKind::X1_SpillSprel
                         : DescriptorKind::X1_SpillPsprel;
        D.RegSpace = (B1 >> 5) & 0x03;
        D.Reg = B1 & 0x1F;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
      } else if (B0 == 0xFA) {
        // X2: 0xFA, x a b reg[4:0], y treg[6:0], t(ULEB128)
        if (Error E = NeedBytes(2, "X2"))
          return std::move(E);
        uint8_t B1 = Bytes[Pos++];
        uint8_t B2 = Bytes[Pos++];
        D.RegSpace = (B1 >> 5) & 0x03;
        D.Reg = B1 & 0x1F;
        D.TargetSpace = (((B1 >> 7) & 0x01) << 1) | ((B2 >> 7) & 0x01);
        D.TargetReg = B2 & 0x7F;
        D.Kind = (D.TargetSpace == 0 && D.TargetReg == 0)
                     ? DescriptorKind::X2_Restore
                     : DescriptorKind::X2_SpillReg;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
      } else if (B0 == 0xFB) {
        // X3: 0xFB, r 0 qp[5:0], 0 a b reg[4:0], t(ULEB128), offset(ULEB128)
        if (Error E = NeedBytes(2, "X3"))
          return std::move(E);
        uint8_t B1 = Bytes[Pos++];
        uint8_t B2 = Bytes[Pos++];
        bool IsSprel = (B1 & 0x80) != 0;
        D.Kind = IsSprel ? DescriptorKind::X3_SpillSprelP
                         : DescriptorKind::X3_SpillPsprelP;
        D.QP = B1 & 0x3F;
        D.RegSpace = (B2 >> 5) & 0x03;
        D.Reg = B2 & 0x1F;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
      } else {
        // X4: 0xFC, 0 0 qp[5:0], x a b reg[4:0], y treg[6:0], t(ULEB128)
        if (Error E = NeedBytes(3, "X4"))
          return std::move(E);
        uint8_t B1 = Bytes[Pos++];
        uint8_t B2 = Bytes[Pos++];
        uint8_t B3 = Bytes[Pos++];
        D.QP = B1 & 0x3F;
        D.RegSpace = (B2 >> 5) & 0x03;
        D.Reg = B2 & 0x1F;
        D.TargetSpace = (((B2 >> 7) & 0x01) << 1) | ((B3 >> 7) & 0x01);
        D.TargetReg = B3 & 0x7F;
        D.Kind = (D.TargetSpace == 0 && D.TargetReg == 0)
                     ? DescriptorKind::X4_RestoreP
                     : DescriptorKind::X4_SpillRegP;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
      }
      D.ByteSize = static_cast<uint32_t>(Pos - StartPos);
      Result.push_back(std::move(D));
      continue;
    }

    if (InBody) {
      // Body descriptors (B1-B4)
      if ((B0 & 0xC0) == 0x80) {
        // B1: 1 0 r label[4:0] (0x80..0xBF)
        bool IsCopy = (B0 & 0x20) != 0;
        D.Kind = IsCopy ? DescriptorKind::B1_CopyState
                        : DescriptorKind::B1_LabelState;
        D.Value = B0 & 0x1F;
      } else if ((B0 & 0xE0) == 0xC0) {
        // B2: 1 1 0 ecount[4:0] (0xC0..0xDF), t(ULEB128)
        D.Kind = DescriptorKind::B2_Epilogue;
        D.Value = B0 & 0x1F;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
      } else if (B0 == 0xE0) {
        // B3: 0xE0, t(ULEB128), ecount(ULEB128)
        D.Kind = DescriptorKind::B3_Epilogue;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
      } else if (B0 == 0xF0 || B0 == 0xF8) {
        // B4: 1 1 1 1 r 0 0 0 (0xF0 label_state / 0xF8 copy_state), label
        bool IsCopy = (B0 & 0x08) != 0;
        D.Kind = IsCopy ? DescriptorKind::B4_CopyState
                        : DescriptorKind::B4_LabelState;
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
      } else {
        return createStringError(
            formatv("reserved SCRA body descriptor byte 0x{0:X2} at offset "
                    "0x{1:X}",
                    unsigned(B0), StartPos)
                .str());
      }
      D.ByteSize = static_cast<uint32_t>(Pos - StartPos);
      Result.push_back(std::move(D));
      continue;
    }

    // Prologue descriptors (P1-P10)
    if ((B0 & 0xE0) == 0x80) {
      // P1: 1 0 0 brmask[4:0] (0x80..0x9F)
      D.Kind = DescriptorKind::P1_BrMem;
      D.Mask = B0 & 0x1F;
    } else if ((B0 & 0xF0) == 0xA0) {
      // P2: 1 0 1 0 brmask[4:1], brmask[0] gr[6:0]
      if (Error E = NeedBytes(1, "P2 br_gr"))
        return std::move(E);
      uint8_t B1 = Bytes[Pos++];
      D.Kind = DescriptorKind::P2_BrGR;
      D.Mask = ((B0 & 0x0FU) << 1) | ((B1 >> 7) & 0x01U);
      D.Reg = B1 & 0x7F;
    } else if ((B0 & 0xF8) == 0xB0) {
      // P3: 1 0 1 1 0 r[3:1], r[0] gr/br[6:0]
      if (Error E = NeedBytes(1, "P3"))
        return std::move(E);
      uint8_t B1 = Bytes[Pos++];
      unsigned R = ((B0 & 0x07U) << 1) | ((B1 >> 7) & 0x01U);
      D.Reg = B1 & 0x7F;
      switch (R) {
      case 0:
        D.Kind = DescriptorKind::P3_PspGR;
        break;
      case 1:
        D.Kind = DescriptorKind::P3_RpGR;
        break;
      case 2:
        D.Kind = DescriptorKind::P3_PfsGR;
        break;
      case 3:
        D.Kind = DescriptorKind::P3_PredsGR;
        break;
      case 4:
        D.Kind = DescriptorKind::P3_UnatGR;
        break;
      case 5:
        D.Kind = DescriptorKind::P3_LcGR;
        break;
      case 6:
        D.Kind = DescriptorKind::P3_RpBR;
        break;
      case 7:
        D.Kind = DescriptorKind::P3_RnatGR;
        break;
      case 8:
        D.Kind = DescriptorKind::P3_BspGR;
        break;
      case 9:
        D.Kind = DescriptorKind::P3_BspstoreGR;
        break;
      case 10:
        D.Kind = DescriptorKind::P3_FpsrGR;
        break;
      case 11:
        D.Kind = DescriptorKind::P3_PriunatGR;
        break;
      default:
        return createStringError(
            formatv("reserved SCRA P3 sub-opcode {0} at offset 0x{1:X}", R,
                    StartPos)
                .str());
      }
    } else if (B0 == 0xB8) {
      // P4: spill_mask (ceil(2 * rlen / 8) == (rlen + 3) / 4 bytes)
      if (CurrentRLen > (static_cast<uint64_t>(Size - Pos) * 4ULL))
        return createStringError(
            formatv("truncated P4 spill_mask (rlen={0}) at offset 0x{1:X}",
                    CurrentRLen, StartPos)
                .str());
      size_t MaskBytes = static_cast<size_t>((CurrentRLen + 3ULL) / 4ULL);
      if (Error E = NeedBytes(MaskBytes, "P4 spill_mask"))
        return std::move(E);
      D.Kind = DescriptorKind::P4_SpillMask;
      D.RLen = CurrentRLen;
      D.SpillMaskBytes.assign(Bytes.begin() + Pos,
                              Bytes.begin() + Pos + MaskBytes);
      Pos += MaskBytes;
    } else if (B0 == 0xB9) {
      // P5: frgr_mem (grmask[3:0]|frmask[19:16], frmask[15:8], frmask[7:0])
      if (Error E = NeedBytes(3, "P5 frgr_mem"))
        return std::move(E);
      uint8_t B1 = Bytes[Pos++];
      uint8_t B2 = Bytes[Pos++];
      uint8_t B3 = Bytes[Pos++];
      D.Kind = DescriptorKind::P5_FrgrMem;
      D.Mask = (B1 >> 4) & 0x0FU;
      D.FPMask = (static_cast<uint32_t>(B1 & 0x0FU) << 16) |
                 (static_cast<uint32_t>(B2) << 8) | static_cast<uint32_t>(B3);
    } else if ((B0 & 0xE0) == 0xC0) {
      // P6: 1 1 0 r rmask[3:0] (0xC0..0xDF)
      bool IsGR = (B0 & 0x10) != 0;
      D.Kind = IsGR ? DescriptorKind::P6_GrMem : DescriptorKind::P6_FrMem;
      D.Mask = B0 & 0x0F;
    } else if ((B0 & 0xF0) == 0xE0) {
      // P7: 1 1 1 0 r[3:0] (0xE0..0xEF)
      unsigned R = B0 & 0x0FU;
      switch (R) {
      case 0:
        D.Kind = DescriptorKind::P7_MemStackF;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
        break;
      case 1:
        D.Kind = DescriptorKind::P7_MemStackV;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
        break;
      case 2:
        D.Kind = DescriptorKind::P7_SpillBase;
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
        break;
      case 3:
        D.Kind = DescriptorKind::P7_PspSprel;
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
        break;
      case 4:
        D.Kind = DescriptorKind::P7_RpWhen;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
        break;
      case 5:
        D.Kind = DescriptorKind::P7_RpPsprel;
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
        break;
      case 6:
        D.Kind = DescriptorKind::P7_PfsWhen;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
        break;
      case 7:
        D.Kind = DescriptorKind::P7_PfsPsprel;
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
        break;
      case 8:
        D.Kind = DescriptorKind::P7_PredsWhen;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
        break;
      case 9:
        D.Kind = DescriptorKind::P7_PredsPsprel;
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
        break;
      case 10:
        D.Kind = DescriptorKind::P7_LcWhen;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
        break;
      case 11:
        D.Kind = DescriptorKind::P7_LcPsprel;
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
        break;
      case 12:
        D.Kind = DescriptorKind::P7_UnatWhen;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
        break;
      case 13:
        D.Kind = DescriptorKind::P7_UnatPsprel;
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
        break;
      case 14:
        D.Kind = DescriptorKind::P7_FpsrWhen;
        if (Error E = ReadULEB(D.Time))
          return std::move(E);
        break;
      case 15:
        D.Kind = DescriptorKind::P7_FpsrPsprel;
        if (Error E = ReadULEB(D.Value))
          return std::move(E);
        break;
      }
    } else if (B0 == 0xF0) {
      // P8: 0xF0, r[7:0], ULEB128
      if (Error E = NeedBytes(1, "P8"))
        return std::move(E);
      uint8_t R = Bytes[Pos++];
      bool IsTime = false;
      switch (R) {
      case 1:
        D.Kind = DescriptorKind::P8_RpSprel;
        break;
      case 2:
        D.Kind = DescriptorKind::P8_PfsSprel;
        break;
      case 3:
        D.Kind = DescriptorKind::P8_PredsSprel;
        break;
      case 4:
        D.Kind = DescriptorKind::P8_LcSprel;
        break;
      case 5:
        D.Kind = DescriptorKind::P8_UnatSprel;
        break;
      case 6:
        D.Kind = DescriptorKind::P8_FpsrSprel;
        break;
      case 7:
        D.Kind = DescriptorKind::P8_BspWhen;
        IsTime = true;
        break;
      case 8:
        D.Kind = DescriptorKind::P8_BspPsprel;
        break;
      case 9:
        D.Kind = DescriptorKind::P8_BspSprel;
        break;
      case 10:
        D.Kind = DescriptorKind::P8_BspstoreWhen;
        IsTime = true;
        break;
      case 11:
        D.Kind = DescriptorKind::P8_BspstorePsprel;
        break;
      case 12:
        D.Kind = DescriptorKind::P8_BspstoreSprel;
        break;
      case 13:
        D.Kind = DescriptorKind::P8_RnatWhen;
        IsTime = true;
        break;
      case 14:
        D.Kind = DescriptorKind::P8_RnatPsprel;
        break;
      case 15:
        D.Kind = DescriptorKind::P8_RnatSprel;
        break;
      case 16:
        D.Kind = DescriptorKind::P8_PriunatWhenGR;
        IsTime = true;
        break;
      case 17:
        D.Kind = DescriptorKind::P8_PriunatPsprel;
        break;
      case 18:
        D.Kind = DescriptorKind::P8_PriunatSprel;
        break;
      case 19:
        D.Kind = DescriptorKind::P8_PriunatWhenMem;
        IsTime = true;
        break;
      case 20:
        // Legacy non-standard P8 r=20 fallback; standard SCRA v1 encodes
        // psp_psprel using general descriptor X1 (0xF9, 0x61, t, pspoff).
        D.Kind = DescriptorKind::P8_PspPsprel;
        break;
      default:
        return createStringError(
            formatv("reserved SCRA P8 sub-opcode {0} at offset 0x{1:X}",
                    unsigned(R), StartPos)
                .str());
      }
      if (Error E = ReadULEB(IsTime ? D.Time : D.Value))
        return std::move(E);
    } else if (B0 == 0xF1) {
      // P9: gr_gr (0xF1, 0000 grmask[3:0], 0 gr[6:0])
      if (Error E = NeedBytes(2, "P9 gr_gr"))
        return std::move(E);
      uint8_t B1 = Bytes[Pos++];
      uint8_t B2 = Bytes[Pos++];
      D.Kind = DescriptorKind::P9_GrGR;
      D.Mask = B1 & 0x0F;
      D.Reg = B2 & 0x7F;
    } else if (B0 == 0xFF) {
      // P10: abi (0xFF, abi[7:0], context[7:0])
      if (Error E = NeedBytes(2, "P10 abi"))
        return std::move(E);
      D.Kind = DescriptorKind::P10_ABI;
      D.ABI = Bytes[Pos++];
      D.Context = Bytes[Pos++];
    } else {
      return createStringError(
          formatv("reserved SCRA prologue descriptor byte 0x{0:X2} at offset "
                  "0x{1:X}",
                  unsigned(B0), StartPos)
              .str());
    }

    D.ByteSize = static_cast<uint32_t>(Pos - StartPos);
    Result.push_back(std::move(D));
  }

  return Result;
}

/// Encoder builder for Intel Itanium SCRA unwind descriptor streams.
/// Shared by IA-64 COFF and ELF target streamers.
class IA64UnwindBuilder {
public:
  void clear() { Buffer.clear(); }
  bool empty() const { return Buffer.empty(); }
  size_t size() const { return Buffer.size(); }
  ArrayRef<uint8_t> bytes() const { return Buffer; }

  /// Pad the descriptor stream with 0x00 bytes to an 8-byte boundary.
  void padTo8Bytes() {
    while (Buffer.size() % 8 != 0)
      Buffer.push_back(0x00);
  }

  /// Return the padded descriptor stream length in 8-byte qwords.
  uint32_t getLengthInQwords() const {
    return static_cast<uint32_t>((Buffer.size() + 7) / 8);
  }

  /// Pad to 8-byte boundary and return the finalized byte buffer.
  ArrayRef<uint8_t> finalize() {
    padTo8Bytes();
    return Buffer;
  }

  // --- Region headers (R1-R3) ---

  void emitPrologue(uint64_t RLen) {
    if (RLen <= 31) {
      Buffer.push_back(static_cast<uint8_t>(RLen & 0x1F));
    } else {
      Buffer.push_back(0x60);
      emitULEB128(RLen);
    }
  }

  void emitBody(uint64_t RLen) {
    if (RLen <= 31) {
      Buffer.push_back(static_cast<uint8_t>(0x20 | (RLen & 0x1F)));
    } else {
      Buffer.push_back(0x61);
      emitULEB128(RLen);
    }
  }

  void emitPrologueGR(uint8_t Mask4, uint8_t GRSave, uint64_t RLen) {
    Buffer.push_back(static_cast<uint8_t>(0x40 | ((Mask4 >> 1) & 0x07)));
    Buffer.push_back(
        static_cast<uint8_t>(((Mask4 & 0x01) << 7) | (GRSave & 0x7F)));
    emitULEB128(RLen);
  }

  // --- Prologue descriptors (P1-P10) ---

  void emitBrMem(uint8_t BRMask5) {
    Buffer.push_back(static_cast<uint8_t>(0x80 | (BRMask5 & 0x1F)));
  }

  void emitBrGR(uint8_t BRMask5, uint8_t GR) {
    Buffer.push_back(static_cast<uint8_t>(0xA0 | ((BRMask5 >> 1) & 0x0F)));
    Buffer.push_back(
        static_cast<uint8_t>(((BRMask5 & 0x01) << 7) | (GR & 0x7F)));
  }

  void emitP3(uint8_t R4, uint8_t Reg7) {
    Buffer.push_back(static_cast<uint8_t>(0xB0 | ((R4 >> 1) & 0x07)));
    Buffer.push_back(static_cast<uint8_t>(((R4 & 0x01) << 7) | (Reg7 & 0x7F)));
  }

  void emitPspGR(uint8_t GR) { emitP3(0, GR); }
  void emitRpGR(uint8_t GR) { emitP3(1, GR); }
  void emitPfsGR(uint8_t GR) { emitP3(2, GR); }
  void emitPredsGR(uint8_t GR) { emitP3(3, GR); }
  void emitUnatGR(uint8_t GR) { emitP3(4, GR); }
  void emitLcGR(uint8_t GR) { emitP3(5, GR); }
  void emitRpBR(uint8_t BR) { emitP3(6, BR); }
  void emitRnatGR(uint8_t GR) { emitP3(7, GR); }
  void emitBspGR(uint8_t GR) { emitP3(8, GR); }
  void emitBspstoreGR(uint8_t GR) { emitP3(9, GR); }
  void emitFpsrGR(uint8_t GR) { emitP3(10, GR); }
  void emitPriunatGR(uint8_t GR) { emitP3(11, GR); }

  void emitSpillMask(ArrayRef<uint8_t> IMask) {
    Buffer.push_back(0xB8);
    Buffer.append(IMask.begin(), IMask.end());
  }

  void emitFrgrMem(uint8_t GRMask4, uint32_t FRMask20) {
    Buffer.push_back(0xB9);
    Buffer.push_back(static_cast<uint8_t>(((GRMask4 & 0x0F) << 4) |
                                          ((FRMask20 >> 16) & 0x0F)));
    Buffer.push_back(static_cast<uint8_t>((FRMask20 >> 8) & 0xFF));
    Buffer.push_back(static_cast<uint8_t>(FRMask20 & 0xFF));
  }

  void emitFrMem(uint8_t FRMask4) {
    Buffer.push_back(static_cast<uint8_t>(0xC0 | (FRMask4 & 0x0F)));
  }

  void emitGrMem(uint8_t GRMask4) {
    Buffer.push_back(static_cast<uint8_t>(0xD0 | (GRMask4 & 0x0F)));
  }

  void emitMemStackF(uint64_t Time, uint64_t SizeIn16B) {
    Buffer.push_back(0xE0);
    emitULEB128(Time);
    emitULEB128(SizeIn16B);
  }

  void emitP7(uint8_t R4, uint64_t Operand) {
    Buffer.push_back(static_cast<uint8_t>(0xE0 | (R4 & 0x0F)));
    emitULEB128(Operand);
  }

  void emitMemStackV(uint64_t Time) { emitP7(1, Time); }
  void emitSpillBase(uint64_t PspOff) { emitP7(2, PspOff); }
  void emitPspSprel(uint64_t SpOff) { emitP7(3, SpOff); }
  void emitRpWhen(uint64_t Time) { emitP7(4, Time); }
  void emitRpPsprel(uint64_t PspOff) { emitP7(5, PspOff); }
  void emitPfsWhen(uint64_t Time) { emitP7(6, Time); }
  void emitPfsPsprel(uint64_t PspOff) { emitP7(7, PspOff); }
  void emitPredsWhen(uint64_t Time) { emitP7(8, Time); }
  void emitPredsPsprel(uint64_t PspOff) { emitP7(9, PspOff); }
  void emitLcWhen(uint64_t Time) { emitP7(10, Time); }
  void emitLcPsprel(uint64_t PspOff) { emitP7(11, PspOff); }
  void emitUnatWhen(uint64_t Time) { emitP7(12, Time); }
  void emitUnatPsprel(uint64_t PspOff) { emitP7(13, PspOff); }
  void emitFpsrWhen(uint64_t Time) { emitP7(14, Time); }
  void emitFpsrPsprel(uint64_t PspOff) { emitP7(15, PspOff); }

  void emitP8(uint8_t R8, uint64_t Operand) {
    Buffer.push_back(0xF0);
    Buffer.push_back(R8);
    emitULEB128(Operand);
  }

  void emitRpSprel(uint64_t SpOff) { emitP8(1, SpOff); }
  void emitPfsSprel(uint64_t SpOff) { emitP8(2, SpOff); }
  void emitPredsSprel(uint64_t SpOff) { emitP8(3, SpOff); }
  void emitLcSprel(uint64_t SpOff) { emitP8(4, SpOff); }
  void emitUnatSprel(uint64_t SpOff) { emitP8(5, SpOff); }
  void emitFpsrSprel(uint64_t SpOff) { emitP8(6, SpOff); }
  void emitBspWhen(uint64_t Time) { emitP8(7, Time); }
  void emitBspPsprel(uint64_t PspOff) { emitP8(8, PspOff); }
  void emitBspSprel(uint64_t SpOff) { emitP8(9, SpOff); }
  void emitBspstoreWhen(uint64_t Time) { emitP8(10, Time); }
  void emitBspstorePsprel(uint64_t PspOff) { emitP8(11, PspOff); }
  void emitBspstoreSprel(uint64_t SpOff) { emitP8(12, SpOff); }
  void emitRnatWhen(uint64_t Time) { emitP8(13, Time); }
  void emitRnatPsprel(uint64_t PspOff) { emitP8(14, PspOff); }
  void emitRnatSprel(uint64_t SpOff) { emitP8(15, SpOff); }
  void emitPriunatWhenGR(uint64_t Time) { emitP8(16, Time); }
  void emitPriunatPsprel(uint64_t PspOff) { emitP8(17, PspOff); }
  void emitPriunatSprel(uint64_t SpOff) { emitP8(18, SpOff); }
  void emitPriunatWhenMem(uint64_t Time) { emitP8(19, Time); }

  /// Emit standard SCRA v1 X1 spill_psprel for psp (0xF9, r=0, ab=3, reg=1 ->
  /// 0x61, t, pspoff) per SCRA Appendix B Table B-14.
  void emitPspPsprel(uint64_t Time, uint64_t PspOff) {
    emitX1(/*IsSprel=*/false, /*AB=*/3, /*Reg=*/1, Time, PspOff);
  }

  void emitGrGR(uint8_t GRMask4, uint8_t GR) {
    Buffer.push_back(0xF1);
    Buffer.push_back(GRMask4 & 0x0F);
    Buffer.push_back(GR & 0x7F);
  }

  void emitABI(uint8_t ABI, uint8_t Context) {
    Buffer.push_back(0xFF);
    Buffer.push_back(ABI);
    Buffer.push_back(Context);
  }

  // --- Body descriptors (B1-B4) ---

  void emitLabelState(uint64_t Label) {
    if (Label <= 31) {
      Buffer.push_back(static_cast<uint8_t>(0x80 | (Label & 0x1F)));
    } else {
      Buffer.push_back(0xF0);
      emitULEB128(Label);
    }
  }

  void emitCopyState(uint64_t Label) {
    if (Label <= 31) {
      Buffer.push_back(static_cast<uint8_t>(0xA0 | (Label & 0x1F)));
    } else {
      Buffer.push_back(0xF8);
      emitULEB128(Label);
    }
  }

  void emitEpilogue(uint64_t Time, uint64_t ECount = 0) {
    if (ECount <= 31) {
      Buffer.push_back(static_cast<uint8_t>(0xC0 | (ECount & 0x1F)));
      emitULEB128(Time);
    } else {
      Buffer.push_back(0xE0);
      emitULEB128(Time);
      emitULEB128(ECount);
    }
  }

  // --- General spill/restore descriptors (X1-X4) ---

  void emitX1(bool IsSprel, uint8_t AB, uint8_t Reg, uint64_t Time,
              uint64_t Offset) {
    Buffer.push_back(0xF9);
    Buffer.push_back(static_cast<uint8_t>((IsSprel ? 0x80 : 0x00) |
                                          ((AB & 0x03) << 5) | (Reg & 0x1F)));
    emitULEB128(Time);
    emitULEB128(Offset);
  }

  void emitX2(uint8_t XY, uint8_t AB, uint8_t Reg, uint8_t TReg,
              uint64_t Time) {
    Buffer.push_back(0xFA);
    Buffer.push_back(static_cast<uint8_t>((((XY >> 1) & 0x01) << 7) |
                                          ((AB & 0x03) << 5) | (Reg & 0x1F)));
    Buffer.push_back(
        static_cast<uint8_t>(((XY & 0x01) << 7) | (TReg & 0x7F)));
    emitULEB128(Time);
  }

  void emitX3(bool IsSprel, uint8_t QP, uint8_t AB, uint8_t Reg, uint64_t Time,
              uint64_t Offset) {
    Buffer.push_back(0xFB);
    Buffer.push_back(
        static_cast<uint8_t>((IsSprel ? 0x80 : 0x00) | (QP & 0x3F)));
    Buffer.push_back(static_cast<uint8_t>(((AB & 0x03) << 5) | (Reg & 0x1F)));
    emitULEB128(Time);
    emitULEB128(Offset);
  }

  void emitX4(uint8_t QP, uint8_t XY, uint8_t AB, uint8_t Reg, uint8_t TReg,
              uint64_t Time) {
    Buffer.push_back(0xFC);
    Buffer.push_back(QP & 0x3F);
    Buffer.push_back(static_cast<uint8_t>((((XY >> 1) & 0x01) << 7) |
                                          ((AB & 0x03) << 5) | (Reg & 0x1F)));
    Buffer.push_back(
        static_cast<uint8_t>(((XY & 0x01) << 7) | (TReg & 0x7F)));
    emitULEB128(Time);
  }

private:
  void emitULEB128(uint64_t Value) {
    uint8_t Tmp[10];
    unsigned Len = encodeULEB128(Value, Tmp);
    Buffer.append(Tmp, Tmp + Len);
  }

  SmallVector<uint8_t, 64> Buffer;
};

} // namespace llvm::IA64Unwind

#endif // LLVM_SUPPORT_IA64UNWIND_H
