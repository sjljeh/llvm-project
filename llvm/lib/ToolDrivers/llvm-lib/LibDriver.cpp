//===- LibDriver.cpp - lib.exe-compatible driver --------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Defines an interface to a lib.exe-compatible driver that also understands
// bitcode files. Used by llvm-lib and lld-link /lib.
//
//===----------------------------------------------------------------------===//

#include "llvm/ToolDrivers/llvm-lib/LibDriver.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Bitcode/BitcodeReader.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/Object/ArchiveWriter.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/COFFModuleDefinition.h"
#include "llvm/Object/SymbolicFile.h"
#include "llvm/Object/WindowsMachineFlag.h"
#include "llvm/Object/WindowsResource.h"
#include "llvm/Option/Arg.h"
#include "llvm/Option/ArgList.h"
#include "llvm/Option/OptTable.h"
#include "llvm/Option/Option.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/StringSaver.h"
#include "llvm/Support/raw_ostream.h"
#include <optional>

using namespace llvm;
using namespace llvm::object;

namespace {

enum {
  OPT_INVALID = 0,
#define OPTION(...) LLVM_MAKE_OPT_ID(__VA_ARGS__),
#include "Options.inc"
#undef OPTION
};

using namespace llvm::opt;
#define OPTTABLE_CODE
#include "Options.inc"

class LibOptTable : public opt::OptTable {
public:
  LibOptTable() : opt::OptTable(optionTables(), true) {}
};
} // namespace

static std::string getDefaultOutputPath(const NewArchiveMember &FirstMember) {
  SmallString<128> Val = FirstMember.MemberName;
  sys::path::replace_extension(Val, ".lib");
  return std::string(Val);
}

static std::string normalizeWarningCode(StringRef Code) {
  std::string Lower = Code.trim().lower();
  if (StringRef(Lower).starts_with("lnk"))
    Lower.erase(0, 3);
  return Lower;
}

namespace {
struct WarningConfig {
  bool AllAsErrors = false;
  StringSet<> SpecificAsErrors;
  StringSet<> Ignored;

  bool isIgnored(StringRef Code) const {
    return Ignored.contains(normalizeWarningCode(Code));
  }

  bool isError(StringRef Code) const {
    return AllAsErrors ||
           SpecificAsErrors.contains(normalizeWarningCode(Code));
  }
};
} // namespace

static std::string normalizeMemberPath(StringRef Path) {
  std::string S = Path.lower();
  llvm::replace(S, '\\', '/');
  while (StringRef(S).starts_with("./"))
    S.erase(0, 2);
  return S;
}

static bool memberNameMatches(StringRef MemberName, StringRef Target) {
  std::string NormMember = normalizeMemberPath(MemberName);
  std::string NormTarget = normalizeMemberPath(Target);
  if (NormMember == NormTarget)
    return true;
  if (!StringRef(NormTarget).contains('/')) {
    StringRef MemberFile =
        sys::path::filename(NormMember, sys::path::Style::posix);
    if (MemberFile == NormTarget)
      return true;
  }
  return false;
}

static std::vector<StringRef> getSearchPaths(opt::InputArgList *Args,
                                             StringSaver &Saver) {
  std::vector<StringRef> Ret;
  // Add current directory as first item of the search path.
  Ret.push_back("");

  // Add /libpath flags.
  for (auto *Arg : Args->filtered(OPT_libpath))
    Ret.push_back(Arg->getValue());

  // Add $LIB.
  std::optional<std::string> EnvOpt = sys::Process::GetEnv("LIB");
  if (!EnvOpt)
    return Ret;
  StringRef Env = Saver.save(*EnvOpt);
  while (!Env.empty()) {
    StringRef Path;
    std::tie(Path, Env) = Env.split(';');
    Ret.push_back(Path);
  }
  return Ret;
}

// Opens a file. Path has to be resolved already. (used for def file)
std::unique_ptr<MemoryBuffer> openFile(const Twine &Path) {
  ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> MB =
      MemoryBuffer::getFile(Path, /*IsText=*/true);

  if (std::error_code EC = MB.getError()) {
    llvm::errs() << "cannot open file " << Path << ": " << EC.message() << "\n";
    return nullptr;
  }

  return std::move(*MB);
}

static std::string findInputFile(StringRef File, ArrayRef<StringRef> Paths) {
  for (StringRef Dir : Paths) {
    SmallString<128> Path = Dir;
    sys::path::append(Path, File);
    if (sys::fs::exists(Path))
      return std::string(Path);
  }
  return "";
}

static void fatalOpenError(llvm::Error E, Twine File) {
  if (!E)
    return;
  handleAllErrors(std::move(E), [&](const llvm::ErrorInfoBase &EIB) {
    llvm::errs() << "error opening '" << File << "': " << EIB.message() << '\n';
    exit(1);
  });
}

