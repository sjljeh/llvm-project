//===- llvm-editbin.cpp - PE/COFF Binary Editor -----------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// In-place PE32 / PE32+ header, flag, section, load-config, checksum, and
// rebase editor compatible with Microsoft's editbin.exe.
//
//===----------------------------------------------------------------------===//

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Object/COFF.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/OptTable.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Driver.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileOutputBuffer.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/StringSaver.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace llvm;
using namespace llvm::object;
using namespace llvm::opt;

namespace {

enum ID {
  OPT_INVALID = 0, // This is not an option ID.
#define OPTION(...) LLVM_MAKE_OPT_ID(__VA_ARGS__),
#include "Opts.inc"
#undef OPTION
};

#define OPTTABLE_CODE
#include "Opts.inc"

class EditBinOptTable : public opt::OptTable {
public:
  EditBinOptTable() : OptTable(optionTables(), /*IgnoreCase=*/true) {}
};

static void printError(const Twine &Msg) {
  WithColor::error(errs(), "llvm-editbin") << Msg << '\n';
}

static void printWarning(const Twine &Msg) {
  WithColor::warning(errs(), "llvm-editbin") << Msg << '\n';
}

static bool parseUInt64(StringRef Str, uint64_t &Out) {
  if (Str.empty())
    return false;
  if (Str.consume_front_insensitive("0x"))
    return !Str.empty() && !Str.getAsInteger(16, Out);
  return !Str.getAsInteger(10, Out);
}

static bool parseUInt16Dec(StringRef Str, uint16_t &Out) {
  if (Str.empty())
    return false;
  uint64_t Val = 0;
  if (Str.getAsInteger(10, Val) || Val > std::numeric_limits<uint16_t>::max())
    return false;
  Out = static_cast<uint16_t>(Val);
  return true;
}

static bool parseVersion(StringRef Str, uint16_t &Major, uint16_t &Minor) {
  if (Str.empty())
    return false;
  if (Str.contains('.')) {
    auto [MajStr, MinStr] = Str.split('.');
    if (MinStr.contains('.'))
      return false;
    return parseUInt16Dec(MajStr, Major) && parseUInt16Dec(MinStr, Minor);
  }
  Minor = 0;
  return parseUInt16Dec(Str, Major);
}

struct SectionEdit {
  std::string Name;
  std::optional<std::string> NewName;
  uint32_t SetMask = 0;
  uint32_t ClearMask = 0;
};

struct EditOptions {
  bool HasEdits = false;

  // COFF FileHeader.Characteristics bit edits.
  uint16_t FileCharSet = 0;
  uint16_t FileCharClear = 0;

  // OptionalHeader.DLLCharacteristics bit edits.
  uint16_t DllCharSet = 0;
  uint16_t DllCharClear = 0;

  // Extended DLLCharacteristics (IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS).
  uint32_t ExDllCharSet = 0;
  uint32_t ExDllCharClear = 0;

  // LoadConfig GuardFlags edits (/GUARD:EHCONT[:NO]).
  uint32_t GuardFlagsSet = 0;
  uint32_t GuardFlagsClear = 0;

  // Bind imports (/BIND[:PATH=...]).
  bool Bind = false;
  std::vector<std::string> BindSearchPaths;

  // OptionalHeader numeric fields.
  std::optional<uint64_t> StackReserve;
  std::optional<uint64_t> StackCommit;
  std::optional<uint64_t> HeapReserve;
  std::optional<uint64_t> HeapCommit;

  std::optional<uint16_t> Subsystem;
  std::optional<uint16_t> MajorSubsystemVersion;
  std::optional<uint16_t> MinorSubsystemVersion;

  std::optional<uint16_t> MajorOSVersion;
  std::optional<uint16_t> MinorOSVersion;

  std::optional<uint16_t> MajorImageVersion;
  std::optional<uint16_t> MinorImageVersion;

  // Rebase options.
  bool Rebase = false;
  bool RebaseDown = false;
  std::optional<uint64_t> RebaseBase;

  // Section edits (applied in command-line order).
  std::vector<SectionEdit> SectionEdits;

  // LoadConfig DependentLoadFlags.
  std::optional<uint16_t> DependentLoadFlag;

  void setFileChar(uint16_t Bit, bool Enable) {
    HasEdits = true;
    if (Enable) {
      FileCharSet |= Bit;
      FileCharClear &= static_cast<uint16_t>(~Bit);
    } else {
      FileCharClear |= Bit;
      FileCharSet &= static_cast<uint16_t>(~Bit);
    }
  }

  void setDllChar(uint16_t Bit, bool Enable) {
    HasEdits = true;
    if (Enable) {
      DllCharSet |= Bit;
      DllCharClear &= static_cast<uint16_t>(~Bit);
    } else {
      DllCharClear |= Bit;
      DllCharSet &= static_cast<uint16_t>(~Bit);
    }
  }

  void setExDllChar(uint32_t Bit, bool Enable) {
    HasEdits = true;
    if (Enable) {
      ExDllCharSet |= Bit;
      ExDllCharClear &= ~Bit;
    } else {
      ExDllCharClear |= Bit;
      ExDllCharSet &= ~Bit;
    }
  }

  void setGuardFlag(uint32_t Bit, bool Enable) {
    HasEdits = true;
    if (Enable) {
      GuardFlagsSet |= Bit;
      GuardFlagsClear &= ~Bit;
    } else {
      GuardFlagsClear |= Bit;
      GuardFlagsSet &= ~Bit;
    }
  }
};

static bool parseReserveCommit(StringRef OptName, StringRef Val,
                               std::optional<uint64_t> &Reserve,
                               std::optional<uint64_t> &Commit) {
  if (Val.empty()) {
    printError("invalid " + OptName + " argument: '" + Val + "'");
    return false;
  }
  if (Val.contains(',')) {
    auto [ResStr, ComStr] = Val.split(',');
    if (ComStr.contains(',') || ComStr.empty()) {
      printError("invalid " + OptName + " argument: '" + Val + "'");
      return false;
    }
    if (!ResStr.empty()) {
      uint64_t ResVal = 0;
      if (!parseUInt64(ResStr, ResVal)) {
        printError("invalid " + OptName + " reserve value: '" + ResStr + "'");
        return false;
      }
      Reserve = ResVal;
    }
    uint64_t ComVal = 0;
    if (!parseUInt64(ComStr, ComVal)) {
      printError("invalid " + OptName + " commit value: '" + ComStr + "'");
      return false;
    }
    Commit = ComVal;
    return true;
  }
  uint64_t ResVal = 0;
  if (!parseUInt64(Val, ResVal)) {
    printError("invalid " + OptName + " reserve value: '" + Val + "'");
    return false;
  }
  Reserve = ResVal;
  return true;
}

static bool parseSubsystem(StringRef Val, EditOptions &Opts) {
  if (Val.empty()) {
    printError("invalid /SUBSYSTEM argument: ''");
    return false;
  }
  auto [NameStr, VerStr] = Val.split(',');
  bool HasVer = Val.contains(',');
  if (HasVer && (VerStr.empty() || VerStr.contains(','))) {
    printError("invalid /SUBSYSTEM version: '" + Val + "'");
    return false;
  }

  std::optional<uint16_t> Subsys =
      StringSwitch<std::optional<uint16_t>>(NameStr.upper())
          .Case("BOOT_APPLICATION",
                COFF::IMAGE_SUBSYSTEM_WINDOWS_BOOT_APPLICATION)
          .Case("CONSOLE", COFF::IMAGE_SUBSYSTEM_WINDOWS_CUI)
          .Case("EFI_APPLICATION", COFF::IMAGE_SUBSYSTEM_EFI_APPLICATION)
          .Case("EFI_BOOT_SERVICE_DRIVER",
                COFF::IMAGE_SUBSYSTEM_EFI_BOOT_SERVICE_DRIVER)
          .Case("EFI_ROM", COFF::IMAGE_SUBSYSTEM_EFI_ROM)
          .Case("EFI_RUNTIME_DRIVER", COFF::IMAGE_SUBSYSTEM_EFI_RUNTIME_DRIVER)
          .Case("NATIVE", COFF::IMAGE_SUBSYSTEM_NATIVE)
          .Case("POSIX", COFF::IMAGE_SUBSYSTEM_POSIX_CUI)
          .Case("WINDOWS", COFF::IMAGE_SUBSYSTEM_WINDOWS_GUI)
          .Case("WINDOWSCE", COFF::IMAGE_SUBSYSTEM_WINDOWS_CE_GUI)
          .Case("XBOX", COFF::IMAGE_SUBSYSTEM_XBOX)
          .Default(std::nullopt);
  if (!Subsys) {
    printError("unknown /SUBSYSTEM value: '" + NameStr + "'");
    return false;
  }

  Opts.Subsystem = *Subsys;
  if (HasVer) {
    uint16_t Major = 0, Minor = 0;
    if (!parseVersion(VerStr, Major, Minor)) {
      printError("invalid /SUBSYSTEM version: '" + VerStr + "'");
      return false;
    }
    Opts.MajorSubsystemVersion = Major;
    Opts.MinorSubsystemVersion = Minor;
  }
  Opts.HasEdits = true;
  return true;
}

static bool parseSwapRun(StringRef Val, EditOptions &Opts) {
  if (Val.empty()) {
    printError("invalid /SWAPRUN argument: ''");
    return false;
  }
  SmallVector<StringRef, 4> Parts;
  Val.split(Parts, ',', /*MaxSplit=*/-1, /*KeepEmpty=*/true);
  for (StringRef Part : Parts) {
    bool Negate = Part.consume_front("!");
    if (Part.equals_insensitive("CD")) {
      Opts.setFileChar(COFF::IMAGE_FILE_REMOVABLE_RUN_FROM_SWAP, !Negate);
    } else if (Part.equals_insensitive("NET")) {
      Opts.setFileChar(COFF::IMAGE_FILE_NET_RUN_FROM_SWAP, !Negate);
    } else {
      printError("invalid /SWAPRUN argument: '" + Val + "'");
      return false;
    }
  }
  return true;
}

static bool parseGuard(StringRef Val, EditOptions &Opts) {
  if (Val.equals_insensitive("CF")) {
    Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_GUARD_CF, true);
    return true;
  }
  if (Val.equals_insensitive("NO")) {
    Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_GUARD_CF, false);
    return true;
  }
  if (Val.equals_insensitive("EHCONT")) {
    Opts.setGuardFlag(
        static_cast<uint32_t>(COFF::GuardFlags::EH_CONTINUATION_TABLE_PRESENT),
        true);
    return true;
  }
  if (Val.equals_insensitive("EHCONT:NO")) {
    Opts.setGuardFlag(
        static_cast<uint32_t>(COFF::GuardFlags::EH_CONTINUATION_TABLE_PRESENT),
        false);
    return true;
  }
  if (Val.equals_insensitive("SIGNRETURN")) {
    Opts.setExDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_EX_FORWARD_CFI_COMPAT,
                      true);
    return true;
  }
  if (Val.equals_insensitive("SIGNRETURN:NO")) {
    Opts.setExDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_EX_FORWARD_CFI_COMPAT,
                      false);
    return true;
  }
  printError("invalid /GUARD argument: '" + Val +
             "' (expected CF, NO, EHCONT, EHCONT:NO, SIGNRETURN, or "
             "SIGNRETURN:NO)");
  return false;
}

static bool parseErrorReport(StringRef Val) {
  if (Val.equals_insensitive("NONE") || Val.equals_insensitive("PROMPT") ||
      Val.equals_insensitive("QUEUE") || Val.equals_insensitive("SEND"))
    return true;
  printError("invalid /ERRORREPORT argument: '" + Val +
             "' (expected NONE, PROMPT, QUEUE, or SEND)");
  return false;
}

