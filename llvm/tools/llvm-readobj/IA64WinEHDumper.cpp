//===- IA64WinEHDumper.cpp - IA-64 Windows EH unwind printer ---*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "IA64WinEHDumper.h"
#include "llvm-readobj.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/IA64Unwind.h"
#include <limits>
#include <optional>
#include <string>

using namespace llvm;
using namespace llvm::object;
using namespace llvm::IA64Unwind;

namespace llvm::IA64WinEH {
namespace {

struct LocatedData {
  ArrayRef<uint8_t> Bytes;
  const coff_section *Section = nullptr;
  uint64_t SectionOffset = 0;
};

static bool isImage(const COFFObjectFile &Obj) {
  return Obj.getPE32Header() || Obj.getPE32PlusHeader();
}

static std::optional<SymbolRef> resolveSymbol(const Dumper::Context &Ctx,
                                              const coff_section *Section,
                                              uint64_t Offset) {
  SymbolRef Symbol;
  if (Ctx.ResolveSymbol(Section, Offset, Symbol, Ctx.UserData))
    return std::nullopt;
  return Symbol;
}

static std::string symbolName(SymbolRef Symbol) {
  Expected<StringRef> Name = Symbol.getName();
  if (!Name) {
    consumeError(Name.takeError());
    return {};
  }
  return Name->str();
}

static void printAddress(ScopedPrinter &SW, const Dumper::Context &Ctx,
                         StringRef Label, const coff_section *Section,
                         uint64_t RelocationOffset, uint32_t Value) {
  if (Section) {
    if (std::optional<SymbolRef> Symbol =
            resolveSymbol(Ctx, Section, RelocationOffset)) {
      std::string Name = symbolName(*Symbol);
      if (!Name.empty()) {
        SW.printSymbolOffset(Label, Name, Value);
        return;
      }
    }
  }
  SW.printHex(Label, Value);
}

static Expected<LocatedData>
locateRelocatedData(const Dumper::Context &Ctx, const coff_section *Source,
                    uint64_t RelocationOffset, uint32_t Value) {
  std::optional<SymbolRef> Symbol =
      resolveSymbol(Ctx, Source, RelocationOffset);
  if (!Symbol)
    return createStringError("IA-64 unwind info address has no relocation");

  Expected<section_iterator> SectionIt = Symbol->getSection();
  if (!SectionIt)
    return SectionIt.takeError();
  if (*SectionIt == Ctx.COFF.section_end())
    return createStringError("IA-64 unwind relocation names no section");

  const coff_section *Section = Ctx.COFF.getCOFFSection(**SectionIt);
  COFFSymbolRef COFFSym = Ctx.COFF.getCOFFSymbol(*Symbol);
  uint64_t SymValue = COFFSym.getValue();
  if (SymValue > std::numeric_limits<uint64_t>::max() - Value)
    return createStringError("IA-64 unwind section offset overflows");
  uint64_t Offset = SymValue + Value;

  ArrayRef<uint8_t> Contents;
  if (Error E = Ctx.COFF.getSectionContents(Section, Contents))
    return std::move(E);
  if (Offset > Contents.size())
    return createStringError(
        "IA-64 unwind section offset is outside its section");
  return LocatedData{Contents.drop_front(Offset), Section, Offset};
}

static Expected<LocatedData>
locateUnwindData(const Dumper::Context &Ctx, const coff_section *PData,
                 uint64_t RelocationOffset, uint32_t UnwindRVA) {
  if (!isImage(Ctx.COFF))
    return locateRelocatedData(Ctx, PData, RelocationOffset, UnwindRVA);

  ArrayRef<uint8_t> HeaderBytes;
  if (Error E = Ctx.COFF.getRvaAndSizeAsBytes(
          UnwindRVA, UnwindHeaderSize, HeaderBytes, "IA-64 unwind header"))
    return std::move(E);

  Expected<UnwindHeader> HdrOrErr = parseWinUnwindHeader(HeaderBytes);
  if (!HdrOrErr)
    return HdrOrErr.takeError();

  if (HdrOrErr->LengthQwords >
      (std::numeric_limits<uint32_t>::max() - UnwindHeaderSize - 8U) / 8U)
    return createStringError("IA-64 unwind descriptor length overflows");

  uint32_t BaseSize =
      UnwindHeaderSize + static_cast<uint32_t>(HdrOrErr->descriptorByteSize()) +
      (HdrOrErr->hasHandler() ? 4U : 0U);

  ArrayRef<uint8_t> Record;
  if (HdrOrErr->hasHandler()) {
    // Include 4 bytes of trailing handler data when available in-section.
    if (Error E = Ctx.COFF.getRvaAndSizeAsBytes(UnwindRVA, BaseSize + 4U,
                                                Record)) {
      consumeError(std::move(E));
      if (Error E2 = Ctx.COFF.getRvaAndSizeAsBytes(
              UnwindRVA, BaseSize, Record, "IA-64 unwind record"))
        return std::move(E2);
    }
  } else {
    if (Error E = Ctx.COFF.getRvaAndSizeAsBytes(UnwindRVA, BaseSize, Record,
                                                "IA-64 unwind record"))
      return std::move(E);
  }
  return LocatedData{Record, nullptr, UnwindRVA};
}

static void printScopeTable(ScopedPrinter &SW, const Dumper::Context &Ctx,
                            const LocatedData &Data) {
  if (Data.Bytes.size() < 4) {
    SW.printString("ScopeTableError", "truncated count");
    return;
  }
  uint32_t Count = support::endian::read32le(Data.Bytes.data());
  uint64_t Size = 4ULL + static_cast<uint64_t>(Count) * 16ULL;
  if (Size > Data.Bytes.size()) {
    SW.printString("ScopeTableError", "records exceed available data");
    return;
  }

  DictScope Table(SW, "CSpecificScopeTable");
  SW.printNumber("Count", Count);
  ListScope Records(SW, "Scopes");
  for (uint32_t Index = 0; Index != Count; ++Index) {
    uint64_t Offset = 4ULL + static_cast<uint64_t>(Index) * 16ULL;
    DictScope Scope(SW, "Scope");
    SW.printNumber("Index", Index);
    uint32_t Begin = support::endian::read32le(Data.Bytes.data() + Offset);
    uint32_t End = support::endian::read32le(Data.Bytes.data() + Offset + 4);
    uint32_t Handler =
        support::endian::read32le(Data.Bytes.data() + Offset + 8);
    uint32_t Target =
        support::endian::read32le(Data.Bytes.data() + Offset + 12);
    if (Data.Section) {
      printAddress(SW, Ctx, "BeginAddress", Data.Section,
                   Data.SectionOffset + Offset, Begin);
      printAddress(SW, Ctx, "EndAddress", Data.Section,
                   Data.SectionOffset + Offset + 4, End);
      printAddress(SW, Ctx, "HandlerAddress", Data.Section,
                   Data.SectionOffset + Offset + 8, Handler);
      printAddress(SW, Ctx, "JumpTarget", Data.Section,
                   Data.SectionOffset + Offset + 12, Target);
    } else {
      SW.printHex("BeginAddress", Begin);
      SW.printHex("EndAddress", End);
      SW.printHex("HandlerAddress", Handler);
      SW.printHex("JumpTarget", Target);
    }
  }
}

static void printUnwindInfo(ScopedPrinter &SW, const Dumper::Context &Ctx,
                            const LocatedData &Data) {
  DictScope UI(SW, "UnwindInfo");
  Expected<UnwindHeader> HdrOrErr = parseWinUnwindHeader(Data.Bytes);
  if (!HdrOrErr) {
    SW.printString("ValidationError", toString(HdrOrErr.takeError()));
    return;
  }

  const UnwindHeader &Hdr = *HdrOrErr;
  SW.printNumber("Version", Hdr.Version);
  SW.printHex("Flags", formatFlags(Hdr.Flags), Hdr.Flags);
  SW.printNumber("DataLength", Hdr.LengthQwords);
  SW.printNumber("DescriptorBytes", Hdr.descriptorByteSize());

  uint64_t DescBytes = Hdr.descriptorByteSize();
  if (UnwindHeaderSize + DescBytes > Data.Bytes.size()) {
    SW.printString("ValidationError",
                   "IA-64 unwind descriptor payload is truncated");
    return;
  }

  ArrayRef<uint8_t> DescSlice =
      Data.Bytes.slice(UnwindHeaderSize, static_cast<size_t>(DescBytes));
  uint32_t PaddingBytes = 0;
  Expected<SmallVector<DecodedDescriptor, 16>> DescsOrErr =
      parseSCRAUnwindDescriptors(DescSlice, &PaddingBytes);
  if (!DescsOrErr) {
    SW.printString("ValidationError", toString(DescsOrErr.takeError()));
  } else {
    ListScope Descs(SW, "UnwindDescriptors");
    for (const DecodedDescriptor &D : *DescsOrErr)
      SW.printString(
          formatv("{0:X2}: {1}", D.Offset, formatDescriptor(D)).str());
    if (PaddingBytes)
      SW.printString(formatv("({0} zero padding bytes)", PaddingBytes).str());
  }

  if (Hdr.hasHandler()) {
    uint64_t HandlerOff = UnwindHeaderSize + DescBytes;
    if (HandlerOff + 4 > Data.Bytes.size()) {
      SW.printString("ValidationError",
                     "IA-64 exception handler RVA is truncated");
      return;
    }
    uint32_t HandlerRVA =
        support::endian::read32le(Data.Bytes.data() + HandlerOff);
    bool IsCSpecificHandler = false;
    if (Data.Section) {
      if (std::optional<SymbolRef> Sym =
              resolveSymbol(Ctx, Data.Section, Data.SectionOffset + HandlerOff))
        IsCSpecificHandler = symbolName(*Sym) == "__C_specific_handler";
      printAddress(SW, Ctx, "ExceptionHandler", Data.Section,
                   Data.SectionOffset + HandlerOff, HandlerRVA);
    } else {
      SW.printHex("ExceptionHandler", HandlerRVA);
    }

    if (HandlerOff + 8 <= Data.Bytes.size()) {
      uint32_t HandlerDataVal =
          support::endian::read32le(Data.Bytes.data() + HandlerOff + 4);
      if (Data.Section) {
        printAddress(SW, Ctx, "ExceptionHandlerData", Data.Section,
                     Data.SectionOffset + HandlerOff + 4, HandlerDataVal);
        if (IsCSpecificHandler) {
          Expected<LocatedData> ScopeData = locateRelocatedData(
              Ctx, Data.Section, Data.SectionOffset + HandlerOff + 4,
              HandlerDataVal);
          if (ScopeData)
            printScopeTable(SW, Ctx, *ScopeData);
          else
            consumeError(ScopeData.takeError());
        }
      } else {
        SW.printHex("ExceptionHandlerData", HandlerDataVal);
      }
    }
  }
}

} // namespace

void Dumper::printData(const Context &Ctx) {
  auto PrintTable = [&](ArrayRef<uint8_t> Contents, const coff_section *PData) {
    if (Contents.size() % WinRuntimeFunctionSize != 0) {
      DictScope Bad(SW, "RuntimeFunction");
      SW.printString("ValidationError",
                     "IA-64 .pdata size is not a multiple of 12");
      return;
    }

    const bool Image = isImage(Ctx.COFF);
    for (uint64_t Offset = 0; Offset != Contents.size();
         Offset += WinRuntimeFunctionSize) {
      uint32_t BeginAddress =
          support::endian::read32le(Contents.data() + Offset);
      uint32_t EndAddress =
          support::endian::read32le(Contents.data() + Offset + 4);
      uint32_t UnwindInfoAddress =
          support::endian::read32le(Contents.data() + Offset + 8);

      // Skip all-zero sentinel padding entries in linked images.
      if (Image && BeginAddress == 0 && EndAddress == 0 &&
          UnwindInfoAddress == 0)
        continue;

      DictScope RF(SW, "RuntimeFunction");
      const coff_section *Relocated = Image ? nullptr : PData;
      printAddress(SW, Ctx, "StartAddress", Relocated, Offset, BeginAddress);
      printAddress(SW, Ctx, "EndAddress", Relocated, Offset + 4, EndAddress);
      printAddress(SW, Ctx, "UnwindInfoAddress", Relocated, Offset + 8,
                   UnwindInfoAddress);

      Expected<LocatedData> Data =
          locateUnwindData(Ctx, PData, Offset + 8, UnwindInfoAddress);
      if (!Data) {
        SW.printString("ValidationError", toString(Data.takeError()));
        continue;
      }
      printUnwindInfo(SW, Ctx, *Data);
    }
  };

  if (isImage(Ctx.COFF)) {
    const data_directory *Dir =
        Ctx.COFF.getDataDirectory(COFF::EXCEPTION_TABLE);
    if (Dir && Dir->Size) {
      ArrayRef<uint8_t> Contents;
      if (Error E = Ctx.COFF.getRvaAndSizeAsBytes(
              Dir->RelativeVirtualAddress, Dir->Size, Contents,
              "IA-64 exception table")) {
        reportError(std::move(E), Ctx.COFF.getFileName());
        return;
      }
      PrintTable(Contents, nullptr);
      return;
    }
  }

  for (const SectionRef &SectionRef : Ctx.COFF.sections()) {
    Expected<StringRef> NameOrErr = SectionRef.getName();
    if (!NameOrErr) {
      consumeError(NameOrErr.takeError());
      continue;
    }
    if (*NameOrErr != ".pdata" && !NameOrErr->starts_with(".pdata$"))
      continue;

    const coff_section *PData = Ctx.COFF.getCOFFSection(SectionRef);
    ArrayRef<uint8_t> Contents;
    if (Error E = Ctx.COFF.getSectionContents(PData, Contents)) {
      reportError(std::move(E), Ctx.COFF.getFileName());
      continue;
    }
    PrintTable(Contents, PData);
  }
}

} // namespace llvm::IA64WinEH