static void doList(opt::InputArgList &Args, ArrayRef<StringRef> SearchPaths) {
  // lib.exe prints the contents of the first archive file.
  std::unique_ptr<MemoryBuffer> B;
  for (auto *Arg : Args.filtered(OPT_INPUT)) {
    std::string Path = findInputFile(Arg->getValue(), SearchPaths);
    if (Path.empty())
      Path = Arg->getValue();
    // Create or open the archive object.
    ErrorOr<std::unique_ptr<MemoryBuffer>> MaybeBuf = MemoryBuffer::getFile(
        Path, /*IsText=*/false, /*RequiresNullTerminator=*/false);
    fatalOpenError(errorCodeToError(MaybeBuf.getError()), Path);

    if (identify_magic(MaybeBuf.get()->getBuffer()) == file_magic::archive) {
      B = std::move(MaybeBuf.get());
      break;
    }
  }

  // lib.exe doesn't print an error if no .lib files are passed.
  if (!B)
    return;

  Error Err = Error::success();
  object::Archive Archive(B->getMemBufferRef(), Err);
  fatalOpenError(std::move(Err), B->getBufferIdentifier());

  std::vector<StringRef> Names;
  for (auto &C : Archive.children(Err)) {
    Expected<StringRef> NameOrErr = C.getName();
    fatalOpenError(NameOrErr.takeError(), B->getBufferIdentifier());
    Names.push_back(NameOrErr.get());
  }
  fatalOpenError(std::move(Err), B->getBufferIdentifier());

  std::unique_ptr<raw_fd_ostream> FileOS;
  raw_ostream *OS = &llvm::outs();
  if (auto *ListArg = Args.getLastArg(OPT_lst, OPT_lst_file)) {
    if (ListArg->getOption().matches(OPT_lst_file) &&
        !StringRef(ListArg->getValue()).empty()) {
      std::error_code EC;
      FileOS = std::make_unique<raw_fd_ostream>(ListArg->getValue(), EC,
                                                sys::fs::OF_Text);
      if (EC) {
        llvm::errs() << "cannot open file " << ListArg->getValue() << ": "
                     << EC.message() << "\n";
        exit(1);
      }
      OS = FileOS.get();
    }
  }

  for (auto Name : reverse(Names))
    *OS << Name << '\n';
}

static int doExtract(opt::InputArgList &Args, ArrayRef<StringRef> SearchPaths,
                     StringRef OutputPath) {
  StringRef Target = Args.getLastArgValue(OPT_extract);
  if (Target.empty()) {
    llvm::errs() << "missing member name for /extract:\n";
    return 1;
  }

  std::unique_ptr<MemoryBuffer> B;
  for (auto *Arg : Args.filtered(OPT_INPUT)) {
    std::string Path = findInputFile(Arg->getValue(), SearchPaths);
    if (Path.empty())
      Path = Arg->getValue();
    ErrorOr<std::unique_ptr<MemoryBuffer>> MaybeBuf = MemoryBuffer::getFile(
        Path, /*IsText=*/false, /*RequiresNullTerminator=*/false);
    fatalOpenError(errorCodeToError(MaybeBuf.getError()), Path);

    if (identify_magic(MaybeBuf.get()->getBuffer()) == file_magic::archive) {
      B = std::move(MaybeBuf.get());
      break;
    }
  }

  if (!B) {
    llvm::errs() << "no archive input file specified for /extract:\n";
    return 1;
  }

  Error Err = Error::success();
  object::Archive Archive(B->getMemBufferRef(), Err);
  fatalOpenError(std::move(Err), B->getBufferIdentifier());

  std::string NormTarget = normalizeMemberPath(Target);
  std::optional<StringRef> ExactData;
  std::string ExactName;
  std::optional<StringRef> FallbackData;
  std::string FallbackName;

  for (auto &C : Archive.children(Err)) {
    Expected<StringRef> NameOrErr = C.getName();
    fatalOpenError(NameOrErr.takeError(), B->getBufferIdentifier());
    StringRef Name = *NameOrErr;
    if (!memberNameMatches(Name, Target))
      continue;
    Expected<StringRef> BufOrErr = C.getBuffer();
    fatalOpenError(BufOrErr.takeError(), B->getBufferIdentifier());
    if (normalizeMemberPath(Name) == NormTarget) {
      ExactData = *BufOrErr;
      ExactName = Name.str();
      break;
    }
    if (!FallbackData) {
      FallbackData = *BufOrErr;
      FallbackName = Name.str();
    }
  }
  fatalOpenError(std::move(Err), B->getBufferIdentifier());

  if (!ExactData && !FallbackData) {
    llvm::errs() << "member '" << Target << "' not found in '"
                 << B->getBufferIdentifier() << "'\n";
    return 1;
  }

  StringRef MemberData = ExactData ? *ExactData : *FallbackData;
  StringRef MatchedName =
      ExactData ? StringRef(ExactName) : StringRef(FallbackName);
  std::string Dest =
      OutputPath.empty()
          ? std::string(
                sys::path::filename(MatchedName, sys::path::Style::windows))
          : std::string(OutputPath);

  std::error_code EC;
  raw_fd_ostream OS(Dest, EC, sys::fs::OF_None);
  if (EC) {
    llvm::errs() << "cannot open file " << Dest << ": " << EC.message() << "\n";
    return 1;
  }
  OS.write(MemberData.data(), MemberData.size());
  OS.close();
  if (OS.has_error()) {
    llvm::errs() << "error writing file " << Dest << ": "
                 << OS.error().message() << "\n";
    OS.clear_error();
    return 1;
  }
  return 0;
}

static Expected<COFF::MachineTypes> getCOFFFileMachine(MemoryBufferRef MB) {
  std::error_code EC;
  auto Obj = object::COFFObjectFile::create(MB);
  if (!Obj)
    return Obj.takeError();

  uint16_t Machine = (*Obj)->getMachine();
  if (Machine != COFF::IMAGE_FILE_MACHINE_ALPHA &&
      Machine != COFF::IMAGE_FILE_MACHINE_ALPHA64 &&
      Machine != COFF::IMAGE_FILE_MACHINE_I386 &&
      Machine != COFF::IMAGE_FILE_MACHINE_AMD64 &&
      Machine != COFF::IMAGE_FILE_MACHINE_IA64 &&
      Machine != COFF::IMAGE_FILE_MACHINE_R4000 &&
      Machine != COFF::IMAGE_FILE_MACHINE_POWERPC &&
      Machine != COFF::IMAGE_FILE_MACHINE_RISCV64 &&
      Machine != COFF::IMAGE_FILE_MACHINE_ARMNT && !COFF::isAnyArm64(Machine)) {
    return createStringError(inconvertibleErrorCode(),
                             "unknown machine: " + std::to_string(Machine));
  }

  return static_cast<COFF::MachineTypes>(Machine);
}