static bool parseWS(StringRef Val, EditOptions &Opts) {
  if (Val.equals_insensitive("AGGRESSIVE")) {
    Opts.setFileChar(COFF::IMAGE_FILE_AGGRESSIVE_WS_TRIM, true);
    return true;
  }
  printError("invalid /WS argument: '" + Val + "' (expected AGGRESSIVE)");
  return false;
}

static bool parseBind(StringRef Val, EditOptions &Opts) {
  Opts.Bind = true;
  Opts.HasEdits = true;
  if (Val.empty())
    return true;
  StringRef PathVal = Val;
  if (!PathVal.consume_front_insensitive("PATH=")) {
    printError("invalid /BIND argument: '" + Val + "' (expected PATH=...)");
    return false;
  }
  SmallVector<StringRef, 8> Dirs;
  PathVal.split(Dirs, ';', /*MaxSplit=*/-1, /*KeepEmpty=*/false);
  for (StringRef D : Dirs)
    Opts.BindSearchPaths.push_back(D.str());
  return true;
}

static bool parseRebase(StringRef Val, EditOptions &Opts) {
  Opts.Rebase = true;
  Opts.HasEdits = true;
  if (Val.empty())
    return true;

  SmallVector<StringRef, 4> Parts;
  Val.split(Parts, ',', /*MaxSplit=*/-1, /*KeepEmpty=*/true);
  for (StringRef Part : Parts) {
    if (Part.empty()) {
      printError("invalid /REBASE argument: '" + Val + "'");
      return false;
    }
    if (Part.equals_insensitive("DOWN")) {
      Opts.RebaseDown = true;
    } else if (Part.equals_insensitive("BASEFILE")) {
      printWarning("'/REBASE:BASEFILE' is not supported and will be ignored");
    } else {
      StringRef BaseArg = Part;
      if (BaseArg.consume_front_insensitive("BASE=")) {
        uint64_t Addr = 0;
        if (!parseUInt64(BaseArg, Addr)) {
          printError("invalid /REBASE BASE address: '" + BaseArg + "'");
          return false;
        }
        Opts.RebaseBase = Addr;
      } else {
        printError("invalid /REBASE argument: '" + Part + "'");
        return false;
      }
    }
  }
  return true;
}

static bool parseSectionEdit(StringRef Val, EditOptions &Opts) {
  auto [NamePart, AttrPart] = Val.split(',');
  bool HasComma = Val.contains(',');
  auto [OldName, NewName] = NamePart.split('=');
  bool HasRename = NamePart.contains('=');

  if (OldName.empty()) {
    printError("invalid /SECTION argument: '" + Val + "'");
    return false;
  }
  if (HasRename) {
    if (NewName.empty() || NewName.size() > COFF::NameSize) {
      printError("invalid /SECTION target name (must be 1..8 bytes): '" +
                 NewName + "'");
      return false;
    }
  }
  if (!HasComma && !HasRename) {
    printError("invalid /SECTION argument (missing attributes or rename): '" +
               Val + "'");
    return false;
  }

  SectionEdit Edit;
  Edit.Name = OldName.str();
  if (HasRename)
    Edit.NewName = NewName.str();

  if (HasComma) {
    if (AttrPart.empty()) {
      printError("invalid /SECTION attributes: '" + Val + "'");
      return false;
    }
    bool Negate = false;
    bool PendingBang = false;
    for (size_t I = 0; I < AttrPart.size(); ++I) {
      char Ch = AttrPart[I];
      if (Ch == '!') {
        Negate = !Negate;
        PendingBang = true;
        continue;
      }
      PendingBang = false;
      if (toUpper(Ch) == 'A') {
        if (I + 1 >= AttrPart.size()) {
          printError("incomplete /SECTION alignment attribute 'A' in '" + Val +
                     "'");
          return false;
        }
        char AlignCh = toUpper(AttrPart[++I]);
        if (AlignCh == 'X') {
          uint32_t Bit = COFF::IMAGE_SCN_TYPE_NO_PAD;
          if (Negate) {
            Edit.ClearMask |= Bit;
            Edit.SetMask &= ~Bit;
          } else {
            Edit.SetMask |= Bit;
            Edit.ClearMask &= ~Bit;
          }
          continue;
        }
        uint32_t AlignBits = 0;
        switch (AlignCh) {
        case '1':
          AlignBits = COFF::IMAGE_SCN_ALIGN_1BYTES;
          break;
        case '2':
          AlignBits = COFF::IMAGE_SCN_ALIGN_2BYTES;
          break;
        case '4':
          AlignBits = COFF::IMAGE_SCN_ALIGN_4BYTES;
          break;
        case '8':
          AlignBits = COFF::IMAGE_SCN_ALIGN_8BYTES;
          break;
        case 'P':
          AlignBits = COFF::IMAGE_SCN_ALIGN_16BYTES;
          break;
        case 'T':
          AlignBits = COFF::IMAGE_SCN_ALIGN_32BYTES;
          break;
        case 'S':
          AlignBits = COFF::IMAGE_SCN_ALIGN_64BYTES;
          break;
        default:
          printError("unknown /SECTION alignment attribute 'A" +
                     Twine(AttrPart[I]) + "' in '" + Val + "'");
          return false;
        }
        if (Negate) {
          Edit.ClearMask |= COFF::IMAGE_SCN_ALIGN_MASK;
          Edit.SetMask &= ~COFF::IMAGE_SCN_ALIGN_MASK;
        } else {
          Edit.ClearMask |= COFF::IMAGE_SCN_ALIGN_MASK;
          Edit.SetMask = (Edit.SetMask & ~COFF::IMAGE_SCN_ALIGN_MASK) | AlignBits;
        }
        continue;
      }
      uint32_t Bit = 0;
      switch (toUpper(Ch)) {
      case 'D':
        Bit = COFF::IMAGE_SCN_MEM_DISCARDABLE;
        break;
      case 'E':
        Bit = COFF::IMAGE_SCN_MEM_EXECUTE;
        break;
      case 'K':
        Bit = COFF::IMAGE_SCN_MEM_NOT_CACHED;
        break;
      case 'P':
        Bit = COFF::IMAGE_SCN_MEM_NOT_PAGED;
        break;
      case 'R':
        Bit = COFF::IMAGE_SCN_MEM_READ;
        break;
      case 'S':
        Bit = COFF::IMAGE_SCN_MEM_SHARED;
        break;
      case 'W':
        Bit = COFF::IMAGE_SCN_MEM_WRITE;
        break;
      case 'C':
        Bit = COFF::IMAGE_SCN_CNT_CODE;
        break;
      case 'I':
        Bit = COFF::IMAGE_SCN_CNT_INITIALIZED_DATA;
        break;
      case 'U':
        Bit = COFF::IMAGE_SCN_CNT_UNINITIALIZED_DATA;
        break;
      case 'M':
        Bit = COFF::IMAGE_SCN_MEM_PRELOAD;
        break;
      case 'O':
        Bit = COFF::IMAGE_SCN_LNK_INFO;
        break;
      default:
        printError("unknown /SECTION attribute '" + Twine(Ch) + "' in '" + Val +
                   "'");
        return false;
      }
      if (Negate) {
        Edit.ClearMask |= Bit;
        Edit.SetMask &= ~Bit;
      } else {
        Edit.SetMask |= Bit;
        Edit.ClearMask &= ~Bit;
      }
    }
    if (PendingBang) {
      printError("trailing '!' in /SECTION attributes: '" + Val + "'");
      return false;
    }
  }

  Opts.SectionEdits.push_back(std::move(Edit));
  Opts.HasEdits = true;
  return true;
}

static uint32_t getCurrentTimestamp() {
  std::time_t Now = std::time(nullptr);
  if (Now < 0 || !isUInt<32>(static_cast<uint64_t>(Now)))
    return std::numeric_limits<uint32_t>::max();
  return static_cast<uint32_t>(Now);
}

static StringRef getSectionName(const coff_section &Sec) {
  const char *End = std::find(Sec.Name, Sec.Name + COFF::NameSize, '\0');
  return StringRef(Sec.Name, static_cast<size_t>(End - Sec.Name));
}

struct PEImage {
  std::string Path;
  std::vector<uint8_t> Data;
  bool IsPE32Plus = false;
  uint64_t COFFOffset = 0;
  uint64_t OptHeaderOffset = 0;
  uint64_t DataDirOffset = 0;
  uint64_t SecOffset = 0;

  coff_file_header *FileHdr = nullptr;
  pe32_header *PE32 = nullptr;
  pe32plus_header *PE32Plus = nullptr;
  data_directory *DataDirs = nullptr;
  uint32_t NumDataDirs = 0;
  coff_section *Sections = nullptr;
  uint16_t NumSections = 0;

  void refreshPointers() {
    uint8_t *Base = Data.data();
    FileHdr = reinterpret_cast<coff_file_header *>(Base + COFFOffset);
    if (IsPE32Plus) {
      PE32 = nullptr;
      PE32Plus = reinterpret_cast<pe32plus_header *>(Base + OptHeaderOffset);
    } else {
      PE32 = reinterpret_cast<pe32_header *>(Base + OptHeaderOffset);
      PE32Plus = nullptr;
    }
    DataDirs = NumDataDirs > 0
                   ? reinterpret_cast<data_directory *>(Base + DataDirOffset)
                   : nullptr;
    Sections = NumSections > 0
                   ? reinterpret_cast<coff_section *>(Base + SecOffset)
                   : nullptr;
  }

  uint64_t getImageBase() const {
    return IsPE32Plus ? uint64_t(PE32Plus->ImageBase)
                      : uint64_t(PE32->ImageBase);
  }

  void setImageBase(uint64_t Base) {
    if (IsPE32Plus)
      PE32Plus->ImageBase = Base;
    else
      PE32->ImageBase = static_cast<uint32_t>(Base);
  }

  uint32_t getSizeOfImage() const {
    return IsPE32Plus ? uint32_t(PE32Plus->SizeOfImage)
                      : uint32_t(PE32->SizeOfImage);
  }

  void setSizeOfImage(uint32_t Size) {
    if (IsPE32Plus)
      PE32Plus->SizeOfImage = Size;
    else
      PE32->SizeOfImage = Size;
  }

  uint32_t getSectionAlignment() const {
    return IsPE32Plus ? uint32_t(PE32Plus->SectionAlignment)
                      : uint32_t(PE32->SectionAlignment);
  }

  uint32_t getFileAlignment() const {
    return IsPE32Plus ? uint32_t(PE32Plus->FileAlignment)
                      : uint32_t(PE32->FileAlignment);
  }

  uint32_t getSizeOfHeaders() const {
    return IsPE32Plus ? uint32_t(PE32Plus->SizeOfHeaders)
                      : uint32_t(PE32->SizeOfHeaders);
  }

  std::optional<std::string> readCStringAtRVA(uint32_t RVA) const {
    std::optional<uint64_t> Off = rvaToFileOffset(RVA, 1);
    if (!Off)
      return std::nullopt;
    size_t Pos = static_cast<size_t>(*Off);
    size_t End = Pos;
    while (End < Data.size() && Data[End] != 0)
      ++End;
    if (End >= Data.size())
      return std::nullopt;
    return std::string(reinterpret_cast<const char *>(Data.data() + Pos),
                       End - Pos);
  }

  uint16_t getDllCharacteristics() const {
    return IsPE32Plus ? uint16_t(PE32Plus->DLLCharacteristics)
                      : uint16_t(PE32->DLLCharacteristics);
  }

