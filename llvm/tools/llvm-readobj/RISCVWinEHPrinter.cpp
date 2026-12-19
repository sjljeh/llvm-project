//===-- RISCVWinEHPrinter.cpp - Windows on RISC-V64 EH Printer ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "RISCVWinEHPrinter.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/Win64EH.h"

using namespace llvm;
using namespace llvm::object;
using namespace llvm::support;

static std::string formatSymbol(StringRef Name, uint64_t Address,
                                uint64_t Offset = 0) {
  std::string Buffer;
  raw_string_ostream OS(Buffer);
  if (!Name.empty())
    OS << Name << " ";
  if (Offset)
    OS << format("+0x%" PRIX64 " (0x%" PRIX64 ")", Offset, Address);
  else if (!Name.empty())
    OS << format("(0x%" PRIX64 ")", Address);
  else
    OS << format("0x%" PRIX64, Address);
  return Buffer;
}

static bool resolveRelocSymbol(const COFFObjectFile &COFF,
                               const SectionRef &Section, uint64_t Offset,
                               SymbolRef &OutSym, StringRef &OutName,
                               SectionRef &OutSec, uint64_t &OutSymOff) {
  for (const RelocationRef &Rel : Section.relocations()) {
    if (Rel.getOffset() != Offset)
      continue;
    symbol_iterator SymIt = Rel.getSymbol();
    if (SymIt == COFF.symbol_end())
      return false;
    OutSym = *SymIt;
    if (Expected<StringRef> NameOrErr = OutSym.getName())
      OutName = *NameOrErr;
    else {
      consumeError(NameOrErr.takeError());
      OutName = "";
    }
    if (Expected<uint64_t> AddrOrErr = OutSym.getValue())
      OutSymOff = *AddrOrErr;
    else {
      consumeError(AddrOrErr.takeError());
      OutSymOff = 0;
    }
    if (Expected<section_iterator> SecOrErr = OutSym.getSection()) {
      if (*SecOrErr != COFF.section_end())
        OutSec = **SecOrErr;
    } else {
      consumeError(SecOrErr.takeError());
    }
    return true;
  }
  return false;
}

static std::optional<SectionRef>
findSectionByRVA(const COFFObjectFile &COFF, uint64_t RVA, uint64_t &OutOff) {
  for (const SectionRef &Sec : COFF.sections()) {
    const coff_section *CS = COFF.getCOFFSection(Sec);
    if (!CS)
      continue;
    uint64_t VA = CS->VirtualAddress;
    uint64_t Size = std::max<uint64_t>(CS->VirtualSize, CS->SizeOfRawData);
    if (RVA >= VA && RVA < VA + Size) {
      OutOff = RVA - VA;
      return Sec;
    }
  }
  return std::nullopt;
}

static StringRef getCRName(uint32_t CR) {
  switch (CR) {
  case Win64EH::RISCV64::CR_Leaf:
    return "Leaf";
  case Win64EH::RISCV64::CR_SaveRA:
    return "SaveRA";
  case Win64EH::RISCV64::CR_ChainedZicfiss:
    return "ChainedZicfiss";
  case Win64EH::RISCV64::CR_Chained:
    return "Chained";
  default:
    return "Unknown";
  }
}