static Expected<COFF::MachineTypes> getBitcodeFileMachine(MemoryBufferRef MB) {
  Expected<std::string> TripleStr = getBitcodeTargetTriple(MB);
  if (!TripleStr)
    return TripleStr.takeError();

  Triple T(*TripleStr);
  switch (T.getArch()) {
  case Triple::alpha32:
    return COFF::IMAGE_FILE_MACHINE_ALPHA;
  case Triple::alpha:
    return COFF::IMAGE_FILE_MACHINE_ALPHA64;
  case Triple::x86:
    return COFF::IMAGE_FILE_MACHINE_I386;
  case Triple::x86_64:
    return COFF::IMAGE_FILE_MACHINE_AMD64;
  case Triple::ia64:
    return COFF::IMAGE_FILE_MACHINE_IA64;
  case Triple::arm:
  case Triple::thumb:
    return COFF::IMAGE_FILE_MACHINE_ARMNT;
  case Triple::aarch64:
    return T.isWindowsArm64EC() ? COFF::IMAGE_FILE_MACHINE_ARM64EC
                                : COFF::IMAGE_FILE_MACHINE_ARM64;
  case Triple::mipsel:
    return COFF::IMAGE_FILE_MACHINE_R4000;
  case Triple::ppcle:
    return COFF::IMAGE_FILE_MACHINE_POWERPC;
  case Triple::riscv64:
    return COFF::IMAGE_FILE_MACHINE_RISCV64;
  default:
    return createStringError(inconvertibleErrorCode(),
                             "unknown arch in target triple: " + *TripleStr);
  }
}

static bool machineMatches(COFF::MachineTypes LibMachine,
                           COFF::MachineTypes FileMachine) {
  if (LibMachine == FileMachine)
    return true;
  // ARM64EC mode allows both pure ARM64, ARM64EC and X64 objects to be mixed in
  // the archive.
  switch (LibMachine) {
  case COFF::IMAGE_FILE_MACHINE_ARM64:
    return FileMachine == COFF::IMAGE_FILE_MACHINE_ARM64X;
  case COFF::IMAGE_FILE_MACHINE_ARM64EC:
  case COFF::IMAGE_FILE_MACHINE_ARM64X:
    return COFF::isAnyArm64(FileMachine) ||
           FileMachine == COFF::IMAGE_FILE_MACHINE_AMD64;
  default:
    return false;
  }
}

static void appendFile(std::vector<NewArchiveMember> &Members,
                       COFF::MachineTypes &LibMachine,
                       std::string &LibMachineSource, MemoryBufferRef MB) {
  file_magic Magic = identify_magic(MB.getBuffer());

  if (Magic != file_magic::coff_object && Magic != file_magic::bitcode &&
      Magic != file_magic::archive && Magic != file_magic::windows_resource &&
      Magic != file_magic::coff_import_library) {
    llvm::errs() << MB.getBufferIdentifier()
                 << ": not a COFF object, bitcode, archive, import library or "
                    "resource file\n";
    exit(1);
  }

  // If a user attempts to add an archive to another archive, llvm-lib doesn't
  // handle the first archive file as a single file. Instead, it extracts all
  // members from the archive and add them to the second archive. This behavior
  // is for compatibility with Microsoft's lib command.
  if (Magic == file_magic::archive) {
    Error Err = Error::success();
    object::Archive Archive(MB, Err);
    fatalOpenError(std::move(Err), MB.getBufferIdentifier());

    for (auto &C : Archive.children(Err)) {
      Expected<MemoryBufferRef> ChildMB = C.getMemoryBufferRef();
      if (!ChildMB) {
        handleAllErrors(ChildMB.takeError(), [&](const ErrorInfoBase &EIB) {
          llvm::errs() << MB.getBufferIdentifier() << ": " << EIB.message()
                       << "\n";
        });
        exit(1);
      }

      appendFile(Members, LibMachine, LibMachineSource, *ChildMB);
    }

    fatalOpenError(std::move(Err), MB.getBufferIdentifier());
    return;
  }

  // Check that all input files have the same machine type.
  // Mixing normal objects and LTO bitcode files is fine as long as they
  // have the same machine type.
  // Doing this here duplicates the header parsing work that writeArchive()
  // below does, but it's not a lot of work and it's a bit awkward to do
  // in writeArchive() which needs to support many tools, can't assume the
  // input is COFF, and doesn't have a good way to report errors.
  if (Magic == file_magic::coff_object || Magic == file_magic::bitcode) {
    Expected<COFF::MachineTypes> MaybeFileMachine =
        (Magic == file_magic::coff_object) ? getCOFFFileMachine(MB)
                                           : getBitcodeFileMachine(MB);
    if (!MaybeFileMachine) {
      handleAllErrors(MaybeFileMachine.takeError(),
                      [&](const ErrorInfoBase &EIB) {
                        llvm::errs() << MB.getBufferIdentifier() << ": "
                                     << EIB.message() << "\n";
                      });
      exit(1);
    }
    COFF::MachineTypes FileMachine = *MaybeFileMachine;

    // FIXME: Once lld-link rejects multiple resource .obj files:
    // Call convertResToCOFF() on .res files and add the resulting
    // COFF file to the .lib output instead of adding the .res file, and remove
    // this check. See PR42180.
    if (FileMachine != COFF::IMAGE_FILE_MACHINE_UNKNOWN) {
      if (LibMachine == COFF::IMAGE_FILE_MACHINE_UNKNOWN) {
        if (FileMachine == COFF::IMAGE_FILE_MACHINE_ARM64EC) {
            llvm::errs() << MB.getBufferIdentifier() << ": file machine type "
                         << machineToStr(FileMachine)
                         << " conflicts with inferred library machine type,"
                         << " use /machine:arm64ec or /machine:arm64x\n";
            exit(1);
        }
        LibMachine = FileMachine;
        LibMachineSource =
            (" (inferred from earlier file '" + MB.getBufferIdentifier() + "')")
                .str();
      } else if (!machineMatches(LibMachine, FileMachine)) {
        llvm::errs() << MB.getBufferIdentifier() << ": file machine type "
                     << machineToStr(FileMachine)
                     << " conflicts with library machine type "
                     << machineToStr(LibMachine) << LibMachineSource << '\n';
        exit(1);
      }
    }
  }

  Members.emplace_back(MB);
}