  void setDllCharacteristics(uint16_t Val) {
    if (IsPE32Plus)
      PE32Plus->DLLCharacteristics = Val;
    else
      PE32->DLLCharacteristics = Val;
  }

  std::optional<uint64_t> rvaToFileOffset(uint32_t RVA,
                                          uint64_t NeededSize) const {
    for (uint16_t I = 0; I < NumSections; ++I) {
      const coff_section &Sec = Sections[I];
      uint32_t SecVA = Sec.VirtualAddress;
      uint32_t RawSize = Sec.SizeOfRawData;
      uint32_t RawPtr = Sec.PointerToRawData;
      if (RVA < SecVA)
        continue;
      uint64_t OffInSec = uint64_t(RVA) - uint64_t(SecVA);
      if (OffInSec > RawSize || NeededSize > uint64_t(RawSize) - OffInSec)
        continue;
      uint64_t FileOff = uint64_t(RawPtr) + OffInSec;
      if (FileOff > Data.size() || NeededSize > Data.size() - FileOff)
        continue;
      return FileOff;
    }
    uint32_t HdrSize = getSizeOfHeaders();
    if (RVA < HdrSize && NeededSize <= uint64_t(HdrSize) - RVA &&
        uint64_t(RVA) + NeededSize <= Data.size())
      return uint64_t(RVA);
    return std::nullopt;
  }

  void recomputeCheckSum() {
    static_assert(offsetof(pe32_header, CheckSum) ==
                      offsetof(pe32plus_header, CheckSum),
                  "PE32 and PE32+ CheckSum offsets must match");
    size_t CheckSumOff =
        static_cast<size_t>(OptHeaderOffset + offsetof(pe32_header, CheckSum));
    uint32_t FinalCheckSum = computePEChecksum(Data, CheckSumOff);
    support::endian::write32le(Data.data() + CheckSumOff, FinalCheckSum);
  }
};

static bool loadPEImage(StringRef Path, PEImage &Img) {
  Img.Path = Path.str();

  // Read file into memory and immediately release the MemoryBuffer so no open
  // file handle or mmap blocks atomic replacement on Windows.
  {
    ErrorOr<std::unique_ptr<MemoryBuffer>> BufOrErr = MemoryBuffer::getFile(
        Path, /*IsText=*/false, /*RequiresNullTerminator=*/false,
        /*IsVolatile=*/true);
    if (!BufOrErr) {
      printError(Path + ": " + BufOrErr.getError().message());
      return false;
    }
    StringRef Bytes = (*BufOrErr)->getBuffer();
    Img.Data.assign(Bytes.bytes_begin(), Bytes.bytes_end());
  }

  const size_t FileSize = Img.Data.size();
  if (FileSize < sizeof(dos_header)) {
    printError(Path + ": not a valid PE image (file too small)");
    return false;
  }

  const auto *DosHdr = reinterpret_cast<const dos_header *>(Img.Data.data());
  if (DosHdr->Magic[0] != 'M' || DosHdr->Magic[1] != 'Z') {
    printError(Path + ": not a valid PE image (missing MZ signature)");
    return false;
  }

  uint32_t PEOffset = DosHdr->AddressOfNewExeHeader;
  if (PEOffset > FileSize ||
      FileSize - PEOffset < 4 + sizeof(coff_file_header)) {
    printError(Path + ": not a valid PE image (invalid PE header offset)");
    return false;
  }

  if (std::memcmp(Img.Data.data() + PEOffset, COFF::PEMagic, 4) != 0) {
    printError(Path + ": not a valid PE image (missing PE\\0\\0 signature)");
    return false;
  }

  uint64_t COFFOffset = uint64_t(PEOffset) + 4;
  Img.COFFOffset = COFFOffset;
  Img.FileHdr =
      reinterpret_cast<coff_file_header *>(Img.Data.data() + COFFOffset);
  uint16_t OptSize = Img.FileHdr->SizeOfOptionalHeader;
  uint64_t OptOffset = COFFOffset + sizeof(coff_file_header);
  if (OptSize < 2 || OptOffset > FileSize || FileSize - OptOffset < OptSize) {
    printError(Path + ": not a valid PE image (missing or truncated optional "
                      "header)");
    return false;
  }

  uint16_t Magic = support::endian::read16le(Img.Data.data() + OptOffset);
  uint64_t FixedOptSize = 0;
  uint32_t HeaderDataDirs = 0;
  if (Magic == COFF::PE32Header::PE32) {
    if (OptSize < sizeof(pe32_header)) {
      printError(Path + ": truncated PE32 optional header");
      return false;
    }
    Img.IsPE32Plus = false;
    Img.PE32 = reinterpret_cast<pe32_header *>(Img.Data.data() + OptOffset);
    FixedOptSize = sizeof(pe32_header);
    HeaderDataDirs = Img.PE32->NumberOfRvaAndSize;
  } else if (Magic == COFF::PE32Header::PE32_PLUS) {
    if (OptSize < sizeof(pe32plus_header)) {
      printError(Path + ": truncated PE32+ optional header");
      return false;
    }
    Img.IsPE32Plus = true;
    Img.PE32Plus =
        reinterpret_cast<pe32plus_header *>(Img.Data.data() + OptOffset);
    FixedOptSize = sizeof(pe32plus_header);
    HeaderDataDirs = Img.PE32Plus->NumberOfRvaAndSize;
  } else {
    printError(Path + ": unsupported PE optional header magic 0x" +
               utohexstr(Magic));
    return false;
  }

  Img.OptHeaderOffset = OptOffset;

  uint64_t DataDirOffset = OptOffset + FixedOptSize;
  Img.DataDirOffset = DataDirOffset;
  uint32_t MaxDataDirs =
      static_cast<uint32_t>((OptSize - FixedOptSize) / sizeof(data_directory));
  Img.NumDataDirs = std::min(HeaderDataDirs, MaxDataDirs);
  Img.DataDirs =
      Img.NumDataDirs > 0
          ? reinterpret_cast<data_directory *>(Img.Data.data() + DataDirOffset)
          : nullptr;

  uint64_t SecOffset = OptOffset + OptSize;
  Img.SecOffset = SecOffset;
  Img.NumSections = Img.FileHdr->NumberOfSections;
  uint64_t SecTableBytes = uint64_t(Img.NumSections) * sizeof(coff_section);
  if (SecOffset > FileSize || FileSize - SecOffset < SecTableBytes) {
    printError(Path + ": truncated PE section table");
    return false;
  }
  Img.Sections =
      Img.NumSections > 0
          ? reinterpret_cast<coff_section *>(Img.Data.data() + SecOffset)
          : nullptr;

  return true;
}

static bool applyBaseRelocations(PEImage &Img, uint64_t Delta) {
  if (Delta == 0)
    return true;
  if (Img.NumDataDirs <= COFF::BASE_RELOCATION_TABLE)
    return true;

  const data_directory &RelocDir = Img.DataDirs[COFF::BASE_RELOCATION_TABLE];
  if (RelocDir.RelativeVirtualAddress == 0 || RelocDir.Size == 0)
    return true;

  std::optional<uint64_t> RelocFileOff =
      Img.rvaToFileOffset(RelocDir.RelativeVirtualAddress, RelocDir.Size);
  if (!RelocFileOff) {
    printError(Img.Path + ": base relocation table RVA 0x" +
               utohexstr(RelocDir.RelativeVirtualAddress) +
               " is out of bounds");
    return false;
  }

  uint64_t Pos = 0;
  const uint64_t TotalSize = RelocDir.Size;
  const uint64_t TableBase = *RelocFileOff;

  while (Pos + sizeof(coff_base_reloc_block_header) <= TotalSize) {
    const auto *BlockHdr = reinterpret_cast<const coff_base_reloc_block_header *>(
        Img.Data.data() + TableBase + Pos);
    uint32_t PageRVA = BlockHdr->PageRVA;
    uint32_t BlockSize = BlockHdr->BlockSize;
    if (BlockSize == 0)
      break;
    if (BlockSize < sizeof(coff_base_reloc_block_header) ||
        BlockSize > TotalSize - Pos ||
        ((BlockSize - sizeof(coff_base_reloc_block_header)) % 2) != 0) {
      printError(Img.Path + ": malformed base relocation block at offset 0x" +
                 utohexstr(Pos));
      return false;
    }

    uint32_t NumEntries =
        (BlockSize - sizeof(coff_base_reloc_block_header)) / 2;
    uint64_t EntriesOff = TableBase + Pos + sizeof(coff_base_reloc_block_header);

    for (uint32_t I = 0; I < NumEntries; ++I) {
      uint16_t RawEntry =
          support::endian::read16le(Img.Data.data() + EntriesOff + uint64_t(I) * 2);
      uint16_t Type = RawEntry >> 12;
      uint16_t PageOff = RawEntry & 0x0FFF;
      uint32_t TargetRVA = PageRVA + PageOff;

      switch (Type) {
      case COFF::IMAGE_REL_BASED_ABSOLUTE:
        break;
      case COFF::IMAGE_REL_BASED_HIGH: {
        std::optional<uint64_t> Off = Img.rvaToFileOffset(TargetRVA, 2);
        if (!Off) {
          printError(Img.Path + ": relocation target RVA 0x" +
                     utohexstr(TargetRVA) + " is out of bounds");
          return false;
        }
        uint16_t Val = support::endian::read16le(Img.Data.data() + *Off);
        Val = static_cast<uint16_t>(Val + static_cast<uint16_t>(Delta >> 16));
        support::endian::write16le(Img.Data.data() + *Off, Val);
        break;
      }
      case COFF::IMAGE_REL_BASED_LOW: {
        std::optional<uint64_t> Off = Img.rvaToFileOffset(TargetRVA, 2);
        if (!Off) {
          printError(Img.Path + ": relocation target RVA 0x" +
                     utohexstr(TargetRVA) + " is out of bounds");
          return false;
        }
        uint16_t Val = support::endian::read16le(Img.Data.data() + *Off);
        Val = static_cast<uint16_t>(Val + static_cast<uint16_t>(Delta));
        support::endian::write16le(Img.Data.data() + *Off, Val);
        break;
      }
      case COFF::IMAGE_REL_BASED_HIGHLOW: {
        std::optional<uint64_t> Off = Img.rvaToFileOffset(TargetRVA, 4);
        if (!Off) {
          printError(Img.Path + ": relocation target RVA 0x" +
                     utohexstr(TargetRVA) + " is out of bounds");
          return false;
        }
        uint32_t Val = support::endian::read32le(Img.Data.data() + *Off);
        Val = static_cast<uint32_t>(Val + static_cast<uint32_t>(Delta));
        support::endian::write32le(Img.Data.data() + *Off, Val);
        break;
      }
      case COFF::IMAGE_REL_BASED_HIGHADJ: {
        if (I + 1 >= NumEntries) {
          printError(Img.Path + ": truncated HIGHADJ base relocation entry");
          return false;
        }
        ++I;
        int16_t LowHalf = static_cast<int16_t>(support::endian::read16le(
            Img.Data.data() + EntriesOff + uint64_t(I) * 2));
        std::optional<uint64_t> Off = Img.rvaToFileOffset(TargetRVA, 2);
        if (!Off) {
          printError(Img.Path + ": relocation target RVA 0x" +
                     utohexstr(TargetRVA) + " is out of bounds");
          return false;
        }
        uint32_t HighVal =
            uint32_t(support::endian::read16le(Img.Data.data() + *Off)) << 16;
        uint32_t Adjusted = HighVal + static_cast<uint32_t>(int32_t(LowHalf)) +
                            static_cast<uint32_t>(Delta) + 0x8000u;
        support::endian::write16le(Img.Data.data() + *Off,
                                   static_cast<uint16_t>(Adjusted >> 16));
        break;
      }
      case COFF::IMAGE_REL_BASED_DIR64: {
        std::optional<uint64_t> Off = Img.rvaToFileOffset(TargetRVA, 8);
        if (!Off) {
          printError(Img.Path + ": relocation target RVA 0x" +
                     utohexstr(TargetRVA) + " is out of bounds");
          return false;
        }
        uint64_t Val = support::endian::read64le(Img.Data.data() + *Off);
        Val += Delta;
        support::endian::write64le(Img.Data.data() + *Off, Val);
        break;
      }
      default:
        printError(Img.Path + ": unsupported base relocation type " +
                   Twine(Type) + " at RVA 0x" + utohexstr(TargetRVA));
        return false;
      }
    }

    Pos += BlockSize;
  }

  return true;
}