namespace llvm {
namespace RISCV {
namespace WinEH {

void Decoder::populatePESymbolMap(const COFFObjectFile &COFF) {
  PERvaToName.clear();
  PEIatRvaToName.clear();
  if (!COFF.getPE32PlusHeader())
    return;

  for (const SymbolRef &Sym : COFF.symbols()) {
    Expected<section_iterator> SecOrErr = Sym.getSection();
    if (!SecOrErr) {
      consumeError(SecOrErr.takeError());
      continue;
    }
    if (*SecOrErr == COFF.section_end())
      continue;
    const coff_section *CS = COFF.getCOFFSection(**SecOrErr);
    if (!CS)
      continue;
    Expected<StringRef> NameOrErr = Sym.getName();
    if (!NameOrErr) {
      consumeError(NameOrErr.takeError());
      continue;
    }
    Expected<uint64_t> ValOrErr = Sym.getValue();
    if (!ValOrErr) {
      consumeError(ValOrErr.takeError());
      continue;
    }
    if (NameOrErr->empty() || NameOrErr->starts_with("."))
      continue;
    PERvaToName.try_emplace(CS->VirtualAddress + *ValOrErr, NameOrErr->str());
  }

  for (const ExportDirectoryEntryRef &Exp : COFF.export_directories()) {
    StringRef Name;
    uint32_t RVA = 0;
    if (Error E = Exp.getSymbolName(Name)) {
      consumeError(std::move(E));
      continue;
    }
    if (Error E = Exp.getExportRVA(RVA)) {
      consumeError(std::move(E));
      continue;
    }
    if (!Name.empty())
      PERvaToName.try_emplace(RVA, Name.str());
  }

  for (const ImportDirectoryEntryRef &Imp : COFF.import_directories()) {
    uint32_t ILTAddr = 0, IATAddr = 0;
    if (Error E = Imp.getImportLookupTableRVA(ILTAddr)) {
      consumeError(std::move(E));
      continue;
    }
    if (Error E = Imp.getImportAddressTableRVA(IATAddr)) {
      consumeError(std::move(E));
      continue;
    }
    if (!IATAddr)
      continue;
    auto Range = ILTAddr ? Imp.lookup_table_symbols() : Imp.imported_symbols();
    uint64_t SlotIdx = 0;
    for (const ImportedSymbolRef &S : Range) {
      StringRef Name;
      if (Error E = S.getSymbolName(Name)) {
        consumeError(std::move(E));
      } else if (!Name.empty()) {
        PEIatRvaToName.try_emplace(IATAddr + SlotIdx * 8, Name.str());
      }
      ++SlotIdx;
    }
  }
}

StringRef Decoder::lookupPEName(uint64_t RVA) const {
  if (auto It = PERvaToName.find(RVA); It != PERvaToName.end())
    return It->second;
  return "";
}

std::string Decoder::resolvePEHandlerName(const COFFObjectFile &COFF,
                                          uint64_t HandlerRVA) const {
  if (StringRef Direct = lookupPEName(HandlerRVA); !Direct.empty())
    return Direct.str();

  // Check for a RISC-V64 PE import thunk:
  //   auipc t3, hi20     (rd=x28, opcode=0x17 -> bits[11:0] == 0xE17)
  //   ld    t3, lo12(t3) (rs1=x28, f3=3, rd=x28, opcode=0x03 -> bits[19:0] == 0xE3E03)
  uint64_t ThunkOff = 0;
  auto FoundSec = findSectionByRVA(COFF, HandlerRVA, ThunkOff);
  if (!FoundSec)
    return "";
  ArrayRef<uint8_t> SecBytes;
  if (Error E = COFF.getSectionContents(COFF.getCOFFSection(*FoundSec),
                                        SecBytes)) {
    consumeError(std::move(E));
    return "";
  }
  if (ThunkOff + 8 > SecBytes.size())
    return "";
  uint32_t W0 = endian::read32le(SecBytes.data() + ThunkOff);
  uint32_t W1 = endian::read32le(SecBytes.data() + ThunkOff + 4);
  if ((W0 & 0xFFFu) == 0xE17u && (W1 & 0xFFFFFu) == 0xE3E03u) {
    int64_t Hi20 = SignExtend64<32>(W0 & 0xFFFFF000u);
    int64_t Lo12 = SignExtend64<12>((W1 >> 20) & 0xFFFu);
    uint64_t IatRva = static_cast<uint64_t>(
        static_cast<int64_t>(HandlerRVA) + Hi20 + Lo12);
    if (auto It = PEIatRvaToName.find(IatRva); It != PEIatRvaToName.end())
      return It->second;
  }
  return "";
}

bool Decoder::decodeOpcodes(ArrayRef<uint8_t> Opcodes, unsigned StartIdx,
                            bool IsPrologue, bool &SawEndChain) {
  using namespace Win64EH::RISCV64;
  unsigned Idx = StartIdx;
  const unsigned Len = Opcodes.size();
  while (Idx < Len) {
    uint8_t Op = Opcodes[Idx];
    if (Op <= 0x1F) {
      uint32_t Size = ((Op & 0x1F) + 1) * 16;
      SW.startLine() << format("0x%02x                ; ALLOC_S_C %u (%s sp, %s%u)\n",
                               Op, Size, "c.addi16sp",
                               IsPrologue ? "-" : "", Size);
      Idx += 1;
    } else if (Op <= 0x3F) {
      uint32_t Size = ((Op & 0x1F) + 1) * 16;
      SW.startLine() << format("0x%02x                ; ALLOC_S %u (addi sp, sp, %s%u)\n",
                               Op, Size, IsPrologue ? "-" : "", Size);
      Idx += 1;
    } else if (Op >= 0x40 && Op <= 0x4C) {
      if (Idx + 2 > Len) {
        SW.startLine() << format("0x%02x                ; truncated SAVE_REG_C\n", Op);
        return false;
      }
      unsigned Reg = Op & 0x0F;
      uint32_t Off = Opcodes[Idx + 1] * 8u;
      SW.startLine() << format("0x%02x%02x              ; SAVE_REG_C %s, %u (%s %s, %u(sp))\n",
                               Op, Opcodes[Idx + 1],
                               getIntRegName(Reg).data(), Off,
                               IsPrologue ? "c.sdsp" : "c.ldsp",
                               getIntRegName(Reg).data(), Off);
      Idx += 2;
    } else if (Op >= 0x50 && Op <= 0x5C) {
      if (Idx + 2 > Len) {
        SW.startLine() << format("0x%02x                ; truncated SAVE_REG\n", Op);
        return false;
      }
      unsigned Reg = Op & 0x0F;
      uint32_t Off = Opcodes[Idx + 1] * 8u;
      SW.startLine() << format("0x%02x%02x              ; SAVE_REG %s, %u (%s %s, %u(sp))\n",
                               Op, Opcodes[Idx + 1],
                               getIntRegName(Reg).data(), Off,
                               IsPrologue ? "sd" : "ld",
                               getIntRegName(Reg).data(), Off);
      Idx += 2;
    } else if (Op >= 0x60 && Op <= 0x6B) {
      if (Idx + 2 > Len) {
        SW.startLine() << format("0x%02x                ; truncated SAVE_FREG_C\n", Op);
        return false;
      }
      unsigned Reg = Op & 0x0F;
      uint32_t Off = Opcodes[Idx + 1] * 8u;
      SW.startLine() << format("0x%02x%02x              ; SAVE_FREG_C %s, %u (%s %s, %u(sp))\n",
                               Op, Opcodes[Idx + 1],
                               getFPRegName(Reg).data(), Off,
                               IsPrologue ? "c.fsdsp" : "c.fldsp",
                               getFPRegName(Reg).data(), Off);
      Idx += 2;
    } else if (Op >= 0x70 && Op <= 0x7B) {
      if (Idx + 2 > Len) {
        SW.startLine() << format("0x%02x                ; truncated SAVE_FREG\n", Op);
        return false;
      }
      unsigned Reg = Op & 0x0F;
      uint32_t Off = Opcodes[Idx + 1] * 8u;
      SW.startLine() << format("0x%02x%02x              ; SAVE_FREG %s, %u (%s %s, %u(sp))\n",
                               Op, Opcodes[Idx + 1],
                               getFPRegName(Reg).data(), Off,
                               IsPrologue ? "fsd" : "fld",
                               getFPRegName(Reg).data(), Off);
      Idx += 2;
    } else if (Op >= 0x80 && Op <= 0x8F) {
      if (Idx + 2 > Len) {
        SW.startLine() << format("0x%02x                ; truncated ALLOC_M\n", Op);
        return false;
      }
      bool Wide = (Op & 0x08) != 0;
      uint32_t Size = (((Op & 0x07) << 8) | Opcodes[Idx + 1]) * 16u;
      SW.startLine() << format("0x%02x%02x              ; ALLOC_M %u (w=%u)\n",
                               Op, Opcodes[Idx + 1], Size, Wide ? 1u : 0u);
      Idx += 2;
    } else if (Op >= 0x90 && Op <= 0x9F) {
      if (Idx + 2 > Len) {
        SW.startLine() << format("0x%02x                ; truncated ADD_FP\n", Op);
        return false;
      }
      bool Wide = (Op & 0x08) != 0;
      uint32_t Off = (((Op & 0x07) << 8) | Opcodes[Idx + 1]) * 8u;
      SW.startLine() << format("0x%02x%02x              ; ADD_FP %u (w=%u)\n",
                               Op, Opcodes[Idx + 1], Off, Wide ? 1u : 0u);
      Idx += 2;
    } else if (Op == OP_SET_FP_C) {
      SW.startLine() << format("0x%02x                ; SET_FP_C (%s)\n", Op,
                               IsPrologue ? "c.mv fp, sp" : "c.mv sp, fp");
      Idx += 1;
    } else if (Op == OP_SET_FP) {
      SW.startLine() << format("0x%02x                ; SET_FP (%s)\n", Op,
                               IsPrologue ? "addi fp, sp, 0"
                                          : "addi sp, fp, 0");
      Idx += 1;
    } else if (Op == OP_SAVE_NEXT_C) {
      SW.startLine() << format("0x%02x                ; SAVE_NEXT_C\n", Op);
      Idx += 1;
    } else if (Op == OP_SAVE_NEXT) {
      SW.startLine() << format("0x%02x                ; SAVE_NEXT\n", Op);
      Idx += 1;
    } else if (Op == OP_SAVE_REG_FAR) {
      if (Idx + 4 > Len) {
        SW.startLine() << format("0x%02x                ; truncated SAVE_REG_FAR\n", Op);
        return false;
      }
      uint8_t B1 = Opcodes[Idx + 1];
      bool Wide = (B1 & 0x80) != 0;
      bool IsFP = (B1 & 0x40) != 0;
      unsigned Reg = B1 & 0x1F;
      uint32_t Off =
          (static_cast<uint32_t>(Opcodes[Idx + 2]) |
           (static_cast<uint32_t>(Opcodes[Idx + 3]) << 8)) *
          8u;
      StringRef RegName = IsFP ? getFPRegName(Reg) : getIntRegName(Reg);
      SW.startLine() << format("0x%02x%02x%02x%02x          ; SAVE_REG_FAR %s, %u (w=%u)\n",
                               Op, B1, Opcodes[Idx + 2], Opcodes[Idx + 3],
                               RegName.data(), Off, Wide ? 1u : 0u);
      Idx += 4;
    } else if (Op == OP_ALLOC_L) {
      if (Idx + 4 > Len) {
        SW.startLine() << format("0x%02x                ; truncated ALLOC_L\n", Op);
        return false;
      }
      uint32_t Size24 = static_cast<uint32_t>(Opcodes[Idx + 1]) |
                        (static_cast<uint32_t>(Opcodes[Idx + 2]) << 8) |
                        (static_cast<uint32_t>(Opcodes[Idx + 3]) << 16);
      SW.startLine() << format("0x%02x%02x%02x%02x          ; ALLOC_L %u\n", Op,
                               Opcodes[Idx + 1], Opcodes[Idx + 2],
                               Opcodes[Idx + 3], Size24 * 16u);
      Idx += 4;
    } else if (Op == OP_ALLOC_CHKSTK) {
      if (Idx + 4 > Len) {
        SW.startLine() << format("0x%02x                ; truncated ALLOC_CHKSTK\n", Op);
        return false;
      }
      uint32_t Size24 = static_cast<uint32_t>(Opcodes[Idx + 1]) |
                        (static_cast<uint32_t>(Opcodes[Idx + 2]) << 8) |
                        (static_cast<uint32_t>(Opcodes[Idx + 3]) << 16);
      SW.startLine() << format("0x%02x%02x%02x%02x          ; ALLOC_CHKSTK %u\n",
                               Op, Opcodes[Idx + 1], Opcodes[Idx + 2],
                               Opcodes[Idx + 3], Size24 * 16u);
      Idx += 4;
    } else if (Op == 0xA7) {
      SW.startLine() << "0xa7                ; RESERVED (0xA7)\n";
      Idx += 1;
    } else if (Op == OP_SSPUSH_RA) {
      SW.startLine() << format("0x%02x                ; SSPUSH_RA (%s)\n", Op,
                               IsPrologue ? "sspush ra" : "sspopchk ra");
      Idx += 1;
    } else if (Op == OP_SSPUSH_RA_C) {
      SW.startLine() << format("0x%02x                ; SSPUSH_RA_C (%s)\n",
                               Op, IsPrologue ? "c.sspush ra" : "c.sspopchk t0");
      Idx += 1;
    } else if (Op == OP_LPAD) {
      SW.startLine() << format("0x%02x                ; LPAD\n", Op);
      Idx += 1;
    } else if (Op == OP_ALLOC_V) {
      if (Idx + 2 > Len) {
        SW.startLine() << format("0x%02x                ; truncated ALLOC_V\n", Op);
        return false;
      }
      SW.startLine() << format("0x%02x%02x              ; ALLOC_V %u * vlenb\n",
                               Op, Opcodes[Idx + 1], Opcodes[Idx + 1]);
      Idx += 2;
    } else if (Op == OP_SAVE_VREG) {
      if (Idx + 3 > Len) {
        SW.startLine() << format("0x%02x                ; truncated SAVE_VREG\n", Op);
        return false;
      }
      uint8_t B1 = Opcodes[Idx + 1];
      unsigned LMUL = 1u << ((B1 >> 6) & 0x03);
      unsigned VReg = B1 & 0x1F;
      unsigned Off = Opcodes[Idx + 2];
      SW.startLine() << format("0x%02x%02x%02x            ; SAVE_VREG v%u (LMUL=%u), %u * vlenb\n",
                               Op, B1, Off, VReg, LMUL, Off);
      Idx += 3;
    } else if (Op == OP_TRAP_FRAME) {
      SW.startLine() << format("0x%02x                ; TRAP_FRAME\n", Op);
      Idx += 1;
    } else if (Op == OP_MACHINE_FRAME) {
      SW.startLine() << format("0x%02x                ; MACHINE_FRAME\n", Op);
      Idx += 1;
    } else if (Op == OP_CONTEXT) {
      SW.startLine() << format("0x%02x                ; CONTEXT\n", Op);
      Idx += 1;
    } else if (Op == OP_NOP_C) {
      SW.startLine() << format("0x%02x                ; NOP_C\n", Op);
      Idx += 1;
    } else if (Op == OP_NOP) {
      SW.startLine() << format("0x%02x                ; NOP\n", Op);
      Idx += 1;
    } else if (Op == OP_END) {
      SW.startLine() << format("0x%02x                ; END\n", Op);
      Idx += 1;
      break;
    } else if (Op == OP_END_CHAIN) {
      SW.startLine() << format("0x%02x                ; END_CHAIN\n", Op);
      SawEndChain = true;
      Idx += 1;
      break;
    } else if (Op == OP_CLEAR_UNWOUND_TO_CALL) {
      SW.startLine() << format("0x%02x                ; CLEAR_UNWOUND_TO_CALL\n",
                               Op);
      Idx += 1;
    } else if (Op == OP_END_RET_C) {
      SW.startLine() << format("0x%02x                ; END_RET_C\n", Op);
      Idx += 1;
      break;
    } else if (Op == OP_END_RET) {
      SW.startLine() << format("0x%02x                ; END_RET\n", Op);
      Idx += 1;
      break;
    } else {
      SW.startLine() << format("0x%02x                ; Unknown opcode\n", Op);
      Idx += 1;
    }
  }
  return true;
}

bool Decoder::dumpXDataRecord(const COFFObjectFile &COFF,
                              const SectionRef &Section, uint64_t Offset) {
  ArrayRef<uint8_t> Contents;
  if (Error E = COFF.getSectionContents(COFF.getCOFFSection(Section), Contents)) {
    consumeError(std::move(E));
    return false;
  }
  if (Offset + 4 > Contents.size())
    return false;

  auto ReadU32 = [&](uint64_t Off) -> uint32_t {
    return endian::read32le(Contents.data() + Off);
  };

  uint32_t Header = ReadU32(Offset);
  uint32_t FuncLenHalf = Header & 0x3FFFF;
  uint32_t Vers = (Header >> 18) & 0x3;
  bool HasX = ((Header >> 20) & 0x1) != 0;
  bool IsE = ((Header >> 21) & 0x1) != 0;
  uint32_t EpilogCount = (Header >> 22) & 0x1F;
  uint32_t CodeWords = (Header >> 27) & 0x1F;

  uint64_t Cursor = Offset + 4;
  if (!IsE && EpilogCount == 0 && CodeWords == 0) {
    if (Cursor + 4 > Contents.size())
      return false;
    uint32_t ExtHeader = ReadU32(Cursor);
    Cursor += 4;
    EpilogCount = ExtHeader & 0xFFFF;
    CodeWords = (ExtHeader >> 16) & 0xFF;
  }

  uint64_t ScopeBytes = IsE ? 0 : static_cast<uint64_t>(EpilogCount) * 4;
  uint64_t CodeBytes = static_cast<uint64_t>(CodeWords) * 4;
  if (Cursor + ScopeBytes + CodeBytes > Contents.size())
    return false;

  DictScope XRS(SW, "ExceptionData");
  SW.printNumber("FunctionLength", FuncLenHalf * 2);
  SW.printNumber("Version", Vers);
  SW.printBoolean("ExceptionData", HasX);
  SW.printBoolean("EpiloguePacked", IsE);
  SW.printNumber(IsE ? "EpilogueStartIndex" : "EpilogueScopes", EpilogCount);
  SW.printNumber("ByteCodeLength", CodeBytes);

  uint64_t ScopeStart = Cursor;
  uint64_t CodeStart = ScopeStart + ScopeBytes;
  ArrayRef<uint8_t> CodeSlice = Contents.slice(CodeStart, CodeBytes);

  bool SawEndChain = false;
  {
    ListScope PS(SW, "Prologue");
    decodeOpcodes(CodeSlice, 0, /*IsPrologue=*/true, SawEndChain);
  }

  if (IsE) {
    ListScope ES(SW, "Epilogue");
    bool UnusedChain = false;
    decodeOpcodes(CodeSlice, EpilogCount, /*IsPrologue=*/false, UnusedChain);
  } else if (EpilogCount > 0) {
    ListScope ESS(SW, "EpilogueScopes");
    for (uint32_t I = 0; I < EpilogCount; ++I) {
      uint32_t ScopeWord = ReadU32(ScopeStart + I * 4);
      uint32_t StartOffBytes = (ScopeWord & 0x3FFFF) * 2;
      uint32_t StartIdx = (ScopeWord >> 22) & 0x3FF;
      DictScope ES(SW, "EpilogueScope");
      SW.printNumber("StartOffset", StartOffBytes);
      SW.printNumber("EpilogueStartIndex", StartIdx);
      ListScope Opcodes(SW, "Opcodes");
      bool UnusedChain = false;
      decodeOpcodes(CodeSlice, StartIdx, /*IsPrologue=*/false, UnusedChain);
    }
  }

  uint64_t TailOff = CodeStart + CodeBytes;
  if (HasX && TailOff + 4 <= Contents.size()) {
    uint32_t HandlerRVA = ReadU32(TailOff);
    SymbolRef HSym;
    StringRef HName;
    std::string PEHandlerName;
    SectionRef HSec;
    uint64_t HOff = 0;
    bool HasHSym =
        resolveRelocSymbol(COFF, Section, TailOff, HSym, HName, HSec, HOff);
    if (!HasHSym && COFF.getPE32PlusHeader()) {
      PEHandlerName = resolvePEHandlerName(COFF, HandlerRVA);
      if (!PEHandlerName.empty())
        HName = PEHandlerName;
    }

    DictScope EHS(SW, "ExceptionHandler");
    if (HasHSym)
      SW.printString("Routine", formatSymbol(HName, HOff + HandlerRVA));
    else if (!HName.empty())
      SW.printString("Routine", formatSymbol(HName, HandlerRVA));
    else
      SW.printHex("Routine", HandlerRVA);

    auto PrintGSHandlerData = [&](uint64_t GSOff) {
      if (GSOff + 4 > Contents.size())
        return;
      uint32_t GSData = ReadU32(GSOff);
      SW.printHex("GSHandlerData", GSData);
      if ((GSData & 0x4u) && GSOff + 12 <= Contents.size()) {
        SW.printHex("GSAlignedBaseOffset", ReadU32(GSOff + 4));
        SW.printNumber("GSStackAlignment", ReadU32(GSOff + 8));
      }
    };

    uint64_t DataOff = TailOff + 4;
    if ((HName == "__C_specific_handler" ||
         HName == "__GSHandlerCheck_SEH") &&
        DataOff + 4 <= Contents.size()) {
      uint32_t Count = ReadU32(DataOff);
      DictScope ST(SW, "ScopeTable");
      SW.printNumber("Count", Count);
      ListScope Entries(SW, "Entries");
      uint64_t EntryOff = DataOff + 4;
      for (uint32_t I = 0; I < Count && EntryOff + 16 <= Contents.size(); ++I) {
        DictScope E(SW, "ScopeRecord");
        auto PrintRelOrHex = [&](StringRef Label, uint64_t FieldOff) {
          uint32_t Val = ReadU32(FieldOff);
          SymbolRef S;
          StringRef N;
          SectionRef Sec;
          uint64_t SO = 0;
          if (resolveRelocSymbol(COFF, Section, FieldOff, S, N, Sec, SO))
            SW.printString(Label, formatSymbol(N, SO + Val, Val));
          else if (StringRef PEN = lookupPEName(Val); !PEN.empty())
            SW.printString(Label, formatSymbol(PEN, Val));
          else
            SW.printHex(Label, Val);
        };
        PrintRelOrHex("BeginAddress", EntryOff);
        PrintRelOrHex("EndAddress", EntryOff + 4);
        PrintRelOrHex("HandlerAddress", EntryOff + 8);
        PrintRelOrHex("JumpTarget", EntryOff + 12);
        EntryOff += 16;
      }
      if (HName == "__GSHandlerCheck_SEH")
        PrintGSHandlerData(EntryOff);
    } else if ((HName == "__CxxFrameHandler4" ||
                HName == "__GSHandlerCheck_EH4" ||
                HName == "__CxxFrameHandler3" ||
                HName == "__GSHandlerCheck_EH") &&
               DataOff + 4 <= Contents.size()) {
      uint32_t Param = ReadU32(DataOff);
      SymbolRef PSym;
      StringRef PName;
      SectionRef PSec;
      uint64_t POff = 0;
      if (resolveRelocSymbol(COFF, Section, DataOff, PSym, PName, PSec, POff))
        SW.printString("FuncInfo", formatSymbol(PName, POff + Param, Param));
      else if (StringRef PEN = lookupPEName(Param); !PEN.empty())
        SW.printString("FuncInfo", formatSymbol(PEN, Param));
      else
        SW.printHex("FuncInfo", Param);
      if (HName == "__GSHandlerCheck_EH4" || HName == "__GSHandlerCheck_EH")
        PrintGSHandlerData(DataOff + 4);
    } else if (HName == "__GSHandlerCheck" && DataOff + 4 <= Contents.size()) {
      PrintGSHandlerData(DataOff);
    } else if (DataOff + 4 <= Contents.size()) {
      SW.printHex("Parameter", ReadU32(DataOff));
    }
  } else if (!HasX && SawEndChain && TailOff + 4 <= Contents.size()) {
    uint32_t ParentRVA = ReadU32(TailOff);
    SymbolRef PSym;
    StringRef PName;
    SectionRef PSec;
    uint64_t POff = 0;
    if (resolveRelocSymbol(COFF, Section, TailOff, PSym, PName, PSec, POff))
      SW.printString("ChainedParent",
                     formatSymbol(PName, POff + ParentRVA, ParentRVA));
    else
      SW.printHex("ChainedParent", ParentRVA);
  }

  return true;
}

bool Decoder::dumpPackedEntry(const COFFObjectFile &COFF,
                              const SectionRef &Section, uint64_t Offset,
                              uint32_t BeginRVA, uint32_t UnwindData) {
  SymbolRef FnSym;
  StringRef FnName;
  SectionRef FnSec;
  uint64_t FnOff = 0;
  bool HasFnSym =
      resolveRelocSymbol(COFF, Section, Offset, FnSym, FnName, FnSec, FnOff);

  uint32_t Flag = UnwindData & 0x3;
  uint32_t FuncLenHalf = (UnwindData >> 2) & 0xFFF;
  uint32_t RegI = (UnwindData >> 14) & 0xF;
  uint32_t RegF = (UnwindData >> 18) & 0xF;
  bool H = ((UnwindData >> 22) & 0x1) != 0;
  uint32_t CR = (UnwindData >> 23) & 0x3;
  uint32_t FrameSizeUnits = (UnwindData >> 25) & 0x7F;

  SW.printString("Function",
                 HasFnSym ? formatSymbol(FnName, FnOff + BeginRVA, BeginRVA)
                          : formatSymbol(lookupPEName(BeginRVA), BeginRVA));
  SW.printHex("UnwindData", UnwindData);
  SW.printNumber("Flag", Flag);
  SW.printBoolean("Fragment", Flag == Win64EH::RISCV64::PF_PackedFragment);
  SW.printNumber("FunctionLength", FuncLenHalf * 2);
  SW.printNumber("RegI", RegI);
  SW.printNumber("RegF", RegF);
  SW.printBoolean("HomedParameters", H);
  SW.printString("CR", (Twine(CR) + " (" + getCRName(CR) + ")").str());
  SW.printNumber("FrameSize", FrameSizeUnits * 16);
  return true;
}

bool Decoder::dumpUnpackedEntry(const COFFObjectFile &COFF,
                                const SectionRef &Section, uint64_t Offset,
                                uint32_t BeginRVA, uint32_t UnwindData) {
  SymbolRef FnSym;
  StringRef FnName;
  SectionRef FnSec;
  uint64_t FnOff = 0;
  bool HasFnSym =
      resolveRelocSymbol(COFF, Section, Offset, FnSym, FnName, FnSec, FnOff);

  SymbolRef XSym;
  StringRef XName;
  SectionRef XSec;
  uint64_t XSymOff = 0;
  bool HasXSym =
      resolveRelocSymbol(COFF, Section, Offset + 4, XSym, XName, XSec, XSymOff);

  SW.printString("Function",
                 HasFnSym ? formatSymbol(FnName, FnOff + BeginRVA, BeginRVA)
                          : formatSymbol(lookupPEName(BeginRVA), BeginRVA));

  if (HasXSym) {
    uint64_t XOff = XSymOff + UnwindData;
    SW.printString("ExceptionRecord", formatSymbol(XName, XOff, UnwindData));
    return dumpXDataRecord(COFF, XSec, XOff);
  }

  SW.printString("ExceptionRecord", formatSymbol("", UnwindData));
  uint64_t XOff = 0;
  if (auto FoundSec = findSectionByRVA(COFF, UnwindData, XOff))
    return dumpXDataRecord(COFF, *FoundSec, XOff);
  return false;
}

Error Decoder::dumpProcedureDataRange(const COFFObjectFile &COFF,
                                      const SectionRef &Section,
                                      uint64_t BeginOffset, uint64_t ByteSize) {
  ArrayRef<uint8_t> Contents;
  if (Error E = COFF.getSectionContents(COFF.getCOFFSection(Section), Contents))
    return E;

  uint64_t EndOffset = std::min<uint64_t>(Contents.size(), BeginOffset + ByteSize);
  ListScope LS(SW, "ExceptionTable");
  for (uint64_t Off = BeginOffset; Off + 8 <= EndOffset; Off += 8) {
    uint32_t BeginRVA = endian::read32le(Contents.data() + Off);
    uint32_t UnwindData = endian::read32le(Contents.data() + Off + 4);
    uint32_t Flag = UnwindData & 0x3;

    DictScope RF(SW, "RuntimeFunction");
    if (Flag == Win64EH::RISCV64::PF_Unpacked) {
      dumpUnpackedEntry(COFF, Section, Off, BeginRVA, UnwindData);
    } else if (Flag == Win64EH::RISCV64::PF_Packed ||
               Flag == Win64EH::RISCV64::PF_PackedFragment) {
      dumpPackedEntry(COFF, Section, Off, BeginRVA, UnwindData);
    } else {
      SW.printHex("BeginRVA", BeginRVA);
      SW.printHex("UnwindData", UnwindData);
      SW.printNumber("ReservedFlag", Flag);
    }
  }
  return Error::success();
}

Error Decoder::dumpProcedureData(const COFFObjectFile &COFF,
                                 const SectionRef &Section) {
  ArrayRef<uint8_t> Contents;
  if (Error E = COFF.getSectionContents(COFF.getCOFFSection(Section), Contents))
    return E;
  return dumpProcedureDataRange(COFF, Section, 0, Contents.size());
}

Error Decoder::dumpProcedureData(const COFFObjectFile &COFF) {
  populatePESymbolMap(COFF);

  if (COFF.getPE32PlusHeader()) {
    const data_directory *DD = COFF.getDataDirectory(COFF::EXCEPTION_TABLE);
    if (DD && DD->RelativeVirtualAddress && DD->Size) {
      uint64_t BeginOff = 0;
      if (auto FoundSec =
              findSectionByRVA(COFF, DD->RelativeVirtualAddress, BeginOff))
        return dumpProcedureDataRange(COFF, *FoundSec, BeginOff, DD->Size);
      return Error::success();
    }
  }

  for (const SectionRef &Section : COFF.sections()) {
    Expected<StringRef> NameOrErr = Section.getName();
    if (!NameOrErr)
      return NameOrErr.takeError();
    if (NameOrErr->starts_with(".pdata")) {
      if (Error E = dumpProcedureData(COFF, Section))
        return E;
    }
  }
  return Error::success();
}

} // namespace WinEH
} // namespace RISCV
} // namespace llvm