static Error collectDefinedSymbols(MemoryBufferRef MB, LLVMContext &Context,
                                   StringSet<> &Symbols) {
  file_magic Magic = identify_magic(MB.getBuffer());
  if (Magic == file_magic::archive) {
    Error Err = Error::success();
    object::Archive Archive(MB, Err);
    if (Err)
      return Err;

    for (auto &C : Archive.children(Err)) {
      Expected<MemoryBufferRef> ChildMB = C.getMemoryBufferRef();
      if (!ChildMB) {
        consumeError(std::move(Err));
        return ChildMB.takeError();
      }
      if (Error E = collectDefinedSymbols(*ChildMB, Context, Symbols)) {
        consumeError(std::move(Err));
        return E;
      }
    }
    return Err;
  }

  if (Magic != file_magic::coff_object && Magic != file_magic::bitcode &&
      Magic != file_magic::coff_import_library)
    return Error::success();

  Expected<std::unique_ptr<SymbolicFile>> Obj =
      SymbolicFile::createSymbolicFile(MB, Magic, &Context);
  if (!Obj)
    return Obj.takeError();

  for (BasicSymbolRef Sym : (*Obj)->symbols()) {
    Expected<uint32_t> Flags = Sym.getFlags();
    if (!Flags)
      return Flags.takeError();
    if (!(*Flags & BasicSymbolRef::SF_Global) ||
        (*Flags & BasicSymbolRef::SF_Undefined))
      continue;

    SmallString<128> Name;
    raw_svector_ostream OS(Name);
    if (Error E = Sym.printName(OS))
      return E;
    Symbols.insert(Name);
  }
  return Error::success();
}

static bool isDecoratedExportName(StringRef Name) {
  return Name.starts_with("@") || Name.starts_with("?") || Name.contains('@');
}

static StringRef findMangledSymbol(StringRef Name, const StringSet<> &Symbols,
                                   COFF::MachineTypes Machine) {
  if (auto It = Symbols.find(Name); It != Symbols.end())
    return It->getKey();

  auto IsDigits = [](StringRef S) {
    return !S.empty() && llvm::all_of(S, isDigit);
  };

  SmallVector<StringRef, 2> Matches;
  if (Machine == COFF::IMAGE_FILE_MACHINE_I386) {
    if (!Name.starts_with("_"))
      return {};
    StringRef Base = Name.drop_front();
    std::string StdcallPrefix = (Name + "@").str();
    std::string FastcallPrefix = ("@" + Base + "@").str();
    std::string VectorcallPrefix = (Base + "@@").str();
    std::string CxxPrefix = ("?" + Base + "@@Y").str();

    for (const auto &Entry : Symbols) {
      StringRef Sym = Entry.getKey();
      if ((Sym.starts_with(StdcallPrefix) &&
           IsDigits(Sym.drop_front(StdcallPrefix.size()))) ||
          (Sym.starts_with(FastcallPrefix) &&
           IsDigits(Sym.drop_front(FastcallPrefix.size()))) ||
          (Sym.starts_with(VectorcallPrefix) &&
           IsDigits(Sym.drop_front(VectorcallPrefix.size()))) ||
          Sym.starts_with(CxxPrefix))
        Matches.push_back(Sym);
    }
  } else {
    std::string VectorcallPrefix = (Name + "@@").str();
    std::string CxxPrefix = ("?" + Name + "@@Y").str();
    for (const auto &Entry : Symbols) {
      StringRef Sym = Entry.getKey();
      if ((Machine == COFF::IMAGE_FILE_MACHINE_AMD64 &&
           Sym.starts_with(VectorcallPrefix) &&
           IsDigits(Sym.drop_front(VectorcallPrefix.size()))) ||
          Sym.starts_with(CxxPrefix))
        Matches.push_back(Sym);
    }
  }

  // Only apply decoration when there is a single unambiguous candidate so
  // symbol selection never depends on StringSet hash iteration order.
  if (Matches.size() == 1)
    return Matches[0];
  return {};
}

static void applyExportDecorations(MutableArrayRef<COFFShortExport> Exports,
                                   const StringSet<> &Symbols,
                                   COFF::MachineTypes Machine) {
  if (Symbols.empty())
    return;
  for (COFFShortExport &Export : Exports) {
    if (Export.Data || isDecoratedExportName(Export.Name) ||
        (!Export.ExtName.empty() && isDecoratedExportName(Export.ExtName)) ||
        StringRef(Export.Name).contains('.'))
      continue;
    if (StringRef Mangled = findMangledSymbol(Export.Name, Symbols, Machine);
        !Mangled.empty())
      Export.SymbolName = Mangled.str();
  }
}