static bool allocateSectionSpace(PEImage &Img, uint32_t NeededBytes,
                                 uint32_t &OutRVA, uint64_t &OutFileOff) {
  if (Img.NumSections == 0)
    return false;

  constexpr uint64_t MaxU32 = std::numeric_limits<uint32_t>::max();
  uint32_t SecAlign = std::max<uint32_t>(Img.getSectionAlignment(), 1u);
  uint32_t FileAlign = std::max<uint32_t>(Img.getFileAlignment(), 1u);

  auto tryAllocInSlack = [&](uint16_t SecIdx) -> bool {
    coff_section &Sec = Img.Sections[SecIdx];
    if (Sec.PointerToRawData == 0 || Sec.SizeOfRawData == 0)
      return false;
    uint64_t Used = alignTo(uint64_t(Sec.VirtualSize), 4);
    if (Used > Sec.SizeOfRawData || NeededBytes > Sec.SizeOfRawData - Used)
      return false;
    uint64_t FileOff = uint64_t(Sec.PointerToRawData) + Used;
    if (FileOff > Img.Data.size() || NeededBytes > Img.Data.size() - FileOff)
      return false;
    uint64_t NewVSize = Used + NeededBytes;
    uint64_t NewRVAEnd = uint64_t(Sec.VirtualAddress) + NewVSize;
    uint64_t NewImgEnd = alignTo(NewRVAEnd, SecAlign);
    if (NewVSize > MaxU32 || NewRVAEnd > MaxU32 || NewImgEnd > MaxU32)
      return false;
    if (SecIdx + 1 < Img.NumSections &&
        NewRVAEnd > uint64_t(Img.Sections[SecIdx + 1].VirtualAddress))
      return false;

    Sec.VirtualSize = static_cast<uint32_t>(NewVSize);
    if (NewImgEnd > Img.getSizeOfImage())
      Img.setSizeOfImage(static_cast<uint32_t>(NewImgEnd));

    OutRVA = static_cast<uint32_t>(uint64_t(Sec.VirtualAddress) + Used);
    OutFileOff = FileOff;
    return true;
  };

  // Pass 1: Prefer .rdata slack.
  for (uint16_t I = 0; I < Img.NumSections; ++I) {
    if (getSectionName(Img.Sections[I]) == ".rdata" && tryAllocInSlack(I))
      return true;
  }
  // Pass 2: Any read-only initialized data section slack.
  for (uint16_t I = 0; I < Img.NumSections; ++I) {
    uint32_t C = Img.Sections[I].Characteristics;
    if ((C & COFF::IMAGE_SCN_CNT_INITIALIZED_DATA) &&
        !(C & COFF::IMAGE_SCN_MEM_WRITE) &&
        !(C & COFF::IMAGE_SCN_MEM_DISCARDABLE) && tryAllocInSlack(I))
      return true;
  }
  // Pass 3: Any non-discardable section slack.
  for (uint16_t I = 0; I < Img.NumSections; ++I) {
    if (!(Img.Sections[I].Characteristics & COFF::IMAGE_SCN_MEM_DISCARDABLE) &&
        tryAllocInSlack(I))
      return true;
  }

  // Pass 4: Refuse to grow the file if an Authenticode certificate table or
  // trailing overlay data exists past the last section (extending would
  // overwrite overlay bytes or invalidate signatures).
  if (Img.NumDataDirs > COFF::CERTIFICATE_TABLE) {
    const data_directory &CertDir = Img.DataDirs[COFF::CERTIFICATE_TABLE];
    if (CertDir.RelativeVirtualAddress != 0 || CertDir.Size != 0) {
      printError(Img.Path +
                 ": cannot grow PE image with an Authenticode certificate "
                 "table present");
      return false;
    }
  }

  int LastIdx = -1;
  uint64_t HighestFileEnd = 0;
  uint64_t HighestVirtEnd = Img.getSizeOfHeaders();
  for (uint16_t I = 0; I < Img.NumSections; ++I) {
    const coff_section &Sec = Img.Sections[I];
    uint64_t VSpan = std::max<uint64_t>(Sec.VirtualSize, Sec.SizeOfRawData);
    HighestVirtEnd =
        std::max<uint64_t>(HighestVirtEnd, uint64_t(Sec.VirtualAddress) + VSpan);
    if (Sec.PointerToRawData == 0)
      continue;
    uint64_t End = uint64_t(Sec.PointerToRawData) + Sec.SizeOfRawData;
    if (End >= HighestFileEnd) {
      HighestFileEnd = End;
      LastIdx = I;
    }
  }
  if (LastIdx < 0)
    return false;

  if (HighestFileEnd < Img.Data.size()) {
    printError(Img.Path +
               ": cannot extend last PE section because trailing overlay data "
               "is present");
    return false;
  }

  // Try extending the last raw-backed section only if it is non-discardable
  // and growing its VA will not collide with any subsequent section.
  bool CanExtendLast = !(Img.Sections[LastIdx].Characteristics &
                         COFF::IMAGE_SCN_MEM_DISCARDABLE);
  if (CanExtendLast) {
    uint64_t SecVA = Img.Sections[LastIdx].VirtualAddress;
    uint64_t SecRawPtr = Img.Sections[LastIdx].PointerToRawData;
    uint64_t SecVSize = Img.Sections[LastIdx].VirtualSize;
    uint64_t SecRawSize = Img.Sections[LastIdx].SizeOfRawData;
    uint64_t Used = alignTo(std::max(SecVSize, SecRawSize), 4);
    uint64_t NewVSize = Used + NeededBytes;
    uint64_t NewRawSize = alignTo(NewVSize, FileAlign);
    uint64_t NewRVAEnd = SecVA + NewVSize;
    uint64_t NewImgEnd = alignTo(NewRVAEnd, SecAlign);
    bool FitsNextVA =
        (static_cast<uint16_t>(LastIdx + 1) >= Img.NumSections ||
         NewRVAEnd <= uint64_t(Img.Sections[LastIdx + 1].VirtualAddress));
    if (FitsNextVA && NewVSize <= MaxU32 && NewRawSize <= MaxU32 &&
        NewRVAEnd <= MaxU32 && NewImgEnd <= MaxU32) {
      uint64_t NewFileEnd = SecRawPtr + NewRawSize;
      if (NewFileEnd > Img.Data.size()) {
        Img.Data.resize(static_cast<size_t>(NewFileEnd), 0);
        Img.refreshPointers();
      }
      coff_section &LastSec = Img.Sections[LastIdx];
      LastSec.VirtualSize = static_cast<uint32_t>(NewVSize);
      LastSec.SizeOfRawData = static_cast<uint32_t>(NewRawSize);
      if (NewImgEnd > Img.getSizeOfImage())
        Img.setSizeOfImage(static_cast<uint32_t>(NewImgEnd));

      OutRVA = static_cast<uint32_t>(SecVA + Used);
      OutFileOff = SecRawPtr + Used;
      return true;
    }
  }

  // Pass 5: Append a new read-only .rdata section if there is room in header
  // slack for one additional coff_section header.
  if (Img.NumSections == std::numeric_limits<uint16_t>::max())
    return false;
  uint64_t NewHdrOff =
      Img.SecOffset + uint64_t(Img.NumSections) * sizeof(coff_section);
  uint64_t NewHdrEnd = NewHdrOff + sizeof(coff_section);
  uint64_t MinRawStart = std::min<uint64_t>(Img.getSizeOfHeaders(), Img.Data.size());
  for (uint16_t I = 0; I < Img.NumSections; ++I) {
    if (Img.Sections[I].PointerToRawData != 0)
      MinRawStart =
          std::min<uint64_t>(MinRawStart, Img.Sections[I].PointerToRawData);
  }
  if (NewHdrEnd > MinRawStart)
    return false;
  for (uint32_t D = 0; D < Img.NumDataDirs; ++D) {
    uint64_t DirStart = Img.DataDirs[D].RelativeVirtualAddress;
    uint64_t DirSize = Img.DataDirs[D].Size;
    if (DirStart == 0 || DirSize == 0)
      continue;
    if (D != COFF::CERTIFICATE_TABLE && DirStart >= Img.getSizeOfHeaders())
      continue;
    if (NewHdrOff < DirStart + DirSize && DirStart < NewHdrEnd)
      return false;
  }

  uint64_t NewSecVA = alignTo(HighestVirtEnd, SecAlign);
  uint64_t NewSecRawPtr = alignTo(HighestFileEnd, FileAlign);
  uint64_t NewSecRawSize = alignTo(uint64_t(NeededBytes), FileAlign);
  uint64_t NewImgEnd = alignTo(NewSecVA + NeededBytes, SecAlign);
  if (NewSecVA > MaxU32 || NewSecRawPtr > MaxU32 || NewSecRawSize > MaxU32 ||
      NewImgEnd > MaxU32)
    return false;

  uint64_t NewFileEnd = NewSecRawPtr + NewSecRawSize;
  if (NewFileEnd > Img.Data.size()) {
    Img.Data.resize(static_cast<size_t>(NewFileEnd), 0);
    Img.refreshPointers();
  }

  coff_section NewSec{};
  std::memcpy(NewSec.Name, ".rdata", 6);
  NewSec.VirtualSize = NeededBytes;
  NewSec.VirtualAddress = static_cast<uint32_t>(NewSecVA);
  NewSec.SizeOfRawData = static_cast<uint32_t>(NewSecRawSize);
  NewSec.PointerToRawData = static_cast<uint32_t>(NewSecRawPtr);
  NewSec.Characteristics =
      COFF::IMAGE_SCN_CNT_INITIALIZED_DATA | COFF::IMAGE_SCN_MEM_READ;
  std::memcpy(Img.Data.data() + NewHdrOff, &NewSec, sizeof(NewSec));
  ++Img.NumSections;
  Img.FileHdr->NumberOfSections = Img.NumSections;
  Img.refreshPointers();
  if (NewImgEnd > Img.getSizeOfImage())
    Img.setSizeOfImage(static_cast<uint32_t>(NewImgEnd));

  OutRVA = static_cast<uint32_t>(NewSecVA);
  OutFileOff = NewSecRawPtr;
  return true;
}

