//===- llvm-mt.cpp - Merge .manifest files ---------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// Merge .manifest files.  This is intended to be a platform-independent port
// of Microsoft's mt.exe.
//
//===---------------------------------------------------------------------===//

#include "llvm/ADT/SmallVector.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Config/llvm-config.h" // for LLVM_ON_UNIX
#include "llvm/Object/COFF.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Driver.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/FileOutputBuffer.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/PrettyStackTrace.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/Signals.h"
#include "llvm/Support/StringSaver.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/WindowsManifest/WindowsManifestMerger.h"

#ifdef _WIN32
#include "llvm/Support/Windows/WindowsSupport.h"
#include "llvm/Support/WindowsError.h"
#endif

#include <optional>
#include <system_error>

using namespace llvm;

namespace {

enum ID {
  OPT_INVALID = 0, // This is not an option ID.
#define OPTION(...) LLVM_MAKE_OPT_ID(__VA_ARGS__),
#include "Opts.inc"
#undef OPTION
};

using namespace llvm::opt;
#define OPTTABLE_CODE
#include "Opts.inc"

class MtOptTable : public opt::OptTable {
public:
  MtOptTable() : opt::OptTable(optionTables(), true) {}
};

struct ResourceSpec {
  std::string File;
  bool IsNumericID = true;
  uint16_t ID = 1; // CREATEPROCESS_MANIFEST_RESOURCE_ID
  std::string Name;
};

struct InputItem {
  bool IsResource = false;
  std::string FilePath;
  ResourceSpec ResSpec;
};

struct ExtractedManifest {
  std::unique_ptr<MemoryBuffer> Buffer;
  uint16_t LangID = 0;
};

} // namespace

[[noreturn]] static void reportError(Twine Msg) {
  WithColor::error(errs(), "llvm-mt") << Msg << '\n';
  exit(1);
}

static void reportError(StringRef Input, std::error_code EC) {
  reportError(Twine(Input) + ": " + EC.message());
}

static void error(Error EC) {
  if (EC)
    handleAllErrors(std::move(EC), [&](const ErrorInfoBase &EI) {
      reportError(EI.message());
    });
}

static ResourceSpec parseResourceSpec(StringRef SpecStr, StringRef FlagName) {
  if (SpecStr.empty())
    reportError(Twine("'") + FlagName + "' requires a file path");

  ResourceSpec Spec;
  size_t SemiPos = SpecStr.rfind(';');
  size_t LastSlash = SpecStr.find_last_of("/\\");
  if (SemiPos != StringRef::npos &&
      (LastSlash == StringRef::npos || SemiPos > LastSlash)) {
    StringRef FilePart = SpecStr.slice(0, SemiPos);
    StringRef IdPart = SpecStr.slice(SemiPos + 1, StringRef::npos);
    if (FilePart.empty())
      reportError(Twine("'") + FlagName + "' requires a file path");
    Spec.File = FilePart.str();

    if (!IdPart.empty()) {
      if (IdPart.starts_with("#")) {
        uint16_t ParsedID = 0;
        if (IdPart.drop_front().getAsInteger(10, ParsedID) || ParsedID == 0)
          reportError(Twine("invalid resource ID '") + IdPart + "' in '" +
                      FlagName + "'");
        Spec.IsNumericID = true;
        Spec.ID = ParsedID;
      } else {
        uint16_t ParsedID = 0;
        if (!IdPart.getAsInteger(10, ParsedID) && ParsedID != 0) {
          Spec.IsNumericID = true;
          Spec.ID = ParsedID;
        } else {
          Spec.IsNumericID = false;
          Spec.Name = IdPart.str();
        }
      }
    }
  } else {
    Spec.File = SpecStr.str();
  }
  return Spec;
}