static Expected<COFFShortExport>
parseExportOption(StringRef Spec, COFF::MachineTypes Machine) {
  COFFShortExport E;
  auto [NamePart, Rest] = Spec.split(',');
  if (size_t EqEq = NamePart.find("=="); EqEq != StringRef::npos) {
    E.Name = NamePart.slice(0, EqEq).str();
    E.ImportName = NamePart.slice(EqEq + 2, StringRef::npos).str();
  } else if (size_t Eq = NamePart.find('='); Eq != StringRef::npos) {
    E.ExtName = NamePart.slice(0, Eq).str();
    E.Name = NamePart.slice(Eq + 1, StringRef::npos).str();
  } else {
    E.Name = NamePart.str();
  }

  if (E.Name.empty())
    return createStringError(inconvertibleErrorCode(),
                             "invalid /export: option '%s'",
                             Spec.str().c_str());

  if (Machine == COFF::IMAGE_FILE_MACHINE_I386) {
    if (!isDecoratedExportName(E.Name) &&
        (E.ExtName.empty() || !StringRef(E.Name).contains('.')))
      E.Name = "_" + E.Name;
    if (!E.ExtName.empty() && !isDecoratedExportName(E.ExtName))
      E.ExtName = "_" + E.ExtName;
  }

  while (!Rest.empty()) {
    StringRef Token;
    std::tie(Token, Rest) = Rest.split(',');
    if (Token.starts_with("@")) {
      uint16_t Ord = 0;
      if (Token.drop_front().getAsInteger(10, Ord) || Ord == 0)
        return createStringError(inconvertibleErrorCode(),
                                 "invalid ordinal '%s' in /export:%s",
                                 Token.str().c_str(), Spec.str().c_str());
      E.Ordinal = Ord;
    } else if (Token.equals_insensitive("noname")) {
      if (E.Ordinal == 0)
        return createStringError(inconvertibleErrorCode(),
                                 "NONAME requires an ordinal in /export:%s",
                                 Spec.str().c_str());
      E.Noname = true;
    } else if (Token.equals_insensitive("data")) {
      E.Data = true;
    } else if (Token.equals_insensitive("private")) {
      E.Private = true;
    } else if (Token.equals_insensitive("constant")) {
      E.Constant = true;
    } else {
      return createStringError(inconvertibleErrorCode(),
                               "invalid /export: attribute '%s' in /export:%s",
                               Token.str().c_str(), Spec.str().c_str());
    }
  }

  return E;
}

enum class DefModuleKind { None, Library, Name };

static DefModuleKind detectDefModuleKind(StringRef Buf) {
  std::string Decoded;
  if (Buf.starts_with("\xEF\xBB\xBF")) {
    Buf = Buf.drop_front(3);
  } else if (hasUTF16ByteOrderMark(ArrayRef<char>(Buf.data(), Buf.size()))) {
    if (!convertUTF16ToUTF8String(ArrayRef<char>(Buf.data(), Buf.size()),
                                  Decoded))
      return DefModuleKind::None;
    Buf = Decoded;
    Buf.consume_front("\xEF\xBB\xBF");
  }
  while (!Buf.empty()) {
    Buf = Buf.ltrim(" \t\r\n\v");
    if (Buf.empty())
      break;
    if (Buf[0] == ';') {
      size_t NL = Buf.find('\n');
      Buf = (NL == StringRef::npos) ? "" : Buf.drop_front(NL + 1);
      continue;
    }
    if (Buf[0] == '"' || Buf[0] == '\'') {
      char Q = Buf[0];
      size_t End = Buf.find(Q, 1);
      Buf = (End == StringRef::npos) ? "" : Buf.drop_front(End + 1);
      continue;
    }
    size_t End = Buf.find_first_of("=,;\r\n \t\v");
    StringRef Word = Buf.substr(0, End);
    Buf = (End == StringRef::npos) ? "" : Buf.drop_front(End);
    if (Word == "LIBRARY")
      return DefModuleKind::Library;
    if (Word == "NAME")
      return DefModuleKind::Name;
    if (Word == "EXPORTS")
      return DefModuleKind::None;
    if (End == StringRef::npos)
      break;
    if (!Buf.empty() && (Buf[0] == '=' || Buf[0] == ','))
      Buf = Buf.drop_front();
  }
  return DefModuleKind::None;
}

static Expected<std::unique_ptr<MemoryBuffer>>
convertResToCOFF(MemoryBufferRef MB, COFF::MachineTypes Machine) {
  Expected<std::unique_ptr<WindowsResource>> WR =
      WindowsResource::createWindowsResource(MB);
  if (!WR)
    return WR.takeError();

  WindowsResourceParser Parser;
  std::vector<std::string> Duplicates;
  if (Error E = Parser.parse(WR->get(), Duplicates))
    return std::move(E);
  if (!Duplicates.empty())
    return createStringError(inconvertibleErrorCode(), "%s",
                             Duplicates.front().c_str());

  return writeWindowsResourceCOFF(Machine, Parser, /*TimeDateStamp=*/0);
}