static bool applyExDllCharacteristics(PEImage &Img, uint32_t SetMask,
                                      uint32_t ClearMask) {
  std::vector<uint8_t> ExistingDebugEntries;
  uint32_t ExistingCount = 0;

  if (Img.NumDataDirs > COFF::DEBUG_DIRECTORY) {
    const data_directory &DbgDir = Img.DataDirs[COFF::DEBUG_DIRECTORY];
    if (DbgDir.RelativeVirtualAddress != 0 &&
        DbgDir.Size >= sizeof(debug_directory)) {
      std::optional<uint64_t> DbgFileOff =
          Img.rvaToFileOffset(DbgDir.RelativeVirtualAddress, DbgDir.Size);
      if (!DbgFileOff) {
        printError(Img.Path + ": debug directory RVA 0x" +
                   utohexstr(DbgDir.RelativeVirtualAddress) +
                   " is out of bounds");
        return false;
      }

      uint32_t NumEntries =
          static_cast<uint32_t>(DbgDir.Size / sizeof(debug_directory));
      for (uint32_t I = 0; I < NumEntries; ++I) {
        const auto *Entry = reinterpret_cast<const debug_directory *>(
            Img.Data.data() + *DbgFileOff +
            uint64_t(I) * sizeof(debug_directory));
        if (Entry->Type != COFF::IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS)
          continue;

        if (Entry->SizeOfData < sizeof(uint32_t)) {
          printError(Img.Path +
                     ": truncated IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS debug "
                     "directory entry");
          return false;
        }

        std::optional<uint64_t> PayloadOff;
        if (Entry->AddressOfRawData != 0)
          PayloadOff = Img.rvaToFileOffset(Entry->AddressOfRawData,
                                           sizeof(uint32_t));
        else if (Entry->PointerToRawData != 0 &&
                 Entry->PointerToRawData <= Img.Data.size() &&
                 sizeof(uint32_t) <= Img.Data.size() - Entry->PointerToRawData)
          PayloadOff = Entry->PointerToRawData;

        if (!PayloadOff) {
          printError(Img.Path +
                     ": IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS payload is out "
                     "of bounds");
          return false;
        }

        uint32_t Val = support::endian::read32le(Img.Data.data() + *PayloadOff);
        Val = (Val & ~ClearMask) | SetMask;
        support::endian::write32le(Img.Data.data() + *PayloadOff, Val);
        return true;
      }

      ExistingCount = NumEntries;
      size_t ExistingBytes = size_t(NumEntries) * sizeof(debug_directory);
      ExistingDebugEntries.assign(
          Img.Data.data() + *DbgFileOff,
          Img.Data.data() + *DbgFileOff + ExistingBytes);
    }
  }

  // Absent Type=20 entry with only clearing bits requested is a clean no-op.
  if (SetMask == 0)
    return true;

  if (Img.NumDataDirs <= COFF::DEBUG_DIRECTORY) {
    printError(Img.Path +
               ": cannot synthesize IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS: "
               "optional header has no debug directory slot");
    return false;
  }

  uint32_t NewCount = ExistingCount + 1;
  uint32_t NewDirBytes = NewCount * static_cast<uint32_t>(sizeof(debug_directory));
  uint32_t TotalAlloc = NewDirBytes + static_cast<uint32_t>(sizeof(uint32_t));

  uint32_t NewDirRVA = 0;
  uint64_t NewDirFileOff = 0;
  if (!allocateSectionSpace(Img, TotalAlloc, NewDirRVA, NewDirFileOff)) {
    printError(Img.Path +
               ": failed to allocate space for synthesized "
               "IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS entry");
    return false;
  }

  if (!ExistingDebugEntries.empty())
    std::memcpy(Img.Data.data() + NewDirFileOff, ExistingDebugEntries.data(),
                ExistingDebugEntries.size());

  uint32_t PayloadRVA = NewDirRVA + NewDirBytes;
  uint64_t PayloadFileOff = NewDirFileOff + NewDirBytes;

  debug_directory NewEntry{};
  NewEntry.Characteristics = 0;
  NewEntry.TimeDateStamp = Img.FileHdr->TimeDateStamp;
  NewEntry.MajorVersion = 0;
  NewEntry.MinorVersion = 0;
  NewEntry.Type = COFF::IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS;
  NewEntry.SizeOfData = sizeof(uint32_t);
  NewEntry.AddressOfRawData = PayloadRVA;
  NewEntry.PointerToRawData = static_cast<uint32_t>(PayloadFileOff);

  std::memcpy(Img.Data.data() + NewDirFileOff + ExistingDebugEntries.size(),
              &NewEntry, sizeof(NewEntry));
  support::endian::write32le(Img.Data.data() + PayloadFileOff, SetMask);

  Img.DataDirs[COFF::DEBUG_DIRECTORY].RelativeVirtualAddress = NewDirRVA;
  Img.DataDirs[COFF::DEBUG_DIRECTORY].Size = NewDirBytes;
  return true;
}

static bool applyGuardFlags(PEImage &Img, uint32_t SetMask,
                            uint32_t ClearMask) {
  if (Img.NumDataDirs <= COFF::LOAD_CONFIG_TABLE) {
    printError(Img.Path +
               ": cannot update /GUARD LoadConfig flags: image has no load "
               "configuration directory");
    return false;
  }
  const data_directory &LC = Img.DataDirs[COFF::LOAD_CONFIG_TABLE];
  if (LC.RelativeVirtualAddress == 0 || LC.Size == 0) {
    printError(Img.Path +
               ": cannot update /GUARD LoadConfig flags: image has no load "
               "configuration directory");
    return false;
  }

  size_t FieldOff = Img.IsPE32Plus
                        ? offsetof(coff_load_configuration64, GuardFlags)
                        : offsetof(coff_load_configuration32, GuardFlags);
  size_t NeededBytes = FieldOff + sizeof(uint32_t);

  std::optional<uint64_t> FileOff =
      Img.rvaToFileOffset(LC.RelativeVirtualAddress, NeededBytes);
  if (!FileOff) {
    printError(Img.Path +
               ": cannot update /GUARD LoadConfig flags: load configuration "
               "table is truncated or out of bounds");
    return false;
  }

  uint32_t StructSize = support::endian::read32le(Img.Data.data() + *FileOff);
  if (StructSize < NeededBytes) {
    printError(Img.Path +
               ": cannot update /GUARD LoadConfig flags: load configuration "
               "size (" +
               Twine(StructSize) + ") is too small");
    return false;
  }

  uint32_t Val =
      support::endian::read32le(Img.Data.data() + *FileOff + FieldOff);
  Val = (Val & ~ClearMask) | SetMask;
  support::endian::write32le(Img.Data.data() + *FileOff + FieldOff, Val);
  return true;
}

struct BoundForwarderInfo {
  std::string DllName;
  uint32_t TimeDateStamp = 0;
};

struct BoundImportInfo {
  std::string DllName;
  uint32_t TimeDateStamp = 0;
  std::vector<BoundForwarderInfo> Forwarders;
};

struct StagedIATPatch {
  uint64_t FileOff = 0;
  uint64_t Value = 0;
};

static bool findDllInSearchPaths(StringRef DllName, bool WantPE32Plus,
                                 ArrayRef<std::string> SearchDirs,
                                 std::string &FoundPath) {
  for (const std::string &Dir : SearchDirs) {
    SmallString<256> Cand(Dir);
    sys::path::append(Cand, DllName);
    if (sys::fs::exists(Cand)) {
      FoundPath = Cand.str().str();
      return true;
    }
  }
  (void)WantPE32Plus;
  return false;
}

static bool loadCachedDll(StringRef DllName, bool WantPE32Plus,
                          ArrayRef<std::string> SearchDirs,
                          std::map<std::string, std::unique_ptr<PEImage>> &Cache,
                          PEImage *&OutDll) {
  std::string Key = DllName.lower();
  auto It = Cache.find(Key);
  if (It != Cache.end()) {
    OutDll = It->second.get();
    return OutDll != nullptr;
  }

  std::string DllPath;
  if (!findDllInSearchPaths(DllName, WantPE32Plus, SearchDirs, DllPath)) {
    Cache[Key] = nullptr;
    OutDll = nullptr;
    return false;
  }

  auto Loaded = std::make_unique<PEImage>();
  if (!loadPEImage(DllPath, *Loaded) || Loaded->IsPE32Plus != WantPE32Plus) {
    Cache[Key] = nullptr;
    OutDll = nullptr;
    return false;
  }
  OutDll = Loaded.get();
  Cache[Key] = std::move(Loaded);
  return true;
}

static bool resolveExportAddress(
    PEImage &Dll, bool ByOrdinal, uint16_t Ordinal, StringRef SymName,
    uint16_t Hint, ArrayRef<std::string> SearchDirs,
    std::map<std::string, std::unique_ptr<PEImage>> &Cache,
    std::vector<BoundForwarderInfo> &Forwarders, uint64_t &OutVA,
    unsigned Depth = 0) {
  if (Depth > 8 || Dll.NumDataDirs <= COFF::EXPORT_TABLE)
    return false;

  const data_directory &ExpDir = Dll.DataDirs[COFF::EXPORT_TABLE];
  if (ExpDir.RelativeVirtualAddress == 0 ||
      ExpDir.Size < sizeof(export_directory_table_entry))
    return false;

  std::optional<uint64_t> ExpOff =
      Dll.rvaToFileOffset(ExpDir.RelativeVirtualAddress,
                          sizeof(export_directory_table_entry));
  if (!ExpOff)
    return false;

  const auto *Exp = reinterpret_cast<const export_directory_table_entry *>(
      Dll.Data.data() + *ExpOff);
  uint32_t OrdBase = Exp->OrdinalBase;
  uint32_t NumFuncs = Exp->AddressTableEntries;
  uint32_t NumNames = Exp->NumberOfNamePointers;

  uint32_t FuncIdx = 0;
  if (ByOrdinal) {
    if (Ordinal < OrdBase)
      return false;
    FuncIdx = Ordinal - OrdBase;
  } else {
    if (NumNames == 0)
      return false;
    std::optional<uint64_t> NamesOff =
        Dll.rvaToFileOffset(Exp->NamePointerRVA, uint64_t(NumNames) * 4);
    std::optional<uint64_t> OrdsOff =
        Dll.rvaToFileOffset(Exp->OrdinalTableRVA, uint64_t(NumNames) * 2);
    if (!NamesOff || !OrdsOff)
      return false;

    auto readNameAt = [&](uint32_t Idx) -> std::optional<std::string> {
      uint32_t NameRVA =
          support::endian::read32le(Dll.Data.data() + *NamesOff + uint64_t(Idx) * 4);
      return Dll.readCStringAtRVA(NameRVA);
    };

    std::optional<uint32_t> FoundNameIdx;
    if (Hint < NumNames) {
      if (auto N = readNameAt(Hint))
        if (*N == SymName)
          FoundNameIdx = Hint;
    }
    if (!FoundNameIdx) {
      uint32_t Lo = 0, Hi = NumNames;
      while (Lo < Hi) {
        uint32_t Mid = Lo + (Hi - Lo) / 2;
        auto N = readNameAt(Mid);
        if (!N)
          break;
        int Cmp = SymName.compare(*N);
        if (Cmp == 0) {
          FoundNameIdx = Mid;
          break;
        }
        if (Cmp < 0)
          Hi = Mid;
        else
          Lo = Mid + 1;
      }
    }
    if (!FoundNameIdx) {
      for (uint32_t I = 0; I < NumNames; ++I) {
        if (auto N = readNameAt(I)) {
          if (*N == SymName) {
            FoundNameIdx = I;
            break;
          }
        }
      }
    }
    if (!FoundNameIdx)
      return false;
    FuncIdx = support::endian::read16le(Dll.Data.data() + *OrdsOff +
                                        uint64_t(*FoundNameIdx) * 2);
  }

  if (FuncIdx >= NumFuncs)
    return false;

  std::optional<uint64_t> FuncsOff =
      Dll.rvaToFileOffset(Exp->ExportAddressTableRVA, uint64_t(NumFuncs) * 4);
  if (!FuncsOff)
    return false;

  uint32_t ExportRVA =
      support::endian::read32le(Dll.Data.data() + *FuncsOff + uint64_t(FuncIdx) * 4);
  if (ExportRVA == 0)
    return false;

  // Check if ExportRVA points inside the export directory (forwarder string).
  if (ExportRVA >= ExpDir.RelativeVirtualAddress &&
      ExportRVA - ExpDir.RelativeVirtualAddress < ExpDir.Size) {
    auto FwdStr = Dll.readCStringAtRVA(ExportRVA);
    if (!FwdStr)
      return false;
    auto [TargetMod, TargetSym] = StringRef(*FwdStr).split('.');
    if (TargetMod.empty() || TargetSym.empty())
      return false;

    std::string FwdDllName = TargetMod.str();
    if (!StringRef(FwdDllName).contains('.'))
      FwdDllName += ".dll";

    PEImage *FwdDll = nullptr;
    if (!loadCachedDll(FwdDllName, Dll.IsPE32Plus, SearchDirs, Cache, FwdDll))
      return false;

    bool AlreadyRecorded = llvm::any_of(Forwarders, [&](const BoundForwarderInfo &F) {
      return StringRef(F.DllName).equals_insensitive(FwdDllName);
    });
    if (!AlreadyRecorded)
      Forwarders.push_back({FwdDllName, FwdDll->FileHdr->TimeDateStamp});

    bool FwdByOrd = false;
    uint16_t FwdOrd = 0;
    if (TargetSym.consume_front("#")) {
      uint64_t OrdVal = 0;
      if (!parseUInt64(TargetSym, OrdVal) ||
          OrdVal > std::numeric_limits<uint16_t>::max())
        return false;
      FwdByOrd = true;
      FwdOrd = static_cast<uint16_t>(OrdVal);
    }
    return resolveExportAddress(*FwdDll, FwdByOrd, FwdOrd, TargetSym, 0,
                                SearchDirs, Cache, Forwarders, OutVA,
                                Depth + 1);
  }

  OutVA = Dll.getImageBase() + ExportRVA;
  return true;
}

