//===- COFFImportFile.cpp - COFF short import file implementation ---------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file defines the writeImportLibrary function.
//
//===----------------------------------------------------------------------===//

#include "llvm/Object/COFFImportFile.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/ArchiveWriter.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace llvm::COFF;
using namespace llvm::object;
using namespace llvm;

namespace llvm {
namespace object {

StringRef COFFImportFile::getFileFormatName() const {
  switch (getMachine()) {
  case COFF::IMAGE_FILE_MACHINE_ALPHA:
    return "COFF-import-file-Alpha";
  case COFF::IMAGE_FILE_MACHINE_ALPHA64:
    return "COFF-import-file-Alpha64";
  case COFF::IMAGE_FILE_MACHINE_I386:
    return "COFF-import-file-i386";
  case COFF::IMAGE_FILE_MACHINE_AMD64:
    return "COFF-import-file-x86-64";
  case COFF::IMAGE_FILE_MACHINE_IA64:
    return "COFF-import-file-IA64";
  case COFF::IMAGE_FILE_MACHINE_ARMNT:
    return "COFF-import-file-ARM";
  case COFF::IMAGE_FILE_MACHINE_ARM64:
    return "COFF-import-file-ARM64";
  case COFF::IMAGE_FILE_MACHINE_ARM64EC:
    return "COFF-import-file-ARM64EC";
  case COFF::IMAGE_FILE_MACHINE_ARM64X:
    return "COFF-import-file-ARM64X";
  case COFF::IMAGE_FILE_MACHINE_R4000:
    return "COFF-import-file-MIPS";
  case COFF::IMAGE_FILE_MACHINE_POWERPC:
    return "COFF-import-file-PowerPC";
  case COFF::IMAGE_FILE_MACHINE_RISCV64:
    return "COFF-import-file-riscv64";
  default:
    return "COFF-import-file-<unknown arch>";
  }
}

static StringRef applyNameType(ImportNameType Type, StringRef name,
                               bool isX86) {
  auto ltrim1 = [](StringRef s, StringRef chars) {
    return !s.empty() && chars.contains(s[0]) ? s.substr(1) : s;
  };
  // Like link.exe, only strip a leading underscore (the C decoration) on x86.
  StringRef prefixes = isX86 ? "?@_" : "?@";

  switch (Type) {
  case IMPORT_NAME_NOPREFIX:
    name = ltrim1(name, prefixes);
    break;
  case IMPORT_NAME_UNDECORATE:
    name = ltrim1(name, prefixes);
    name = name.substr(0, name.find('@'));
    break;
  default:
    break;
  }
  return name;
}

StringRef COFFImportFile::getExportName() const {
  const coff_import_header *hdr = getCOFFImportHeader();
  StringRef name = Data.getBuffer().substr(sizeof(*hdr)).split('\0').first;

  switch (hdr->getNameType()) {
  case IMPORT_ORDINAL:
    name = "";
    break;
  case IMPORT_NAME_NOPREFIX:
  case IMPORT_NAME_UNDECORATE:
    name = applyNameType(static_cast<ImportNameType>(hdr->getNameType()), name,
                         hdr->Machine == COFF::IMAGE_FILE_MACHINE_I386);
    break;
  case IMPORT_NAME_EXPORTAS: {
    // Skip DLL name
    name = Data.getBuffer().substr(sizeof(*hdr) + name.size() + 1);
    name = name.split('\0').second.split('\0').first;
    break;
  }
  default:
    break;
  }

  return name;
}

Error COFFImportFile::printSymbolName(raw_ostream &OS, DataRefImpl Symb) const {
  switch (Symb.p) {
  case ImpSymbol:
    OS << "__imp_";
    break;
  case ECAuxSymbol:
    if (getMachine() == COFF::IMAGE_FILE_MACHINE_POWERPC)
      OS << "..";
    else if (getMachine() == COFF::IMAGE_FILE_MACHINE_IA64)
      OS << ".";
    else
      OS << "__imp_aux_";
    break;
  }
  const char *Name = Data.getBufferStart() + sizeof(coff_import_header);
  if (Symb.p != ECThunkSymbol && COFF::isArm64EC(getMachine())) {
    if (std::optional<std::string> DemangledName =
            getArm64ECDemangledFunctionName(Name)) {
      OS << StringRef(*DemangledName);
      return Error::success();
    }
  }
  OS << StringRef(Name);
  return Error::success();
}

static uint16_t getImgRelRelocation(MachineTypes Machine) {
  switch (Machine) {
  default:
    llvm_unreachable("unsupported machine");
  case IMAGE_FILE_MACHINE_ALPHA:
  case IMAGE_FILE_MACHINE_ALPHA64:
    return IMAGE_REL_ALPHA_REFLONGNB;
  case IMAGE_FILE_MACHINE_AMD64:
    return IMAGE_REL_AMD64_ADDR32NB;
  case IMAGE_FILE_MACHINE_ARMNT:
    return IMAGE_REL_ARM_ADDR32NB;
  case IMAGE_FILE_MACHINE_ARM64:
  case IMAGE_FILE_MACHINE_ARM64EC:
  case IMAGE_FILE_MACHINE_ARM64X:
    return IMAGE_REL_ARM64_ADDR32NB;
  case IMAGE_FILE_MACHINE_I386:
    return IMAGE_REL_I386_DIR32NB;
  case IMAGE_FILE_MACHINE_IA64:
    return IMAGE_REL_IA64_DIR32NB;
  case IMAGE_FILE_MACHINE_R4000:
    return IMAGE_REL_MIPS_REFWORDNB;
  case IMAGE_FILE_MACHINE_POWERPC:
    return IMAGE_REL_PPC_ADDR32NB;
  case IMAGE_FILE_MACHINE_RISCV64:
    return IMAGE_REL_RISCV64_ADDR32NB;
  }
}

template <class T> static void append(std::vector<uint8_t> &B, const T &Data) {
  size_t S = B.size();
  B.resize(S + sizeof(T));
  memcpy(&B[S], &Data, sizeof(T));
}

void writeCOFFStringTable(std::vector<uint8_t> &B,
                          ArrayRef<const std::string_view> Strings) {
  // The COFF string table consists of a 4-byte value which is the size of the
  // table, including the length field itself.  This value is followed by the
  // string content itself, which is an array of null-terminated C-style
  // strings.  The termination is important as they are referenced to by offset
  // by the symbol entity in the file format.

  size_t Pos = B.size();
  size_t Offset = B.size();

  // Reserve space for the 4-byte length field; even an empty COFF string table
  // must emit its 4-byte length field (value 4).
  Pos += sizeof(uint32_t);
  B.resize(Pos);

  for (const auto &S : Strings) {
    B.resize(Pos + S.length() + 1);
    llvm::copy(S, std::next(B.begin(), Pos));
    B[Pos + S.length()] = 0;
    Pos += S.length() + 1;
  }

  // Backfill the length of the table now that it has been computed.
  support::ulittle32_t Length(B.size() - Offset);
  support::endian::write32le(&B[Offset], Length);
}

static ImportNameType getNameType(StringRef Sym, StringRef ExtName,
                                  MachineTypes Machine, bool MinGW) {
  // A decorated stdcall function in MSVC is exported with the
  // type IMPORT_NAME, and the exported function name includes the
  // the leading underscore. In MinGW on the other hand, a decorated
  // stdcall function still omits the underscore (IMPORT_NAME_NOPREFIX).
  // See the comment in isDecorated in COFFModuleDefinition.cpp for more
  // details.
  if (ExtName.starts_with("_") && ExtName.contains('@') && !MinGW)
    return IMPORT_NAME;
  if (Sym != ExtName)
    return IMPORT_NAME_UNDECORATE;
  if (Machine == IMAGE_FILE_MACHINE_I386 && Sym.starts_with("_"))
    return IMPORT_NAME_NOPREFIX;
  return IMPORT_NAME;
}

static Expected<std::string> replace(StringRef S, StringRef From,
                                     StringRef To) {
  size_t Pos = S.find(From);

  // From and To may be mangled, but substrings in S may not.
  if (Pos == StringRef::npos && From.starts_with("_") && To.starts_with("_")) {
    From = From.substr(1);
    To = To.substr(1);
    Pos = S.find(From);
  }

  if (Pos == StringRef::npos) {
    return make_error<StringError>(
      StringRef(Twine(S + ": replacing '" + From +
        "' with '" + To + "' failed").str()), object_error::parse_failed);
  }

  return (Twine(S.substr(0, Pos)) + To + S.substr(Pos + From.size())).str();
}

namespace {
// This class constructs various small object files necessary to support linking
// symbols imported from a DLL.  The contents are pretty strictly defined and
// nearly entirely static.  The details of the structures files are defined in
// WINNT.h and the PE/COFF specification.
class ObjectFactory {
  using u16 = support::ulittle16_t;
  using u32 = support::ulittle32_t;
  MachineTypes NativeMachine;
  BumpPtrAllocator Alloc;
  StringRef ImportName;
  StringRef Library;
  std::string ImportDescriptorSymbolName;
  std::string NullThunkSymbolName;

public:
  ObjectFactory(StringRef S, MachineTypes M)
      : NativeMachine(M), ImportName(S), Library(llvm::sys::path::stem(S)),
        ImportDescriptorSymbolName((ImportDescriptorPrefix + Library).str()),
        NullThunkSymbolName(
            (NullThunkDataPrefix + Library + NullThunkDataSuffix).str()) {}