int llvm::libDriverMain(ArrayRef<const char *> ArgsArr) {
  BumpPtrAllocator Alloc;
  StringSaver Saver(Alloc);

  // Parse command line arguments.
  SmallVector<const char *, 20> NewArgs(ArgsArr);
  cl::ExpandResponseFiles(Saver, cl::TokenizeWindowsCommandLine, NewArgs);
  ArgsArr = NewArgs;

  LibOptTable Table;
  unsigned MissingIndex;
  unsigned MissingCount;
  opt::InputArgList Args =
      Table.ParseArgs(ArgsArr.slice(1), MissingIndex, MissingCount);
  if (MissingCount) {
    llvm::errs() << "missing arg value for \""
                 << Args.getArgString(MissingIndex) << "\", expected "
                 << MissingCount
                 << (MissingCount == 1 ? " argument.\n" : " arguments.\n");
    return 1;
  }
  for (auto *Arg : Args.filtered(OPT_UNKNOWN))
    llvm::errs() << "ignoring unknown argument: " << Arg->getAsString(Args)
                 << "\n";

  // Handle /help
  if (Args.hasArg(OPT_help)) {
    Table.printHelp(outs(), "llvm-lib [options] file...", "LLVM Lib");
    return 0;
  }

  // Parse /ignore: and /WX[:NO|:nnnn[,nnnn...]]
  WarningConfig Warnings;
  for (auto *Arg : Args.filtered(OPT_ignore)) {
    SmallVector<StringRef, 4> Parts;
    StringRef(Arg->getValue())
        .split(Parts, ',', /*MaxSplit=*/-1, /*KeepEmpty=*/false);
    for (StringRef Part : Parts)
      Warnings.Ignored.insert(normalizeWarningCode(Part));
  }
  for (auto *Arg : Args.filtered(OPT_WX, OPT_WX_arg)) {
    if (Arg->getOption().matches(OPT_WX)) {
      Warnings.AllAsErrors = true;
      continue;
    }
    StringRef Val = Arg->getValue();
    if (Val.equals_insensitive("no")) {
      Warnings.AllAsErrors = false;
      Warnings.SpecificAsErrors.clear();
      continue;
    }
    SmallVector<StringRef, 4> Parts;
    Val.split(Parts, ',', /*MaxSplit=*/-1, /*KeepEmpty=*/true);
    for (StringRef Part : Parts) {
      std::string Norm = normalizeWarningCode(Part);
      if (Norm.empty() ||
          (!llvm::all_of(Norm, isDigit) && Norm != "emptyoutput")) {
        llvm::errs() << "invalid /WX: argument '" << Val << "'\n";
        return 1;
      }
      Warnings.SpecificAsErrors.insert(Norm);
    }
  }

  // get output library path, if any
  std::string OutputPath;
  if (auto *Arg = Args.getLastArg(OPT_out)) {
    OutputPath = Arg->getValue();
  }

  COFF::MachineTypes LibMachine = COFF::IMAGE_FILE_MACHINE_UNKNOWN;
  std::string LibMachineSource;
  if (auto *Arg = Args.getLastArg(OPT_machine)) {
    LibMachine = getMachineType(Arg->getValue());
    if (LibMachine == COFF::IMAGE_FILE_MACHINE_UNKNOWN) {
      llvm::errs() << "unknown /machine: arg " << Arg->getValue() << '\n';
      return 1;
    }
    LibMachineSource =
        std::string(" (from '/machine:") + Arg->getValue() + "' flag)";
  }

  std::vector<StringRef> SearchPaths = getSearchPaths(&Args, Saver);

  // Create an import library when /def[:file] or /export: is specified.
  if (Args.hasArg(OPT_deffile, OPT_def_flag, OPT_export_sym)) {
    // Load any input objects to infer machine type (if omitted) and collect
    // defined symbols for export decoration.
    std::vector<std::string> InputPaths;
    StringSet<> Symbols;
    LLVMContext Context;
    for (auto *Arg : Args.filtered(OPT_INPUT)) {
      std::string Path = findInputFile(Arg->getValue(), SearchPaths);
      if (Path.empty()) {
        llvm::errs() << Arg->getValue() << ": no such file or directory\n";
        return 1;
      }
      InputPaths.push_back(Path);

      ErrorOr<std::unique_ptr<MemoryBuffer>> MOrErr = MemoryBuffer::getFile(
          Path, /*IsText=*/false, /*RequiresNullTerminator=*/false);
      fatalOpenError(errorCodeToError(MOrErr.getError()), Path);
      MemoryBufferRef MBRef = (*MOrErr)->getMemBufferRef();

      if (LibMachine == COFF::IMAGE_FILE_MACHINE_UNKNOWN) {
        file_magic Magic = identify_magic(MBRef.getBuffer());
        if (Magic == file_magic::coff_object || Magic == file_magic::bitcode) {
          Expected<COFF::MachineTypes> MaybeMachine =
              (Magic == file_magic::coff_object) ? getCOFFFileMachine(MBRef)
                                                 : getBitcodeFileMachine(MBRef);
          if (MaybeMachine)
            LibMachine = *MaybeMachine;
          else
            consumeError(MaybeMachine.takeError());
        }
      }

      fatalOpenError(collectDefinedSymbols(MBRef, Context, Symbols), Path);
    }

    if (LibMachine == COFF::IMAGE_FILE_MACHINE_UNKNOWN) {
      llvm::errs() << "/def option requires /machine to be specified" << '\n';
      return 1;
    }

    if (OutputPath.empty()) {
      if (auto *DefArg = Args.getLastArg(OPT_deffile)) {
        SmallString<128> Val = StringRef(DefArg->getValue());
        sys::path::replace_extension(Val, ".lib");
        OutputPath = std::string(Val);
      } else if (auto *NameArg = Args.getLastArg(OPT_name)) {
        SmallString<128> Val = StringRef(NameArg->getValue());
        sys::path::replace_extension(Val, ".lib");
        OutputPath = std::string(Val);
      } else if (!InputPaths.empty()) {
        SmallString<128> Val = StringRef(InputPaths[0]);
        sys::path::replace_extension(Val, ".lib");
        OutputPath = std::string(Val);
      } else {
        llvm::errs() << "no output path given\n";
        return 1;
      }
    }

    COFFModuleDefinition Def;
    DefModuleKind ModuleKind = DefModuleKind::None;
    if (auto *DefArg = Args.getLastArg(OPT_deffile)) {
      std::unique_ptr<MemoryBuffer> MB = openFile(DefArg->getValue());
      if (!MB)
        return 1;

      if (!MB->getBufferSize()) {
        llvm::errs() << "definition file empty\n";
        return 1;
      }

      ModuleKind = detectDefModuleKind(MB->getBuffer());

      Expected<COFFModuleDefinition> ParsedDef =
          parseCOFFModuleDefinition(*MB, LibMachine, /*MingwDef=*/false);
      if (!ParsedDef) {
        llvm::errs() << "error parsing definition\n"
                     << errorToErrorCode(ParsedDef.takeError()).message();
        return 1;
      }
      Def = std::move(*ParsedDef);
      for (const std::string &W : Def.Warnings) {
        if (!Warnings.isIgnored("4017")) {
          llvm::errs() << "warning: " << W << "\n";
          if (Warnings.isError("4017")) {
            llvm::errs() << "treating warning as error due to /WX\n";
            return 1;
          }
        }
      }
    }

    for (auto *Arg : Args.filtered(OPT_export_sym)) {
      Expected<COFFShortExport> Exp =
          parseExportOption(Arg->getValue(), LibMachine);
      if (!Exp) {
        handleAllErrors(Exp.takeError(), [&](const ErrorInfoBase &EI) {
          llvm::errs() << EI.message() << "\n";
        });
        return 1;
      }
      Def.Exports.push_back(std::move(*Exp));
    }

    applyExportDecorations(Def.Exports, Symbols, LibMachine);

    std::vector<COFFShortExport> NativeExports;
    std::string OutputFile = Def.OutputFile;

    if (isArm64EC(LibMachine) && Args.hasArg(OPT_nativedeffile)) {
      std::unique_ptr<MemoryBuffer> NativeMB =
          openFile(Args.getLastArg(OPT_nativedeffile)->getValue());
      if (!NativeMB)
        return 1;

      if (!NativeMB->getBufferSize()) {
        llvm::errs() << "native definition file empty\n";
        return 1;
      }

      Expected<COFFModuleDefinition> NativeDef =
          parseCOFFModuleDefinition(*NativeMB, COFF::IMAGE_FILE_MACHINE_ARM64);

      if (!NativeDef) {
        llvm::errs() << "error parsing native definition\n"
                     << errorToErrorCode(NativeDef.takeError()).message();
        return 1;
      }
      for (const std::string &W : NativeDef->Warnings) {
        if (!Warnings.isIgnored("4017")) {
          llvm::errs() << "warning: " << W << "\n";
          if (Warnings.isError("4017")) {
            llvm::errs() << "treating warning as error due to /WX\n";
            return 1;
          }
        }
      }
      NativeExports = std::move(NativeDef->Exports);
      applyExportDecorations(NativeExports, Symbols,
                             COFF::IMAGE_FILE_MACHINE_ARM64);
      if (!NativeDef->OutputFile.empty())
        OutputFile = std::move(NativeDef->OutputFile);
    }

    if (auto *NameArg = Args.getLastArg(OPT_name))
      OutputFile = NameArg->getValue();

    if (OutputFile.empty()) {
      SmallString<128> Val;
      if (auto *DefArg = Args.getLastArg(OPT_deffile))
        Val = sys::path::filename(DefArg->getValue());
      else
        Val = sys::path::filename(OutputPath);
      sys::path::replace_extension(Val, ".dll");
      OutputFile = std::string(Val);
    }

    if (Error E =
            writeImportLibrary(OutputFile, OutputPath, Def.Exports, LibMachine,
                               /*MinGW=*/false, NativeExports)) {
      handleAllErrors(std::move(E), [&](const ErrorInfoBase &EI) {
        llvm::errs() << OutputPath << ": " << EI.message() << "\n";
      });
      return 1;
    }

    // Emit companion COFF export object (.exp) alongside the import library,
    // matching lib.exe. Emit .drectve only when the .def file specified a
    // named LIBRARY or NAME directive.
    std::string ExpDirectives;
    if (!Def.ImportName.empty()) {
      if (ModuleKind == DefModuleKind::Library)
        ExpDirectives = " /DLL /OUT:\"" + OutputFile + "\"";
      else if (ModuleKind == DefModuleKind::Name)
        ExpDirectives = " /OUT:\"" + OutputFile + "\"";
    }

    SmallString<128> ExpPath(OutputPath);
    sys::path::replace_extension(ExpPath, ".exp");
    if (Error E = writeExportFile(OutputFile, ExpPath, Def.Exports, LibMachine,
                                  /*MinGW=*/false, ExpDirectives)) {
      handleAllErrors(std::move(E), [&](const ErrorInfoBase &EI) {
        llvm::errs() << ExpPath << ": " << EI.message() << "\n";
      });
      return 1;
    }

    if (COFF::isArm64EC(LibMachine) && !NativeExports.empty()) {
      SmallString<128> NativeExpPath(OutputPath);
      sys::path::replace_extension(NativeExpPath, ".a64n.exp");
      if (Error E = writeExportFile(OutputFile, NativeExpPath, NativeExports,
                                    COFF::IMAGE_FILE_MACHINE_ARM64,
                                    /*MinGW=*/false, ExpDirectives)) {
        handleAllErrors(std::move(E), [&](const ErrorInfoBase &EI) {
          llvm::errs() << NativeExpPath << ": " << EI.message() << "\n";
        });
        return 1;
      }
    }
    return 0;
  }

  // If no input files and not told otherwise, silently do nothing to match
  // lib.exe
  if (!Args.hasArgNoClaim(OPT_INPUT) && !Args.hasArg(OPT_llvmlibempty)) {
    if (!Warnings.isIgnored("emptyoutput")) {
      llvm::errs() << "warning: no input files, not writing output file\n";
      llvm::errs() << "         pass /llvmlibempty to write empty .lib file,\n";
      llvm::errs() << "         pass /ignore:emptyoutput to suppress warning\n";
      if (Warnings.isError("emptyoutput")) {
        llvm::errs() << "treating warning as error due to /WX\n";
        return 1;
      }
    }
    return 0;
  }

  if (Args.hasArg(OPT_lst, OPT_lst_file)) {
    doList(Args, SearchPaths);
    return 0;
  }

  if (Args.hasArg(OPT_extract))
    return doExtract(Args, SearchPaths, OutputPath);

  std::vector<std::unique_ptr<MemoryBuffer>> MBs;
  StringSet<> Seen;
  std::vector<NewArchiveMember> Members;
  std::string FirstArchiveInput;

  // Create a NewArchiveMember for each input file.
  for (auto *Arg : Args.filtered(OPT_INPUT)) {
    // Find a file
    std::string Path = findInputFile(Arg->getValue(), SearchPaths);
    if (Path.empty()) {
      llvm::errs() << Arg->getValue() << ": no such file or directory\n";
      return 1;
    }

    // Input files are uniquified by pathname. If you specify the exact same
    // path more than once, all but the first one are ignored.
    //
    // Note that there's a loophole in the rule; you can prepend `.\` or
    // something like that to a path to make it look different, and they are
    // handled as if they were different files. This behavior is compatible with
    // Microsoft lib.exe.
    if (!Seen.insert(Path).second)
      continue;

    // Open a file. Use IsVolatile when /REMOVE: is active so in-place archive
    // updates on Windows do not hit sharing violations from memory mappings.
    ErrorOr<std::unique_ptr<MemoryBuffer>> MOrErr = MemoryBuffer::getFile(
        Path, /*IsText=*/false, /*RequiresNullTerminator=*/false,
        /*IsVolatile=*/Args.hasArg(OPT_remove));
    fatalOpenError(errorCodeToError(MOrErr.getError()), Path);
    MemoryBufferRef MBRef = (*MOrErr)->getMemBufferRef();

    if (FirstArchiveInput.empty() &&
        identify_magic(MBRef.getBuffer()) == file_magic::archive)
      FirstArchiveInput = Path;

    // Append a file.
    appendFile(Members, LibMachine, LibMachineSource, MBRef);

    // Take the ownership of the file buffer to keep the file open.
    MBs.push_back(std::move(*MOrErr));
  }

  // Convert any Windows .res inputs to COFF .obj files in memory so they match
  // lib.exe behavior (after LibMachine has been inferred from any .obj inputs).
  COFF::MachineTypes ResMachine =
      LibMachine != COFF::IMAGE_FILE_MACHINE_UNKNOWN
          ? LibMachine
          : COFF::IMAGE_FILE_MACHINE_AMD64;
  for (NewArchiveMember &Member : Members) {
    if (identify_magic(Member.Buf->getBuffer()) !=
        file_magic::windows_resource)
      continue;
    Expected<std::unique_ptr<MemoryBuffer>> COFFBuf =
        convertResToCOFF(Member.Buf->getMemBufferRef(), ResMachine);
    if (!COFFBuf) {
      handleAllErrors(COFFBuf.takeError(), [&](const ErrorInfoBase &EIB) {
        llvm::errs() << Member.MemberName << ": " << EIB.message() << "\n";
      });
      return 1;
    }
    StringRef OrigName = Saver.save(Member.MemberName);
    Member = NewArchiveMember((*COFFBuf)->getMemBufferRef());
    Member.MemberName = OrigName;
    MBs.push_back(std::move(*COFFBuf));
  }

  // Handle /REMOVE:membername
  if (Args.hasArg(OPT_remove)) {
    for (auto *Arg : Args.filtered(OPT_remove)) {
      StringRef Target = Arg->getValue();
      size_t Before = Members.size();
      llvm::erase_if(Members, [&](const NewArchiveMember &M) {
        return memberNameMatches(M.MemberName, Target);
      });
      if (Members.size() == Before && !Warnings.isIgnored("4014")) {
        llvm::errs() << "warning LNK4014: cannot find member object " << Target
                     << "\n";
        if (Warnings.isError("4014")) {
          llvm::errs() << "treating warning as error due to /WX\n";
          return 1;
        }
      }
    }
    if (OutputPath.empty() && !FirstArchiveInput.empty())
      OutputPath = FirstArchiveInput;
  }

  // Create an archive file.
  if (OutputPath.empty()) {
    if (!Members.empty()) {
      OutputPath = getDefaultOutputPath(Members[0]);
    } else {
      llvm::errs() << "no output path given, and cannot infer with no inputs\n";
      return 1;
    }
  }

  bool Thin = Args.hasArg(OPT_llvmlibthin);
  if (Thin) {
    for (NewArchiveMember &Member : Members) {
      if (sys::path::is_relative(Member.MemberName)) {
        Expected<std::string> PathOrErr =
            computeArchiveRelativePath(OutputPath, Member.MemberName);
        if (PathOrErr)
          Member.MemberName = Saver.save(*PathOrErr);
      }
    }
  }

  // For compatibility with MSVC, reverse member vector after de-duplication.
  std::reverse(Members.begin(), Members.end());

  auto Symtab = Args.hasFlag(OPT_llvmlibindex, OPT_llvmlibindex_no,
                             /*default=*/true)
                    ? SymtabWritingMode::NormalSymtab
                    : SymtabWritingMode::NoSymtab;

  if (Error E = writeArchive(
          OutputPath, Members, Symtab,
          Thin ? object::Archive::K_GNU : object::Archive::K_COFF,
          /*Deterministic=*/true, Thin, nullptr, COFF::isArm64EC(LibMachine))) {
    handleAllErrors(std::move(E), [&](const ErrorInfoBase &EI) {
      llvm::errs() << OutputPath << ": " << EI.message() << "\n";
    });
    return 1;
  }

  return 0;
}
