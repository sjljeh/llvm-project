//===-- COFFDump.cpp - COFF-specific dumper ---------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file implements the COFF-specific dumper for llvm-objdump.
/// It outputs the Win64 EH data structures as plain text.
/// The encoding of the unwind codes is described in MSDN:
/// https://docs.microsoft.com/en-us/cpp/build/exception-handling-x64
///
//===----------------------------------------------------------------------===//

#include "COFFDump.h"

#include "llvm-objdump.h"
#include "llvm/Demangle/Demangle.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/COFFImportFile.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/IA64Unwind.h"
#include "llvm/Support/NTRISCWinEH.h"
#include "llvm/Support/RISCVWinEH.h"
#include "llvm/Support/ScopedPrinter.h"
#include "llvm/Support/Win64EH.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;
using namespace llvm::objdump;
using namespace llvm::object;
using namespace llvm::Win64EH;

namespace {
class COFFDumper : public Dumper {
public:
  explicit COFFDumper(const llvm::object::COFFObjectFile &O)
      : Dumper(O), Obj(O) {
    Is64 = !Obj.getPE32Header();
  }

  template <class PEHeader> void printPEHeader(const PEHeader &Hdr) const;
  void printPrivateHeaders() override;

private:
  template <typename T> FormattedNumber formatAddr(T V) const {
    return format_hex_no_prefix(V, Is64 ? 16 : 8);
  }

  uint32_t getBaseOfData(const void *Hdr) const {
    return Is64 ? 0 : static_cast<const pe32_header *>(Hdr)->BaseOfData;
  }

  const llvm::object::COFFObjectFile &Obj;
  bool Is64;
};
} // namespace

std::unique_ptr<Dumper>
objdump::createCOFFDumper(const object::COFFObjectFile &Obj) {
  return std::make_unique<COFFDumper>(Obj);
}

constexpr EnumStringDef<uint16_t> PEHeaderMagicDefs[] = {
    {{"PE32"}, uint16_t(COFF::PE32Header::PE32)},
    {{"PE32+"}, uint16_t(COFF::PE32Header::PE32_PLUS)},
};
constexpr auto PEHeaderMagic = BUILD_ENUM_STRINGS(PEHeaderMagicDefs);

constexpr EnumStringDef<COFF::WindowsSubsystem> PEWindowsSubsystemDefs[] = {
    {{"unspecified"}, COFF::IMAGE_SUBSYSTEM_UNKNOWN},
    {{"NT native"}, COFF::IMAGE_SUBSYSTEM_NATIVE},
    {{"Windows GUI"}, COFF::IMAGE_SUBSYSTEM_WINDOWS_GUI},
    {{"Windows CUI"}, COFF::IMAGE_SUBSYSTEM_WINDOWS_CUI},
    {{"POSIX CUI"}, COFF::IMAGE_SUBSYSTEM_POSIX_CUI},
    {{"Wince CUI"}, COFF::IMAGE_SUBSYSTEM_WINDOWS_CE_GUI},
    {{"EFI application"}, COFF::IMAGE_SUBSYSTEM_EFI_APPLICATION},
    {{"EFI boot service driver"},
     COFF::IMAGE_SUBSYSTEM_EFI_BOOT_SERVICE_DRIVER},
    {{"EFI runtime driver"}, COFF::IMAGE_SUBSYSTEM_EFI_RUNTIME_DRIVER},
    {{"SAL runtime driver"}, COFF::IMAGE_SUBSYSTEM_EFI_ROM},
    {{"XBOX"}, COFF::IMAGE_SUBSYSTEM_XBOX},
};
constexpr auto PEWindowsSubsystem = BUILD_ENUM_STRINGS(PEWindowsSubsystemDefs);

template <typename T, typename TEnum>
static void printOptionalEnumName(T Value, EnumStrings<TEnum> EnumValues) {
  if (StringRef Name = EnumValues.toString(Value); !Name.empty())
    outs() << "\t(" << Name << ')';
}