  // Creates an Import Descriptor.  This is a small object file which contains a
  // reference to the terminators and contains the library name (entry) for the
  // import name table.  It will force the linker to construct the necessary
  // structure to import symbols from the DLL.
  NewArchiveMember createImportDescriptor(std::vector<uint8_t> &Buffer);

  // Creates a NULL import descriptor.  This is a small object file whcih
  // contains a NULL import descriptor.  It is used to terminate the imports
  // from a specific DLL.
  NewArchiveMember createNullImportDescriptor(std::vector<uint8_t> &Buffer);

  // Create a NULL Thunk Entry.  This is a small object file which contains a
  // NULL Import Address Table entry and a NULL Import Lookup Table Entry.  It
  // is used to terminate the IAT and ILT.
  NewArchiveMember createNullThunk(std::vector<uint8_t> &Buffer);

  // Create a short import file which is described in PE/COFF spec 7. Import
  // Library Format.
  NewArchiveMember createShortImport(StringRef Sym, uint16_t Ordinal,
                                     ImportType Type, ImportNameType NameType,
                                     StringRef ExportName,
                                     MachineTypes Machine);

  // Create a weak external file which is described in PE/COFF Aux Format 3.
  // Prefix is prepended to both names, e.g. "__imp_" for the IAT slot alias.
  NewArchiveMember createWeakExternal(StringRef Sym, StringRef Weak,
                                      StringRef Prefix, MachineTypes Machine);