static bool convertUTF16LEToUTF8(ArrayRef<UTF16> Src, std::string &Out) {
  if (!sys::IsBigEndianHost)
    return convertUTF16ToUTF8String(Src, Out);
  std::vector<UTF16> EndianCorrected(Src.size() + 1);
  EndianCorrected[0] = UNI_UTF16_BYTE_ORDER_MARK_SWAPPED;
  llvm::copy(Src, EndianCorrected.begin() + 1);
  return convertUTF16ToUTF8String(ArrayRef<UTF16>(EndianCorrected), Out);
}

static Expected<std::optional<ExtractedManifest>>
extractManifestFromPE(const ResourceSpec &Spec, bool AllowMissing) {
  // Use IsVolatile=true so the file is read into memory and the OS file handle
  // is closed immediately before any subsequent BeginUpdateResourceW call.
  ErrorOr<std::unique_ptr<MemoryBuffer>> FileOrErr = MemoryBuffer::getFile(
      Spec.File, /*IsText=*/false, /*RequiresNullTerminator=*/false,
      /*IsVolatile=*/true);
  if (!FileOrErr)
    return createStringError(FileOrErr.getError(), "%s: %s", Spec.File.c_str(),
                             FileOrErr.getError().message().c_str());

  Expected<std::unique_ptr<object::COFFObjectFile>> ObjOrErr =
      object::COFFObjectFile::create((*FileOrErr)->getMemBufferRef());
  if (!ObjOrErr)
    return createStringError(inconvertibleErrorCode(), "%s: %s",
                             Spec.File.c_str(),
                             toString(ObjOrErr.takeError()).c_str());

  object::COFFObjectFile *Obj = ObjOrErr->get();

  auto NoResourceSection = [&]() -> Expected<std::optional<ExtractedManifest>> {
    if (AllowMissing)
      return std::optional<ExtractedManifest>(std::nullopt);
    return createStringError(inconvertibleErrorCode(),
                             "no resource section found in '%s'",
                             Spec.File.c_str());
  };

  // For PE images, if the RESOURCE_TABLE data directory is absent or zero-sized
  // (for example, an image with no .rsrc section or an empty .rsrc section),
  // report a clear diagnostic instead of failing later on a short stream read.
  const object::data_directory *DataDir =
      Obj->getDataDirectory(COFF::RESOURCE_TABLE);
  if (Obj->getDOSHeader() &&
      (!DataDir || DataDir->RelativeVirtualAddress == 0 ||
       DataDir->Size == 0))
    return NoResourceSection();

  std::optional<object::SectionRef> RsrcSection;
  for (const object::SectionRef &S : Obj->sections()) {
    Expected<StringRef> NameOrErr = S.getName();
    if (!NameOrErr)
      return NameOrErr.takeError();
    if (*NameOrErr == ".rsrc" || *NameOrErr == ".rsrc$01") {
      RsrcSection = S;
      break;
    }
  }
  if (!RsrcSection && DataDir && DataDir->RelativeVirtualAddress != 0) {
    uint64_t RsrcVA = DataDir->RelativeVirtualAddress + Obj->getImageBase();
    for (const object::SectionRef &S : Obj->sections()) {
      if (RsrcVA >= S.getAddress() && RsrcVA < S.getAddress() + S.getSize()) {
        RsrcSection = S;
        break;
      }
    }
  }
  if (!RsrcSection)
    return NoResourceSection();

  Expected<StringRef> RsrcContentsOrErr = RsrcSection->getContents();
  if (!RsrcContentsOrErr)
    return RsrcContentsOrErr.takeError();
  if (RsrcContentsOrErr->size() < sizeof(object::coff_resource_dir_table))
    return NoResourceSection();

  object::ResourceSectionRef RSR;
  if (Error LoadErr = RSR.load(Obj, *RsrcSection)) {
    if (AllowMissing) {
      consumeError(std::move(LoadErr));
      return std::optional<ExtractedManifest>(std::nullopt);
    }
    return createStringError(inconvertibleErrorCode(), "%s: %s",
                             Spec.File.c_str(),
                             toString(std::move(LoadErr)).c_str());
  }

  auto NotFound = [&]() -> Expected<std::optional<ExtractedManifest>> {
    if (AllowMissing)
      return std::optional<ExtractedManifest>(std::nullopt);
    return createStringError(inconvertibleErrorCode(),
                             "%s: manifest resource not found",
                             Spec.File.c_str());
  };

  Expected<const object::coff_resource_dir_table &> BaseTableOrErr =
      RSR.getBaseTable();
  if (!BaseTableOrErr)
    return BaseTableOrErr.takeError();
  const object::coff_resource_dir_table &BaseTable = *BaseTableOrErr;

  // Level 1: Find RT_MANIFEST (type ID 24).
  constexpr uint32_t RTManifestTypeID = 24;
  const object::coff_resource_dir_entry *TypeEntry = nullptr;
  uint32_t BaseTotal =
      BaseTable.NumberOfNameEntries + BaseTable.NumberOfIDEntries;
  for (uint32_t I = BaseTable.NumberOfNameEntries; I < BaseTotal; ++I) {
    auto EntryOrErr = RSR.getTableEntry(BaseTable, I);
    if (!EntryOrErr)
      return EntryOrErr.takeError();
    if (EntryOrErr->Identifier.ID == RTManifestTypeID &&
        EntryOrErr->Offset.isSubDir()) {
      TypeEntry = &*EntryOrErr;
      break;
    }
  }
  if (!TypeEntry)
    return NotFound();

  auto TypeTableOrErr = RSR.getEntrySubDir(*TypeEntry);
  if (!TypeTableOrErr)
    return TypeTableOrErr.takeError();
  const object::coff_resource_dir_table &TypeTable = *TypeTableOrErr;

  // Level 2: Match resource ID or name.
  const object::coff_resource_dir_entry *NameEntry = nullptr;
  if (Spec.IsNumericID) {
    uint32_t TypeTotal =
        TypeTable.NumberOfNameEntries + TypeTable.NumberOfIDEntries;
    for (uint32_t I = TypeTable.NumberOfNameEntries; I < TypeTotal; ++I) {
      auto EntryOrErr = RSR.getTableEntry(TypeTable, I);
      if (!EntryOrErr)
        return EntryOrErr.takeError();
      if (EntryOrErr->Identifier.ID == Spec.ID &&
          EntryOrErr->Offset.isSubDir()) {
        NameEntry = &*EntryOrErr;
        break;
      }
    }
  } else {
    for (uint32_t I = 0; I < TypeTable.NumberOfNameEntries; ++I) {
      auto EntryOrErr = RSR.getTableEntry(TypeTable, I);
      if (!EntryOrErr)
        return EntryOrErr.takeError();
      auto NameUTF16OrErr = RSR.getEntryNameString(*EntryOrErr);
      if (!NameUTF16OrErr)
        return NameUTF16OrErr.takeError();
      std::string NameUTF8;
      if (convertUTF16LEToUTF8(*NameUTF16OrErr, NameUTF8) &&
          StringRef(NameUTF8).equals_insensitive(Spec.Name) &&
          EntryOrErr->Offset.isSubDir()) {
        NameEntry = &*EntryOrErr;
        break;
      }
    }
  }
  if (!NameEntry)
    return NotFound();

  auto NameTableOrErr = RSR.getEntrySubDir(*NameEntry);
  if (!NameTableOrErr)
    return NameTableOrErr.takeError();
  const object::coff_resource_dir_table &NameTable = *NameTableOrErr;

  // Level 3: Find first data leaf (language entry).
  uint32_t NameTotal =
      NameTable.NumberOfNameEntries + NameTable.NumberOfIDEntries;
  for (uint32_t I = 0; I < NameTotal; ++I) {
    auto LangEntryOrErr = RSR.getTableEntry(NameTable, I);
    if (!LangEntryOrErr)
      return LangEntryOrErr.takeError();
    if (LangEntryOrErr->Offset.isSubDir())
      continue;
    auto DataEntryOrErr = RSR.getEntryData(*LangEntryOrErr);
    if (!DataEntryOrErr)
      return DataEntryOrErr.takeError();
    auto ContentsOrErr = RSR.getContents(*DataEntryOrErr);
    if (!ContentsOrErr)
      return ContentsOrErr.takeError();

    ExtractedManifest Result;
    Result.Buffer = MemoryBuffer::getMemBufferCopy(*ContentsOrErr, Spec.File);
    Result.LangID = static_cast<uint16_t>(LangEntryOrErr->Identifier.ID);
    return std::optional<ExtractedManifest>(std::move(Result));
  }

  return NotFound();
}