static bool applyBind(PEImage &Img, ArrayRef<std::string> ExplicitSearchPaths) {
  if (Img.getDllCharacteristics() & COFF::IMAGE_DLL_CHARACTERISTICS_NO_BIND) {
    printWarning(Img.Path +
                 ": image has NO_BIND characteristic set; skipping /BIND");
    return true;
  }

  if (Img.NumDataDirs <= COFF::IMPORT_TABLE ||
      Img.NumDataDirs <= COFF::BOUND_IMPORT)
    return true;

  const data_directory &ImpDir = Img.DataDirs[COFF::IMPORT_TABLE];
  if (ImpDir.RelativeVirtualAddress == 0 ||
      ImpDir.Size < sizeof(coff_import_directory_table_entry))
    return true;

  std::optional<uint64_t> ImpTableOff =
      Img.rvaToFileOffset(ImpDir.RelativeVirtualAddress,
                          sizeof(coff_import_directory_table_entry));
  if (!ImpTableOff) {
    printError(Img.Path + ": import table RVA 0x" +
               utohexstr(ImpDir.RelativeVirtualAddress) + " is out of bounds");
    return false;
  }

  // Build ordered DLL search path list.
  std::vector<std::string> SearchDirs(ExplicitSearchPaths.begin(),
                                      ExplicitSearchPaths.end());
  StringRef ImgDir = sys::path::parent_path(Img.Path);
  if (!ImgDir.empty())
    SearchDirs.push_back(ImgDir.str());
  SearchDirs.push_back(".");
  if (std::optional<std::string> SysRoot = sys::Process::GetEnv("SystemRoot")) {
    SmallString<256> SysDir(*SysRoot);
    sys::path::append(SysDir, Img.IsPE32Plus ? "System32" : "SysWOW64");
    SearchDirs.push_back(SysDir.str().str());
  }
  if (std::optional<std::string> EnvPath = sys::Process::GetEnv("PATH")) {
    SmallVector<StringRef, 16> PathDirs;
    StringRef(*EnvPath).split(PathDirs, sys::EnvPathSeparator, /*MaxSplit=*/-1,
                              /*KeepEmpty=*/false);
    for (StringRef D : PathDirs)
      SearchDirs.push_back(D.str());
  }

  std::map<std::string, std::unique_ptr<PEImage>> DllCache;
  std::vector<BoundImportInfo> BoundDescs;
  std::vector<StagedIATPatch> IATPatches;
  std::vector<uint64_t> BoundImpDescOffsets;

  const size_t EntrySize = Img.IsPE32Plus ? 8 : 4;
  const uint64_t OrdinalFlag = Img.IsPE32Plus ? (1ULL << 63) : (1ULL << 31);
  const uint32_t MaxDescs =
      static_cast<uint32_t>(ImpDir.Size / sizeof(coff_import_directory_table_entry));

  for (uint32_t Idx = 0; Idx < MaxDescs; ++Idx) {
    uint64_t DescOff =
        *ImpTableOff + uint64_t(Idx) * sizeof(coff_import_directory_table_entry);
    if (DescOff + sizeof(coff_import_directory_table_entry) > Img.Data.size())
      break;
    const auto *Desc =
        reinterpret_cast<const coff_import_directory_table_entry *>(
            Img.Data.data() + DescOff);
    if (Desc->ImportLookupTableRVA == 0 && Desc->NameRVA == 0 &&
        Desc->ImportAddressTableRVA == 0)
      break;

    auto DllNameOpt = Img.readCStringAtRVA(Desc->NameRVA);
    if (!DllNameOpt || DllNameOpt->empty())
      continue;

    if (Desc->ImportLookupTableRVA == 0) {
      printWarning(Img.Path + ": skipping /BIND for '" + *DllNameOpt +
                   "' (missing ImportLookupTable; binding would overwrite "
                   "import hint/name entries)");
      continue;
    }

    PEImage *Dll = nullptr;
    if (!loadCachedDll(*DllNameOpt, Img.IsPE32Plus, SearchDirs, DllCache,
                       Dll)) {
      printWarning(Img.Path + ": /BIND could not locate imported DLL '" +
                   *DllNameOpt + "'");
      continue;
    }

    uint32_t LookupRVA = Desc->ImportLookupTableRVA;
    uint32_t IatRVA = Desc->ImportAddressTableRVA;
    if (IatRVA == 0)
      continue;

    std::vector<StagedIATPatch> DllPatches;
    std::vector<BoundForwarderInfo> Forwarders;
    bool AllResolved = true;
    bool SawTerminator = false;
    constexpr uint32_t MaxThunksPerDll = 1u << 20;

    for (uint32_t T = 0; T < MaxThunksPerDll; ++T) {
      uint64_t LookupEntryRVA = uint64_t(LookupRVA) + uint64_t(T) * EntrySize;
      uint64_t IatEntryRVA = uint64_t(IatRVA) + uint64_t(T) * EntrySize;
      if (LookupEntryRVA > std::numeric_limits<uint32_t>::max() ||
          IatEntryRVA > std::numeric_limits<uint32_t>::max()) {
        AllResolved = false;
        break;
      }
      std::optional<uint64_t> LookupOff = Img.rvaToFileOffset(
          static_cast<uint32_t>(LookupEntryRVA), EntrySize);
      std::optional<uint64_t> IatOff =
          Img.rvaToFileOffset(static_cast<uint32_t>(IatEntryRVA), EntrySize);
      if (!LookupOff || !IatOff) {
        AllResolved = false;
        break;
      }

      uint64_t Thunk =
          Img.IsPE32Plus
              ? support::endian::read64le(Img.Data.data() + *LookupOff)
              : support::endian::read32le(Img.Data.data() + *LookupOff);
      if (Thunk == 0) {
        SawTerminator = true;
        break;
      }

      uint64_t ResolvedVA = 0;
      if (Thunk & OrdinalFlag) {
        uint16_t Ord = static_cast<uint16_t>(Thunk & 0xFFFFu);
        if (!resolveExportAddress(*Dll, /*ByOrdinal=*/true, Ord, "", 0,
                                  SearchDirs, DllCache, Forwarders,
                                  ResolvedVA)) {
          AllResolved = false;
          break;
        }
      } else {
        uint32_t HintNameRVA = static_cast<uint32_t>(Thunk & 0x7FFFFFFFu);
        std::optional<uint64_t> HintOff = Img.rvaToFileOffset(HintNameRVA, 2);
        auto SymName = Img.readCStringAtRVA(HintNameRVA + 2);
        if (!HintOff || !SymName) {
          AllResolved = false;
          break;
        }
        uint16_t Hint = support::endian::read16le(Img.Data.data() + *HintOff);
        if (!resolveExportAddress(*Dll, /*ByOrdinal=*/false, 0, *SymName, Hint,
                                  SearchDirs, DllCache, Forwarders,
                                  ResolvedVA)) {
          AllResolved = false;
          break;
        }
      }
      DllPatches.push_back({*IatOff, ResolvedVA});
    }

    if (!SawTerminator || !AllResolved || DllPatches.empty()) {
      printWarning(Img.Path + ": /BIND could not resolve all imports from '" +
                   *DllNameOpt + "'");
      continue;
    }

    if (Forwarders.size() > std::numeric_limits<uint16_t>::max()) {
      printWarning(Img.Path + ": /BIND forwarder count exceeds 16-bit limit "
                              "for '" +
                   *DllNameOpt + "'");
      continue;
    }

    BoundDescs.push_back(
        {*DllNameOpt, Dll->FileHdr->TimeDateStamp, std::move(Forwarders)});
    BoundImpDescOffsets.push_back(DescOff);
    IATPatches.insert(IATPatches.end(), DllPatches.begin(), DllPatches.end());
  }

  if (BoundDescs.empty())
    return true;

  // Serialize IMAGE_BOUND_IMPORT_DESCRIPTOR + IMAGE_BOUND_FORWARDER_REF +
  // 8-byte zero terminator + NUL-terminated ASCII module names.
  size_t NumRecords = 1; // trailing null terminator
  for (const BoundImportInfo &B : BoundDescs)
    NumRecords += 1 + B.Forwarders.size();

  if (NumRecords * 8 > std::numeric_limits<uint16_t>::max()) {
    printWarning(Img.Path +
                 ": /BIND bound import descriptor table exceeds 16-bit offset "
                 "range; skipping");
    return true;
  }

  std::vector<uint8_t> Blob(NumRecords * 8, 0);
  std::map<std::string, uint16_t> StringPoolOffsets;
  auto addModuleString = [&](const std::string &Name) -> std::optional<uint16_t> {
    auto It = StringPoolOffsets.find(Name);
    if (It != StringPoolOffsets.end())
      return It->second;
    if (Blob.size() > std::numeric_limits<uint16_t>::max())
      return std::nullopt;
    uint16_t Off = static_cast<uint16_t>(Blob.size());
    Blob.insert(Blob.end(), Name.begin(), Name.end());
    Blob.push_back(0);
    if (Blob.size() & 1)
      Blob.push_back(0);
    StringPoolOffsets[Name] = Off;
    return Off;
  };

  size_t RecPos = 0;
  for (const BoundImportInfo &B : BoundDescs) {
    auto NameOff = addModuleString(B.DllName);
    if (!NameOff) {
      printWarning(Img.Path +
                   ": /BIND bound import string table exceeds 16-bit offset "
                   "range; skipping");
      return true;
    }
    support::endian::write32le(Blob.data() + RecPos, B.TimeDateStamp);
    support::endian::write16le(Blob.data() + RecPos + 4, *NameOff);
    support::endian::write16le(
        Blob.data() + RecPos + 6,
        static_cast<uint16_t>(B.Forwarders.size()));
    RecPos += 8;
    for (const BoundForwarderInfo &F : B.Forwarders) {
      auto FwdNameOff = addModuleString(F.DllName);
      if (!FwdNameOff) {
        printWarning(Img.Path +
                     ": /BIND bound import string table exceeds 16-bit offset "
                     "range; skipping");
        return true;
      }
      support::endian::write32le(Blob.data() + RecPos, F.TimeDateStamp);
      support::endian::write16le(Blob.data() + RecPos + 4, *FwdNameOff);
      support::endian::write16le(Blob.data() + RecPos + 6, 0);
      RecPos += 8;
    }
  }

  // Place Bound Import table in PE header slack after section headers.
  uint64_t SlackStart =
      alignTo(Img.SecOffset + uint64_t(Img.NumSections) * sizeof(coff_section),
              4);
  uint64_t SlackEnd = std::min<uint64_t>(Img.getSizeOfHeaders(), Img.Data.size());
  for (uint16_t I = 0; I < Img.NumSections; ++I) {
    if (Img.Sections[I].PointerToRawData != 0)
      SlackEnd = std::min<uint64_t>(SlackEnd, Img.Sections[I].PointerToRawData);
  }

  if (SlackStart > SlackEnd || Blob.size() > SlackEnd - SlackStart) {
    printWarning(Img.Path +
                 ": insufficient PE header slack for /BIND bound import "
                 "directory; skipping");
    return true;
  }

  // Ensure the target slack does not overlap any other data directory.
  uint64_t TargetEnd = SlackStart + Blob.size();
  for (uint32_t D = 0; D < Img.NumDataDirs; ++D) {
    if (D == COFF::BOUND_IMPORT)
      continue;
    uint64_t DirStart = Img.DataDirs[D].RelativeVirtualAddress;
    uint64_t DirSize = Img.DataDirs[D].Size;
    if (DirStart == 0 || DirSize == 0)
      continue;
    if (D != COFF::CERTIFICATE_TABLE && DirStart >= Img.getSizeOfHeaders())
      continue;
    if (SlackStart < DirStart + DirSize && DirStart < TargetEnd) {
      printWarning(Img.Path +
                   ": PE header slack collides with existing data directory " +
                   Twine(D) + "; skipping /BIND");
      return true;
    }
  }

  // Zero any stale previous BOUND_IMPORT bytes in header slack before writing.
  uint64_t OldBoundOff = Img.DataDirs[COFF::BOUND_IMPORT].RelativeVirtualAddress;
  uint64_t OldBoundSize = Img.DataDirs[COFF::BOUND_IMPORT].Size;
  if (OldBoundOff >= SlackStart && OldBoundSize > 0 &&
      OldBoundOff <= SlackEnd && OldBoundSize <= SlackEnd - OldBoundOff) {
    std::memset(Img.Data.data() + OldBoundOff, 0,
                static_cast<size_t>(OldBoundSize));
  }

  std::memcpy(Img.Data.data() + SlackStart, Blob.data(), Blob.size());
  Img.DataDirs[COFF::BOUND_IMPORT].RelativeVirtualAddress =
      static_cast<uint32_t>(SlackStart);
  Img.DataDirs[COFF::BOUND_IMPORT].Size = static_cast<uint32_t>(Blob.size());

  for (const StagedIATPatch &P : IATPatches) {
    if (Img.IsPE32Plus)
      support::endian::write64le(Img.Data.data() + P.FileOff, P.Value);
    else
      support::endian::write32le(Img.Data.data() + P.FileOff,
                                 static_cast<uint32_t>(P.Value));
  }
  for (uint64_t DescOff : BoundImpDescOffsets) {
    auto *Desc = reinterpret_cast<coff_import_directory_table_entry *>(
        Img.Data.data() + DescOff);
    Desc->TimeDateStamp = 0xFFFFFFFFu;
    Desc->ForwarderChain = 0xFFFFFFFFu;
  }

  return true;
}