  bool is64Bit() const { return COFF::is64Bit(NativeMachine); }
};
} // namespace

NewArchiveMember
ObjectFactory::createImportDescriptor(std::vector<uint8_t> &Buffer) {
  const uint32_t NumberOfSections = 2;
  const uint32_t NumberOfSymbols = 7;
  const uint32_t NumberOfRelocations = 3;

  // COFF Header
  coff_file_header Header{
      u16(NativeMachine),
      u16(NumberOfSections),
      u32(0),
      u32(sizeof(Header) + (NumberOfSections * sizeof(coff_section)) +
          // .idata$2
          sizeof(coff_import_directory_table_entry) +
          NumberOfRelocations * sizeof(coff_relocation) +
          // .idata$4
          (ImportName.size() + 1)),
      u32(NumberOfSymbols),
      u16(0),
      u16(is64Bit() ? C_Invalid : IMAGE_FILE_32BIT_MACHINE),
  };
  append(Buffer, Header);

  // Section Header Table
  const coff_section SectionTable[NumberOfSections] = {
      {{'.', 'i', 'd', 'a', 't', 'a', '$', '2'},
       u32(0),
       u32(0),
       u32(sizeof(coff_import_directory_table_entry)),
       u32(sizeof(coff_file_header) + NumberOfSections * sizeof(coff_section)),
       u32(sizeof(coff_file_header) + NumberOfSections * sizeof(coff_section) +
           sizeof(coff_import_directory_table_entry)),
       u32(0),
       u16(NumberOfRelocations),
       u16(0),
       u32(IMAGE_SCN_ALIGN_4BYTES | IMAGE_SCN_CNT_INITIALIZED_DATA |
           IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE)},
      {{'.', 'i', 'd', 'a', 't', 'a', '$', '6'},
       u32(0),
       u32(0),
       u32(ImportName.size() + 1),
       u32(sizeof(coff_file_header) + NumberOfSections * sizeof(coff_section) +
           sizeof(coff_import_directory_table_entry) +
           NumberOfRelocations * sizeof(coff_relocation)),
       u32(0),
       u32(0),
       u16(0),
       u16(0),
       u32(IMAGE_SCN_ALIGN_2BYTES | IMAGE_SCN_CNT_INITIALIZED_DATA |
           IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE)},
  };
  append(Buffer, SectionTable);

  // .idata$2
  const coff_import_directory_table_entry ImportDescriptor{
      u32(0), u32(0), u32(0), u32(0), u32(0),
  };
  append(Buffer, ImportDescriptor);

  const coff_relocation RelocationTable[NumberOfRelocations] = {
      {u32(offsetof(coff_import_directory_table_entry, NameRVA)), u32(2),
       u16(getImgRelRelocation(NativeMachine))},
      {u32(offsetof(coff_import_directory_table_entry, ImportLookupTableRVA)),
       u32(3), u16(getImgRelRelocation(NativeMachine))},
      {u32(offsetof(coff_import_directory_table_entry, ImportAddressTableRVA)),
       u32(4), u16(getImgRelRelocation(NativeMachine))},
  };
  append(Buffer, RelocationTable);

  // .idata$6
  auto S = Buffer.size();
  Buffer.resize(S + ImportName.size() + 1);
  memcpy(&Buffer[S], ImportName.data(), ImportName.size());
  Buffer[S + ImportName.size()] = '\0';

  // Symbol Table
  coff_symbol16 SymbolTable[NumberOfSymbols] = {
      {{{0, 0, 0, 0, 0, 0, 0, 0}},
       u32(0),
       u16(1),
       u16(0),
       IMAGE_SYM_CLASS_EXTERNAL,
       0},
      {{{'.', 'i', 'd', 'a', 't', 'a', '$', '2'}},
       u32(0),
       u16(1),
       u16(0),
       IMAGE_SYM_CLASS_SECTION,
       0},
      {{{'.', 'i', 'd', 'a', 't', 'a', '$', '6'}},
       u32(0),
       u16(2),
       u16(0),
       IMAGE_SYM_CLASS_STATIC,
       0},
      {{{'.', 'i', 'd', 'a', 't', 'a', '$', '4'}},
       u32(0),
       u16(0),
       u16(0),
       IMAGE_SYM_CLASS_SECTION,
       0},
      {{{'.', 'i', 'd', 'a', 't', 'a', '$', '5'}},
       u32(0),
       u16(0),
       u16(0),
       IMAGE_SYM_CLASS_SECTION,
       0},
      {{{0, 0, 0, 0, 0, 0, 0, 0}},
       u32(0),
       u16(0),
       u16(0),
       IMAGE_SYM_CLASS_EXTERNAL,
       0},
      {{{0, 0, 0, 0, 0, 0, 0, 0}},
       u32(0),
       u16(0),
       u16(0),
       IMAGE_SYM_CLASS_EXTERNAL,
       0},
  };
  // TODO: Name.Offset.Offset here and in the all similar places below
  // suggests a names refactoring. Maybe StringTableOffset.Value?
  SymbolTable[0].Name.Offset.Offset =
      sizeof(uint32_t);
  SymbolTable[5].Name.Offset.Offset =
      sizeof(uint32_t) + ImportDescriptorSymbolName.length() + 1;
  SymbolTable[6].Name.Offset.Offset =
      sizeof(uint32_t) + ImportDescriptorSymbolName.length() + 1 +
      NullImportDescriptorSymbolName.length() + 1;
  append(Buffer, SymbolTable);

  // String Table
  writeCOFFStringTable(Buffer,
                       {ImportDescriptorSymbolName,
                        NullImportDescriptorSymbolName, NullThunkSymbolName});

  StringRef F{reinterpret_cast<const char *>(Buffer.data()), Buffer.size()};
  return {MemoryBufferRef(F, ImportName)};
}

NewArchiveMember
ObjectFactory::createNullImportDescriptor(std::vector<uint8_t> &Buffer) {
  const uint32_t NumberOfSections = 1;
  const uint32_t NumberOfSymbols = 1;

  // COFF Header
  coff_file_header Header{
      u16(NativeMachine),
      u16(NumberOfSections),
      u32(0),
      u32(sizeof(Header) + (NumberOfSections * sizeof(coff_section)) +
          // .idata$3
          sizeof(coff_import_directory_table_entry)),
      u32(NumberOfSymbols),
      u16(0),
      u16(is64Bit() ? C_Invalid : IMAGE_FILE_32BIT_MACHINE),
  };
  append(Buffer, Header);

  // Section Header Table
  const coff_section SectionTable[NumberOfSections] = {
      {{'.', 'i', 'd', 'a', 't', 'a', '$', '3'},
       u32(0),
       u32(0),
       u32(sizeof(coff_import_directory_table_entry)),
       u32(sizeof(coff_file_header) +
           (NumberOfSections * sizeof(coff_section))),
       u32(0),
       u32(0),
       u16(0),
       u16(0),
       u32(IMAGE_SCN_ALIGN_4BYTES | IMAGE_SCN_CNT_INITIALIZED_DATA |
           IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE)},
  };
  append(Buffer, SectionTable);

  // .idata$3
  const coff_import_directory_table_entry ImportDescriptor{
      u32(0), u32(0), u32(0), u32(0), u32(0),
  };
  append(Buffer, ImportDescriptor);

  // Symbol Table
  coff_symbol16 SymbolTable[NumberOfSymbols] = {
      {{{0, 0, 0, 0, 0, 0, 0, 0}},
       u32(0),
       u16(1),
       u16(0),
       IMAGE_SYM_CLASS_EXTERNAL,
       0},
  };
  SymbolTable[0].Name.Offset.Offset = sizeof(uint32_t);
  append(Buffer, SymbolTable);

  // String Table
  writeCOFFStringTable(Buffer, {NullImportDescriptorSymbolName});

  StringRef F{reinterpret_cast<const char *>(Buffer.data()), Buffer.size()};
  return {MemoryBufferRef(F, ImportName)};
}

NewArchiveMember ObjectFactory::createNullThunk(std::vector<uint8_t> &Buffer) {
  const uint32_t NumberOfSections = 2;
  const uint32_t NumberOfSymbols = 1;
  uint32_t VASize = is64Bit() ? 8 : 4;

  // COFF Header
  coff_file_header Header{
      u16(NativeMachine),
      u16(NumberOfSections),
      u32(0),
      u32(sizeof(Header) + (NumberOfSections * sizeof(coff_section)) +
          // .idata$5
          VASize +
          // .idata$4
          VASize),
      u32(NumberOfSymbols),
      u16(0),
      u16(is64Bit() ? C_Invalid : IMAGE_FILE_32BIT_MACHINE),
  };
  append(Buffer, Header);

  // Section Header Table
  const coff_section SectionTable[NumberOfSections] = {
      {{'.', 'i', 'd', 'a', 't', 'a', '$', '5'},
       u32(0),
       u32(0),
       u32(VASize),
       u32(sizeof(coff_file_header) + NumberOfSections * sizeof(coff_section)),
       u32(0),
       u32(0),
       u16(0),
       u16(0),
       u32((is64Bit() ? IMAGE_SCN_ALIGN_8BYTES : IMAGE_SCN_ALIGN_4BYTES) |
           IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ |
           IMAGE_SCN_MEM_WRITE)},
      {{'.', 'i', 'd', 'a', 't', 'a', '$', '4'},
       u32(0),
       u32(0),
       u32(VASize),
       u32(sizeof(coff_file_header) + NumberOfSections * sizeof(coff_section) +
           VASize),
       u32(0),
       u32(0),
       u16(0),
       u16(0),
       u32((is64Bit() ? IMAGE_SCN_ALIGN_8BYTES : IMAGE_SCN_ALIGN_4BYTES) |
           IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ |
           IMAGE_SCN_MEM_WRITE)},
  };
  append(Buffer, SectionTable);

  // .idata$5, ILT
  append(Buffer, u32(0));
  if (is64Bit())
    append(Buffer, u32(0));

  // .idata$4, IAT
  append(Buffer, u32(0));
  if (is64Bit())
    append(Buffer, u32(0));

  // Symbol Table
  coff_symbol16 SymbolTable[NumberOfSymbols] = {
      {{{0, 0, 0, 0, 0, 0, 0, 0}},
       u32(0),
       u16(1),
       u16(0),
       IMAGE_SYM_CLASS_EXTERNAL,
       0},
  };
  SymbolTable[0].Name.Offset.Offset = sizeof(uint32_t);
  append(Buffer, SymbolTable);

  // String Table
  writeCOFFStringTable(Buffer, {NullThunkSymbolName});

  StringRef F{reinterpret_cast<const char *>(Buffer.data()), Buffer.size()};
  return {MemoryBufferRef{F, ImportName}};
}

NewArchiveMember
ObjectFactory::createShortImport(StringRef Sym, uint16_t Ordinal,
                                 ImportType ImportType, ImportNameType NameType,
                                 StringRef ExportName, MachineTypes Machine) {
  size_t ImpSize = ImportName.size() + Sym.size() + 2; // +2 for NULs
  if (!ExportName.empty())
    ImpSize += ExportName.size() + 1;
  size_t Size = sizeof(coff_import_header) + ImpSize;
  char *Buf = Alloc.Allocate<char>(Size);
  memset(Buf, 0, Size);
  char *P = Buf;

  // Write short import library.
  auto *Imp = reinterpret_cast<coff_import_header *>(P);
  P += sizeof(*Imp);
  Imp->Sig2 = 0xFFFF;
  Imp->Machine = Machine;
  Imp->SizeOfData = ImpSize;
  if (Ordinal > 0)
    Imp->OrdinalHint = Ordinal;
  Imp->TypeInfo = (NameType << 2) | ImportType;

  // Write symbol name and DLL name.
  memcpy(P, Sym.data(), Sym.size());
  P += Sym.size() + 1;
  memcpy(P, ImportName.data(), ImportName.size());
  if (!ExportName.empty()) {
    P += ImportName.size() + 1;
    memcpy(P, ExportName.data(), ExportName.size());
  }

  return {MemoryBufferRef(StringRef(Buf, Size), ImportName)};
}

NewArchiveMember ObjectFactory::createWeakExternal(StringRef Sym,
                                                   StringRef Weak,
                                                   StringRef Prefix,
                                                   MachineTypes Machine) {
  std::vector<uint8_t> Buffer;
  const uint32_t NumberOfSections = 1;
  const uint32_t NumberOfSymbols = 5;

  // COFF Header
  coff_file_header Header{
      u16(Machine),
      u16(NumberOfSections),
      u32(0),
      u32(sizeof(Header) + (NumberOfSections * sizeof(coff_section))),
      u32(NumberOfSymbols),
      u16(0),
      u16(0),
  };
  append(Buffer, Header);

  // Section Header Table
  const coff_section SectionTable[NumberOfSections] = {
      {{'.', 'd', 'r', 'e', 'c', 't', 'v', 'e'},
       u32(0),
       u32(0),
       u32(0),
       u32(0),
       u32(0),
       u32(0),
       u16(0),
       u16(0),
       u32(IMAGE_SCN_LNK_INFO | IMAGE_SCN_LNK_REMOVE)}};
  append(Buffer, SectionTable);

  // Symbol Table
  coff_symbol16 SymbolTable[NumberOfSymbols] = {
      {{{'@', 'c', 'o', 'm', 'p', '.', 'i', 'd'}},
       u32(0),
       u16(0xFFFF),
       u16(0),
       IMAGE_SYM_CLASS_STATIC,
       0},
      {{{'@', 'f', 'e', 'a', 't', '.', '0', '0'}},
       u32(0),
       u16(0xFFFF),
       u16(0),
       IMAGE_SYM_CLASS_STATIC,
       0},
      {{{0, 0, 0, 0, 0, 0, 0, 0}},
       u32(0),
       u16(0),
       u16(0),
       IMAGE_SYM_CLASS_EXTERNAL,
       0},
      {{{0, 0, 0, 0, 0, 0, 0, 0}},
       u32(0),
       u16(0),
       u16(0),
       IMAGE_SYM_CLASS_WEAK_EXTERNAL,
       1},
      {{{2, 0, 0, 0, IMAGE_WEAK_EXTERN_SEARCH_ALIAS, 0, 0, 0}},
       u32(0),
       u16(0),
       u16(0),
       IMAGE_SYM_CLASS_NULL,
       0},
  };
  SymbolTable[2].Name.Offset.Offset = sizeof(uint32_t);

  // String Table
  SymbolTable[3].Name.Offset.Offset =
      sizeof(uint32_t) + Sym.size() + Prefix.size() + 1;
  append(Buffer, SymbolTable);
  writeCOFFStringTable(Buffer, {(Prefix + Sym).str(),
                                (Prefix + Weak).str()});

  // Copied here so we can still use writeCOFFStringTable
  char *Buf = Alloc.Allocate<char>(Buffer.size());
  memcpy(Buf, Buffer.data(), Buffer.size());
  return {MemoryBufferRef(StringRef(Buf, Buffer.size()), ImportName)};
}

static std::string getExportedDllName(const COFFShortExport &E,
                                      MachineTypes Machine, bool MinGW) {
  if (!E.ExportAs.empty())
    return E.ExportAs;

  StringRef Ext = E.ExtName.empty() ? StringRef(E.Name) : StringRef(E.ExtName);
  // On x86, COFFModuleDefinition adds a leading '_' to undecorated names.
  // Strip it for the exported DLL name unless it is an MSVC-decorated stdcall
  // export (e.g. "_Func@4").
  if (Machine == IMAGE_FILE_MACHINE_I386 && Ext.starts_with("_")) {
    if (MinGW || !Ext.contains('@'))
      return std::string(Ext.drop_front());
  }

  // On ARM64EC, code exports with mangled EC names (e.g. "#func" or
  // "?foo@@$$h...") are exported under their demangled name unless EXPORTAS
  // overrides it.
  if (!E.Data && isArm64EC(Machine)) {
    if (std::optional<std::string> Demangled =
            getArm64ECDemangledFunctionName(Ext))
      return *Demangled;
  }

  return std::string(Ext);
}

static bool isForwarderExport(const COFFShortExport &E) {
  return !E.ExtName.empty() && StringRef(E.Name).contains('.');
}

Error writeImportLibrary(StringRef ImportName, StringRef Path,
                         ArrayRef<COFFShortExport> Exports,
                         MachineTypes Machine, bool MinGW,
                         ArrayRef<COFFShortExport> NativeExports) {

  MachineTypes NativeMachine = Machine;
  if (isArm64EC(Machine)) {
    NativeMachine = IMAGE_FILE_MACHINE_ARM64;
    Machine = IMAGE_FILE_MACHINE_ARM64EC;
  }

  std::vector<NewArchiveMember> Members;
  ObjectFactory OF(llvm::sys::path::filename(ImportName), NativeMachine);

  std::vector<uint8_t> ImportDescriptor;
  Members.push_back(OF.createImportDescriptor(ImportDescriptor));

  std::vector<uint8_t> NullImportDescriptor;
  Members.push_back(OF.createNullImportDescriptor(NullImportDescriptor));

  std::vector<uint8_t> NullThunk;
  Members.push_back(OF.createNullThunk(NullThunk));

  auto addExports = [&](ArrayRef<COFFShortExport> Exp,
                        MachineTypes M) -> Error {
    // Reject duplicate explicit ordinals before writing the import library so
    // the .lib and companion .exp cannot desynchronize (matching lib.exe
    // LNK1121).
    if (!MinGW) {
      DenseSet<uint16_t> SeenOrdinals;
      for (const COFFShortExport &E : Exp) {
        if (E.Ordinal > 0 && !SeenOrdinals.insert(E.Ordinal).second)
          return make_error<StringError>(
              "duplicate ordinal number '" + Twine(E.Ordinal) + "'",
              object_error::parse_failed);
      }
    }

    // Build sorted list of named exports matching lib.exe hints (includes
    // PRIVATE and named @ordinal exports, excludes NONAME).
    std::vector<std::string> SortedExportNames;
    if (!MinGW) {
      SortedExportNames.reserve(Exp.size());
      for (const COFFShortExport &E : Exp) {
        if (!E.Noname)
          SortedExportNames.push_back(getExportedDllName(E, M, MinGW));
      }
      llvm::sort(SortedExportNames);
    }

    auto lookupHint = [&](StringRef ExportName) -> uint16_t {
      if (SortedExportNames.empty())
        return 0;
      auto It = llvm::lower_bound(SortedExportNames, ExportName);
      if (It != SortedExportNames.end() && *It == ExportName)
        return static_cast<uint16_t>(It - SortedExportNames.begin());
      return 0;
    };

    StringMap<std::string> RegularImports;
    struct Deferred {
      std::string Name;
      ImportType ImpType;
      const COFFShortExport *Export;
    };
    SmallVector<Deferred, 0> Renames;
    for (const COFFShortExport &E : Exp) {
      if (E.Private)
        continue;

      ImportType ImportType = IMPORT_CODE;
      if (E.Data)
        ImportType = IMPORT_DATA;
      if (E.Constant)
        ImportType = IMPORT_CONST;

      StringRef SymbolName = E.SymbolName.empty() ? E.Name : E.SymbolName;
      std::string Name;

      if (E.ExtName.empty()) {
        Name = std::string(SymbolName);
      } else {
        Expected<std::string> ReplacedName =
            object::replace(SymbolName, E.Name, E.ExtName);
        if (!ReplacedName)
          return ReplacedName.takeError();
        Name.swap(*ReplacedName);
      }

      ImportNameType NameType;
      std::string ExportName;
      if (E.Noname) {
        NameType = IMPORT_ORDINAL;
      } else if (!E.ExportAs.empty()) {
        NameType = IMPORT_NAME_EXPORTAS;
        ExportName = E.ExportAs;
      } else if (!MinGW && E.Ordinal > 0) {
        NameType = IMPORT_ORDINAL;
      } else if (!E.ImportName.empty()) {
        // If we need to import from a specific ImportName, we may need to use
        // a weak alias (which needs another import to point at). But if we can
        // express ImportName based on the symbol name and a specific NameType,
        // prefer that over an alias.
        if (Machine == IMAGE_FILE_MACHINE_I386 &&
            applyNameType(IMPORT_NAME_UNDECORATE, Name, /*isX86=*/true) ==
                E.ImportName)
          NameType = IMPORT_NAME_UNDECORATE;
        else if (Machine == IMAGE_FILE_MACHINE_I386 &&
                 applyNameType(IMPORT_NAME_NOPREFIX, Name, /*isX86=*/true) ==
                     E.ImportName)
          NameType = IMPORT_NAME_NOPREFIX;
        else if (isArm64EC(M)) {
          NameType = IMPORT_NAME_EXPORTAS;
          ExportName = E.ImportName;
        } else if (Name == E.ImportName)
          NameType = IMPORT_NAME;
        else {
          Deferred D;
          D.Name = Name;
          D.ImpType = ImportType;
          D.Export = &E;
          Renames.push_back(D);
          continue;
        }
      } else {
        NameType = getNameType(SymbolName, E.Name, M, MinGW);
      }

      // On ARM64EC, use EXPORTAS to import demangled name for mangled symbols.
      if (ImportType == IMPORT_CODE && isArm64EC(M)) {
        if (std::optional<std::string> MangledName =
                getArm64ECMangledFunctionName(Name)) {
          if (NameType != IMPORT_ORDINAL && ExportName.empty()) {
            NameType = IMPORT_NAME_EXPORTAS;
            ExportName.swap(Name);
          }
          Name = std::move(*MangledName);
        } else if (NameType != IMPORT_ORDINAL && ExportName.empty()) {
          std::optional<std::string> DemangledName =
              getArm64ECDemangledFunctionName(Name);
          if (!DemangledName)
            return make_error<StringError>(
                StringRef(Twine("Invalid ARM64EC function name '" + Name + "'")
                              .str()),
                object_error::parse_failed);
          NameType = IMPORT_NAME_EXPORTAS;
          ExportName = std::move(*DemangledName);
        }
      }

      uint16_t OrdinalHint = 0;
      if (NameType == IMPORT_ORDINAL) {
        OrdinalHint = E.Ordinal;
      } else if (!MinGW) {
        if (E.ImportName.empty())
          OrdinalHint = lookupHint(getExportedDllName(E, M, MinGW));
        else
          OrdinalHint = lookupHint(E.ImportName);
      }

      RegularImports[applyNameType(NameType, Name,
                                   M == IMAGE_FILE_MACHINE_I386)] = Name;
      Members.push_back(OF.createShortImport(Name, OrdinalHint, ImportType,
                                             NameType, ExportName, M));
    }
    for (const auto &D : Renames) {
      auto It = RegularImports.find(D.Export->ImportName);
      if (It != RegularImports.end()) {
        // We have a regular import entry for a symbol with the name we
        // want to reference; produce an alias pointing at that.
        StringRef Symbol = It->second;
        if (D.ImpType == IMPORT_CODE) {
          Members.push_back(OF.createWeakExternal(Symbol, D.Name, "", M));
          // PowerPC ("..name") and IA-64 (".name") calls bind to the code entry.
          if (M == IMAGE_FILE_MACHINE_POWERPC)
            Members.push_back(OF.createWeakExternal(Symbol, D.Name, "..", M));
          else if (M == IMAGE_FILE_MACHINE_IA64)
            Members.push_back(OF.createWeakExternal(Symbol, D.Name, ".", M));
        }
        Members.push_back(OF.createWeakExternal(Symbol, D.Name, "__imp_", M));
      } else {
        uint16_t OrdinalHint = D.Export->Ordinal;
        if (OrdinalHint == 0 && !MinGW)
          OrdinalHint = lookupHint(D.Export->ImportName);
        Members.push_back(OF.createShortImport(D.Name, OrdinalHint,
                                               D.ImpType, IMPORT_NAME_EXPORTAS,
                                               D.Export->ImportName, M));
      }
    }
    return Error::success();
  };

  if (Error e = addExports(Exports, Machine))
    return e;
  if (Error e = addExports(NativeExports, NativeMachine))
    return e;

  return writeArchive(Path, Members, SymtabWritingMode::NormalSymtab,
                      object::Archive::K_COFF,
                      /*Deterministic*/ true, /*Thin*/ false,
                      /*OldArchiveBuf*/ nullptr, isArm64EC(Machine));
}

Error writeExportFile(StringRef ImportName, StringRef Path,
                      ArrayRef<COFFShortExport> Exports, MachineTypes Machine,
                      bool MinGW, StringRef Directives) {
  using u16 = support::ulittle16_t;
  using u32 = support::ulittle32_t;

  MachineTypes ObjMachine = (Machine == IMAGE_FILE_MACHINE_ARM64X)
                                ? IMAGE_FILE_MACHINE_ARM64EC
                                : Machine;
  const uint16_t ImgRel = getImgRelRelocation(ObjMachine);
  StringRef DllName = llvm::sys::path::filename(ImportName);

  struct ExpEntry {
    std::string ExportName;
    std::string TargetSym;
    std::string ForwarderTarget;
    uint16_t ExplicitOrdinal = 0;
    uint32_t AssignedOrdinal = 0;
    bool Noname = false;
    bool IsForwarder = false;
    uint32_t NameSymIndex = 0;
    uint32_t FwdSymIndex = 0;
  };

  std::vector<ExpEntry> Entries;
  Entries.reserve(Exports.size());
  for (const COFFShortExport &E : Exports) {
    ExpEntry Entry;
    Entry.ExplicitOrdinal = E.Ordinal;
    Entry.Noname = E.Noname;
    Entry.IsForwarder = isForwarderExport(E);
    Entry.ExportName = getExportedDllName(E, ObjMachine, MinGW);
    if (Entry.IsForwarder)
      Entry.ForwarderTarget = E.Name;
    else
      Entry.TargetSym = E.SymbolName.empty() ? E.Name : E.SymbolName;
    Entries.push_back(std::move(Entry));
  }

  // Ordinal base is the minimum explicit ordinal across all exports, or 1 if
  // no explicit ordinals are specified.
  uint32_t OrdinalBase = 1;
  uint32_t MinExplicit = 0;
  for (const ExpEntry &E : Entries) {
    if (E.ExplicitOrdinal > 0 &&
        (MinExplicit == 0 || E.ExplicitOrdinal < MinExplicit))
      MinExplicit = E.ExplicitOrdinal;
  }
  if (MinExplicit > 0)
    OrdinalBase = MinExplicit;

  DenseMap<uint32_t, size_t> SlotMap;
  for (size_t I = 0; I < Entries.size(); ++I) {
    if (Entries[I].ExplicitOrdinal > 0) {
      uint32_t Ord = Entries[I].ExplicitOrdinal;
      if (SlotMap.count(Ord))
        return make_error<StringError>(
            "duplicate ordinal number '" + Twine(Ord) + "'",
            object_error::parse_failed);
      Entries[I].AssignedOrdinal = Ord;
      SlotMap[Ord] = I;
    }
  }

  // Assign remaining exports in lexicographical export-name order into the
  // first unoccupied ordinal slots starting from OrdinalBase. If there are
  // not enough free slots in [OrdinalBase, 65535], lower OrdinalBase downward
  // (down to 1) so no ordinal exceeds 65535, matching lib.exe.
  std::vector<size_t> Unassigned;
  for (size_t I = 0; I < Entries.size(); ++I)
    if (Entries[I].ExplicitOrdinal == 0)
      Unassigned.push_back(I);
  llvm::stable_sort(Unassigned, [&](size_t A, size_t B) {
    return Entries[A].ExportName < Entries[B].ExportName;
  });

  if (!Unassigned.empty()) {
    uint32_t FreeAbove =
        (65535u - OrdinalBase + 1u) - static_cast<uint32_t>(SlotMap.size());
    if (Unassigned.size() > FreeAbove) {
      uint64_t NeedBelow = Unassigned.size() - FreeAbove;
      if (NeedBelow >= OrdinalBase)
        return make_error<StringError>("export ordinal out of range",
                                       object_error::parse_failed);
      OrdinalBase -= static_cast<uint32_t>(NeedBelow);
    }
  }

  uint32_t NextOrd = OrdinalBase;
  for (size_t Idx : Unassigned) {
    while (SlotMap.count(NextOrd))
      ++NextOrd;
    Entries[Idx].AssignedOrdinal = NextOrd;
    SlotMap[NextOrd] = Idx;
    ++NextOrd;
  }

  uint32_t NumberOfFunctions = 0;
  if (!Entries.empty()) {
    uint32_t MaxOrdinal = OrdinalBase;
    for (const ExpEntry &E : Entries)
      MaxOrdinal = std::max(MaxOrdinal, E.AssignedOrdinal);
    if (MaxOrdinal > 0xFFFF)
      return make_error<StringError>("export ordinal out of range",
                                     object_error::parse_failed);
    NumberOfFunctions = (MaxOrdinal - OrdinalBase) + 1;
    if (NumberOfFunctions > 0x10000)
      return make_error<StringError>("export ordinal out of range",
                                     object_error::parse_failed);
  }

  // Build ASCII-sorted list of named exports (includes PRIVATE and named
  // @ordinal exports, excludes NONAME).
  std::vector<size_t> NamedIndices;
  NamedIndices.reserve(Entries.size());
  for (size_t I = 0; I < Entries.size(); ++I)
    if (!Entries[I].Noname)
      NamedIndices.push_back(I);
  llvm::stable_sort(NamedIndices, [&](size_t A, size_t B) {
    return Entries[A].ExportName < Entries[B].ExportName;
  });
  const uint32_t NumberOfNames = static_cast<uint32_t>(NamedIndices.size());

  // Symbol table & string table builder.
  std::vector<coff_symbol16> Symbols;
  std::vector<std::string> StringTableEntries;
  uint32_t NextStringOffset = sizeof(uint32_t);

  auto addSymbol = [&](StringRef Name, uint32_t Value, int16_t SectionNumber,
                       uint8_t StorageClass) -> uint32_t {
    uint32_t Idx = static_cast<uint32_t>(Symbols.size());
    coff_symbol16 Sym = {};
    if (Name.size() <= COFF::NameSize) {
      memcpy(Sym.Name.ShortName, Name.data(), Name.size());
    } else {
      Sym.Name.Offset.Zeroes = 0;
      Sym.Name.Offset.Offset = NextStringOffset;
      StringTableEntries.push_back(std::string(Name));
      NextStringOffset += static_cast<uint32_t>(Name.size()) + 1;
    }
    Sym.Value = Value;
    Sym.SectionNumber = static_cast<uint16_t>(SectionNumber);
    Sym.Type = 0;
    Sym.StorageClass = StorageClass;
    Sym.NumberOfAuxSymbols = 0;
    Symbols.push_back(Sym);
    return Idx;
  };

  // Build .edata section contents.
  std::vector<uint8_t> Edata;
  export_directory_table_entry Dir = {};
  Dir.OrdinalBase = u32(OrdinalBase);
  Dir.AddressTableEntries = u32(NumberOfFunctions);
  Dir.NumberOfNamePointers = u32(NumberOfNames);
  append(Edata, Dir);

  const uint32_t RgpvOffset = static_cast<uint32_t>(Edata.size());
  Edata.resize(Edata.size() + NumberOfFunctions * sizeof(uint32_t), 0);

  const uint32_t RgszNameOffset = static_cast<uint32_t>(Edata.size());
  Edata.resize(Edata.size() + NumberOfNames * sizeof(uint32_t), 0);

  const uint32_t RgwOrdOffset = static_cast<uint32_t>(Edata.size());
  for (size_t Idx : NamedIndices)
    append(Edata, u16(static_cast<uint16_t>(Entries[Idx].AssignedOrdinal -
                                            OrdinalBase)));

  const uint32_t SzNameOffset = static_cast<uint32_t>(Edata.size());
  Edata.insert(Edata.end(), DllName.begin(), DllName.end());
  Edata.push_back(0);

  const uint32_t SzNameSymIdx =
      addSymbol("szName", SzNameOffset, 1, IMAGE_SYM_CLASS_STATIC);
  uint32_t RgpvSymIdx = 0;
  if (NumberOfFunctions > 0)
    RgpvSymIdx = addSymbol("rgpv", RgpvOffset, 1, IMAGE_SYM_CLASS_STATIC);
  uint32_t RgszNameSymIdx = 0;
  uint32_t RgwOrdSymIdx = 0;
  if (NumberOfNames > 0) {
    RgszNameSymIdx =
        addSymbol("rgszName", RgszNameOffset, 1, IMAGE_SYM_CLASS_STATIC);
    RgwOrdSymIdx =
        addSymbol("rgwOrd", RgwOrdOffset, 1, IMAGE_SYM_CLASS_STATIC);
  }

  // Emit export name strings ($N%05u) and forwarder target strings.
  for (size_t Idx : NamedIndices) {
    ExpEntry &E = Entries[Idx];
    const uint32_t NameOff = static_cast<uint32_t>(Edata.size());
    Edata.insert(Edata.end(), E.ExportName.begin(), E.ExportName.end());
    Edata.push_back(0);

    char NameSymBuf[16];
    std::snprintf(NameSymBuf, sizeof(NameSymBuf), "$N%05u", E.AssignedOrdinal);
    E.NameSymIndex = addSymbol(NameSymBuf, NameOff, 1, IMAGE_SYM_CLASS_STATIC);

    if (E.IsForwarder) {
      const uint32_t FwdOff = static_cast<uint32_t>(Edata.size());
      Edata.insert(Edata.end(), E.ForwarderTarget.begin(),
                   E.ForwarderTarget.end());
      Edata.push_back(0);
      E.FwdSymIndex =
          addSymbol(E.ExportName, FwdOff, 1, IMAGE_SYM_CLASS_STATIC);
    }
  }

  // Emit forwarder target strings for any NONAME forwarders.
  for (ExpEntry &E : Entries) {
    if (E.IsForwarder && E.Noname) {
      const uint32_t FwdOff = static_cast<uint32_t>(Edata.size());
      Edata.insert(Edata.end(), E.ForwarderTarget.begin(),
                   E.ForwarderTarget.end());
      Edata.push_back(0);
      char FwdSymBuf[16];
      std::snprintf(FwdSymBuf, sizeof(FwdSymBuf), "$F%05u", E.AssignedOrdinal);
      E.FwdSymIndex = addSymbol(FwdSymBuf, FwdOff, 1, IMAGE_SYM_CLASS_STATIC);
    }
  }

  // Emit external undefined symbols for non-forwarder exports.
  StringMap<uint32_t> ExtSymMap;
  for (uint32_t I = 0; I < NumberOfFunctions; ++I) {
    auto It = SlotMap.find(OrdinalBase + I);
    if (It == SlotMap.end())
      continue;
    const ExpEntry &E = Entries[It->second];
    if (E.IsForwarder)
      continue;
    if (!ExtSymMap.count(E.TargetSym))
      ExtSymMap[E.TargetSym] =
          addSymbol(E.TargetSym, 0, 0, IMAGE_SYM_CLASS_EXTERNAL);
  }

  // Build .edata relocations.
  std::vector<coff_relocation> Relocs;
  Relocs.push_back(
      {u32(static_cast<uint32_t>(
           offsetof(export_directory_table_entry, NameRVA))),
       u32(SzNameSymIdx), u16(ImgRel)});
  if (NumberOfFunctions > 0) {
    Relocs.push_back(
        {u32(static_cast<uint32_t>(
             offsetof(export_directory_table_entry, ExportAddressTableRVA))),
         u32(RgpvSymIdx), u16(ImgRel)});
  }
  if (NumberOfNames > 0) {
    Relocs.push_back(
        {u32(static_cast<uint32_t>(
             offsetof(export_directory_table_entry, NamePointerRVA))),
         u32(RgszNameSymIdx), u16(ImgRel)});
    Relocs.push_back(
        {u32(static_cast<uint32_t>(
             offsetof(export_directory_table_entry, OrdinalTableRVA))),
         u32(RgwOrdSymIdx), u16(ImgRel)});
  }

  for (uint32_t I = 0; I < NumberOfFunctions; ++I) {
    auto It = SlotMap.find(OrdinalBase + I);
    if (It == SlotMap.end())
      continue;
    const ExpEntry &E = Entries[It->second];
    uint32_t SymIdx =
        E.IsForwarder ? E.FwdSymIndex : ExtSymMap.lookup(E.TargetSym);
    Relocs.push_back(
        {u32(static_cast<uint32_t>(RgpvOffset + I * sizeof(uint32_t))),
         u32(SymIdx), u16(ImgRel)});
  }

  for (uint32_t K = 0; K < NumberOfNames; ++K) {
    const ExpEntry &E = Entries[NamedIndices[K]];
    Relocs.push_back(
        {u32(static_cast<uint32_t>(RgszNameOffset + K * sizeof(uint32_t))),
         u32(E.NameSymIndex), u16(ImgRel)});
  }

  // Handle COFF extended relocations if >= 65535 relocations.
  const bool OverflowRelocs = Relocs.size() >= 0xFFFF;
  if (OverflowRelocs) {
    coff_relocation CountReloc{
        u32(static_cast<uint32_t>(Relocs.size() + 1)), u32(0), u16(0)};
    Relocs.insert(Relocs.begin(), CountReloc);
  }

  const bool HasDrectve = !Directives.empty();
  const uint16_t NumSections = HasDrectve ? 2 : 1;
  const uint32_t HeadersSize = static_cast<uint32_t>(
      sizeof(coff_file_header) + NumSections * sizeof(coff_section));
  const uint32_t EdataRawOff = HeadersSize;
  const uint32_t EdataRelocOff =
      Relocs.empty() ? 0 : EdataRawOff + static_cast<uint32_t>(Edata.size());
  const uint32_t AfterEdata =
      EdataRawOff + static_cast<uint32_t>(Edata.size()) +
      static_cast<uint32_t>(Relocs.size() * sizeof(coff_relocation));
  const uint32_t DrectveRawOff = HasDrectve ? AfterEdata : 0;
  const uint32_t SymTabOff =
      AfterEdata + (HasDrectve ? static_cast<uint32_t>(Directives.size()) : 0);

  std::vector<uint8_t> Buffer;
  Buffer.reserve(SymTabOff + Symbols.size() * sizeof(coff_symbol16) +
                 NextStringOffset);

  // COFF File Header
  coff_file_header FileHeader{
      u16(ObjMachine),
      u16(NumSections),
      u32(0),
      u32(SymTabOff),
      u32(static_cast<uint32_t>(Symbols.size())),
      u16(0),
      u16(COFF::is64Bit(ObjMachine) ? 0 : IMAGE_FILE_32BIT_MACHINE),
  };
  append(Buffer, FileHeader);

  // Section 1: .edata
  coff_section EdataSec{
      {'.', 'e', 'd', 'a', 't', 'a', 0, 0},
      u32(0),
      u32(0),
      u32(static_cast<uint32_t>(Edata.size())),
      u32(EdataRawOff),
      u32(EdataRelocOff),
      u32(0),
      u16(OverflowRelocs ? uint16_t(0xFFFF)
                         : static_cast<uint16_t>(Relocs.size())),
      u16(0),
      u32(IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ |
          (OverflowRelocs ? IMAGE_SCN_LNK_NRELOC_OVFL : 0)),
  };
  append(Buffer, EdataSec);

  // Section 2 (optional): .drectve
  if (HasDrectve) {
    coff_section DrectveSec{
        {'.', 'd', 'r', 'e', 'c', 't', 'v', 'e'},
        u32(0),
        u32(0),
        u32(static_cast<uint32_t>(Directives.size())),
        u32(DrectveRawOff),
        u32(0),
        u32(0),
        u16(0),
        u16(0),
        u32(IMAGE_SCN_LNK_INFO),
    };
    append(Buffer, DrectveSec);
  }

  // Raw data and relocations
  Buffer.insert(Buffer.end(), Edata.begin(), Edata.end());
  for (const coff_relocation &R : Relocs)
    append(Buffer, R);
  if (HasDrectve)
    Buffer.insert(Buffer.end(), Directives.begin(), Directives.end());

  // Symbol Table
  for (const coff_symbol16 &Sym : Symbols)
    append(Buffer, Sym);

  // String Table
  std::vector<std::string_view> StrViews;
  StrViews.reserve(StringTableEntries.size());
  for (const std::string &S : StringTableEntries)
    StrViews.emplace_back(S);
  writeCOFFStringTable(Buffer, StrViews);

  std::error_code EC;
  raw_fd_ostream OS(Path, EC, sys::fs::OF_None);
  if (EC)
    return errorCodeToError(EC);
  OS.write(reinterpret_cast<const char *>(Buffer.data()), Buffer.size());
  OS.close();
  if (OS.has_error()) {
    std::error_code WriteEC = OS.error();
    OS.clear_error();
    return errorCodeToError(WriteEC);
  }
  return Error::success();
}

} // namespace object
} // namespace llvm