static Error updateResourceInPE(const ResourceSpec &Spec,
                                StringRef ManifestBytes,
                                std::optional<uint16_t> ExistingLangID) {
#ifdef _WIN32
  SmallVector<wchar_t, 128> WidePath;
  if (std::error_code EC = sys::windows::widenPath(Spec.File, WidePath))
    return createStringError(EC, "failed to convert path '%s'",
                             Spec.File.c_str());
  if (WidePath.empty() || WidePath.back() != L'\0')
    WidePath.push_back(L'\0');

  HANDLE Handle = BeginUpdateResourceW(WidePath.data(),
                                       /*bDeleteExistingResources=*/FALSE);
  if (!Handle)
    return createStringError(mapWindowsError(::GetLastError()),
                             "BeginUpdateResourceW failed for '%s'",
                             Spec.File.c_str());

  std::wstring WideResName;
  LPCWSTR ResName = nullptr;
  if (Spec.IsNumericID) {
    ResName = MAKEINTRESOURCEW(Spec.ID);
  } else {
    SmallVector<UTF16, 32> UTF16Name;
    if (!convertUTF8ToUTF16String(Spec.Name, UTF16Name)) {
      EndUpdateResourceW(Handle, /*fDiscard=*/TRUE);
      return createStringError(inconvertibleErrorCode(),
                               "invalid UTF-8 resource name '%s'",
                               Spec.Name.c_str());
    }
    if (!UTF16Name.empty() && UTF16Name.back() == 0)
      UTF16Name.pop_back();
    WideResName.assign(UTF16Name.begin(), UTF16Name.end());
    ResName = WideResName.c_str();
  }

  WORD LangID =
      ExistingLangID.value_or(MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US));
  BOOL Updated = UpdateResourceW(
      Handle, MAKEINTRESOURCEW(24), ResName, LangID,
      const_cast<char *>(ManifestBytes.data()),
      static_cast<DWORD>(ManifestBytes.size()));
  if (!Updated) {
    DWORD Err = ::GetLastError();
    EndUpdateResourceW(Handle, /*fDiscard=*/TRUE);
    return createStringError(mapWindowsError(Err),
                             "UpdateResourceW failed for '%s'",
                             Spec.File.c_str());
  }

  if (!EndUpdateResourceW(Handle, /*fDiscard=*/FALSE))
    return createStringError(mapWindowsError(::GetLastError()),
                             "EndUpdateResourceW failed for '%s'",
                             Spec.File.c_str());

  return Error::success();