static bool applyDependentLoadFlag(PEImage &Img, uint16_t Flag) {
  if (Img.NumDataDirs <= COFF::LOAD_CONFIG_TABLE) {
    printError(Img.Path +
               ": cannot set /DEPENDENTLOADFLAG: image has no load "
               "configuration directory");
    return false;
  }
  const data_directory &LC = Img.DataDirs[COFF::LOAD_CONFIG_TABLE];
  if (LC.RelativeVirtualAddress == 0 || LC.Size == 0) {
    printError(Img.Path +
               ": cannot set /DEPENDENTLOADFLAG: image has no load "
               "configuration directory");
    return false;
  }

  size_t FieldOff =
      Img.IsPE32Plus
          ? offsetof(coff_load_configuration64, DependentLoadFlags)
          : offsetof(coff_load_configuration32, DependentLoadFlags);
  size_t NeededBytes = FieldOff + sizeof(uint16_t);

  std::optional<uint64_t> FileOff =
      Img.rvaToFileOffset(LC.RelativeVirtualAddress, NeededBytes);
  if (!FileOff) {
    printError(Img.Path +
               ": cannot set /DEPENDENTLOADFLAG: load configuration table is "
               "truncated or out of bounds");
    return false;
  }

  uint32_t StructSize = support::endian::read32le(Img.Data.data() + *FileOff);
  if (StructSize < NeededBytes) {
    printError(Img.Path +
               ": cannot set /DEPENDENTLOADFLAG: load configuration size (" +
               Twine(StructSize) + ") is too small");
    return false;
  }

  support::endian::write16le(Img.Data.data() + *FileOff + FieldOff, Flag);
  return true;
}

static bool applyEdits(PEImage &Img, const EditOptions &Opts,
                       std::optional<uint64_t> &RunningRebaseBase) {
  // 1. COFF FileHeader.Characteristics
  if (Opts.FileCharSet || Opts.FileCharClear) {
    uint16_t Chars = Img.FileHdr->Characteristics;
    Chars = static_cast<uint16_t>((Chars & ~Opts.FileCharClear) |
                                  Opts.FileCharSet);
    Img.FileHdr->Characteristics = Chars;
  }

  // 2. OptionalHeader.DLLCharacteristics
  if (Opts.DllCharSet || Opts.DllCharClear) {
    uint16_t DllChars = Img.getDllCharacteristics();
    DllChars = static_cast<uint16_t>((DllChars & ~Opts.DllCharClear) |
                                     Opts.DllCharSet);
    Img.setDllCharacteristics(DllChars);
  }

  // 2b. Extended DLLCharacteristics (IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS)
  if (Opts.ExDllCharSet || Opts.ExDllCharClear) {
    if (!applyExDllCharacteristics(Img, Opts.ExDllCharSet,
                                   Opts.ExDllCharClear))
      return false;
  }

  // 3. OptionalHeader stack / heap sizes
  auto checkPE32Range = [&](StringRef FieldName, uint64_t Val) -> bool {
    if (!Img.IsPE32Plus && Val > std::numeric_limits<uint32_t>::max()) {
      printError(Img.Path + ": " + FieldName + " value 0x" + utohexstr(Val) +
                 " exceeds 32-bit range for PE32 image");
      return false;
    }
    return true;
  };

  if (Opts.StackReserve) {
    if (!checkPE32Range("SizeOfStackReserve", *Opts.StackReserve))
      return false;
    if (Img.IsPE32Plus)
      Img.PE32Plus->SizeOfStackReserve = *Opts.StackReserve;
    else
      Img.PE32->SizeOfStackReserve = static_cast<uint32_t>(*Opts.StackReserve);
  }
  if (Opts.StackCommit) {
    if (!checkPE32Range("SizeOfStackCommit", *Opts.StackCommit))
      return false;
    if (Img.IsPE32Plus)
      Img.PE32Plus->SizeOfStackCommit = *Opts.StackCommit;
    else
      Img.PE32->SizeOfStackCommit = static_cast<uint32_t>(*Opts.StackCommit);
  }
  if (Opts.HeapReserve) {
    if (!checkPE32Range("SizeOfHeapReserve", *Opts.HeapReserve))
      return false;
    if (Img.IsPE32Plus)
      Img.PE32Plus->SizeOfHeapReserve = *Opts.HeapReserve;
    else
      Img.PE32->SizeOfHeapReserve = static_cast<uint32_t>(*Opts.HeapReserve);
  }
  if (Opts.HeapCommit) {
    if (!checkPE32Range("SizeOfHeapCommit", *Opts.HeapCommit))
      return false;
    if (Img.IsPE32Plus)
      Img.PE32Plus->SizeOfHeapCommit = *Opts.HeapCommit;
    else
      Img.PE32->SizeOfHeapCommit = static_cast<uint32_t>(*Opts.HeapCommit);
  }

  // 4. OptionalHeader subsystem & versions (note: /SUBSYSTEM leaves OSVersion
  // untouched, matching real editbin.exe).
  if (Opts.Subsystem) {
    if (Img.IsPE32Plus)
      Img.PE32Plus->Subsystem = *Opts.Subsystem;
    else
      Img.PE32->Subsystem = *Opts.Subsystem;
  }
  if (Opts.MajorSubsystemVersion) {
    if (Img.IsPE32Plus) {
      Img.PE32Plus->MajorSubsystemVersion = *Opts.MajorSubsystemVersion;
      Img.PE32Plus->MinorSubsystemVersion = *Opts.MinorSubsystemVersion;
    } else {
      Img.PE32->MajorSubsystemVersion = *Opts.MajorSubsystemVersion;
      Img.PE32->MinorSubsystemVersion = *Opts.MinorSubsystemVersion;
    }
  }
  if (Opts.MajorOSVersion) {
    if (Img.IsPE32Plus) {
      Img.PE32Plus->MajorOperatingSystemVersion = *Opts.MajorOSVersion;
      Img.PE32Plus->MinorOperatingSystemVersion = *Opts.MinorOSVersion;
    } else {
      Img.PE32->MajorOperatingSystemVersion = *Opts.MajorOSVersion;
      Img.PE32->MinorOperatingSystemVersion = *Opts.MinorOSVersion;
    }
  }
  if (Opts.MajorImageVersion) {
    if (Img.IsPE32Plus) {
      Img.PE32Plus->MajorImageVersion = *Opts.MajorImageVersion;
      Img.PE32Plus->MinorImageVersion = *Opts.MinorImageVersion;
    } else {
      Img.PE32->MajorImageVersion = *Opts.MajorImageVersion;
      Img.PE32->MinorImageVersion = *Opts.MinorImageVersion;
    }
  }

  // 5. Section header modifications
  for (const SectionEdit &Edit : Opts.SectionEdits) {
    bool Found = false;
    for (uint16_t I = 0; I < Img.NumSections; ++I) {
      coff_section &Sec = Img.Sections[I];
      if (getSectionName(Sec) != Edit.Name)
        continue;
      Found = true;
      if (Edit.NewName) {
        std::memset(Sec.Name, 0, COFF::NameSize);
        std::memcpy(Sec.Name, Edit.NewName->data(), Edit.NewName->size());
      }
      if (Edit.SetMask || Edit.ClearMask) {
        uint32_t Chars = Sec.Characteristics;
        Chars = (Chars & ~Edit.ClearMask) | Edit.SetMask;
        Sec.Characteristics = Chars;
      }
    }
    if (!Found)
      printWarning("section '" + Edit.Name + "' not found in '" + Img.Path +
                   "'");
  }

  // 6. LoadConfig DependentLoadFlags & GuardFlags
  if (Opts.DependentLoadFlag) {
    if (!applyDependentLoadFlag(Img, *Opts.DependentLoadFlag))
      return false;
  }
  if (Opts.GuardFlagsSet || Opts.GuardFlagsClear) {
    if (!applyGuardFlags(Img, Opts.GuardFlagsSet, Opts.GuardFlagsClear))
      return false;
  }

  // 6b. Bind imports (/BIND)
  if (Opts.Bind) {
    if (!applyBind(Img, Opts.BindSearchPaths))
      return false;
  }

  // 7. Rebase (ImageBase + base relocations + TimeDateStamp)
  if (Opts.Rebase) {
    constexpr uint64_t Granularity = 0x10000;
    uint64_t Base = 0;
    bool UseRunning =
        RunningRebaseBase &&
        (Opts.RebaseBase || Img.IsPE32Plus ||
         *RunningRebaseBase <= std::numeric_limits<uint32_t>::max());
    if (UseRunning) {
      Base = *RunningRebaseBase;
    } else if (Img.IsPE32Plus) {
      bool IsDLL = (Img.FileHdr->Characteristics & COFF::IMAGE_FILE_DLL) != 0;
      Base = IsDLL ? 0x180000000ULL : 0x140000000ULL;
    } else {
      Base = 0x10000000ULL;
    }

    uint64_t AlignedSize =
        std::max<uint64_t>(Granularity, alignTo(uint64_t(Img.getSizeOfImage()),
                                                Granularity));
    uint64_t NewBase = 0;
    if (Opts.RebaseDown) {
      if (Base < AlignedSize) {
        printError(Img.Path + ": rebase address 0x" + utohexstr(Base) +
                   " underflows image size");
        return false;
      }
      NewBase = alignDown(Base - AlignedSize, Granularity);
      RunningRebaseBase = NewBase;
    } else {
      NewBase = alignTo(Base, Granularity);
      RunningRebaseBase = alignTo(NewBase + AlignedSize, Granularity);
    }

    if (!Img.IsPE32Plus && NewBase > std::numeric_limits<uint32_t>::max()) {
      printError(Img.Path + ": rebase address 0x" + utohexstr(NewBase) +
                 " exceeds 32-bit range for PE32 image");
      return false;
    }

    uint64_t OldBase = Img.getImageBase();
    uint64_t Delta = NewBase - OldBase;
    if (Delta != 0 &&
        (Img.FileHdr->Characteristics & COFF::IMAGE_FILE_RELOCS_STRIPPED)) {
      printWarning(Img.Path +
                   ": base relocations are stripped; cannot rebase image");
    } else {
      if (!applyBaseRelocations(Img, Delta))
        return false;
      Img.setImageBase(NewBase);
      Img.FileHdr->TimeDateStamp = getCurrentTimestamp();
    }
  }

  // Always recompute PE CheckSum when modifying a PE file, matching
  // editbin.exe behavior.
  Img.recomputeCheckSum();
  return true;
}