template <class PEHeader>
void COFFDumper::printPEHeader(const PEHeader &Hdr) const {
  auto print = [](const char *K, auto V, const char *Fmt = "%d\n") {
    outs() << format("%-23s ", K) << format(Fmt, V);
  };
  auto printU16 = [&](const char *K, support::ulittle16_t V,
                      const char *Fmt = "%d\n") { print(K, uint16_t(V), Fmt); };
  auto printU32 = [&](const char *K, support::ulittle32_t V,
                      const char *Fmt = "%d\n") { print(K, uint32_t(V), Fmt); };
  auto printAddr = [=](const char *K, uint64_t V) {
    outs() << format("%-23s ", K) << formatAddr(V) << '\n';
  };

  printU16("Magic", Hdr.Magic, "%04x");
  printOptionalEnumName(Hdr.Magic, EnumStrings(PEHeaderMagic));
  outs() << '\n';
  print("MajorLinkerVersion", Hdr.MajorLinkerVersion);
  print("MinorLinkerVersion", Hdr.MinorLinkerVersion);
  printAddr("SizeOfCode", Hdr.SizeOfCode);
  printAddr("SizeOfInitializedData", Hdr.SizeOfInitializedData);
  printAddr("SizeOfUninitializedData", Hdr.SizeOfUninitializedData);
  printAddr("AddressOfEntryPoint", Hdr.AddressOfEntryPoint);
  printAddr("BaseOfCode", Hdr.BaseOfCode);
  if (!Is64)
    printAddr("BaseOfData", getBaseOfData(&Hdr));
  printAddr("ImageBase", Hdr.ImageBase);
  printU32("SectionAlignment", Hdr.SectionAlignment, "%08x\n");
  printU32("FileAlignment", Hdr.FileAlignment, "%08x\n");
  printU16("MajorOSystemVersion", Hdr.MajorOperatingSystemVersion);
  printU16("MinorOSystemVersion", Hdr.MinorOperatingSystemVersion);
  printU16("MajorImageVersion", Hdr.MajorImageVersion);
  printU16("MinorImageVersion", Hdr.MinorImageVersion);
  printU16("MajorSubsystemVersion", Hdr.MajorSubsystemVersion);
  printU16("MinorSubsystemVersion", Hdr.MinorSubsystemVersion);
  printU32("Win32Version", Hdr.Win32VersionValue, "%08x\n");
  printU32("SizeOfImage", Hdr.SizeOfImage, "%08x\n");
  printU32("SizeOfHeaders", Hdr.SizeOfHeaders, "%08x\n");
  printU32("CheckSum", Hdr.CheckSum, "%08x\n");
  printU16("Subsystem", Hdr.Subsystem, "%08x");
  printOptionalEnumName(Hdr.Subsystem, EnumStrings(PEWindowsSubsystem));
  outs() << '\n';

  printU16("DllCharacteristics", Hdr.DLLCharacteristics, "%08x\n");
#define FLAG(Name)                                                             \
  if (Hdr.DLLCharacteristics & COFF::IMAGE_DLL_CHARACTERISTICS_##Name)         \
    outs() << "\t\t\t\t\t" << #Name << '\n';
  FLAG(HIGH_ENTROPY_VA);
  FLAG(DYNAMIC_BASE);
  FLAG(FORCE_INTEGRITY);
  FLAG(NX_COMPAT);
  FLAG(NO_ISOLATION);
  FLAG(NO_SEH);
  FLAG(NO_BIND);
  FLAG(APPCONTAINER);
  FLAG(WDM_DRIVER);
  FLAG(GUARD_CF);
  FLAG(TERMINAL_SERVER_AWARE);
#undef FLAG

  printAddr("SizeOfStackReserve", Hdr.SizeOfStackReserve);
  printAddr("SizeOfStackCommit", Hdr.SizeOfStackCommit);
  printAddr("SizeOfHeapReserve", Hdr.SizeOfHeapReserve);
  printAddr("SizeOfHeapCommit", Hdr.SizeOfHeapCommit);
  printU32("LoaderFlags", Hdr.LoaderFlags, "%08x\n");
  printU32("NumberOfRvaAndSizes", Hdr.NumberOfRvaAndSize, "%08x\n");

  static const char *DirName[COFF::NUM_DATA_DIRECTORIES + 1] = {
      "Export Directory [.edata (or where ever we found it)]",
      "Import Directory [parts of .idata]",
      "Resource Directory [.rsrc]",
      "Exception Directory [.pdata]",
      "Security Directory",
      "Base Relocation Directory [.reloc]",
      "Debug Directory",
      "Description Directory",
      "Special Directory",
      "Thread Storage Directory [.tls]",
      "Load Configuration Directory",
      "Bound Import Directory",
      "Import Address Table Directory",
      "Delay Import Directory",
      "CLR Runtime Header",
      "Reserved",
  };
  outs() << "\nThe Data Directory\n";
  for (uint32_t I = 0; I != std::size(DirName); ++I) {
    uint32_t Addr = 0, Size = 0;
    if (const data_directory *Data = Obj.getDataDirectory(I)) {
      Addr = Data->RelativeVirtualAddress;
      Size = Data->Size;
    }
    outs() << format("Entry %x ", I) << formatAddr(Addr)
           << format(" %08x %s\n", Size, DirName[I]);
  }
}

// Returns the name of the unwind code.
static StringRef getUnwindCodeTypeName(uint8_t Code) {
  switch(Code) {
  default: llvm_unreachable("Invalid unwind code");
  case UOP_PushNonVol: return "UOP_PushNonVol";
  case UOP_AllocLarge: return "UOP_AllocLarge";
  case UOP_AllocSmall: return "UOP_AllocSmall";
  case UOP_SetFPReg: return "UOP_SetFPReg";
  case UOP_SaveNonVol: return "UOP_SaveNonVol";
  case UOP_SaveNonVolBig: return "UOP_SaveNonVolBig";
  case UOP_Epilog: return "UOP_Epilog";
  case UOP_SpareCode: return "UOP_SpareCode";
  case UOP_SaveXMM128: return "UOP_SaveXMM128";
  case UOP_SaveXMM128Big: return "UOP_SaveXMM128Big";
  case UOP_PushMachFrame: return "UOP_PushMachFrame";
  }
}

// Returns the name of a referenced register.
static StringRef getUnwindRegisterName(uint8_t Reg) {
  switch(Reg) {
  default: llvm_unreachable("Invalid register");
  case 0: return "RAX";
  case 1: return "RCX";
  case 2: return "RDX";
  case 3: return "RBX";
  case 4: return "RSP";
  case 5: return "RBP";
  case 6: return "RSI";
  case 7: return "RDI";
  case 8: return "R8";
  case 9: return "R9";
  case 10: return "R10";
  case 11: return "R11";
  case 12: return "R12";
  case 13: return "R13";
  case 14: return "R14";
  case 15: return "R15";
  }
}

// Calculates the number of array slots required for the unwind code.
static unsigned getNumUsedSlots(const UnwindCode &UnwindCode) {
  switch (UnwindCode.getUnwindOp()) {
  default: llvm_unreachable("Invalid unwind code");
  case UOP_PushNonVol:
  case UOP_AllocSmall:
  case UOP_SetFPReg:
  case UOP_PushMachFrame:
  case UOP_Epilog:
    return 1;
  case UOP_SaveNonVol:
  case UOP_SaveXMM128:
    return 2;
  case UOP_SaveNonVolBig:
  case UOP_SaveXMM128Big:
  case UOP_SpareCode:
    return 3;
  case UOP_AllocLarge:
    return (UnwindCode.getOpInfo() == 0) ? 2 : 3;
  }
}

// Prints one unwind code. Because an unwind code can occupy up to 3 slots in
// the unwind codes array, this function requires that the correct number of
// slots is provided.
static void printUnwindCode(ArrayRef<UnwindCode> UCs, bool &SeenFirstEpilog) {
  assert(UCs.size() >= getNumUsedSlots(UCs[0]));
  outs() <<  format("      0x%02x: ", unsigned(UCs[0].u.CodeOffset))
         << getUnwindCodeTypeName(UCs[0].getUnwindOp());
  switch (UCs[0].getUnwindOp()) {
  case UOP_PushNonVol:
    outs() << " " << getUnwindRegisterName(UCs[0].getOpInfo());
    break;
  case UOP_AllocLarge:
    if (UCs[0].getOpInfo() == 0) {
      outs() << " " << UCs[1].FrameOffset;
    } else {
      outs() << " " << UCs[1].FrameOffset
                       + (static_cast<uint32_t>(UCs[2].FrameOffset) << 16);
    }
    break;
  case UOP_AllocSmall:
    outs() << " " << ((UCs[0].getOpInfo() + 1) * 8);
    break;
  case UOP_SetFPReg:
    outs() << " ";
    break;
  case UOP_SaveNonVol:
    outs() << " " << getUnwindRegisterName(UCs[0].getOpInfo())
           << format(" [0x%04x]", 8 * UCs[1].FrameOffset);
    break;
  case UOP_SaveNonVolBig:
    outs() << " " << getUnwindRegisterName(UCs[0].getOpInfo())
           << format(" [0x%08x]", UCs[1].FrameOffset
                    + (static_cast<uint32_t>(UCs[2].FrameOffset) << 16));
    break;
  case UOP_SaveXMM128:
    outs() << " XMM" << static_cast<uint32_t>(UCs[0].getOpInfo())
           << format(" [0x%04x]", 16 * UCs[1].FrameOffset);
    break;
  case UOP_SaveXMM128Big:
    outs() << " XMM" << UCs[0].getOpInfo()
           << format(" [0x%08x]", UCs[1].FrameOffset
                           + (static_cast<uint32_t>(UCs[2].FrameOffset) << 16));
    break;
  case UOP_PushMachFrame:
    outs() << " " << (UCs[0].getOpInfo() ? "w/o" : "w")
           << " error code";
    break;

  case UOP_Epilog:
    if (SeenFirstEpilog) {
      uint32_t Offset = UCs[0].getEpilogOffset();
      if (Offset == 0) {
        outs() << " padding";
      } else {
        outs() << " offset=" << format("0x%X", Offset);
      }
    } else {
      SeenFirstEpilog = true;
      bool AtEnd = (UCs[0].getOpInfo() & 0x1) != 0;
      uint32_t Length = UCs[0].u.CodeOffset;
      outs() << " atend=" << (AtEnd ? "yes" : "no")
             << ", length=" << format("0x%X", Length);
    }
    break;
  }
  outs() << "\n";
}

static void printAllUnwindCodes(ArrayRef<UnwindCode> UCs) {
  bool SeenFirstEpilog = false;
  for (const UnwindCode *I = UCs.begin(), *E = UCs.end(); I < E; ) {
    unsigned UsedSlots = getNumUsedSlots(*I);
    if (UsedSlots > UCs.size()) {
      outs() << "Unwind data corrupted: Encountered unwind op "
             << getUnwindCodeTypeName((*I).getUnwindOp())
             << " which requires " << UsedSlots
             << " slots, but only " << UCs.size()
             << " remaining in buffer";
      return ;
    }
    printUnwindCode(ArrayRef(I, E), SeenFirstEpilog);
    I += UsedSlots;
  }
}

// Given a symbol sym this functions returns the address and section of it.
static Error resolveSectionAndAddress(const COFFObjectFile *Obj,
                                      const SymbolRef &Sym,
                                      const coff_section *&ResolvedSection,
                                      uint64_t &ResolvedAddr) {
  Expected<uint64_t> ResolvedAddrOrErr = Sym.getAddress();
  if (!ResolvedAddrOrErr)
    return ResolvedAddrOrErr.takeError();
  ResolvedAddr = *ResolvedAddrOrErr;
  Expected<section_iterator> Iter = Sym.getSection();
  if (!Iter)
    return Iter.takeError();
  ResolvedSection = Obj->getCOFFSection(**Iter);
  return Error::success();
}

// Given a vector of relocations for a section and an offset into this section
// the function returns the symbol used for the relocation at the offset.
static Error resolveSymbol(const std::vector<RelocationRef> &Rels,
                                     uint64_t Offset, SymbolRef &Sym) {
  for (auto &R : Rels) {
    uint64_t Ofs = R.getOffset();
    if (Ofs == Offset) {
      Sym = *R.getSymbol();
      return Error::success();
    }
  }
  return make_error<BinaryError>();
}

// Given a vector of relocations for a section and an offset into this section
// the function resolves the symbol used for the relocation at the offset and
// returns the section content and the address inside the content pointed to
// by the symbol.
static Error
getSectionContents(const COFFObjectFile *Obj,
                   const std::vector<RelocationRef> &Rels, uint64_t Offset,
                   ArrayRef<uint8_t> &Contents, uint64_t &Addr) {
  SymbolRef Sym;
  if (Error E = resolveSymbol(Rels, Offset, Sym))
    return E;
  const coff_section *Section;
  if (Error E = resolveSectionAndAddress(Obj, Sym, Section, Addr))
    return E;
  return Obj->getSectionContents(Section, Contents);
}

// Given a vector of relocations for a section and an offset into this section
// the function returns the name of the symbol used for the relocation at the
// offset.
static Error resolveSymbolName(const std::vector<RelocationRef> &Rels,
                               uint64_t Offset, StringRef &Name) {
  SymbolRef Sym;
  if (Error EC = resolveSymbol(Rels, Offset, Sym))
    return EC;
  Expected<StringRef> NameOrErr = Sym.getName();
  if (!NameOrErr)
    return NameOrErr.takeError();
  Name = *NameOrErr;
  return Error::success();
}

static void printCOFFSymbolAddress(raw_ostream &Out,
                                   const std::vector<RelocationRef> &Rels,
                                   uint64_t Offset, uint32_t Disp) {
  StringRef Sym;
  if (Error E = resolveSymbolName(Rels, Offset, Sym)) {
    consumeError(std::move(E));
    Out << format("0x%04x", Disp);
    return;
  }
  Out << Sym;
  if (Disp > 0)
    Out << format(" + 0x%04x", Disp);
}

static void
printSEHTable(const COFFObjectFile *Obj, uint32_t TableVA, int Count) {
  if (Count == 0)
    return;

  uintptr_t IntPtr = 0;
  if (Error E = Obj->getVaPtr(TableVA, IntPtr))
    reportError(std::move(E), Obj->getFileName());

  const support::ulittle32_t *P = (const support::ulittle32_t *)IntPtr;
  outs() << "SEH Table:";
  for (int I = 0; I < Count; ++I)
    outs() << format(" 0x%x", P[I] + Obj->getPE32Header()->ImageBase);
  outs() << "\n\n";
}

template <typename T>
static void printTLSDirectoryT(const coff_tls_directory<T> *TLSDir) {
  size_t FormatWidth = sizeof(T) * 2;
  outs() << "TLS directory:"
         << "\n  StartAddressOfRawData: "
         << format_hex(TLSDir->StartAddressOfRawData, FormatWidth)
         << "\n  EndAddressOfRawData: "
         << format_hex(TLSDir->EndAddressOfRawData, FormatWidth)
         << "\n  AddressOfIndex: "
         << format_hex(TLSDir->AddressOfIndex, FormatWidth)
         << "\n  AddressOfCallBacks: "
         << format_hex(TLSDir->AddressOfCallBacks, FormatWidth)
         << "\n  SizeOfZeroFill: "
         << TLSDir->SizeOfZeroFill
         << "\n  Characteristics: "
         << TLSDir->Characteristics
         << "\n  Alignment: "
         << TLSDir->getAlignment()
         << "\n\n";
}

static void printTLSDirectory(const COFFObjectFile *Obj) {
  const pe32_header *PE32Header = Obj->getPE32Header();
  const pe32plus_header *PE32PlusHeader = Obj->getPE32PlusHeader();

  // Skip if it's not executable.
  if (!PE32Header && !PE32PlusHeader)
    return;

  if (PE32Header) {
    if (auto *TLSDir = Obj->getTLSDirectory32())
      printTLSDirectoryT(TLSDir);
  } else {
    if (auto *TLSDir = Obj->getTLSDirectory64())
      printTLSDirectoryT(TLSDir);
  }

  outs() << "\n";
}

static void printLoadConfiguration(const COFFObjectFile *Obj) {
  // Skip if it's not executable.
  if (!Obj->getPE32Header())
    return;

  // Currently only x86 is supported
  if (Obj->getMachine() != COFF::IMAGE_FILE_MACHINE_I386)
    return;

  auto *LoadConf = Obj->getLoadConfig32();
  if (!LoadConf)
    return;

  outs() << "Load configuration:"
         << "\n  Timestamp: " << LoadConf->TimeDateStamp
         << "\n  Major Version: " << LoadConf->MajorVersion
         << "\n  Minor Version: " << LoadConf->MinorVersion
         << "\n  GlobalFlags Clear: " << LoadConf->GlobalFlagsClear
         << "\n  GlobalFlags Set: " << LoadConf->GlobalFlagsSet
         << "\n  Critical Section Default Timeout: " << LoadConf->CriticalSectionDefaultTimeout
         << "\n  Decommit Free Block Threshold: " << LoadConf->DeCommitFreeBlockThreshold
         << "\n  Decommit Total Free Threshold: " << LoadConf->DeCommitTotalFreeThreshold
         << "\n  Lock Prefix Table: " << LoadConf->LockPrefixTable
         << "\n  Maximum Allocation Size: " << LoadConf->MaximumAllocationSize
         << "\n  Virtual Memory Threshold: " << LoadConf->VirtualMemoryThreshold
         << "\n  Process Affinity Mask: " << LoadConf->ProcessAffinityMask
         << "\n  Process Heap Flags: " << LoadConf->ProcessHeapFlags
         << "\n  CSD Version: " << LoadConf->CSDVersion
         << "\n  Security Cookie: " << LoadConf->SecurityCookie
         << "\n  SEH Table: " << LoadConf->SEHandlerTable
         << "\n  SEH Count: " << LoadConf->SEHandlerCount
         << "\n\n";
  printSEHTable(Obj, LoadConf->SEHandlerTable, LoadConf->SEHandlerCount);
  outs() << "\n";
}

// Prints import tables. The import table is a table containing the list of
// DLL name and symbol names which will be linked by the loader.
static void printImportTables(const COFFObjectFile *Obj) {
  import_directory_iterator I = Obj->import_directory_begin();
  import_directory_iterator E = Obj->import_directory_end();
  if (I == E)
    return;
  outs() << "The Import Tables:\n";
  for (const ImportDirectoryEntryRef &DirRef : Obj->import_directories()) {
    const coff_import_directory_table_entry *Dir;
    StringRef Name;
    if (DirRef.getImportTableEntry(Dir)) return;
    if (DirRef.getName(Name)) return;

    outs() << format("  lookup %08x time %08x fwd %08x name %08x addr %08x\n\n",
                     static_cast<uint32_t>(Dir->ImportLookupTableRVA),
                     static_cast<uint32_t>(Dir->TimeDateStamp),
                     static_cast<uint32_t>(Dir->ForwarderChain),
                     static_cast<uint32_t>(Dir->NameRVA),
                     static_cast<uint32_t>(Dir->ImportAddressTableRVA));
    outs() << "    DLL Name: " << Name << "\n";
    outs() << "    Hint/Ord  Name\n";
    for (const ImportedSymbolRef &Entry : DirRef.imported_symbols()) {
      bool IsOrdinal;
      if (Entry.isOrdinal(IsOrdinal))
        return;
      if (IsOrdinal) {
        uint16_t Ordinal;
        if (Entry.getOrdinal(Ordinal))
          return;
        outs() << format("      % 6d\n", Ordinal);
        continue;
      }
      uint32_t HintNameRVA;
      if (Entry.getHintNameRVA(HintNameRVA))
        return;
      uint16_t Hint;
      StringRef Name;
      if (Obj->getHintName(HintNameRVA, Hint, Name))
        return;
      outs() << format("      % 6d  ", Hint) << Name << "\n";
    }
    outs() << "\n";
  }
}

// Prints export tables. The export table is a table containing the list of
// exported symbol from the DLL.
static void printExportTable(const COFFObjectFile *Obj) {
  export_directory_iterator I = Obj->export_directory_begin();
  export_directory_iterator E = Obj->export_directory_end();
  if (I == E)
    return;
  outs() << "Export Table:\n";
  StringRef DllName;
  uint32_t OrdinalBase;
  if (I->getDllName(DllName))
    return;
  if (I->getOrdinalBase(OrdinalBase))
    return;
  outs() << " DLL name: " << DllName << "\n";
  outs() << " Ordinal base: " << OrdinalBase << "\n";
  outs() << " Ordinal      RVA  Name\n";
  for (; I != E; I = ++I) {
    uint32_t RVA;
    if (I->getExportRVA(RVA))
      return;
    StringRef Name;
    if (I->getSymbolName(Name))
      continue;
    if (!RVA && Name.empty())
      continue;

    uint32_t Ordinal;
    if (I->getOrdinal(Ordinal))
      return;
    bool IsForwarder;
    if (I->isForwarder(IsForwarder))
      return;

    if (IsForwarder) {
      // Export table entries can be used to re-export symbols that
      // this COFF file is imported from some DLLs. This is rare.
      // In most cases IsForwarder is false.
      outs() << format("   %5d         ", Ordinal);
    } else {
      outs() << format("   %5d %# 8x", Ordinal, RVA);
    }

    if (!Name.empty())
      outs() << "  " << Name;
    if (IsForwarder) {
      StringRef S;
      if (I->getForwardTo(S))
        return;
      outs() << " (forwarded to " << S << ")";
    }
    outs() << "\n";
  }
}

// Given the COFF object file, this function returns the relocations for .pdata
// and the pointer to "runtime function" structs.
static bool getPDataSection(const COFFObjectFile *Obj,
                            std::vector<RelocationRef> &Rels,
                            const RuntimeFunction *&RFStart, int &NumRFs) {
  for (const SectionRef &Section : Obj->sections()) {
    StringRef Name = unwrapOrError(Section.getName(), Obj->getFileName());
    if (Name != ".pdata")
      continue;

    const coff_section *Pdata = Obj->getCOFFSection(Section);
    append_range(Rels, Section.relocations());

    // Sort relocations by address.
    llvm::sort(Rels, isRelocAddressLess);

    ArrayRef<uint8_t> Contents;
    if (Error E = Obj->getSectionContents(Pdata, Contents))
      reportError(std::move(E), Obj->getFileName());

    if (Contents.empty())
      continue;

    RFStart = reinterpret_cast<const RuntimeFunction *>(Contents.data());
    NumRFs = Contents.size() / sizeof(RuntimeFunction);
    return true;
  }
  return false;
}

Error objdump::getCOFFRelocationValueString(const COFFObjectFile *Obj,
                                            const RelocationRef &Rel,
                                            SmallVectorImpl<char> &Result) {
  symbol_iterator SymI = Rel.getSymbol();
  Expected<StringRef> SymNameOrErr = SymI->getName();
  if (!SymNameOrErr)
    return SymNameOrErr.takeError();
  StringRef SymName = *SymNameOrErr;
  Result.append(SymName.begin(), SymName.end());
  return Error::success();
}

static void printWin64EHUnwindInfo(const Win64EH::UnwindInfo *UI) {
  // The casts to int are required in order to output the value as number.
  // Without the casts the value would be interpreted as char data (which
  // results in garbage output).
  outs() << "    Version: " << static_cast<int>(UI->getVersion()) << "\n";
  outs() << "    Flags: " << static_cast<int>(UI->getFlags());
  if (UI->getFlags()) {
    if (UI->getFlags() & UNW_ExceptionHandler)
      outs() << " UNW_ExceptionHandler";
    if (UI->getFlags() & UNW_TerminateHandler)
      outs() << " UNW_TerminateHandler";
    if (UI->getFlags() & UNW_ChainInfo)
      outs() << " UNW_ChainInfo";
  }
  outs() << "\n";
  outs() << "    Size of prolog: " << static_cast<int>(UI->PrologSize) << "\n";
  outs() << "    Number of Codes: " << static_cast<int>(UI->NumCodes) << "\n";
  // Maybe this should move to output of UOP_SetFPReg?
  if (UI->getFrameRegister()) {
    outs() << "    Frame register: "
           << getUnwindRegisterName(UI->getFrameRegister()) << "\n";
    outs() << "    Frame offset: " << 16 * UI->getFrameOffset() << "\n";
  } else {
    outs() << "    No frame pointer used\n";
  }
  if (UI->getFlags() & (UNW_ExceptionHandler | UNW_TerminateHandler)) {
    // FIXME: Output exception handler data
  } else if (UI->getFlags() & UNW_ChainInfo) {
    // FIXME: Output chained unwind info
  }

  if (UI->NumCodes)
    outs() << "    Unwind Codes:\n";

  printAllUnwindCodes(ArrayRef(&UI->UnwindCodes[0], UI->NumCodes));

  outs() << "\n";
  outs().flush();
}

static void printDecodedWOD(const DecodedWOD &W) {
  switch (W.Opcode) {
  case WOD_PUSH:
    outs() << "WOD_PUSH Reg=" << getRegisterNameV3(W.Register);
    break;
  case WOD_PUSH2:
    outs() << "WOD_PUSH2 Reg1=" << getRegisterNameV3(W.Register)
           << ", Reg2=" << getRegisterNameV3(W.Register2);
    break;
  case WOD_PUSH_CONSECUTIVE_2:
    outs() << "WOD_PUSH_CONSECUTIVE_2 Reg=" << getRegisterNameV3(W.Register)
           << " (+" << getRegisterNameV3(W.Register + 1) << ")";
    break;
  case WOD_ALLOC_SMALL:
    outs() << format("WOD_ALLOC_SMALL Size=0x%X", W.Size);
    break;
  case WOD_ALLOC_LARGE:
    outs() << format("WOD_ALLOC_LARGE Size=0x%X", W.Size);
    break;
  case WOD_ALLOC_HUGE:
    outs() << format("WOD_ALLOC_HUGE Size=0x%X", W.Size);
    break;
  case WOD_SET_FPREG:
    outs() << "WOD_SET_FPREG Reg=" << getRegisterNameV3(W.Register)
           << format(", Offset=0x%X", W.Displacement);
    break;
  case WOD_SAVE_NONVOL:
    outs() << "WOD_SAVE_NONVOL Reg=" << getRegisterNameV3(W.Register)
           << format(", Disp=0x%X", W.Displacement);
    break;
  case WOD_SAVE_NONVOL_FAR:
    outs() << "WOD_SAVE_NONVOL_FAR Reg=" << getRegisterNameV3(W.Register)
           << format(", Disp=0x%X", W.Displacement);
    break;
  case WOD_SAVE_XMM128:
    outs() << "WOD_SAVE_XMM128 Reg=XMM" << static_cast<unsigned>(W.Register)
           << format(", Disp=0x%X", W.Displacement);
    break;
  case WOD_SAVE_XMM128_FAR:
    outs() << "WOD_SAVE_XMM128_FAR Reg=XMM" << static_cast<unsigned>(W.Register)
           << format(", Disp=0x%X", W.Displacement);
    break;
  case WOD_PUSH_CANONICAL_FRAME:
    // TODO: When the Windows x64 Unwind V3 spec is finalized, replace this
    // raw Type value with a descriptive name. Type values are defined by the
    // OS (see the Windows SDK headers) but the set is not yet stable.
    outs() << "WOD_PUSH_CANONICAL_FRAME Type=" << static_cast<unsigned>(W.Type);
    break;
  }
}

static void printWODSequence(ArrayRef<uint8_t> WODPool, unsigned PoolOffset,
                             ArrayRef<uint16_t> IpOffsets, unsigned Count,
                             StringRef Indent) {
  unsigned CurrentOffset = PoolOffset;
  for (unsigned I = 0; I < Count; ++I) {
    Expected<DecodedWOD> WOrErr = decodeWOD(WODPool, CurrentOffset);
    if (!WOrErr) {
      WithColor::warning(errs()) << toString(WOrErr.takeError()) << "\n";
      return;
    }
    const DecodedWOD &W = *WOrErr;
    outs() << Indent
           << format("[%u] IP +0x%04X: ", I,
                     I < IpOffsets.size() ? IpOffsets[I] : 0);
    printDecodedWOD(W);
    outs() << "\n";
    CurrentOffset += W.ByteSize;
  }
}

static void printWin64EHUnwindInfoV3(ArrayRef<uint8_t> Data) {
  Expected<DecodedUnwindInfoV3> InfoOrErr = decodeUnwindInfoV3(Data);
  if (!InfoOrErr) {
    WithColor::warning(errs()) << toString(InfoOrErr.takeError()) << "\n";
    return;
  }
  const DecodedUnwindInfoV3 &Info = *InfoOrErr;

  outs() << "    Version: " << static_cast<int>(Info.Version) << "\n";
  outs() << format("    Flags: 0x%X", static_cast<unsigned>(Info.Flags));
  if (Info.Flags) {
    if (Info.Flags & UNW_ExceptionHandler)
      outs() << " UNW_ExceptionHandler";
    if (Info.Flags & UNW_TerminateHandler)
      outs() << " UNW_TerminateHandler";
    if (Info.Flags & UNW_ChainInfo)
      outs() << " UNW_ChainInfo";
    if (Info.Flags & UNW_FlagLarge)
      outs() << " UNW_FlagLarge";
  }
  outs() << "\n";
  outs() << format("    Size of prolog: 0x%X\n",
                   static_cast<unsigned>(Info.SizeOfProlog));
  outs() << "    PayloadWords: " << static_cast<int>(Info.PayloadWords) << "\n";
  outs() << "    NumberOfOps: " << static_cast<int>(Info.NumberOfOps) << "\n";
  outs() << "    NumberOfEpilogs: " << static_cast<int>(Info.NumberOfEpilogs)
         << "\n";

  // Validation: SizeOfProlog must be >= first (largest) prolog IP offset.
  if (Info.NumberOfOps > 0 && Info.SizeOfProlog < Info.PrologIpOffsets[0]) {
    WithColor::warning(errs())
        << format("SizeOfProlog (%u) is smaller than first prolog IP offset "
                  "(%u)\n",
                  Info.SizeOfProlog, Info.PrologIpOffsets[0]);
  }

  // Per the V3 spec, Flags bit 4 (0x10) is reserved and must be zero. Warn
  // (rather than error) so we stay forward-compatible if Microsoft later
  // defines this bit.
  if (Info.Flags & 0x10)
    WithColor::warning(errs())
        << "V3 unwind info has reserved Flags bit 4 set\n";

  // Prolog ops
  outs() << format("    Prolog [%u ops]:\n", Info.NumberOfOps);
  printWODSequence(Info.WODPool, 0, ArrayRef(Info.PrologIpOffsets),
                   Info.NumberOfOps, "      ");

  // Epilog descriptors
  uint8_t BaseEpilogFlags = 0;
  bool HaveBaseEpilog = false;
  for (unsigned I = 0; I < Info.NumberOfEpilogs; ++I) {
    const DecodedEpilogV3 &Epi = Info.Epilogs[I];

    // Format the signed EpilogOffset as hex with explicit sign so negative
    // tail-relative offsets remain readable (e.g. "-0x14" rather than
    // "0xFFFFFFEC").
    int32_t SignedOff = static_cast<int32_t>(Epi.EpilogOffset);
    uint32_t AbsOff =
        SignedOff < 0 ? static_cast<uint32_t>(-static_cast<int64_t>(SignedOff))
                      : static_cast<uint32_t>(SignedOff);
    const char *Sign = SignedOff < 0 ? "-" : "+";

    // Render Flags as "0xNN [name1 name2 ...]" so each set bit is visible.
    std::string FlagsStr;
    {
      raw_string_ostream OSS(FlagsStr);
      OSS << format("0x%02X", Epi.Flags);
      if (Epi.Flags & EPILOG_PARENT_FRAGMENT_TRANSFER)
        OSS << " EPILOG_PARENT_FRAGMENT_TRANSFER";
      if (Epi.Flags & EPILOG_INFO_LARGE)
        OSS << " EPILOG_INFO_LARGE";
    }

    if (Epi.NumberOfOps == 0) {
      outs() << format(
          "    Epilog [%u] (Flags=%s, Offset=%s0x%X) [inherited]:\n", I,
          FlagsStr.c_str(), Sign, AbsOff);
      if (I == 0) {
        WithColor::warning(errs())
            << "first epilog cannot inherit (NumberOfOps=0)\n";
      } else {
        // Per the V3 spec, Flags bits 0 and 1 are producer-replicated into an
        // inherited descriptor, so they must match the base epilog. Warn if a
        // non-compliant producer left them inconsistent.
        if (HaveBaseEpilog && (Epi.Flags & 0x03) != (BaseEpilogFlags & 0x03))
          WithColor::warning(errs())
              << format("inherited epilog flags (0x%X) do not match base "
                        "epilog flags (0x%X)\n",
                        Epi.Flags & 0x03, BaseEpilogFlags & 0x03);
        // Surface the values inherited from the base epilog so a
        // reader can see what the unwinder will actually execute.
        outs() << format("      (inherits from base epilog: FirstOp=0x%X, "
                         "IpOfLast=+0x%X, %u ops)\n",
                         Epi.FirstOp,
                         static_cast<unsigned>(Epi.IpOffsetOfLastInstruction),
                         static_cast<unsigned>(Epi.IpOffsets.size()));
      }
    } else {
      outs() << format(
          "    Epilog [%u] (Flags=%s, Offset=%s0x%X, IpOfLast=+0x%X) "
          "[%u ops, FirstOp=0x%X]:\n",
          I, FlagsStr.c_str(), Sign, AbsOff,
          static_cast<unsigned>(Epi.IpOffsetOfLastInstruction), Epi.NumberOfOps,
          Epi.FirstOp);
      printWODSequence(Info.WODPool, Epi.FirstOp, ArrayRef(Epi.IpOffsets),
                       Epi.NumberOfOps, "      ");
      // This is a full descriptor; it becomes the base that subsequent
      // inherited descriptors replicate their flags from.
      BaseEpilogFlags = Epi.Flags;
      HaveBaseEpilog = true;
    }
  }

  // Optionally dump the WOD pool with byte offsets. This is useful for
  // understanding how WODs are shared between the prolog and epilogs but is
  // normally redundant with the per-prolog / per-epilog decoded output, so
  // it's gated behind --unwind-show-wod-pool.
  if (UnwindShowWODPool) {
    outs() << format("    WOD pool [%zu bytes]:\n", Info.WODPool.size());
    unsigned PoolOffset = 0;
    while (PoolOffset < Info.WODPool.size()) {
      // PayloadWords counts 2-byte words, so the pool may have a single
      // trailing zero padding byte to round up to a word boundary. A bare
      // 0x00 byte is never a valid 1-byte WOD (WOD_ALLOC_SMALL requires the
      // low nibble to be 8), so treat a final zero byte as padding rather
      // than trying to decode it.
      if (PoolOffset + 1 == Info.WODPool.size() &&
          Info.WODPool[PoolOffset] == 0) {
        outs() << format("      +0x%04X: (padding)\n", PoolOffset);
        break;
      }
      Expected<DecodedWOD> WOrErr = decodeWOD(Info.WODPool, PoolOffset);
      if (!WOrErr) {
        WithColor::warning(errs()) << toString(WOrErr.takeError()) << "\n";
        break;
      }
      const DecodedWOD &W = *WOrErr;
      outs() << format("      +0x%04X: ", PoolOffset);
      printDecodedWOD(W);
      outs() << "\n";
      PoolOffset += W.ByteSize;
    }
  }

  // Exception handler RVA or chained RUNTIME_FUNCTION sits immediately after
  // the payload. Match the readobj output by surfacing it here when the
  // corresponding flag is set. We don't have symbol-formatting context here
  // (unlike readobj), so we print the raw RVA / fields.
  if (Info.Flags & (UNW_ExceptionHandler | UNW_TerminateHandler)) {
    if (Info.PayloadSize + 4 <= Data.size()) {
      uint32_t HandlerRVA = support::endian::read32le(&Data[Info.PayloadSize]);
      outs() << format("    Handler: 0x%X\n", HandlerRVA);
    }
  } else if (Info.Flags & UNW_ChainInfo) {
    if (Info.PayloadSize + sizeof(RuntimeFunction) <= Data.size()) {
      const auto *Chained =
          reinterpret_cast<const RuntimeFunction *>(&Data[Info.PayloadSize]);
      outs() << "    Chained:\n"
             << format("      Start Address: 0x%X\n",
                       static_cast<uint32_t>(Chained->StartAddress))
             << format("      End Address: 0x%X\n",
                       static_cast<uint32_t>(Chained->EndAddress))
             << format("      Unwind Info Address: 0x%X\n",
                       static_cast<uint32_t>(Chained->UnwindInfoOffset));
    }
  }

  outs() << "\n";
  outs().flush();
}

/// Prints out the given RuntimeFunction struct for x64, assuming that Obj is
/// pointing to an executable file.
static void printRuntimeFunction(const COFFObjectFile *Obj,
                                 const RuntimeFunction &RF) {
  if (!RF.StartAddress)
    return;
  outs() << "Function Table:\n"
         << format("  Start Address: 0x%04x\n",
                   static_cast<uint32_t>(RF.StartAddress))
         << format("  End Address: 0x%04x\n",
                   static_cast<uint32_t>(RF.EndAddress))
         << format("  Unwind Info Address: 0x%04x\n",
                   static_cast<uint32_t>(RF.UnwindInfoOffset));
  uintptr_t addr;
  if (Obj->getRvaPtr(RF.UnwindInfoOffset, addr))
    return;

  // Check version before interpreting through V1/V2 struct.
  const uint8_t *RawBytes = reinterpret_cast<const uint8_t *>(addr);
  uint8_t Version = RawBytes[0] & 0x07;
  if (Version == 3) {
    // Estimate available size conservatively. V3 layout is a 4-byte header
    // followed by PayloadWords*2 bytes of payload (the optional
    // UNWIND_INFO_LARGE_V3 byte is part of the payload), plus possible
    // handler/chain data.
    //
    // Clamp the slice we hand to the V3 decoder to the bytes actually
    // available in the mapped file, so a malformed or truncated record
    // cannot drive the decoder past the end of the underlying buffer.
    StringRef FileData = Obj->getData();
    const uint8_t *FileBegin =
        reinterpret_cast<const uint8_t *>(FileData.data());
    const uint8_t *FileEnd = FileBegin + FileData.size();
    if (RawBytes < FileBegin || RawBytes >= FileEnd) {
      WithColor::warning(errs())
          << "unwind info pointer is outside of file bounds\n";
      return;
    }
    size_t Remaining = static_cast<size_t>(FileEnd - RawBytes);
    if (Remaining < 4) {
      WithColor::warning(errs()) << "truncated UNWIND_INFO_V3 header\n";
      return;
    }
    unsigned PayloadWords = RawBytes[2];
    // When PayloadWords is odd there are 2 bytes of zero padding between
    // the payload and the trailing handler/chain. Use the aligned size so the
    // slice we hand the decoder reaches the handler/chain bytes.
    size_t MinSize = alignTo(4 + static_cast<size_t>(PayloadWords) * 2, 4);
    // Include enough trailing bytes for the optional handler RVA (4 bytes)
    // or chained RUNTIME_FUNCTION (12 bytes) that may follow the payload.
    size_t ExtraBytes = 0;
    uint8_t Flags = (RawBytes[0] >> 3) & 0x1F;
    if (Flags & (UNW_ExceptionHandler | UNW_TerminateHandler))
      ExtraBytes = 4;
    else if (Flags & UNW_ChainInfo)
      ExtraBytes = sizeof(RuntimeFunction);
    size_t ClampedSize = std::min(MinSize + ExtraBytes, Remaining);
    if (ClampedSize < MinSize)
      WithColor::warning(errs()) << "truncated UNWIND_INFO_V3 payload\n";
    printWin64EHUnwindInfoV3(ArrayRef<uint8_t>(RawBytes, ClampedSize));
  } else {
    printWin64EHUnwindInfo(reinterpret_cast<const Win64EH::UnwindInfo *>(addr));
  }
}

/// Prints out the given RuntimeFunction struct for x64, assuming that Obj is
/// pointing to an object file. Unlike executable, fields in RuntimeFunction
/// struct are filled with zeros, but instead there are relocations pointing to
/// them so that the linker will fill targets' RVAs to the fields at link
/// time. This function interprets the relocations to find the data to be used
/// in the resulting executable.
static void printRuntimeFunctionRels(const COFFObjectFile *Obj,
                                     const RuntimeFunction &RF,
                                     uint64_t SectionOffset,
                                     const std::vector<RelocationRef> &Rels) {
  outs() << "Function Table:\n";
  outs() << "  Start Address: ";
  printCOFFSymbolAddress(outs(), Rels,
                         SectionOffset +
                             /*offsetof(RuntimeFunction, StartAddress)*/ 0,
                         RF.StartAddress);
  outs() << "\n";

  outs() << "  End Address: ";
  printCOFFSymbolAddress(outs(), Rels,
                         SectionOffset +
                             /*offsetof(RuntimeFunction, EndAddress)*/ 4,
                         RF.EndAddress);
  outs() << "\n";

  outs() << "  Unwind Info Address: ";
  printCOFFSymbolAddress(outs(), Rels,
                         SectionOffset +
                             /*offsetof(RuntimeFunction, UnwindInfoOffset)*/ 8,
                         RF.UnwindInfoOffset);
  outs() << "\n";

  ArrayRef<uint8_t> XContents;
  uint64_t UnwindInfoOffset = 0;
  if (Error E = getSectionContents(
          Obj, Rels,
          SectionOffset +
              /*offsetof(RuntimeFunction, UnwindInfoOffset)*/ 8,
          XContents, UnwindInfoOffset))
    reportError(std::move(E), Obj->getFileName());
  if (XContents.empty())
    return;

  UnwindInfoOffset += RF.UnwindInfoOffset;
  if (UnwindInfoOffset >= XContents.size())
    return;

  // Check version before interpreting through V1/V2 struct.
  uint8_t Version = XContents[UnwindInfoOffset] & 0x07;
  if (Version == 3) {
    ArrayRef<uint8_t> RawData = XContents.slice(UnwindInfoOffset);
    printWin64EHUnwindInfoV3(RawData);
  } else {
    auto *UI = reinterpret_cast<const Win64EH::UnwindInfo *>(XContents.data() +
                                                             UnwindInfoOffset);
    printWin64EHUnwindInfo(UI);
  }
}

namespace {

struct RISCVLocatedData {
  ArrayRef<uint8_t> Contents;
  const coff_section *Section = nullptr;
  std::vector<RelocationRef> Relocations;
  uint64_t Offset = 0;
};

static Expected<RISCVLocatedData>
locateRISCVObjectData(const COFFObjectFile *Obj,
                      const std::vector<RelocationRef> &SourceRelocations,
                      uint64_t RelocationOffset, uint32_t Value) {
  SymbolRef Symbol;
  if (Error E = resolveSymbol(SourceRelocations, RelocationOffset, Symbol))
    return std::move(E);
  Expected<section_iterator> SectionIt = Symbol.getSection();
  if (!SectionIt)
    return SectionIt.takeError();
  if (*SectionIt == Obj->section_end())
    return createStringError("RVUW relocation names no section");
  const coff_section *Section = Obj->getCOFFSection(**SectionIt);
  COFFSymbolRef COFFSym = Obj->getCOFFSymbol(Symbol);
  uint64_t SymValue = COFFSym.getValue();
  if (SymValue > UINT64_MAX - Value)
    return createStringError("RVUW section offset overflows");
  uint64_t Offset = SymValue + Value;
  ArrayRef<uint8_t> Contents;
  if (Error E = Obj->getSectionContents(Section, Contents))
    return std::move(E);
  if (Offset > Contents.size())
    return createStringError("RVUW section offset is outside its section");

  RISCVLocatedData Result{Contents.drop_front(Offset), Section, {}, Offset};
  append_range(Result.Relocations, (**SectionIt).relocations());
  llvm::sort(Result.Relocations, isRelocAddressLess);
  return Result;
}

static Expected<RISCVLocatedData>
locateRISCVImageData(const COFFObjectFile *Obj, uint32_t RVA,
                     uint32_t MinimumSize, StringRef Description) {
  for (const SectionRef &S : Obj->sections()) {
    const coff_section *Section = Obj->getCOFFSection(S);
    uint32_t SectionStart = Section->VirtualAddress;
    if (RVA < SectionStart)
      continue;
    uint32_t OffsetIntoSection = RVA - SectionStart;
    uint32_t SectionSize = Section->VirtualSize ? Section->VirtualSize
                                                : Section->SizeOfRawData;
    if (OffsetIntoSection >= SectionSize)
      continue;
    ArrayRef<uint8_t> Contents;
    if (Error E = Obj->getSectionContents(Section, Contents))
      return std::move(E);
    // Bound the slice to the containing section's raw/virtual data so a
    // malformed record cannot read across PE section boundaries.
    uint64_t Bound = std::min<uint64_t>(Contents.size(), SectionSize);
    if (OffsetIntoSection > Bound || MinimumSize > Bound - OffsetIntoSection)
      return createStringError(
          formatv("RVA 0x{0:X} for {1} exceeds section bounds", RVA,
                  Description)
              .str());
    ArrayRef<uint8_t> Slice =
        Contents.slice(OffsetIntoSection, Bound - OffsetIntoSection);
    StringRef File = Obj->getData();
    const uint8_t *FileBegin = reinterpret_cast<const uint8_t *>(File.begin());
    const uint8_t *FileEnd = reinterpret_cast<const uint8_t *>(File.end());
    if (Slice.begin() < FileBegin || Slice.end() > FileEnd)
      return createStringError("RVUW pointer is outside the file");
    return RISCVLocatedData{Slice, nullptr, {}, RVA};
  }
  return createStringError(
      formatv("RVA 0x{0:X} for {1} not found", RVA, Description).str());
}

static void printRISCVCode(const RISCVWinEH::DecodedCode &Code,
                           StringRef Indent) {
  using namespace RISCVWinEH;
  outs() << formatv("{0}+{1:X4}: {2}", Indent, Code.CodeOffset,
                    getOpcodeName(Code.Opcode));
  const char *Prefix = "";
  switch (getRegisterClass(Code.Opcode)) {
  case RegisterClass::GPR:
    Prefix = "x";
    break;
  case RegisterClass::FPR:
    Prefix = "f";
    break;
  case RegisterClass::VR:
    Prefix = "v";
    break;
  case RegisterClass::None:
    break;
  }
  bool HasOperands = false;
  auto PrintSep = [&]() {
    outs() << (HasOperands ? ", " : " ");
    HasOperands = true;
  };
  if (*Prefix) {
    PrintSep();
    outs() << Prefix << unsigned(Code.Register);
  }
  if (Code.Opcode == UOP_GPRFromGPR || Code.Opcode == UOP_FPRFromFPR) {
    PrintSep();
    outs() << Prefix << Code.Operand;
  } else if (Code.Opcode != UOP_SameGPR && Code.Opcode != UOP_SameFPR &&
             Code.Opcode != UOP_SameFCSR && Code.Opcode != UOP_SameVR &&
             (Code.Opcode != UOP_ReturnFromGPR || Code.Operand)) {
    PrintSep();
    outs() << Code.Operand;
  }
  if (isScaledOpcode(Code.Opcode))
    outs() << formatv(" + {0} * vlenb", Code.Scale);
  outs() << formatv(" (slot {0}, opinfo {1:X8})\n", Code.SlotIndex, Code.OpInfo);
}

static void printRISCVAddress(const RISCVLocatedData &Data, StringRef Label,
                              uint64_t RelativeOffset, uint32_t Value) {
  outs() << Label << ": ";
  if (Data.Section)
    printCOFFSymbolAddress(outs(), Data.Relocations, Data.Offset + RelativeOffset, Value);
  else
    outs() << format("0x%X", Value);
  outs() << "\n";
}

static void printRISCVScopeTable(const COFFObjectFile *Obj,
                                 const RISCVLocatedData &Data) {
  if (Data.Contents.size() < 4) {
    outs() << "      Validation Error: truncated C scope-table count\n";
    return;
  }
  uint32_t Count = support::endian::read32le(Data.Contents.data());
  if (uint64_t(Count) * 16 + 4 > Data.Contents.size()) {
    outs() << "      Validation Error: C scope table exceeds available data\n";
    return;
  }
  outs() << format("      C Scope Table (%u records):\n", Count);
  for (uint32_t Index = 0; Index != Count; ++Index) {
    uint64_t Offset = 4 + uint64_t(Index) * 16;
    outs() << format("        Scope %u:\n", Index);
    uint32_t Begin =
        support::endian::read32le(Data.Contents.data() + Offset);
    uint32_t End =
        support::endian::read32le(Data.Contents.data() + Offset + 4);
    uint32_t Handler =
        support::endian::read32le(Data.Contents.data() + Offset + 8);
    uint32_t Target =
        support::endian::read32le(Data.Contents.data() + Offset + 12);
    printRISCVAddress(Data, "          Begin Address", Offset, Begin);
    printRISCVAddress(Data, "          End Address", Offset + 4, End);
    printRISCVAddress(Data, "          Handler Address", Offset + 8, Handler);
    printRISCVAddress(Data, "          Jump Target", Offset + 12, Target);
  }
}

static void printRISCVUnwindInfo(const COFFObjectFile *Obj,
                                 const RISCVLocatedData &Data,
                                 uint32_t FunctionLength, bool Relocatable) {
  using namespace RISCVWinEH;
  outs() << "  RVUW Unwind Info:\n";
  if (Data.Contents.size() < UnwindHeaderSize) {
    outs() << "    Validation Error: truncated RVUW header\n\n";
    return;
  }
  outs() << format("    Magic: 0x%08X\n",
                   support::endian::read32le(Data.Contents.data()))
         << format("    Header Size: %u\n",
                   support::endian::read16le(Data.Contents.data() + 4))
         << format("    Record Size: %u\n",
                   support::endian::read32le(Data.Contents.data() + 8))
         << format("    Flags: 0x%X\n",
                   support::endian::read32le(Data.Contents.data() + 12))
         << format("    Prologue End: 0x%X\n",
                   support::endian::read32le(Data.Contents.data() + 16))
         << format("    Establisher Frame Offset: %d\n",
                   static_cast<int32_t>(
                       support::endian::read32le(Data.Contents.data() + 20)))
         << format("    Prologue Code Slots: %u\n",
                   support::endian::read16le(Data.Contents.data() + 24))
         << format("    Epilogue Scope Count: %u\n",
                   support::endian::read16le(Data.Contents.data() + 26))
         << format("    Epilogue Code Slots: %u\n",
                   support::endian::read16le(Data.Contents.data() + 28))
         << format("    Required State: 0x%X\n",
                   support::endian::read16le(Data.Contents.data() + 30))
         << format("    Establisher Register: %u\n",
                   unsigned(Data.Contents[6]));

  Expected<DecodedUnwindInfo> Decoded =
      decodeUnwindInfo(Data.Contents, FunctionLength, Relocatable);
  if (!Decoded) {
    outs() << "    Validation Error: " << toString(Decoded.takeError())
           << "\n\n";
    return;
  }

  outs() << "    Prologue Codes:\n";
  for (const DecodedCode &Code : Decoded->PrologCodes)
    printRISCVCode(Code, "      ");
  outs() << "    Epilogue Scopes:\n";
  for (const DecodedEpilogScope &Scope : Decoded->EpilogScopes) {
    outs() << format("      [0x%X, 0x%X), slots %u..%u:\n", Scope.StartOffset,
                     Scope.EndOffset, Scope.FirstCodeSlot,
                     Scope.FirstCodeSlot + Scope.CodeSlots);
    for (const DecodedCode &Code : Scope.Codes)
      printRISCVCode(Code, "        ");
  }

  if (Decoded->HandlerInfo) {
    uint64_t TailOffset = Decoded->RecordSize - sizeof(Handler);
    bool IsCSpecificHandler = false;
    if (Relocatable && Data.Section) {
      SymbolRef HandlerSym;
      if (Error E = resolveSymbol(Data.Relocations, Data.Offset + TailOffset,
                                  HandlerSym)) {
        consumeError(std::move(E));
      } else if (Expected<StringRef> Name = HandlerSym.getName()) {
        IsCSpecificHandler = *Name == "__C_specific_handler";
      } else {
        consumeError(Name.takeError());
      }
    }
    printRISCVAddress(Data, "    Exception Handler", TailOffset,
                      Decoded->HandlerInfo->ExceptionHandlerRVA);
    printRISCVAddress(Data, "    Handler Data", TailOffset + 4,
                      Decoded->HandlerInfo->HandlerDataRVA);
    // Handler data is personality-specific. Decode it as a C scope table only
    // when the relocation identifies __C_specific_handler; C++ personalities
    // use an unrelated FuncInfo structure, and images may not retain enough
    // symbol information to distinguish the formats safely.
    if (IsCSpecificHandler) {
      Expected<RISCVLocatedData> HandlerData =
          locateRISCVObjectData(Obj, Data.Relocations,
                                Data.Offset + TailOffset + 4,
                                Decoded->HandlerInfo->HandlerDataRVA);
      if (HandlerData)
        printRISCVScopeTable(Obj, *HandlerData);
      else
        consumeError(HandlerData.takeError());
    }
  } else if (Decoded->Chained) {
    uint64_t TailOffset =
        Decoded->RecordSize - sizeof(RISCVWinEH::RuntimeFunction);
    outs() << "    Chained Runtime Function:\n";
    printRISCVAddress(Data, "      Begin Address", TailOffset, Decoded->Chained->BeginAddress);
    printRISCVAddress(Data, "      End Address", TailOffset + 4, Decoded->Chained->EndAddress);
    printRISCVAddress(Data, "      Unwind Data", TailOffset + 8, Decoded->Chained->UnwindData);
  }
  outs() << "\n";
}

static void printRISCVUnwindInfo(const COFFObjectFile *Obj) {
  bool Relocatable = !(Obj->getPE32Header() || Obj->getPE32PlusHeader());
  auto PrintTable = [&](ArrayRef<uint8_t> Contents, const coff_section *PData,
                        const std::vector<RelocationRef> &PDataRelocations) {
    if (Contents.size() % sizeof(RISCVWinEH::RuntimeFunction)) {
      WithColor::warning(errs())
          << "RISC-V64 .pdata size is not a multiple of 12\n";
      return;
    }
    RISCVLocatedData PDataLocation{Contents, Relocatable ? PData : nullptr,
                                   PDataRelocations, 0};

    for (uint64_t Offset = 0; Offset != Contents.size();
         Offset += sizeof(RISCVWinEH::RuntimeFunction)) {
      RISCVWinEH::RuntimeFunction Entry;
      Entry.BeginAddress = support::endian::read32le(Contents.data() + Offset);
      Entry.EndAddress =
          support::endian::read32le(Contents.data() + Offset + 4);
      Entry.UnwindData =
          support::endian::read32le(Contents.data() + Offset + 8);
      outs() << "RISC-V64 Function Table:\n";
      printRISCVAddress(PDataLocation, "  Begin Address", Offset,
                        Entry.BeginAddress);
      printRISCVAddress(PDataLocation, "  End Address", Offset + 4,
                        Entry.EndAddress);
      printRISCVAddress(PDataLocation, "  Unwind Data", Offset + 8,
                        Entry.UnwindData);

      uint32_t FunctionLength = std::numeric_limits<uint32_t>::max();
      if (!Relocatable) {
        uint32_t Begin = Entry.BeginAddress;
        uint32_t End = Entry.EndAddress;
        if ((Begin & 1) || (End & 1)) {
          outs() << "  Validation Error: RISC-V64 function addresses must be "
                    "2-byte aligned\n\n";
          continue;
        }
        if (End <= Begin) {
          outs() << "  Validation Error: RISC-V64 EndAddress must be greater "
                    "than BeginAddress\n\n";
          continue;
        }
        FunctionLength = End - Begin;
      }

      Expected<RISCVLocatedData> Data =
          Relocatable
              ? locateRISCVObjectData(Obj, PDataRelocations, Offset + 8,
                                      Entry.UnwindData)
              : locateRISCVImageData(Obj, Entry.UnwindData,
                                     RISCVWinEH::UnwindHeaderSize,
                                     "RISC-V64 RVUW record");
      if (!Data) {
        WithColor::warning(errs()) << toString(Data.takeError()) << "\n";
        continue;
      }
      printRISCVUnwindInfo(Obj, *Data, FunctionLength, Relocatable);
    }
  };

  if (!Relocatable) {
    const data_directory *Dir = Obj->getDataDirectory(COFF::EXCEPTION_TABLE);
    if (!Dir || !Dir->Size)
      return;
    ArrayRef<uint8_t> Contents;
    if (Error E = Obj->getRvaAndSizeAsBytes(
            Dir->RelativeVirtualAddress, Dir->Size, Contents,
            "RISC-V64 exception table")) {
      reportError(std::move(E), Obj->getFileName());
      return;
    }
    PrintTable(Contents, nullptr, {});
    return;
  }

  for (const SectionRef &SectionRef : Obj->sections()) {
    StringRef Name = unwrapOrError(SectionRef.getName(), Obj->getFileName());
    if (Name != ".pdata" && !Name.starts_with(".pdata$"))
      continue;
    const coff_section *PData = Obj->getCOFFSection(SectionRef);
    ArrayRef<uint8_t> Contents;
    if (Error E = Obj->getSectionContents(PData, Contents))
      reportError(std::move(E), Obj->getFileName());
    std::vector<RelocationRef> PDataRelocations;
    append_range(PDataRelocations, SectionRef.relocations());
    llvm::sort(PDataRelocations, isRelocAddressLess);
    PrintTable(Contents, PData, PDataRelocations);
  }
}

// Alpha, MIPS and PowerPC: NTUW records
// or NT 4.0 function tables.

static void printNTUWCode(NTRISCWinEH::Machine M,
                          const NTRISCWinEH::DecodedCode &Code,
                          StringRef Indent) {
  using namespace NTRISCWinEH;
  outs() << formatv("{0}+{1:X4}: {2}", Indent, Code.CodeOffset,
                    getOpcodeName(Code.Opcode));
  unsigned Opcode = getBaseOpcode(Code.Opcode);
  ListSeparator LS(", ");
  outs() << " ";
  if (directiveHasRegister(Opcode))
    outs() << LS << getRegisterName(M, getRegisterClass(Opcode), Code.Register);
  RegisterClass OperandClass = getOperandRegisterClass(Opcode);
  if (OperandClass != RegisterClass::None)
    outs() << LS << getRegisterName(M, OperandClass, Code.Operand);
  else if (directiveHasOperand(Opcode) &&
           (Opcode != UOP_ReturnFromGPR || Code.Operand))
    outs() << LS << Code.Operand;
  outs() << "\n";
}

static void printNTUWUnwindInfo(const COFFObjectFile *Obj,
                                NTRISCWinEH::Machine M,
                                const RISCVLocatedData &Data,
                                bool Relocatable) {
  using namespace NTRISCWinEH;
  outs() << "  NTUW Unwind Info:\n";
  Expected<DecodedUnwindInfo> Decoded =
      decodeUnwindInfo(M, Data.Contents, Relocatable);
  if (!Decoded) {
    outs() << "    Validation Error: " << toString(Decoded.takeError())
           << "\n\n";
    return;
  }
  outs() << format("    Record Size: %u\n", Decoded->RecordSize)
         << format("    Flags: 0x%X\n", Decoded->Flags)
         << format("    Function Length: 0x%X\n", Decoded->FunctionLength)
         << format("    Prologue End: 0x%X\n", Decoded->PrologEndOffset)
         << "    Establisher Frame: "
         << (Decoded->EstablisherRegister
                 ? getRegisterName(M, RegisterClass::GPR,
                                   Decoded->EstablisherRegister)
                 : std::string("CFA"))
         << format("%+d\n", Decoded->EstablisherFrameOffset)
         << format("    Required State: 0x%X\n", Decoded->RequiredState);
  outs() << "    Prologue Codes:\n";
  for (const DecodedCode &Code : Decoded->PrologCodes)
    printNTUWCode(M, Code, "      ");
  outs() << "    Epilogue Scopes:\n";
  for (const DecodedEpilogScope &Scope : Decoded->EpilogScopes) {
    outs() << format("      [0x%X, 0x%X):\n", Scope.StartOffset,
                     Scope.EndOffset);
    for (const DecodedCode &Code : Scope.Codes)
      printNTUWCode(M, Code, "        ");
  }
  if (Decoded->HandlerInfo) {
    uint64_t TailOffset = Decoded->RecordSize - HandlerSize;
    printRISCVAddress(Data, "    Exception Handler", TailOffset,
                      Decoded->HandlerInfo->first);
    printRISCVAddress(Data, "    Handler Data", TailOffset + 4,
                      Decoded->HandlerInfo->second);
  } else if (Decoded->Chained) {
    uint64_t TailOffset = Decoded->RecordSize - RuntimeFunctionSize;
    outs() << "    Chained Runtime Function:\n";
    printRISCVAddress(Data, "      Begin Address", TailOffset,
                      Decoded->Chained->first);
    printRISCVAddress(Data, "      Unwind Data", TailOffset + 4,
                      Decoded->Chained->second);
  } else if (Decoded->Legacy) {
    const LegacyEntry &E = *Decoded->Legacy;
    outs() << format("    Legacy Entry: Begin 0x%X, End 0x%X, Handler 0x%X, "
                     "Handler Data 0x%X, Prolog End 0x%X\n",
                     E.BeginAddress, E.EndAddress, E.ExceptionHandler,
                     E.HandlerData, E.PrologEndAddress);
  }
  outs() << "\n";
}

static void printNTLegacyTable(ArrayRef<uint8_t> Contents,
                               const RISCVLocatedData &PData) {
  using namespace NTRISCWinEH;
  for (uint64_t Offset = 0; Offset + LegacyEntrySize <= Contents.size();
       Offset += LegacyEntrySize) {
    static const char *const Labels[] = {
        "  Begin Address", "  End Address", "  Exception Handler",
        "  Handler Data", "  Prolog End Address"};
    outs() << "NT 4.0 Function Table:\n";
    for (unsigned I = 0; I != 5; ++I)
      printRISCVAddress(
          PData, Labels[I], Offset + I * 4,
          support::endian::read32le(Contents.data() + Offset + I * 4));
    outs() << "\n";
  }
}

static void printNTRISCUnwindInfo(const COFFObjectFile *Obj,
                                  NTRISCWinEH::Machine M) {
  using namespace NTRISCWinEH;
  bool Relocatable = !(Obj->getPE32Header() || Obj->getPE32PlusHeader());
  // An object marks NTUW with an absolute symbol; an image is classified by
  // its contents.
  bool ObjectIsNTUW = false;
  if (Relocatable) {
    for (const SymbolRef &Sym : Obj->symbols()) {
      if (Expected<StringRef> Name = Sym.getName())
        ObjectIsNTUW |= *Name == UnwindObjectMarker;
      else
        consumeError(Name.takeError());
    }
  }

  auto PrintTable = [&](ArrayRef<uint8_t> Contents, const coff_section *PData,
                        const std::vector<RelocationRef> &PDataRelocations) {
    RISCVLocatedData PDataLocation{Contents, Relocatable ? PData : nullptr,
                                   PDataRelocations, 0};

    bool IsNTUW = ObjectIsNTUW;
    if (!Relocatable) {
      TableFormat Format = classifyExceptionDirectory(
          Contents, [&](uint32_t RVA, uint32_t Size) {
            ArrayRef<uint8_t> Bytes;
            if (Error E = Obj->getRvaAndSizeAsBytes(RVA, Size, Bytes)) {
              consumeError(std::move(E));
              return ArrayRef<uint8_t>();
            }
            return Bytes;
          });
      if (Format == TableFormat::Invalid) {
        WithColor::warning(errs())
            << "the exception directory is neither NTUW nor NT 4.0\n";
        return;
      }
      IsNTUW = Format == TableFormat::NTUW;
    }
    if (!IsNTUW) {
      if (Obj->getMachine() == COFF::IMAGE_FILE_MACHINE_ALPHA64) {
        // AXP64's own function table format is not decoded.
        outs() << "AXP64 Function Table (not decoded)\n";
        return;
      }
      if (Contents.size() % LegacyEntrySize)
        WithColor::warning(errs())
            << "NT 4.0 .pdata size is not a multiple of 20\n";
      printNTLegacyTable(Contents, PDataLocation);
      return;
    }
    if (Contents.size() % RuntimeFunctionSize) {
      WithColor::warning(errs()) << "NTUW .pdata size is not a multiple of 8\n";
      return;
    }
    for (uint64_t Offset = 0; Offset != Contents.size();
         Offset += RuntimeFunctionSize) {
      uint32_t Begin = support::endian::read32le(Contents.data() + Offset);
      uint32_t UnwindData =
          support::endian::read32le(Contents.data() + Offset + 4);
      outs() << "NTUW Function Table:\n";
      printRISCVAddress(PDataLocation, "  Begin Address", Offset, Begin);
      printRISCVAddress(PDataLocation, "  Unwind Data", Offset + 4, UnwindData);
      if (UnwindData & PackedFlag) {
        Expected<DecodedUnwindInfo> Packed =
            decodePackedUnwindData(M, UnwindData);
        if (Packed)
          outs() << format("  Packed: Frameless, Function Length: 0x%X\n\n",
                           Packed->FunctionLength);
        else
          outs() << "  Validation Error: " << toString(Packed.takeError())
                 << "\n\n";
        continue;
      }
      Expected<RISCVLocatedData> Data =
          Relocatable ? locateRISCVObjectData(Obj, PDataRelocations, Offset + 4,
                                              UnwindData)
                      : locateRISCVImageData(Obj, UnwindData, UnwindHeaderSize,
                                             "NTUW record");
      if (!Data) {
        WithColor::warning(errs()) << toString(Data.takeError()) << "\n";
        continue;
      }
      printNTUWUnwindInfo(Obj, M, *Data, Relocatable);
    }
  };

  if (!Relocatable) {
    const data_directory *Dir = Obj->getDataDirectory(COFF::EXCEPTION_TABLE);
    if (!Dir || !Dir->Size)
      return;
    ArrayRef<uint8_t> Contents;
    if (Error E = Obj->getRvaAndSizeAsBytes(
            Dir->RelativeVirtualAddress, Dir->Size, Contents,
            "NT RISC exception table")) {
      reportError(std::move(E), Obj->getFileName());
      return;
    }
    PrintTable(Contents, nullptr, {});
    return;
  }

  for (const SectionRef &SectionRef : Obj->sections()) {
    StringRef Name = unwrapOrError(SectionRef.getName(), Obj->getFileName());
    if (Name != ".pdata" && !Name.starts_with(".pdata$"))
      continue;
    const coff_section *PData = Obj->getCOFFSection(SectionRef);
    ArrayRef<uint8_t> Contents;
    if (Error E = Obj->getSectionContents(PData, Contents))
      reportError(std::move(E), Obj->getFileName());
    std::vector<RelocationRef> PDataRelocations;
    append_range(PDataRelocations, SectionRef.relocations());
    llvm::sort(PDataRelocations, isRelocAddressLess);
    PrintTable(Contents, PData, PDataRelocations);
  }
}

static void printIA64UnwindInfoBlock(const COFFObjectFile *Obj,
                                     const RISCVLocatedData &Data,
                                     bool Relocatable) {
  using namespace IA64Unwind;
  outs() << "  IA-64 Unwind Info:\n";

  Expected<UnwindHeader> HdrOrErr = parseWinUnwindHeader(Data.Contents);
  if (!HdrOrErr) {
    outs() << "    Validation Error: " << toString(HdrOrErr.takeError())
           << "\n\n";
    return;
  }

  const UnwindHeader &Hdr = *HdrOrErr;
  outs() << formatv("    Version: {0}\n", unsigned(Hdr.Version))
         << formatv("    Flags: 0x{0:X} ({1})\n", unsigned(Hdr.Flags),
                    formatFlags(Hdr.Flags))
         << formatv("    Data Length: {0} qwords ({1} bytes)\n",
                    Hdr.LengthQwords, Hdr.descriptorByteSize());

  uint64_t DescBytes = Hdr.descriptorByteSize();
  if (UnwindHeaderSize + DescBytes > Data.Contents.size()) {
    outs() << "    Validation Error: IA-64 unwind descriptor payload is "
              "truncated\n\n";
    return;
  }

  ArrayRef<uint8_t> DescSlice =
      Data.Contents.slice(UnwindHeaderSize, static_cast<size_t>(DescBytes));
  uint32_t PaddingBytes = 0;
  Expected<SmallVector<DecodedDescriptor, 16>> DescsOrErr =
      parseSCRAUnwindDescriptors(DescSlice, &PaddingBytes);
  if (!DescsOrErr) {
    outs() << "    Validation Error: " << toString(DescsOrErr.takeError())
           << "\n";
  } else {
    outs() << "    Unwind Descriptors:\n";
    for (const DecodedDescriptor &D : *DescsOrErr)
      outs() << format("      0x%02X: %s\n", D.Offset,
                       formatDescriptor(D).c_str());
    if (PaddingBytes)
      outs() << format("      (%u zero padding bytes)\n", PaddingBytes);
  }

  if (Hdr.hasHandler()) {
    uint64_t HandlerOff = UnwindHeaderSize + DescBytes;
    if (HandlerOff + 4 > Data.Contents.size()) {
      outs() << "    Validation Error: IA-64 exception handler RVA is "
                "truncated\n\n";
      return;
    }
    uint32_t HandlerRVA =
        support::endian::read32le(Data.Contents.data() + HandlerOff);
    bool IsCSpecificHandler = false;
    if (Relocatable && Data.Section) {
      SymbolRef HandlerSym;
      if (Error E = resolveSymbol(Data.Relocations, Data.Offset + HandlerOff,
                                  HandlerSym)) {
        consumeError(std::move(E));
      } else if (Expected<StringRef> Name = HandlerSym.getName()) {
        IsCSpecificHandler = *Name == "__C_specific_handler";
      } else {
        consumeError(Name.takeError());
      }
    }
    printRISCVAddress(Data, "    Exception Handler", HandlerOff, HandlerRVA);
    if (HandlerOff + 8 <= Data.Contents.size()) {
      uint32_t HandlerDataVal =
          support::endian::read32le(Data.Contents.data() + HandlerOff + 4);
      printRISCVAddress(Data, "    Exception Handler Data", HandlerOff + 4,
                        HandlerDataVal);
      if (IsCSpecificHandler) {
        Expected<RISCVLocatedData> ScopeData = locateRISCVObjectData(
            Obj, Data.Relocations, Data.Offset + HandlerOff + 4,
            HandlerDataVal);
        if (ScopeData)
          printRISCVScopeTable(Obj, *ScopeData);
        else
          consumeError(ScopeData.takeError());
      }
    }
  }
  outs() << "\n";
}

static void printIA64UnwindInfo(const COFFObjectFile *Obj) {
  using namespace IA64Unwind;
  bool Relocatable = !(Obj->getPE32Header() || Obj->getPE32PlusHeader());

  auto PrintTable = [&](ArrayRef<uint8_t> Contents, const coff_section *PData,
                        const std::vector<RelocationRef> &PDataRelocations) {
    if (Contents.size() % WinRuntimeFunctionSize != 0) {
      WithColor::warning(errs())
          << "IA-64 .pdata size is not a multiple of 12\n";
      return;
    }
    RISCVLocatedData PDataLocation{Contents, Relocatable ? PData : nullptr,
                                   PDataRelocations, 0};

    for (uint64_t Offset = 0; Offset != Contents.size();
         Offset += WinRuntimeFunctionSize) {
      uint32_t BeginAddress =
          support::endian::read32le(Contents.data() + Offset);
      uint32_t EndAddress =
          support::endian::read32le(Contents.data() + Offset + 4);
      uint32_t UnwindInfoAddress =
          support::endian::read32le(Contents.data() + Offset + 8);

      if (!Relocatable && BeginAddress == 0 && EndAddress == 0 &&
          UnwindInfoAddress == 0)
        continue;

      outs() << "IA-64 Function Table:\n";
      printRISCVAddress(PDataLocation, "  Start Address", Offset, BeginAddress);
      printRISCVAddress(PDataLocation, "  End Address", Offset + 4, EndAddress);
      printRISCVAddress(PDataLocation, "  Unwind Info Address", Offset + 8,
                        UnwindInfoAddress);

      Expected<RISCVLocatedData> Data =
          Relocatable
              ? locateRISCVObjectData(Obj, PDataRelocations, Offset + 8,
                                      UnwindInfoAddress)
              : locateRISCVImageData(Obj, UnwindInfoAddress, UnwindHeaderSize,
                                     "IA-64 unwind record");
      if (!Data) {
        WithColor::warning(errs()) << toString(Data.takeError()) << "\n";
        continue;
      }
      printIA64UnwindInfoBlock(Obj, *Data, Relocatable);
    }
  };

  if (!Relocatable) {
    const data_directory *Dir = Obj->getDataDirectory(COFF::EXCEPTION_TABLE);
    if (Dir && Dir->Size) {
      ArrayRef<uint8_t> Contents;
      if (Error E = Obj->getRvaAndSizeAsBytes(
              Dir->RelativeVirtualAddress, Dir->Size, Contents,
              "IA-64 exception table")) {
        reportError(std::move(E), Obj->getFileName());
        return;
      }
      PrintTable(Contents, nullptr, {});
      return;
    }
  }

  for (const SectionRef &SectionRef : Obj->sections()) {
    StringRef Name = unwrapOrError(SectionRef.getName(), Obj->getFileName());
    if (Name != ".pdata" && !Name.starts_with(".pdata$"))
      continue;
    const coff_section *PData = Obj->getCOFFSection(SectionRef);
    ArrayRef<uint8_t> Contents;
    if (Error E = Obj->getSectionContents(PData, Contents)) {
      reportError(std::move(E), Obj->getFileName());
      continue;
    }
    std::vector<RelocationRef> PDataRelocations;
    append_range(PDataRelocations, SectionRef.relocations());
    llvm::sort(PDataRelocations, isRelocAddressLess);
    PrintTable(Contents, PData, PDataRelocations);
  }
}

} // namespace

void objdump::printCOFFUnwindInfo(const COFFObjectFile *Obj) {
  if (Obj->getMachine() == COFF::IMAGE_FILE_MACHINE_IA64) {
    printIA64UnwindInfo(Obj);
    return;
  }
  if (Obj->getMachine() == COFF::IMAGE_FILE_MACHINE_RISCV64) {
    printRISCVUnwindInfo(Obj);
    return;
  }
  if (std::optional<NTRISCWinEH::Machine> M =
          NTRISCWinEH::getMachine(Obj->getMachine())) {
    printNTRISCUnwindInfo(Obj, *M);
    return;
  }
  if (Obj->getMachine() != COFF::IMAGE_FILE_MACHINE_AMD64) {
    WithColor::error(errs(), "llvm-objdump")
        << "unsupported image machine type "
           "(currently only AMD64 is supported).\n";
    return;
  }

  std::vector<RelocationRef> Rels;
  const RuntimeFunction *RFStart;
  int NumRFs;
  if (!getPDataSection(Obj, Rels, RFStart, NumRFs))
    return;
  ArrayRef<RuntimeFunction> RFs(RFStart, NumRFs);

  bool IsExecutable = Rels.empty();
  if (IsExecutable) {
    for (const RuntimeFunction &RF : RFs)
      printRuntimeFunction(Obj, RF);
    return;
  }

  for (const RuntimeFunction &RF : RFs) {
    uint64_t SectionOffset =
        std::distance(RFs.begin(), &RF) * sizeof(RuntimeFunction);
    printRuntimeFunctionRels(Obj, RF, SectionOffset, Rels);
  }
}

void COFFDumper::printPrivateHeaders() {
  COFFDumper CD(Obj);
  const uint16_t Cha = Obj.getCharacteristics();
  outs() << "Characteristics 0x" << Twine::utohexstr(Cha) << '\n';
#define FLAG(F, Name)                                                          \
  if (Cha & F)                                                                 \
    outs() << '\t' << Name << '\n';
  FLAG(COFF::IMAGE_FILE_RELOCS_STRIPPED, "relocations stripped");
  FLAG(COFF::IMAGE_FILE_EXECUTABLE_IMAGE, "executable");
  FLAG(COFF::IMAGE_FILE_LINE_NUMS_STRIPPED, "line numbers stripped");
  FLAG(COFF::IMAGE_FILE_LOCAL_SYMS_STRIPPED, "symbols stripped");
  FLAG(COFF::IMAGE_FILE_LARGE_ADDRESS_AWARE, "large address aware");
  FLAG(COFF::IMAGE_FILE_BYTES_REVERSED_LO, "little endian");
  FLAG(COFF::IMAGE_FILE_32BIT_MACHINE, "32 bit words");
  FLAG(COFF::IMAGE_FILE_DEBUG_STRIPPED, "debugging information removed");
  FLAG(COFF::IMAGE_FILE_REMOVABLE_RUN_FROM_SWAP,
       "copy to swap file if on removable media");
  FLAG(COFF::IMAGE_FILE_NET_RUN_FROM_SWAP,
       "copy to swap file if on network media");
  FLAG(COFF::IMAGE_FILE_SYSTEM, "system file");
  FLAG(COFF::IMAGE_FILE_DLL, "DLL");
  FLAG(COFF::IMAGE_FILE_UP_SYSTEM_ONLY, "run only on uniprocessor machine");
  FLAG(COFF::IMAGE_FILE_BYTES_REVERSED_HI, "big endian");
#undef FLAG

  // TODO Support PE_IMAGE_DEBUG_TYPE_REPRO.
  // Since ctime(3) returns a 26 character string of the form:
  // "Sun Sep 16 01:03:52 1973\n\0"
  // just print 24 characters.
  const time_t Timestamp = Obj.getTimeDateStamp();
  outs() << format("\nTime/Date               %.24s\n", ctime(&Timestamp));

  if (const pe32_header *Hdr = Obj.getPE32Header())
    CD.printPEHeader<pe32_header>(*Hdr);
  else if (const pe32plus_header *Hdr = Obj.getPE32PlusHeader())
    CD.printPEHeader<pe32plus_header>(*Hdr);

  printTLSDirectory(&Obj);
  printLoadConfiguration(&Obj);
  printImportTables(&Obj);
  printExportTable(&Obj);
}

void objdump::printCOFFSymbolTable(const object::COFFImportFile &i) {
  unsigned Index = 0;
  bool IsCode = i.getCOFFImportHeader()->getType() == COFF::IMPORT_CODE;

  for (const object::BasicSymbolRef &Sym : i.symbols()) {
    std::string Name;
    raw_string_ostream NS(Name);

    cantFail(Sym.printName(NS));

    outs() << "[" << format("%2d", Index) << "]"
           << "(sec " << format("%2d", 0) << ")"
           << "(fl 0x00)" // Flag bits, which COFF doesn't have.
           << "(ty " << format("%3x", (IsCode && Index) ? 32 : 0) << ")"
           << "(scl " << format("%3x", 0) << ") "
           << "(nx " << 0 << ") "
           << "0x" << format("%08x", 0) << " " << Name << '\n';

    ++Index;
  }
}

void objdump::printCOFFSymbolTable(const COFFObjectFile &coff) {
  for (unsigned SI = 0, SE = coff.getNumberOfSymbols(); SI != SE; ++SI) {
    Expected<COFFSymbolRef> Symbol = coff.getSymbol(SI);
    if (!Symbol)
      reportError(Symbol.takeError(), coff.getFileName());

    Expected<StringRef> NameOrErr = coff.getSymbolName(*Symbol);
    if (!NameOrErr)
      reportError(NameOrErr.takeError(), coff.getFileName());
    StringRef Name = *NameOrErr;

    outs() << "[" << format("%2d", SI) << "]"
           << "(sec " << format("%2d", int(Symbol->getSectionNumber())) << ")"
           << "(fl 0x00)" // Flag bits, which COFF doesn't have.
           << "(ty " << format("%3x", unsigned(Symbol->getType())) << ")"
           << "(scl " << format("%3x", unsigned(Symbol->getStorageClass()))
           << ") "
           << "(nx " << unsigned(Symbol->getNumberOfAuxSymbols()) << ") "
           << "0x" << format("%08x", unsigned(Symbol->getValue())) << " "
           << Name;
    if (Demangle && Name.starts_with("?")) {
      int Status = -1;
      char *DemangledSymbol = microsoftDemangle(Name, nullptr, &Status);

      if (Status == 0 && DemangledSymbol) {
        outs() << " (" << StringRef(DemangledSymbol) << ")";
        std::free(DemangledSymbol);
      } else {
        outs() << " (invalid mangled name)";
      }
    }
    outs() << "\n";

    for (unsigned AI = 0, AE = Symbol->getNumberOfAuxSymbols(); AI < AE; ++AI, ++SI) {
      if (Symbol->isSectionDefinition()) {
        const coff_aux_section_definition *asd;
        if (Error E =
                coff.getAuxSymbol<coff_aux_section_definition>(SI + 1, asd))
          reportError(std::move(E), coff.getFileName());

        int32_t AuxNumber = asd->getNumber(Symbol->isBigObj());

        outs() << "AUX "
               << format("scnlen 0x%x nreloc %d nlnno %d checksum 0x%x "
                         , unsigned(asd->Length)
                         , unsigned(asd->NumberOfRelocations)
                         , unsigned(asd->NumberOfLinenumbers)
                         , unsigned(asd->CheckSum))
               << format("assoc %d comdat %d\n"
                         , unsigned(AuxNumber)
                         , unsigned(asd->Selection));
      } else if (Symbol->isFileRecord()) {
        const char *FileName;
        if (Error E = coff.getAuxSymbol<char>(SI + 1, FileName))
          reportError(std::move(E), coff.getFileName());

        StringRef Name(FileName, Symbol->getNumberOfAuxSymbols() *
                                     coff.getSymbolTableEntrySize());
        outs() << "AUX " << Name.rtrim(StringRef("\0", 1))  << '\n';

        SI = SI + Symbol->getNumberOfAuxSymbols();
        break;
      } else if (Symbol->isWeakExternal()) {
        const coff_aux_weak_external *awe;
        if (Error E = coff.getAuxSymbol<coff_aux_weak_external>(SI + 1, awe))
          reportError(std::move(E), coff.getFileName());

        outs() << "AUX " << format("indx %d srch %d\n",
                                   static_cast<uint32_t>(awe->TagIndex),
                                   static_cast<uint32_t>(awe->Characteristics));
      } else {
        outs() << "AUX Unknown\n";
      }
    }
  }
}