#else
  (void)Spec;
  (void)ManifestBytes;
  (void)ExistingLangID;
  return createStringError(
      inconvertibleErrorCode(),
      "updating PE resources ('-outputresource:'/'-updateresource:') is only "
      "supported on Windows");
#endif
}

[[noreturn]] static void reportInvalidOption(const MtOptTable &T,
                                             StringRef ArgString) {
  std::string Diag;
  raw_string_ostream OS(Diag);
  OS << "invalid option '" << ArgString << "'";

  std::string Nearest;
  if (T.findNearest(ArgString, Nearest) < 2)
    OS << ", did you mean '" << Nearest << "'?";

  reportError(OS.str());
}

int llvm_mt_main(int Argc, char **Argv, const llvm::ToolContext &) {
  BumpPtrAllocator Alloc;
  StringSaver Saver(Alloc);

  SmallVector<const char *, 20> ExpandedArgs(Argv + 1, Argv + Argc);
  cl::ExpandResponseFiles(Saver, cl::TokenizeWindowsCommandLine, ExpandedArgs);

  MtOptTable T;
  unsigned MAI, MAC;
  opt::InputArgList InputArgs = T.ParseArgs(ExpandedArgs, MAI, MAC);
  if (MAC)
    reportError(Twine("missing argument for '") +
                InputArgs.getArgString(MAI) + "'");

  std::vector<InputItem> Inputs;
  size_t ManifestFileCount = 0;
  std::string SingleManifestFile;
  bool InManifestList = false;

  for (auto *Arg : InputArgs) {
    if (Arg->getOption().matches(OPT_manifest)) {
      InputItem Item;
      Item.IsResource = false;
      Item.FilePath = Arg->getValue();
      Inputs.push_back(std::move(Item));
      ++ManifestFileCount;
      if (ManifestFileCount == 1)
        SingleManifestFile = Arg->getValue();
      InManifestList = true;
      continue;
    }
    if (Arg->getOption().matches(OPT_INPUT)) {
      if (InManifestList) {
        InputItem Item;
        Item.IsResource = false;
        Item.FilePath = Arg->getValue();
        Inputs.push_back(std::move(Item));
        ++ManifestFileCount;
        continue;
      }
      reportInvalidOption(T, Arg->getAsString(InputArgs));
    }
    if (Arg->getOption().matches(OPT_UNKNOWN))
      reportInvalidOption(T, Arg->getAsString(InputArgs));

    InManifestList = false;

    if (Arg->getOption().matches(OPT_input_resource)) {
      InputItem Item;
      Item.IsResource = true;
      Item.ResSpec =
          parseResourceSpec(Arg->getValue(), Arg->getOption().getName());
      Inputs.push_back(std::move(Item));
      continue;
    }

    if (Arg->getOption().matches(OPT_unsupported)) {
      outs() << "llvm-mt: ignoring unsupported '" << Arg->getOption().getName()
             << "' option\n";
    }
  }

  if (InputArgs.hasArg(OPT_help)) {
    T.printHelp(outs(), "llvm-mt [options] file...", "Manifest Tool", false);
    return 0;
  }

  bool HasOutputResource = InputArgs.hasArg(OPT_output_resource);
  bool HasUpdateResource = InputArgs.hasArg(OPT_update_resource);
  if (HasOutputResource && HasUpdateResource)
    reportError("cannot specify both '-outputresource:' and '-updateresource:'");

  std::optional<ResourceSpec> OutputResSpec;
  if (HasOutputResource) {
    opt::Arg *Arg = InputArgs.getLastArg(OPT_output_resource);
    StringRef SpecVal =
        Arg->getNumValues() > 0 ? StringRef(Arg->getValue()) : StringRef();
    OutputResSpec = parseResourceSpec(SpecVal, Arg->getOption().getName());
  } else if (HasUpdateResource) {
    opt::Arg *Arg = InputArgs.getLastArg(OPT_update_resource);
    StringRef SpecVal =
        Arg->getNumValues() > 0 ? StringRef(Arg->getValue()) : StringRef();
    OutputResSpec = parseResourceSpec(SpecVal, Arg->getOption().getName());
  }

  if (Inputs.empty() && !HasUpdateResource)
    reportError("no input file specified");

  bool HasOutFile = InputArgs.hasArg(OPT_out);
  StringRef OutputFile;
  if (HasOutFile) {
    OutputFile = InputArgs.getLastArgValue(OPT_out);
  } else if (!OutputResSpec) {
    if (Inputs.size() == 1 && !Inputs[0].IsResource) {
      HasOutFile = true;
      OutputFile = SingleManifestFile;
    } else {
      reportError("no output file specified");
    }
  }

  windows_manifest::WindowsManifestMerger Merger;
  size_t MergedCount = 0;
  std::optional<ExtractedManifest> ExistingResManifest;

  if (HasUpdateResource) {
    auto ExtractedOrErr =
        extractManifestFromPE(*OutputResSpec, /*AllowMissing=*/!Inputs.empty());
    if (!ExtractedOrErr)
      error(ExtractedOrErr.takeError());
    ExistingResManifest = std::move(*ExtractedOrErr);
    if (ExistingResManifest) {
      error(Merger.merge(*ExistingResManifest->Buffer));
      ++MergedCount;
    }
  }

  for (const InputItem &Item : Inputs) {
    if (!Item.IsResource) {
      ErrorOr<std::unique_ptr<MemoryBuffer>> ManifestOrErr =
          MemoryBuffer::getFile(Item.FilePath);
      if (!ManifestOrErr)
        reportError(Item.FilePath, ManifestOrErr.getError());
      error(Merger.merge(*ManifestOrErr.get()));
      ++MergedCount;
    } else {
      auto ExtractedOrErr =
          extractManifestFromPE(Item.ResSpec, /*AllowMissing=*/false);
      if (!ExtractedOrErr)
        error(ExtractedOrErr.takeError());
      error(Merger.merge(*(*ExtractedOrErr)->Buffer));
      ++MergedCount;
    }
  }

  if (MergedCount == 0)
    reportError("no input file specified");

  std::unique_ptr<MemoryBuffer> OutputBuffer = Merger.getMergedManifest();
  if (!OutputBuffer)
    reportError("empty manifest not written");

  // If targeting a PE resource via -outputresource:, inspect any existing
  // manifest resource so we can preserve its language ID and support
  // -notify_update comparisons.
  if (HasOutputResource) {
    auto ExtractedOrErr =
        extractManifestFromPE(*OutputResSpec, /*AllowMissing=*/true);
    if (!ExtractedOrErr)
      error(ExtractedOrErr.takeError());
    ExistingResManifest = std::move(*ExtractedOrErr);
  }

  bool Changed = false;
  if (InputArgs.hasArg(OPT_notify_update)) {
    if (HasOutFile) {
      ErrorOr<std::unique_ptr<MemoryBuffer>> OutBuffOrErr =
          MemoryBuffer::getFile(OutputFile);
      bool Same = false;
      if (OutBuffOrErr) {
        const std::unique_ptr<MemoryBuffer> &FileBuffer = *OutBuffOrErr;
        Same = std::equal(
            OutputBuffer->getBufferStart(), OutputBuffer->getBufferEnd(),
            FileBuffer->getBufferStart(), FileBuffer->getBufferEnd());
      }
      if (!Same)
        Changed = true;
    }
    if (OutputResSpec) {
      bool Same = false;
      if (ExistingResManifest) {
        Same = ExistingResManifest->Buffer->getBuffer() ==
               OutputBuffer->getBuffer();
      }
      if (!Same)
        Changed = true;
    }
  }

  if (HasOutFile) {
    Expected<std::unique_ptr<FileOutputBuffer>> FileOrErr =
        FileOutputBuffer::create(OutputFile, OutputBuffer->getBufferSize());
    if (!FileOrErr)
      reportError(OutputFile, errorToErrorCode(FileOrErr.takeError()));
    std::unique_ptr<FileOutputBuffer> FileBuffer = std::move(*FileOrErr);
    std::copy(OutputBuffer->getBufferStart(), OutputBuffer->getBufferEnd(),
              FileBuffer->getBufferStart());
    error(FileBuffer->commit());
  }

  if (OutputResSpec) {
#ifdef _WIN32
    if (!InputArgs.hasArg(OPT_notify_update) || Changed) {
      std::optional<uint16_t> ExistingLangID;
      if (ExistingResManifest)
        ExistingLangID = ExistingResManifest->LangID;
      error(updateResourceInPE(*OutputResSpec, OutputBuffer->getBuffer(),
                               ExistingLangID));
    }
#else
    error(updateResourceInPE(*OutputResSpec, OutputBuffer->getBuffer(),
                             std::nullopt));
#endif
  }

  int ExitCode = 0;
  if (InputArgs.hasArg(OPT_notify_update) && Changed) {
#if LLVM_ON_UNIX
    ExitCode = 0xbb;
#elif defined(_WIN32)
    ExitCode = 0x41020001;
#endif
  }
  return ExitCode;
}