static bool writePEImageAtomically(const PEImage &Img) {
  unsigned Flags = 0;
  sys::fs::file_status Stat;
  if (!sys::fs::status(Img.Path, Stat) &&
      (Stat.permissions() & sys::fs::owner_exe) != sys::fs::no_perms)
    Flags |= FileOutputBuffer::F_executable;

  Expected<std::unique_ptr<FileOutputBuffer>> OutOrErr =
      FileOutputBuffer::create(Img.Path, Img.Data.size(), Flags);
  if (!OutOrErr) {
    printError(Img.Path + ": " + toString(OutOrErr.takeError()));
    return false;
  }

  std::unique_ptr<FileOutputBuffer> OutBuf = std::move(*OutOrErr);
  std::copy(Img.Data.begin(), Img.Data.end(), OutBuf->getBufferStart());
  if (Error E = OutBuf->commit()) {
    printError(Img.Path + ": " + toString(std::move(E)));
    return false;
  }
  return true;
}

} // namespace

int llvm_editbin_main(int Argc, char **Argv, const ToolContext &) {
  BumpPtrAllocator Alloc;
  StringSaver Saver(Alloc);
  SmallVector<const char *, 64> ExpandedArgs;
  for (int I = 1; I < Argc; ++I)
    ExpandedArgs.push_back(Argv[I]);

  if (!cl::ExpandResponseFiles(Saver, cl::TokenizeWindowsCommandLine,
                               ExpandedArgs)) {
    printError("failed to expand response file");
    return 1;
  }

  EditBinOptTable Table;
  unsigned MissingArgIndex = 0;
  unsigned MissingArgCount = 0;
  InputArgList Args =
      Table.ParseArgs(ExpandedArgs, MissingArgIndex, MissingArgCount);

  if (MissingArgCount) {
    printError("missing argument to '" +
               StringRef(Args.getArgString(MissingArgIndex)) + "'");
    return 1;
  }

  if (Args.hasArg(OPT_help)) {
    Table.printHelp(outs(), "llvm-editbin [options] file...",
                    "LLVM PE/COFF Binary Editor");
    return 0;
  }

  for (Arg *A : Args.filtered(OPT_UNKNOWN))
    printWarning("ignoring unknown option '" + A->getAsString(Args) + "'");

  EditOptions Opts;
  std::vector<std::string> InputFiles;

  for (Arg *A : Args) {
    switch (A->getOption().getID()) {
    case OPT_INPUT:
      InputFiles.push_back(A->getValue());
      break;
    case OPT_nologo:
    case OPT_UNKNOWN:
      break;
    case OPT_largeaddressaware:
      Opts.setFileChar(COFF::IMAGE_FILE_LARGE_ADDRESS_AWARE, true);
      break;
    case OPT_largeaddressaware_no:
      Opts.setFileChar(COFF::IMAGE_FILE_LARGE_ADDRESS_AWARE, false);
      break;
    case OPT_swaprun:
      if (!parseSwapRun(A->getValue(), Opts))
        return 1;
      break;
    case OPT_highentropyva:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_HIGH_ENTROPY_VA, true);
      break;
    case OPT_highentropyva_no:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_HIGH_ENTROPY_VA, false);
      break;
    case OPT_dynamicbase:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_DYNAMIC_BASE, true);
      break;
    case OPT_dynamicbase_no:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_DYNAMIC_BASE, false);
      break;
    case OPT_integritycheck:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_FORCE_INTEGRITY, true);
      break;
    case OPT_integritycheck_no:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_FORCE_INTEGRITY, false);
      break;
    case OPT_nxcompat:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_NX_COMPAT, true);
      break;
    case OPT_nxcompat_no:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_NX_COMPAT, false);
      break;
    case OPT_allowisolation:
      // Inverted bit: ALLOWISOLATION clears NO_ISOLATION.
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_NO_ISOLATION, false);
      break;
    case OPT_allowisolation_no:
      // Inverted bit: ALLOWISOLATION:NO sets NO_ISOLATION.
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_NO_ISOLATION, true);
      break;
    case OPT_allowbind:
      // Inverted bit: ALLOWBIND clears NO_BIND.
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_NO_BIND, false);
      break;
    case OPT_allowbind_no:
      // Inverted bit: ALLOWBIND:NO sets NO_BIND.
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_NO_BIND, true);
      break;
    case OPT_appcontainer:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_APPCONTAINER, true);
      break;
    case OPT_appcontainer_no:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_APPCONTAINER, false);
      break;
    case OPT_guard:
      if (!parseGuard(A->getValue(), Opts))
        return 1;
      break;
    case OPT_tsaware:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_TERMINAL_SERVER_AWARE,
                      true);
      break;
    case OPT_tsaware_no:
      Opts.setDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_TERMINAL_SERVER_AWARE,
                      false);
      break;
    case OPT_cetcompat:
      Opts.setExDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_EX_CET_COMPAT, true);
      break;
    case OPT_cetcompat_no:
      Opts.setExDllChar(COFF::IMAGE_DLL_CHARACTERISTICS_EX_CET_COMPAT, false);
      break;
    case OPT_stack:
      if (!parseReserveCommit("/STACK", A->getValue(), Opts.StackReserve,
                              Opts.StackCommit))
        return 1;
      Opts.HasEdits = true;
      break;
    case OPT_heap:
      if (!parseReserveCommit("/HEAP", A->getValue(), Opts.HeapReserve,
                              Opts.HeapCommit))
        return 1;
      Opts.HasEdits = true;
      break;
    case OPT_subsystem:
      if (!parseSubsystem(A->getValue(), Opts))
        return 1;
      break;
    case OPT_osversion: {
      uint16_t Major = 0, Minor = 0;
      if (!parseVersion(A->getValue(), Major, Minor)) {
        printError("invalid /OSVERSION argument: '" + StringRef(A->getValue()) +
                   "'");
        return 1;
      }
      Opts.MajorOSVersion = Major;
      Opts.MinorOSVersion = Minor;
      Opts.HasEdits = true;
      break;
    }
    case OPT_version: {
      uint16_t Major = 0, Minor = 0;
      if (!parseVersion(A->getValue(), Major, Minor)) {
        printError("invalid /VERSION argument: '" + StringRef(A->getValue()) +
                   "'");
        return 1;
      }
      Opts.MajorImageVersion = Major;
      Opts.MinorImageVersion = Minor;
      Opts.HasEdits = true;
      break;
    }
    case OPT_release:
      Opts.HasEdits = true;
      break;
    case OPT_bind:
      Opts.Bind = true;
      Opts.HasEdits = true;
      break;
    case OPT_bind_colon:
      if (!parseBind(A->getValue(), Opts))
        return 1;
      break;
    case OPT_errorreport:
      if (!parseErrorReport(A->getValue()))
        return 1;
      break;
    case OPT_ws:
      if (!parseWS(A->getValue(), Opts))
        return 1;
      break;
    case OPT_rebase:
      Opts.Rebase = true;
      Opts.HasEdits = true;
      break;
    case OPT_rebase_colon:
      if (!parseRebase(A->getValue(), Opts))
        return 1;
      break;
    case OPT_section:
      if (!parseSectionEdit(A->getValue(), Opts))
        return 1;
      break;
    case OPT_dependentloadflag: {
      uint64_t FlagVal = 0;
      if (!parseUInt64(A->getValue(), FlagVal) ||
          FlagVal > std::numeric_limits<uint16_t>::max()) {
        printError("invalid /DEPENDENTLOADFLAG argument: '" +
                   StringRef(A->getValue()) + "'");
        return 1;
      }
      Opts.DependentLoadFlag = static_cast<uint16_t>(FlagVal);
      Opts.HasEdits = true;
      break;
    }
    default:
      break;
    }
  }

  if (Opts.DllCharSet & COFF::IMAGE_DLL_CHARACTERISTICS_APPCONTAINER) {
    if (Opts.DllCharClear & COFF::IMAGE_DLL_CHARACTERISTICS_DYNAMIC_BASE)
      printWarning("'/APPCONTAINER' is incompatible with '/DYNAMICBASE:NO'");
    if (Opts.DllCharClear & COFF::IMAGE_DLL_CHARACTERISTICS_NX_COMPAT)
      printWarning("'/APPCONTAINER' is incompatible with '/NXCOMPAT:NO'");
  }
  if ((Opts.FileCharClear & COFF::IMAGE_FILE_LARGE_ADDRESS_AWARE) &&
      (Opts.DllCharSet & COFF::IMAGE_DLL_CHARACTERISTICS_HIGH_ENTROPY_VA))
    printWarning("'/HIGHENTROPYVA' is incompatible with '/LARGEADDRESSAWARE:NO'");

  if (InputFiles.empty()) {
    printError("no input file specified");
    return 1;
  }

  std::optional<uint64_t> RunningRebaseBase = Opts.RebaseBase;

  for (const std::string &File : InputFiles) {
    PEImage Img;
    if (!loadPEImage(File, Img))
      return 1;
    if (!Opts.HasEdits)
      continue;
    if (!applyEdits(Img, Opts, RunningRebaseBase))
      return 1;
    if (!writePEImageAtomically(Img))
      return 1;
  }

  return 0;
}
